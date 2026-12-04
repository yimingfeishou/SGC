#include "../parser/parser.hpp"
#include "parser_detail.hpp"
#include "../semantic/constant_folding.hpp"
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <iomanip>
#include <limits>
#include <set>
#include <sstream>
#include <string>
#include <system_error>

using namespace gallt::AST;

namespace gallt {
    using namespace parser_detail;

    std::unique_ptr<Statement> Parser::parse_generic_compile_time_item() {
        if (current_.type == TokenType::Keyword_Emit) {
            auto stmt = parse_emit_statement(true);
            return stmt;
        }

        if (at_const_if_statement()) {
            auto stmt = parse_if_statement(true, true);
            return stmt;
        }

        if (at_const_for_statement()) {
            auto stmt = parse_for_statement(true, true);
            return stmt;
        }

        return nullptr;
    }

    std::unique_ptr<Statement> Parser::parse_generic_member_item() {
        if (current_.type == TokenType::Keyword_Emit ||
            at_const_if_statement() ||
            at_const_for_statement()) {
            return parse_generic_compile_time_item();
        }

        if (at_const_break_statement() ||
            at_const_continue_statement()) {
            return parse_statement();
        }

        if (current_.type == TokenType::Keyword_Struct ||
            at_struct_attribute() || is_type_start_keyword(current_.type) ||
            current_.type == TokenType::Identifier) {
            std::unique_ptr<TopLevel> member = parse_top_level();
            if (member == nullptr) {
                return nullptr;
            }
            if (auto* statement = dynamic_cast<Statement*>(member.get())) {
                member.release();
                return std::unique_ptr<Statement>(statement);
            }

            auto wrapper = std::make_unique<TopLevelBlock>(member->location);
            wrapper->items.push_back(std::move(member));
            return wrapper;
        }

        return parse_statement();
    }

    std::unique_ptr<Block> Parser::parse_generic_member_block() {
        SourceLocation loc = current_location();
        if (!expect(TokenType::LeftBrace, "expected '{' to start block")) {
            return nullptr;
        }
        DeclarationScopeGuard declaration_scope(*this);

        auto block = std::make_unique<Block>(loc,
            std::vector<std::unique_ptr<Statement>>{});

        while (current_.type != TokenType::RightBrace &&
            current_.type != TokenType::EndOfFile) {
            skip_newlines();

            if (current_.type == TokenType::RightBrace ||
                current_.type == TokenType::EndOfFile) {
                break;
            }

            if (in_error_recovery_) {
                synchronize(RecoveryContext::TopLevel);
                continue;
            }

            const std::size_t start = mark();
            const SourceLocation start_loc = current_location();
            std::unique_ptr<Statement> item = parse_generic_member_item();

            if (item != nullptr) {
                block->statements.push_back(std::move(item));
                continue;
            }

            if (!in_error_recovery_) {
                report_error(ErrorCode::ExpressionSyntaxError,
                    "failed to parse declaration in block");
            }
            synchronize(RecoveryContext::TopLevel);
            ensure_progress(start);
            block->statements.push_back(make_error_statement(start_loc));
        }

        if (!expect(TokenType::RightBrace, "expected '}' to close block")) {
            return nullptr;
        }

        skip_newlines();
        return block;
    }

    std::string Parser::qualified_generic_name(const std::string& name) const {
        std::string qualified;
        for (const std::string& part : namespace_path_) {
            qualified += part;
            qualified += "::";
        }
        qualified += name;
        return qualified;
    }

    bool Parser::starts_generic_reference() const {
        if (current_.type != TokenType::Identifier) {
            return false;
        }

        std::size_t index = 1;
        std::vector<std::string> path{ std::string(current_.lexeme) };
        while (lookahead_type(index) == TokenType::ColonColon &&
            lookahead_type(index + 1) == TokenType::Identifier) {
            path.push_back(std::string(lookahead(index + 1).lexeme));
            index += 2;
        }
        if (lookahead_type(index) != TokenType::Less ||
            declared_name_kind(path) == DeclaredNameKind::Value) {
            return false;
        }
        return true;
    }

    bool Parser::try_parse_generic_reference(GenericRef& out,
        bool parse_member) {
        if (!starts_generic_reference()) {
            return false;
        }

        const ParseCheckpoint checkpoint = save_parse_checkpoint();
        silent_diagnostics_ = true;
        silent_failure_ = false;
        silent_parameter_committed_ = false;
        silent_declaration_error_ = false;
        generic_argument_recovered_ = false;

        const std::string name(current_.lexeme);
        GenericRef parsed = parse_generic_reference(name, parse_member);
        const bool parsed_ok = !silent_failure_ ||
            generic_argument_recovered_;

        silent_diagnostics_ = checkpoint.silent_diagnostics;
        silent_failure_ = checkpoint.silent_failure;
        silent_parameter_committed_ =
            checkpoint.silent_parameter_committed;
        silent_declaration_error_ =
            checkpoint.silent_declaration_error;
        generic_argument_recovered_ =
            checkpoint.generic_argument_recovered;

        if (!parsed_ok) {
            restore_parse_checkpoint(checkpoint);
            return false;
        }

        out = std::move(parsed);
        return true;
    }

    std::size_t Parser::scan_generic_instantiation_end() {
        const std::size_t start = mark();
        const std::size_t after =
            scan_generic_instantiation_end_at(start);
        if (after == std::string::npos) {
            return std::string::npos;
        }
        return after - start;
    }

    std::size_t Parser::scan_generic_instantiation_end_at(
        std::size_t index) {
        const ParseCheckpoint checkpoint = save_parse_checkpoint();
        reset_to(index);
        GenericRef ref;
        if (!try_parse_generic_reference(ref, false)) {
            restore_parse_checkpoint(checkpoint);
            return std::string::npos;
        }

        const std::size_t after = mark();
        restore_parse_checkpoint(checkpoint);
        return after;
    }

    bool Parser::looks_like_generic_instantiation(
        bool allow_type_suffix_terminators) {
        const std::size_t start = mark();
        GenericRef ref;
        if (!try_parse_generic_reference(ref, false)) {
            return false;
        }

        const std::size_t after = mark() - start;
        reset_to(start);
        if (allow_type_suffix_terminators) {
            switch (lookahead_type(after)) {
            case TokenType::Assign:
            case TokenType::Power:
            case TokenType::LeftParen:
                return true;
            default:
                break;
            }
        }
        if (lookahead_type(after) == TokenType::Power) {
            return declaration_name_after_pointer_suffix(after);
        }
        switch (lookahead_type(after)) {
        case TokenType::Dot:
        case TokenType::ColonColon:
        case TokenType::Greater:
        case TokenType::Identifier:
        case TokenType::Star:
        case TokenType::Semicolon:
        case TokenType::Newline:
        case TokenType::RightBrace:
        case TokenType::EndOfFile:
        case TokenType::Comma:
        case TokenType::RightParen:
        case TokenType::LeftBracket:
        case TokenType::LeftBrace:
            return true;
        default:
            return false;
        }
    }

    bool Parser::starts_compile_time_operand(TokenType type) {
        switch (type) {
        case TokenType::IntegerLiteral:
        case TokenType::FloatLiteral:
        case TokenType::CharLiteral:
        case TokenType::StringLiteral:
        case TokenType::BoolLiteral:
        case TokenType::Identifier:
        case TokenType::LeftParen:
        case TokenType::Minus:
        case TokenType::Plus:
        case TokenType::LogicalNot:
        case TokenType::Tilde:
        case TokenType::AddressOf:
        case TokenType::Keyword_Null:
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
        case TokenType::Keyword_Cast:
        case TokenType::Keyword_Bitcopy:
        case TokenType::Keyword_Reflect:
            return true;
        default:
            return false;
        }
    }

