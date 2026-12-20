// PA1 parity evidence: ProjectState (read-only project snapshot) must agree
// with ProjectInfo's read semantics exactly, must never write to disk, and must
// keep its shared read caches safe under concurrent readers.
#include "ProjectInfo.h"
#include "ProjectState.h"
#include "FileSystem.h"

#include <atomic>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace {

int failures = 0;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                   \
            ++failures;                                                                            \
        }                                                                                          \
    } while (0)

fs::path fixture_base() { return fs::current_path() / ".build" / "project-state-fixtures"; }

fs::path make_fixture(const std::string& name) {
    const fs::path root = fixture_base() / name;
    std::error_code error;
    fs::remove_all(root, error);
    fs::create_directories(root, error);
    return root;
}

void write_file(const fs::path& path, const std::string& contents) {
    std::error_code error;
    fs::create_directories(path.parent_path(), error);
    std::ofstream out(path, std::ios::binary);
    out << contents;
}

// Full recursive snapshot: relative path -> contents. Used to prove zero writes.
std::map<std::string, std::string> tree_snapshot(const fs::path& root) {
    std::map<std::string, std::string> snapshot;
    std::error_code error;
    for (fs::recursive_directory_iterator it(root, error), end; !error && it != end; it.increment(error)) {
        if (it->is_regular_file(error)) {
            std::ifstream in(it->path(), std::ios::binary);
            std::ostringstream buffer;
            buffer << in.rdbuf();
            snapshot[fs::relative(it->path(), root).generic_string()] = buffer.str();
        }
    }
    return snapshot;
}

bool any_info_json(const std::map<std::string, std::string>& snapshot) {
    for (const auto& [path, contents] : snapshot)
        if (path.find(".info.json") != std::string::npos) return true;
    return false;
}

bool configs_equal(const Config& a, const Config& b) {
    return a.content_dir == b.content_dir && a.content_ext == b.content_ext &&
           a.output_dir == b.output_dir && a.output_ext == b.output_ext &&
           a.default_template == b.default_template && a.incremental_mode == b.incremental_mode &&
           a.build_threads == b.build_threads && a.minify_exts == b.minify_exts && a.contracts == b.contracts;
}

bool tracked_equal(const TrackedInfo& a, const TrackedInfo& b) {
    if (a.name != b.name || a.title != b.title || a.template_path != b.template_path ||
        a.content_ext_value() != b.content_ext_value() || a.output_ext_value() != b.output_ext_value() || a.minify_value() != b.minify_value())
        return false;
    if (a.paginate_value().has_value() != b.paginate_value().has_value()) return false;
    if (a.paginate_value().has_value()) {
        if (a.paginate_value()->items_per_page != b.paginate_value()->items_per_page ||
            a.paginate_value()->template_path != b.paginate_value()->template_path ||
            a.paginate_value()->separator_path != b.paginate_value()->separator_path)
            return false;
    }
    return true;
}

const std::string kConfig = R"({
  "config": {
    "content-dir": "content/",
    "content-ext": ".html",
    "output-dir": "public/",
    "output-ext": ".html",
    "default-template": "templates/template.html",
    "incremental-mode": "modified",
    "build-threads": 4,
    "contracts": { "site": "content/site.json" },
    "minify-exts": [".css", ".js"]
  }
}
)";

const std::string kTracked = R"({
  "tracked": [
    { "name": "/", "title": "Home" },
    { "name": "about", "title": "About", "template": "templates/page.html" },
    { "name": "blog/", "title": "Blog",
      "paginate": { "items-per-page": 5, "template": "templates/blog.html", "separator": "templates/sep.html" } },
    { "name": "feed", "title": "Feed", "content-ext": ".xml", "output-ext": ".xml" },
    { "name": "scripts", "title": "Scripts", "content-ext": ".js", "output-ext": ".js", "minify": true }
  ]
}
)";

