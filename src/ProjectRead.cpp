#ifndef _WIN32
#include <dirent.h>
#else
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include "ProjectRead.h"
#include "FileSystem.h"
#include "JsonFile.h"
#include <minify/Minify.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <thread>
#include <chrono>
#include <cstdio>
#ifndef _WIN32
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#endif
#include <cctype>
#include <cerrno>
#include <limits>
#include <cstring>
#include <set>
#include <unordered_set>

namespace fs = std::filesystem;

namespace {

bool string_field(const json::Document& object, const std::string& key, std::string& destination) {
    if (object.has(key) && object[key].is_string()) destination = object[key].string;
    return !object.has(key) || object[key].is_string();
}

} // namespace

namespace project_read {

std::string mapped_name(const TrackedInfo& info) {
    std::string name = info.name;
    if (name == "/") name = "index";
    else if (!name.empty() && name.back() == '/') name += "index";
    return name;
}

namespace {
// POSIX fast relative path helpers for tracked.json validation. They return an
// empty string for non-trivial spellings so the filesystem lexical-normalising
// path remains the fallback. Avoids ~3 std::filesystem::path constructions per
// tracked entry on project open (166k entries = ~500k path splits).
#ifndef _WIN32
bool simple_dir_string(const std::string& directory, std::string& normalized) {
    if (directory.empty() || directory.front() == '/' || directory.find('\\') != std::string::npos) return false;
    normalized.clear();
    normalized.reserve(directory.size() + 1);
    std::size_t start = 0;
    while (start < directory.size()) {
        const std::size_t slash = directory.find('/', start);
        const std::size_t end = slash == std::string::npos ? directory.size() : slash;
        const std::string_view segment(directory.data() + start, end - start);
        if (segment.empty() || segment == "." || segment == "..") return false;
        normalized += segment;
        normalized.push_back('/');
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    return !normalized.empty();
}
#endif

bool simple_relative_string(const std::string& path) {
    if (path.empty() || path.front() == '/' || path.find('\\') != std::string::npos) return false;
    std::size_t start = 0;
    while (start <= path.size()) {
        const std::size_t slash = path.find('/', start);
        const std::size_t end = slash == std::string::npos ? path.size() : slash;
        const std::string_view segment(path.data() + start, end - start);
        if (segment.empty() || segment == "." || segment == "..") return false;
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    return true;
}

bool simple_tracked_name(const std::string& name) {
    if (name == "/") return true;
    if (name.empty() || name.front() == '/' || name.find('\\') != std::string::npos) return false;
    std::size_t end = name.size();
    if (name.back() == '/') --end;
    if (end == 0) return false;
    std::size_t start = 0;
    while (start < end) {
        const std::size_t slash = name.find('/', start);
        const std::size_t stop = (slash == std::string::npos || slash >= end) ? end : slash;
        const std::string_view segment(name.data() + start, stop - start);
        if (segment.empty() || segment == "." || segment == "..") return false;
        if (stop == end) break;
        start = stop + 1;
    }
    return true;
}
}

fs::path content_path_of(const fs::path& root, const Config& config, const TrackedInfo& info) {
    return root / config.content_dir / (mapped_name(info) + (info.content_ext_value().empty() ? config.content_ext : info.content_ext_value()));
}

fs::path output_path_of(const fs::path& root, const Config& config, const TrackedInfo& info) {
    return root / config.output_dir / (mapped_name(info) + (info.output_ext_value().empty() ? config.output_ext : info.output_ext_value()));
}

fs::path pagination_output_path_of(const fs::path& root, const Config& config, const TrackedInfo& info, std::size_t page) {
    if (page <= 1) return output_path_of(root, config, info);
    const std::string extension = info.output_ext_value().empty() ? config.output_ext : info.output_ext_value();
    if (info.name == "/" || (!info.name.empty() && info.name.back() == '/')) {
        const fs::path primary = output_path_of(root, config, info);
        return primary.parent_path() / (std::to_string(page) + extension);
    }
    const fs::path primary = output_path_of(root, config, info);
    return primary.parent_path() / (primary.stem().generic_string() + "-" + std::to_string(page) + extension);
}

std::string relative_of(const fs::path& root, const fs::path& path) {
    const fs::path normalized = path.lexically_normal();
    const fs::path relative_path = normalized.lexically_relative(root.lexically_normal());
    return relative_path.empty() ? normalized.generic_string() : relative_path.generic_string();
}

bool valid_contract_name(const std::string& name) {
    if (name.empty()) return false;
    if (!(std::isalpha(static_cast<unsigned char>(name[0])) || name[0] == '_')) return false;
    return std::all_of(name.begin() + 1, name.end(), [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
    });
}

bool reserved_contract_name(const std::string& name) {
    static const std::unordered_set<std::string> names = {
        "title", "name", "content-path", "output-path", "template-path",
        "build-timezone", "build-time", "build-UTC-time", "build-date",
        "build-UTC-date", "build-YYYY", "build-YY", "build-OS", "loop"
    };
    return names.count(name) != 0;
}

bool valid_tracked_name(const std::string& name) {
    if (name == "/") return true;
    if (name.empty()) return false;
    const fs::path path(name);
    return !path.is_absolute() && !filesystem::has_parent_component(name);
}

bool load_config(const fs::path& root, Config& config, std::string& error) {
    const fs::path path = root / ".nift/config.json";
    // A root without .nift/config.json is not a Nift project at all; it must
    // never be reported as a config diagnostic (no global config participates).
    if (!filesystem::path_exists(path)) {
        error = "not a Nift project";
        return false;
    }
    json::Document document;
    json::Document empty_config = json::Document::make_object();
    std::string parse_error;
    if (!load_json_file(path, document, parse_error) || !document.is_object()) {
        error = "invalid project config" + (parse_error.empty() ? "" : " (" + parse_error + ")");
        return false;
    }
    // DX2: a tasks-only `.nift/config.json` is accepted for `nift run`; the
    // established project commands keep their `config` object.
    const bool has_config = document.has("config");
    const bool has_tasks = document.has("tasks");
    if ((has_config && !document["config"].is_object()) ||
        (!has_config && !(has_tasks && document["tasks"].is_object()))) {
        error = "invalid project config";
        return false;
    }
    if (!has_config) {
        for (const auto& entry : document.object)
            if (entry.first != "tasks") {
                error = "unknown config key '" + entry.first + "'";
                return false;
            }
    }

    const auto& value = has_config ? document["config"] : empty_config;
    if (!string_field(value, "content-dir", config.content_dir) ||
        !string_field(value, "content-ext", config.content_ext) ||
        !string_field(value, "output-dir", config.output_dir) ||
        !string_field(value, "output-ext", config.output_ext) ||
        !string_field(value, "default-template", config.default_template) ||
        !string_field(value, "incremental-mode", config.incremental_mode)) {
        error = "config string fields must contain JSON strings";
        return false;
    }

    if (config.content_dir.empty()) {
        error = "content-dir must be non-empty";
        return false;
    }
    if (!filesystem::valid_extension(config.content_ext) || !filesystem::valid_extension(config.output_ext)) {
        error = "content-ext and output-ext must begin with '.' and cannot contain path separators";
        return false;
    }

    if (value.has("build-threads")) {
        if (!value["build-threads"].is_number() || !std::isfinite(value["build-threads"].num) ||
            std::floor(value["build-threads"].num) != value["build-threads"].num ||
            value["build-threads"].num < static_cast<double>(std::numeric_limits<int>::min()) ||
            value["build-threads"].num > static_cast<double>(std::numeric_limits<int>::max())) {
            error = "build-threads must be an integer";
            return false;
        }
        config.build_threads = value["build-threads"].as_int();
    }

    config.contracts.clear();
    if (value.has("contracts")) {
        if (!value["contracts"].is_object()) {
            error = "contracts must be an object mapping names to project-relative JSON paths";
            return false;
        }
        for (const auto& entry : value["contracts"].object) {
            const std::string& name = entry.first;
            const auto& source = entry.second;
            if (!valid_contract_name(name)) {
                error = "contract name '" + name + "' must be an identifier using letters, digits and underscores";
                return false;
            }
            if (reserved_contract_name(name)) {
                error = "contract name '" + name + "' conflicts with built-in metadata/reserved bindings";
                return false;
            }
            if (!source.is_string() || source.string.empty()) {
                error = "contract '" + name + "' must map to a non-empty JSON path string";
                return false;
            }
            config.contracts.emplace(name, source.string);
        }
    }

    auto load_source_list = [&](const char* key, std::vector<std::string>& out, const char* ext) -> bool {
        out.clear(); if (!value.has(key)) return true; if (!value[key].is_array()) { error = std::string(key) + " must be an array of paths"; return false; }
        for (const auto& item : value[key].array) { if (!item.is_string() || item.string.empty()) { error = std::string("every ") + key + " entry must be a non-empty path string"; return false; }
            fs::path p=(root/item.string).lexically_normal();
            if(p.extension()!=ext){error=std::string(key)+" entries must use "+ext+": "+item.string;return false;} out.push_back(item.string); } return true; };
    if (!load_source_list("schemas", config.schema_files, ".schema") || !load_source_list("taxonomies", config.taxonomy_files, ".tax")) return false;

    config.minify_exts.clear();
    if (value.has("minify-exts")) {
        if (!value["minify-exts"].is_array()) {
            error = "minify-exts must be an array of extension strings";
            return false;
        }
        for (const auto& item : value["minify-exts"].array) {
            if (!item.is_string() || !filesystem::valid_extension(item.string)) {
                error = "every minify-exts entry must be an extension string beginning with '.'";
                return false;
            }
            minify::Format format;
            if (!minify::format_for_extension(item.string, format)) {
                error = "unsupported minify-exts entry: " + item.string;
                return false;
            }
            std::string normalized_extension = item.string;
            std::transform(normalized_extension.begin(), normalized_extension.end(), normalized_extension.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            config.minify_exts.insert(std::move(normalized_extension));
        }
    }

    if (config.incremental_mode != "modified" && config.incremental_mode != "hash" &&
        config.incremental_mode != "hybrid" && config.incremental_mode != "hybrid-exp") {
        error = "incremental-mode must be modified, hash, hybrid or hybrid-exp (experimental)";
        return false;
    }

    static const std::vector<std::string> hook_keys = {"pre build","post build","pre build -all","post build -all","pre build --auto","post build --auto","pre build --repair","post build --repair"};
    for (const auto& key : hook_keys) if (value.has(key)) { if(!value[key].is_string()||value[key].string.empty()){error="build hook '"+key+"' must be a non-empty .f path string";return false;} config.build_hooks[key]=value[key].string; }

    // feature-site-dx: opt-in strict values and per-kind warning silencing.
    config.strict_values = false;
    if (value.has("strict-values")) {
        if (!value["strict-values"].is_bool()) { error = "strict-values must be true or false"; return false; }
        config.strict_values = value["strict-values"].boolean;
    }
    config.optional_content = false;
    if (value.has("optional-content")) {
        if (!value["optional-content"].is_bool()) { error = "optional-content must be true or false"; return false; }
        config.optional_content = value["optional-content"].boolean;
    }
    config.no_warn.clear();
    if (value.has("no-warn")) {
        if (!value["no-warn"].is_array()) { error = "no-warn must be an array of warning kinds"; return false; }
        for (const auto& item : value["no-warn"].array) {
            const auto& kinds = site_warning_kinds();
            if (!item.is_string() || (item.string != "all" && std::find(kinds.begin(), kinds.end(), item.string) == kinds.end())) {
                error = "unknown no-warn entry (expected all, unknown-directive, path-outside-output or unknown-value)";
                return false;
            }
            config.no_warn.insert(item.string);
        }
    }

    // DX2: named task command strings. A task's command is interpreted by the
    // platform shell from the project root; forwarded arguments are appended
    // shell-quoted by the CLI, so they never become shell syntax.
    config.tasks.clear();
    const bool config_tasks = value.has("tasks");
    const bool top_tasks = document.has("tasks");
    if (config_tasks && top_tasks) {
        error = "tasks must be declared either in the config object or at the top level, not both";
        return false;
    }
    const json::Document* task_table = config_tasks ? &value["tasks"]
        : (top_tasks ? &document["tasks"] : nullptr);
    if (task_table != nullptr) {
        if (!task_table->is_object()) {
            error = "tasks must be an object mapping names to command strings";
            return false;
        }
        for (const auto& entry : task_table->object) {
            const std::string& name = entry.first;
            const auto& command = entry.second;
            if (name.empty() || std::any_of(name.begin(), name.end(), [](unsigned char c) {
                    return c < 0x20 || c == 0x7f;
                })) {
                error = "task names must be non-empty and cannot contain control characters";
                return false;
            }
            if (!command.is_string() || command.string.empty()) {
                error = "task '" + name + "' must have a non-empty command string";
                return false;
            }
            if (command.string.find('\0') != std::string::npos) {
                error = "task '" + name + "' command cannot contain a NUL byte";
                return false;
            }
            bool has_word = false;
            for (std::size_t k = 0; k < command.string.size(); ++k) {
                const unsigned char c = static_cast<unsigned char>(command.string[k]);
                if (std::isspace(c)) continue;
                if (c == '\\' && k + 1 < command.string.size() && command.string[k + 1] == '\n') {
                    ++k; continue;
                }
                has_word = true; break;
            }
            if (!has_word) {
                error = "task '" + name + "' must contain a command";
                return false;
            }
            config.tasks[name] = command.string;
        }
    }

    // Unknown config keys fail loudly, exactly like the CLI: a project must
    // never believe a setting is honoured when it is not.
    static const std::unordered_set<std::string> known_config_keys = {
        "content-dir", "content-ext", "output-dir", "output-ext",
        "default-template", "incremental-mode", "build-threads",
        "contracts", "minify-exts", "schemas", "taxonomies", "strict-values", "optional-content", "no-warn", "tasks",
        "pre build", "post build", "pre build -all", "post build -all", "pre build --auto", "post build --auto", "pre build --repair", "post build --repair",
    };
    for (const auto& entry : value.object) {
        if (!known_config_keys.count(entry.first)) {
            error = "unknown config key '" + entry.first + "'";
            return false;
        }
    }
    return true;
}


namespace {
// Fast path for the overwhelmingly common simple tracked.json shape:
// {"tracked":[{"name":"...","title":"...","template":"..."}, ...]}.
// Any other field, nesting, malformed syntax or non-simple spelling returns
// false and the complete generic JSON path below handles it unchanged.
class SimpleTrackedParser {
public:
    explicit SimpleTrackedParser(std::string_view input) : s_(input) {}
    bool parse(const fs::path& root, const Config& config, std::vector<TrackedInfo>& tracked,
               std::string& fast_content_dir, std::string& fast_output_dir, bool fast_dirs) {
        skip();
        if (!take('{')) return false;
        skip();
        std::string key;
        if (!string(key) || !take(':') || key != "tracked") return false;
        skip();
        if (!take('[')) return false;
        skip();
        if (take(']')) { skip(); return take('}') && at_end(); }
        while (true) {
            skip();
            if (!take('{')) return false;
            std::string name, title, template_path;
            bool have_name = false, have_title = false, have_template = false;
            skip();
            if (take('}')) return false;
            while (true) {
                skip();
                std::string field;
                if (!string(field) || !take(':')) return false;
                skip();
                if (field == "name") { if (!string(name)) return false; have_name = true; }
                else if (field == "title") { if (!string(title)) return false; have_title = true; }
                else if (field == "template") { if (!string(template_path)) return false; have_template = true; }
                else return false;
                skip();
                if (take('}')) break;
                if (!take(',')) return false;
            }
            if (!have_name || !have_title || !have_template) return false;
            if (!valid_tracked_name(name) || !simple_tracked_name(name)) return false;
            if (!template_path.empty() && !simple_relative_string(template_path)) return false;
            TrackedInfo info{std::move(name), std::move(title), std::move(template_path), {}};
            if (!info.template_path.empty()) {
                bool conflict = false;
                if (fast_dirs && simple_tracked_name(info.name) && simple_relative_string(info.template_path)) {
                    const std::string mapped = mapped_name(info);
                    conflict = fast_content_dir + mapped + config.content_ext == info.template_path ||
                               fast_output_dir + mapped + config.output_ext == info.template_path;
                } else {
                    const fs::path content = content_path_of(root, config, info).lexically_normal();
                    const fs::path output = output_path_of(root, config, info).lexically_normal();
                    const fs::path templ = (root / info.template_path).lexically_normal();
                    conflict = content == templ || output == templ;
                }
                if (conflict) return false;
            }
            tracked.emplace_back(std::move(info));
            skip();
            if (take(']')) break;
            if (!take(',')) return false;
        }
        skip();
        if (!take('}')) return false;
        skip();
        return at_end();
    }
    bool parse_single(const fs::path& root, const Config& config, TrackedInfo& out,
                      const std::string& fast_content_dir, const std::string& fast_output_dir, bool fast_dirs) {
        skip();
        if (!take('{')) return false;
        std::string name, title, template_path;
        bool have_name = false, have_title = false, have_template = false;
        skip();
        if (take('}')) return false;
        while (true) {
            skip();
            std::string field;
            if (!string(field) || !take(':')) return false;
            skip();
            if (field == "name") { if (!string(name)) return false; have_name = true; }
            else if (field == "title") { if (!string(title)) return false; have_title = true; }
            else if (field == "template") { if (!string(template_path)) return false; have_template = true; }
            else return false;
            skip();
            if (take('}')) break;
            if (!take(',')) return false;
        }
        if (!have_name || !have_title || !have_template) return false;
        if (!valid_tracked_name(name) || !simple_tracked_name(name)) return false;
        if (!template_path.empty() && !simple_relative_string(template_path)) return false;
        TrackedInfo info{std::move(name), std::move(title), std::move(template_path), {}};
        if (!info.template_path.empty()) {
            bool conflict = false;
            if (fast_dirs && simple_tracked_name(info.name) && simple_relative_string(info.template_path)) {
                const std::string mapped = mapped_name(info);
                conflict = fast_content_dir + mapped + config.content_ext == info.template_path ||
                           fast_output_dir + mapped + config.output_ext == info.template_path;
            } else {
                const fs::path content = content_path_of(root, config, info).lexically_normal();
                const fs::path output = output_path_of(root, config, info).lexically_normal();
                const fs::path templ = (root / info.template_path).lexically_normal();
                conflict = content == templ || output == templ;
            }
            if (conflict) return false;
        }
        out = std::move(info);
        skip();
        return at_end();
    }
private:
    std::string_view s_;
    std::size_t p_ = 0;
    bool at_end() const { return p_ == s_.size(); }
    void skip() { while (p_ < s_.size() && (s_[p_] == ' ' || s_[p_] == '\n' || s_[p_] == '\r' || s_[p_] == '\t')) ++p_; }
    bool take(char c) { if (p_ < s_.size() && s_[p_] == c) { ++p_; return true; } return false; }
    static int hex(char c) {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    }
    static void utf8(std::string& out, unsigned cp) {
        if (cp <= 0x7F) out.push_back(static_cast<char>(cp));
        else if (cp <= 0x7FF) { out.push_back(static_cast<char>(0xC0 | (cp >> 6))); out.push_back(static_cast<char>(0x80 | (cp & 0x3F))); }
        else if (cp <= 0xFFFF) { out.push_back(static_cast<char>(0xE0 | (cp >> 12))); out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F))); out.push_back(static_cast<char>(0x80 | (cp & 0x3F))); }
        else { out.push_back(static_cast<char>(0xF0 | (cp >> 18))); out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F))); out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F))); out.push_back(static_cast<char>(0x80 | (cp & 0x3F))); }
    }
    bool hex4(unsigned& cp) {
        if (p_ + 4 > s_.size()) return false;
        cp = 0;
        for (int i = 0; i < 4; ++i) { int d = hex(s_[p_++]); if (d < 0) return false; cp = (cp << 4) | static_cast<unsigned>(d); }
        return true;
    }
    bool string(std::string& out) {
        if (!take('"')) return false;
        out.clear();
        while (p_ < s_.size()) {
            unsigned char c = static_cast<unsigned char>(s_[p_++]);
            if (c == '"') return true;
            if (c == '\\') {
                if (p_ >= s_.size()) return false;
                char e = s_[p_++];
                switch (e) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        unsigned cp = 0;
                        if (!hex4(cp)) return false;
                        if (cp >= 0xD800 && cp <= 0xDBFF) {
                            if (p_ + 2 > s_.size() || s_[p_] != '\\' || s_[p_ + 1] != 'u') return false;
                            p_ += 2; unsigned low = 0;
                            if (!hex4(low) || low < 0xDC00 || low > 0xDFFF) return false;
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                        } else if (cp >= 0xDC00 && cp <= 0xDFFF) return false;
                        utf8(out, cp); break;
                    }
                    default: return false;
                }
            } else if (c < 0x20) return false;
            else out.push_back(static_cast<char>(c));
        }
        return false;
    }
};

