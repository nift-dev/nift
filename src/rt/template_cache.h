#pragma once
// CP24 isolate-owned immutable code cache. No filesystem validation or page state.
#include "rt/source_map.h"
#include "rt/template.h"

#include <list>
#include <memory>
#include <string>
#include <string_view>

namespace nift::rt {

struct TemplateUnit {
    std::string path;
    std::string source;
    std::unique_ptr<const Program> program;
    SourceMap source_map;
    bool website = false;
    std::vector<TemplateSlot> slots;
    std::vector<TemplateDisplaySpan> display;
    std::vector<std::vector<std::string>> slot_scopes;
    std::vector<std::string> inherited_variables;
    bool declares_template_variables = false;
    std::uint32_t display_offset(std::uint32_t expression) const;
};

struct TemplateLookup {
    std::shared_ptr<const TemplateUnit> unit;
    std::string reason;
    std::uint32_t offset = 0;
    bool reused = false;
};
struct RejectedTemplateUnit {
    std::string path;
    std::string source;
    std::string reason;
    std::uint32_t offset = 0;
    bool website = false;
    std::vector<std::string> inherited_variables;
};

// A cache must remain on its owning isolate/thread: rt constants use non-atomic
// reference counts. Returned units must obey the same ownership restriction.
// Limits bound retained source bytes and entry count, not the active VM heap.
class TemplateCache {
public:
    explicit TemplateCache(std::size_t entries = 16, std::size_t bytes = 4 * 1024 * 1024)
        : max_entries_(entries), max_bytes_(bytes) {}
    TemplateLookup lookup(std::string_view path, std::string_view source, bool website = false,
                          const std::vector<std::string>& inherited_variables = {});
    std::size_t entries() const { return units_.size(); }
    std::size_t source_bytes() const { return bytes_; }
    std::size_t variable_slot_count() const { return variable_table_.slots.size(); }
private:
    TemplateVariableTable variable_table_;
    std::size_t max_entries_, max_bytes_, bytes_ = 0;
    std::size_t rejected_bytes_ = 0;
    std::list<std::shared_ptr<const TemplateUnit>> units_;
    std::list<RejectedTemplateUnit> rejected_;
};

} // namespace nift::rt