    std::unique_ptr<Expression> Parser::parse_compile_time_expression() {
        auto parse_primary_ct = [&]() -> std::unique_ptr<Expression> {
            SourceLocation loc = current_location();
            switch (current_.type) {
            case TokenType::IntegerLiteral:
            case TokenType::FloatLiteral:
            case TokenType::CharLiteral:
            case TokenType::BoolLiteral:
            case TokenType::StringLiteral: {
                Token lit = current_;
                advance();
                return std::make_unique<PrimaryExpression>(loc, lit);
            }

            case TokenType::Keyword_Null: {
                advance();
                return PrimaryExpression::make_null(loc);
            }

            case TokenType::Keyword_Reflect:
                return parse_reflect_expression();

            case TokenType::LeftParen: {
                advance();
                auto inner = parse_compile_time_expression();
                if (!expect(TokenType::RightParen, "expected ')' in compile-time expression")) {
                    return nullptr;
                }

                return std::make_unique<PrimaryExpression>(loc, std::move(inner));
            }

            case TokenType::Identifier: {
                std::string id(current_.lexeme);

                if (looks_like_generic_instantiation()) {
                    GenericRef ref = parse_generic_reference(id);
                    return std::make_unique<PrimaryExpression>(loc,
                        std::move(ref));
                }

                if ((id == "size" || id == "align") &&
                    lookahead_type(1) == TokenType::LeftParen) {
                    advance();
                    advance();
                    std::unique_ptr<Expression> arg;
                    Type layout_type;
                    if (try_parse_size_align_type_argument(layout_type)) {
                        arg = PrimaryExpression::make_layout_type(loc,
                            std::move(layout_type));
                    } else {
                        arg = parse_compile_time_expression();
                    }

                    if (arg == nullptr) { return nullptr; }

                    if (!expect(TokenType::RightParen,
                        "expected ')' after size/align argument")) {
                        return nullptr;
                    }
                    auto call = std::make_unique<PostfixExpression>(
                        loc, std::make_unique<PrimaryExpression>(loc, id),
                        PostfixExpression::Operator::FunctionCall);
                    call->arguments.push_back(std::move(arg));
                    return call;
                }

                advance();

                if (current_.type == TokenType::ColonColon) {
                    std::vector<std::string> path;
                    path.push_back(id);

                    while (current_.type == TokenType::ColonColon) {
                        advance();

                        if (current_.type != TokenType::Identifier) {
                            report_error(ErrorCode::ExpressionSyntaxError,
                                "expected identifier after '::'");
                            return nullptr;
                        }

                        path.push_back(std::string(current_.lexeme));
                        advance();
                    }

                    return std::make_unique<PrimaryExpression>(loc, std::move(path));
                }

                if (current_.type == TokenType::LeftParen) {
                    advance();
                    std::vector<std::unique_ptr<Expression>> arguments;

                    if (current_.type != TokenType::RightParen) {
                        for (;;) {
                            auto argument = parse_compile_time_expression();
                            if (argument == nullptr) { return nullptr; }
                            arguments.push_back(std::move(argument));

                            if (current_.type == TokenType::Comma) {
                                advance();
                                continue;
                            }

                            break;
                        }
                    }

                    if (!expect(TokenType::RightParen,
                        "expected ')' after compile-time call arguments")) {
                        return nullptr;
                    }

                    auto call = std::make_unique<PostfixExpression>(loc,
                        std::make_unique<PrimaryExpression>(loc, id),
                        PostfixExpression::Operator::FunctionCall);
                    call->arguments = std::move(arguments);
                    return call;
                }

                return std::make_unique<PrimaryExpression>(loc, id);
            }
            case TokenType::Keyword_Cast:
            case TokenType::Keyword_Bitcopy: {
                const bool is_bitcopy =
                    current_.type == TokenType::Keyword_Bitcopy;
                advance();
                Type cast_type;

                const char* keyword = is_bitcopy ? "bitcopy" : "cast";
                if (!parse_conversion_target_type(cast_type, false, keyword)) {
                    return nullptr;
                }

                auto operand = parse_compile_time_expression();
                if (operand == nullptr) { return nullptr; }
                if (!expect(TokenType::RightParen,
                    std::string("expected ')' after compile-time ") + keyword)) {
                    return nullptr;
                }

                auto result = std::make_unique<PostfixExpression>(loc, std::move(operand),
                    PostfixExpression::Operator::Cast,
                    nullptr, std::vector<std::unique_ptr<Expression>>{},
                    std::move(cast_type));
                result->is_bitcopy = is_bitcopy;
                return result;
            }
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
            case TokenType::Keyword_String: {
                return reject_legacy_type_conversion(loc);
            }
            default:
                report_error(ErrorCode::GenericNonTypeArgNotConstant,
                    "expected compile-time constant expression");
                return nullptr;
            }
        };
        std::function<std::unique_ptr<Expression>()> parse_postfix_ct =
            [&]() -> std::unique_ptr<Expression> {
            auto expression = parse_primary_ct();
            if (expression == nullptr) {
                return nullptr;
            }

            for (;;) {
                if (current_.type == TokenType::LeftBracket) {
                    SourceLocation loc = current_location();
                    advance();
                    auto index = parse_compile_time_expression();
                    if (index == nullptr ||
                        !expect(TokenType::RightBracket,
                            "expected ']' in compile-time subscript")) {
                        return nullptr;
                    }
                    expression = std::make_unique<PostfixExpression>(
                        loc, std::move(expression),
                        PostfixExpression::Operator::Subscript,
                        std::move(index));
                    continue;
                }

                if (current_.type == TokenType::Dot &&
                    lookahead_type(1) == TokenType::Identifier) {
                    SourceLocation loc = current_location();
                    advance();
                    std::string member(current_.lexeme);
                    advance();
                    expression = std::make_unique<PostfixExpression>(
                        loc, std::move(expression),
                        PostfixExpression::Operator::Dot,
                        nullptr,
                        std::vector<std::unique_ptr<Expression>>{},
                        AST::Type::make_void(), member);
                    continue;
                }

                if (current_.type == TokenType::LeftParen) {
                    SourceLocation loc = current_location();
                    advance();
                    std::vector<std::unique_ptr<Expression>> arguments;

                    if (current_.type != TokenType::RightParen) {
                        for (;;) {
                            auto argument = parse_compile_time_expression();
                            if (argument == nullptr) {
                                return nullptr;
                            }
                            arguments.push_back(std::move(argument));

                            if (current_.type == TokenType::Comma) {
                                advance();
                                continue;
                            }

                            break;
                        }
                    }

                    if (!expect(TokenType::RightParen,
                        "expected ')' after compile-time call arguments")) {
                        return nullptr;
                    }

                    expression = std::make_unique<PostfixExpression>(
                        loc, std::move(expression),
                        PostfixExpression::Operator::FunctionCall,
                        nullptr, std::move(arguments));
                    continue;
                }

                break;
            }

            return expression;
        };
        std::function<std::unique_ptr<Expression>()> parse_unary_ct =
            [&]() -> std::unique_ptr<Expression> {
            SourceLocation loc = current_location();
            if (current_.type == TokenType::Minus || current_.type == TokenType::Plus ||
                current_.type == TokenType::LogicalNot ||
                current_.type == TokenType::Tilde ||
                current_.type == TokenType::AddressOf) {
                UnaryExpression::Operator op = UnaryExpression::Operator::UnaryPlus;
                if (current_.type == TokenType::Minus) {
                    op = UnaryExpression::Operator::UnaryMinus;
                } else if (current_.type == TokenType::LogicalNot) {
                    op = UnaryExpression::Operator::LogicalNot;
                } else if (current_.type == TokenType::Tilde) {
                    op = UnaryExpression::Operator::BitwiseNot;
                } else if (current_.type == TokenType::AddressOf) {
                    op = UnaryExpression::Operator::AddressOf;
                }
                advance();
                auto operand = parse_unary_ct();
                if (!operand) { return nullptr; }

                return std::make_unique<UnaryExpression>(loc, op, std::move(operand));
            }

            return parse_postfix_ct();
        };
        std::function<std::unique_ptr<Expression>()> parse_mul =
            [&]() -> std::unique_ptr<Expression> {
            auto left = parse_unary_ct();
            if (!left) { return nullptr; }

            while (current_.type == TokenType::Star || current_.type == TokenType::Slash ||
                current_.type == TokenType::Percent) {
                SourceLocation loc = current_location();
                MultiplicativeExpression::Operator op = MultiplicativeExpression::Operator::Multiply;
                if (current_.type == TokenType::Slash) {
                    op = MultiplicativeExpression::Operator::Divide;
                } else if (current_.type == TokenType::Percent) {
                    op = MultiplicativeExpression::Operator::Remainder;
                }
                advance();
                auto right = parse_unary_ct();
                if (!right) { return nullptr; }
                left = std::make_unique<MultiplicativeExpression>(loc, std::move(left), op, std::move(right));
            }

            return left;
        };
        std::function<std::unique_ptr<Expression>()> parse_power_ct =
            [&]() -> std::unique_ptr<Expression> {
            auto base = parse_mul();
            if (!base) { return nullptr; }

            if (current_.type == TokenType::Power) {
                SourceLocation loc = current_location();
                advance();
                auto right = parse_power_ct();
                if (!right) { return nullptr; }
                return std::make_unique<PowerExpression>(loc, std::move(base), std::move(right));
            }

            return base;
        };
        std::function<std::unique_ptr<Expression>()> parse_add_ct =
            [&]() -> std::unique_ptr<Expression> {
            auto value = parse_power_ct();
            if (!value) { return nullptr; }

            while (current_.type == TokenType::Plus || current_.type == TokenType::Minus) {
                SourceLocation loc = current_location();
                AdditiveExpression::Operator op = current_.type == TokenType::Plus
                    ? AdditiveExpression::Operator::Plus
                    : AdditiveExpression::Operator::Minus;
                advance();
                auto right = parse_power_ct();
                if (!right) { return nullptr; }
                value = std::make_unique<AdditiveExpression>(loc, std::move(value), op,
                    std::move(right));
            }

            return value;
        };
        auto greater_is_comparison = [&]() -> bool {
            if (current_.type != TokenType::Greater ||
                !starts_compile_time_operand(lookahead_type(1))) {
                return false;
            }
            if (generic_argument_depth_ == 0) {
                return true;
            }

            int paren_depth = 0;
            int bracket_depth = 0;
            int brace_depth = 0;
            for (std::size_t index = 1;; ++index) {
                const TokenType type = lookahead_type(index);
                if (type == TokenType::EndOfFile ||
                    type == TokenType::Newline ||
                    type == TokenType::Semicolon) {
                    return false;
                }
                if (paren_depth == 0 && bracket_depth == 0 &&
                    brace_depth == 0 && type == TokenType::Comma) {
                    return false;
                }
                if (type == TokenType::Greater) {
                    return true;
                }
                if (type == TokenType::LeftParen) {
                    ++paren_depth;
                } else if (type == TokenType::RightParen &&
                    paren_depth > 0) {
                    --paren_depth;
                } else if (type == TokenType::LeftBracket) {
                    ++bracket_depth;
                } else if (type == TokenType::RightBracket &&
                    bracket_depth > 0) {
                    --bracket_depth;
                } else if (type == TokenType::LeftBrace) {
                    ++brace_depth;
                } else if (type == TokenType::RightBrace &&
                    brace_depth > 0) {
                    --brace_depth;
                }
            }
        };

        auto shift_operator_here = [&]() -> bool {
            TokenType head = current_.type;
            if (head != TokenType::Less && head != TokenType::Greater) { return false; }
            if (lookahead_type(1) != head) { return false; }
            TokenType third = lookahead_type(2);
            if (third == TokenType::Assign || third == TokenType::LessEqual ||
                third == TokenType::GreaterEqual) {
                return false;
            }

            return starts_compile_time_operand(lookahead_type(2));
        };
        std::function<std::unique_ptr<Expression>()> parse_shift_ct =
            [&]() -> std::unique_ptr<Expression> {
            auto value = parse_add_ct();
            if (!value) { return nullptr; }

            while (shift_operator_here()) {
                SourceLocation loc = current_location();
                const bool is_left_shift = current_.type == TokenType::Less;
                advance();
                advance();
                auto right = parse_add_ct();
                if (!right) { return nullptr; }
                value = std::make_unique<ShiftExpression>(loc, std::move(value),
                    is_left_shift ? ShiftExpression::Operator::Left
                                  : ShiftExpression::Operator::Right,
                    std::move(right));
            }

            return value;
        };
        std::function<std::unique_ptr<Expression>()> parse_comparison_ct =
            [&]() -> std::unique_ptr<Expression> {
            auto value = parse_shift_ct();
            if (!value) { return nullptr; }

            for (;;) {
                ComparisonExpression::Operator op;
                if (current_.type == TokenType::Less &&
                    (lookahead_type(1) == TokenType::Less ||
                        lookahead_type(1) == TokenType::LessEqual)) {
                    return value;
                }
                if (current_.type == TokenType::Greater &&
                    (lookahead_type(1) == TokenType::Greater ||
                        lookahead_type(1) == TokenType::GreaterEqual)) {
                    return value;
                }
                switch (current_.type) {
                case TokenType::Less: op = ComparisonExpression::Operator::Less; break;
                case TokenType::LessEqual: op = ComparisonExpression::Operator::LessEqual; break;
                case TokenType::Equal: op = ComparisonExpression::Operator::Equal; break;
                case TokenType::NotEqual: op = ComparisonExpression::Operator::NotEqual; break;
                case TokenType::GreaterEqual:
                    op = ComparisonExpression::Operator::GreaterEqual; break;
                case TokenType::Greater:
                    if (!greater_is_comparison()) { return value; }
                    op = ComparisonExpression::Operator::Greater;
                    break;
                default:
                    return value;
                }
                SourceLocation loc = current_location();
                advance();
                auto right = parse_shift_ct();
                if (!right) { return nullptr; }
                value = std::make_unique<ComparisonExpression>(loc, std::move(value), op,
                    std::move(right));
            }
        };
        std::function<std::unique_ptr<Expression>()> parse_bitwise_ct =
            [&]() -> std::unique_ptr<Expression> {
            auto value = parse_comparison_ct();
            if (!value) { return nullptr; }

            while (current_.type == TokenType::AddressOf ||
                current_.type == TokenType::Caret ||
                current_.type == TokenType::Pipe) {
                SourceLocation loc = current_location();
                BitwiseExpression::Operator op = BitwiseExpression::Operator::And;
                if (current_.type == TokenType::Caret) {
                    op = BitwiseExpression::Operator::Xor;
                } else if (current_.type == TokenType::Pipe) {
                    op = BitwiseExpression::Operator::Or;
                }
                advance();
                auto right = parse_comparison_ct();
                if (!right) { return nullptr; }
                value = std::make_unique<BitwiseExpression>(loc, std::move(value), op,
                    std::move(right));
            }

            return value;
        };
        std::function<std::unique_ptr<Expression>()> parse_logical_and_ct =
            [&]() -> std::unique_ptr<Expression> {
            auto value = parse_bitwise_ct();
            if (!value) { return nullptr; }

            while (current_.type == TokenType::LogicalAnd) {
                SourceLocation loc = current_location();
                advance();
                auto right = parse_bitwise_ct();
                if (!right) { return nullptr; }
                value = std::make_unique<LogicalAndExpression>(loc, std::move(value),
                    std::move(right));
            }

            return value;
        };
        auto value = parse_logical_and_ct();
        if (!value) {
            if (!in_error_recovery_) {
                report_error(ErrorCode::GenericNonTypeArgNotConstant,
                    "expected compile-time constant expression");
            }
            const SourceLocation error_loc = current_location();
            synchronize(RecoveryContext::GenericArguments);
            return make_error_expression(error_loc);
        }

        while (current_.type == TokenType::LogicalOr) {
            SourceLocation loc = current_location();
            advance();
            auto right = parse_logical_and_ct();
            if (!right) { return nullptr; }
            value = std::make_unique<LogicalOrExpression>(loc, std::move(value),
                std::move(right));
        }

        if (current_.type != TokenType::Question) {
            return value;
        }

        SourceLocation cond_loc = current_location();
        advance();
        auto then_expr = parse_compile_time_expression();
        if (then_expr == nullptr) { return nullptr; }

        if (!expect(TokenType::Colon,
            "expected ':' in compile-time conditional expression")) {
            return nullptr;
        }

        auto else_expr = parse_compile_time_expression();
        if (else_expr == nullptr) { return nullptr; }
        return std::make_unique<ConditionalExpression>(cond_loc, std::move(value),
            std::move(then_expr), std::move(else_expr));
    }

