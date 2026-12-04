#ifndef GALLT_SEMANTIC_GENERIC_EXPANDER_DETAIL_HPP
#define GALLT_SEMANTIC_GENERIC_EXPANDER_DETAIL_HPP

#include "generic_expander.hpp"
#include "generic_pattern.hpp"
#include "constant_folding.hpp"
#include "../common/literal.hpp"
#include "../lexer/lexer.hpp"
#include "../parser/parser.hpp"
#include "../parser/ast_text.hpp"
#include <algorithm>
#include <cstdlib>
#include <cstdio>
#include <functional>
#include <iomanip>
#include <limits>
#include <map>
#include <set>
#include <sstream>

namespace gallt {
    using namespace AST;

    namespace generic_expander_detail {
        inline std::string arguments_text(const GenericRef& ref) {
            std::string out;

            for (std::size_t i = 0; i < ref.arguments.size(); ++i) {
                if (i != 0) { out += ", "; }
                out += ref.arguments[i].display_text();
            }

            return out;
        }

        inline bool is_free_identifier(const std::string& name,
            const std::unordered_map<std::string, StructDefinition*>& structs) {
            if (AST::Type::is_builtin_name(name)) { return false; }
            return structs.find(name) == structs.end();
        }

        inline bool text_contains_compile_time_statement(
            const std::string& text) {
            std::string name = "<emit>";
            std::string_view source_view(text);
            std::string_view name_view(name);
            DiagnosticEngine scratch;
            Lexer lexer(source_view, name_view, scratch);
            bool previous_is_const = false;

            for (;;) {
                Token token = lexer.next_token();
                if (token.type == TokenType::EndOfFile) { return false; }
                if (token.type == TokenType::At) {
                    return true;
                }
                if (previous_is_const &&
                    (token.type == TokenType::Keyword_If ||
                        token.type == TokenType::Keyword_For ||
                        token.type == TokenType::Keyword_Break ||
                        token.type == TokenType::Keyword_Continue)) {
                    return true;
                }
                previous_is_const = token.type == TokenType::Keyword_Const;
            }
        }

    }
}

#endif
