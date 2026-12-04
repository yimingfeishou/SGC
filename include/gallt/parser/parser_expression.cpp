#include "../parser/parser.hpp"
#include "parser_detail.hpp"
#include "../semantic/constant_folding.hpp"
#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <string>
#include <system_error>

using namespace gallt::AST;

namespace gallt {
    using namespace parser_detail;

    std::unique_ptr<Expression> Parser::parse_condition_expression() {
        if (current_.type != TokenType::LeftParen) {
            report_error(ErrorCode::ExpressionSyntaxError,
                "expected '(' after '@if'");
            return nullptr;
        }
        advance();
        skip_newlines();
        auto expr = parse_expression();

        if (expr == nullptr) {
            report_error(ErrorCode::ExpressionSyntaxError,
                "expected condition expression after '('");
            return nullptr;
        }

        skip_newlines();

        if (!expect(TokenType::RightParen, "expected ')' after condition expression")) {
            return nullptr;
        }
        return expr;
    }

    std::unique_ptr<Expression> Parser::parse_property_argument(
        PropertyArgumentMode mode) {
        SourceLocation loc = current_location();
        if (mode == PropertyArgumentMode::CompileTimeExpression) {
            return parse_compile_time_expression();
        }

        if (current_.type == TokenType::Identifier ||
            is_type_start_keyword(current_.type)) {
            Type type = parse_type(true, true);
            type = finish_declarator_type(std::move(type), true);
            if (type.kind == TypeKind::Error) { return nullptr; }
            return PrimaryExpression::make_layout_type(loc,
                std::move(type));
        }

        report_error(ErrorCode::ExpressionSyntaxError,
            "expected type name in compile-time property");
        return nullptr;
    }

    std::unique_ptr<Expression> Parser::parse_expression() {
        struct NestingGuard {
            int& depth;
            explicit NestingGuard(int& d) : depth(d) { ++depth; }

            ~NestingGuard() { --depth; }
        } guard(expression_depth_);

        if (expression_depth_ == 1) {
            expression_tokens_ = 0;
        }

        if (expression_depth_ > kMaxExpressionNesting) {
            if (!complexity_limit_hit_) {
                report_error(ErrorCode::ExpressionSyntaxError,
                    "expression nesting is too deep (more than " +
                    std::to_string(kMaxExpressionNesting) + " levels)");
                complexity_limit_hit_ = true;
            }

            return nullptr;
        }

        if (complexity_limit_hit_) {
            return nullptr;
        }

        auto expr = parse_assignment_expression();

        if (complexity_limit_hit_) {
            return nullptr;
        }

        if (expr == nullptr) {
            if (!in_error_recovery_) {
                report_error(ErrorCode::ExpressionSyntaxError, "expected expression");
            }
            const SourceLocation loc = current_location();
            synchronize(RecoveryContext::Expression);
            return make_error_expression(loc);
        }

        return expr;
    }

    std::unique_ptr<Expression> Parser::parse_assignment_expression() {
        auto left = parse_conditional_expression();
        if (left == nullptr) { return nullptr; }

        return parse_assignment_expression_tail(std::move(left));
    }