    std::vector<GenericArgument> Parser::parse_generic_arguments() {
        struct ArgumentDepthGuard {
            explicit ArgumentDepthGuard(int& depth) : depth_(depth) {
                ++depth_;
            }

            ~ArgumentDepthGuard() {
                --depth_;
            }

            int& depth_;
        } depth_guard(generic_argument_depth_);

        std::vector<GenericArgument> args;
        if (!expect(TokenType::Less, "expected '<' to start generic argument list")) {
            return args;
        }
        if (current_.type == TokenType::Greater) {
            advance();
            return args;
        }
        do {
            GenericArgument arg;
            bool parsed_type = false;
            TokenType tt = current_.type;
              bool type_start = (is_builtin_or_void_type_keyword(tt) ||
                  tt == TokenType::Keyword_Const ||
                  tt == TokenType::Identifier);
              if (tt == TokenType::Identifier) {
                  const std::string name(current_.lexeme);
                  const bool value_accessor =
                      lookahead_type(1) == TokenType::LeftBracket ||
                      lookahead_type(1) == TokenType::Dot;
                  for (auto it = generic_non_type_parameter_scopes_.rbegin();
                      it != generic_non_type_parameter_scopes_.rend(); ++it) {
                      if (value_accessor && it->count(name) != 0) {
                          type_start = false;
                          break;
                      }
                  }
              }
              const bool single_bare_identifier = tt == TokenType::Identifier &&
                  (lookahead_type(1) == TokenType::Comma ||
                      lookahead_type(1) == TokenType::Greater);
              bool qualified_value = false;
              if (tt == TokenType::Identifier &&
                  lookahead_type(1) == TokenType::ColonColon) {
                  std::size_t index = 1;
                  std::vector<std::string> path{
                      std::string(current_.lexeme) };
                  while (lookahead_type(index) == TokenType::ColonColon &&
                      lookahead_type(index + 1) ==
                          TokenType::Identifier) {
                      path.push_back(std::string(
                          lookahead(index + 1).lexeme));
                      index += 2;
                  }
                  qualified_value =
                      lookahead_type(index) != TokenType::Less &&
                      declared_name_kind(path) ==
                          DeclaredNameKind::Value;
              }
              if (single_bare_identifier &&
                  declared_name_kind(current_.lexeme) ==
                      DeclaredNameKind::Value) {
                  type_start = false;
              }
              if (qualified_value) {
                  type_start = false;
              }

            if (tt == TokenType::Identifier &&
                lookahead_type(1) == TokenType::Ellipsis) {
                arg.is_type = false;
                arg.is_pack_expansion = true;
                arg.pack_name = std::string(current_.lexeme);
                arg.text = arg.pack_name + "...";
                advance();
                advance();
                args.push_back(std::move(arg));

                if (current_.type == TokenType::Comma) {
                    advance();
                    skip_newlines();
                    continue;
                }

                break;
            }

            if (type_start) {
                std::size_t m = mark();
                Type t = parse_type(true, false);
                bool declarator_suffix =
                    current_.type == TokenType::LeftBracket;

                if (current_.type == TokenType::LeftParen) {
                    std::size_t suffix_index = 0;
                    int suffix_depth = 0;

                    while (lookahead_type(suffix_index) !=
                        TokenType::EndOfFile) {
                        const TokenType token =
                            lookahead_type(suffix_index);
                        if (token == TokenType::LeftParen) {
                            ++suffix_depth;
                        } else if (token == TokenType::RightParen) {
                            --suffix_depth;
                            if (suffix_depth == 0) {
                                ++suffix_index;
                                break;
                            }
                        }
                        ++suffix_index;
                    }

                    declarator_suffix =
                        lookahead_type(suffix_index) ==
                        TokenType::Star;
                }

                if (declarator_suffix) {
                    t = finish_declarator_type(std::move(t), false);
                }

                if ((current_.type == TokenType::Comma || current_.type == TokenType::Greater) &&
                    !t.to_string().empty()) {
                      arg.is_type = true;
                      arg.is_ambiguous_name = single_bare_identifier;
                      arg.type = std::move(t);
                      arg.text = arg.type.to_string();
                      if (arg.type.kind == TypeKind::Struct &&
                          arg.type.generic_ref &&
                          !arg.type.generic_ref->member.empty()) {
                          arg.expression = std::make_shared<PrimaryExpression>(
                              arg.type.generic_ref->location,
                              *arg.type.generic_ref);
                      }
                      parsed_type = true;
                } else {
                    reset_to(m);
                }
            }

            if (!parsed_type) {
                auto expr = parse_compile_time_expression();
                arg.is_type = false;

                if (expr) {
                    arg.expression = std::shared_ptr<Expression>(expr.release());
                    if (auto* prim = dynamic_cast<PrimaryExpression*>(arg.expression.get())) {
                        if (prim->kind == PrimaryExpression::Kind::Literal) {
                            switch (prim->literal_token.type) {
                            case TokenType::IntegerLiteral:
                                arg.constant_actual_type =
                                    Type::integer_literal_type(
                                        prim->literal_token.lexeme);
                                break;
                            case TokenType::FloatLiteral:
                                arg.constant_actual_type =
                                    Type::float_literal_type(
                                        prim->literal_token.lexeme);
                                break;
                            case TokenType::CharLiteral:
                                arg.constant_actual_type = Type::make_char();
                                break;
                            case TokenType::BoolLiteral:
                                arg.constant_actual_type = Type::make_bool();
                                break;
                            case TokenType::StringLiteral:
                                arg.constant_actual_type = Type::make_string();
                                arg.is_string_constant = true;
                                arg.string_constant =
                                    unquote_string(
                                        prim->literal_token.lexeme);
                                break;
                            default:
                                break;
                            }

                            if (arg.is_string_constant) {
                                arg.text = arg.normalize();
                            }
                        }
                    }

                    long long iv = 0;
                    double dv = 0.0;
                    bool is_flt = false;
                    bool ok = fold_constant_expression(arg.expression.get(), iv, dv, is_flt);

                    if (ok) {
                        if (is_flt) {
                            arg.float_constant = true;
                            arg.float_value = dv;
                        } else {
                            arg.int_value = iv;
                        }
                        arg.text = arg.normalize();
                    } else if (arg.is_string_constant) {
                        arg.text = arg.normalize();
                    } else if (auto* prim = dynamic_cast<PrimaryExpression*>(arg.expression.get())) {
                        if (prim->kind == PrimaryExpression::Kind::Identifier) {
                            arg.text = prim->identifier;
                        } else {
                            arg.text = AST::expression_text(arg.expression.get());
                        }
                    } else {
                        arg.text = AST::expression_text(arg.expression.get());
                    }

                    if (!ok && contains_call_expression(arg.expression.get())) {
                        arg.expression_constant = true;
                    }

                    if (current_.type != TokenType::Comma &&
                        current_.type != TokenType::Greater &&
                        !in_error_recovery_) {
                        report_error_template(ErrorCode::GenericNonTypeArgNotConstant,
                            { arg.text });
                    }
                }
            }

            if (arg.source_text.empty()) {
                if (arg.is_type) {
                    arg.source_text = arg.type.to_source_string();
                } else if (arg.expression != nullptr) {
                    arg.source_text =
                        AST::expression_text(arg.expression.get());
                } else {
                    arg.source_text = arg.display_text();
                }
            }

            args.push_back(std::move(arg));

            if (current_.type == TokenType::Comma) {
                advance();
                skip_newlines();
                continue;
            }

            if (current_.type != TokenType::Greater) {
                if (!in_error_recovery_) {
                    report_error(ErrorCode::ExpressionSyntaxError,
                        "expected ',' or '>' in generic argument list");
                }
                const bool recovered =
                    recover_generic_argument_list();
                if (silent_diagnostics_ && recovered) {
                    generic_argument_recovered_ = true;
                }
                return args;
            }
            break;
        } while (true);
        if (current_.type != TokenType::Greater) {
            if (!in_error_recovery_) {
                report_error(ErrorCode::ExpressionSyntaxError,
                    "expected '>' to close generic argument list");
            }
            const bool recovered =
                recover_generic_argument_list();
            if (silent_diagnostics_ && recovered) {
                generic_argument_recovered_ = true;
            }
            return args;
        }
        advance();
        return args;
    }