static std::size_t large_project_threshold() {
    static const std::size_t value = [] {
        const char* setting = std::getenv("NIFT_INFO_PACK_THRESHOLD");
        if (setting && *setting) {
            char* end = nullptr; unsigned long parsed = std::strtoul(setting, &end, 10);
            if (end && *end == '\0' && parsed > 0) return static_cast<std::size_t>(parsed);
        }
        return static_cast<std::size_t>(20000);
    }();
    return value;
}
static std::uint64_t tracked_config_hash(const Config& config) {
    std::string blob = config.content_dir + "\x1f" + config.output_dir + "\x1f" + config.content_ext + "\x1f" + config.output_ext + "\x1f" + config.default_template + "\x1f" + (config.optional_content ? "1" : "0");
    return filesystem::hash_bytes(blob);
}
static bool tracked_entry_cacheable(const TrackedInfo& info) {
    return !info.type_value() && !info.frontmatter_value() && info.content_ext_value().empty() && info.output_ext_value().empty() &&
           !info.minify_value().has_value() && !info.paginate_value().has_value() && info.build_hooks_value().empty() &&
           info.pipeline().depends.empty() && info.pipeline().discovered_hooks.empty();
}
static constexpr char kTrackedCacheMagic[16] = {'N','I','F','T','T','R','K','2','\0','\0','\0','\0','\0','\0','\0','\0'};

constexpr std::uint32_t kTrackedCacheVersionV2 = 2;
constexpr std::uint32_t kTrackedCacheVersionV5 = 5;
constexpr std::size_t kTrackedCacheV2HeaderSize = 64;
constexpr std::size_t kTrackedCacheV3HeaderSize = 128;

struct SourceStamp {
    std::uint64_t size = 0;
    std::int64_t mtime_seconds = 0;
    std::uint32_t mtime_nanoseconds = 0;
    std::int64_t ctime_seconds = 0;
    std::uint32_t ctime_nanoseconds = 0;
    bool valid = false;
};

SourceStamp source_stamp_of(const fs::path& path) {
#ifndef _WIN32
    struct stat st{};
    if (::stat(path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) return {};
    SourceStamp stamp;
    stamp.size = static_cast<std::uint64_t>(st.st_size);
#ifdef __APPLE__
    stamp.mtime_seconds = static_cast<std::int64_t>(st.st_mtimespec.tv_sec);
    stamp.mtime_nanoseconds = static_cast<std::uint32_t>(st.st_mtimespec.tv_nsec);
    stamp.ctime_seconds = static_cast<std::int64_t>(st.st_ctimespec.tv_sec);
    stamp.ctime_nanoseconds = static_cast<std::uint32_t>(st.st_ctimespec.tv_nsec);
#else
    stamp.mtime_seconds = static_cast<std::int64_t>(st.st_mtim.tv_sec);
    stamp.mtime_nanoseconds = static_cast<std::uint32_t>(st.st_mtim.tv_nsec);
    stamp.ctime_seconds = static_cast<std::int64_t>(st.st_ctim.tv_sec);
    stamp.ctime_nanoseconds = static_cast<std::uint32_t>(st.st_ctim.tv_nsec);
#endif
    stamp.valid = true;
    return stamp;
#else
    (void)path;
    return {};
#endif
}

bool same_source_stamp(const SourceStamp& a, const SourceStamp& b) {
    return a.valid && b.valid && a.size == b.size &&
        a.mtime_seconds == b.mtime_seconds && a.mtime_nanoseconds == b.mtime_nanoseconds &&
        a.ctime_seconds == b.ctime_seconds && a.ctime_nanoseconds == b.ctime_nanoseconds;
}

std::uint64_t tracked_fast_hash(const char* data, std::size_t size);
constexpr std::uint64_t kSourceDigestChunkSize = 1ull << 20;

std::uint64_t source_digest_combine(const std::vector<std::uint64_t>& hashes) {
    std::uint64_t h = filesystem::kHashBytesSeed;
    for (const std::uint64_t value : hashes)
        h = filesystem::hash_bytes_update(h, &value, sizeof(value));
    return h;
}

std::uint64_t source_digest_from_bytes(const char* data, std::size_t size) {
    const std::size_t chunks = size == 0 ? 0 : (size + kSourceDigestChunkSize - 1) / kSourceDigestChunkSize;
    std::vector<std::uint64_t> hashes(chunks);
    for (std::size_t i = 0; i < chunks; ++i) {
        const std::size_t offset = i * static_cast<std::size_t>(kSourceDigestChunkSize);
        const std::size_t length = std::min<std::size_t>(static_cast<std::size_t>(kSourceDigestChunkSize), size - offset);
        hashes[i] = tracked_fast_hash(data + offset, length);
    }
    return source_digest_combine(hashes);
}

std::uint64_t source_digest_from_file(const fs::path& path, std::uint64_t size) {
#ifndef _WIN32
    if (size > static_cast<std::uint64_t>(std::numeric_limits<off_t>::max())) return 0;
    const std::uint64_t chunks = size == 0 ? 0 : (size + kSourceDigestChunkSize - 1) / kSourceDigestChunkSize;
    if (chunks > (1ull << 24)) return 0;
    int fd;
    do fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    while (fd < 0 && errno == EINTR);
    if (fd < 0) return 0;
    std::vector<std::uint64_t> hashes(static_cast<std::size_t>(chunks));
    auto read_chunk = [&](std::size_t index, char* buffer) -> bool {
        const std::uint64_t offset = static_cast<std::uint64_t>(index) * kSourceDigestChunkSize;
        const std::size_t length = static_cast<std::size_t>(
            std::min<std::uint64_t>(kSourceDigestChunkSize, size - offset));
        std::size_t got = 0;
        while (got < length) {
            const ssize_t n = ::pread(fd, buffer + got, length - got, static_cast<off_t>(offset + got));
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return false;
            got += static_cast<std::size_t>(n);
        }
        hashes[index] = tracked_fast_hash(buffer, length);
        return true;
    };
    bool ok = true;
    const unsigned hardware = std::max(1u, std::thread::hardware_concurrency());
    const std::size_t threads = chunks <= 1 ? 1 : std::min<std::size_t>(
        {static_cast<std::size_t>(hardware), static_cast<std::size_t>(8), static_cast<std::size_t>(chunks)});
    if (threads <= 1) {
        std::vector<char> buffer(static_cast<std::size_t>(std::min<std::uint64_t>(kSourceDigestChunkSize, std::max<std::uint64_t>(size, 1))));
        for (std::size_t i = 0; i < chunks && ok; ++i) ok = read_chunk(i, buffer.data());
    } else {
        std::atomic<std::size_t> next{0};
        std::atomic<bool> failed{false};
        std::vector<std::thread> workers;
        workers.reserve(threads);
        for (std::size_t t = 0; t < threads; ++t) {
            workers.emplace_back([&] {
                std::vector<char> buffer(static_cast<std::size_t>(kSourceDigestChunkSize));
                while (!failed.load(std::memory_order_relaxed)) {
                    const std::size_t index = next.fetch_add(1, std::memory_order_relaxed);
                    if (index >= chunks) break;
                    if (!read_chunk(index, buffer.data())) {
                        failed.store(true, std::memory_order_relaxed);
                        break;
                    }
                }
            });
        }
        for (auto& worker : workers) worker.join();
        ok = !failed.load();
    }
    ::close(fd);
    if (!ok) return 0;
    return source_digest_combine(hashes);
#else
    (void)path; (void)size; return 0;
#endif
}

namespace {
constexpr std::uint64_t kTrackedValidationRaceWindowNs = 2'000'000'000ull;
constexpr char kTrackedValidationMagic[8] = {'N','I','F','T','V','A','L','1'};
struct TrackedValidationWitness {
    std::uint64_t source_digest = 0;
    std::uint64_t source_size = 0;
    std::int64_t mtime_seconds = 0;
    std::uint32_t mtime_nanoseconds = 0;
    std::int64_t ctime_seconds = 0;
    std::uint32_t ctime_nanoseconds = 0;
    std::uint64_t validated_at_ns = 0;
    bool valid = false;
};
std::uint64_t current_unix_ns() {
    const auto now = std::chrono::system_clock::now().time_since_epoch();
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now).count();
    return ns > 0 ? static_cast<std::uint64_t>(ns) : 0;
}
std::uint64_t stamp_latest_ns(const SourceStamp& stamp) {
    auto to_ns = [](std::int64_t seconds, std::uint32_t nanoseconds) -> std::uint64_t {
        if (seconds < 0) return 0;
        return static_cast<std::uint64_t>(seconds) * 1000000000ull + nanoseconds;
    };
    return std::max(to_ns(stamp.mtime_seconds, stamp.mtime_nanoseconds),
                    to_ns(stamp.ctime_seconds, stamp.ctime_nanoseconds));
}
fs::path tracked_validation_path(const fs::path& root) {
    return root / ".nift/public/tracked-validation.bin";
}
TrackedValidationWitness read_tracked_validation(const fs::path& root) {
    TrackedValidationWitness out;
    auto bytes = filesystem::read_file_checked(tracked_validation_path(root));
    if (!bytes || bytes->size() != 64 || std::memcmp(bytes->data(), kTrackedValidationMagic, 8) != 0) return out;
    const char* p = bytes->data();
    auto get64 = [&](std::size_t at) { std::uint64_t v = 0; std::memcpy(&v, p + at, 8); return v; };
    auto get32 = [&](std::size_t at) { std::uint32_t v = 0; std::memcpy(&v, p + at, 4); return v; };
    auto geti64 = [&](std::size_t at) { std::int64_t v = 0; std::memcpy(&v, p + at, 8); return v; };
    out.source_digest = get64(8);
    out.source_size = get64(16);
    out.mtime_seconds = geti64(24);
    out.mtime_nanoseconds = get32(32);
    out.ctime_seconds = geti64(40);
    out.ctime_nanoseconds = get32(48);
    out.validated_at_ns = get64(56);
    out.valid = true;
    return out;
}
void write_tracked_validation(const fs::path& root, std::uint64_t digest, const SourceStamp& stamp, std::uint64_t validated_at_ns) {
    std::string bytes(64, '\0');
    std::memcpy(bytes.data(), kTrackedValidationMagic, 8);
    auto put64 = [&](std::size_t at, std::uint64_t v) { std::memcpy(bytes.data() + at, &v, 8); };
    auto put32 = [&](std::size_t at, std::uint32_t v) { std::memcpy(bytes.data() + at, &v, 4); };
    auto puti64 = [&](std::size_t at, std::int64_t v) { std::memcpy(bytes.data() + at, &v, 8); };
    put64(8, digest);
    put64(16, stamp.size);
    puti64(24, stamp.mtime_seconds);
    put32(32, stamp.mtime_nanoseconds);
    puti64(40, stamp.ctime_seconds);
    put32(48, stamp.ctime_nanoseconds);
    put64(56, validated_at_ns);
    (void)filesystem::write_file(tracked_validation_path(root), bytes);
}
bool witness_matches(const TrackedValidationWitness& witness, const SourceStamp& stamp, std::uint64_t digest) {
    return witness.valid && witness.source_digest == digest && witness.source_size == stamp.size &&
           witness.mtime_seconds == stamp.mtime_seconds && witness.mtime_nanoseconds == stamp.mtime_nanoseconds &&
           witness.ctime_seconds == stamp.ctime_seconds && witness.ctime_nanoseconds == stamp.ctime_nanoseconds;
}
} // namespace

std::uint64_t tracked_name_hash(std::string_view value) {
    std::uint64_t h = 1469598103934665603ull;
    for (const unsigned char c : value) { h ^= c; h *= 1099511628211ull; }
    return h;
}

std::uint64_t align8_tracked(std::uint64_t value) { return (value + 7ull) & ~7ull; }

std::uint64_t tracked_record_checksum(std::uint32_t nl, std::uint32_t tl, std::uint32_t template_id,
                                      const char* name, const char* title, std::string_view templ) {
    std::uint64_t h = filesystem::kHashBytesSeed;
    h = filesystem::hash_bytes_update(h, &nl, sizeof(nl));
    h = filesystem::hash_bytes_update(h, &tl, sizeof(tl));
    h = filesystem::hash_bytes_update(h, &template_id, sizeof(template_id));
    if (nl) h = filesystem::hash_bytes_update(h, name, nl);
    if (tl) h = filesystem::hash_bytes_update(h, title, tl);
    const std::uint64_t tlen = templ.size();
    h = filesystem::hash_bytes_update(h, &tlen, sizeof(tlen));
    if (tlen) h = filesystem::hash_bytes_update(h, templ.data(), templ.size());
    return h;
}

// Multi-lane 64-bit hash for large derived-cache payloads/indexes. Four
// independent lanes hide multiply latency and keep full-digest validation
// memory-bandwidth-bound rather than dependency-chain-bound. The full-file v2
// checksum keeps its historical bytewise FNV; V5 derived files use this hash.
std::uint64_t tracked_fast_hash(const char* data, std::size_t size) {
    constexpr std::uint64_t p1 = 11400714785074694791ull;
    constexpr std::uint64_t p2 = 14029467366897019727ull;
    constexpr std::uint64_t p3 = 1609587929392839161ull;
    constexpr std::uint64_t p4 = 9650029242287828579ull;
    constexpr std::uint64_t p5 = 2870177450012600261ull;
    auto rotl = [](std::uint64_t v, unsigned n) { return (v << n) | (v >> (64 - n)); };
    auto read64 = [](const unsigned char* p) {
        std::uint64_t v = 0;
        std::memcpy(&v, p, sizeof(v));
        return v;
    };
    auto round = [&](std::uint64_t acc, std::uint64_t input) {
        return rotl(acc + input * p2, 31) * p1;
    };
    const unsigned char* p = reinterpret_cast<const unsigned char*>(data);
    const unsigned char* const end = p + size;
    std::uint64_t h = filesystem::kHashBytesSeed;
    if (size >= 32) {
        std::uint64_t v1 = h + p1 + p2;
        std::uint64_t v2 = h + p2;
        std::uint64_t v3 = h;
        std::uint64_t v4 = h - p1;
        const unsigned char* const limit = end - 32;
        do {
            v1 = round(v1, read64(p)); p += 8;
            v2 = round(v2, read64(p)); p += 8;
            v3 = round(v3, read64(p)); p += 8;
            v4 = round(v4, read64(p)); p += 8;
        } while (p <= limit);
        h = rotl(v1, 1) + rotl(v2, 7) + rotl(v3, 12) + rotl(v4, 18);
        h = (h ^ round(0, v1)) * p1 + p4;
        h = (h ^ round(0, v2)) * p1 + p4;
        h = (h ^ round(0, v3)) * p1 + p4;
        h = (h ^ round(0, v4)) * p1 + p4;
    } else {
        h += p5;
    }
    h += static_cast<std::uint64_t>(size);
    while (p + 8 <= end) {
        const std::uint64_t k = round(0, read64(p));
        h ^= k;
        h = rotl(h, 27) * p1 + p4;
        p += 8;
    }
    if (p + 4 <= end) {
        std::uint32_t v = 0;
        std::memcpy(&v, p, sizeof(v));
        h ^= static_cast<std::uint64_t>(v) * p1;
        h = rotl(h, 23) * p2 + p3;
        p += 4;
    }
    while (p < end) {
        h ^= static_cast<std::uint64_t>(*p++) * p5;
        h = rotl(h, 11) * p1;
    }
    h ^= h >> 33;
    h *= p2;
    h ^= h >> 29;
    h *= p3;
    h ^= h >> 32;
    return h;
}