    std::unique_ptr<Expression> Parser::parse_assignment_expression_tail(
        std::unique_ptr<Expression> left) {
        if (current_.type == TokenType::Assign ||
            current_.type == TokenType::PlusAssign ||
            current_.type == TokenType::MinusAssign ||
            current_.type == TokenType::StarAssign ||
            current_.type == TokenType::SlashAssign ||
            current_.type == TokenType::PercentAssign ||
            current_.type == TokenType::AndAssign ||
            current_.type == TokenType::OrAssign ||
            current_.type == TokenType::XorAssign ||
            compound_shift_assignment()) {
            SourceLocation loc = current_.location;
            AssignmentExpression::Operator op;
            if (compound_shift_assignment()) {
                const bool is_left_shift = current_.type == TokenType::Less;
                const std::size_t consumed =
                    lookahead_type(1) == TokenType::LessEqual ||
                    lookahead_type(1) == TokenType::GreaterEqual ? 2u : 3u;

                for (std::size_t i = 0; i < consumed; ++i) {
                    advance();
                }

                op = is_left_shift
                    ? AssignmentExpression::Operator::ShiftLeftAssign
                    : AssignmentExpression::Operator::ShiftRightAssign;
            } else {
                switch (current_.type) {
                case TokenType::Assign: op = AssignmentExpression::Operator::Assign; break;
                case TokenType::PlusAssign: op = AssignmentExpression::Operator::PlusAssign; break;
                case TokenType::MinusAssign: op = AssignmentExpression::Operator::MinusAssign; break;
                case TokenType::StarAssign: op = AssignmentExpression::Operator::StarAssign; break;
                case TokenType::SlashAssign: op = AssignmentExpression::Operator::SlashAssign; break;
                case TokenType::PercentAssign: op = AssignmentExpression::Operator::PercentAssign; break;
                case TokenType::AndAssign: op = AssignmentExpression::Operator::AndAssign; break;
                case TokenType::OrAssign: op = AssignmentExpression::Operator::OrAssign; break;
                case TokenType::XorAssign: op = AssignmentExpression::Operator::XorAssign; break;
                default: op = AssignmentExpression::Operator::Assign; break;
                }
                advance();
            }

            auto right = parse_assignment_expression();

            if (right == nullptr) {
                report_error(ErrorCode::ExpressionSyntaxError, "expected right-hand side of assignment");
                return nullptr;
            }

            return std::make_unique<AssignmentExpression>(loc, std::move(left), op, std::move(right));
        }

        return left;
    }

    bool Parser::compound_shift_assignment() const {
        if (current_.type != TokenType::Less && current_.type != TokenType::Greater) {
            return false;
        }

        if (current_.type == TokenType::Less) {
            if (lookahead_type(1) == TokenType::LessEqual) {
                return true;
            }
            return lookahead_type(1) == TokenType::Less &&
                lookahead_type(2) == TokenType::Assign;
        }

        if (lookahead_type(1) == TokenType::GreaterEqual) {
            return true;
        }

        return lookahead_type(1) == TokenType::Greater &&
            lookahead_type(2) == TokenType::Assign;
    }

    bool Parser::shift_followed_by_assign() const {
        if (current_.type != TokenType::Less && current_.type != TokenType::Greater) {
            return false;
        }

        if (lookahead_type(1) != current_.type) {
            return false;
        }

        TokenType third = lookahead_type(2);
        return third == TokenType::Assign || third == TokenType::LessEqual ||
            third == TokenType::GreaterEqual;
    }

    bool Parser::at_shift_or_assign_head() const {
        if (current_.type == TokenType::Less) {
            return lookahead_type(1) == TokenType::Less ||
                lookahead_type(1) == TokenType::LessEqual;
        }

        if (current_.type == TokenType::Greater) {
            return lookahead_type(1) == TokenType::Greater ||
                lookahead_type(1) == TokenType::GreaterEqual;
        }

        return false;
    }

    std::unique_ptr<Expression> Parser::parse_conditional_expression() {
        auto condition = parse_logical_or_expression();
        if (condition == nullptr) { return nullptr; }

        if (current_.type != TokenType::Question) {
            return condition;
        }

        SourceLocation loc = current_.location;
        advance();
        auto then_expr = parse_expression();

        if (then_expr == nullptr) {
            report_error(ErrorCode::ExpressionSyntaxError,
                "expected expression after '?'");
            return nullptr;
        }

        if (!expect(TokenType::Colon, "expected ':' in conditional expression")) {
            return nullptr;
        }

        auto else_expr = parse_conditional_expression();

        if (else_expr == nullptr) {
            report_error(ErrorCode::ExpressionSyntaxError,
                "expected expression after ':' in conditional expression");
            return nullptr;
        }

        return std::make_unique<ConditionalExpression>(loc, std::move(condition),
            std::move(then_expr), std::move(else_expr));
    }

    std::unique_ptr<Expression> Parser::parse_logical_or_expression() {
        auto left = parse_logical_and_expression();
        if (left == nullptr) { return nullptr; }

        while (current_.type == TokenType::LogicalOr) {
            SourceLocation loc = current_.location;
            advance();
            auto right = parse_logical_and_expression();

            if (right == nullptr) {
                report_error(ErrorCode::ExpressionSyntaxError, "expected right operand of '||'");
                return nullptr;
            }

            left = std::make_unique<LogicalOrExpression>(loc, std::move(left), std::move(right));
        }

        return left;
    }