void write_valid_project(const fs::path& root) {
    write_file(root / ".nift/config.json", kConfig);
    write_file(root / ".nift/tracked.json", kTracked);
    for (const char* content : {"content/index.html", "content/about.html", "content/blog/index.html",
                                "content/feed.xml", "content/scripts.js"})
        write_file(root / content, "<p>content</p>");
    write_file(root / "content/site.json", R"({"site":{"name":"Nift"}})");
    for (const char* tpl : {"templates/template.html", "templates/page.html", "templates/blog.html",
                            "templates/sep.html"})
        write_file(root / tpl, "<html>@content</html>");
}

void test_valid_parity() {
    const fs::path root = make_fixture("valid");
    write_valid_project(root);

    ProjectInfo project;
    project.root = root;
    CHECK(project.load_config());
    CHECK(project.load_tracking());

    ProjectState state;
    std::string error;
    CHECK(state.open(root, error));

    CHECK(configs_equal(state.config(), project.config));
    CHECK(state.tracked().size() == project.tracked.size());
    CHECK(state.tracked().size() == 5);
    for (std::size_t i = 0; i < state.tracked().size(); ++i)
        CHECK(tracked_equal(state.tracked()[i], project.tracked[i]));

    for (const auto& info : project.tracked) {
        const TrackedInfo* mirrored = state.find(info.name);
        CHECK(mirrored != nullptr);
        if (mirrored) {
            CHECK(state.content_path(*mirrored) == project.content_path(info));
            CHECK(state.output_path(*mirrored) == project.output_path(info));
            CHECK(state.pagination_output_path(*mirrored, 1) == project.pagination_output_path(info, 1));
            CHECK(state.pagination_output_path(*mirrored, 3) == project.pagination_output_path(info, 3));
        }
    }
    CHECK(state.find("nope") == nullptr);
    CHECK(project.find("nope") == nullptr);
    CHECK(state.find("/") != nullptr);
    CHECK(state.relative(root / "content/about.html") == "content/about.html");

    // Hardcoded geometry spot-checks for the documented index/trailing-slash rules.
    const TrackedInfo* home = state.find("/");
    const TrackedInfo* blog = state.find("blog/");
    CHECK(home && state.content_path(*home) == root / "content/index.html");
    CHECK(home && state.output_path(*home) == root / "public/index.html");
    CHECK(blog && state.content_path(*blog) == root / "content/blog/index.html");
    CHECK(blog && state.pagination_output_path(*blog, 3) == root / "public/blog/3.html");
    const TrackedInfo* feed = state.find("feed");
    CHECK(feed && state.output_path(*feed) == root / "public/feed.xml");

    // D-002: a contract path may live outside the project. Both readers must
    // accept it (containment was removed intentionally).
    {
        const fs::path outside = make_fixture("valid-outside-contract");
        write_valid_project(outside);
        std::string config = kConfig;
        const std::string inside = R"("site": "content/site.json")";
        const auto at = config.find(inside);
        CHECK(at != std::string::npos);
        if (at != std::string::npos)
            config.replace(at, inside.size(), R"("site": "../secret.json")");
        write_file(outside / ".nift/config.json", config);

        ProjectInfo outside_project;
        outside_project.root = outside;
        CHECK(outside_project.load_config());
        CHECK(outside_project.load_tracking());
        CHECK(outside_project.config.contracts["site"] == "../secret.json");

        ProjectState outside_state;
        CHECK(outside_state.open(outside, error));
        CHECK(outside_state.config().contracts.count("site") != 0 &&
              outside_state.config().contracts.at("site") == "../secret.json");
    }

    // Concurrent shared reads: find + geometry are immutable; the read caches
    // are mutex-protected. 8 threads hammer both and must observe stable data.
    constexpr int kThreads = 8;
    constexpr int kIterations = 50;
    std::atomic<bool> ok{true};
    std::vector<std::thread> workers;
    for (int t = 0; t < kThreads; ++t) {
        workers.emplace_back([&] {
            for (int i = 0; i < kIterations; ++i) {
                if (state.find("about") == nullptr) ok = false;
                const std::string* source = state.read_shared_source(root / "content/about.html");
                if (source == nullptr || *source != "<p>content</p>") ok = false;
                std::string json_error;
                auto doc = state.read_shared_json(root / "content/site.json", json_error);
                if (doc == nullptr) ok = false;
            }
        });
    }
    for (auto& worker : workers) worker.join();
    CHECK(ok.load());
}