// Streaming form of tracked_fast_hash. Produces the exact same value for any
// chunking of the same byte stream and total size; used by the tracked-cache
// writer so its payload checksum agrees with the full-file reader.
struct TrackedFastHasher {
    static constexpr std::uint64_t p1 = 11400714785074694791ull;
    static constexpr std::uint64_t p2 = 14029467366897019727ull;
    static constexpr std::uint64_t p3 = 1609587929392839161ull;
    static constexpr std::uint64_t p4 = 9650029242287828579ull;
    static constexpr std::uint64_t p5 = 2870177450012600261ull;
    static std::uint64_t rotl(std::uint64_t v, unsigned n) { return (v << n) | (v >> (64 - n)); }
    static std::uint64_t round(std::uint64_t acc, std::uint64_t input) {
        return rotl(acc + input * p2, 31) * p1;
    }
    explicit TrackedFastHasher(std::uint64_t size) : total(size), big(size >= 32) {
        const std::uint64_t seed = filesystem::kHashBytesSeed;
        if (big) {
            v1 = seed + p1 + p2; v2 = seed + p2; v3 = seed; v4 = seed - p1;
        } else {
            h = seed + p5;
        }
    }
    void feed(const char* data, std::size_t size) {
        const auto* p = reinterpret_cast<const unsigned char*>(data);
        if (!big) {
            if (size) { std::memcpy(buffer + buffered, p, size); buffered += size; }
            return;
        }
        while (size) {
            const std::size_t take = std::min<std::size_t>(size, 32 - buffered);
            std::memcpy(buffer + buffered, p, take);
            buffered += take; p += take; size -= take;
            if (buffered == 32) {
                auto word = [](const unsigned char* q) { std::uint64_t v = 0; std::memcpy(&v, q, 8); return v; };
                v1 = round(v1, word(buffer)); v2 = round(v2, word(buffer + 8));
                v3 = round(v3, word(buffer + 16)); v4 = round(v4, word(buffer +24));
                buffered = 0;
            }
        }
    }
    std::uint64_t finish() const {
        std::uint64_t out;
        if (big) {
            out = rotl(v1, 1) + rotl(v2, 7) + rotl(v3, 12) + rotl(v4, 18);
            out = (out ^ round(0, v1)) * p1 + p4;
            out = (out ^ round(0, v2)) * p1 + p4;
            out = (out ^ round(0, v3)) * p1 + p4;
            out = (out ^ round(0, v4)) * p1 + p4;
        } else {
            out = h;
        }
        out += total;
        const unsigned char* p = buffer;
        const unsigned char* const end = buffer + buffered;
        while (p + 8 <= end) {
            std::uint64_t word = 0; std::memcpy(&word, p, 8);
            out ^= round(0, word);
            out = rotl(out, 27) * p1 + p4;
            p += 8;
        }
        if (p + 4 <= end) {
            std::uint32_t v = 0; std::memcpy(&v, p, 4);
            out ^= static_cast<std::uint64_t>(v) * p1;
            out = rotl(out, 23) * p2 + p3;
            p += 4;
        }
        while (p < end) {
            out ^= static_cast<std::uint64_t>(*p++) * p5;
            out = rotl(out, 11) * p1;
        }
        out ^= out >> 33; out *= p2;
        out ^= out >> 29; out *= p3;
        out ^= out >> 32;
        return out;
    }
    std::uint64_t total = 0;
    bool big = false;
    std::uint64_t v1 = 0, v2 = 0, v3 = 0, v4 = 0, h = 0;
    unsigned char buffer[32]{};
    std::size_t buffered = 0;
};

std::uint64_t tracked_index_block_checksum(const char* hashes, const char* indices, std::size_t records) {
    const std::uint64_t h = tracked_fast_hash(hashes, records * sizeof(std::uint64_t));
    const std::uint64_t ih = tracked_fast_hash(indices, records * sizeof(std::uint32_t));
    return h ^ (ih + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2));
}


static unsigned long long current_process_id_for_temp() {
#ifdef _WIN32
    return static_cast<unsigned long long>(GetCurrentProcessId());
#else
    return static_cast<unsigned long long>(::getpid());
#endif
}

static bool write_tracked_cache(const fs::path& root, std::uint64_t source_size, std::uint64_t source_hash,
                                std::uint64_t config_hash, const std::vector<TrackedInfo>& tracked,
                                const SourceStamp& stamp, std::uint64_t source_digest);

static bool sidecar_cache_all_empty_unchanged(const fs::path& root, const std::vector<TrackedInfo>& tracked,
                                              const Config& config, const std::string& fast_content_dir) {
    auto bytes = filesystem::read_file_checked(root / ".nift/public/sidecar-cache.bin");
    if (!bytes || bytes->size() < 16) return false;
    const std::string& data = *bytes;
    if (data.compare(0, 8, "NIFTS1\0\0", 8) != 0) return false;
    std::size_t pos = 8;
    auto read32 = [&](std::uint32_t& v) -> bool {
        if (pos + 4 > data.size()) return false;
        std::memcpy(&v, data.data() + pos, 4); pos += 4; return true;
    };
    auto read64 = [&](std::uint64_t& v) -> bool {
        if (pos + 8 > data.size()) return false;
        std::memcpy(&v, data.data() + pos, 8); pos += 8; return true;
    };
    std::uint32_t version = 0, count = 0;
    if (!read32(version) || !read32(count) || version != 1) return false;
    struct CachedDir { std::int64_t sec; std::uint32_t nsec; std::uint32_t names; };
    std::unordered_map<std::string_view, CachedDir> cache;
    cache.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        std::uint32_t path_len = 0;
        if (!read32(path_len) || path_len == 0 || path_len > 65536 || pos + path_len > data.size()) return false;
        const std::string_view parent(data.data() + pos, path_len); pos += path_len;
        std::uint64_t sec = 0; std::uint32_t nsec = 0, names = 0;
        if (!read64(sec) || !read32(nsec) || !read32(names) || names > 10000) return false;
        for (std::uint32_t j = 0; j < names; ++j) {
            std::uint32_t len = 0;
            if (!read32(len) || len == 0 || len > 4096 || pos + len > data.size()) return false;
            pos += len;
        }
        cache.emplace(parent, CachedDir{static_cast<std::int64_t>(sec), nsec, names});
    }
    if (pos != data.size()) return false;
    auto check_range = [&](std::size_t start, std::size_t stride) -> bool {
        std::string key;
        key.reserve(fast_content_dir.size() + 256);
        std::string full;
        full.reserve(root.native().size() + 256);
        // Many tracked pages can share a content parent (especially with
        // optional-content projects where the content directory does not
        // exist). Verify each distinct parent once per worker instead of
        // stat()/openat()ing the same missing directory for every page.
        std::unordered_map<std::string, bool> parent_checked;
        for (std::size_t i = start; i < tracked.size(); i += stride) {
            const auto& info = tracked[i];
            key.assign(fast_content_dir);
            if (info.name == "/") key += "index";
            else {
                key += info.name;
                if (!info.name.empty() && info.name.back() == '/') key += "index";
            }
            key += info.content_ext_value().empty() ? config.content_ext : info.content_ext_value();
            const std::size_t slash = key.find_last_of('/');
            if (slash == std::string::npos) key.assign(".");
            else key.resize(slash);
            const auto found = cache.find(std::string_view(key));
            if (found == cache.end() || found->second.names != 0) return false;
            const auto checked = parent_checked.find(key);
            if (checked != parent_checked.end()) {
                if (checked->second) continue;
                return false;
            }
#ifndef _WIN32
            full.assign(root.native());
            if (!full.empty() && full.back() != '/') full.push_back('/');
            full += key;
            const auto status = filesystem::dependency_status_native(full.c_str());
#else
            const auto status = filesystem::dependency_status(root / fs::path(key));
#endif
            if (!status.exists) {
                const bool absent = !status.error || status.error.value() == ENOENT || status.error.value() == ENOTDIR;
                if (!absent || found->second.sec != 0 || found->second.nsec != 0) { parent_checked.emplace(key, false); return false; }
                parent_checked.emplace(key, true);
                continue;
            }
            if (status.error || (found->second.sec == 0 && found->second.nsec == 0) ||
                status.mtime.seconds != found->second.sec || status.mtime.nanoseconds != found->second.nsec) { parent_checked.emplace(key, false); return false; }
            parent_checked.emplace(key, true);
        }
        return true;
    };
    const unsigned hardware = std::max(1u, std::thread::hardware_concurrency());
    const std::size_t stride = tracked.size() >= large_project_threshold() ? std::min<std::size_t>(hardware, 8) : 1;
    if (stride == 1) return check_range(0, 1);
    std::atomic<bool> ok{true};
    std::vector<std::thread> workers;
    workers.reserve(stride);
    for (std::size_t t = 0; t < stride; ++t) {
        workers.emplace_back([&, t] {
            if (ok.load(std::memory_order_relaxed) && !check_range(t, stride))
                ok.store(false, std::memory_order_relaxed);
        });
    }
    for (auto& worker : workers) worker.join();
    return ok.load();
}

static bool write_tracked_cache(const fs::path& root, std::uint64_t source_size, std::uint64_t source_hash,
                                std::uint64_t config_hash, const std::vector<TrackedInfo>& tracked,
                                const SourceStamp& stamp, std::uint64_t source_digest) {
    if (tracked.size() < large_project_threshold() || tracked.size() > (1ull << 27)) return false;
    for (const auto& info : tracked) if (!tracked_entry_cacheable(info)) return false;
    std::unordered_map<std::string, std::uint32_t> templates;
    std::vector<std::string_view> template_list;
    std::vector<std::uint32_t> template_ids;
    template_ids.reserve(tracked.size());
    for (const auto& info : tracked) {
        const auto found = templates.find(info.template_path);
        if (found != templates.end()) { template_ids.push_back(found->second); continue; }
        if (template_list.size() >= (1ull << 20)) return false;
        const std::uint32_t id = static_cast<std::uint32_t>(template_list.size());
        templates.emplace(info.template_path, id);
        template_list.emplace_back(info.template_path);
        template_ids.push_back(id);
    }
    const std::uint32_t count = static_cast<std::uint32_t>(tracked.size());
    const std::uint32_t template_count = static_cast<std::uint32_t>(template_list.size());
    std::uint64_t records_size = 0;
    for (std::size_t i = 0; i < tracked.size(); ++i) {
        const auto& info = tracked[i];
        if (info.name.size() > (1u << 20) || info.title.size() > (1u << 22)) return false;
        records_size += 12 + info.name.size() + info.title.size();
    }
    if (records_size >= (1ull << 32)) return false;
    const std::uint64_t payload_start = kTrackedCacheV3HeaderSize;
    const std::uint64_t template_offsets_offset = payload_start;
    const std::uint64_t template_offsets_size = (static_cast<std::uint64_t>(template_count) + 1) * sizeof(std::uint32_t);
    const std::uint64_t template_blob_offset = template_offsets_offset + template_offsets_size;
    std::uint64_t template_blob_size = 0;
    std::vector<std::uint32_t> template_offsets;
    template_offsets.reserve(static_cast<std::size_t>(template_count) + 1);
    for (const auto value : template_list) {
        template_offsets.push_back(static_cast<std::uint32_t>(template_blob_size));
        template_blob_size += value.size();
    }
    if (template_blob_size >= (1ull << 32)) return false;
    template_offsets.push_back(static_cast<std::uint32_t>(template_blob_size));
    const std::uint64_t records_offset = align8_tracked(template_blob_offset + template_blob_size);
    const std::uint64_t record_offsets_offset = align8_tracked(records_offset + records_size);
    const std::uint64_t record_offsets_size = (static_cast<std::uint64_t>(count) + 1) * sizeof(std::uint32_t);
    const std::uint64_t record_checksums_offset = align8_tracked(record_offsets_offset + record_offsets_size);
    const std::uint64_t index_offset = align8_tracked(record_checksums_offset + static_cast<std::uint64_t>(count) * sizeof(std::uint64_t));
    const std::uint64_t index_hashes_size = static_cast<std::uint64_t>(count) * sizeof(std::uint64_t);
    constexpr std::uint32_t kIndexBlockRecords = 64;
    const std::uint64_t index_block_count = (static_cast<std::uint64_t>(count) + kIndexBlockRecords - 1) / kIndexBlockRecords;
    const std::uint64_t index_block_checksums_offset = index_offset + index_hashes_size;
    const std::uint64_t index_block_checksums_size = index_block_count * sizeof(std::uint64_t);
    const std::uint64_t index_indices_offset = index_block_checksums_offset + index_block_checksums_size;
    const std::uint64_t index_indices_size = static_cast<std::uint64_t>(count) * sizeof(std::uint32_t);
    const std::uint64_t total_size = index_indices_offset + index_indices_size;

    std::vector<std::uint32_t> record_offsets;
    std::vector<std::uint64_t> record_checksums;
    record_offsets.reserve(static_cast<std::size_t>(count) + 1);
    record_checksums.reserve(count);
    std::vector<std::pair<std::uint64_t, std::uint32_t>> index_entries;
    index_entries.reserve(count);
    std::uint32_t offset = 0;
    for (std::size_t i = 0; i < tracked.size(); ++i) {
        record_offsets.push_back(offset);
        const auto& info = tracked[i];
        const std::uint32_t nl = static_cast<std::uint32_t>(info.name.size());
        const std::uint32_t tl = static_cast<std::uint32_t>(info.title.size());
        record_checksums.push_back(tracked_record_checksum(nl, tl, template_ids[i],
            info.name.data(), info.title.data(), info.template_path));
        offset += static_cast<std::uint32_t>(12 + info.name.size() + info.title.size());
        index_entries.emplace_back(tracked_name_hash(info.name), static_cast<std::uint32_t>(i));
    }
    record_offsets.push_back(offset);
    std::sort(index_entries.begin(), index_entries.end());

    std::vector<unsigned char> index_hashes_blob;
    std::vector<unsigned char> index_indices_blob;
    index_hashes_blob.reserve(static_cast<std::size_t>(index_hashes_size));
    index_indices_blob.reserve(static_cast<std::size_t>(index_indices_size));
    for (const auto& entry : index_entries) {
        const unsigned char* p = reinterpret_cast<const unsigned char*>(&entry.first);
        index_hashes_blob.insert(index_hashes_blob.end(), p, p + sizeof(entry.first));
    }
    for (const auto& entry : index_entries) {
        const unsigned char* p = reinterpret_cast<const unsigned char*>(&entry.second);
        index_indices_blob.insert(index_indices_blob.end(), p, p + sizeof(entry.second));
    }
    std::vector<std::uint64_t> index_block_checksums(static_cast<std::size_t>(index_block_count));
    for (std::uint64_t block = 0; block < index_block_count; ++block) {
        const std::uint64_t start = block * kIndexBlockRecords;
        const std::uint64_t records = std::min<std::uint64_t>(kIndexBlockRecords, count - start);
        index_block_checksums[static_cast<std::size_t>(block)] = tracked_index_block_checksum(
            reinterpret_cast<const char*>(index_hashes_blob.data()) + start * sizeof(std::uint64_t),
            reinterpret_cast<const char*>(index_indices_blob.data()) + start * sizeof(std::uint32_t),
            static_cast<std::size_t>(records));
    }
    if (source_digest == 0) return false;

    const fs::path dir = root / ".nift/public";
    std::error_code ec; fs::create_directories(dir, ec);
    const fs::path final_path = dir / "tracked-cache.bin";
    static std::atomic<unsigned long long> temp_counter{0};
    const fs::path temp_path = dir / ("tracked-cache.bin.nift-tmp-" + std::to_string(current_process_id_for_temp()) + "-" + std::to_string(temp_counter.fetch_add(1)));
    const std::string temp_native = temp_path.string();
    std::FILE* out = std::fopen(temp_native.c_str(), "wb");
    if (!out) return false;
    std::setvbuf(out, nullptr, _IOFBF, 1 << 20);
    std::array<unsigned char, kTrackedCacheV3HeaderSize> header{};
    auto put32 = [&](std::size_t at, std::uint32_t v) { std::memcpy(header.data() + at, &v, 4); };
    auto put64 = [&](std::size_t at, std::uint64_t v) { std::memcpy(header.data() + at, &v, 8); };
    auto puti64 = [&](std::size_t at, std::int64_t v) { std::memcpy(header.data() + at, &v, 8); };
    std::memcpy(header.data(), kTrackedCacheMagic, 16);
    put32(16, kTrackedCacheVersionV5);
    put32(20, 0);
    put64(24, source_hash);
    put64(32, config_hash);
    put64(40, source_size);
    put32(48, count);
    put32(52, template_count);
    put64(56, 0);
    puti64(64, stamp.mtime_seconds);
    put32(72, stamp.mtime_nanoseconds);
    const std::uint64_t generation_ns = current_unix_ns();
    put32(76, static_cast<std::uint32_t>(generation_ns & 0xffffffffull));
    puti64(80, stamp.ctime_seconds);
    put32(88, stamp.ctime_nanoseconds);
    put32(92, static_cast<std::uint32_t>(generation_ns >> 32));
    put64(96, records_offset);
    put64(104, record_offsets_offset);
    put64(112, index_offset);
    put64(120, source_digest);
    bool ok = std::fwrite(header.data(), 1, header.size(), out) == header.size();
    auto write_at = [&](std::uint64_t at, const void* data, std::size_t length) -> bool {
        if (at == static_cast<std::uint64_t>(std::ftell(out))) return length == 0 || std::fwrite(data, 1, length, out) == length;
        return std::fseek(out, static_cast<long>(at), SEEK_SET) == 0 && (length == 0 || std::fwrite(data, 1, length, out) == length);
    };
    if (ok) ok = write_at(template_offsets_offset, template_offsets.data(), template_offsets.size() * sizeof(std::uint32_t));
    if (ok) ok = write_at(template_blob_offset, nullptr, 0);
    if (ok) for (const auto value : template_list) {
        if (std::fwrite(value.data(), 1, value.size(), out) != value.size()) { ok = false; break; }
    }
    if (ok) ok = std::fseek(out, static_cast<long>(records_offset), SEEK_SET) == 0;
    if (ok) {
        for (std::size_t i = 0; i < tracked.size(); ++i) {
            const auto& info = tracked[i];
            const std::uint32_t nl = static_cast<std::uint32_t>(info.name.size());
            const std::uint32_t tl = static_cast<std::uint32_t>(info.title.size());
            const std::uint32_t id = template_ids[i];
            if (std::fwrite(&nl, 1, 4, out) != 4 || std::fwrite(&tl, 1, 4, out) != 4 ||
                std::fwrite(&id, 1, 4, out) != 4 ||
                std::fwrite(info.name.data(), 1, nl, out) != nl ||
                std::fwrite(info.title.data(), 1, tl, out) != tl) { ok = false; break; }
        }
    }
    if (ok) ok = write_at(record_offsets_offset, record_offsets.data(), record_offsets.size() * sizeof(std::uint32_t));
    if (ok) ok = write_at(record_checksums_offset, record_checksums.data(), record_checksums.size() * sizeof(std::uint64_t));
    if (ok) ok = write_at(index_offset, index_hashes_blob.data(), index_hashes_blob.size());
    if (ok) ok = write_at(index_block_checksums_offset, index_block_checksums.data(), index_block_checksums.size() * sizeof(std::uint64_t));
    if (ok) ok = write_at(index_indices_offset, index_indices_blob.data(), index_indices_blob.size());
    if (ok && total_size > static_cast<std::uint64_t>(std::ftell(out)))
        ok = std::fseek(out, static_cast<long>(total_size - 1), SEEK_SET) == 0 && std::fputc(0, out) != EOF;
    if (std::fclose(out) != 0) ok = false;
    if (!ok) { fs::remove(temp_path, ec); return false; }
    {
        std::FILE* in = std::fopen(temp_native.c_str(), "rb");
        if (!in) { fs::remove(temp_path, ec); return false; }
        std::uint64_t remaining = total_size - payload_start;
        TrackedFastHasher hasher(remaining);
        std::vector<char> buffer(1u << 20);
        bool read_ok = std::fseek(in, static_cast<long>(payload_start), SEEK_SET) == 0;
        while (read_ok && remaining) {
            const std::size_t wanted = static_cast<std::size_t>(std::min<std::uint64_t>(remaining, buffer.size()));
            const std::size_t got = std::fread(buffer.data(), 1, wanted, in);
            if (got != wanted) { read_ok = false; break; }
            hasher.feed(buffer.data(), got);
            remaining -= got;
        }
        std::fclose(in);
        if (!read_ok) { fs::remove(temp_path, ec); return false; }
        put64(56, hasher.finish());
        std::FILE* header_out = std::fopen(temp_native.c_str(), "r+b");
        if (!header_out) { fs::remove(temp_path, ec); return false; }
        bool header_ok = std::fwrite(header.data(), 1, header.size(), header_out) == header.size();
        if (std::fclose(header_out) != 0) header_ok = false;
        if (!header_ok) { fs::remove(temp_path, ec); return false; }
    }
    if (!filesystem::replace_file_atomic(temp_path, final_path)) {
        fs::remove(temp_path, ec);
        return false;
    }
    return true;
}