    std::unique_ptr<Expression> Parser::parse_logical_and_expression() {
        auto left = parse_bitwise_expression();
        if (left == nullptr) { return nullptr; }

        while (current_.type == TokenType::LogicalAnd) {
            SourceLocation loc = current_.location;
            advance();
            auto right = parse_bitwise_expression();

            if (right == nullptr) {
                report_error(ErrorCode::ExpressionSyntaxError, "expected right operand of '&&'");
                return nullptr;
            }

            left = std::make_unique<LogicalAndExpression>(loc, std::move(left), std::move(right));
        }

        return left;
    }

    std::unique_ptr<Expression> Parser::parse_bitwise_expression() {
        auto left = parse_comparison_expression();
        if (left == nullptr) { return nullptr; }

        while (current_.type == TokenType::AddressOf ||
            current_.type == TokenType::Caret ||
            current_.type == TokenType::Pipe) {
            SourceLocation loc = current_.location;
            BitwiseExpression::Operator op = BitwiseExpression::Operator::And;
            if (current_.type == TokenType::Caret) {
                op = BitwiseExpression::Operator::Xor;
            } else if (current_.type == TokenType::Pipe) {
                op = BitwiseExpression::Operator::Or;
            }
            advance();
            auto right = parse_comparison_expression();

            if (right == nullptr) {
                report_error(ErrorCode::ExpressionSyntaxError,
                    "expected right operand of the bitwise operator");
                return nullptr;
            }

            left = std::make_unique<BitwiseExpression>(loc, std::move(left), op,
                std::move(right));
        }

        return left;
    }

    std::unique_ptr<Expression> Parser::parse_comparison_expression() {
        auto left = parse_shift_expression();
        if (left == nullptr) { return nullptr; }

        while (current_.type == TokenType::Greater ||
            current_.type == TokenType::Less ||
            current_.type == TokenType::Equal ||
            current_.type == TokenType::NotEqual ||
            current_.type == TokenType::GreaterEqual ||
            current_.type == TokenType::LessEqual) {
            if (reflect_target_depth_ > 0 &&
                current_.type == TokenType::Greater &&
                !recovery_starts_expression(lookahead_type(1))) {
                break;
            }
            if (at_shift_or_assign_head()) {
                break;
            }
            SourceLocation loc = current_.location;
            ComparisonExpression::Operator op;
            switch (current_.type) {
            case TokenType::Greater: op = ComparisonExpression::Operator::Greater; break;
            case TokenType::Less: op = ComparisonExpression::Operator::Less; break;
            case TokenType::Equal: op = ComparisonExpression::Operator::Equal; break;
            case TokenType::NotEqual: op = ComparisonExpression::Operator::NotEqual; break;
            case TokenType::GreaterEqual: op = ComparisonExpression::Operator::GreaterEqual; break;
            case TokenType::LessEqual: op = ComparisonExpression::Operator::LessEqual; break;
            default: op = ComparisonExpression::Operator::Equal; break;
            }
            advance();
            auto right = parse_shift_expression();

            if (right == nullptr) {
                report_error(ErrorCode::ExpressionSyntaxError, "expected right operand of comparison");
                return nullptr;
            }

            left = std::make_unique<ComparisonExpression>(loc, std::move(left), op, std::move(right));
        }

        return left;
    }

    std::unique_ptr<Expression> Parser::parse_shift_expression() {
        auto left = parse_additive_expression();
        if (left == nullptr) { return nullptr; }

        while ((current_.type == TokenType::Less || current_.type == TokenType::Greater) &&
            lookahead_type(1) == current_.type &&
            !shift_followed_by_assign()) {
            SourceLocation loc = current_.location;
            const bool is_left_shift = current_.type == TokenType::Less;
            advance();
            advance();
            auto right = parse_additive_expression();

            if (right == nullptr) {
                report_error(ErrorCode::ExpressionSyntaxError,
                    is_left_shift ? "expected right operand of '<<'"
                                  : "expected right operand of '>>'");
                return nullptr;
            }

            left = std::make_unique<ShiftExpression>(loc, std::move(left),
                is_left_shift ? ShiftExpression::Operator::Left
                              : ShiftExpression::Operator::Right,
                std::move(right));
        }

        return left;
    }

