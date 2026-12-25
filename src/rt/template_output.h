#pragma once
// CP24 insertion formatting; the established template indent/trim operation.
#include <string>
#include <string>
namespace nift::rt {
std::string template_indent_of(const std::string& output);
void template_insert(std::string& output, const std::string& text);
void template_append_block(std::string& output, const std::string& text, const std::string& indent);
}