    GenericRef Parser::parse_generic_reference(std::string_view name,
        bool parse_member) {
        GenericRef ref;
        ref.location = current_location();
        ref.generic_name = std::string(name);
        advance();

        while (current_.type == TokenType::ColonColon &&
            lookahead_type(1) == TokenType::Identifier) {
            advance();
            ref.namespace_path.push_back(ref.generic_name);
            ref.generic_name = std::string(current_.lexeme);
            advance();

            if (current_.type == TokenType::Less) { break; }
        }

        ref.arguments = parse_generic_arguments();

        if (parse_member && current_.type == TokenType::ColonColon) {
            report_error_template(ErrorCode::ExpectedToken,
                { "semicolon or newline" });
            advance();

            if (current_.type == TokenType::Identifier) {
                advance();
            }
            return ref;
        }

        if (parse_member && current_.type == TokenType::Dot) {
            advance();

            if (current_.type == TokenType::Identifier) {
                ref.member = std::string(current_.lexeme);
                advance();
            } else {
                report_error(ErrorCode::ExpressionSyntaxError,
                    "expected member identifier after '.' in generic reference");
            }
        }

        return ref;
    }

    GenericConstraint Parser::parse_generic_constraint() {
        GenericConstraint constraint;
        if (current_.type == TokenType::Identifier && current_.lexeme == "any") {
            constraint.kind = GenericConstraint::Kind::Any;
            constraint.text = "any";
            advance();
            return constraint;
        }

        if (current_.type == TokenType::Keyword_Struct) {
            constraint.kind = GenericConstraint::Kind::Struct;
            constraint.text = "struct";
            advance();
            return constraint;
        }

        if (current_.type == TokenType::Identifier && current_.lexeme == "pointer") {
            constraint.kind = GenericConstraint::Kind::Pointer;
            constraint.text = "pointer";
            advance();
            return constraint;
        }

        if (current_.type == TokenType::Identifier && current_.lexeme == "array") {
            constraint.kind = GenericConstraint::Kind::Array;
            constraint.text = "array";
            advance();
            return constraint;
        }

        if (current_.type == TokenType::Keyword_File) {
            constraint.kind = GenericConstraint::Kind::File;
            constraint.text = "file";
            advance();
            return constraint;
        }

        constraint.kind = GenericConstraint::Kind::Types;
        do {
            Type t = parse_type_specifier(false);
            constraint.text += t.to_string();
            constraint.types.push_back(std::move(t));

            if (current_.type == TokenType::Pipe) {
                constraint.text += " | ";
                advance();
                continue;
            }

            break;
        } while (true);

        return constraint;
    }