struct InvalidCase {
    const char* name;
    const char* config;
    const char* tracked;  // nullptr means don't write tracked.json
};

void test_invalid_parity() {
    const std::vector<InvalidCase> cases = {
        // Config-stage rejections (tracked.json is valid/absent; config fails).
        {"unknown-key", R"({"config":{"bogus":1}})", kTracked.c_str()},
        {"non-string-field", R"({"config":{"content-dir":3}})", kTracked.c_str()},
        {"empty-content-dir", R"({"config":{"content-dir":""}})", kTracked.c_str()},
        {"bad-extension", R"({"config":{"content-ext":"html"}})", kTracked.c_str()},
        {"bad-build-threads", R"({"config":{"build-threads":1.5}})", kTracked.c_str()},
        {"bad-contract-name", R"({"config":{"contracts":{"9bad":"content/site.json"}}})", kTracked.c_str()},
        {"reserved-contract", R"({"config":{"contracts":{"title":"content/site.json"}}})", kTracked.c_str()},
        {"contract-non-string", R"({"config":{"contracts":{"site":5}}})", kTracked.c_str()},
        {"minify-exts-not-array", R"({"config":{"minify-exts":"css"}})", kTracked.c_str()},
        {"minify-exts-unsupported", R"({"config":{"minify-exts":[".ts"]}})", kTracked.c_str()},
        {"bad-incremental-mode", R"({"config":{"incremental-mode":"wat"}})", kTracked.c_str()},
        {"config-not-object", R"({"config":[]})", kTracked.c_str()},
        {"no-config-member", R"({"settings":{}})", kTracked.c_str()},
        {"missing-config", nullptr, kTracked.c_str()},
        // Tracking-stage rejections (config is valid; tracked.json fails).
        {"missing-tracked", kConfig.c_str(), nullptr},
        {"malformed-tracked", kConfig.c_str(), "{ not json"},
        {"tracked-not-array", kConfig.c_str(), R"({"tracked":{"name":"x"}})"},
        {"entry-missing-name", kConfig.c_str(), R"({"tracked":[{"title":"X"}]})"},
        {"entry-non-string-title", kConfig.c_str(), R"({"tracked":[{"name":"a","title":3}]})"},
        {"bad-name-parent-component", kConfig.c_str(), R"({"tracked":[{"name":"../escape","title":"X"}]})"},
        {"bad-name-absolute", kConfig.c_str(), R"({"tracked":[{"name":"/abs","title":"X"}]})"},
        {"duplicate-name", kConfig.c_str(),
         R"({"tracked":[{"name":"about","title":"A"},{"name":"about","title":"B"}]})"},
        {"duplicate-path", kConfig.c_str(),
         R"({"tracked":[{"name":"/","title":"A"},{"name":"index","title":"B"}]})"},
        {"bad-extension-override", kConfig.c_str(),
         R"({"tracked":[{"name":"feed","title":"F","content-ext":"xml"}]})"},
        {"template-equals-content", kConfig.c_str(),
         R"({"tracked":[{"name":"about","title":"A","template":"content/about.html"}]})"},
        {"bad-paginate", kConfig.c_str(),
         R"({"tracked":[{"name":"blog/","title":"B","paginate":{"items-per-page":0}}]})"},
        {"paginate-non-int", kConfig.c_str(),
         R"({"tracked":[{"name":"blog/","title":"B","paginate":{"items-per-page":2.5}}]})"},
        {"minify-non-bool", kConfig.c_str(),
         R"({"tracked":[{"name":"scripts","title":"S","minify":"yes"}]})"},
    };

    for (const auto& test : cases) {
        const fs::path root = make_fixture(test.name);
        if (test.config != nullptr) write_file(root / ".nift/config.json", test.config);
        if (test.tracked != nullptr) write_file(root / ".nift/tracked.json", test.tracked);

        const auto before = tree_snapshot(root);

        ProjectInfo project;
        project.root = root;
        const bool project_ok = project.load_config() && project.load_tracking();

        ProjectState state;
        std::string error;
        const bool state_ok = state.open(root, error);

        // Parity: both must reject, and the embeddable error must be non-empty.
        CHECK(!state_ok);
        CHECK(!error.empty());
        CHECK(!project_ok);

        // Failed open is transactional: no config/tracked registry from the
        // failed candidate is observable, and the object is empty/unopened.
        CHECK(state.root().empty());
        CHECK(configs_equal(state.config(), Config{}));
        CHECK(state.tracked().empty());
        CHECK(state.find("about") == nullptr);
        CHECK(state.find("/") == nullptr);

        // Zero writes even on failure.
        CHECK(tree_snapshot(root) == before);
        if (tree_snapshot(root) != before)
            std::fprintf(stderr, "FAIL %s: ProjectState wrote to disk for case '%s'\n", __FILE__, test.name);
    }
}

