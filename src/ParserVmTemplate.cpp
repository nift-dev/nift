#include "ParserVmTemplate.h"
#include "ParserVmTemplateGraph.h"
#include "SourceView.h"
#include "rt/thread_owned.h"

#include <cstdlib>
#include <fstream>
#include <iostream>
#include <mutex>
#include <new>
#include <sstream>

namespace nift::detail::template_vm {
namespace {

std::string quoted(const std::string& text) {
    std::string out = "\"";
    for (unsigned char c : text) {
        if (c == '"' || c == '\\') out += '\\';
        if (c == '\n') out += "\\n";
        else if (c == '\r') out += "\\r";
        else if (c == '\t') out += "\\t";
        else if (c < 0x20) out += '?';
        else out += static_cast<char>(c);
    }
    return out + '"';
}

DiagnosticCode code_for(const rt::VmResult& run) {
    for (int i = 0; i < static_cast<int>(DiagnosticCode::Count); ++i) {
        const auto code = static_cast<DiagnosticCode>(i);
        if (!run.code.empty() && diagnostic_code_info(code).text == run.code) return code;
    }
    if (run.message == "division by zero") return DiagnosticCode::RuntimeDivisionByZero;
    return run.reason == rt::StopReason::Internal ? DiagnosticCode::InternalInvariantViolation
                                                : DiagnosticCode::InternalLegacyFailure;
}

} // namespace

void present_failure(RenderResult& result, const TrackedInfo& tracked, const Failure& failure) {
    result.ok = false;
    const auto view = SourceView::identity(failure.path, failure.source);
    std::size_t length = 1;
    if (failure.offset + 1 < failure.source.size() && failure.source.compare(failure.offset, 2, "$[") == 0) {
        const auto close = failure.source.find(']', failure.offset + 2);
        if (close != std::string::npos) length = close + 1 - failure.offset;
    }
    if (failure.offset < failure.source.size() && failure.source[failure.offset] == '@') {
        std::size_t end = failure.offset + 1;
        while (end < failure.source.size() && failure.source[end] >= 'a' && failure.source[end] <= 'z') ++end;
        if (end < failure.source.size() && failure.source[end] == '(') {
            // Admitted insertion arguments are static quoted paths, without
            // escapes or embedded ')'. Unsupported syntax has not executed.
            const auto close = failure.source.find(')', end + 1);
            if (close != std::string::npos) end = close + 1;
        }
        length = end - failure.offset;
    }
    auto display = view.locate(failure.offset, length);
    result.error = {tracked.name, display.source, display.line, failure.message,
                    display.column, display.source_line, display.source_length};
    auto semantic = display;
    auto code = DiagnosticCode::InternalLegacyFailure;
    if (failure.vm) {
        const auto& run = *failure.vm;
        code = code_for(run);
        if (run.error_origin) {
            // Presentation belongs to BuildError; preserve Error provenance
            // independently. No script-visible Error value is ever rewritten.
            semantic = view.locate(run.offset);
            semantic.source = run.origin_source;
            semantic.line = run.origin_line;
            semantic.column = run.origin_column;
        }
    }
    result.diagnostic = make_diagnostic(code, failure.message, std::move(semantic));
    if (failure.vm) result.diagnostic->catchable = failure.vm->catchable;
}

void report(const Statistics& stats, const std::string& page, bool ok, const std::string& message,
            bool fallback) {
    const char* destination = std::getenv("NIFT_TEMPLATE_STATS");
    if (!destination || !*destination || std::string_view(destination) == "0") return;
    // Reporting cannot change an execution's result (including allocation
    // failure). It is diagnostic instrumentation, disabled during timings.
    try {
        std::ostringstream line;
        line << "{\"vm_templates\":1,\"page\":" << quoted(page) << ",\"ok\":" << (ok ? "true" : "false")
             << ",\"compiles\":" << stats.compiles << ",\"cache_hits\":" << stats.hits
             << ",\"vm_executions\":" << stats.executions << ",\"compile_us\":" << stats.compile_us
             << ",\"lookup_us\":" << stats.lookup_us << ",\"setup_us\":" << stats.setup_us
             << ",\"execute_us\":" << stats.execute_us
             << ",\"fallback\":" << (fallback ? "true" : "false")
             << ",\"message\":" << quoted(message) << "}\n";
        static std::mutex mutex;
        std::lock_guard<std::mutex> lock(mutex);
        if (std::string_view(destination) == "1") std::cerr << line.str();
        else { std::ofstream output(destination, std::ios::app); output << line.str(); }
    } catch (...) { /* best-effort evidence only; never execution recovery */ }
}

} // namespace nift::detail::template_vm

namespace nift::detail {

bool render_template_on_vm(RenderHost& host, TrackedInfo& tracked, RenderResult& result,
                           std::string_view source, const std::filesystem::path& identity,
                           const RenderSource* page, bool require_content, bool observing,
                           bool restricted_paths, bool source_is_page, bool* fallback) {
    using namespace template_vm;
    if (fallback) *fallback = false;
    Statistics statistics;
    bool allow_fallback = false;
    const auto fallback_reason = [&](const std::string& message) -> bool {
        if (fallback) *fallback = true;
        report(statistics, tracked.name, false, "fallback: " + message, true);
        return false;
    };
    const auto refuse = [&](const std::string& message) -> bool {
        present_failure(result, tracked, {identity, std::string(source), message, 0, std::nullopt});
        report(statistics, tracked.name, false, message);
        return false;
    };
    try {
        const char* mode = std::getenv("NIFT_VM_TEMPLATES");
        allow_fallback = mode && std::string_view(mode) == "fallback";
        if (!mode || (std::string_view(mode) != "1" && std::string_view(mode) != "require" &&
                      std::string_view(mode) != "fallback"))
            return refuse("NIFT_VM_TEMPLATES requires 1 or require");
        if (host.root().empty() || restricted_paths) {
            const std::string message = "NIFT_VM_TEMPLATES refused: template-host-policy-context";
            return allow_fallback ? fallback_reason(message) : refuse(message);
        }
        // Initialisation is behind explicit opt-in. The cache belongs to this
        // worker's isolate, and contains no pointers into Invocation or Parser.
        auto& cache = nift::tls::owned<rt::TemplateCache>();
        Invocation invocation(host, tracked, result, page, observing, cache, statistics);
        const bool ok = invocation.prepare(source, identity, require_content, source_is_page) && invocation.execute();
        if (!ok) {
            // Admission refusals before any VM bytecode executes can fall back
            // to the legacy renderer in explicit fallback mode. Runtime errors
            // after execution has begun are never retried.
            const bool admission_refusal = statistics.executions == 0 &&
                invocation.failure.message.rfind("NIFT_VM_TEMPLATES refused:", 0) == 0;
            if (allow_fallback && admission_refusal) {
                if (fallback) *fallback = true;
                report(invocation.statistics, tracked.name, false,
                       "fallback: " + invocation.failure.message, true);
                return false;
            }
            present_failure(result, tracked, invocation.failure);
        }
        report(invocation.statistics, tracked.name, ok, ok ? std::string() : invocation.failure.message);
        return ok;
    } catch (const std::bad_alloc&) {
        return refuse("NIFT_VM_TEMPLATES internal failure: allocation failed");
    } catch (const std::exception& error) {
        return refuse("NIFT_VM_TEMPLATES internal failure: " + std::string(error.what()));
    } catch (...) {
        return refuse("NIFT_VM_TEMPLATES internal failure: unknown exception");
    }
}

} // namespace nift::detail