static bool try_load_tracked_cache(const fs::path& root, const Config& config, std::vector<TrackedInfo>& tracked,
                                   std::uint64_t source_hash, std::uint64_t config_hash, std::uint64_t source_size,
                                   const std::string& fast_content_dir, std::uint32_t* loaded_version = nullptr,
                                   const fs::path* digest_source_path = nullptr) {
    auto bytes = filesystem::read_file_checked(root / ".nift/public/tracked-cache.bin");
    if (!bytes || bytes->size() < kTrackedCacheV2HeaderSize) return false;
    const std::string& data = *bytes;
    if (std::memcmp(data.data(), kTrackedCacheMagic, 16) != 0) return false;
    std::uint32_t version=0, reserved=0, count=0, template_count=0;
    std::uint64_t stored_source_hash=0, stored_config_hash=0, stored_size=0, stored_checksum=0;
    std::memcpy(&version, data.data()+16, 4); std::memcpy(&reserved, data.data()+20, 4);
    std::memcpy(&stored_source_hash, data.data()+24, 8); std::memcpy(&stored_config_hash, data.data()+32, 8);
    std::memcpy(&stored_size, data.data()+40, 8); std::memcpy(&count, data.data()+48, 4); std::memcpy(&template_count, data.data()+52, 4);
    std::memcpy(&stored_checksum, data.data()+56, 8);
    if ((version != kTrackedCacheVersionV2 && version != kTrackedCacheVersionV5) ||
        stored_config_hash != config_hash ||
        stored_size != source_size || count < large_project_threshold() || count > (1u << 27) || template_count > (1u << 20)) return false;
    if (source_hash == 0 && digest_source_path) {
        // V5 caches store a full-content source digest. Validate the source
        // with the fast multi-lane digest driver instead of a bytewise stream.
        if (version != kTrackedCacheVersionV5 || data.size() < kTrackedCacheV3HeaderSize) return false;
        std::uint64_t stored_source_digest = 0;
        std::memcpy(&stored_source_digest, data.data() + 120, 8);
        if (stored_source_digest == 0) return false;
        const std::uint64_t actual_digest = source_digest_from_file(*digest_source_path, source_size);
        if (actual_digest == 0 || actual_digest != stored_source_digest) return false;
    } else if (stored_source_hash != source_hash) return false;
    const std::size_t payload_start = version == kTrackedCacheVersionV5 ? kTrackedCacheV3HeaderSize : kTrackedCacheV2HeaderSize;
    if (data.size() < payload_start) return false;
    const std::uint64_t actual_checksum = version == kTrackedCacheVersionV5
        ? tracked_fast_hash(data.data() + payload_start, data.size() - payload_start)
        : filesystem::hash_bytes_update(filesystem::kHashBytesSeed,
            data.data() + payload_start, data.size() - payload_start);
    if (stored_checksum != actual_checksum) return false;
    std::size_t pos = payload_start;
    std::vector<std::string_view> templates;
    templates.reserve(template_count);
    std::uint64_t records_offset = payload_start;
    std::uint64_t record_offsets_offset = 0;
    std::uint64_t index_offset = 0;
    if (version == kTrackedCacheVersionV2) {
        for (std::uint32_t i = 0; i < template_count; ++i) {
            std::uint32_t length = 0;
            if (pos + 4 > data.size()) return false;
            std::memcpy(&length, data.data()+pos, 4); pos += 4;
            if (length > (1u << 20) || pos + static_cast<std::size_t>(length) > data.size()) return false;
            templates.emplace_back(data.data()+pos, length);
            pos += length;
        }
        records_offset = pos;
    } else {
        std::memcpy(&records_offset, data.data()+96, 8);
        std::memcpy(&record_offsets_offset, data.data()+104, 8);
        std::memcpy(&index_offset, data.data()+112, 8);
        const std::uint64_t record_offsets_size = (static_cast<std::uint64_t>(count) + 1) * sizeof(std::uint32_t);
        const std::uint64_t data_size = data.size();
        if (record_offsets_offset - records_offset > std::numeric_limits<std::uint32_t>::max()) return false;
        auto fits = [&](std::uint64_t offset, std::uint64_t length) {
            return offset <= data_size && length <= data_size - offset;
        };
        if (!fits(record_offsets_offset, record_offsets_size) ||
            records_offset > record_offsets_offset || record_offsets_offset > index_offset ||
            index_offset > data_size) return false;
        const std::uint64_t record_offsets_end = record_offsets_offset + record_offsets_size;
        if (record_offsets_end > std::numeric_limits<std::uint64_t>::max() - 7) return false;
        const std::uint64_t record_checksums_offset = align8_tracked(record_offsets_end);
        const std::uint64_t checksums_size = static_cast<std::uint64_t>(count) * sizeof(std::uint64_t);
        if (!fits(record_checksums_offset, checksums_size) ||
            record_checksums_offset + checksums_size > index_offset) return false;
        const std::uint64_t template_offsets_offset = payload_start;
        const std::uint64_t template_offsets_size = (static_cast<std::uint64_t>(template_count) + 1) * sizeof(std::uint32_t);
        if (template_offsets_offset > records_offset || template_offsets_size > records_offset - template_offsets_offset) return false;
        const std::uint64_t template_blob_offset = template_offsets_offset + template_offsets_size;
        if (template_blob_offset > records_offset) return false;
        std::vector<std::uint32_t> offsets(template_count + 1);
        std::memcpy(offsets.data(), data.data() + template_offsets_offset, offsets.size() * sizeof(std::uint32_t));
        const std::uint64_t blob_size = records_offset - template_blob_offset;
        if (offsets[0] != 0) return false;
        for (std::uint32_t i = 0; i < template_count; ++i) {
            if (offsets[i] > offsets[i + 1] || offsets[i + 1] > blob_size) return false;
            templates.emplace_back(data.data() + template_blob_offset + offsets[i], offsets[i + 1] - offsets[i]);
        }
        pos = static_cast<std::size_t>(records_offset);
    }
    std::vector<TrackedInfo> loaded; loaded.reserve(count);
    std::uint32_t running_offset = 0;
    for (std::uint32_t i = 0; i < count; ++i) {
        if (version == kTrackedCacheVersionV5) {
            const std::size_t offsets_begin = static_cast<std::size_t>(record_offsets_offset);
            if (offsets_begin + static_cast<std::size_t>(i + 1) * sizeof(std::uint32_t) > data.size()) return false;
            std::uint32_t stored = 0;
            std::memcpy(&stored, data.data() + offsets_begin + static_cast<std::size_t>(i) * sizeof(std::uint32_t), 4);
            if (stored != running_offset) return false;
        }
        std::uint32_t nl=0, tl=0, template_id=0;
        if (pos + 12 > data.size()) return false;
        std::memcpy(&nl, data.data()+pos, 4); std::memcpy(&tl, data.data()+pos+4, 4);
        std::memcpy(&template_id, data.data()+pos+8, 4); pos += 12;
        if (nl == 0 || nl > (1u << 20) || tl > (1u << 22) || template_id >= template_count) return false;
        if (static_cast<std::size_t>(nl) + tl > data.size() - pos) return false;
        if (version == kTrackedCacheVersionV5 && pos + static_cast<std::size_t>(nl) + tl > record_offsets_offset) return false;
        TrackedInfo info{std::string(data.data()+pos, nl), std::string(data.data()+pos+nl, tl),
                         std::string(templates[template_id]), {}};
        pos += static_cast<std::size_t>(nl) + tl;
        running_offset += 12 + nl + tl;
        loaded.emplace_back(std::move(info));
    }
    if (version == kTrackedCacheVersionV5) {
        if (pos > record_offsets_offset || record_offsets_offset - pos >= 8) return false;
        if (static_cast<std::uint64_t>(pos - records_offset) != running_offset) return false;
        const std::size_t offsets_begin = static_cast<std::size_t>(record_offsets_offset);
        if (offsets_begin + (static_cast<std::size_t>(count) + 1) * sizeof(std::uint32_t) > data.size()) return false;
        std::uint32_t last = 0;
        std::memcpy(&last, data.data() + offsets_begin + static_cast<std::size_t>(count) * sizeof(std::uint32_t), 4);
        if (last != running_offset) return false;
        const std::uint64_t index_hashes_size = static_cast<std::uint64_t>(count) * sizeof(std::uint64_t);
        const std::uint64_t index_block_count = (static_cast<std::uint64_t>(count) + 63) / 64;
        const std::uint64_t index_block_checksums_size = index_block_count * sizeof(std::uint64_t);
        const std::uint64_t index_indices_size = static_cast<std::uint64_t>(count) * sizeof(std::uint32_t);
        const std::uint64_t index_bytes = index_hashes_size + index_block_checksums_size + index_indices_size;
        if (index_offset > data.size() || index_bytes != data.size() - index_offset) return false;
    } else if (pos != data.size()) return false;
    if (!sidecar_cache_all_empty_unchanged(root, loaded, config, fast_content_dir)) return false;
    tracked = std::move(loaded);
    if (loaded_version) *loaded_version = version;
    return true;
}

static bool split_simple_tracked_elements(std::string_view src, std::vector<std::string_view>& out) {
    std::size_t p = 0;
    auto ws = [&]() { while (p < src.size() && (src[p] == ' ' || src[p] == '\n' || src[p] == '\r' || src[p] == '\t')) ++p; };
    ws(); if (p >= src.size() || src[p] != '{') return false; ++p;
    ws(); if (src.substr(p, 9) != "\"tracked\"") return false; p += 9;
    ws(); if (p >= src.size() || src[p] != ':') return false; ++p;
    ws(); if (p >= src.size() || src[p] != '[') return false; ++p;
    ws(); if (p < src.size() && src[p] == ']') { ++p; ws(); if (p < src.size() && src[p] == '}') ++p; ws(); return p == src.size(); }
    while (true) {
        ws(); if (p >= src.size() || src[p] != '{') return false;
        const std::size_t start = p;
        int depth = 0; bool in_string = false; bool escaped = false;
        for (; p < src.size(); ++p) {
            const char c = src[p];
            if (in_string) { if (escaped) escaped = false; else if (c == '\\') escaped = true; else if (c == '"') in_string = false; continue; }
            if (c == '"') { in_string = true; continue; }
            if (c == '{') ++depth;
            else if (c == '}') { --depth; if (depth == 0) { ++p; break; } }
        }
        if (depth != 0) return false;
        out.emplace_back(src.substr(start, p - start));
        ws();
        if (p < src.size() && src[p] == ',') { ++p; continue; }
        if (p < src.size() && src[p] == ']') { ++p; break; }
        return false;
    }
    ws(); if (p >= src.size() || src[p] != '}') return false; ++p;
    ws(); return p == src.size();
}
}


