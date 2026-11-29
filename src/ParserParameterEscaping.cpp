#include "ParserParameterEscaping.h"

namespace nift::detail {

std::string unescape_parameter_string(const std::string& text) {
    std::string result;
    result.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '\\' && i + 1 < text.size()) {
            const char escaped = text[++i];
            if (escaped == '$') { result += '\\'; result += '$'; continue; }
            switch (escaped) {
                case 'n': result += '\n'; break;
                case 'r': result += '\r'; break;
                case 't': result += '\t'; break;
                case '\\': result += '\\'; break;
                case '"': result += '"'; break;
                case '\'': result += '\''; break;
                default: result += escaped; break;
            }
        } else {
            result += text[i];
        }
    }
    return result;
}

} // namespace nift::detail