void test_open_sequences() {
    // Successful open followed by a failed open: the failure must discard the
    // previously installed snapshot, leaving the object empty/unopened.
    {
        const fs::path valid = make_fixture("seq-valid");
        write_valid_project(valid);

        ProjectState state;
        std::string error;
        CHECK(state.open(valid, error));
        CHECK(state.find("about") != nullptr);

        const fs::path broken = make_fixture("seq-broken");
        write_file(broken / ".nift/config.json", kConfig);
        write_file(broken / ".nift/tracked.json", "{ not json");

        CHECK(!state.open(broken, error));
        CHECK(!error.empty());
        CHECK(state.root().empty());
        CHECK(configs_equal(state.config(), Config{}));
        CHECK(state.tracked().empty());
        CHECK(state.find("about") == nullptr);
        CHECK(state.find("/") == nullptr);
    }

    // Failed open followed by a successful open: the object recovers to a
    // complete, validated snapshot.
    {
        const fs::path broken = make_fixture("seq-broken-2");
        write_file(broken / ".nift/config.json", kConfig);
        write_file(broken / ".nift/tracked.json", "{ not json");

        ProjectState state;
        std::string error;
        CHECK(!state.open(broken, error));
        CHECK(state.root().empty());
        CHECK(state.tracked().empty());

        const fs::path valid = make_fixture("seq-valid-2");
        write_valid_project(valid);
        CHECK(state.open(valid, error));
        CHECK(state.find("about") != nullptr);
        CHECK(state.find("blog/") != nullptr);
        const TrackedInfo* home = state.find("/");
        CHECK(home && state.content_path(*home) == valid / "content/index.html");
    }

    // Malformed config failure, and valid config + malformed/missing tracked
    // failure, must each leave the object empty (no partial config from the
    // failed candidate).
    {
        const fs::path bad_cfg = make_fixture("seq-bad-config");
        write_file(bad_cfg / ".nift/config.json", R"({"config":{"bogus":1}})");
        write_file(bad_cfg / ".nift/tracked.json", kTracked);

        ProjectState state;
        std::string error;
        CHECK(!state.open(bad_cfg, error));
        CHECK(configs_equal(state.config(), Config{}));
        CHECK(state.tracked().empty());

        const fs::path bad_tracked = make_fixture("seq-bad-tracked");
        write_file(bad_tracked / ".nift/config.json", kConfig);
        write_file(bad_tracked / ".nift/tracked.json", "{ not json");

        CHECK(!state.open(bad_tracked, error));
        CHECK(configs_equal(state.config(), Config{}));
        CHECK(state.tracked().empty());

        const fs::path missing_tracked = make_fixture("seq-missing-tracked");
        write_file(missing_tracked / ".nift/config.json", kConfig);

        CHECK(!state.open(missing_tracked, error));
        CHECK(configs_equal(state.config(), Config{}));
        CHECK(state.tracked().empty());
        CHECK(state.root().empty());
    }
}

