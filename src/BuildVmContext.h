#pragma once
// A VM build-script context: the same PageObserver and write guard the legacy
// build path uses, handed to the VM through HostCallEnv. This does not move
// website rendering onto the VM (D-053): it is used only when a build script
// is explicitly executed on the VM by the build runner.
#include "BuildWriteGuard.h"
#include "PageObserver.h"
#include "ParserHost.h"
#include "rt/host/host_call.h"

#include <map>
#include <mutex>
#include <string>

namespace nift::build {

class PageWriteGuard final : public nift::rt::host::WriteGuard {
public:
    PageWriteGuard(const RenderHost& host, std::string tracked_name)
        : host_(host), tracked_name_(std::move(tracked_name)) {}

    bool check(const std::string& operation, const std::filesystem::path& path, bool removes,
               std::string& reason) const override {
        return guard_write(host_, tracked_name_, operation, path, removes, reason);
    }

private:
    const RenderHost& host_;
    std::string tracked_name_;
};


// Parallel tasks share one build context. Legacy gives each worker its own
// observations and merges them later; the VM's HostCalls share the page's
// observer and guard, so both are serialized here.
class LockedObserver final : public nift::rt::host::Observer {
public:
    LockedObserver(nift::rt::host::Observer& inner, std::mutex& mutex) : inner_(inner), mutex_(mutex) {}
    void presence(const std::filesystem::path& p, bool exists, std::string_view kind) override {
        std::lock_guard<std::mutex> lock(mutex_); inner_.presence(p, exists, kind);
    }
    void read(const std::filesystem::path& p, std::string_view bytes) override {
        std::lock_guard<std::mutex> lock(mutex_); inner_.read(p, bytes);
    }
    void open_read(const std::filesystem::path& p, std::string_view bytes) override {
        std::lock_guard<std::mutex> lock(mutex_); inner_.open_read(p, bytes);
    }
    void failed_read(const std::filesystem::path& p) override {
        std::lock_guard<std::mutex> lock(mutex_); inner_.failed_read(p);
    }
    void stream_open(const std::filesystem::path& p) override {
        std::lock_guard<std::mutex> lock(mutex_); inner_.stream_open(p);
    }
    void streamed_read(const std::filesystem::path& p, std::uint64_t size, const std::uint64_t* hash) override {
        std::lock_guard<std::mutex> lock(mutex_); inner_.streamed_read(p, size, hash);
    }
    void metadata_read(const std::filesystem::path& p) override {
        std::lock_guard<std::mutex> lock(mutex_); inner_.metadata_read(p);
    }
    void written(const std::filesystem::path& p) override {
        std::lock_guard<std::mutex> lock(mutex_); inner_.written(p);
    }
    void listing(const std::string& key, const std::filesystem::path& p) override {
        std::lock_guard<std::mutex> lock(mutex_); inner_.listing(key, p);
    }
    void environment(const std::string& name, const std::optional<std::string>& value) override {
        std::lock_guard<std::mutex> lock(mutex_); inner_.environment(name, value);
    }
    void environment_snapshot() override {
        std::lock_guard<std::mutex> lock(mutex_); inner_.environment_snapshot();
    }
    void platform(const std::string& value) override {
        std::lock_guard<std::mutex> lock(mutex_); inner_.platform(value);
    }

private:
    nift::rt::host::Observer& inner_;
    std::mutex& mutex_;
};

class LockedWriteGuard final : public nift::rt::host::WriteGuard {
public:
    LockedWriteGuard(const nift::rt::host::WriteGuard& inner, std::mutex& mutex)
        : inner_(inner), mutex_(mutex) {}
    bool check(const std::string& operation, const std::filesystem::path& path, bool removes,
               std::string& reason) const override {
        std::lock_guard<std::mutex> lock(mutex_);
        return inner_.check(operation, path, removes, reason);
    }

private:
    const nift::rt::host::WriteGuard& inner_;
    std::mutex& mutex_;
};

struct VmBuildHost {
    nift::rt::host::PathPolicy policy;
    PageObserver observer;
    PageWriteGuard guard;
    std::mutex observation_mutex;
    LockedObserver locked_observer;
    LockedWriteGuard locked_guard;
    nift::rt::host::HostCallEnv env;

    VmBuildHost(const RenderHost& host, RenderResult& result, const std::string& tracked_name, bool observing,
                const std::map<std::string, std::string>* environment_overrides = nullptr)
        : policy(nift::rt::host::policy_from_environment(false, host.root())),
          observer(host, result, PageObserver::Mode{observing, false}),
          guard(host, tracked_name),
          locked_observer(observer, observation_mutex),
          locked_guard(guard, observation_mutex) {
        env.trace = parser_host_trace();
        env.observer = &locked_observer;
        env.paths = &policy;
        env.write_guard = &locked_guard;
        env.environment_overrides = environment_overrides;
    }
};

} // namespace nift::build
