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

        inline std::optional<AST::Type> builtin_type_from_token(
            TokenType type) noexcept {
            switch (type) {
            case TokenType::Keyword_Int:
                return AST::Type::make_int();
            case TokenType::Keyword_Lint:
                return AST::Type::make_lint();
            case TokenType::Keyword_Sint:
                return AST::Type::make_sint();
            case TokenType::Keyword_Uint:
                return AST::Type::make_uint();
            case TokenType::Keyword_Luint:
                return AST::Type::make_luint();
            case TokenType::Keyword_Suint:
                return AST::Type::make_suint();
            case TokenType::Keyword_Float:
                return AST::Type::make_float();
            case TokenType::Keyword_Double:
                return AST::Type::make_double();
            case TokenType::Keyword_Char:
                return AST::Type::make_char();
            case TokenType::Keyword_Uchar:
                return AST::Type::make_uchar();
            case TokenType::Keyword_Bool:
                return AST::Type::make_bool();
            case TokenType::Keyword_String:
                return AST::Type::make_string();
            case TokenType::Keyword_Void:
                return AST::Type::make_void();
            case TokenType::Keyword_Reflect:
                return AST::Type::make_reflect();
            default:
                return std::nullopt;
            }
        }

        inline bool is_builtin_type_keyword(TokenType t) noexcept {
            return t != TokenType::Keyword_Void &&
                builtin_type_from_token(t).has_value();
        }

        inline bool is_builtin_or_void_type_keyword(TokenType t) noexcept {
            return is_builtin_type_keyword(t) || t == TokenType::Keyword_Void;
        }

        inline bool is_type_start_keyword(TokenType t) noexcept {
            return is_builtin_or_void_type_keyword(t) || t == TokenType::Keyword_Const;
        }

        inline std::optional<AST::SpecialMemberFunction::Kind>
            special_member_kind(std::string_view lexeme) noexcept {
            if (lexeme == "constructor") {
                return AST::SpecialMemberFunction::Kind::Constructor;
            }
            if (lexeme == "destructor") {
                return AST::SpecialMemberFunction::Kind::Destructor;
            }
            if (lexeme == "copy_constructor") {
                return AST::SpecialMemberFunction::Kind::CopyConstructor;
            }
            if (lexeme == "move_constructor") {
                return AST::SpecialMemberFunction::Kind::MoveConstructor;
            }
            if (lexeme == "copy_assignment") {
                return AST::SpecialMemberFunction::Kind::CopyAssignment;
            }
            if (lexeme == "move_assignment") {
                return AST::SpecialMemberFunction::Kind::MoveAssignment;
            }
            return std::nullopt;
        }

        inline std::optional<AST::Type> literal_expression_type(
            const Token& token) noexcept {
            switch (token.type) {
            case TokenType::IntegerLiteral:
                return AST::Type::integer_literal_type(token.lexeme);
            case TokenType::FloatLiteral:
                return AST::Type::float_literal_type(token.lexeme);
            case TokenType::CharLiteral:
                return AST::Type::make_char();
            case TokenType::BoolLiteral:
                return AST::Type::make_bool();
            case TokenType::StringLiteral:
                return AST::Type::make_string();
            default:
                return std::nullopt;
            }
        }

        inline std::optional<AST::UnaryExpression::Operator>
            unary_operator_from_token(TokenType type) noexcept {
            switch (type) {
            case TokenType::Increment:
                return AST::UnaryExpression::Operator::Increment;
            case TokenType::Decrement:
                return AST::UnaryExpression::Operator::Decrement;
            case TokenType::LogicalNot:
                return AST::UnaryExpression::Operator::LogicalNot;
            case TokenType::AddressOf:
                return AST::UnaryExpression::Operator::AddressOf;
            case TokenType::Tilde:
                return AST::UnaryExpression::Operator::BitwiseNot;
            case TokenType::Star:
                return AST::UnaryExpression::Operator::Dereference;
            case TokenType::Plus:
                return AST::UnaryExpression::Operator::UnaryPlus;
            case TokenType::Minus:
                return AST::UnaryExpression::Operator::UnaryMinus;
            default:
                return std::nullopt;
            }
        }

        inline std::optional<AST::MultiplicativeExpression::Operator>
            multiplicative_operator_from_token(TokenType type) noexcept {
            switch (type) {
            case TokenType::Star:
                return AST::MultiplicativeExpression::Operator::Multiply;
            case TokenType::Slash:
                return AST::MultiplicativeExpression::Operator::Divide;
            case TokenType::Percent:
                return AST::MultiplicativeExpression::Operator::Remainder;
            default:
                return std::nullopt;
            }
        }

        inline std::optional<AST::AdditiveExpression::Operator>
            additive_operator_from_token(TokenType type) noexcept {
            switch (type) {
            case TokenType::Plus:
                return AST::AdditiveExpression::Operator::Plus;
            case TokenType::Minus:
                return AST::AdditiveExpression::Operator::Minus;
            default:
                return std::nullopt;
            }
        }

        inline std::optional<AST::BitwiseExpression::Operator>
            bitwise_operator_from_token(TokenType type) noexcept {
            switch (type) {
            case TokenType::AddressOf:
                return AST::BitwiseExpression::Operator::And;
            case TokenType::Caret:
                return AST::BitwiseExpression::Operator::Xor;
            case TokenType::Pipe:
                return AST::BitwiseExpression::Operator::Or;
            default:
                return std::nullopt;
            }
        }

        inline std::optional<AST::ComparisonExpression::Operator>
            comparison_operator_from_token(TokenType type) noexcept {
            switch (type) {
            case TokenType::Greater:
                return AST::ComparisonExpression::Operator::Greater;
            case TokenType::Less:
                return AST::ComparisonExpression::Operator::Less;
            case TokenType::Equal:
                return AST::ComparisonExpression::Operator::Equal;
            case TokenType::NotEqual:
                return AST::ComparisonExpression::Operator::NotEqual;
            case TokenType::GreaterEqual:
                return AST::ComparisonExpression::Operator::GreaterEqual;
            case TokenType::LessEqual:
                return AST::ComparisonExpression::Operator::LessEqual;
            default:
                return std::nullopt;
            }
        }

        inline std::optional<AST::ShiftExpression::Operator>
            shift_operator_from_token(TokenType type) noexcept {
            switch (type) {
            case TokenType::Less:
                return AST::ShiftExpression::Operator::Left;
            case TokenType::Greater:
                return AST::ShiftExpression::Operator::Right;
            default:
                return std::nullopt;
            }
        }

        inline std::string unquote_string(std::string_view lexeme) {
            if (is_literal_string_lexeme(lexeme)) {
                return std::string(literal_string_content(lexeme));
            }

            if (is_quoted_string_lexeme(lexeme)) {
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