void test_zero_writes() {
    const fs::path root = make_fixture("zero-writes");
    write_valid_project(root);

    const auto before = tree_snapshot(root);
    CHECK(!any_info_json(before));

    ProjectState state;
    std::string error;
    CHECK(state.open(root, error));
    for (const auto& info : state.tracked()) {
        state.content_path(info);
        state.output_path(info);
        state.pagination_output_path(info, 2);
        state.read_shared_source(state.content_path(info));
    }
    std::string json_error;
    state.read_shared_json(root / "content/site.json", json_error);

    const auto after = tree_snapshot(root);
    CHECK(after == before);
    CHECK(!any_info_json(after));
}

void test_read_parity() {
    // ProjectState and ProjectInfo must agree that a failed read is a nullptr,
    // never an empty file: an empty-but-readable source is a successful read
    // (non-null, empty), a missing source fails with nullptr, and a POSIX
    // unreadable source fails with nullptr. Failed reads are never cached, so
    // restoring permissions must make the same path readable again. This pins
    // the semantic difference that the CLI @content/@input/template read path
    // must not silently render an unreadable source as empty content.
    const fs::path root = make_fixture("read-parity");
    write_file(root / ".nift/config.json", kConfig);
    write_file(root / ".nift/tracked.json", kTracked);
    write_file(root / "content/empty.html", "");
    const fs::path missing_path = root / "content/missing.html";
    write_file(missing_path, "");
    fs::remove(missing_path);

    ProjectInfo project;
    project.root = root;
    CHECK(project.load_config());
    CHECK(project.load_tracking());

    ProjectState state;
    std::string error;
    CHECK(state.open(root, error));

    // Empty readable: successful read, non-null, empty contents, from both.
    const fs::path empty_path = root / "content/empty.html";
    const std::string* pi_empty = project.read_shared_source(empty_path);
    const std::string* ps_empty = state.read_shared_source(empty_path);
    CHECK(pi_empty != nullptr);
    CHECK(pi_empty != nullptr && pi_empty->empty());
    CHECK(ps_empty != nullptr);
    CHECK(ps_empty != nullptr && ps_empty->empty());

    // Missing: nullptr from both (no successful read, never cached).
    CHECK(project.read_shared_source(missing_path) == nullptr);
    CHECK(state.read_shared_source(missing_path) == nullptr);

#if !defined(_WIN32)
    // Unreadable (POSIX chmod 000): nullptr from both, and never cached, so
    // the same path becomes readable again once permissions are restored.
    // The path is deliberately not read successfully before being made
    // unreadable: a successful read is cached for the rest of the process.
    const fs::path unreadable_path = root / "content/unreadable.html";
    write_file(unreadable_path, "<p>secret</p>");
    std::error_code perm_error;
    fs::permissions(unreadable_path, fs::perms::none, perm_error);
    CHECK(!perm_error);
    CHECK(project.read_shared_source(unreadable_path) == nullptr);
    CHECK(state.read_shared_source(unreadable_path) == nullptr);
    fs::permissions(unreadable_path, fs::perms::owner_read, perm_error);
    CHECK(!perm_error);
    const std::string* recovered = project.read_shared_source(unreadable_path);
    CHECK(recovered != nullptr);
    CHECK(recovered != nullptr && *recovered == "<p>secret</p>");
    const std::string* recovered_state = state.read_shared_source(unreadable_path);
    CHECK(recovered_state != nullptr);
    CHECK(recovered_state != nullptr && *recovered_state == "<p>secret</p>");
#endif
}

} // namespace

int main() {
    test_valid_parity();
    test_invalid_parity();
    test_open_sequences();
    test_zero_writes();
    test_read_parity();

    if (failures == 0) {
        std::printf("project-state parity test passed\n");
        return 0;
    }
    std::fprintf(stderr, "project-state parity test failed: %d check(s)\n", failures);
    return 1;
}
