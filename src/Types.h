#pragma once
#include "Diagnostic.h"
#include "tasks/TaskDefinition.h"
#include <filesystem>
#include <set>
#include <vector>
#include <string>
#include <utility>
#include <vector>
#include <set>
#include <optional>
#include <map>
#include <memory>

struct Config {
    std::string content_dir = "content/";
    std::string content_ext = ".html";
    std::string output_dir = "public/";
    std::string output_ext = ".html";
    std::string default_template = "templates/template.html";
    std::string incremental_mode = "modified";
    std::string template_engine = "legacy";
    std::set<std::string> minify_exts;
    std::map<std::string, std::string> contracts;
    std::vector<std::string> schema_files;
    std::vector<std::string> taxonomy_files;
    int build_threads = -1;
    std::map<std::string, std::string> build_hooks;
    // feature-site-dx: "strict-values": true turns an unknown root in a
    // template $[...] into a build error (default: published literally with a
    // warning). "no-warn": [kinds] silences build warnings by kind.
    bool strict_values = false;
    bool optional_content = false;
    std::set<std::string> no_warn;
    // Named task declarations (v4.25); string shorthand commands are still
    // accepted by the parser and represented as command-only definitions.
    std::map<std::string, nift::tasks::TaskDefinition> tasks;
    // v4.25 task-runner policy. Empty/zero values select task-runner defaults.
    std::string task_cache_dir;
    long long task_cache_max_bytes = 0;
    bool task_cache_retain_logs = false;
    std::string task_cache_namespace;
    int task_workers = 0;
    int task_cpu_budget = 0;
    long long task_memory_budget_mb = 0;
    bool tasks_only = false;
    // v4.26 task-runner extensions. These are parsed purely and never trigger
    // filesystem discovery during ordinary website builds.
    std::map<std::string, std::vector<std::string>> input_sets;
    std::map<std::string, std::vector<std::string>> output_sets;
    std::map<std::string, nift::tasks::ToolchainDefinition> toolchains;
    std::map<std::string, nift::tasks::ExternalInputDefinition> external_inputs;
    nift::tasks::WorkspaceConfig workspace;
    std::vector<nift::tasks::WorkspaceProject> workspace_projects;
    std::map<std::string, long long> resource_capacities;
    std::map<std::string, long long> workspace_resource_capacities;
    bool task_cache_worktrees = false;
    int task_restore_workers = 0;
    std::string task_cache_policy;
    std::string task_remote_cache_url;
    std::string task_remote_cache_namespace;
    std::string task_remote_cache_token_env = "NIFT_TASK_CACHE_TOKEN";
    std::string task_remote_cache_ca;
    std::string task_remote_cache_signing_key_env;
    bool task_remote_cache_sign_required = false;
    bool task_remote_cache_strict = false;
    int task_remote_timeout_seconds = 15;
    int task_remote_retries = 2;
    // v4.26 round 2 strict environment policy defaults.
    std::string task_env_mode = "inherit";
    std::vector<std::string> task_env_allow;
    std::vector<std::string> task_env_passthrough;
    std::vector<std::string> task_env_secrets;
    // v4.26 round 4 distributed execution policy.
    std::string task_coordinator_url;
    std::string task_coordinator_token_env = "NIFT_COORDINATOR_TOKEN";
    std::string task_coordinator_project = "default";
    int task_coordinator_timeout_seconds = 60;
    int task_coordinator_poll_ms = 100;
    bool task_coordinator_source = false;
};

// feature-site-dx: build warning kinds (stable names; used by --no-warn= and
// the "no-warn" config key). Warnings never change output or exit status.
inline const std::vector<std::string>& site_warning_kinds() {
    static const std::vector<std::string> kinds = {"unknown-directive", "path-outside-output", "unknown-value"};
    return kinds;
}

struct BuildWarning {
    std::string kind;
    std::filesystem::path source_file;
    std::size_t line = 0;
    std::size_t column = 0;
    std::size_t source_length = 1;
    std::string source_line;
    std::string message;
};

struct PaginationConfig {
    std::size_t items_per_page = 0;
    std::optional<std::string> template_path;
    std::optional<std::string> separator_path;
};

struct ItemBuildPipeline {
    std::vector<std::string> depends;
    std::map<std::string,std::string> discovered_hooks;
};
inline const ItemBuildPipeline empty_item_pipeline{};

struct TrackedExtras {
    std::string content_ext;
    std::string output_ext;
    std::optional<bool> minify;
    std::optional<PaginationConfig> paginate;
    std::optional<std::string> type;
    std::optional<std::string> frontmatter;
    std::map<std::string, std::string> build_hooks;
    std::shared_ptr<ItemBuildPipeline> build_pipeline{};
};

