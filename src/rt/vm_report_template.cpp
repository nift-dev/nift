#include "rt/vm_report_template.h"
#include "rt/native.h"
#include "rt/render.h"
#include "rt/string.h"
#include "rt/template_output.h"
#include "rt/vm_ops.h"
namespace nift::rt {
bool Vm::native_template(const Instr& in, const Proto* proto, Value* R, std::string& output, Fault& fault) {
    (void)proto;
    switch (static_cast<NativeId>(in.b)) {
        case NativeId::TemplateBinding: case NativeId::TemplateInsert: case NativeId::TemplateBindingValue: {
            const auto* values = options_.template_values;
            if (!values || !R[in.a].is(Kind::Int) || R[in.a].as_int() < 0 ||
                static_cast<std::uint64_t>(R[in.a].as_int()) >= values->size())
                return internal(fault, "missing template invocation slot");
            const auto slot = static_cast<std::size_t>(R[in.a].as_int());
            if (static_cast<NativeId>(in.b) == NativeId::TemplateInsert && options_.template_insert) {
                std::string resolved;
                const char* error = options_.template_insert(
                    options_.template_insert_context, static_cast<std::uint16_t>(slot), &resolved);
                if (error) return raise(fault, StopReason::Internal, error);
                template_insert(output, resolved);
                R[in.a] = Value();
                return true;
            }
            std::string resolved;
            const std::string* text_ptr = nullptr;
            const bool lazy_path = options_.template_path && options_.template_path_slots &&
                slot < options_.template_path_slots->size() && (*options_.template_path_slots)[slot];
            if (lazy_path) {
                const char* error = options_.template_path(options_.template_path_context,
                    static_cast<std::uint16_t>(slot), &resolved);
                if (error) return raise(fault, StopReason::Internal, error);
                text_ptr = &resolved;
            } else {
                text_ptr = &(*values)[slot];
            }
            const auto& text = *text_ptr;
            if (static_cast<NativeId>(in.b) == NativeId::TemplateBindingValue)
                R[in.a] = make_string(std::string_view(text));
            else {
                if (static_cast<NativeId>(in.b) == NativeId::TemplateInsert) template_insert(output, text);
                else output += text;
                R[in.a] = Value();
            }
            return true;
        }
        case NativeId::TemplateAppend: {
            if (!append_rendered(R[in.a], output))
                return raise(fault, StopReason::Internal, "unadmitted template output type");
            R[in.a] = Value();
            return true;
        }
        case NativeId::TemplateBlockBegin: {
            if (!options_.template_output) return internal(fault, "missing template output state");
            options_.template_output->blocks.push_back({output.size(), template_indent_of(output)});
            R[in.a] = Value();
            return true;
        }
        case NativeId::TemplateBlockEnd: {
            if (!options_.template_output || options_.template_output->blocks.empty())
                return internal(fault, "missing template output state");
            auto frame = std::move(options_.template_output->blocks.back());
            options_.template_output->blocks.pop_back();
            if (frame.offset > output.size()) return internal(fault, "template output offset");
            std::string segment = output.substr(frame.offset);
            output.resize(frame.offset);
            template_append_block(output, segment, frame.indent);
            R[in.a] = Value();
            return true;
        }
        case NativeId::TemplateLoopInit: {
            if (!options_.template_output) return internal(fault, "missing template output state");
            options_.template_output->loops.push_back({template_indent_of(output), true});
            R[in.a] = Value();
            return true;
        }
        case NativeId::TemplateLoopIter: {
            if (!options_.template_output || options_.template_output->loops.empty())
                return internal(fault, "missing template output state");
            auto& loop = options_.template_output->loops.back();
            if (!loop.first) { output.push_back('\n'); output += loop.indent; }
            loop.first = false;
            R[in.a] = Value();
            return true;
        }
        case NativeId::TemplateLoopDone: {
            if (!options_.template_output || options_.template_output->loops.empty())
                return internal(fault, "missing template output state");
            options_.template_output->loops.pop_back();
            R[in.a] = Value();
            return true;
        }
        default:
            return internal(fault, "unexpected template native opcode");
    }
}
} // namespace nift::rt
