#pragma once
// CP24 independent template front end. No legacy routing or fallback lives here.
#include "rt/proto.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>
#include <unordered_map>

namespace nift::rt {

enum class TemplateSlotKind : std::uint8_t { Metadata, Content, Input, Path };
struct TemplateSlot {
    TemplateSlotKind kind = TemplateSlotKind::Metadata;
    std::string name;
    std::uint32_t offset = 0;
    bool deferred = false;
};
struct TemplateDisplaySpan {
    std::uint32_t begin = 0, end = 0, marker = 0;
};

struct TemplateVariableTable {
    std::unordered_map<std::string, std::uint16_t> slots;
    std::size_t slot_count = 0;
};
struct TemplateCompileResult {
    std::unique_ptr<Program> program;
    std::string reason;
    std::uint32_t offset = 0;
    std::vector<TemplateSlot> slots;
    std::vector<TemplateDisplaySpan> display;
    std::vector<std::vector<std::string>> slot_scopes;
    bool declares_template_variables = false;
};

// Owns no page state. All code and original-source offsets are frozen before
// return; callers keep the original source for SourceMap/Error provenance.
// Unadmitted syntax refuses the complete unit before any instruction executes.
TemplateCompileResult compile_template(std::string_view source, bool website = false,
                                        const std::vector<std::string>& inherited_variables = {},
                                        TemplateVariableTable* variable_table = nullptr);

} // namespace nift::rt