    void Parser::skip_generic_definition_tail() {
        while (current_.type != TokenType::EndOfFile &&
            current_.type != TokenType::LeftBrace &&
            current_.type != TokenType::Newline &&
            current_.type != TokenType::Semicolon) {
            advance();
        }

        if (current_.type != TokenType::LeftBrace) { return; }

        int brace_depth = 0;

        while (current_.type != TokenType::EndOfFile) {
            if (current_.type == TokenType::LeftBrace) {
                ++brace_depth;
                advance();
                continue;
            }

            if (current_.type == TokenType::RightBrace) {
                --brace_depth;
                advance();

                if (brace_depth == 0) { break; }

                continue;
            }

            advance();
        }
    }

    bool Parser::parse_generic_arguments(GenericDefinition* def,
        bool parse_as_pattern) {
        def->parameters.clear();
        def->patterns.clear();
        auto parse_type_default = [&](GenericParameter& param) -> bool {
            if (current_.type != TokenType::Assign) { return true; }
            if (param.is_pack) {
                report_error(
                    ErrorCode::VariadicParameterDefaultArgument,
                    "a generic parameter pack may not declare a default argument");
                return false;
            }

            advance();
            Type default_type = parse_type(false, true);

            while (current_.type == TokenType::LeftBracket) {
                SourceLocation bracket_loc = current_.location;
                advance();
                std::optional<std::size_t> size;

                if (current_.type != TokenType::RightBracket) {
                    auto size_expr = parse_compile_time_expression();
                    if (size_expr == nullptr) {
                        report_error_at(bracket_loc,
                            ErrorCode::ArraySizeNotConstant,
                            "array size must be a constant integer expression");
                        return false;
                    }

                    long long integer = 0;
                    double floating = 0.0;
                    bool is_float = false;
                    if (!fold_constant_expression(size_expr.get(), integer,
                        floating, is_float) ||
                        is_float || integer < 0) {
                        report_error_at(bracket_loc,
                            ErrorCode::ArraySizeNotConstant,
                            "array size must be a constant integer expression");
                        return false;
                    }
                    size = static_cast<std::size_t>(integer);
                }

                if (!expect(TokenType::RightBracket,
                    "expected ']' after generic type default array dimension")) {
                    return false;
                }
                default_type = Type::make_array(
                    std::make_shared<Type>(std::move(default_type)), size);
            }

            param.default_type = std::move(default_type);
            param.has_default_type = true;
            return true;
        };

        std::set<std::string> parameter_names;
        if (current_.type != TokenType::Greater) {
            do {
                if (!parse_as_pattern) {
                    silent_parameter_committed_ = false;
                    GenericParameter param;
                    param.location = current_location();
                    bool type_parameter = false;
                    bool dependent_constant = false;
                    Type base_type = Type::make_void();

                    if (current_.type == TokenType::Identifier) {
                        const std::string first(current_.lexeme);
                        const TokenType second = lookahead_type(1);
                        const bool prior_type_parameter =
                            parameter_names.count(first) != 0;
                        const bool declared_type =
                            declared_type_names_.count(first) != 0;

                        if (second == TokenType::Comma ||
                            second == TokenType::Greater ||
                            second == TokenType::Colon ||
                            second == TokenType::Assign ||
                            second == TokenType::Ellipsis) {
                            type_parameter = second != TokenType::Ellipsis;

                            if (second == TokenType::Ellipsis) {
                                param.is_pack = true;
                                if (lookahead_type(2) ==
                                    TokenType::Identifier) {
                                    param.is_type = false;
                                    if (prior_type_parameter) {
                                        param.constant_type_is_parameter = true;
                                        param.constant_type_parameter = first;
                                        param.constant_type =
                                            Type::make_struct(first);
                                    } else if (declared_type) {
                                        param.constant_type =
                                            Type::make_struct(first);
                                    } else {
                                        param.constant_type_is_parameter = true;
                                        param.constant_type_parameter = first;
                                        param.constant_type =
                                            Type::make_struct(first);
                                    }
                                    param.name =
                                        std::string(lookahead(2).lexeme);
                                    silent_parameter_committed_ = true;
                                    advance();
                                    advance();
                                    advance();
                                    parameter_names.insert(param.name);
                                    def->parameters.push_back(
                                        std::move(param));
                                    if (current_.type == TokenType::Comma) {
                                        advance();
                                        continue;
                                    }
                                    break;
                                }
                                param.is_type = true;
                                param.name = first;
                                silent_parameter_committed_ = true;
                                advance();
                                advance();

                                if (current_.type == TokenType::Colon) {
                                    advance();
                                    param.constraint =
                                        parse_generic_constraint();
                                }

                                if (!parse_type_default(param)) {
                                    skip_generic_definition_tail();
                                    return false;
                                }

                                parameter_names.insert(param.name);
                                def->parameters.push_back(std::move(param));
                                if (current_.type == TokenType::Comma) {
                                    advance();
                                    continue;
                                }
                                break;
                            } else if (type_parameter) {
                                param.is_type = true;
                                param.name = first;
                                silent_parameter_committed_ = true;
                                advance();
                            }

                            if (type_parameter) {
                                if (current_.type == TokenType::Colon) {
                                    advance();
                                    param.constraint =
                                        parse_generic_constraint();
                                }
                                if (!parse_type_default(param)) {
                                    skip_generic_definition_tail();
                                    return false;
                                }
                                parameter_names.insert(param.name);
                                def->parameters.push_back(std::move(param));
                                if (current_.type == TokenType::Comma) {
                                    advance();
                                    continue;
                                }
                                break;
                            }
                        } else if (prior_type_parameter ||
                            (!declared_type &&
                                (second == TokenType::Identifier ||
                                    second == TokenType::Star ||
                                    second == TokenType::Power))) {
                            param.is_type = false;
                            param.constant_type_is_parameter = true;
                            param.constant_type_parameter = first;
                            dependent_constant = true;
                            base_type = Type::make_struct(first);
                            advance();
                        } else if (declared_type) {
                            param.is_type = false;
                            base_type = parse_type_specifier(true);
                        } else {
                            report_error(ErrorCode::ExpressionSyntaxError,
                                "invalid generic parameter");
                            skip_generic_definition_tail();
                            return false;
                        }
                    } else if (is_builtin_or_void_type_keyword(
                        current_.type) ||
                        current_.type == TokenType::Keyword_Const) {
                        param.is_type = false;
                        base_type = parse_type_specifier(true);
                    } else {
                        report_error(ErrorCode::ExpressionSyntaxError,
                            "invalid generic parameter");
                        skip_generic_definition_tail();
                        return false;
                    }

                    if (!param.is_type) {
                        while (current_.type == TokenType::Star ||
                            current_.type == TokenType::Power) {
                            if (current_.type == TokenType::Power) {
                                advance();
                                base_type = Type::make_pointer(
                                    std::make_shared<Type>(
                                        Type::make_pointer(
                                            std::make_shared<Type>(
                                                std::move(base_type)))));
                            } else {
                                advance();
                                base_type = Type::make_pointer(
                                    std::make_shared<Type>(
                                        std::move(base_type)));
                            }
                        }

                        if (current_.type == TokenType::Ellipsis) {
                            param.is_pack = true;
                            advance();
                        }

                        if (current_.type != TokenType::Identifier) {
                            report_error(ErrorCode::ExpressionSyntaxError,
                                "expected constant parameter name");
                            skip_generic_definition_tail();
                            return false;
                        }

                        param.name = std::string(current_.lexeme);
                        silent_parameter_committed_ = true;
                        advance();

                        if (current_.type == TokenType::LeftParen) {
                            advance();
                            std::vector<Type> parameters;
                            std::vector<std::string> parameter_names;
                            bool variadic = false;

                            if (current_.type != TokenType::RightParen) {
                                for (;;) {
                                    if (current_.type == TokenType::Ellipsis) {
                                        variadic = true;
                                        advance();
                                        break;
                                    }

                                    parameters.push_back(parse_type(false, true));
                                    parameter_names.push_back(std::string());
                                    if (current_.type == TokenType::Ellipsis) {
                                        variadic = true;
                                        advance();
                                    }
                                    if (current_.type == TokenType::Identifier) {
                                        parameter_names.back() =
                                            std::string(current_.lexeme);
                                        advance();
                                    }

                                    if (variadic) {
                                        break;
                                    }

                                    if (current_.type == TokenType::Comma) {
                                        advance();
                                        continue;
                                    }
                                    break;
                                }
                            }

                            if (!expect(TokenType::RightParen,
                                "expected ')' in constant function pointer parameter")) {
                                skip_generic_definition_tail();
                                return false;
                            }

                            if (current_.type != TokenType::Star &&
                                current_.type != TokenType::Power) {
                                report_error(ErrorCode::ExpressionSyntaxError,
                                    "expected '*' after constant function pointer parameter");
                                skip_generic_definition_tail();
                                return false;
                            }

                            const bool double_pointer =
                                current_.type == TokenType::Power;
                            advance();
                            base_type = Type::make_function(
                                std::make_shared<Type>(std::move(base_type)),
                                parameters, variadic, nullptr, true);
                            base_type.parameter_names =
                                std::move(parameter_names);
                            if (double_pointer) {
                                base_type = Type::make_pointer(
                                    std::make_shared<Type>(
                                        std::move(base_type)));
                            }
                        }

                        while (current_.type == TokenType::LeftBracket) {
                            advance();
                            std::shared_ptr<Expression> size_expr;
                            std::optional<std::size_t> size;

                            if (current_.type != TokenType::RightBracket) {
                                auto expression =
                                    parse_compile_time_expression();
                                if (expression == nullptr) {
                                    report_error(
                                        ErrorCode::ArraySizeNotConstant,
                                        "array parameter size must be a constant integer expression");
                                    skip_generic_definition_tail();
                                    return false;
                                }
                                long long integer = 0;
                                double floating = 0.0;
                                bool is_float = false;
                                if (fold_constant_expression(expression.get(),
                                    integer, floating, is_float) &&
                                    !is_float && integer >= 0) {
                                    size = static_cast<std::size_t>(integer);
                                } else {
                                    size_expr = std::shared_ptr<Expression>(
                                        expression.release());
                                }
                            }

                            if (!expect(TokenType::RightBracket,
                                "expected ']' in constant array parameter")) {
                                skip_generic_definition_tail();
                                return false;
                            }

                            base_type = Type::make_array(
                                std::make_shared<Type>(std::move(base_type)),
                                size);
                            if (size_expr) {
                                param.array_size_expr = size_expr;
                            }
                        }

                        if (current_.type == TokenType::Assign) {
                            if (param.is_pack) {
                                report_error(
                                    ErrorCode::VariadicParameterDefaultArgument,
                                    "a generic parameter pack may not declare a default argument");
                                skip_generic_definition_tail();
                                return false;
                            }
                            advance();
                            auto default_value = parse_compile_time_expression();
                            if (default_value == nullptr) {
                                skip_generic_definition_tail();
                                return false;
                            }
                            param.default_value =
                                std::shared_ptr<Expression>(
                                    default_value.release());
                        }

                        param.constant_type = std::move(base_type);
                        if (!dependent_constant) {
                            param.constant_type_parameter.clear();
                        }
                        parameter_names.insert(param.name);
                        def->parameters.push_back(std::move(param));
                    }
                } else {
                    GenericPatternArg pattern;

                    bool type_like = (is_builtin_type_keyword(current_.type) ||
                        current_.type == TokenType::Keyword_Const ||
                        current_.type == TokenType::Identifier);
                    if (current_.type == TokenType::Identifier &&
                        declared_name_kind(current_.lexeme) ==
                            DeclaredNameKind::Value) {
                        type_like = false;
                    }

                    if (type_like) {
                        std::string constrained_name;
                        GenericConstraint constraint;
                        const bool constraint_first =
                            current_.type == TokenType::Identifier &&
                            lookahead_type(1) == TokenType::Colon;

                        if (constraint_first) {
                            constrained_name = std::string(current_.lexeme);
                            advance();
                            advance();
                            constraint = parse_generic_constraint();
                        }

                        Type t = constraint_first
                            ? Type::make_struct(constrained_name)
                            : parse_type(true, false);

                        for (;;) {
                            if (current_.type == TokenType::LeftBracket) {
                                advance();
                                if (!expect(TokenType::RightBracket, "expected ']' in pattern")) {
                                    skip_generic_definition_tail();
                                    return false;
                                }
                                t = Type::make_array(std::make_shared<Type>(std::move(t)),
                                    std::nullopt);
                                continue;
                            }
                            if (current_.type == TokenType::Star) {
                                advance();
                                t = Type::make_pointer(std::make_shared<Type>(std::move(t)));
                                continue;
                            }

                            if (current_.type == TokenType::Power) {
                                advance();
                                t = Type::make_pointer(std::make_shared<Type>(
                                    Type::make_pointer(std::make_shared<Type>(std::move(t)))));
                                continue;
                            }

                            break;
                        }

                        if (!constraint_first && current_.type == TokenType::Colon) {
                            advance();
                            constraint = parse_generic_constraint();

                            std::function<std::string(const Type&)> first_free =
                                [&](const Type& type) -> std::string {
                                if (type.kind == TypeKind::Struct &&
                                    !type.generic_ref &&
                                    !Type::is_builtin_name(type.struct_name) &&
                                    declared_type_names_.count(type.struct_name) == 0) {
                                    return type.struct_name;
                                }
                                if (type.pointee_type) {
                                    return first_free(*type.pointee_type);
                                }
                                if (type.element_type) {
                                    return first_free(*type.element_type);
                                }
                                if (type.generic_ref) {
                                    for (const GenericArgument& argument :
                                        type.generic_ref->arguments) {
                                        if (!argument.is_type) { continue; }
                                        const std::string found =
                                            first_free(argument.type);
                                        if (!found.empty()) { return found; }
                                    }
                                }
                                return std::string();
                            };

                            constrained_name = first_free(t);
                            pattern.has_constraint = !constrained_name.empty();
                            pattern.constraint = std::move(constraint);
                            pattern.constrained_parameter = constrained_name;
                        } else if (constraint_first) {
                            pattern.has_constraint = true;
                            pattern.constraint = std::move(constraint);
                            pattern.constrained_parameter = constrained_name;
                        }

                        pattern.is_constant = false;
                        pattern.text = t.to_string();
                        pattern.type = std::move(t);
                    } else {
                        auto expr = parse_compile_time_expression();
                        long long iv = 0;
                        double dv = 0.0;
                        bool is_flt = false;
                        bool string_pattern = false;
                        std::string string_value;

                        if (expr != nullptr) {
                            if (auto* prim = dynamic_cast<PrimaryExpression*>(expr.get())) {
                                if (prim->kind ==
                                    PrimaryExpression::Kind::Literal) {
                                    switch (prim->literal_token.type) {
                                    case TokenType::IntegerLiteral:
                                        pattern.constant_type =
                                            Type::integer_literal_type(
                                                prim->literal_token.lexeme);
                                        break;
                                    case TokenType::FloatLiteral:
                                        pattern.constant_type =
                                            Type::float_literal_type(
                                                prim->literal_token.lexeme);
                                        break;
                                    case TokenType::CharLiteral:
                                        pattern.constant_type =
                                            Type::make_char();
                                        break;
                                    case TokenType::BoolLiteral:
                                        pattern.constant_type =
                                            Type::make_bool();
                                        break;
                                    case TokenType::StringLiteral:
                                        pattern.constant_type =
                                            Type::make_string();
                                        string_pattern = true;
                                        string_value = unquote_string(
                                            prim->literal_token.lexeme);
                                        break;
                                    default:
                                        break;
                                    }
                                }
                            }
                        }

                        if (!expr) {
                            report_error_template(
                                ErrorCode::GenericConstantPatternNotConstant,
                                { "<empty>" });
                            skip_generic_definition_tail();
                            return false;
                        }

                        const bool folded = !string_pattern &&
                            fold_constant_expression(
                                expr.get(), iv, dv, is_flt);
                        pattern.is_constant = true;
                        if (expr) {
                            pattern.expression =
                                std::shared_ptr<Expression>(expr.release());
                        }

                        if (string_pattern) {
                            pattern.string_constant = true;
                            pattern.string_value = string_value;
                            pattern.normalized_constant =
                                pattern.constant_type.to_source_string() +
                                ":\"" + string_value + "\"";
                            pattern.text = "\"" + string_value + "\"";
                        } else if (folded && is_flt) {
                            pattern.float_constant = true;
                            pattern.float_value = dv;
                            pattern.text = std::to_string(dv);
                            pattern.normalized_constant =
                                pattern.constant_type.to_source_string() +
                                ":" +
                                AST::Type::format_source_double(dv);
                        } else if (folded) {
                            pattern.int_value = iv;
                            pattern.text = std::to_string(iv);
                            pattern.normalized_constant =
                                pattern.constant_type.to_source_string() +
                                ":" + std::to_string(iv);
                        } else {
                            pattern.text = AST::expression_text(
                                pattern.expression.get());
                        }
                    }

                    def->patterns.push_back(std::move(pattern));
                }

                if (current_.type == TokenType::Comma) {
                    advance();
                    continue;
                }
                break;
            } while (true);
        }

        return true;
    }