namespace {
constexpr std::size_t kOverlayHeaderSize = 144;
constexpr char kOverlayMagic[16] = {'N','I','F','T','T','R','K','O','V','1','\0','\0','\0','\0','\0','\0'};
constexpr std::uint32_t kOverlayVersion = 1;
struct OverlayHeader {
    std::uint64_t base_source_hash = 0, base_source_size = 0;
    std::uint32_t base_count = 0, final_count = 0, op_count = 0;
    std::uint64_t base_mtime_sec = 0, base_ctime_sec = 0;
    std::uint32_t base_mtime_ns = 0, base_ctime_ns = 0;
    std::uint64_t head_size = 0;
    std::int64_t head_mtime_sec = 0, head_ctime_sec = 0;
    std::uint32_t head_mtime_ns = 0, head_ctime_ns = 0;
    std::uint64_t payload_size = 0, payload_hash = 0;
};
static void put32(std::string& out, std::size_t at, std::uint32_t v) { std::memcpy(out.data() + at, &v, 4); }
static void put64(std::string& out, std::size_t at, std::uint64_t v) { std::memcpy(out.data() + at, &v, 8); }
static std::uint32_t get32(const char* p, std::size_t at) { std::uint32_t v=0; std::memcpy(&v,p+at,4); return v; }
static std::uint64_t get64(const char* p, std::size_t at) { std::uint64_t v=0; std::memcpy(&v,p+at,8); return v; }
static constexpr char kCacheMagic[16] = {'N','I','F','T','T','R','K','2','\0','\0','\0','\0','\0','\0','\0','\0'};

static bool read_base_cache_header(const fs::path& root, const Config& config, const SourceStamp& stamp,
                                   std::uint64_t file_size, OverlayHeader& h) {
    auto bytes = filesystem::read_file_checked(root / ".nift/public/tracked-cache.bin");
    if (!bytes || bytes->size() < 128) return false;
    const std::string& b = *bytes;
    if (std::memcmp(b.data(), kCacheMagic, 16) != 0 || get32(b.data(), 16) != 5) return false;
    h.base_source_hash = get64(b.data(), 24);
    if (get64(b.data(), 32) != tracked_config_hash(config) || get64(b.data(), 40) != file_size) return false;
    h.base_source_size = file_size;
    h.base_count = get32(b.data(), 48);
    h.base_mtime_sec = get64(b.data(), 64);
    h.base_mtime_ns = get32(b.data(), 72);
    h.base_ctime_sec = get64(b.data(), 80);
    h.base_ctime_ns = get32(b.data(), 88);
    return h.base_source_hash != 0 && h.base_count >= large_project_threshold() &&
        h.base_mtime_sec == static_cast<std::uint64_t>(stamp.mtime_seconds) &&
        h.base_mtime_ns == stamp.mtime_nanoseconds &&
        h.base_ctime_sec == static_cast<std::uint64_t>(stamp.ctime_seconds) &&
        h.base_ctime_ns == stamp.ctime_nanoseconds;
}
static void put_header(std::string& out, const OverlayHeader& h) {
    out.assign(kOverlayHeaderSize, '\0');
    std::memcpy(out.data(), kOverlayMagic, 16);
    put32(out, 16, kOverlayVersion); put32(out, 20, 0);
    put64(out, 24, h.base_source_hash); put64(out, 32, h.base_source_size);
    put32(out, 40, h.base_count); put32(out, 44, h.final_count); put32(out, 48, h.op_count); put32(out, 52, 0);
    put64(out, 56, h.head_size); put64(out, 64, static_cast<std::uint64_t>(h.head_mtime_sec));
    put32(out, 72, h.head_mtime_ns); put32(out, 76, 0);
    put64(out, 80, static_cast<std::uint64_t>(h.head_ctime_sec)); put32(out, 88, h.head_ctime_ns); put32(out, 92, 0);
    put64(out, 96, h.base_mtime_sec); put32(out, 104, h.base_mtime_ns); put32(out, 108, 0);
    put64(out, 112, h.base_ctime_sec); put32(out, 120, h.base_ctime_ns); put32(out, 124, 0);
    put64(out, 128, h.payload_size); put64(out, 136, h.payload_hash);
}
static bool parse_overlay_header(const std::string& file, OverlayHeader& h, std::string_view& payload) {
    if (file.size() < kOverlayHeaderSize) return false;
    const char* p = file.data();
    if (std::memcmp(p, kOverlayMagic, 16) != 0 || get32(p, 16) != kOverlayVersion) return false;
    h.base_source_hash = get64(p, 24); h.base_source_size = get64(p, 32);
    h.base_count = get32(p, 40); h.final_count = get32(p, 44); h.op_count = get32(p, 48);
    h.head_size = get64(p, 56);
    h.head_mtime_sec = static_cast<std::int64_t>(get64(p, 64));
    h.head_mtime_ns = get32(p, 72);
    h.head_ctime_sec = static_cast<std::int64_t>(get64(p, 80));
    h.head_ctime_ns = get32(p, 88);
    h.base_mtime_sec = get64(p, 96); h.base_mtime_ns = get32(p, 104);
    h.base_ctime_sec = get64(p, 112); h.base_ctime_ns = get32(p, 120);
    h.payload_size = get64(p, 128); h.payload_hash = get64(p, 136);
    if (h.payload_size != file.size() - kOverlayHeaderSize) return false;
    payload = std::string_view(file.data() + kOverlayHeaderSize, static_cast<std::size_t>(h.payload_size));
    if (filesystem::hash_bytes(std::string(payload)) != h.payload_hash) return false;
    return true;
}
static bool head_stamp_matches(const OverlayHeader& h, const SourceStamp& stamp) {
    return stamp.valid && h.head_size == stamp.size &&
        h.head_mtime_sec == stamp.mtime_seconds && h.head_mtime_ns == stamp.mtime_nanoseconds &&
        h.head_ctime_sec == stamp.ctime_seconds && h.head_ctime_ns == stamp.ctime_nanoseconds;
}
static void append_op(std::string& payload, project_read::TrackingMutation::Kind kind, const TrackedInfo& info) {
    std::uint32_t kind_word = kind == project_read::TrackingMutation::Kind::Add ? 1u : 2u;
    std::uint32_t nl = static_cast<std::uint32_t>(info.name.size());
    std::uint32_t tl = kind == project_read::TrackingMutation::Kind::Add ? static_cast<std::uint32_t>(info.title.size()) : 0;
    std::uint32_t pl = kind == project_read::TrackingMutation::Kind::Add ? static_cast<std::uint32_t>(info.template_path.size()) : 0;
    for (std::uint32_t v : {kind_word, nl, tl, pl}) payload.append(reinterpret_cast<const char*>(&v), 4);
    payload.append(info.name);
    if (tl) payload.append(info.title.data(), tl);
    if (pl) payload.append(info.template_path.data(), pl);
}
static bool decode_json_string(const char* d, std::size_t end, std::size_t& p, std::string& out) {
    if (p >= end || d[p++] != '"') return false;
    out.clear();
    while (p < end) {
        unsigned char c = static_cast<unsigned char>(d[p++]);
        if (c == '"') return true;
        if (c == '\\') {
            if (p >= end) return false;
            char e = d[p++];
            switch (e) {
                case '"': out.push_back('"'); break; case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break; case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break; case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break; case 't': out.push_back('\t'); break;
                default: out.push_back(e); break;
            }
        } else out.push_back(static_cast<char>(c));
    }
    return false;
}
static bool skip_json_value(const char* d, std::size_t end, std::size_t& p) {
    auto ws = [&] { while (p < end && (d[p]==' '||d[p]=='\n'||d[p]=='\r'||d[p]=='\t')) ++p; };
    ws(); if (p >= end) return false;
    if (d[p] == '"') { std::string tmp; return decode_json_string(d, end, p, tmp); }
    if (d[p] == '{' || d[p] == '[') {
        char open = d[p], close = open == '{' ? '}' : ']';
        int depth = 0; bool in_string = false, escaped = false;
        for (; p < end; ++p) {
            char c = d[p];
            if (in_string) { if (escaped) escaped = false; else if (c == '\\') escaped = true; else if (c == '"') in_string = false; continue; }
            if (c == '"') { in_string = true; continue; }
            if (c == open) ++depth; else if (c == close) { if (--depth == 0) { ++p; return true; } }
        }
        return false;
    }
    while (p < end && d[p] != ',' && d[p] != '}' && d[p] != ']' && d[p] != ' ' && d[p] != '\n' && d[p] != '\r' && d[p] != '\t') ++p;
    return true;
}
static bool object_name(const char* d, std::size_t start, std::size_t end, std::string& out) {
    std::size_t p = start;
    auto ws = [&] { while (p < end && (d[p]==' '||d[p]=='\n'||d[p]=='\r'||d[p]=='\t')) ++p; };
    ws(); if (p >= end || d[p++] != '{') return false;
    while (true) {
        ws(); if (p >= end) return false;
        if (d[p] == '}') return false;
        std::string key;
        if (!decode_json_string(d, end, p, key)) return false;
        ws(); if (p >= end || d[p++] != ':') return false;
        ws();
        if (key == "name") return decode_json_string(d, end, p, out);
        if (!skip_json_value(d, end, p)) return false;
        ws(); if (p >= end) return false;
        if (d[p] == ',') { ++p; continue; }
        if (d[p] == '}') return false;
    }
}
#ifndef _WIN32
struct RemovedSpan { std::string name; std::size_t start=0,end=0,prev_end=0; bool has_prev=false; bool has_next=false; };
static bool patch_tracked_json_remove(const fs::path& path, const std::vector<std::string>& names) {
    int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    struct stat st{}; if (::fstat(fd, &st) != 0 || st.st_size <= 0) { ::close(fd); return false; }
    const std::size_t size = static_cast<std::size_t>(st.st_size);
    void* map = ::mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
    if (map == MAP_FAILED) { ::close(fd); return false; }
    const char* d = static_cast<const char*>(map);
    std::unordered_map<std::string, std::size_t> wanted;
    std::vector<RemovedSpan> spans;
    for (const auto& n : names) if (wanted.emplace(n, spans.size()).second) spans.push_back({n});
    auto ws = [&](std::size_t p) { while (p < size && (d[p]==' '||d[p]=='\n'||d[p]=='\r'||d[p]=='\t')) ++p; return p; };
    std::size_t p = ws(0);
    if (p >= size || d[p++] != '{') { ::munmap(map,size); ::close(fd); return false; }
    std::size_t array_close = 0;
    bool found_array = false;
    while (p < size) {
        p = ws(p); if (p >= size || d[p] == '}') break;
        std::string key;
        if (!decode_json_string(d, size, p, key)) break;
        p = ws(p); if (p >= size || d[p++] != ':') break;
        p = ws(p);
        if (key == "tracked" && p < size && d[p] == '[') {
            found_array = true; ++p; break;
        }
        if (!skip_json_value(d, size, p)) break;
        p = ws(p); if (p < size && d[p] == ',') ++p;
    }
    if (!found_array) { ::munmap(map,size); ::close(fd); return false; }
    p = ws(p);
    std::size_t prev_end = 0; bool has_prev = false; std::size_t last_start = 0; bool have_last = false;
    while (p < size) {
        p = ws(p); if (p >= size) break;
        if (d[p] == ']') { array_close = p; break; }
        if (d[p] != '{') { ::munmap(map,size); ::close(fd); return false; }
        const std::size_t start = p;
        if (have_last) {
            // previous object's next element starts here
            for (auto& s : spans) if (s.start == last_start) { s.has_next = true; break; }
        }
        int depth = 0; bool in_string = false, escaped = false;
        for (; p < size; ++p) {
            char c = d[p];
            if (in_string) { if (escaped) escaped = false; else if (c == '\\') escaped = true; else if (c == '"') in_string = false; continue; }
            if (c == '"') { in_string = true; continue; }
            if (c == '{') ++depth; else if (c == '}') { if (--depth == 0) { ++p; break; } }
        }
        if (depth != 0) { ::munmap(map,size); ::close(fd); return false; }
        const std::size_t end = p;
        std::string name;
        if (object_name(d, start, end, name)) {
            auto it = wanted.find(name);
            if (it != wanted.end()) {
                auto& sp = spans[it->second];
                if (sp.start == 0) { sp.start = start; sp.end = end; sp.prev_end = prev_end; sp.has_prev = has_prev; }
            }
        }
        prev_end = end; has_prev = true; last_start = start; have_last = true;
        p = ws(p); if (p < size && d[p] == ',') ++p;
    }
    if (found_array && array_close == 0) { ::munmap(map,size); ::close(fd); return false; }
    for (auto& s : spans) if (s.start == 0) { ::munmap(map,size); ::close(fd); return false; }
    ::munmap(map, size); ::close(fd);
    int wfd = ::open(path.c_str(), O_WRONLY | O_CLOEXEC);
    if (wfd < 0) return false;
    bool ok = true;
    for (const auto& s : spans) {
        std::size_t begin, end;
        if (s.has_next) { begin = s.start; end = 0; /* find next start by scanning again is avoided: use next object's start captured? */ }
        if (s.has_next) {
            // The following object starts at the first non-ws byte after the comma
            // that follows this object. Recover it from the saved range by reading
            // the next start captured below is not stored; derive safely later.
        }
        (void)begin; (void)end;
    }
    // Re-scan the mapped file is not available; use a compact second pass over the
    // file to locate each span's next start (bounded to the affected entries).
    for (const auto& s : spans) {
        std::size_t begin = s.start, end = 0;
        if (s.has_next) {
            // Find next top-level object start after this object: deterministic scan
            // of separator then '{'.
            std::FILE* in = std::fopen(path.c_str(), "rb");
            if (!in) { ok = false; break; }
            std::fseek(in, static_cast<long>(s.end), SEEK_SET);
            int c; std::size_t pos = s.end;
            while ((c = std::fgetc(in)) != EOF) { ++pos; if (c == '{') break; }
            std::fclose(in);
            if (c == EOF) { ok = false; break; }
            end = pos - 1;
        } else if (s.has_prev) {
            begin = s.prev_end;
            end = s.end;
        } else {
            begin = s.start;
            end = s.end;
        }
        std::string spaces(end - begin, ' ');
        if (::pwrite(wfd, spaces.data(), spaces.size(), static_cast<off_t>(begin)) != static_cast<ssize_t>(spaces.size())) { ok = false; break; }
    }
    ::close(wfd);
    return ok;
}
static bool append_tracked_json_entries(const fs::path& path, std::size_t active_before,
                                        const std::vector<TrackedInfo>& adds) {
    std::FILE* f = std::fopen(path.c_str(), "r+b");
    if (!f) return false;
    if (std::fseek(f, 0, SEEK_END) != 0) { std::fclose(f); return false; }
    long file_len = std::ftell(f); if (file_len < 0) { std::fclose(f); return false; }
    const long tail_len = std::min<long>(file_len, 4096);
    std::string tail(static_cast<std::size_t>(tail_len), '\0');
    if (std::fseek(f, file_len - tail_len, SEEK_SET) != 0 || std::fread(tail.data(), 1, tail.size(), f) != tail.size()) { std::fclose(f); return false; }
    std::size_t p = tail.size();
    auto ws = [&] { while (p > 0 && (tail[p-1]==' '||tail[p-1]=='\n'||tail[p-1]=='\r'||tail[p-1]=='\t')) --p; };
    ws(); if (p == 0 || tail[p-1] != '}') { std::fclose(f); return false; } --p;
    ws(); if (p == 0 || tail[p-1] != ']') { std::fclose(f); return false; }
    const std::size_t close_in_tail = p - 1;
    const long array_close = file_len - tail_len + static_cast<long>(close_in_tail);
    std::string suffix = tail.substr(close_in_tail);
    std::string insert;
    for (const auto& info : adds) {
        if (active_before > 0 || !insert.empty()) insert.push_back(',');
        insert += "{\"name\":\"";
        json::Document::append_escaped_string(insert, info.name);
        insert += "\",\"title\":\"";
        json::Document::append_escaped_string(insert, info.title);
        insert.push_back('"');
        if (!info.template_path.empty()) {
            insert += ",\"template\":\"";
            json::Document::append_escaped_string(insert, info.template_path);
            insert.push_back('"');
        }
        insert.push_back('}');
    }
    std::string replacement = insert + suffix;
    if (std::fseek(f, array_close, SEEK_SET) != 0) { std::fclose(f); return false; }
    bool ok = std::fwrite(replacement.data(), 1, replacement.size(), f) == replacement.size();
    if (ok) ok = std::fflush(f) == 0;
    if (std::fclose(f) != 0) ok = false;
    return ok;
}
#endif
} // namespace

void clear_tracking_overlay(const fs::path& root) {
    std::error_code ec;
    fs::remove(root / ".nift/public/tracked-overlay.bin", ec);
}

static bool try_load_tracking_overlay(const fs::path& root, const Config& config,
                                      std::vector<TrackedInfo>& tracked,
                                      const std::vector<std::string>* only_names = nullptr,
                                      std::size_t* final_count_out = nullptr) {
#ifndef _WIN32
    const fs::path path = root / ".nift/public/tracked-overlay.bin";
    auto bytes = filesystem::read_file_checked(path);
    if (!bytes) return false;
    OverlayHeader h; std::string_view payload_view;
    if (!parse_overlay_header(*bytes, h, payload_view)) return false;
    const SourceStamp stamp = source_stamp_of(root / ".nift/tracked.json");
    if (!head_stamp_matches(h, stamp)) return false;
    std::string fast_content_dir, fast_output_dir;
    if (!simple_dir_string(config.content_dir, fast_content_dir) ||
        !simple_dir_string(config.output_dir, fast_output_dir)) return false;
    std::vector<TrackedInfo> base;
    if (!try_load_tracked_cache(root, config, base, h.base_source_hash, tracked_config_hash(config),
                                h.base_source_size, fast_content_dir, nullptr, nullptr)) return false;
    if (base.size() != h.base_count) return false;
    const char* p = payload_view.data(); const char* end = p + payload_view.size();
    std::vector<std::string> removed_names;
    std::vector<TrackedInfo> added;
    std::unordered_map<std::string, std::size_t> added_index;
    std::uint32_t op_count = 0;
    while (p < end) {
        if (end - p < 16) return false;
        std::uint32_t kind, nl, tl, pl;
        std::memcpy(&kind,p,4); std::memcpy(&nl,p+4,4); std::memcpy(&tl,p+8,4); std::memcpy(&pl,p+12,4); p += 16;
        if ((std::size_t)(end - p) < (std::size_t)nl + tl + pl || nl == 0 || nl > (1u<<20) || tl > (1u<<22) || pl > (1u<<20)) return false;
        if (kind == 2) {
            std::string name(p, nl); p += nl;
            removed_names.push_back(name);
            auto it = added_index.find(name);
            if (it != added_index.end()) added[it->second].name.clear();
        } else if (kind == 1) {
            TrackedInfo info{std::string(p, nl), std::string(p + nl, tl), std::string(p + nl + tl, pl), {}};
            p += nl + tl + pl;
            if (!valid_tracked_name(info.name) || !simple_tracked_name(info.name) || !simple_relative_string(info.template_path)) return false;
            removed_names.push_back(info.name);
            auto [it, inserted] = added_index.emplace(info.name, added.size());
            if (inserted) added.push_back(std::move(info)); else added[it->second] = std::move(info);
        } else return false;
        ++op_count;
    }
    if (p != end || op_count != h.op_count) return false;
    std::unordered_set<std::string_view> removed_set;
    removed_set.reserve(removed_names.size() * 2 + 1);
    for (const auto& n : removed_names) removed_set.insert(n);
    tracked.clear(); tracked.reserve(base.size() + added.size());
    for (auto& info : base) if (!removed_set.count(info.name)) tracked.emplace_back(std::move(info));
    if (only_names) {
        // Targeted caller receives only names that are either added by the
        // overlay or still present in the base vector.
    }
    for (auto& info : added) if (!info.name.empty()) tracked.emplace_back(std::move(info));
    if (tracked.size() != h.final_count) return false;
    for (std::size_t i = 0; i < tracked.size(); ++i) tracked[i].order = i;
    if (final_count_out) *final_count_out = tracked.size();
    (void)only_names;
    return true;
#else
    (void)root; (void)config; (void)tracked; (void)only_names; (void)final_count_out; return false;
#endif
}

