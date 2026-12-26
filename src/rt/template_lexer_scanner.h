#pragma once
// CP24 template lexer scanner state and helper declarations for split lowering units.
#include "rt/template_internal.h"
#include <cstdint>
#include <set>
#include <string>
#include <string_view>
#include <vector>
namespace nift::rt::template_detail {
bool starts(std::string_view source, std::size_t at, std::string_view word);
std::size_t value_end(std::string_view source, std::size_t at);
bool control_word(std::string_view source, std::size_t at);
bool unsupported_directive_at(std::string_view source, std::size_t at);
std::size_t balanced_end(std::string_view source, std::size_t open, char opening, char closing);
std::string trim_string(std::string_view value);
bool identifier_text(std::string_view value);
bool metadata_slot_key(std::string_view key);
std::size_t top_level_find(std::string_view text, std::string_view token);

struct Scanner {
    std::string_view source;
    const std::vector<std::uint32_t>* origins = nullptr;
    Lowered* out = nullptr;
    bool website = false;
    std::string text;
    std::size_t text_origin = 0;
    std::size_t open_pre = 0;
    int pre = 0, comment = 0;
    bool deferred_context = false;
    int loop_depth = 0;
    std::set<std::string> local_variables;

    std::size_t origin_of(std::size_t local) const;
    void append_text(std::size_t at, std::string_view bytes);
    void flush_text();
    void refuse(std::string why, std::size_t at);
    bool html(std::size_t& at);
    bool rewrite_metadata(std::string_view expr, std::size_t expr_start,
                          std::set<std::string>& variables, std::string& rewritten);
    bool special(std::size_t& at, std::set<std::string>& variables);
    bool insertion(std::size_t& at, std::set<std::string>& variables);
    void lower_fragment(std::string_view fragment, const std::vector<std::uint32_t>& map,
                        std::set<std::string> variables, int loop_increment = 0);
    bool parse_block(std::size_t after_header, std::size_t& block_open, std::size_t& block_close);
    // Normalize one control block body with the legacy structural-line rules
    // and return the offset map back to this scanner's source coordinates.
    void normalized_body(std::size_t body_begin, std::size_t body_end, std::string& normalized,
                         std::vector<std::uint32_t>& map, bool& multiline);
    bool control(std::size_t& at, std::set<std::string>& variables);
    bool json_directive(std::size_t& at, std::set<std::string>& variables);
    void run(std::set<std::string> variables);
};
} // namespace nift::rt::template_detail