    std::unique_ptr<Expression> Parser::parse_additive_expression() {
        auto left = parse_multiplicative_expression();
        if (left == nullptr) { return nullptr; }

        while (current_.type == TokenType::Plus || current_.type == TokenType::Minus) {
            SourceLocation loc = current_.location;
            AdditiveExpression::Operator op;
            if (current_.type == TokenType::Plus) {
                op = AdditiveExpression::Operator::Plus;
            } else {
                op = AdditiveExpression::Operator::Minus;
            }
            advance();
            auto right = parse_multiplicative_expression();

            if (right == nullptr) {
                report_error(ErrorCode::ExpressionSyntaxError, "expected right operand of additive operator");
                return nullptr;
            }

            left = std::make_unique<AdditiveExpression>(loc, std::move(left), op, std::move(right));
        }

        return left;
    }

    std::unique_ptr<Expression> Parser::parse_multiplicative_expression() {
        auto left = parse_power_expression();
        if (left == nullptr) { return nullptr; }

        while (current_.type == TokenType::Star || current_.type == TokenType::Slash ||
            current_.type == TokenType::Percent) {
            SourceLocation loc = current_.location;
            MultiplicativeExpression::Operator op;
            if (current_.type == TokenType::Star) {
                op = MultiplicativeExpression::Operator::Multiply;
            } else if (current_.type == TokenType::Slash) {
                op = MultiplicativeExpression::Operator::Divide;
            } else {
                op = MultiplicativeExpression::Operator::Remainder;
            }
            advance();
            auto right = parse_power_expression();

            if (right == nullptr) {
                report_error(ErrorCode::ExpressionSyntaxError, "expected right operand of multiplicative operator");
                return nullptr;
            }

            left = std::make_unique<MultiplicativeExpression>(loc, std::move(left), op, std::move(right));
        }

        return left;
    }

    std::unique_ptr<Expression> Parser::parse_power_expression() {
        auto left = parse_unary_expression();
        if (left == nullptr) { return nullptr; }

        if (current_.type == TokenType::Power) {
            SourceLocation loc = current_.location;
            advance();
            auto right = parse_power_expression();
            if (right == nullptr) {
                report_error(ErrorCode::ExpressionSyntaxError, "expected right operand of '**'");
                return nullptr;
            }
            left = std::make_unique<PowerExpression>(loc, std::move(left), std::move(right));
        }

        return left;
    }

    std::unique_ptr<Expression> Parser::parse_unary_expression() {
        if (current_.type == TokenType::Increment ||
            current_.type == TokenType::Decrement ||
            current_.type == TokenType::LogicalNot ||
            current_.type == TokenType::AddressOf ||
            current_.type == TokenType::Tilde ||
            current_.type == TokenType::Star ||
            current_.type == TokenType::Plus ||
            current_.type == TokenType::Minus) {
            SourceLocation loc = current_.location;
            UnaryExpression::Operator op;
            switch (current_.type) {
            case TokenType::Increment: op = UnaryExpression::Operator::Increment; break;
            case TokenType::Decrement: op = UnaryExpression::Operator::Decrement; break;
            case TokenType::LogicalNot: op = UnaryExpression::Operator::LogicalNot; break;
            case TokenType::AddressOf: op = UnaryExpression::Operator::AddressOf; break;
            case TokenType::Tilde: op = UnaryExpression::Operator::BitwiseNot; break;
            case TokenType::Star: op = UnaryExpression::Operator::Dereference; break;
            case TokenType::Plus: op = UnaryExpression::Operator::UnaryPlus; break;
            case TokenType::Minus: op = UnaryExpression::Operator::UnaryMinus; break;
            default: op = UnaryExpression::Operator::LogicalNot; break;
            }
            advance();
            auto operand = parse_unary_expression();
            if (operand == nullptr) {
                report_error(ErrorCode::ExpressionSyntaxError, "expected operand for unary operator");
                return nullptr;
            }
            return std::make_unique<UnaryExpression>(loc, op, std::move(operand));
        }
        if (current_.type == TokenType::Power) {
            SourceLocation loc = current_.location;
            advance();
            auto operand = parse_unary_expression();
            if (operand == nullptr) {
                report_error(ErrorCode::ExpressionSyntaxError,
                    "expected operand for dereference operator");
                return nullptr;
            }
            auto inner = std::make_unique<UnaryExpression>(
                loc, UnaryExpression::Operator::Dereference, std::move(operand));
            return std::make_unique<UnaryExpression>(
                loc, UnaryExpression::Operator::Dereference, std::move(inner));
        }
        return parse_postfix_expression();
    }