bool save_tracking_mutation_overlay(const fs::path& root, const Config& config,
                                    const std::vector<TrackedInfo>& tracked_after,
                                    const std::vector<TrackingMutation>& mutations) {
#ifndef _WIN32
    if (mutations.empty() || tracked_after.size() > 0xffffffffull) return false;
    std::size_t adds = 0, removes = 0;
    for (const auto& m : mutations) {
        if (m.kind == TrackingMutation::Kind::Add) {
            ++adds;
            if (m.info.type_value() || m.info.frontmatter_value() || !m.info.content_ext_value().empty() ||
                !m.info.output_ext_value().empty() || m.info.minify_value().has_value() ||
                m.info.paginate_value().has_value() || !m.info.build_hooks_value().empty() ||
                !m.info.pipeline().depends.empty() || !m.info.pipeline().discovered_hooks.empty()) return false;
            if (!valid_tracked_name(m.info.name) || !simple_tracked_name(m.info.name) ||
                !simple_relative_string(m.info.template_path)) return false;
        } else {
            ++removes;
        }
    }
    if ((adds && removes) || (adds == 0 && removes == 0)) return false;
    const fs::path json_path = root / ".nift/tracked.json";
    const SourceStamp old_stamp = source_stamp_of(json_path);
    const fs::path overlay_path = root / ".nift/public/tracked-overlay.bin";
    OverlayHeader h;
    std::string payload;
    bool existing = false;
    if (auto existing_bytes = filesystem::read_file_checked(overlay_path)) {
        OverlayHeader eh; std::string_view ep;
        if (!parse_overlay_header(*existing_bytes, eh, ep)) return false;
        if (!head_stamp_matches(eh, old_stamp)) return false;
        h = eh;
        h.base_source_hash = eh.base_source_hash; // ensure copied
        h.base_source_size = eh.base_source_size;
        h.base_count = eh.base_count;
        h.base_mtime_sec = eh.base_mtime_sec; h.base_mtime_ns = eh.base_mtime_ns;
        h.base_ctime_sec = eh.base_ctime_sec; h.base_ctime_ns = eh.base_ctime_ns;
        payload.assign(ep.data(), ep.size());
        existing = true;
    } else {
        OverlayHeader bh;
        if (!read_base_cache_header(root, config, old_stamp, old_stamp.size, bh)) return false;
        h = bh;
        if (tracked_after.size() < adds || tracked_after.size() - adds + removes != h.base_count) return false;
    }
    const std::size_t current_count = tracked_after.size() - adds + removes;
    if (existing && current_count != h.final_count) return false;
    for (const auto& m : mutations) append_op(payload, m.kind, m.info);
    h.op_count += static_cast<std::uint32_t>(mutations.size());
    if (adds) {
        std::vector<TrackedInfo> added;
        for (const auto& m : mutations) if (m.kind == TrackingMutation::Kind::Add) added.push_back(m.info);
        if (!append_tracked_json_entries(json_path, current_count, added)) return false;
    } else {
        std::vector<std::string> names;
        for (const auto& m : mutations) names.push_back(m.info.name);
        if (!patch_tracked_json_remove(json_path, names)) return false;
    }
    const SourceStamp new_stamp = source_stamp_of(json_path);
    if (!new_stamp.valid) return false;
    h.final_count = static_cast<std::uint32_t>(tracked_after.size());
    h.head_size = new_stamp.size;
    h.head_mtime_sec = new_stamp.mtime_seconds; h.head_mtime_ns = new_stamp.mtime_nanoseconds;
    h.head_ctime_sec = new_stamp.ctime_seconds; h.head_ctime_ns = new_stamp.ctime_nanoseconds;
    h.payload_size = payload.size();
    h.payload_hash = filesystem::hash_bytes(payload);
    std::string out; put_header(out, h); out += payload;
    return filesystem::write_file(overlay_path, out);
#else
    (void)root; (void)config; (void)tracked_after; (void)mutations; return false;
#endif
}