    std::unique_ptr<TopLevel> Parser::parse_generic_definition() {
        SourceLocation loc = current_location();
        expect(TokenType::Keyword_Generic, "expected 'generic'");
        std::string name;
        if (!check_identifier_name(name, "generic name after 'generic'")) {
            return nullptr;
        }
        if (!expect(TokenType::Less, "expected '<' after generic name")) {
            return nullptr;
        }

        const std::string generic_key = qualified_generic_name(name);
        const bool seen_before = seen_generic_names_.count(generic_key) != 0;
        auto def = std::make_unique<GenericDefinition>(loc, name);
        declare_generic_name(name);
        DeclarationScopeGuard declaration_scope(*this);

        const std::size_t header_start = mark();
        bool parameter_shaped = false;

        const bool saved_has_error = has_error_;
        const bool saved_recovery = in_error_recovery_;
        const bool saved_dependent_error = dependent_error_;
        const int saved_expression_depth = expression_depth_;
        const std::size_t saved_expression_tokens = expression_tokens_;
        const bool saved_complexity_limit = complexity_limit_hit_;
        const std::size_t saved_suppressed_errors = suppressed_error_count_;

        silent_diagnostics_ = true;
        silent_failure_ = false;
        silent_parameter_committed_ = false;
        silent_declaration_error_ = false;
        const bool parsed = parse_generic_arguments(def.get(), false);
        const bool declaration_error = silent_declaration_error_;
        const bool parameter_ok = parsed && !silent_failure_ &&
            current_.type == TokenType::Greater;
        silent_diagnostics_ = false;
        silent_failure_ = false;
        silent_parameter_committed_ = false;
        silent_declaration_error_ = false;

        if (parameter_ok && !seen_before) {
            parameter_shaped = true;
        } else {
            reset_to(header_start);
            def->parameters.clear();
            def->patterns.clear();
            has_error_ = saved_has_error;
            in_error_recovery_ = saved_recovery;
            dependent_error_ = saved_dependent_error;
            expression_depth_ = saved_expression_depth;
            expression_tokens_ = saved_expression_tokens;
            complexity_limit_hit_ = saved_complexity_limit;
            suppressed_error_count_ = saved_suppressed_errors;
            if (!seen_before && declaration_error) {
                parse_generic_arguments(def.get(), false);
                parameter_shaped = true;
            } else {
                parse_generic_arguments(def.get(), true);
                parameter_shaped = parameter_ok;
                for (const GenericPatternArg& pattern : def->patterns) {
                    if (pattern.has_constraint) {
                        parameter_shaped = false;
                        break;
                    }
                }
            }
        }

        def->parameter_shaped = parameter_shaped;
        if (!expect(TokenType::Greater, "expected '>' to close generic parameter list")) {
            skip_generic_definition_tail();
            return nullptr;
        }

        if (!expect(TokenType::LeftBrace, "expected '{' to open generic block")) {
            recover_missing_block();
            return def;
        }

        for (const GenericParameter& parameter : def->parameters) {
            if (parameter.name.empty()) {
                continue;
            }
            if (parameter.is_type) {
                declaration_scopes_.back().type_names.insert(parameter.name);
            } else {
                declaration_scopes_.back().value_names.insert(parameter.name);
            }
        }

        generic_type_parameter_scopes_.emplace_back();
        for (const GenericParameter& parameter : def->parameters) {
            if (parameter.is_type && !parameter.name.empty()) {
                generic_type_parameter_scopes_.back().insert(parameter.name);
            }
        }

        generic_type_pack_scopes_.emplace_back();
        for (const GenericParameter& parameter : def->parameters) {
            if (parameter.is_type && parameter.is_pack && !parameter.name.empty()) {
                generic_type_pack_scopes_.back().insert(parameter.name);
            }
        }

        generic_non_type_parameter_scopes_.emplace_back();
        for (const GenericParameter& parameter : def->parameters) {
            if (!parameter.is_type && !parameter.name.empty()) {
                generic_non_type_parameter_scopes_.back().insert(parameter.name);
            }
        }

        struct TypePackScopeGuard {
            explicit TypePackScopeGuard(
                std::vector<std::unordered_set<std::string>>& scopes)
                : scopes_(scopes) {
            }

            ~TypePackScopeGuard() {
                scopes_.pop_back();
            }

            std::vector<std::unordered_set<std::string>>& scopes_;
        } type_pack_scope(generic_type_pack_scopes_);

        struct TypeParameterScopeGuard {
            explicit TypeParameterScopeGuard(
                std::vector<std::unordered_set<std::string>>& scopes)
                : scopes_(scopes) {
            }

            ~TypeParameterScopeGuard() {
                scopes_.pop_back();
            }

            std::vector<std::unordered_set<std::string>>& scopes_;
        } type_parameter_scope(generic_type_parameter_scopes_);

        struct NonTypeParameterScopeGuard {
            explicit NonTypeParameterScopeGuard(
                std::vector<std::unordered_set<std::string>>& scopes)
                : scopes_(scopes) {
            }

            ~NonTypeParameterScopeGuard() {
                scopes_.pop_back();
            }

            std::vector<std::unordered_set<std::string>>& scopes_;
        } non_type_parameter_scope(generic_non_type_parameter_scopes_);

        skip_newlines();

        ++generic_block_depth_;

        while (current_.type != TokenType::RightBrace && current_.type != TokenType::EndOfFile) {
            skip_newlines();

            if (current_.type == TokenType::RightBrace) { break; }

            const std::size_t start = mark();

            if (current_.type == TokenType::Keyword_Emit ||
               at_const_if_statement() ||
               at_const_for_statement()) {
                auto item = parse_generic_compile_time_item();

                if (item != nullptr) {
                    def->compile_time_items.push_back(std::move(item));
                    continue;
                }
            }

            auto member = parse_generic_member();

            if (member != nullptr) {
                if (dynamic_cast<ErrorStatement*>(member.get()) != nullptr) {
                    continue;
                }
                if (dynamic_cast<StructDefinition*>(member.get()) == nullptr &&
                    dynamic_cast<FunctionDefinition*>(member.get()) == nullptr &&
                    dynamic_cast<VariableDeclaration*>(member.get()) == nullptr) {
                    report_error_at(member->location, ErrorCode::GenericStatementNotAllowed,
                        "executable statements are not allowed directly inside a generic block");
                    continue;
                }

                def->members.push_back(std::move(member));
            } else {
                if (!in_error_recovery_) {
                    report_error(ErrorCode::GenericStatementNotAllowed,
                        "executable statements are not allowed directly inside a generic block");
                }
                synchronize(RecoveryContext::TopLevel);
                ensure_progress(start);
            }
        }

        for (const auto& member : def->members) {
            if (auto* member_struct =
                    dynamic_cast<StructDefinition*>(member.get())) {
                generic_member_type_names_.insert(member_struct->name);
            }
        }

        --generic_block_depth_;

        expect(TokenType::RightBrace, "expected '}' to close generic block");
        expect_stmt_end("generic definition");
        return def;
    }

    std::unique_ptr<TopLevel> Parser::parse_generic_member() {
        if (current_.type == TokenType::Keyword_Export) {
            return parse_export_member("a generic block");
        }
        if (current_.type == TokenType::Keyword_Struct) {
            return parse_struct_definition();
        }
        if (at_struct_attribute()) {
            return parse_struct_definition();
        }
        TokenType tt = current_.type;
        bool type_start = (is_type_start_keyword(tt) ||
            tt == TokenType::Identifier);
        if (type_start) {
            if (looks_like_operator_definition()) {
                return parse_operator_definition();
            }
            return parse_function_definition();
        }
        return nullptr;
    }

}