    std::unique_ptr<Expression> Parser::parse_postfix_expression() {
        auto primary = parse_primary_expression();
        if (primary == nullptr) { return nullptr; }
        return parse_postfix_operator(std::move(primary));
    }

    std::unique_ptr<Expression> Parser::parse_postfix_operator(std::unique_ptr<Expression> base) {
        while (true) {
            SourceLocation loc = current_.location;
            if (current_.type == TokenType::LeftBracket) {
                advance();
                auto index = parse_expression();

                if (index == nullptr) {
                    report_error(ErrorCode::ExpressionSyntaxError, "expected index expression");
                    return nullptr;
                }

                if (!expect(TokenType::RightBracket, "expected ']' after index")) {
                    return nullptr;
                }
                base = std::make_unique<PostfixExpression>(
                    loc, std::move(base), PostfixExpression::Operator::Subscript,
                    std::move(index));
            } else if (current_.type == TokenType::LeftParen) {
                advance();
                std::vector<std::unique_ptr<Expression>> args;
                bool layout_call = false;
                if (auto* callee = dynamic_cast<PrimaryExpression*>(base.get())) {
                    layout_call = callee->kind == PrimaryExpression::Kind::Identifier &&
                        !callee->is_layout_type &&
                        (callee->identifier == "size" || callee->identifier == "align");
                }

                if (current_.type != TokenType::RightParen) {
                    Type layout_type;
                    if (layout_call && try_parse_size_align_type_argument(layout_type)) {
                        args.push_back(PrimaryExpression::make_layout_type(loc,
                            std::move(layout_type)));
                    } else {
                        args = parse_argument_list();
                    }

                    if (args.empty() && current_.type != TokenType::RightParen) {
                        report_error(ErrorCode::ExpressionSyntaxError, "invalid argument list");
                    }
                }

                if (!expect(TokenType::RightParen, "expected ')' after function arguments")) {
                    return nullptr;
                }
                base = std::make_unique<PostfixExpression>(
                    loc, std::move(base), PostfixExpression::Operator::FunctionCall,
                    nullptr, std::move(args));
            } else if (current_.type == TokenType::Increment) {
                advance();
                base = std::make_unique<PostfixExpression>(
                    loc, std::move(base), PostfixExpression::Operator::Increment);
            } else if (current_.type == TokenType::Decrement) {
                advance();
                base = std::make_unique<PostfixExpression>(
                    loc, std::move(base), PostfixExpression::Operator::Decrement);
            } else if (current_.type == TokenType::Dot) {
                advance();
                if (current_.type != TokenType::Identifier) {
                    report_error(ErrorCode::ExpressionSyntaxError,
                        "expected member name after '.'");
                    return nullptr;
                }

                std::string member(current_.lexeme);
                advance();

                if ((member == "is_same" || member == "is_convertible" ||
                    member == "has_member") && current_.type == TokenType::Less) {
                    advance();
                    std::vector<std::unique_ptr<Expression>> args;

                    if (current_.type != TokenType::Greater) {
                        do {
                            auto arg = parse_property_argument(
                                member == "has_member"
                                    ? PropertyArgumentMode::
                                        CompileTimeExpression
                                    : PropertyArgumentMode::Type);
                            if (arg == nullptr) { return nullptr; }
                            args.push_back(std::move(arg));

                            if (current_.type == TokenType::Comma) {
                                advance();
                                continue;
                            }

                            break;
                        } while (true);
                    }

                    if (!expect(TokenType::Greater,
                        "expected '>' to close compile-time property argument list")) {
                        return nullptr;
                    }
                    base = std::make_unique<CompileTimePropertyExpression>(loc,
                        std::move(base), member, std::move(args));
                    continue;
                }
                base = std::make_unique<PostfixExpression>(
                    loc, std::move(base), PostfixExpression::Operator::Dot,
                    nullptr, std::vector<std::unique_ptr<Expression>>{},
                    Type(), member);
            } else if (current_.type == TokenType::Arrow) {
                advance();
                if (current_.type != TokenType::Identifier) {
                    report_error(ErrorCode::ExpressionSyntaxError,
                        "expected member name after '->'");
                    return nullptr;
                }

                std::string member(current_.lexeme);
                advance();
                base = std::make_unique<PostfixExpression>(
                    loc, std::move(base), PostfixExpression::Operator::Arrow,
                    nullptr, std::vector<std::unique_ptr<Expression>>{},
                    Type(), member);
            } else if (current_.type == TokenType::ColonColon) {
                report_error_template(ErrorCode::ScopeOperatorOperandInvalid,
                    { std::string("expression") });
                advance();
                if (current_.type == TokenType::Identifier) {
                    advance();
                }
                break;
            } else if (current_.type == TokenType::Ellipsis) {
                advance();
                base = std::make_unique<PostfixExpression>(
                    loc, std::move(base), PostfixExpression::Operator::PackExpand);
            } else {
                break;
            }
        }
        return base;
    }