bool load_tracking(const fs::path& root, const Config& config, std::vector<TrackedInfo>& tracked, std::string& error, std::string* pending_sidecar_cache) {
    static const std::vector<std::string> hook_keys = {"pre build","post build","pre build -all","post build -all","pre build --auto","post build --auto","pre build --repair","post build --repair"};
    const fs::path path = root / ".nift/tracked.json";
    // A root without .nift/tracked.json lacks the relevant project state; it is
    // not a Nift project (the historical ~/.nift global config dir has only
    // config.json and must not be treated as a project).
    if (!filesystem::path_exists(path)) {
        error = "not a Nift project";
        return false;
    }

    tracked.clear();
#ifndef _WIN32
    if (try_load_tracking_overlay(root, config, tracked)) return true;
    {
        std::error_code overlay_ec;
        if (fs::exists(root / ".nift/public/tracked-overlay.bin", overlay_ec))
            fs::remove(root / ".nift/public/tracked-overlay.bin", overlay_ec);
    }
#endif
#ifndef _WIN32
    std::string fast_content_dir, fast_output_dir;
    bool fast_dirs = simple_dir_string(config.content_dir, fast_content_dir) &&
                     simple_dir_string(config.output_dir, fast_output_dir);
#else
    bool fast_dirs = false;
    std::string fast_content_dir, fast_output_dir;
#endif
    std::error_code size_ec;
    const std::uintmax_t raw_size = fs::file_size(path, size_ec);
    std::uint64_t source_size = size_ec ? 0 : static_cast<std::uint64_t>(raw_size);
    const std::uint64_t config_hash = tracked_config_hash(config);
    const SourceStamp stamp_before = source_stamp_of(path);
    bool cache_used = false;
    std::uint32_t loaded_cache_version = 0;
    std::string source;
    std::uint64_t source_hash = 0;
    std::uint64_t source_digest = 0;
    const std::uint64_t compact_min_size = static_cast<std::uint64_t>(large_project_threshold()) * 80;
#ifndef _WIN32
    // For compact-cache-eligible projects stream the hash so a valid cache
    // avoids retaining the whole (often 100+ MB) tracked.json buffer. Small
    // projects keep the historical single read and hash in memory.
    if (fast_dirs && source_size >= compact_min_size) {
        // Reject a cache whose source changed before or during validation: the
        // source stamp must be stable across the whole cache load so tracked
        // state cannot mix two source versions.
        const bool stable_before = same_source_stamp(stamp_before, source_stamp_of(path));
        // V5 caches validate the source with the fast full-content digest.
        if (stable_before &&
            try_load_tracked_cache(root, config, tracked, 0, config_hash, source_size, fast_content_dir, &loaded_cache_version, &path)) {
            if (same_source_stamp(stamp_before, source_stamp_of(path))) cache_used = true;
            else tracked.clear();
        }
        if (!cache_used) {
            // V2 caches (and legacy upgrade path) still match the historical
            // source hash.
            source_hash = filesystem::hash_path_streamed(path);
            if (stable_before && same_source_stamp(stamp_before, source_stamp_of(path)) &&
                try_load_tracked_cache(root, config, tracked, source_hash, config_hash, source_size, fast_content_dir, &loaded_cache_version)) {
                if (same_source_stamp(stamp_before, source_stamp_of(path))) cache_used = true;
                else tracked.clear();
            }
        }
    }
#endif
    if (!cache_used) {
        source = filesystem::read_file(path);
        if (source_size < compact_min_size) {
            source_size = source.size();
            source_hash = filesystem::hash_bytes(source);
        } else if (source_hash == 0) {
            source_hash = filesystem::hash_bytes(source);
        }
        source_digest = source_digest_from_bytes(source.data(), source.size());
    }
    // Most tracked records are around 100-200 bytes on disk. Reserving from the
    // source size avoids repeated vector growth without requiring a first parse.
    tracked.reserve(std::max<std::size_t>(8, source_size / 160));
    bool entries_valid = true;
    std::string entry_error;
    std::string parse_error;
    bool parsed = cache_used;
#ifndef _WIN32
    if (!cache_used && fast_dirs) {
        std::vector<TrackedInfo> fast_tracked;
        if (source_size >= large_project_threshold() * 80) {
            std::vector<std::string_view> elements;
            elements.reserve(std::max<std::size_t>(8, source.size() / 140));
            if (split_simple_tracked_elements(source, elements)) {
                fast_tracked.resize(elements.size());
                const std::size_t threads = std::max<std::size_t>(1, std::min<std::size_t>(std::thread::hardware_concurrency(), 8));
                std::vector<std::thread> workers;
                workers.reserve(threads);
                std::atomic<bool> ok{true};
                for (std::size_t t = 0; t < threads; ++t) {
                    workers.emplace_back([&, t] {
                        for (std::size_t i = t; i < elements.size(); i += threads) {
                            if (!ok.load(std::memory_order_relaxed)) return;
                            SimpleTrackedParser parser(elements[i]);
                            if (!parser.parse_single(root, config, fast_tracked[i], fast_content_dir, fast_output_dir, true)) {
                                ok.store(false, std::memory_order_relaxed);
                                return;
                            }
                        }
                    });
                }
                for (auto& worker : workers) worker.join();
                if (ok.load()) { tracked = std::move(fast_tracked); parsed = true; }
                else fast_tracked.clear();
            }
        }
        if (!parsed) {
            SimpleTrackedParser fast(source);
            if (fast.parse(root, config, fast_tracked, fast_content_dir, fast_output_dir, true)) {
                tracked = std::move(fast_tracked);
                parsed = true;
            }
        }
    }
#endif
    if (!cache_used && !parsed) parsed = json::Document::for_each_array_item(
        source, "tracked",
        [&](json::Document&& entry) {
            if (!entry.is_object() || !entry.has("name") || !entry["name"].is_string() ||
                !entry.has("title") || !entry["title"].is_string() ||
                (entry.has("template") && !entry["template"].is_string())) {
                entries_valid = false;
                entry_error = "every tracked entry must be an object with string name/title fields and an optional string template field";
                return false;
            }

            TrackedInfo info{
                std::move(entry["name"].string),
                std::move(entry["title"].string),
                entry.has("template") ? std::move(entry["template"].string) : std::string{},
                {}
            };
            if (entry.has("type")) { if(!entry["type"].is_string()){entries_valid=false;entry_error="tracked type must be a string";return false;} info.type_mut()=entry["type"].string; }
            if (entry.has("frontmatter")) { if(!entry["frontmatter"].is_string()){entries_valid=false;entry_error="tracked frontmatter must be a string";return false;} info.frontmatter_mut()=entry["frontmatter"].string; }
            for (const auto& key : hook_keys) if (entry.has(key)) { if(!entry[key].is_string()||entry[key].string.empty()){entries_valid=false;entry_error="tracked build hook '"+key+"' must be a non-empty .f path string";return false;} info.build_hooks_mut()[key]=entry[key].string; }
            if(entry.object.size()>3 || (entry.object.size()==3 && !entry.has("template"))) {
            for (const auto& key : {"pre-build", "build", "post-build"}) if (entry.has(key)) {
                if (!entry[key].is_string() || entry[key].string.empty() || entry[key].string.find('\0') != std::string::npos || fs::path(entry[key].string).extension() != ".f") { entries_valid=false; entry_error="tracked '"+info.name+"': "+key+" must be a non-empty .f path string"; return false; }
                info.build_hooks_mut()[key]=entry[key].string;
            }
            for(const auto& phase:{"pre","post"})if(info.build_hooks_value().count(std::string(phase)+"-build")&&info.build_hooks_value().count(std::string(phase)+" build")){entries_valid=false;entry_error="tracked '"+info.name+"': configure only one generic "+phase+" build hook";return false;}
            if (entry.has("depends")) {
                if (!entry["depends"].is_array()) { entries_valid=false; entry_error="tracked '"+info.name+"': depends must be an array of tracked names"; return false; }
                std::unordered_set<std::string> names;
                for (const auto& value : entry["depends"].array) {
                    if (!value.is_string() || !valid_tracked_name(value.string) || !names.insert(value.string).second || value.string==info.name) { entries_valid=false; entry_error="tracked '"+info.name+"': invalid, duplicate or self dependency"; return false; }
                    info.mutable_pipeline().depends.push_back(value.string);
                }
            }
            }
            if (entry.has("content-ext")) {
                if (!entry["content-ext"].is_string()) {
                    entries_valid = false;
                    entry_error = "tracked content-ext must be a string";
                    return false;
                }
                info.content_ext_mut() = std::move(entry["content-ext"].string);
            }
            if (entry.has("output-ext")) {
                if (!entry["output-ext"].is_string()) {
                    entries_valid = false;
                    entry_error = "tracked output-ext must be a string";
                    return false;
                }
                info.output_ext_mut() = std::move(entry["output-ext"].string);
            }
            if (entry.has("minify")) {
                if (!entry["minify"].is_bool()) {
                    entries_valid = false;
                    entry_error = "tracked minify override must be a boolean";
                    return false;
                }
                info.minify_mut() = entry["minify"].boolean;
            }
            if (entry.has("paginate")) {
                const auto& paginate = entry["paginate"];
                if (!paginate.is_object() || !paginate.has("items-per-page") ||
                    !paginate["items-per-page"].is_number() ||
                    !std::isfinite(paginate["items-per-page"].num) ||
                    std::floor(paginate["items-per-page"].num) != paginate["items-per-page"].num ||
                    paginate["items-per-page"].num < 1) {
                    entries_valid = false;
                    entry_error = "tracked paginate must be an object with positive integer items-per-page";
                    return false;
                }
                PaginationConfig pagination;
                pagination.items_per_page = static_cast<std::size_t>(paginate["items-per-page"].num);
                if (paginate.has("template")) {
                    if (!paginate["template"].is_string()) {
                        entries_valid = false;
                        entry_error = "paginate template must be a string";
                        return false;
                    }
                    pagination.template_path = paginate["template"].string;
                }
                if (paginate.has("separator")) {
                    if (!paginate["separator"].is_string()) {
                        entries_valid = false;
                        entry_error = "paginate separator must be a string";
                        return false;
                    }
                    pagination.separator_path = paginate["separator"].string;
                }
                info.paginate_mut() = std::move(pagination);
            }
            if (!valid_tracked_name(info.name)) {
                entries_valid = false;
                entry_error = "tracked names must be project-relative and cannot contain '..' path components";
                return false;
            }
            if ((!info.content_ext_value().empty() && !filesystem::valid_extension(info.content_ext_value())) ||
                (!info.output_ext_value().empty() && !filesystem::valid_extension(info.output_ext_value()))) {
                entries_valid = false;
                entry_error = "tracked content-ext/output-ext overrides must begin with '.' and cannot contain path separators";
                return false;
            }

            bool template_conflict = false;
#ifndef _WIN32
            if (fast_dirs && simple_tracked_name(info.name) && simple_relative_string(info.template_path)) {
                const std::string name = mapped_name(info);
                const std::string content_rel = fast_content_dir + name + (info.content_ext_value().empty() ? config.content_ext : info.content_ext_value());
                const std::string output_rel = fast_output_dir + name + (info.output_ext_value().empty() ? config.output_ext : info.output_ext_value());
                template_conflict = content_rel == info.template_path || output_rel == info.template_path;
            } else
#endif
            {
                const fs::path derived_content = content_path_of(root, config, info).lexically_normal();
                const fs::path derived_output = output_path_of(root, config, info).lexically_normal();
                const fs::path template_path = (root / info.template_path).lexically_normal();
                template_conflict = !info.template_path.empty() &&
                    (derived_content == template_path || derived_output == template_path);
            }
            if (template_conflict) {
                entries_valid = false;
                entry_error = "tracked template path cannot be the same as its content or output path";
                return false;
            }
            tracked.emplace_back(std::move(info));
            return true;
        }, parse_error);

    if (cache_used) {
        for (std::size_t i = 0; i < tracked.size(); ++i) tracked[i].order = i;
        source.clear(); source.shrink_to_fit();
        const SourceStamp stamp_after = source_stamp_of(path);
        if (loaded_cache_version == kTrackedCacheVersionV2 && same_source_stamp(stamp_before, stamp_after)) {
            source_digest = source_digest_from_file(path, source_size);
            const SourceStamp digest_after = source_stamp_of(path);
            if (source_digest != 0 && same_source_stamp(stamp_before, digest_after))
                (void)write_tracked_cache(root, source_size, source_hash, config_hash, tracked, stamp_before, source_digest);
        }
        return true;
    }
    if (!parsed || !entries_valid) {
        const std::string details = entries_valid ? parse_error : entry_error;
        error = "invalid tracked.json" + (details.empty() ? "" : " (" + details + ")");
        tracked.clear();
        return false;
    }

#ifndef _WIN32
    if (fast_dirs) {
        for (const auto& info : tracked) {
            if (!simple_tracked_name(info.name)) { fast_dirs = false; break; }
        }
    }
#endif
    // Parsing no longer needs the tracked.json source. Release it before the
    // uniqueness/path pass so the source buffer does not overlap the largest
    // temporary validation allocation.
    source.clear();
    source.shrink_to_fit();

    // Uniqueness: no duplicate tracked names, no two entries resolving to the
    // same content path, no two entries resolving to the same output path.
    {
        std::vector<const std::string*> names;
        names.reserve(tracked.size());
        for (const auto& info : tracked) names.push_back(&info.name);
        std::sort(names.begin(), names.end(),
                  [](const std::string* a, const std::string* b) { return *a < *b; });
        for (std::size_t i = 1; i < names.size(); ++i) {
            if (*names[i - 1] == *names[i]) {
                error = "invalid tracked.json (duplicate tracked name '" + *names[i] + "')";
                tracked.clear();
                return false;
            }
        }
    }

    std::unordered_map<std::string, std::unordered_set<std::string>> sidecars;
    {
        std::vector<std::string> paths;
        paths.reserve(tracked.size());
#ifndef _WIN32
        if (fast_dirs) {
            for (const auto& info : tracked) {
                const std::string name = mapped_name(info);
                paths.push_back(fast_content_dir + name + (info.content_ext_value().empty() ? config.content_ext : info.content_ext_value()));
            }
        } else
#endif
        for (const auto& info : tracked)
            paths.push_back(content_path_of(root, config, info).lexically_normal().generic_string());
        std::sort(paths.begin(), paths.end());
        if (std::adjacent_find(paths.begin(), paths.end()) != paths.end()) {
            error = "invalid tracked.json (tracked entries resolve to the same content or output path)";
            tracked.clear();
            return false;
        }

        std::unordered_set<std::string_view> parents;
        for(const auto& path:paths){const auto slash=path.find_last_of('/');parents.insert(slash==std::string::npos?std::string_view("."):std::string_view(path).substr(0,slash));}
        // Sidecar discovery scans one directory per tracked parent. On large
        // projects with hundreds of thousands of content directories this is
        // the dominant project-open syscall cost; scan parents in parallel
        // (read-only) with per-thread maps and merge. Small projects keep the
        // simple sequential path. A derived directory-mtime cache avoids
        // re-reading unchanged directories; any mtime change or corrupt/missing
        // cache rescans and rewrites the cache.
        std::vector<std::string> parent_list;
        parent_list.reserve(parents.size());
        for (const auto parent : parents) parent_list.emplace_back(parent);
        parents.clear();
        struct SidecarCacheEntry { std::int64_t sec = 0; std::uint32_t nsec = 0; std::vector<std::string> names; };
        std::unordered_map<std::string, SidecarCacheEntry> sidecar_cache;
        bool sidecar_cache_loaded = false;
        std::atomic<bool> sidecar_cache_dirty{false};
        // Small projects scan in microseconds; reading/writing a cache file
        // would add syscalls and derived state for no benefit. Large projects
        // with many content directories use the persistent cache.
        const bool use_sidecar_cache = fast_dirs && (parent_list.size() >= 64 || tracked.size() >= large_project_threshold());
#ifndef _WIN32
        if (use_sidecar_cache) {
            auto bytes = filesystem::read_file_checked(root / ".nift/public/sidecar-cache.bin");
            if (bytes) {
                auto read32 = [&](std::size_t& pos, std::uint32_t& value) -> bool {
                    if (pos + 4 > bytes->size()) return false;
                    value = 0;
                    for (int i = 0; i < 4; ++i) value |= static_cast<std::uint32_t>(static_cast<unsigned char>((*bytes)[pos++])) << (8 * i);
                    return true;
                };
                auto read64 = [&](std::size_t& pos, std::uint64_t& value) -> bool {
                    std::uint32_t lo = 0, hi = 0;
                    if (!read32(pos, lo) || !read32(pos, hi)) return false;
                    value = static_cast<std::uint64_t>(lo) | (static_cast<std::uint64_t>(hi) << 32);
                    return true;
                };
                std::size_t pos = 0;
                if (bytes->size() >= 12 && bytes->compare(0, 8, "NIFTS1\0\0", 8) == 0) {
                    pos = 8;
                    std::uint32_t version = 0, count = 0;
                    if (read32(pos, version) && read32(pos, count) && version == 1 && count < 10000000) {
                        sidecar_cache_loaded = true;
                        sidecar_cache.reserve(count * 2);
                        for (std::uint32_t i = 0; i < count && sidecar_cache_loaded; ++i) {
                            std::uint32_t path_len = 0;
                            if (!read32(pos, path_len) || !path_len || path_len > 65536 || pos + path_len > bytes->size()) { sidecar_cache_loaded = false; break; }
                            std::string parent(bytes->data() + pos, path_len); pos += path_len;
                            std::uint64_t sec = 0; std::uint32_t nsec = 0, names = 0;
                            if (!read64(pos, sec) || !read32(pos, nsec) || !read32(pos, names) || names > 10000) { sidecar_cache_loaded = false; break; }
                            SidecarCacheEntry entry;
                            entry.sec = static_cast<std::int64_t>(sec); entry.nsec = nsec;
                            for (std::uint32_t j = 0; j < names; ++j) {
                                std::uint32_t len = 0;
                                if (!read32(pos, len) || !len || len > 4096 || pos + len > bytes->size()) { sidecar_cache_loaded = false; break; }
                                entry.names.emplace_back(bytes->data() + pos, len); pos += len;
                            }
                            if (!sidecar_cache_loaded) break;
                            sidecar_cache.emplace(std::move(parent), std::move(entry));
                        }
                        if (pos != bytes->size()) sidecar_cache_loaded = false;
                    }
                }
                if (!sidecar_cache_loaded) sidecar_cache.clear();
            }
        }
#endif
        auto scan_parent = [&](const std::string& parent, std::unordered_map<std::string, std::unordered_set<std::string>>& out) -> bool {
            auto collect = [&](std::string_view filename) {
                if (filename.size() < 2 || filename.substr(filename.size() - 2) != ".f") return;
                bool match = false;
                for (const auto suffix : {".build.f", ".pre-build.f", ".post-build.f", "-pre-build.f", "-post-build.f"}) {
                    const std::string_view ending(suffix);
                    if (filename.size() >= ending.size() && filename.substr(filename.size() - ending.size()) == ending) { match = true; break; }
                }
                if (match) out[parent].emplace(filename);
            };
#ifdef _WIN32
            const auto pattern = (fs::path(parent) / "*.f").native();
            WIN32_FIND_DATAW data;
            const HANDLE handle = FindFirstFileW(pattern.c_str(), &data);
            if (handle != INVALID_HANDLE_VALUE) {
                struct CloseFind { HANDLE value; ~CloseFind() { FindClose(value); } } close{handle};
                do { collect(fs::path(data.cFileName).generic_u8string()); } while (FindNextFileW(handle, &data));
                return true;
            }
            return false;
#else
            // Fast paths store project-relative parent keys; resolve them against
            // the project root so invocation from a subdirectory still works.
            std::string scan_path;
            if (fast_dirs && !parent.empty() && parent.front() != '/') {
                scan_path = root.native();
                if (scan_path.empty() || scan_path.back() != '/') scan_path.push_back('/');
                scan_path += parent;
            } else scan_path = parent;
            // Names only: ordinary content must not allocate fs::path per entry.
            using Directory = std::unique_ptr<DIR, int(*)(DIR*)>;
            Directory directory(opendir(scan_path.c_str()), closedir);
            if (!directory) return false;
            while (const auto* entry = readdir(directory.get())) collect(entry->d_name);
            return true;
#endif
        };
        const std::size_t thread_count = parent_list.size() < 64
            ? 1 : std::min<std::size_t>(std::max(1u, std::thread::hardware_concurrency()), parent_list.size());
        auto process_parents = [&](std::size_t begin, std::size_t stride,
                                   std::unordered_map<std::string, std::unordered_set<std::string>>& out,
                                   std::vector<std::pair<std::string, SidecarCacheEntry>>& updates) {
            (void)updates;
            for (std::size_t index = begin; index < parent_list.size(); index += stride) {
                const std::string& parent = parent_list[index];
                if (!fast_dirs) { scan_parent(parent, out); continue; }
#ifndef _WIN32
                const std::string scan_path = (parent.empty() || parent.front() == '/')
                    ? parent : (root.native().empty() ? parent : (root.native().back() == '/' ? root.native() + parent : root.native() + "/" + parent));
                struct stat st{};
                if (::stat(scan_path.c_str(), &st) != 0) { scan_parent(parent, out); continue; }
                std::int64_t sec = 0; std::uint32_t nsec = 0;
#ifdef __APPLE__
                sec = st.st_mtimespec.tv_sec; nsec = static_cast<std::uint32_t>(st.st_mtimespec.tv_nsec);
#else
                sec = st.st_mtim.tv_sec; nsec = static_cast<std::uint32_t>(st.st_mtim.tv_nsec);
#endif
                const auto cached = sidecar_cache.find(parent);
                if (sidecar_cache_loaded && cached != sidecar_cache.end() &&
                    cached->second.sec == sec && cached->second.nsec == nsec) {
                    if (!cached->second.names.empty()) {
                        auto& destination = out[parent];
                        destination.insert(cached->second.names.begin(), cached->second.names.end());
                    }
                    continue;
                }
                if (!scan_parent(parent, out)) continue;
                sidecar_cache_dirty.store(true, std::memory_order_relaxed);
                SidecarCacheEntry entry; entry.sec = sec; entry.nsec = nsec;
                const auto found = out.find(parent);
                if (found != out.end()) entry.names.assign(found->second.begin(), found->second.end());
                updates.emplace_back(parent, std::move(entry));
#else
                scan_parent(parent, out);
#endif
            }
        };
        if (thread_count == 1) {
            std::vector<std::pair<std::string, SidecarCacheEntry>> updates;
            process_parents(0, 1, sidecars, updates);
            for (auto& [parent, entry] : updates) sidecar_cache[parent] = std::move(entry);
        } else {
            std::vector<std::unordered_map<std::string, std::unordered_set<std::string>>> partial(thread_count);
            std::vector<std::vector<std::pair<std::string, SidecarCacheEntry>>> update_lists(thread_count);
            std::vector<std::thread> workers;
            workers.reserve(thread_count);
            for (std::size_t t = 0; t < thread_count; ++t) {
                workers.emplace_back([&, t] {
                    process_parents(t, thread_count, partial[t], update_lists[t]);
                });
            }
            for (auto& worker : workers) worker.join();
            for (auto& part : partial)
                for (auto& [parent, names] : part) {
                    auto& destination = sidecars[parent];
                    destination.insert(names.begin(), names.end());
                }
            for (auto& list : update_lists)
                for (auto& [parent, entry] : list) sidecar_cache[parent] = std::move(entry);
        }
        if (pending_sidecar_cache && use_sidecar_cache && (sidecar_cache_dirty.load(std::memory_order_relaxed) || !sidecar_cache_loaded)) {
            std::string out;
            out.append("NIFTS1\0\0", 8);
            auto put32 = [&](std::uint32_t v) { for (int i = 0; i < 4; ++i) out.push_back(static_cast<char>(v >> (8 * i))); };
            auto put64 = [&](std::uint64_t v) { put32(static_cast<std::uint32_t>(v)); put32(static_cast<std::uint32_t>(v >> 32)); };
            put32(1);
            put32(static_cast<std::uint32_t>(parent_list.size()));
            for (const auto& parent : parent_list) {
                const auto it = sidecar_cache.find(parent);
                const SidecarCacheEntry* entry = it == sidecar_cache.end() ? nullptr : &it->second;
                put32(static_cast<std::uint32_t>(parent.size())); out.append(parent);
                put64(entry ? static_cast<std::uint64_t>(entry->sec) : 0);
                put32(entry ? entry->nsec : 0);
                put32(entry ? static_cast<std::uint32_t>(entry->names.size()) : 0);
                if (entry) for (const auto& name : entry->names) { put32(static_cast<std::uint32_t>(name.size())); out.append(name); }
            }
            *pending_sidecar_cache = std::move(out);
        }
        parent_list.clear();
        paths.clear();
#ifndef _WIN32
        if (fast_dirs) {
            for (const auto& info : tracked) {
                const std::string name = mapped_name(info);
                paths.push_back(fast_output_dir + name + (info.output_ext_value().empty() ? config.output_ext : info.output_ext_value()));
            }
        } else
#endif
        for (const auto& info : tracked)
            paths.push_back(output_path_of(root, config, info).lexically_normal().generic_string());
        std::sort(paths.begin(), paths.end());
        if (std::adjacent_find(paths.begin(), paths.end()) != paths.end()) {
            error = "invalid tracked.json (tracked entries resolve to the same content or output path)";
            tracked.clear();
            return false;
        }
    }

    if(!sidecars.empty()) for (auto& info : tracked) {
        std::string parent_key;
        std::string stem;
        std::string parent_prefix;
        bool fast_parent = false;
#ifndef _WIN32
        if (fast_dirs) {
            const std::string name = mapped_name(info);
            const std::string extension = info.content_ext_value().empty() ? config.content_ext : info.content_ext_value();
            const std::string relative = fast_content_dir + name + extension;
            const std::size_t slash = relative.find_last_of('/');
            parent_key = slash == std::string::npos ? "." : relative.substr(0, slash);
            const std::size_t filename_start = slash == std::string::npos ? 0 : slash + 1;
            std::string filename = relative.substr(filename_start);
            if (filename.size() >= extension.size() && filename.compare(filename.size() - extension.size(), extension.size(), extension) == 0)
                filename.resize(filename.size() - extension.size());
            stem = filename;
            parent_prefix = parent_key == "." ? std::string{} : parent_key + "/";
            fast_parent = true;
        }
#endif
        fs::path parent;
        if (!fast_parent) {
            const auto content = content_path_of(root, config, info).lexically_normal();
            parent = content.parent_path();
            parent_key = parent.empty() ? std::string(".") : parent.generic_string();
            stem = content.stem().generic_string();
        }
        const auto it=sidecars.find(parent_key);
        if(it==sidecars.end())continue;
        for (const auto& phase : {"pre-build", "build", "post-build"}) {
            // Existing explicit space-separated generic hooks take precedence too.
            const std::string legacy_key = std::string(phase)=="pre-build" ? "pre build" : "post build";
            if (info.build_hooks_value().count(phase) || (std::string(phase)!="build" && info.build_hooks_value().count(legacy_key))) continue;
            const std::string canonical=stem+"."+phase+".f";
            const std::string legacy=stem+"-"+phase+".f";
            if (it->second.count(canonical) && it->second.count(legacy) && std::string(phase)!="build") {error="tracked '"+info.name+"': both dotted and deprecated sidecars exist; remove or explicitly select one";return false;}
            if (it->second.count(canonical)) info.mutable_pipeline().discovered_hooks[phase]=fast_parent ? parent_prefix+canonical : (parent/canonical).lexically_relative(root).generic_string();
            else if (std::string(phase)!="build" && it->second.count(legacy)) info.mutable_pipeline().discovered_hooks[phase]=fast_parent ? parent_prefix+legacy : (parent/legacy).lexically_relative(root).generic_string();
        }
    }
    // Validation is linear and iterative: long chains cannot exhaust the C++ stack.
    bool any=false; for(const auto& info:tracked) any=any||!info.pipeline().depends.empty();
    if (any) {
        std::unordered_map<std::string,std::size_t> names; names.reserve(tracked.size());
        for(std::size_t i=0;i<tracked.size();++i) names.emplace(tracked[i].name,i);
        std::vector<unsigned char> color(tracked.size(),0);
        std::vector<std::pair<std::size_t,std::size_t>> stack;
        for(std::size_t start=0;start<tracked.size();++start) {
            if(color[start]) continue;
            color[start]=1; stack.emplace_back(start,0);
            while(!stack.empty()) {
                auto& frame=stack.back(); const auto& deps=tracked[frame.first].pipeline().depends;
                if(frame.second==deps.size()) {color[frame.first]=2;stack.pop_back();continue;}
                const auto& name=deps[frame.second++]; auto found=names.find(name);
                if(found==names.end()){error="tracked '"+tracked[frame.first].name+"': unknown prerequisite '"+name+"'";return false;}
                const auto next=found->second;
                if(color[next]==1){error="tracked dependency cycle: ";bool show=false;for(const auto& f:stack){show=show||f.first==next;if(show)error+=tracked[f.first].name+" -> ";}error+=tracked[next].name;return false;}
                if(!color[next]) {color[next]=1;stack.emplace_back(next,0);}
            }
        }
    }
    for (std::size_t i = 0; i < tracked.size(); ++i) tracked[i].order = i;
    if (fast_dirs) {
        bool cacheable = true;
        for (const auto& info : tracked) if (!tracked_entry_cacheable(info)) { cacheable = false; break; }
        const SourceStamp stamp_after = source_stamp_of(path);
        if (cacheable && source_digest != 0 && (!stamp_before.valid || same_source_stamp(stamp_before, stamp_after)))
            (void)write_tracked_cache(root, source_size, source_hash, config_hash, tracked, stamp_before, source_digest);
    }
    return true;
}


