#ifndef GALLT_PARSER_PARSER_DETAIL_HPP
#define GALLT_PARSER_PARSER_DETAIL_HPP

#include "../parser/parser.hpp"
#include "ast_text.hpp"
#include "../semantic/constant_folding.hpp"
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <string>
#include <system_error>

namespace gallt {
    using namespace AST;

    namespace parser_detail {

        inline bool is_builtin_type_keyword(TokenType t) noexcept {
            switch (t) {
            case TokenType::Keyword_Int:
            case TokenType::Keyword_Lint:
            case TokenType::Keyword_Sint:
            case TokenType::Keyword_Uint:
            case TokenType::Keyword_Luint:
            case TokenType::Keyword_Suint:
            case TokenType::Keyword_Float:
            case TokenType::Keyword_Double:
            case TokenType::Keyword_Char:
            case TokenType::Keyword_Uchar:
            case TokenType::Keyword_Bool:
            case TokenType::Keyword_String:
            case TokenType::Keyword_File:
            case TokenType::Keyword_Reflect:
                return true;
            default:
                return false;
            }
        }

        inline bool is_builtin_or_void_type_keyword(TokenType t) noexcept {
            return is_builtin_type_keyword(t) || t == TokenType::Keyword_Void;
        }

        inline bool is_type_start_keyword(TokenType t) noexcept {
            return is_builtin_or_void_type_keyword(t) || t == TokenType::Keyword_Const;
        }

        inline std::string unquote_string(std::string_view lexeme) {
            if (is_literal_string_lexeme(lexeme)) {
                return std::string(literal_string_content(lexeme));
            }

            if (lexeme.size() >= 2 && lexeme.front() == '"' && lexeme.back() == '"') {
                lexeme.remove_prefix(1);
                lexeme.remove_suffix(1);
            }

            return std::string(lexeme);
        }

        inline std::string compile_time_initializer_text(
            const gallt::AST::Initializer* init) {
            using namespace gallt::AST;
            if (init == nullptr) { return std::string(); }
            if (auto* expression =
                dynamic_cast<const ExpressionInitializer*>(init)) {
                return AST::expression_text(expression->expr.get());
            }
            if (auto* array = dynamic_cast<const ArrayInitializer*>(init)) {
                std::string text = "{";
                for (std::size_t i = 0; i < array->elements.size(); ++i) {
                    if (i != 0) { text += ", "; }
                    text += compile_time_initializer_text(
                        array->elements[i].get());
                }
                text += "}";
                return text;
            }
            return "<initializer>";
        }

        inline bool fold_constant_expression(const gallt::AST::Expression* expr,
            long long& int_out, double& float_out, bool& is_float_out,
            const std::function<bool(const std::string&, std::size_t&, std::size_t&)>*
                resolve_type_size = nullptr);

        struct ConstValue {
            bool valid = false;
            bool is_float = false;
            long long int_value = 0;
            double float_value = 0.0;
            std::string text;
        };

        inline bool decode_char_literal(std::string_view lexeme, long long& out) {
            if (lexeme.size() < 3 || lexeme.front() != '\'' || lexeme.back() != '\'') {
                return false;
            }

            std::string_view inner = lexeme.substr(1, lexeme.size() - 2);
            if (inner.empty()) { return false; }

            if (inner[0] != '\\') {
                out = static_cast<unsigned char>(inner[0]);
                return true;
            }

            switch (inner.size() > 1 ? inner[1] : '\0') {
            case 'n': out = '\n'; return true;
            case 't': out = '\t'; return true;
            case 'r': out = '\r'; return true;
            case 'b': out = '\b'; return true;
            case 'a': out = '\a'; return true;
            case 'f': out = '\f'; return true;
            case 'v': out = '\v'; return true;
            case '0': out = '\0'; return true;
            case '\\': out = '\\'; return true;
            case '"': out = '"'; return true;
            case '\'': out = '\''; return true;
            default: return false;
            }
        }

        inline bool fold_constant_expression(const Expression* expr, long long& int_out,
            double& float_out, bool& is_float_out,
            const std::function<bool(const std::string&, std::size_t&, std::size_t&)>*
                resolve_type_size) {
            gallt::ConstantEvaluationContext context;

            if (resolve_type_size != nullptr) {
                context.type_layout = *resolve_type_size;
            }

            return gallt::evaluate_constant_expression(expr, int_out, float_out,
                is_float_out, context);
        }

    }
}

#endif
