#include "tasks/TaskCache.h"
#include "tasks/TaskDefinition.h"
#include "tasks/TaskFiles.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <map>
#include <random>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <sys/resource.h>
#include <unordered_set>
#include <vector>

using namespace nift::tasks;

namespace {

bool ref_valid_manifest_path(const std::string& raw, std::string& normalized) {
    if (raw.empty() || raw.find('\0') != std::string::npos) return false;
    if (raw.find('*') != std::string::npos || raw.find('?') != std::string::npos) return false;
    if (!normalize_relative_pattern(raw, normalized)) return false;
    if (is_private_task_path(normalized)) return false;
    return true;
}

bool ref_output_allowed(const std::vector<std::string>& patterns, const std::string& path) {
    if (path_is_excluded(patterns, path)) return false;
    for (const auto& pattern : patterns) {
        if (pattern_is_exclusion(pattern)) continue;
        const std::string body = pattern_body(pattern);
        if (!pattern_has_wildcard(body)) {
            if (path == body) return true;
            if (path.size() > body.size() && path.compare(0, body.size(), body) == 0 &&
                path[body.size()] == '/') return true;
        } else if (match_relative_pattern(body, path)) {
            return true;
        }
    }
    return false;
}

bool ref_validate(const TaskDefinition& task, const std::vector<OutputEntry>& outputs,
                  std::string& error, bool quadratic = false) {
    std::set<std::string> seen;
    for (const auto& entry : outputs) {
        std::string normalized;
        if (!ref_valid_manifest_path(entry.path, normalized) || normalized != entry.path ||
            entry.path.find(".nift-task-restore-") != std::string::npos) {
            error = "cache manifest contains an unsafe output path: " + entry.path;
            return false;
        }
        if (!seen.insert(entry.path).second) {
            error = "cache manifest contains duplicate output path: " + entry.path;
            return false;
        }
        if (!ref_output_allowed(task.outputs, entry.path)) {
            error = "cache manifest output is outside declared task outputs: " + entry.path;
            return false;
        }
        if (entry.type == "symlink") {
            if (entry.link_target.empty() || entry.link_target.find('\0') != std::string::npos) {
                error = "cache manifest contains an invalid symlink target";
                return false;
            }
        } else if (entry.type != "directory" && entry.type != "file") {
            error = "cache manifest contains an unknown output type";
            return false;
        }
    }
    if (quadratic) {
        for (const auto& entry : outputs) {
            const std::string& prefix = entry.path;
            for (const auto& other : outputs) {
                if (&entry == &other) continue;
                if (other.path.size() > prefix.size() &&
                    other.path.compare(0, prefix.size(), prefix) == 0 &&
                    other.path[prefix.size()] == '/') {
                    if (entry.type != "directory") {
                        error = "cache manifest output path overlaps a non-directory entry: " + prefix;
                        return false;
                    }
                }
            }
        }
    } else {
        std::map<std::string, const OutputEntry*> by_path;
        for (const auto& entry : outputs) by_path[entry.path] = &entry;
        for (const auto& entry : outputs) {
            for (std::size_t slash = entry.path.find('/'); slash != std::string::npos;
                 slash = entry.path.find('/', slash + 1)) {
                const auto ancestor = by_path.find(entry.path.substr(0, slash));
                if (ancestor != by_path.end() && ancestor->second->type != "directory") {
                    error = "cache manifest output path overlaps a non-directory entry: " +
                            ancestor->first;
                    return false;
                }
            }
        }
    }
    return true;
}

bool ref_hash_validate(const TaskDefinition& task, const std::vector<OutputEntry>& outputs,
                       std::string& error) {
    std::set<std::string> seen;
    for (const auto& entry : outputs) {
        std::string normalized;
        if (!ref_valid_manifest_path(entry.path, normalized) || normalized != entry.path ||
            entry.path.find(".nift-task-restore-") != std::string::npos) {
            error = "cache manifest contains an unsafe output path: " + entry.path;
            return false;
        }
        if (!seen.insert(entry.path).second) {
            error = "cache manifest contains duplicate output path: " + entry.path;
            return false;
        }
        if (!ref_output_allowed(task.outputs, entry.path)) {
            error = "cache manifest output is outside declared task outputs: " + entry.path;
            return false;
        }
        if (entry.type == "symlink") {
            if (entry.link_target.empty() || entry.link_target.find('\0') != std::string::npos) {
                error = "cache manifest contains an invalid symlink target";
                return false;
            }
        } else if (entry.type != "directory" && entry.type != "file") {
            error = "cache manifest contains an unknown output type";
            return false;
        }
    }
    std::unordered_set<std::string_view> non_dirs;
    non_dirs.reserve(outputs.size());
    for (const auto& entry : outputs)
        if (entry.type != "directory") non_dirs.insert(std::string_view(entry.path));
    for (const auto& entry : outputs) {
        for (std::size_t slash = entry.path.find('/'); slash != std::string::npos;
             slash = entry.path.find('/', slash + 1)) {
            const std::string_view prefix(entry.path.data(), slash);
            if (non_dirs.find(prefix) != non_dirs.end()) {
                error = "cache manifest output path overlaps a non-directory entry: " +
                        std::string(prefix);
                return false;
            }
        }
    }
    return true;
}

bool ref_validate_manifest(const TaskDefinition& task, const CacheManifest& manifest,
                           std::string& error) {
    if (manifest.outputless != manifest.outputs.empty()) {
        error = "cache manifest outputless flag is inconsistent";
        return false;
    }
    if (!manifest.outputs.empty() && !ref_validate(task, manifest.outputs, error)) return false;
    std::set<std::string> present;
    for (const auto& entry : manifest.outputs) present.insert(entry.path);
    for (const auto& pattern : task.outputs) {
        if (pattern_is_exclusion(pattern)) continue;
        if (path_is_excluded(task.outputs, pattern)) continue;
        if (!pattern_has_wildcard(pattern) && !present.count(pattern)) {
            error = "cache manifest is missing declared output: " + pattern;
            return false;
        }
    }
    return true;
}

int failures = 0;
void check(bool ok, const std::string& message) {
    if (ok) return;
    std::cerr << "FAIL: " << message << "\n";
    ++failures;
}

bool ref_glob_segment(const std::string& pattern, const std::string& text) {
    std::size_t p = 0, t = 0, star = std::string::npos, mark = 0;
    while (t < text.size()) {
        if (p < pattern.size() && (pattern[p] == '?' || pattern[p] == text[t])) {
            ++p; ++t;
        } else if (p < pattern.size() && pattern[p] == '*') {
            star = p++; mark = t;
        } else if (star != std::string::npos) {
            p = star + 1; t = ++mark;
        } else return false;
    }
    while (p < pattern.size() && pattern[p] == '*') ++p;
    return p == pattern.size();
}

std::vector<std::string> ref_split(const std::string& path) {
    std::vector<std::string> out;
    std::size_t start = 0;
    while (start <= path.size()) {
        const std::size_t slash = path.find('/', start);
        const std::size_t end = slash == std::string::npos ? path.size() : slash;
        if (end > start) out.push_back(path.substr(start, end - start));
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    return out;
}

bool ref_glob_rec(const std::vector<std::string>& pat, std::size_t pi,
                  const std::vector<std::string>& path, std::size_t si) {
    while (pi < pat.size()) {
        if (pat[pi] == "**") {
            while (pi < pat.size() && pat[pi] == "**") ++pi;
            if (pi == pat.size()) return true;
            for (std::size_t k = si; k <= path.size(); ++k)
                if (ref_glob_rec(pat, pi, path, k)) return true;
            return false;
        }
        if (si >= path.size() || !ref_glob_segment(pat[pi], path[si])) return false;
        ++pi; ++si;
    }
    return si == path.size();
}

bool ref_glob_relative(const std::string& pattern, const std::string& path) {
    return ref_glob_rec(ref_split(pattern), 0, ref_split(path), 0);
}

bool ref_glob_ancestors(const std::string& pattern, const std::string& path) {
    const auto pat = ref_split(pattern);
    const auto seg = ref_split(path);
    for (std::size_t end = 1; end <= seg.size(); ++end) {
        std::vector<std::string> prefix(seg.begin(), seg.begin() + static_cast<long>(end));
        if (ref_glob_rec(pat, 0, prefix, 0)) return true;
    }
    return false;
}

void run_glob_differential() {
    std::mt19937 rng(77123);
    const std::vector<std::string> seg_pool = {"*", "?", "**", "src", "a", "b", "x*", "*y", "s?c", "a-b", "file.txt"};
    for (int i = 0; i < 5000; ++i) {
        const std::size_t pn = 1 + rng() % 6;
        std::vector<std::string> pat_segments;
        std::vector<std::string> path_segments;
        for (std::size_t j = 0; j < pn; ++j) pat_segments.push_back(seg_pool[rng() % seg_pool.size()]);
        const std::size_t sn = 1 + rng() % 6;
        for (std::size_t j = 0; j < sn; ++j) path_segments.push_back(seg_pool[rng() % seg_pool.size()]);
        auto join = [](const std::vector<std::string>& parts) {
            std::string out;
            for (std::size_t j = 0; j < parts.size(); ++j) { if (j) out.push_back('/'); out += parts[j]; }
            return out;
        };
        const std::string pattern = join(pat_segments);
        const std::string path = join(path_segments);
        const bool old_rel = ref_glob_relative(pattern, path);
        const bool new_rel = match_relative_pattern(pattern, path);
        if (old_rel != new_rel) {
            std::cerr << "FAIL: glob mismatch pattern=" << pattern << " path=" << path
                      << " old=" << old_rel << " new=" << new_rel << "\n";
            ++failures; return;
        }
        const std::vector<std::string> exclusion_patterns = {"!" + pattern};
        const bool old_ex = ref_glob_ancestors(pattern, path);
        const bool new_ex = path_is_excluded(exclusion_patterns, path);
        if (old_ex != new_ex) {
            std::cerr << "FAIL: exclusion glob mismatch pattern=" << pattern << " path=" << path
                      << " old=" << old_ex << " new=" << new_ex << "\n";
            ++failures; return;
        }
    }
    const std::string adversarial_pattern = "**/src/**/src/**/src/**/missing.txt";
    std::string deep_path;
    for (int i = 0; i < 40; ++i) deep_path += (i ? "/src" : "src");
    deep_path += "/file.txt";
    check(!match_relative_pattern(adversarial_pattern, deep_path), "adversarial recursive glob matched");
}

bool ref_output_policy_matches(const std::vector<std::string>& patterns, const std::string& path) {
    return ref_output_allowed(patterns, path);
}


OutputEntry entry(const std::string& path, const std::string& type = "file",
                  const std::string& link = {}, bool link_dir = false) {
    OutputEntry out;
    out.path = path;
    out.type = type;
    out.size = type == "file" ? 1 : 0;
    out.mode = 0644;
    out.sha256 = type == "file" ? std::string(64, 'a') : std::string();
    out.link_target = link;
    out.link_directory = link_dir;
    return out;
}

struct Case {
    std::string name;
    bool expect_ok;
    std::string expect_error;
    TaskDefinition task;
    std::vector<OutputEntry> outputs;
};

void run_expected_cases() {
    TaskDefinition all;
    all.outputs = {"**"};
    TaskDefinition restricted;
    restricted.outputs = {"out/**"};

    auto expect = [&](const std::string& name, const TaskDefinition& task,
                      std::vector<OutputEntry> outputs, bool ok, const std::string& err) {
        std::string new_err, old_err, quad_err;
        const bool new_ok = validate_and_sort_manifest_outputs(task, outputs, new_err);
        const bool old_ok = ref_validate(task, outputs, old_err);
        const bool quad_ok = ref_validate(task, outputs, quad_err, true);
        check(new_ok == ok, name + ": unexpected result, error=" + new_err);
        if (!ok) check(new_err == err, name + ": wrong new error: " + new_err);
        check(old_ok == new_ok && old_err == new_err, name + ": reference mismatch new=" + new_err + " old=" + old_err);
        check(quad_ok == new_ok, name + ": quadratic acceptance mismatch");
        if (!ok && quad_err.find(err.substr(0, 23)) == std::string::npos) {
            check(false, name + ": quadratic message drift: " + quad_err);
        }
    };

    expect("ordinary", all, {entry("out/a"), entry("out/b/c")}, true, "");
    expect("legit directory ancestor", all,
           {entry("out", "directory"), entry("out/a", "directory"), entry("out/a/b"), entry("other", "directory")}, true, "");
    expect("non-adjacent ancestor a", all,
           {entry("a"), entry("a-b"), entry("a/file")}, false,
           "cache manifest output path overlaps a non-directory entry: a");
    expect("non-adjacent ancestor a-b", all,
           {entry("a-b"), entry("a/file"), entry("a-b/c")}, false,
           "cache manifest output path overlaps a non-directory entry: a-b");
    expect("deep ancestor", all,
           {entry("out/d", "directory"), entry("out/d/a/b/c/d/e/f")}, true, "");
    expect("directory under file", all,
           {entry("out/a"), entry("out/a/b", "directory")}, false,
           "cache manifest output path overlaps a non-directory entry: out/a");
    expect("duplicate first order", all, {entry("x"), entry("y"), entry("x")}, false,
           "cache manifest contains duplicate output path: x");
    expect("traversal", all, {entry("../escape")}, false,
           "cache manifest contains an unsafe output path: ../escape");
    expect("absolute", all, {entry("/abs")}, false,
           "cache manifest contains an unsafe output path: /abs");
    expect("drive", all, {entry("C:/abs")}, false,
           "cache manifest contains an unsafe output path: C:/abs");
    expect("backslash noncanonical", all, {entry("out\\file")}, false,
           "cache manifest contains an unsafe output path: out\\file");
    expect("double slash noncanonical", all, {entry("out//file")}, false,
           "cache manifest contains an unsafe output path: out//file");
    expect("dot segment noncanonical", all, {entry("out/./file")}, false,
           "cache manifest contains an unsafe output path: out/./file");
    expect("trailing slash noncanonical", all, {entry("out/")}, false,
           "cache manifest contains an unsafe output path: out/");
    expect("wildcard", all, {entry("out/*")}, false,
           "cache manifest contains an unsafe output path: out/*");
    expect("private nift", all, {entry(".nift/x")}, false,
           "cache manifest contains an unsafe output path: .nift/x");
    expect("private git", all, {entry(".git/x")}, false,
           "cache manifest contains an unsafe output path: .git/x");
    expect("restore temp", all, {entry("out/.nift-task-restore-1")}, false,
           "cache manifest contains an unsafe output path: out/.nift-task-restore-1");
    expect("nul path", all, {entry(std::string("out/a\0b", 7))}, false,
           std::string("cache manifest contains an unsafe output path: out/a") + std::string("\0b", 2));
    expect("trailing space", all, {entry("out/a ")}, false,
           "cache manifest contains an unsafe output path: out/a ");
    expect("trailing dot", all, {entry("out/a.")}, false,
           "cache manifest contains an unsafe output path: out/a.");
    expect("colon segment", all, {entry("out/a:b")}, false,
           "cache manifest contains an unsafe output path: out/a:b");
    expect("outside declared", restricted, {entry("other/x")}, false,
           "cache manifest output is outside declared task outputs: other/x");
    expect("literal prefix allowed", restricted, {entry("out/a")}, true, "");
    TaskDefinition literal_a;
    literal_a.outputs = {"out/a"};
    expect("escaped literal sibling", literal_a, {entry("out/ab")}, false,
           "cache manifest output is outside declared task outputs: out/ab");
    expect("symlink valid", all, {entry("out/link", "symlink", "target", false)}, true, "");
    expect("symlink empty", all, {entry("out/link", "symlink", "")}, false,
           "cache manifest contains an invalid symlink target");
    expect("symlink nul", all, {entry("out/link", "symlink", std::string("a\0b", 3))}, false,
           "cache manifest contains an invalid symlink target");
    expect("unknown type", all, {entry("out/x", "fifo")}, false,
           "cache manifest contains an unknown output type");
#ifdef _WIN32
    expect("windows reserved", all, {entry("out/con")}, false,
           "cache manifest contains an unsafe output path: out/con");
#else
    expect("non-windows reserved accepted", all, {entry("out/con")}, true, "");
#endif
    TaskDefinition literal;
    literal.outputs = {"out/literal", "out/**"};
    CacheManifest manifest;
    manifest.outputs = {entry("out/other")};
    manifest.outputless = false;
    std::string e;
    check(validate_manifest_outputs(literal, manifest, e) == false &&
          e == "cache manifest is missing declared output: out/literal", "literal output requirement");
    manifest.outputs.push_back(entry("out/literal"));
    e.clear();
    check(validate_manifest_outputs(literal, manifest, e) == true, "literal output present");
    CacheManifest bad_flag;
    bad_flag.outputs = {};
    bad_flag.outputless = false;
    e.clear();
    check(validate_manifest_outputs(literal, bad_flag, e) == false &&
          e == "cache manifest outputless flag is inconsistent", "outputless consistency");
}

void run_policy_differential() {
    std::mt19937 rng(424242);
    const std::vector<std::string> pattern_pool = {
        "out/**", "out/*", "out/a", "out/a/**", "!out/b/**", "**", "*", "a?c/**",
        "out/*/x", "out/**/x", "out/dir", "out/dir/**", "!out/dir/tmp/**", "!out/*.tmp",
        "other", "**/x", "out/**/deep/**", "out/a-b/**", "!**/skip*"
    };
    const std::vector<std::string> path_pool = {
        "out/a", "out/ab", "out/a/x", "out/a-b", "out/a-b/x", "out/b/x", "out/b/x/y",
        "out/dir", "out/dir/tmp/secret", "out/dir/keep", "out/x.tmp", "out/x", "out/x/y/z",
        "other", "other/x", "other/x/y", "x", "y/x", "out/deep/x/y/deep/z", "out/a/tmp",
        "out/skip1/x", "out/abc/x", "out/abc/d/x"
    };
    for (int i = 0; i < 3000; ++i) {
        std::vector<std::string> patterns;
        const std::size_t count = rng() % 5;
        for (std::size_t j = 0; j < count; ++j) patterns.push_back(pattern_pool[rng() % pattern_pool.size()]);
        const std::string& path = path_pool[rng() % path_pool.size()];
        const bool old_ok = ref_output_policy_matches(patterns, path);
        const bool new_ok = output_path_allowed(patterns, path);
        if (old_ok != new_ok) {
            std::cerr << "FAIL: policy mismatch path=" << path << " patterns=";
            for (const auto& p : patterns) std::cerr << p << ",";
            std::cerr << " old=" << old_ok << " new=" << new_ok << "\n";
            ++failures;
            return;
        }
    }
}

void run_random_differential() {
    std::mt19937 rng(20270101);
    const std::vector<std::string> path_pool = {
        "out", "out/a", "out/a/b", "out/a-b", "out/ab", "out/a/b/c", "out/d", "out/d/x",
        "out/z", "out/z/z", "other", "other/x", "a", "a-b", "a/file", "a/b", "a/b/c",
        "x.y", "x-y", "x/y", "x/y.z", "../bad", "/abs", "C:/bad", "out\\bad", "out//bad",
        "out/*", "out/?", ".nift/x", ".git/x", "out/.nift-task-restore-9", "out/space ",
        "out/dot.", "out/colon:x", std::string("out/nul\0x", 8)
    };
    const std::vector<std::vector<std::string>> pattern_sets = {
        {"**"}, {"out/**"}, {"out/**", "other"}, {"out", "a/**", "other"},
        {"out/*", "a/*"}, {"**", "!out/a/**"}, {"out/a", "out/a-b", "a", "a/file"}
    };
    const std::vector<std::string> types = {"file", "directory", "symlink", "bad"};
    for (int round = 0; round < 250; ++round) {
        TaskDefinition task;
        task.outputs = pattern_sets[rng() % pattern_sets.size()];
        std::vector<OutputEntry> outputs;
        const std::size_t n = rng() % 45;
        for (std::size_t i = 0; i < n; ++i) {
            auto e = entry(path_pool[rng() % path_pool.size()]);
            const auto& t = types[rng() % types.size()];
            e.type = t;
            if (t == "file") {
                e.size = rng() % 100;
                e.sha256 = std::string(64, 'a' + static_cast<char>(rng() % 6));
                e.mode = rng() % 2 ? 0644 : 0755;
            } else if (t == "symlink") {
                e.link_target = (rng() % 5 == 0) ? "" : ((rng() % 7 == 0) ? std::string("a\0b", 3) : "target");
                e.link_directory = rng() % 2;
            }
            if (rng() % 11 == 0 && !outputs.empty()) e.path = outputs[rng() % outputs.size()].path;
            outputs.push_back(e);
            if (rng() % 2) std::swap(outputs.back(), outputs[rng() % outputs.size()]);
        }
        std::string new_err, old_err, quad_err;
        const bool new_ok = validate_and_sort_manifest_outputs(task, outputs, new_err);
        const bool old_ok = ref_validate(task, outputs, old_err);
        check(new_ok == old_ok && new_err == old_err,
              "random round " + std::to_string(round) + " new=" + std::string(new_ok ? "ok" : new_err) +
              " old=" + std::string(old_ok ? "ok" : old_err));
        if (!new_ok) {
            const bool quad_ok = ref_validate(task, outputs, quad_err, true);
            check(!quad_ok, "random quadratic acceptance mismatch round " + std::to_string(round));
        }
        CacheManifest manifest;
        manifest.outputs = outputs;
        manifest.outputless = outputs.empty();
        if (rng() % 17 == 0) manifest.outputless = !manifest.outputless;
        std::string new_merr, old_merr;
        const bool new_mok = validate_manifest_outputs(task, manifest, new_merr);
        const bool old_mok = ref_validate_manifest(task, manifest, old_merr);
        check(new_mok == old_mok && new_merr == old_merr,
              "random manifest round " + std::to_string(round) + " new=" + new_merr + " old=" + old_merr);
        if (failures > 20) return;
    }
}

std::string json_escape(const std::string& input) {
    std::string out;
    out.reserve(input.size() + 8);
    for (unsigned char c : input) {
        if (c == '\\') out += "\\\\";
        else if (c == '"') out += "\\\"";
        else if (c < 0x20) {
            char buf[8];
            std::snprintf(buf, sizeof(buf), "\\u%04x", c);
            out += buf;
        } else out.push_back(static_cast<char>(c));
    }
    return out;
}

static std::string manifest_json(const std::vector<OutputEntry>& outputs, const std::string& key) {
    std::string text;
    text.reserve(512 + outputs.size() * 180);
    text += "{\"schema\":1,\"key\":\"" + key + "\",\"task\":\"bench\",\"platform\":\"linux-x86_64-64\",";
    text += "\"commandSha\":\"" + std::string(64, 'b') + "\",\"configSha\":\"" + std::string(64, 'c') + "\",";
    text += "\"durationMs\":1,\"exitCode\":0,\"outputless\":false,\"outputs\":[";
    for (std::size_t i = 0; i < outputs.size(); ++i) {
        if (i) text.push_back(',');
        const auto& e = outputs[i];
        text += "{\"path\":\"" + json_escape(e.path) + "\",\"type\":\"" + e.type + "\"";
        if (e.type == "file") {
            text += ",\"size\":" + std::to_string(e.size) +
                    ",\"sha256\":\"" + (e.sha256.size() == 64 ? e.sha256 : std::string(64, 'a')) +
                    "\",\"mode\":" + std::to_string(e.mode & 0777);
        } else if (e.type == "symlink") {
            text += ",\"link\":\"" + json_escape(e.link_target.empty() ? "target" : e.link_target) + "\"";
            if (e.link_directory) text += ",\"linkDirectory\":true";
        }
        text += "}";
    }
    text += "]}";
    return text;
}

struct Workload {
    TaskDefinition task;
    std::vector<OutputEntry> entries;
};

Workload make_workload(const std::string& workload, std::size_t n) {
    Workload w;
    w.task.outputs = {"out/**"};
    w.entries.reserve(n);
    auto add = [&](std::string path, std::string type = "file") {
        OutputEntry e = entry(std::move(path), std::move(type));
        w.entries.push_back(std::move(e));
    };
    if (workload == "wide") {
        for (std::size_t i = 0; i < n; ++i) add("out/f" + std::to_string(i));
    } else if (workload == "deep") {
        for (std::size_t i = 0; i < n; ++i) {
            std::string p = "out";
            for (int d = 0; d < 12; ++d) p += "/d" + std::to_string((i + static_cast<std::size_t>(d)) % 10);
            p += "/f" + std::to_string(i);
            add(std::move(p));
        }
    } else if (workload == "adversarial") {
        for (std::size_t i = 0; i < n; ++i) {
            std::string id = std::to_string(i);
            add("out/prefix-common-" + std::string(8, 'x') + "-" + std::to_string(i % 17) +
                "/a-b/f" + id + ".txt");
        }
    } else if (workload == "mixed") {
        for (std::size_t i = 0; i < n; ++i) {
            if (i % 5 == 0) add("out/dir" + std::to_string(i), "directory");
            else add("out/dir" + std::to_string(i - (i % 5 == 0 ? 0 : (i % 5))) + "/f" + std::to_string(i));
        }
    } else if (workload == "duplicate") {
        for (std::size_t i = 0; i + 2 < n; ++i) add("out/d" + std::to_string(i / 17) + "/f" + std::to_string(i));
        if (n >= 2) { add("out/dup"); add("out/dup"); }
        while (w.entries.size() < n) add("out/tail" + std::to_string(w.entries.size()));
    } else if (workload == "ancestor") {
        for (std::size_t i = 0; i + 2 < n; ++i) add("out/g" + std::to_string(i % 97) + "/f" + std::to_string(i));
        if (n >= 2) { add("out/conflict"); add("out/conflict/child"); }
        while (w.entries.size() < n) add("out/tail" + std::to_string(w.entries.size()));
    } else if (workload == "traversal") {
        for (std::size_t i = 0; i + 1 < n; ++i) add("out/s" + std::to_string(i % 31) + "/f" + std::to_string(i));
        if (n) add("../escape");
    } else {
        for (std::size_t i = 0; i < n; ++i)
            add("out/section" + std::to_string(i / 1000) + "/f" + std::to_string(i) + ".txt");
    }
    return w;
}

double median(std::vector<double> values) {
    if (values.empty()) return 0.0;
    std::sort(values.begin(), values.end());
    const std::size_t mid = values.size() / 2;
    return values.size() % 2 ? values[mid] : (values[mid - 1] + values[mid]) / 2.0;
}

double cpu_seconds() {
    struct rusage usage {};
    if (::getrusage(RUSAGE_SELF, &usage) != 0) return 0.0;
    return static_cast<double>(usage.ru_utime.tv_sec + usage.ru_stime.tv_sec) +
           static_cast<double>(usage.ru_utime.tv_usec + usage.ru_stime.tv_usec) / 1e6;
}

long peak_rss_kib() {
    struct rusage usage {};
    if (::getrusage(RUSAGE_SELF, &usage) != 0) return 0;
#ifdef __APPLE__
    return usage.ru_maxrss / 1024;
#else
    return usage.ru_maxrss;
#endif
}

int run_bench(const std::string& workload_name, std::size_t entries, const std::string& impl,
              const std::string& operation, int reps, const std::string& out_path) {
    if (reps <= 0) reps = 1;
    const Workload w = make_workload(workload_name, entries);
    const std::string key(64, 'a');
    std::string text;
    if (operation == "parse" || operation == "total") text = manifest_json(w.entries, key);
    std::vector<double> walls;
    bool accepted = true;
    std::string error;
    const double cpu0 = cpu_seconds();
    for (int r = 0; r < reps; ++r) {
        const auto t0 = std::chrono::steady_clock::now();
        std::string err;
        bool ok = true;
        if (operation == "parse") {
            CacheManifest manifest;
            ok = TaskCache::parse_manifest_text(text, key, manifest, err);
        } else if (operation == "validate") {
            if (impl == "new") ok = validate_and_sort_manifest_outputs(w.task, w.entries, err);
            else if (impl == "ref") ok = ref_validate(w.task, w.entries, err);
            else if (impl == "hash") ok = ref_hash_validate(w.task, w.entries, err);
            else ok = ref_validate(w.task, w.entries, err, true);
        } else {
            CacheManifest manifest;
            ok = TaskCache::parse_manifest_text(text, key, manifest, err);
            if (ok) {
                if (impl == "new") ok = validate_and_sort_manifest_outputs(w.task, manifest.outputs, err);
                else if (impl == "ref") ok = ref_validate(w.task, manifest.outputs, err);
                else if (impl == "hash") ok = ref_hash_validate(w.task, manifest.outputs, err);
                else ok = ref_validate(w.task, manifest.outputs, err, true);
            }
        }
        const auto t1 = std::chrono::steady_clock::now();
        walls.push_back(std::chrono::duration<double, std::milli>(t1 - t0).count());
        if (r == 0) {
            accepted = ok;
            error = err;
        } else if (ok != accepted) {
            accepted = false;
            error = "nondeterministic validation result";
        }
    }
    const double cpu_total = cpu_seconds() - cpu0;
    const double wall_median = median(walls);
    std::ostringstream json;
    json << "{";
    json << "\"schema\":\"nift-manifest-validation-bench-v1\",";
    json << "\"workload\":\"" << workload_name << "\",";
    json << "\"entries\":" << entries << ",";
    json << "\"impl\":\"" << impl << "\",";
    json << "\"operation\":\"" << operation << "\",";
    json << "\"reps\":" << reps << ",";
    json << "\"accepted\":" << (accepted ? "true" : "false") << ",";
    json << "\"error\":\"" << json_escape(error) << "\",";
    json << "\"manifest_bytes\":" << (text.empty() ? 0 : text.size()) << ",";
    json << "\"wall_ms_total\":" << [&]() { double s = 0; for (double v : walls) s += v; return s; }() << ",";
    json << "\"wall_ms_median\":" << wall_median << ",";
    json << "\"wall_ms_min\":" << *std::min_element(walls.begin(), walls.end()) << ",";
    json << "\"wall_ms_max\":" << *std::max_element(walls.begin(), walls.end()) << ",";
    json << "\"cpu_ms_total\":" << cpu_total * 1000.0 << ",";
    json << "\"peak_rss_kib\":" << peak_rss_kib() << ",";
    json << "\"throughput_entries_per_sec\":" << (wall_median > 0 ? (static_cast<double>(entries) * reps) / (wall_median / 1000.0) : 0) << ",";
    json << "\"platform\":\"" << host_platform_signature() << "\"";
    json << "}\n";
    if (!out_path.empty()) {
        FILE* f = std::fopen(out_path.c_str(), "wb");
        if (!f) { std::cerr << "cannot write " << out_path << "\n"; return 2; }
        const std::string s = json.str();
        std::fwrite(s.data(), 1, s.size(), f);
        std::fclose(f);
    }
    std::cout << json.str();
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    bool self_test = false;
    bool bench = false;
    std::string workload = "ordinary";
    std::string impl = "new";
    std::string operation = "validate";
    std::string out_path;
    std::size_t entries = 1000;
    int reps = 1;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        auto next = [&]() -> std::string { return i + 1 < argc ? argv[++i] : std::string(); };
        if (arg == "--self-test") self_test = true;
        else if (arg == "--bench") bench = true;
        else if (arg == "--workload") workload = next();
        else if (arg == "--entries") entries = static_cast<std::size_t>(std::stoull(next()));
        else if (arg == "--impl") impl = next();
        else if (arg == "--operation") operation = next();
        else if (arg == "--reps") reps = std::stoi(next());
        else if (arg == "--out") out_path = next();
        else { std::cerr << "unknown argument: " << arg << "\n"; return 2; }
    }
    if (self_test) {
        run_expected_cases();
        run_policy_differential();
        run_glob_differential();
        run_random_differential();
        if (failures) {
            std::cerr << "v426 manifest validation: " << failures << " failure(s)\n";
            return 1;
        }
        std::cout << "v426 manifest validation differential/security tests passed\n";
        return 0;
    }
    if (bench) return run_bench(workload, entries, impl, operation, reps, out_path);
    std::cerr << "usage: v426-manifest-validation --self-test | --bench --workload NAME --entries N --impl new|ref|quadratic --operation parse|validate|total --reps R [--out FILE]\n";
    return 2;
}
