#ifndef GALLT_COMMON_LITERAL_HPP
#define GALLT_COMMON_LITERAL_HPP

#include "token.hpp"
#include <cstdio>
#include <string>
#include <string_view>

namespace gallt {

    namespace literal {

        inline bool decode_escaped_bytes(std::string_view lexeme,
            char quote, bool first_only, std::string& out) {
            if (is_literal_string_lexeme(lexeme)) {
                out.assign(literal_string_content(lexeme));
                if (first_only && !out.empty()) {
                    out.resize(1);
                }
                return true;
            }

            std::string_view content = lexeme;
            if (content.size() >= 2 && content.front() == quote &&
                content.back() == quote) {
                content = content.substr(1, content.size() - 2);
            }

            out.clear();

            for (std::size_t i = 0; i < content.size(); ++i) {
                const char current = content[i];
                if (current != '\\') {
                    out.push_back(current);
                    continue;
                }

                if (++i >= content.size()) { return false; }
                const char escaped = content[i];

                switch (escaped) {
                case 'n':
                    out.push_back('\n');
                    break;
                case 't':
                    out.push_back('\t');
                    break;
                case 'r':
                    out.push_back('\r');
                    break;
                case 'b':
                    out.push_back('\b');
                    break;
                case 'a':
                    out.push_back('\a');
                    break;
                case 'f':
                    out.push_back('\f');
                    break;
                case 'v':
                    out.push_back('\v');
                    break;
                case '\\':
                    out.push_back('\\');
                    break;
                case '"':
                    out.push_back('"');
                    break;
                case '\'':
                    out.push_back('\'');
                    break;
                case 'x': {
                    int value = 0;
                    int digits = 0;

                    while (i + 1 < content.size() && digits < 2) {
                        const char candidate = content[i + 1];
                        int digit = -1;
                        if (candidate >= '0' && candidate <= '9') {
                            digit = candidate - '0';
                        } else if (candidate >= 'a' &&
                            candidate <= 'f') {
                            digit = candidate - 'a' + 10;
                        } else if (candidate >= 'A' &&
                            candidate <= 'F') {
                            digit = candidate - 'A' + 10;
                        }
                        if (digit < 0) { break; }
                        ++i;
                        value = value * 16 + digit;
                        ++digits;
                    }

                    if (digits == 0) { return false; }
                    out.push_back(static_cast<char>(value));
                    break;
                }
                default:
                    if (escaped >= '0' && escaped <= '7') {
                        int value = escaped - '0';
                        int digits = 1;

                        while (i + 1 < content.size() && digits < 3 &&
                            content[i + 1] >= '0' &&
                            content[i + 1] <= '7') {
                            ++i;
                            value = value * 8 + (content[i] - '0');
                            ++digits;
                        }
                        out.push_back(static_cast<char>(value));
                    } else {
                        out.push_back(escaped);
                    }
                    break;
                }
            }

            if (first_only && !out.empty()) {
                out.resize(1);
            }
            return true;
        }

        inline std::string escape_string_contents(
            std::string_view text) {
            std::string out;
            out.reserve(text.size());

            for (unsigned char byte : text) {
                switch (byte) {
                case '\\':
                    out += "\\\\";
                    break;
                case '"':
                    out += "\\\"";
                    break;
                case '\n':
                    out += "\\n";
                    break;
                case '\t':
                    out += "\\t";
                    break;
                case '\r':
                    out += "\\r";
                    break;
                case '\a':
                    out += "\\a";
                    break;
                default:
                    if (byte < 0x20 || byte == 0x7F) {
                        char buffer[8];
                        std::snprintf(buffer, sizeof(buffer),
                            "\\x%02x", byte);
                        out += buffer;
                    } else {
                        out.push_back(static_cast<char>(byte));
                    }
                    break;
                }
            }

            return out;
        }

        inline std::string escape_string_literal(
            std::string_view text) {
            return "\"" + escape_string_contents(text) + "\"";
        }

        inline std::string escape_char_literal(unsigned char byte) {
            switch (byte) {
            case '\\':
                return "'\\\\'";
            case '\'':
                return "'\\''";
            case '\n':
                return "'\\n'";
            case '\t':
                return "'\\t'";
            case '\r':
                return "'\\r'";
            case '\a':
                return "'\\a'";
            default:
                break;
            }

            if (byte < 0x20 || byte == 0x7F) {
                char buffer[8];
                std::snprintf(buffer, sizeof(buffer),
                    "'\\x%02x'", byte);
                return std::string(buffer);
            }
            return std::string("'") + static_cast<char>(byte) + "'";
        }

    }

}

#endif