    std::unique_ptr<Expression> Parser::parse_primary_expression() {
        SourceLocation loc = current_.location;
        switch (current_.type) {
        case TokenType::IntegerLiteral:
        case TokenType::FloatLiteral:
        case TokenType::CharLiteral:
        case TokenType::StringLiteral:
        case TokenType::BoolLiteral: {
            Token lit = current_;
            advance();
            return std::make_unique<PrimaryExpression>(loc, lit);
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
            TokenType after = lookahead_type(1);
            if (after == TokenType::RightParen || after == TokenType::Comma) {
                std::string type_name(current_.lexeme);
                advance();
                return std::make_unique<PrimaryExpression>(loc, type_name);
            }
            return reject_legacy_type_conversion(loc);
        }

        case TokenType::Keyword_Void: {
            TokenType after = lookahead_type(1);
            if (after == TokenType::RightParen || after == TokenType::Comma) {
                std::string type_name(current_.lexeme);
                advance();
                return std::make_unique<PrimaryExpression>(loc, type_name);
            }
            return reject_legacy_type_conversion(loc);
        }

        case TokenType::Keyword_File: {
            TokenType after = lookahead_type(1);
            if (after == TokenType::RightParen || after == TokenType::Comma) {
                std::string type_name(current_.lexeme);
                advance();
                return std::make_unique<PrimaryExpression>(loc, type_name);
            }
            return reject_legacy_type_conversion(loc);
        }

        case TokenType::Keyword_Reflect:
            return parse_reflect_expression();

        case TokenType::Keyword_Cast:
        case TokenType::Keyword_Bitcopy: {
            const bool is_bitcopy = current_.type == TokenType::Keyword_Bitcopy;
            advance();
            Type cast_type;

            const char* keyword = is_bitcopy ? "bitcopy" : "cast";
            if (!parse_conversion_target_type(cast_type, true, keyword)) {
                return nullptr;
            }

            auto operand = parse_expression();
            if (operand == nullptr) {
                report_error_at(loc, ErrorCode::ExpressionSyntaxError,
                    std::string("expected expression in ") + keyword + "<...>");
                return nullptr;
            }
            if (!expect(TokenType::RightParen,
                std::string("expected ')' after ") + keyword + " operand")) {
                return nullptr;
            }
            auto result = std::make_unique<PostfixExpression>(
                loc, std::move(operand), PostfixExpression::Operator::Cast,
                nullptr, std::vector<std::unique_ptr<Expression>>{},
                std::move(cast_type));
            result->is_bitcopy = is_bitcopy;
            return result;
        }

        case TokenType::Identifier: {
            std::string id(current_.lexeme);
            const bool plain_type_name =
                declared_name_kind(id) == DeclaredNameKind::Type;
            if ((plain_type_name && looks_like_pointer_type_cast()) ||
                looks_like_qualified_pointer_type_cast()) {
                return reject_legacy_type_conversion(loc);
            }
            if (looks_like_generic_instantiation()) {
                GenericRef ref = parse_generic_reference(id);
                return std::make_unique<PrimaryExpression>(loc, std::move(ref));
            }
            if (lookahead_type(1) == TokenType::ColonColon) {
                std::vector<std::string> path;
                path.push_back(id);
                advance();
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
            if (lookahead_type(1) == TokenType::LeftParen &&
                (id == "copy" || id == "move" || id == "deep_copy" || id == "shallow_copy")) {
                PrimaryExpression::CopyMoveKind cm = PrimaryExpression::CopyMoveKind::Copy;
                if (id == "move") {
                    cm = PrimaryExpression::CopyMoveKind::Move;
                } else if (id == "deep_copy") {
                    cm = PrimaryExpression::CopyMoveKind::DeepCopy;
                } else if (id == "shallow_copy") {
                    cm = PrimaryExpression::CopyMoveKind::ShallowCopy;
                }
                advance();
                advance();
                auto operand = parse_expression();
                if (operand == nullptr) {
                    report_error(ErrorCode::ExpressionSyntaxError,
                        "expected operand for " + id);
                    return nullptr;
                }
                if (!expect(TokenType::RightParen, "expected ')' after " + id + " operand")) {
                    return nullptr;
                }
                return std::make_unique<PrimaryExpression>(loc, cm, std::move(operand));
            }
            bool construct_type_start = false;
            switch (lookahead_type(1)) {
            case TokenType::Identifier:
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
            case TokenType::Keyword_Void:
                construct_type_start = true;
                break;
            default:
                construct_type_start = false;
                break;
            }
            if (id == "construct" && construct_type_start) {
                advance();
                Type construct_type = parse_type(true, false);
                if (!expect(TokenType::LeftParen, "expected '(' after construct type")) {
                    return nullptr;
                }
                std::vector<std::unique_ptr<Expression>> args;
                if (current_.type != TokenType::RightParen) {
                    args = parse_argument_list();
                }
                if (!expect(TokenType::RightParen, "expected ')' after construct arguments")) {
                    return nullptr;
                }
                std::unique_ptr<Expression> placement = nullptr;
                if (current_.type == TokenType::Identifier && current_.lexeme == "at") {
                    advance();
                    placement = parse_expression();

                    if (placement == nullptr) {
                        report_error(ErrorCode::ExpressionSyntaxError,
                            "expected pointer expression after 'at'");
                        return nullptr;
                    }
                }

                return std::make_unique<PrimaryExpression>(
                    loc, std::move(construct_type), std::move(args), std::move(placement));
            }
            advance();
            return std::make_unique<PrimaryExpression>(loc, id);
        }

        case TokenType::LeftParen: {
            advance();
            auto expr = parse_expression();
            if (expr == nullptr) {
                report_error(ErrorCode::ExpressionSyntaxError, "expected expression inside parentheses");
                return nullptr;
            }
            if (!expect(TokenType::RightParen, "expected ')' after parenthesized expression")) {
                return nullptr;
            }
            return std::make_unique<PrimaryExpression>(loc, std::move(expr));
        }

        case TokenType::Keyword_Null: {
            advance();
            return PrimaryExpression::make_null(loc);
        }

        case TokenType::Keyword_Heap: {
            advance();
            if (!expect(TokenType::LeftParen, "expected '(' after 'heap'")) {
                return nullptr;
            }
            Type heap_type = parse_type(false);
            if (heap_type.kind == TypeKind::Void) {
                report_error(ErrorCode::HeapFirstArgNotType, "heap() first argument must be a type");
            }
            std::unique_ptr<Expression> size_expr = nullptr;
            if (current_.type == TokenType::Comma) {
                advance();
                size_expr = parse_expression();
                if (size_expr == nullptr) {
                    report_error(ErrorCode::ExpressionSyntaxError, "expected size expression in heap()");
                }
            }
            if (!expect(TokenType::RightParen, "expected ')' after heap() arguments")) {
                return nullptr;
            }
            return std::make_unique<PrimaryExpression>(loc, std::move(heap_type), std::move(size_expr));
        }

        default: {
            if (try_recover_primary_expression("expected primary expression")) {
                return parse_primary_expression();
            }
            if (!in_error_recovery_) {
                report_error(ErrorCode::ExpressionSyntaxError,
                    "expected primary expression");
            }
            const SourceLocation error_loc = current_location();
            synchronize(RecoveryContext::Expression);
            return make_error_expression(error_loc);
        }
        }
    }

    std::unique_ptr<Expression> Parser::parse_reflect_expression() {
        SourceLocation loc = current_location();
        advance();
        if (!expect(TokenType::Less, "expected '<' after 'reflect'")) {
            return nullptr;
        }

        const ParseCheckpoint target_checkpoint =
            save_parse_checkpoint();

        std::optional<Type> type_target;
        std::size_t type_target_end = target_checkpoint.token_index;
        silent_diagnostics_ = true;
        silent_failure_ = false;
        Type parsed_type = parse_type(true, true);
        if (!silent_failure_ &&
            current_.type == TokenType::Greater) {
            type_target = std::move(parsed_type);
            type_target_end = mark();
        }

        restore_parse_checkpoint(target_checkpoint);

        std::unique_ptr<Expression> expression_target;
        std::size_t expression_target_end =
            target_checkpoint.token_index;
        silent_diagnostics_ = true;
        silent_failure_ = false;
        ++reflect_target_depth_;
        std::unique_ptr<Expression> parsed_expression =
            parse_expression();
        --reflect_target_depth_;
        if (!silent_failure_ &&
            parsed_expression != nullptr &&
            current_.type == TokenType::Greater) {
            expression_target = std::move(parsed_expression);
            expression_target_end = mark();
        }

        restore_parse_checkpoint(target_checkpoint);

        if (!type_target.has_value() &&
            expression_target == nullptr) {
            report_error_template_at(loc, ErrorCode::ExpectedToken,
                { ">" });
            return nullptr;
        }

        std::unique_ptr<Expression> result;
        if (type_target.has_value() &&
            expression_target != nullptr) {
            reset_to(std::max(type_target_end,
                expression_target_end));
            result = std::make_unique<ReflectExpression>(
                loc, std::move(*type_target),
                std::move(expression_target));
        } else if (type_target.has_value()) {
            reset_to(type_target_end);
            result = std::make_unique<ReflectExpression>(
                loc, std::move(*type_target));
        } else {
            reset_to(expression_target_end);
            result = std::make_unique<ReflectExpression>(
                loc, std::move(expression_target));
        }

        if (!expect(TokenType::Greater,
            "expected '>' after reflect target")) {
            return nullptr;
        }
        return result;
    }

    std::unique_ptr<Expression> Parser::reject_legacy_type_conversion(
        SourceLocation loc) {
        report_error_at(loc, ErrorCode::ExpressionSyntaxError,
            "type conversion must be written as cast<[type]>(value)");

        const bool function_pointer_suffix = cast_type_has_function_pointer_suffix();
        Type target = parse_type(true, false);

        if (function_pointer_suffix) {
            auto suffix = parse_function_pointer_suffix(target);
            if (suffix.has_value()) { target = std::move(suffix.value()); }
        }

        if (current_.type != TokenType::LeftParen) { return nullptr; }

        advance();
        auto operand = parse_expression();
        if (operand == nullptr) { return nullptr; }
        if (!expect(TokenType::RightParen, "expected ')' after expression")) {
            return nullptr;
        }

        in_error_recovery_ = false;
        return operand;
    }

    bool Parser::parse_conversion_target_type(Type& out, bool allow_void,
        const char* keyword) {
        if (current_.type != TokenType::Less) {
            report_error(ErrorCode::ExpressionSyntaxError,
                std::string("expected '<' after '") + keyword + "'");
            return false;
        }

        advance();

        if (current_.type == TokenType::Greater ||
            current_.type == TokenType::RightParen ||
            current_.type == TokenType::EndOfFile) {
            report_error(ErrorCode::ExpressionSyntaxError,
                std::string("expected a target type in ") + keyword + "<...>");
            return false;
        }

        Type target = parse_type(allow_void, false);

        if (current_.type == TokenType::LeftParen) {
            auto suffix = parse_function_pointer_suffix(target);
            if (suffix.has_value()) { target = std::move(suffix.value()); }
        }

        if (!expect(TokenType::Greater,
            std::string("expected '>' after ") + keyword + " target type")) {
            return false;
        }

        if (!expect(TokenType::LeftParen,
            std::string("expected '(' after ") + keyword + " target type")) {
            return false;
        }

        out = std::move(target);
        return true;
    }

    std::vector<std::unique_ptr<Expression>> Parser::parse_argument_list() {
        std::vector<std::unique_ptr<Expression>> args;

        do {
            auto expr = parse_expression();

            if (expr == nullptr) {
                report_error(ErrorCode::ExpressionSyntaxError, "expected expression in argument list");
                break;
            }

            args.push_back(std::move(expr));

            if (current_.type != TokenType::Comma) {
                break;
            }

            advance();
        } while (true);

        return args;
    }

    std::unique_ptr<Expression> Parser::parse_optional_expression() {
        if (current_.type == TokenType::Semicolon || current_.type == TokenType::RightParen) {
            return nullptr;
        }
        return parse_expression();
    }

}
