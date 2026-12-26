#pragma once
// CP24 insertion formatting and per-invocation template output state.
#include <cstddef>
#include <string>
#include <vector>
namespace nift::rt {
// Per-invocation output state for compiled template control blocks. Holds only
// output offsets and indentation strings; destroyed with the invocation.
struct TemplateOutputState {
    struct BlockFrame { std::size_t offset = 0; std::string indent; };
    struct LoopFrame { std::string indent; bool first = true; };
    std::vector<BlockFrame> blocks;
    std::vector<LoopFrame> loops;
};
std::string template_indent_of(const std::string& output);
void template_insert(std::string& output, const std::string& text);
void template_append_block(std::string& output, const std::string& text, const std::string& indent);
}
