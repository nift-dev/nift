#include "rt/template_output.h"
#include "ParserHelpers.h"

// rt-lint: cold-file template output operation, outside ordinary dispatch
namespace nift::rt {

std::string template_indent_of(const std::string& output) {
    const auto newline = output.find_last_of('\n');
    std::string indent = newline == std::string::npos ? output : output.substr(newline + 1);
    for (char c : indent) {
        if (c == ' ' || c == '\t') continue;
        indent.assign(indent.size(), ' ');
        break;
    }
    return indent;
}

void template_append_block(std::string& output, const std::string& text, const std::string& indent) {
    nift::detail::append_indented(output, text, indent, 0);
}

void template_insert(std::string& output, const std::string& text) {
    template_append_block(output, text, template_indent_of(output));
}

} // namespace nift::rt