#ifndef _WIN32
bool load_tracked_targets(const fs::path& root, const Config& config,
                          const std::vector<std::string>& requested_names,
                          std::vector<TrackedInfo>& entries,
                          std::size_t& total_count, std::string& error) {
    (void)error;
    entries.clear();
    total_count = 0;
    std::string fast_content_dir, fast_output_dir;
    if (!simple_dir_string(config.content_dir, fast_content_dir) ||
        !simple_dir_string(config.output_dir, fast_output_dir)) return false;
    const fs::path source_path = root / ".nift/tracked.json";
    const SourceStamp stamp = source_stamp_of(source_path);
    if (!stamp.valid) return false;
    const fs::path cache_path = root / ".nift/public/tracked-cache.bin";
    int fd;
    do fd = ::open(cache_path.c_str(), O_RDONLY | O_CLOEXEC);
    while (fd < 0 && errno == EINTR);
    if (fd < 0) return false;
    struct stat st{};
    if (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) ||
        st.st_size < static_cast<off_t>(kTrackedCacheV3HeaderSize)) { ::close(fd); return false; }
    const std::uint64_t file_size = static_cast<std::uint64_t>(st.st_size);
    std::array<unsigned char, kTrackedCacheV3HeaderSize> header{};
    std::size_t header_read = 0;
    while (header_read < header.size()) {
        const ssize_t n = ::pread(fd, header.data() + header_read, header.size() - header_read, static_cast<off_t>(header_read));
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { ::close(fd); return false; }
        header_read += static_cast<std::size_t>(n);
    }
    if (std::memcmp(header.data(), kTrackedCacheMagic, 16) != 0) { ::close(fd); return false; }
    auto get32 = [&](std::size_t at) { std::uint32_t v = 0; std::memcpy(&v, header.data() + at, 4); return v; };
    auto get64 = [&](std::size_t at) { std::uint64_t v = 0; std::memcpy(&v, header.data() + at, 8); return v; };
    auto geti64 = [&](std::size_t at) { std::int64_t v = 0; std::memcpy(&v, header.data() + at, 8); return v; };
    if (get32(16) != kTrackedCacheVersionV5) { ::close(fd); return false; }
    const std::uint64_t stored_source_hash = get64(24);
    const std::uint64_t stored_config_hash = get64(32);
    const std::uint64_t stored_size = get64(40);
    const std::uint32_t count = get32(48);
    const std::uint32_t template_count = get32(52);
    const std::uint64_t stored_source_digest = get64(120);
    const std::uint64_t cache_generation_ns =
        (static_cast<std::uint64_t>(get32(92)) << 32) | static_cast<std::uint64_t>(get32(76));
    (void)stored_source_hash;
    if (stored_config_hash != tracked_config_hash(config) ||
        stored_size != stamp.size || count < large_project_threshold() || count > (1u << 27) ||
        template_count > (1u << 20) ||
        geti64(64) != stamp.mtime_seconds || get32(72) != stamp.mtime_nanoseconds ||
        geti64(80) != stamp.ctime_seconds || get32(88) != stamp.ctime_nanoseconds ||
        (stamp.mtime_nanoseconds == 0 && stamp.ctime_nanoseconds == 0)) {
        ::close(fd); return false;
    }
    if (stored_source_digest == 0) { ::close(fd); return false; }
    const bool force_full_validation = [] {
        const char* value = std::getenv("NIFT_TRACKED_FULL_VALIDATE");
        return value && *value && std::string(value) != "0";
    }();
    const bool stats_enabled = [] {
        const char* value = std::getenv("NIFT_TRACKED_STATS");
        return value && *value && std::string(value) != "0";
    }();
    const std::uint64_t source_latest_ns = stamp_latest_ns(stamp);
    bool metadata_settled = false;
    if (!force_full_validation) {
        // A matching source stamp is safe to trust only after a conservative
        // race window has elapsed since the newest source timestamp; this
        // protects coarse/multigrain filesystems and same-tick edits. A small
        // validation witness records a completed full-digest check once the
        // source has settled, so the next targeted build can take the fast path.
        if (cache_generation_ns > 0 && cache_generation_ns > source_latest_ns &&
            cache_generation_ns - source_latest_ns > kTrackedValidationRaceWindowNs) {
            metadata_settled = true;
        } else {
            const auto witness = read_tracked_validation(root);
            if (witness_matches(witness, stamp, stored_source_digest) &&
                witness.validated_at_ns > source_latest_ns &&
                witness.validated_at_ns - source_latest_ns > kTrackedValidationRaceWindowNs) {
                metadata_settled = true;
            }
        }
    }
    if (!metadata_settled) {
        const std::uint64_t actual_digest = source_digest_from_file(source_path, stamp.size);
        if (actual_digest == 0 || actual_digest != stored_source_digest) {
            if (stats_enabled) std::fprintf(stderr, "NIFT_TRACKED_STATS validation=full-digest-mismatch\n");
            ::close(fd); return false;
        }
        const std::uint64_t now_ns = current_unix_ns();
        if (now_ns > source_latest_ns && now_ns - source_latest_ns > kTrackedValidationRaceWindowNs)
            write_tracked_validation(root, stored_source_digest, stamp, now_ns);
        if (stats_enabled) std::fprintf(stderr, "NIFT_TRACKED_STATS validation=full-digest\n");
    } else if (stats_enabled) {
        std::fprintf(stderr, "NIFT_TRACKED_STATS validation=metadata-fast-path\n");
    }
    const std::uint64_t records_offset = get64(96);
    const std::uint64_t record_offsets_offset = get64(104);
    const std::uint64_t index_offset = get64(112);
    const std::uint64_t template_offsets_offset = kTrackedCacheV3HeaderSize;
    const std::uint64_t template_offsets_size = (static_cast<std::uint64_t>(template_count) + 1) * sizeof(std::uint32_t);
    if (template_offsets_offset > file_size || template_offsets_size > file_size - template_offsets_offset ||
        records_offset < template_offsets_offset + template_offsets_size ||
        records_offset > record_offsets_offset || record_offsets_offset > file_size) {
        ::close(fd); return false;
    }
    const std::uint64_t template_blob_offset = template_offsets_offset + template_offsets_size;
    const std::uint64_t record_offsets_size = (static_cast<std::uint64_t>(count) + 1) * sizeof(std::uint32_t);
    if (record_offsets_size > file_size - record_offsets_offset) { ::close(fd); return false; }
    const std::uint64_t record_offsets_end = record_offsets_offset + record_offsets_size;
    if (record_offsets_end > std::numeric_limits<std::uint64_t>::max() - 7) { ::close(fd); return false; }
    const std::uint64_t record_checksums_offset = align8_tracked(record_offsets_end);
    const std::uint64_t checksums_size = static_cast<std::uint64_t>(count) * sizeof(std::uint64_t);
    if (record_checksums_offset > file_size || checksums_size > file_size - record_checksums_offset ||
        record_checksums_offset + checksums_size > index_offset || index_offset > file_size) {
        ::close(fd); return false;
    }
    constexpr std::uint32_t kIndexBlockRecords = 64;
    const std::uint64_t index_hashes_size = static_cast<std::uint64_t>(count) * sizeof(std::uint64_t);
    const std::uint64_t index_block_count = (static_cast<std::uint64_t>(count) + kIndexBlockRecords - 1) / kIndexBlockRecords;
    const std::uint64_t index_block_checksums_offset = index_offset + index_hashes_size;
    const std::uint64_t index_block_checksums_size = index_block_count * sizeof(std::uint64_t);
    const std::uint64_t index_indices_offset = index_block_checksums_offset + index_block_checksums_size;
    const std::uint64_t index_size = index_hashes_size + index_block_checksums_size + static_cast<std::uint64_t>(count) * sizeof(std::uint32_t);
    if (index_size > file_size - index_offset || index_offset + index_size != file_size) {
        ::close(fd); return false;
    }
    // Close the cache descriptor on every exit once validation has passed.
    struct CloseFd { int fd; ~CloseFd() { if (fd >= 0) ::close(fd); } } close_fd{fd};
    auto pread_at = [&](std::uint64_t offset, void* out, std::size_t length) -> bool {
        if (offset > file_size || length > file_size - offset) return false;
        auto* target = static_cast<unsigned char*>(out);
        std::size_t got = 0;
        while (got < length) {
            const ssize_t n = ::pread(fd, target + got, length - got, static_cast<off_t>(offset + got));
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) return false;
            got += static_cast<std::size_t>(n);
        }
        return true;
    };
    auto read_u32 = [&](std::uint64_t offset, std::uint32_t& out) -> bool {
        unsigned char raw[4];
        if (!pread_at(offset, raw, sizeof(raw))) return false;
        std::memcpy(&out, raw, sizeof(raw));
        return true;
    };
    auto read_u64 = [&](std::uint64_t offset, std::uint64_t& out) -> bool {
        unsigned char raw[8];
        if (!pread_at(offset, raw, sizeof(raw))) return false;
        std::memcpy(&out, raw, sizeof(raw));
        return true;
    };
    const std::uint64_t template_blob_size = records_offset - template_blob_offset;

    auto read_template = [&](std::uint32_t id, std::string& out) -> bool {
        if (id >= template_count) return false;
        std::uint32_t a = 0, b = 0;
        const std::uint64_t base = template_offsets_offset + static_cast<std::uint64_t>(id) * 4;
        if (!read_u32(base, a) || !read_u32(base + 4, b)) return false;
        if (a > b || b > template_blob_size) return false;
        out.resize(b - a);
        if (!out.empty() && !pread_at(template_blob_offset + a, out.data(), out.size())) return false;
        return true;
    };
    auto read_record = [&](std::uint32_t index, TrackedInfo& out) -> bool {
        if (index >= count) return false;
        std::uint32_t begin = 0, end = 0;
        const std::uint64_t offsets_at = record_offsets_offset + static_cast<std::uint64_t>(index) * 4;
        if (!read_u32(offsets_at, begin) || !read_u32(offsets_at + 4, end)) return false;
        if (begin > end || end > record_offsets_offset - records_offset) return false;
        const std::uint64_t pos = records_offset + begin;
        if (pos > record_offsets_offset || record_offsets_offset - pos < 12) return false;
        std::uint32_t nl = 0, tl = 0, template_id = 0;
        if (!read_u32(pos, nl) || !read_u32(pos + 4, tl) || !read_u32(pos + 8, template_id)) return false;
        if (nl == 0 || nl > (1u << 20) || tl > (1u << 22) || template_id >= template_count) return false;
        if (12 + static_cast<std::uint64_t>(nl) + tl != static_cast<std::uint64_t>(end - begin)) return false;
        if (static_cast<std::uint64_t>(nl) + tl > record_offsets_offset - pos - 12) return false;
        std::string name(nl, '\0'), title(tl, '\0');
        if (!pread_at(pos + 12, name.data(), nl)) return false;
        if (tl && !pread_at(pos + 12 + nl, title.data(), tl)) return false;
        std::string templ;
        if (!read_template(template_id, templ)) return false;
        std::uint64_t stored_checksum = 0;
        if (!read_u64(record_checksums_offset + static_cast<std::uint64_t>(index) * sizeof(std::uint64_t), stored_checksum)) return false;
        if (stored_checksum != tracked_record_checksum(nl, tl, template_id, name.data(), title.data(), templ)) return false;
        if (!valid_tracked_name(name) || !simple_tracked_name(name) ||
            (!templ.empty() && !simple_relative_string(templ))) return false;
        if (!templ.empty()) {
            const std::string mapped = mapped_name(TrackedInfo{name, std::string{}, std::string{}, {}});
            if (fast_content_dir + mapped + config.content_ext == templ ||
                fast_output_dir + mapped + config.output_ext == templ) return false;
        }
        out = TrackedInfo{std::move(name), std::move(title), std::move(templ), {}};
        out.order = index;
        return true;
    };
    const std::uint64_t hashes_offset = index_offset;
    const std::uint64_t indices_offset = index_indices_offset;
    auto hash_at = [&](std::size_t i, std::uint64_t& value) -> bool {
        return read_u64(hashes_offset + static_cast<std::uint64_t>(i) * sizeof(std::uint64_t), value);
    };
    auto index_at = [&](std::size_t i, std::uint32_t& value) -> bool {
        return read_u32(indices_offset + static_cast<std::uint64_t>(i) * sizeof(std::uint32_t), value);
    };
    std::vector<unsigned char> verified_blocks(static_cast<std::size_t>((index_block_count + 7) / 8), 0);
    auto verify_hash_block = [&](std::size_t probe, std::uint32_t* seen, std::size_t& seen_count) -> bool {
        const std::uint32_t block = static_cast<std::uint32_t>(probe / kIndexBlockRecords);
        const unsigned char bit = static_cast<unsigned char>(1u << (block & 7u));
        if (verified_blocks[block >> 3] & bit) return true;
        for (std::size_t i = 0; i < seen_count; ++i) if (seen[i] == block) return true;
        if (seen_count < 64) seen[seen_count++] = block;
        std::uint64_t stored = 0;
        if (!read_u64(index_block_checksums_offset + static_cast<std::uint64_t>(block) * sizeof(std::uint64_t), stored)) return false;
        const std::size_t start = static_cast<std::size_t>(block) * kIndexBlockRecords;
        const std::size_t records = std::min<std::size_t>(kIndexBlockRecords, static_cast<std::size_t>(count) - start);
        std::array<unsigned char, 64 * sizeof(std::uint64_t)> hash_block{};
        std::array<unsigned char, 64 * sizeof(std::uint32_t)> index_block{};
        if (!pread_at(hashes_offset + static_cast<std::uint64_t>(start) * sizeof(std::uint64_t),
                      hash_block.data(), records * sizeof(std::uint64_t))) return false;
        if (!pread_at(indices_offset + static_cast<std::uint64_t>(start) * sizeof(std::uint32_t),
                      index_block.data(), records * sizeof(std::uint32_t))) return false;
        const std::uint64_t actual = tracked_index_block_checksum(
            reinterpret_cast<const char*>(hash_block.data()),
            reinterpret_cast<const char*>(index_block.data()), records);
        if (actual != stored) return false;
        verified_blocks[block >> 3] |= bit;
        return true;
    };
    auto verify_index_absent = [&](std::uint64_t wanted) -> bool {
        std::uint32_t seen[64]; std::size_t seen_count = 0;
        std::size_t lo = 0, hi = count;
        while (lo < hi) {
            const std::size_t mid = lo + (hi - lo) / 2;
            if (!verify_hash_block(mid, seen, seen_count)) return false;
            std::uint64_t value = 0;
            if (!hash_at(mid, value)) return false;
            if (value < wanted) lo = mid + 1;
            else hi = mid;
        }
        return true;
    };
    std::unordered_set<std::string> seen;
    for (const auto& requested : requested_names) {
        if (!seen.insert(requested).second) continue;
        if (!valid_tracked_name(requested) || !simple_tracked_name(requested)) continue;
        const std::uint64_t wanted = tracked_name_hash(requested);
        std::size_t lo = 0, hi = count;
        while (lo < hi) {
            const std::size_t mid = lo + (hi - lo) / 2;
            std::uint64_t value = 0;
            if (!hash_at(mid, value)) return false;
            if (value < wanted) lo = mid + 1;
            else hi = mid;
        }
        bool found = false;
        std::uint32_t verify_seen[64]; std::size_t verify_seen_count = 0;
        for (std::size_t pos = lo; pos < count; ++pos) {
            std::uint64_t value = 0;
            if (!hash_at(pos, value)) return false;
            if (value != wanted) break;
            if (!verify_hash_block(pos, verify_seen, verify_seen_count)) return false;
            std::uint32_t record_index = 0;
            if (!index_at(pos, record_index)) return false;
            TrackedInfo info;
            if (!read_record(record_index, info)) return false;
            if (info.name == requested) {
                entries.emplace_back(std::move(info));
                found = true;
                break;
            }
        }
        if (!found && !verify_index_absent(wanted)) return false;
    }
    // The selected records are only authoritative for the source snapshot the
    // cache validation was bound to. A concurrent source modification during
    // validation rejects the indexed path so the caller falls back to a full
    // load instead of building from mixed tracking state.
    if (!same_source_stamp(stamp, source_stamp_of(source_path))) {
        entries.clear();
        return false;
    }
    total_count = count;
    return true;
}
#else
bool load_tracked_targets(const fs::path&, const Config&, const std::vector<std::string>&,
                          std::vector<TrackedInfo>& entries, std::size_t& total_count, std::string&) {
    entries.clear();
    total_count = 0;
    return false;
}
#endif

bool discover_target_hooks(const fs::path& root, const Config& config,
                           std::vector<TrackedInfo>& tracked, std::string& error) {
    for (auto& info : tracked) {
        const std::string relative = relative_of(root, content_path_of(root, config, info).lexically_normal());
        const std::size_t slash = relative.find_last_of('/');
        const std::string parent = slash == std::string::npos ? std::string{} : relative.substr(0, slash);
        const std::size_t start = slash == std::string::npos ? 0 : slash + 1;
        const std::string filename = relative.substr(start);
        const std::string extension = info.content_ext_value().empty() ? config.content_ext : info.content_ext_value();
        if (filename.size() <= extension.size() ||
            filename.compare(filename.size() - extension.size(), extension.size(), extension) != 0) continue;
        const std::string stem = filename.substr(0, filename.size() - extension.size());
        const std::string prefix = parent.empty() ? std::string{} : parent + "/";
        auto present = [&](const std::string& name) {
            return filesystem::path_exists(root / fs::path(prefix + name));
        };
        for (const auto& phase : {"pre-build", "build", "post-build"}) {
            const std::string canonical = stem + "." + phase + ".f";
            const std::string legacy = stem + "-" + phase + ".f";
            const bool canonical_present = present(canonical);
            const bool legacy_present = std::string(phase) != "build" && present(legacy);
            if (canonical_present && legacy_present) {
                error = "tracked '" + info.name + "': both dotted and deprecated sidecars exist; remove or explicitly select one";
                return false;
            }
            if (canonical_present) info.mutable_pipeline().discovered_hooks[phase] = prefix + canonical;
            else if (legacy_present) info.mutable_pipeline().discovered_hooks[phase] = prefix + legacy;
        }
    }
    return true;
}

} // namespace project_read
