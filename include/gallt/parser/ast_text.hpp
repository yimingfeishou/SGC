#ifndef GALLT_PARSER_AST_TEXT_HPP
#define GALLT_PARSER_AST_TEXT_HPP

#include "ast.hpp"

namespace gallt {

    namespace AST {

        inline std::string expression_text(const Expression* expr) {
            if (expr == nullptr) { return "<empty>"; }

            if (auto* primary = dynamic_cast<const PrimaryExpression*>(expr)) {
                switch (primary->kind) {
                case PrimaryExpression::Kind::Literal:
                    return std::string(primary->literal_token.lexeme);
                case PrimaryExpression::Kind::Identifier:
                    return primary->source_identifier.empty()
                        ? primary->identifier : primary->source_identifier;
                case PrimaryExpression::Kind::Parens:
                    return "(" + expression_text(
                        primary->paren_expr.get()) + ")";
                case PrimaryExpression::Kind::Null:
                    return "null";
                case PrimaryExpression::Kind::Heap: {
                    std::string text = "heap(" +
                        primary->heap_type.to_source_string();
                    if (primary->heap_size != nullptr) {
                        text += ", " + expression_text(
                            primary->heap_size.get());
                    }
                    return text + ")";
                }
                case PrimaryExpression::Kind::QualifiedName:
                    return primary->generic_ref != nullptr
                        ? primary->generic_ref->to_string()
                        : std::string("<qualified-name>");
                case PrimaryExpression::Kind::Construct:
                case PrimaryExpression::Kind::PlacementConstruct: {
                    std::string text = "construct " +
                        primary->construct_type.to_source_string() + "(";
                    for (std::size_t i = 0;
                        i < primary->construct_args.size(); ++i) {
                        if (i != 0) {
                            text += ", ";
                        }
                        text += expression_text(
                            primary->construct_args[i].get());
                    }
                    text += ")";
                    if (primary->kind ==
                            PrimaryExpression::Kind::PlacementConstruct &&
                        primary->placement_target != nullptr) {
                        text += " at " + expression_text(
                            primary->placement_target.get());
                    }
                    return text;
                }
                case PrimaryExpression::Kind::CopyMove: {
                    const char* name = "copy";
                    switch (primary->copy_move_kind) {
                    case PrimaryExpression::CopyMoveKind::Copy:
                        name = "copy";
                        break;
                    case PrimaryExpression::CopyMoveKind::Move:
                        name = "move";
                        break;
                    case PrimaryExpression::CopyMoveKind::DeepCopy:
                        name = "deep_copy";
                        break;
                    case PrimaryExpression::CopyMoveKind::ShallowCopy:
                        name = "shallow_copy";
                        break;
                    }
                    return std::string(name) + "(" +
                        expression_text(primary->paren_expr.get()) + ")";
                }
                case PrimaryExpression::Kind::NamespaceQualified: {
                    std::string text;
                    for (const std::string& part :
                        primary->qualified_path) {
                        if (!text.empty()) {
                            text += "::";
                        }
                        text += part;
                    }
                    return text;
                }
                default:
                    return "<expression>";
                }
            }

            if (auto* unary = dynamic_cast<const UnaryExpression*>(expr)) {
                const char* op = "?";
                switch (unary->op) {
                case UnaryExpression::Operator::Increment:
                    op = "++";
                    break;
                case UnaryExpression::Operator::Decrement:
                    op = "--";
                    break;
                case UnaryExpression::Operator::UnaryMinus:
                    op = "-";
                    break;
                case UnaryExpression::Operator::UnaryPlus:
                    op = "+";
                    break;
                case UnaryExpression::Operator::LogicalNot:
                    op = "!";
                    break;
                case UnaryExpression::Operator::BitwiseNot:
                    op = "~";
                    break;
                case UnaryExpression::Operator::AddressOf:
                    op = "&";
                    break;
                case UnaryExpression::Operator::Dereference:
                    op = "*";
                    break;
                }
                return std::string(op) +
                    expression_text(unary->operand.get());
            }

            if (auto* additive =
                    dynamic_cast<const AdditiveExpression*>(expr)) {
                const char* op =
                    additive->op == AdditiveExpression::Operator::Plus
                    ? "+" : "-";
                return expression_text(additive->left.get()) + " " + op +
                    " " + expression_text(additive->right.get());
            }

            if (auto* multiplicative =
                    dynamic_cast<const MultiplicativeExpression*>(expr)) {
                const char* op = "*";
                switch (multiplicative->op) {
                case MultiplicativeExpression::Operator::Multiply:
                    op = "*";
                    break;
                case MultiplicativeExpression::Operator::Divide:
                    op = "/";
                    break;
                case MultiplicativeExpression::Operator::Remainder:
                    op = "%";
                    break;
                }
                return expression_text(multiplicative->left.get()) +
                    " " + op + " " +
                    expression_text(multiplicative->right.get());
            }

            if (auto* power =
                    dynamic_cast<const PowerExpression*>(expr)) {
                return expression_text(power->left.get()) + " ** " +
                    expression_text(power->right.get());
            }

            if (auto* shift =
                    dynamic_cast<const ShiftExpression*>(expr)) {
                const char* op =
                    shift->op == ShiftExpression::Operator::Left
                    ? "<<" : ">>";
                return expression_text(shift->left.get()) + " " + op +
                    " " + expression_text(shift->right.get());
            }

            if (auto* bitwise =
                    dynamic_cast<const BitwiseExpression*>(expr)) {
                const char* op = "&";
                switch (bitwise->op) {
                case BitwiseExpression::Operator::And:
                    op = "&";
                    break;
                case BitwiseExpression::Operator::Xor:
                    op = "^";
                    break;
                case BitwiseExpression::Operator::Or:
                    op = "|";
                    break;
                }
                return expression_text(bitwise->left.get()) + " " + op +
                    " " + expression_text(bitwise->right.get());
            }

            if (auto* comparison =
                    dynamic_cast<const ComparisonExpression*>(expr)) {
                const char* op = "==";
                switch (comparison->op) {
                case ComparisonExpression::Operator::Greater:
                    op = ">";
                    break;
                case ComparisonExpression::Operator::Less:
                    op = "<";
                    break;
                case ComparisonExpression::Operator::Equal:
                    op = "==";
                    break;
                case ComparisonExpression::Operator::NotEqual:
                    op = "!=";
                    break;
                case ComparisonExpression::Operator::GreaterEqual:
                    op = ">=";
                    break;
                case ComparisonExpression::Operator::LessEqual:
                    op = "<=";
                    break;
                }
                return expression_text(comparison->left.get()) + " " +
                    op + " " + expression_text(comparison->right.get());
            }

            if (auto* conditional =
                    dynamic_cast<const ConditionalExpression*>(expr)) {
                return expression_text(conditional->condition.get()) +
                    " ? " + expression_text(conditional->then_expr.get()) +
                    " : " + expression_text(conditional->else_expr.get());
            }

            if (auto* logical =
                    dynamic_cast<const LogicalAndExpression*>(expr)) {
                return expression_text(logical->left.get()) + " && " +
                    expression_text(logical->right.get());
            }

            if (auto* logical =
                    dynamic_cast<const LogicalOrExpression*>(expr)) {
                return expression_text(logical->left.get()) + " || " +
                    expression_text(logical->right.get());
            }

            if (auto* postfix =
                    dynamic_cast<const PostfixExpression*>(expr)) {
                if (postfix->op ==
                    PostfixExpression::Operator::Subscript) {
                    return expression_text(postfix->base.get()) + "[" +
                        expression_text(
                            postfix->subscript_expr.get()) + "]";
                }
                if (postfix->op ==
                    PostfixExpression::Operator::FunctionCall) {
                    std::string text =
                        expression_text(postfix->base.get()) + "(";
                    for (std::size_t i = 0;
                        i < postfix->arguments.size(); ++i) {
                        if (i != 0) {
                            text += ", ";
                        }
                        text += expression_text(
                            postfix->arguments[i].get());
                    }
                    return text + ")";
                }
                if (postfix->op == PostfixExpression::Operator::Cast) {
                    return (postfix->is_bitcopy
                        ? "bitcopy<" : "cast<") +
                        postfix->cast_type.to_string() + ">(" +
                        expression_text(postfix->base.get()) + ")";
                }
                if (postfix->op == PostfixExpression::Operator::Dot) {
                    return expression_text(postfix->base.get()) + "." +
                        postfix->member_name;
                }
                if (postfix->op == PostfixExpression::Operator::Arrow) {
                    return expression_text(postfix->base.get()) + "->" +
                        postfix->member_name;
                }
                if (postfix->op ==
                    PostfixExpression::Operator::Increment) {
                    return expression_text(postfix->base.get()) + "++";
                }
                if (postfix->op ==
                    PostfixExpression::Operator::Decrement) {
                    return expression_text(postfix->base.get()) + "--";
                }
                if (postfix->op ==
                    PostfixExpression::Operator::PackExpand) {
                    return expression_text(postfix->base.get()) + "...";
                }
                return "<expression>";
            }

            if (auto* assign =
                    dynamic_cast<const AssignmentExpression*>(expr)) {
                const char* op = "=";
                switch (assign->op) {
                case AssignmentExpression::Operator::Assign:
                    op = "=";
                    break;
                case AssignmentExpression::Operator::PlusAssign:
                    op = "+=";
                    break;
                case AssignmentExpression::Operator::MinusAssign:
                    op = "-=";
                    break;
                case AssignmentExpression::Operator::StarAssign:
                    op = "*=";
                    break;
                case AssignmentExpression::Operator::SlashAssign:
                    op = "/=";
                    break;
                case AssignmentExpression::Operator::PercentAssign:
                    op = "%=";
                    break;
                case AssignmentExpression::Operator::AndAssign:
                    op = "&=";
                    break;
                case AssignmentExpression::Operator::OrAssign:
                    op = "|=";
                    break;
                case AssignmentExpression::Operator::XorAssign:
                    op = "^=";
                    break;
                case AssignmentExpression::Operator::ShiftLeftAssign:
                    op = "<<=";
                    break;
                case AssignmentExpression::Operator::ShiftRightAssign:
                    op = ">>=";
                    break;
                }
                return expression_text(assign->left.get()) + " " + op +
                    " " + expression_text(assign->right.get());
            }

            if (auto* property =
                    dynamic_cast<const CompileTimePropertyExpression*>(expr)) {
                std::string text =
                    expression_text(property->receiver.get()) + "." +
                    property->property;
                if (!property->arguments.empty()) {
                    text += "<";
                    for (std::size_t i = 0;
                        i < property->arguments.size(); ++i) {
                        if (i != 0) {
                            text += ", ";
                        }
                        text += expression_text(
                            property->arguments[i].get());
                    }
                    text += ">";
                }
                return text;
            }

        if (auto* reflection =
            dynamic_cast<const ReflectExpression*>(expr)) {
            if (reflection->target_expression != nullptr) {
                return "reflect<" + expression_text(
                    reflection->target_expression.get()) + ">";
            }
            return reflection->has_type_target
                ? "reflect<" +
                    reflection->target_type.to_source_string() + ">"
                : "reflect<?>";
        }

            return "<expression>";
        }

    }

}

#endif
