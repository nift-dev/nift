#pragma once
// CP24/v4.22 lowering buffer shared by template scanner and compiler.
#include "rt/template.h"

#include <vector>
#include <set>

namespace nift::rt::template_detail {

struct SlotSite {
    std::uint32_t call = 0, argument = 0;
    std::uint16_t slot = 0;
};
struct ValueBindingSite {
    std::uint32_t call = 0, argument = 0;
    std::uint16_t slot = 0;
};
enum class TemplateMarkerKind : std::uint8_t {
    BlockBegin, BlockEnd, LoopInit, LoopIter, LoopDone
};
struct MarkerSite {
    std::uint32_t call = 0, argument = 0;
    TemplateMarkerKind kind = TemplateMarkerKind::BlockBegin;
};
struct Lowered {
    std::string script;
    std::vector<std::uint32_t> offsets;
    std::vector<TemplateSlot> slots;
    std::vector<SlotSite> sites;
    std::vector<ValueBindingSite> value_sites;
    std::vector<MarkerSite> markers;
    std::vector<TemplateDisplaySpan> display;
    bool expressions = false;
    bool host_expressions = false;
    std::set<std::string> template_variables;
    bool declares_template_variables = false;
    std::vector<std::vector<std::string>> slot_scopes;
    std::string reason;
    std::uint32_t offset = 0;
    void append(std::string_view text, std::size_t origin);
    void mapped(std::string_view text, std::size_t origin);
    void expression(std::string_view text, std::size_t origin);
    void literal(std::string_view text, std::size_t origin);
    void statement(std::string_view text, std::size_t origin);
    void marker(TemplateMarkerKind kind, std::size_t origin);
    bool binding(TemplateSlotKind kind, std::string name, std::size_t origin,
                 const std::set<std::string>* scope = nullptr, bool deferred_slot = false);
    bool value_binding(TemplateSlotKind kind, std::string name, std::size_t origin,
                       std::size_t variable_length, std::string& variable,
                       const std::set<std::string>* scope = nullptr);
    bool refuse(std::string why, std::size_t at);
};

} // namespace nift::rt::template_detail
