#include "rt/template.h"
#include "rt/template_lexer.h"

#include "rt/compiler.h"
#include "rt/native.h"
#include "rt/parser.h"
#include "rt/unit_check.h"

#include <utility>

// rt-lint: cold-file template compilation; never entered by legacy routing
namespace nift::rt {
namespace template_detail {

void Lowered::append(std::string_view text, std::size_t origin) {
    script.append(text.data(), text.size());
    offsets.insert(offsets.end(), text.size(), static_cast<std::uint32_t>(origin));
}

void Lowered::mapped(std::string_view text, std::size_t origin) {
    for (std::size_t k = 0; k < text.size(); ++k) append(text.substr(k, 1), origin + k);
}

void Lowered::expression(std::string_view text, std::size_t origin) {
    append("print(", origin);
    mapped(text, origin);
    append(");\n", origin);
}

void Lowered::statement(std::string_view text, std::size_t origin) {
    mapped(text, origin);
    append(";\n", origin + text.size());
}

void Lowered::marker(TemplateMarkerKind kind, std::size_t origin) {
    const auto call = static_cast<std::uint32_t>(script.size());
    append("print(", origin);
    const auto argument = static_cast<std::uint32_t>(script.size());
    append("0);\n", origin);
    markers.push_back({call, argument, kind});
}

void Lowered::literal(std::string_view text, std::size_t origin) {
    if (text.empty()) return;
    append("print(\"", origin);
    for (char c : text) {
        switch (c) {
            case '\\': append("\\\\", origin); break;
            case '"': append("\\\"", origin); break;
            case '\n': append("\\n", origin); break;
            case '\r': append("\\r", origin); break;
            case '\t': append("\\t", origin); break;
            // Generated literals must not trigger script interpolation.
            case '$': append("\");print(\"$\");print(\"", origin); break;
            default: append(std::string_view(&c, 1), origin); break;
        }
    }
    append("\");\n", origin);
}

bool Lowered::binding(TemplateSlotKind kind, std::string name, std::size_t origin,
                      const std::set<std::string>* scope, bool deferred_slot) {
    if (slots.size() >= 65535) return refuse("template-slot-limit", origin);
    const auto index = static_cast<std::uint16_t>(slots.size());
    slots.push_back({kind, std::move(name), static_cast<std::uint32_t>(origin), deferred_slot});
    slot_scopes.emplace_back();
    if (scope) for (const auto& variable : *scope)
        if (variable.rfind("__m", 0) != 0) slot_scopes.back().push_back(variable);
    const auto call = static_cast<std::uint32_t>(script.size());
    append("print(", origin);
    sites.push_back({call, static_cast<std::uint32_t>(script.size()), index});
    append("0);\n", origin);
    return true;
}

bool Lowered::value_binding(TemplateSlotKind kind, std::string name, std::size_t origin,
                            std::size_t variable_length, std::string& variable,
                            const std::set<std::string>* scope) {
    if (slots.size() >= 65535) return refuse("template-slot-limit", origin);
    const auto index = static_cast<std::uint16_t>(slots.size());
    slots.push_back({kind, std::move(name), static_cast<std::uint32_t>(origin)});
    slot_scopes.emplace_back();
    if (scope) for (const auto& item : *scope)
        if (item.rfind("__m", 0) != 0) slot_scopes.back().push_back(item);
    variable = "__m" + std::to_string(index);
    if (variable.size() < variable_length) variable.append(variable_length - variable.size(), '_');
    append(variable, origin);
    append(" := ", origin);
    const auto call = static_cast<std::uint32_t>(script.size());
    append("type(", origin);
    const auto argument = static_cast<std::uint32_t>(script.size());
    append("0);\n", origin);
    value_sites.push_back({call, argument, index});
    return true;
}

bool Lowered::refuse(std::string why, std::size_t at) {
    reason = std::move(why);
    offset = static_cast<std::uint32_t>(at);
    return false;
}

} // namespace template_detail

TemplateCompileResult compile_template(std::string_view source, bool website,
                                        const std::vector<std::string>& inherited_variables,
                                        TemplateVariableTable* variable_table) {
    TemplateCompileResult result;
#if defined(NIFT_TEMPLATE_MUTANT) && NIFT_TEMPLATE_MUTANT == 3
    result.reason = "template-entry-trap";
    return result;
#endif
    if (source.size() > 16 * 1024 * 1024) {
        result.reason = "template-source-limit";
        return result;
    }
    auto lowered = template_detail::lower(source, website, inherited_variables);
    if (!lowered.reason.empty()) {
        result.reason = std::move(lowered.reason);
        result.offset = lowered.offset;
        return result;
    }
    Ast ast(lowered.script);
    const auto parsed = parse_script(ast);
    const auto origin = [&](std::uint32_t offset) {
        return offset < lowered.offsets.size() ? lowered.offsets[offset] : 0u;
    };
    if (!parsed.ok) {
        result.reason = "template-expression-syntax";
        result.offset = origin(parsed.error.offset);
        return result;
    }
    const auto shape = check_unit_depth(ast, parsed.root);
    if (!shape.ok || first_opaque_node(ast, parsed.root) != kNoNode) {
        result.reason = "template-expression-opaque";
        result.offset = origin(shape.offset);
        return result;
    }
    for (std::size_t k = 0; k < ast.size(); ++k) {
        auto& node = ast.at(static_cast<NodeId>(k));
        if (node.kind != NodeKind::Number) continue;
        bool bound_number = false;
        for (const auto& site : lowered.sites) {
            if (node.begin != site.argument) continue;
            node.kind = NodeKind::TemplateSlot;
            node.flags = site.slot;
            bound_number = true;
            break;
        }
        if (!bound_number) for (const auto& site : lowered.value_sites) {
            if (node.begin != site.argument) continue;
            node.kind = NodeKind::TemplateSlot;
            node.flags = site.slot;
            break;
        }
    }
    const std::size_t previous_slot_count = variable_table ? variable_table->slot_count : 0;
    std::vector<std::string> added_variables;
    if (variable_table) {
        const auto rollback_variables = [&] {
            for (const auto& added : added_variables) variable_table->slots.erase(added);
            variable_table->slot_count = previous_slot_count;
        };
        const auto add_slot = [&](const std::string& variable_name) -> bool {
            if (variable_table->slots.count(variable_name)) return true;
            if (variable_table->slot_count >= 65535) return false;
            const auto slot = static_cast<std::uint16_t>(variable_table->slot_count++);
            variable_table->slots.emplace(variable_name, slot);
            added_variables.push_back(variable_name);
            return true;
        };
        const auto variable_limit = [&] {
            rollback_variables();
            result.reason = "template-variable-limit";
            result.offset = 0;
        };
        for (const auto& name : lowered.template_variables) {
            if (name == "__nift_loop_export") {
                if (!add_slot("loop")) { variable_limit(); return result; }
                if (!variable_table->slots.count(name)) {
                    variable_table->slots.emplace(name, variable_table->slots.find("loop")->second);
                    added_variables.push_back(name);
                }
                continue;
            }
            if (!add_slot(name)) { variable_limit(); return result; }
        }
    }
    CompileLimits limits;
    if (variable_table) limits.template_variables = &variable_table->slots;
    auto compiled = compile_unit(ast, parsed.root, limits);
    if (!compiled.program) {
        for (const auto& added : added_variables) variable_table->slots.erase(added);
        if (variable_table) variable_table->slot_count = previous_slot_count;
        result.reason = "template-expression:" + compiled.reason;
        result.offset = origin(compiled.offset);
        return result;
    }
    // Generated print sites are the ONLY print calls admitted by lower().
    // Rebind before publishing immutable code; never reinterpret public print.
    for (auto& proto : compiled.program->protos) {
        for (std::size_t k = 0; k < proto->code.size(); ++k) {
            auto& instruction = proto->code[k];
            if (instruction.op != OpCode::CallNative) continue;
            NativeId native = NativeId::TemplateAppend;
            bool bound = false;
            if (instruction.b == 0) {
                // Every generated print call is a template output operation;
                // explicit slot/marker sites override the default append.
                bound = true;
                for (const auto& site : lowered.sites) {
                    if (proto->offsets[k] != site.call) continue;
                    native = (lowered.slots[site.slot].kind == TemplateSlotKind::Metadata ||
                              lowered.slots[site.slot].kind == TemplateSlotKind::Path)
                        ? NativeId::TemplateBinding : NativeId::TemplateInsert;
                    break;
                }
                for (const auto& marker : lowered.markers) {
                    if (proto->offsets[k] != marker.call) continue;
                    switch (marker.kind) {
                        case template_detail::TemplateMarkerKind::BlockBegin:
                            native = NativeId::TemplateBlockBegin; break;
                        case template_detail::TemplateMarkerKind::BlockEnd:
                            native = NativeId::TemplateBlockEnd; break;
                        case template_detail::TemplateMarkerKind::LoopInit:
                            native = NativeId::TemplateLoopInit; break;
                        case template_detail::TemplateMarkerKind::LoopIter:
                            native = NativeId::TemplateLoopIter; break;
                        case template_detail::TemplateMarkerKind::LoopDone:
                            native = NativeId::TemplateLoopDone; break;
                    }
                    break;
                }
            }
            if (!bound) {
                for (const auto& site : lowered.value_sites) {
                    if (proto->offsets[k] != site.call) continue;
                    native = NativeId::TemplateBindingValue;
                    bound = true;
                    break;
                }
            }
            if (!bound) continue;
            instruction.b = static_cast<std::uint16_t>(native);
        }
        for (auto& offset : proto->offsets) offset = origin(offset);
    }
    result.program = std::move(compiled.program);
    result.slots = std::move(lowered.slots);
    result.display = std::move(lowered.display);
    result.slot_scopes = std::move(lowered.slot_scopes);
    result.declares_template_variables = lowered.declares_template_variables;
    return result;
}

} // namespace nift::rt