struct TrackedInfo {
    std::string name;
    std::string title;
    std::string template_path;
    std::shared_ptr<TrackedExtras> extras{};
    std::size_t order = static_cast<std::size_t>(-1);
    const std::string& content_ext_value() const { static const std::string empty; return extras ? extras->content_ext : empty; }
    std::string& content_ext_mut() { return ensure_extras().content_ext; }
    const std::string& output_ext_value() const { static const std::string empty; return extras ? extras->output_ext : empty; }
    std::string& output_ext_mut() { return ensure_extras().output_ext; }
    const std::optional<bool>& minify_value() const { static const std::optional<bool> empty; return extras ? extras->minify : empty; }
    std::optional<bool>& minify_mut() { return ensure_extras().minify; }
    const std::optional<PaginationConfig>& paginate_value() const { static const std::optional<PaginationConfig> empty; return extras ? extras->paginate : empty; }
    std::optional<PaginationConfig>& paginate_mut() { return ensure_extras().paginate; }
    const std::optional<std::string>& type_value() const { static const std::optional<std::string> empty; return extras ? extras->type : empty; }
    std::optional<std::string>& type_mut() { return ensure_extras().type; }
    const std::optional<std::string>& frontmatter_value() const { static const std::optional<std::string> empty; return extras ? extras->frontmatter : empty; }
    std::optional<std::string>& frontmatter_mut() { return ensure_extras().frontmatter; }
    const std::map<std::string, std::string>& build_hooks_value() const { static const std::map<std::string, std::string> empty; return extras ? extras->build_hooks : empty; }
    std::map<std::string, std::string>& build_hooks_mut() { return ensure_extras().build_hooks; }
    const ItemBuildPipeline& pipeline() const { return extras && extras->build_pipeline ? *extras->build_pipeline : empty_item_pipeline; }
    ItemBuildPipeline& mutable_pipeline() {
        auto& pipeline = ensure_extras().build_pipeline;
        if (!pipeline) pipeline = std::make_shared<ItemBuildPipeline>();
        else if (pipeline.use_count() != 1) pipeline = std::make_shared<ItemBuildPipeline>(*pipeline);
        return *pipeline;
    }
private:
    TrackedExtras& ensure_extras() {
        if (!extras) extras = std::make_shared<TrackedExtras>();
        else if (extras.use_count() != 1) extras = std::make_shared<TrackedExtras>(*extras);
        return *extras;
    }
};

struct BuildError {
    std::string tracked_name;
    std::filesystem::path source_file;
    std::size_t line = 0;
    std::string message;
    std::size_t column = 0;
    std::size_t source_length = 1;
    std::string source_line;

    BuildError() = default;
    BuildError(std::string tracked, std::filesystem::path source, std::size_t source_line_number,
               std::string error_message, std::size_t source_column = 0, std::string source_text = {},
               std::size_t source_span_length = 1)
        : tracked_name(std::move(tracked)), source_file(std::move(source)), line(source_line_number),
          message(std::move(error_message)), column(source_column), source_length(source_span_length),
          source_line(std::move(source_text)) {}
};

// Dynamic reads observed while rendering a page (Runtime 2.0 CP02). These are
// facts that can change rendered bytes without changing any file the page
// declared as a dependency: a path that was absent, the entry list of a
// directory or glob, and environment variables.
struct ReadObservations {
    std::set<std::string> absent;                               // paths observed missing
    std::map<std::string, std::string> listings;                // listing key -> fingerprint
    std::map<std::string, std::optional<std::string>> env;      // name -> value (nullopt = unset)
    bool environment_snapshot = false;                          // env() read the whole environment
    std::map<std::string, std::string> kinds;                   // existing path -> "file"/"dir"/...
    std::set<std::filesystem::path> written;                    // absolute paths this render wrote/removed
    std::optional<std::string> platform;                       // platform() value the render observed
    // feature-host-deps: existing paths a read could not open -> failure token
    // (filesystem::read_access_error); stale when the token changes.
    std::map<std::string, std::string> unreadable;
    void merge(const ReadObservations& other) {
        absent.insert(other.absent.begin(), other.absent.end());
        kinds.insert(other.kinds.begin(), other.kinds.end());
        unreadable.insert(other.unreadable.begin(), other.unreadable.end());
        written.insert(other.written.begin(), other.written.end());
        if (other.platform) platform = other.platform;
        listings.insert(other.listings.begin(), other.listings.end());
        env.insert(other.env.begin(), other.env.end());
        environment_snapshot = environment_snapshot || other.environment_snapshot;
    }
    bool empty() const { return absent.empty() && listings.empty() && env.empty() && kinds.empty() && unreadable.empty() && !environment_snapshot && !platform; }
};

struct RenderResult {
    bool ok = true;
    bool content_used = false;
    std::size_t content_count = 0;
    std::string output;
    BuildError error;
    std::optional<nift::detail::Diagnostic> diagnostic;
    std::set<std::string> dependencies;
    std::set<std::string> reqs;
    ReadObservations observed;
    std::vector<std::string> pagination_items;
    std::vector<std::string> pagination_outputs;
    std::size_t paginate_count = 0;
};

struct WatchExtension {
    std::string content_ext;
    std::string template_path;
    std::string output_ext;
};

struct WatchDirectory {
    std::string path;
    std::vector<WatchExtension> extensions;
};
