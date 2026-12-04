#ifndef GALLT_CODEGEN_CODEGEN_DETAIL_HPP
#define GALLT_CODEGEN_CODEGEN_DETAIL_HPP

#include "codegen.hpp"
#include "../common/literal.hpp"
#include "../semantic/constant_folding.hpp"
#include "../semantic/builtin_catalog.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <sstream>
#include <stdexcept>
#include <system_error>

namespace gallt {
    using namespace AST;

    namespace codegen_detail {

    inline bool is_llvm_identifier_char(unsigned char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_' || c == '$' || c == '.' ||
            c == '-';
    }

    inline bool is_llvm_identifier_start(unsigned char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            c == '_' || c == '$' || c == '.' || c == '-';
    }

    inline std::string llvm_mangle_identifier(std::string_view text) {
        static constexpr char kHexDigits[] = "0123456789abcdef";
        std::string out;
        out.reserve(text.size());

        for (unsigned char c : text) {
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                (c >= '0' && c <= '9') || c == '_') {
                out.push_back(static_cast<char>(c));
            } else {
                out.push_back('$');
                out.push_back(kHexDigits[(c >> 4) & 0xF]);
                out.push_back(kHexDigits[c & 0xF]);
            }
        }

        return out;
    }

    inline std::string llvm_escape_identifier(std::string_view text) {
        static constexpr char kHexDigits[] = "0123456789abcdef";
        std::string out = "\"";
        out.reserve(text.size() + 2);

        for (unsigned char c : text) {
            if (c >= 0x20 && c <= 0x7E && c != '"' && c != '\\') {
                out.push_back(static_cast<char>(c));
            } else {
                out.push_back('\\');
                out.push_back(kHexDigits[(c >> 4) & 0xF]);
                out.push_back(kHexDigits[c & 0xF]);
            }
        }

        out.push_back('"');
        return out;
    }

    inline std::string llvm_identifier_operand(char sigil,
        std::string_view text) {
        std::string out(1, sigil);
        if (text.empty()) {
            out += "\"\"";
            return out;
        }

        bool plain = is_llvm_identifier_start(
            static_cast<unsigned char>(text.front()));
        for (unsigned char c : text) {
            plain = plain && is_llvm_identifier_char(c);
        }

        out += plain ? std::string(text) : llvm_escape_identifier(text);
        return out;
    }

    inline std::string llvm_mangled_operand(char sigil,
        std::string_view text) {
        return std::string(1, sigil) + llvm_mangle_identifier(text);
    }

    inline std::string llvm_escape_bytes(const std::string& bytes) {
        std::string out = "c\"";

        for (unsigned char b : bytes) {
            char nibbles[] = "0123456789abcdef";
            switch (b) {
            case '\\': out += "\\\\"; break;
            case '"': out += "\\22"; break;
            case '\n': out += "\\0A"; break;
            case '\r': out += "\\0D"; break;
            case '\t': out += "\\09"; break;
            default:
                if (b >= 0x20 && b <= 0x7E) {
                    out.push_back(static_cast<char>(b));
                } else {
                    out += "\\";
                    out.push_back(nibbles[(b >> 4) & 0xF]);
                    out.push_back(nibbles[b & 0xF]);
                }
            }
        }

        out += '"';
        return out;
    }

    inline std::string llvm_float_constant_text(std::string text) {
        if (text.empty()) {
            return text;
        }

        if (text == "inf" || text == "+inf") {
            return "0x7FF0000000000000";
        }

        if (text == "-inf") {
            return "0xFFF0000000000000";
        }

        if (text == "nan" || text == "+nan" || text == "-nan") {
            return "0x7FF8000000000000";
        }

        if (text.find('.') == std::string::npos) {
            const std::size_t exponent = text.find_first_of("eE");

            if (exponent == std::string::npos) {
                text += ".0";
            } else {
                text.insert(exponent, ".0");
            }
        }

        return text;
    }

    inline bool line_accepts_debug_metadata(const std::string& line) {
        if (line.empty()) { return false; }
        if (line.front() == '@' || line.front() == '!') { return false; }
        if (line.back() == ':') { return false; }
        if (line == "}") { return false; }
        if (line.rfind("define ", 0) == 0) { return false; }
        if (line.rfind("declare ", 0) == 0) { return false; }
        if (line.rfind("source_filename", 0) == 0) { return false; }
        if (line.rfind("target ", 0) == 0) { return false; }
        if (line.rfind("attributes ", 0) == 0) { return false; }
        if (line.rfind("phi ", 0) == 0) { return false; }
        if (line.find(" = phi ") != std::string::npos) { return false; }
        if (line.find(" = ") != std::string::npos) {
            if (line.find(" = global ") != std::string::npos) { return false; }
            if (line.find(" = private ") != std::string::npos) { return false; }
            if (line.find(" = constant ") != std::string::npos) { return false; }
            if (line.find(" = internal ") != std::string::npos) { return false; }
            if (line.find(" = type ") != std::string::npos) { return false; }
            return true;
        }

        static const char* kInstructionPrefixes[] = {
            "ret ", "br ", "switch ", "unreachable", "store ", "call ",
            "invoke ", "resume ", "fence ",
        };

        for (const char* prefix : kInstructionPrefixes) {
            if (line.rfind(prefix, 0) == 0) { return true; }
        }

        return false;
    }

    inline std::string escape_metadata_string(const std::string& text) {
        std::string out;
        out.reserve(text.size());

        for (char c : text) {
            if (c == '\\' || c == '"') {
                out.push_back('\\');
            }
            out.push_back(c);
        }

        return out;
    }

    inline std::string strip_literal_quotes(std::string_view lexeme) {
        if (lexeme.size() >= 2 &&
            ((lexeme.front() == '"' && lexeme.back() == '"') ||
             (lexeme.front() == '\'' && lexeme.back() == '\''))) {
            lexeme.remove_prefix(1);
            lexeme.remove_suffix(1);
        }

        return std::string(lexeme);
    }

    }
}

#endif
