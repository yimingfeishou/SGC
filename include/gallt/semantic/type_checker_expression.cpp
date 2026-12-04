#include "../semantic/type_checker.hpp"
#include "../semantic/diagnosed_registry.hpp"
#include "type_checker_detail.hpp"
#include "../parser/ast.hpp"
#include "../semantic/constant_folding.hpp"
#include <algorithm>
#include <cctype>
#include <charconv>
#include <system_error>
#include <unordered_set>
#include <functional>

using namespace gallt::AST;

namespace gallt {
    using namespace type_checker_detail;

    AST::Type TypeChecker::check_expression(AST::Expression* expr, bool allow_void) {
        if (expr == nullptr) {
            return AST::Type::make_void();
        }
        {
            auto cached = expression_types_.find(expr);
            if (cached != expression_types_.end() && cached->second.is_error()) {
                return cached->second;
            }
        }
        AST::Type operator_result;
        if (try_user_defined_operator(expr, operator_result)) {
            expression_types_[expr] = operator_result;
            return operator_result;
        }

        AST::Type result;
        if (auto* assign = dynamic_cast<AST::AssignmentExpression*>(expr)) {
            result = check_assignment(assign);
        } else if (auto* cond = dynamic_cast<AST::ConditionalExpression*>(expr)) {
            result = check_conditional(cond);
        } else if (auto* log_or = dynamic_cast<AST::LogicalOrExpression*>(expr)) {
            result = check_logical_or(log_or);
        } else if (auto* log_and = dynamic_cast<AST::LogicalAndExpression*>(expr)) {
            result = check_logical_and(log_and);
        } else if (auto* bit = dynamic_cast<AST::BitwiseExpression*>(expr)) {
            result = check_bitwise(bit);
        } else if (auto* comp = dynamic_cast<AST::ComparisonExpression*>(expr)) {
            result = check_comparison(comp);
        } else if (auto* shift = dynamic_cast<AST::ShiftExpression*>(expr)) {
            result = check_shift(shift);
        } else if (auto* add = dynamic_cast<AST::AdditiveExpression*>(expr)) {
            result = check_additive(add);
        } else if (auto* mul = dynamic_cast<AST::MultiplicativeExpression*>(expr)) {
            result = check_multiplicative(mul);
        } else if (auto* pow = dynamic_cast<AST::PowerExpression*>(expr)) {
            result = check_power(pow);
        } else if (auto* unary = dynamic_cast<AST::UnaryExpression*>(expr)) {
            result = check_unary(unary);
        } else if (auto* post = dynamic_cast<AST::PostfixExpression*>(expr)) {
            result = check_postfix(post);
        } else if (auto* reflection =
            dynamic_cast<AST::ReflectExpression*>(expr)) {
            const std::optional<AST::ReflectTargetKind> target_kind =
                reflection_target_kind(reflection);
            if (target_kind == AST::ReflectTargetKind::Type &&
                reflection->has_type_target) {
                bind_struct_type_identity(reflection->target_type,
                    current_function_ != nullptr
                        ? current_function_->owning_struct
                        : nullptr);
                if (!is_complete_type(reflection->target_type)) {
                    report_error(reflection->location,
                        ErrorCode::ExpressionSyntaxError,
                        "reflect target is not a complete type");
                    result = AST::Type::make_error();
                } else {
                    result = AST::Type::make_reflect();
                }
            } else if (target_kind !=
                    AST::ReflectTargetKind::Expression ||
                reflection->target_expression == nullptr) {
                report_error(reflection->location,
                    ErrorCode::ExpressionSyntaxError,
                    "reflect expression target is missing");
                result = AST::Type::make_error();
            } else {
                const AST::Type target_type =
                    check_expression(reflection->target_expression.get());
                result = target_type.is_error()
                    ? AST::Type::make_error()
                    : AST::Type::make_reflect();
            }
        } else if (auto* prim = dynamic_cast<AST::PrimaryExpression*>(expr)) {
            result = check_primary(prim);
        } else {
            report_error(expr->location, ErrorCode::ExpressionSyntaxError,
                "unknown expression type");
            result = AST::Type::make_error();
        }

        expression_types_[expr] = result;
        (void)allow_void;
        return result;
    }

    AST::Type TypeChecker::check_assignment(AST::AssignmentExpression* expr) {
        if (!expr->left->is_lvalue()) {
            report_error(expr->left->location, ErrorCode::ExpressionSyntaxError,
                "left-hand side of assignment must be an lvalue");
        }

        AST::Type left_type = check_expression(expr->left.get());
        if (left_type.is_const) {
            report_error_template(expr->left->location, ErrorCode::ConstModification,
                { expression_display_name(expr->left.get()) });
        }

        const AST::Type* saved_expected = expected_type_;
        expected_type_ = &left_type;
        AST::Type right_type = check_expression(expr->right.get());
        expected_type_ = saved_expected;

        if (left_type.is_error() || right_type.is_error()) {
            return AST::Type::make_error();
        }
        if (left_type.kind == TypeKind::Reflect ||
            right_type.kind == TypeKind::Reflect) {
            report_error(expr->location,
                ErrorCode::ReflectRuntimeContext,
                "reflect value cannot be used in a runtime context");
            return AST::Type::make_error();
        }

        if (expr->op == AST::AssignmentExpression::Operator::Assign &&
            left_type.kind == TypeKind::Struct && right_type.kind == TypeKind::Struct &&
            left_type.struct_name == right_type.struct_name) {
            if (is_move_source(expr->right.get())) {
                if (!type_is_move_assignable(left_type)) {
                    report_error_template(expr->location,
                        move_violation_code(left_type, true),
                        { left_type.struct_name });
                }
            } else if (!type_is_copy_assignable(left_type)) {
                report_error_template(expr->location,
                    copy_violation_code(left_type, true),
                    { left_type.struct_name });
            }
        }

        if (left_type.kind == TypeKind::Array) {
            report_error(expr->location, ErrorCode::ArrayOperatorNotSupported,
                "array type does not support assignment");
            return AST::Type::make_error();
        }

        const bool const_address_assignment =
            left_type.kind == TypeKind::Pointer &&
            right_type.kind == TypeKind::Pointer &&
            left_type.pointee_type && right_type.pointee_type &&
            !const_qualification_ok(*right_type.pointee_type,
                *left_type.pointee_type) &&
            is_address_of_const_identifier(expr->right.get());

        if (const_address_assignment) {
            report_error(expr->location, ErrorCode::ConstModification,
                "cannot remove const qualification from an address-of expression");
        }

        if (!const_address_assignment &&
            left_type.kind == TypeKind::Pointer && right_type.kind == TypeKind::Pointer &&
            left_type.pointee_type && right_type.pointee_type &&
            left_type.pointee_type->kind != TypeKind::Void &&
            right_type.pointee_type->kind != TypeKind::Void &&
            !(types_equal_modulo_const(*left_type.pointee_type,
                *right_type.pointee_type) &&
                const_qualification_ok(*right_type.pointee_type,
                    *left_type.pointee_type))) {
            report_error(expr->location, ErrorCode::PointerTypeMismatch,
                "cannot assign pointer type '" + right_type.to_string() +
                "' to '" + left_type.to_string() + "'");
            return AST::Type::make_error();
        }

        if (left_type.kind == TypeKind::Function &&
            right_type.kind == TypeKind::Function) {
            if (!function_signatures_match(left_type, right_type)) {
                if (left_type.is_variadic || right_type.is_variadic) {
                    report_error_template(expr->location,
                        ErrorCode::VariadicFunctionPointerSignatureMismatch,
                        { left_type.to_string(), right_type.to_string() });
                    return AST::Type::make_error();
                }
                report_error(expr->location, ErrorCode::FuncPtrTypeMismatch,
                    "function pointer type mismatch: expected '" +
                    left_type.to_string() + "', got '" + right_type.to_string() + "'");
                return AST::Type::make_error();
            }
        }

        bool ok = false;
        bool operator_mismatch_reported = false;
        if (expr->op == AST::AssignmentExpression::Operator::Assign) {
            ok = can_implicit_convert(right_type, left_type);
            if (!ok && left_type.kind == TypeKind::Function &&
                left_type.function_pointer &&
                is_null_literal_expr(expr->right.get())) {
                ok = true;
            }
            if (!ok && left_type.kind == TypeKind::File) {
                if (auto* prim = dynamic_cast<AST::PrimaryExpression*>(expr->right.get())) {
                    if (prim->kind == AST::PrimaryExpression::Kind::Null) { ok = true; }
                }
            }
        } else if (expr->op == AST::AssignmentExpression::Operator::PlusAssign ||
            expr->op == AST::AssignmentExpression::Operator::MinusAssign ||
            expr->op == AST::AssignmentExpression::Operator::StarAssign ||
            expr->op == AST::AssignmentExpression::Operator::SlashAssign) {
            const char* compound_text = "+=";
            switch (expr->op) {
            case AST::AssignmentExpression::Operator::PlusAssign:
                compound_text = "+="; break;
            case AST::AssignmentExpression::Operator::MinusAssign:
                compound_text = "-="; break;
            case AST::AssignmentExpression::Operator::StarAssign:
                compound_text = "*="; break;
            case AST::AssignmentExpression::Operator::SlashAssign:
                compound_text = "/="; break;
            default:
                break;
            }
            if (is_numeric_type(left_type) && is_numeric_type(right_type)) {
                ok = can_implicit_convert(right_type, left_type);
            } else if ((expr->op == AST::AssignmentExpression::Operator::PlusAssign ||
                    expr->op == AST::AssignmentExpression::Operator::MinusAssign) &&
                left_type.kind == TypeKind::Pointer &&
                right_type.is_integer()) {
                ok = true;
            } else {
                const bool pointer_compound =
                    expr->op == AST::AssignmentExpression::Operator::PlusAssign ||
                    expr->op == AST::AssignmentExpression::Operator::MinusAssign;
                report_error(expr->location, ErrorCode::BinaryOperatorTypeMismatch,
                    "operator '" + std::string(compound_text) +
                    "' requires arithmetic types" +
                    (pointer_compound ? " or pointer and integer" : "") +
                    ", got '" +
                    left_type.to_string() + "' and '" + right_type.to_string() + "'");
                operator_mismatch_reported = true;
            }
        } else if (expr->op == AST::AssignmentExpression::Operator::AndAssign ||
            expr->op == AST::AssignmentExpression::Operator::OrAssign ||
            expr->op == AST::AssignmentExpression::Operator::XorAssign ||
            expr->op == AST::AssignmentExpression::Operator::PercentAssign ||
            expr->op == AST::AssignmentExpression::Operator::ShiftLeftAssign ||
            expr->op == AST::AssignmentExpression::Operator::ShiftRightAssign) {
            const char* compound_text = "&=";
            switch (expr->op) {
            case AST::AssignmentExpression::Operator::AndAssign: compound_text = "&="; break;
            case AST::AssignmentExpression::Operator::OrAssign: compound_text = "|="; break;
            case AST::AssignmentExpression::Operator::XorAssign: compound_text = "^="; break;
            case AST::AssignmentExpression::Operator::PercentAssign: compound_text = "%="; break;
            case AST::AssignmentExpression::Operator::ShiftLeftAssign: compound_text = "<<="; break;
            case AST::AssignmentExpression::Operator::ShiftRightAssign: compound_text = ">>="; break;
            default: break;
            }
            if (left_type.is_integer() && right_type.is_integer()) {
                ok = can_implicit_convert(right_type, left_type);
            } else {
                report_error(expr->location, ErrorCode::BinaryOperatorTypeMismatch,
                    "operator '" + std::string(compound_text) +
                    "' requires integer types, got '" + left_type.to_string() +
                    "' and '" + right_type.to_string() + "'");
                operator_mismatch_reported = true;
            }
        }

        if (!ok && !const_address_assignment) {
            if (!operator_mismatch_reported) {
                report_error(expr->location, ErrorCode::AssignmentTypeMismatch,
                    "cannot assign type '" + right_type.to_string() +
                    "' to type '" + left_type.to_string() + "'");
            }
            return AST::Type::make_error();
        }

        return left_type;
    }

    AST::Type TypeChecker::check_logical_or(AST::LogicalOrExpression* expr) {
        AST::Type left = check_expression(expr->left.get());
        AST::Type right = check_expression(expr->right.get());
        if (left.is_error() || right.is_error()) {
            return AST::Type::make_error();
        }
        bool reported = false;
        if (!is_bool_type(left) && !left.is_integer()) {
            report_error(expr->left->location, ErrorCode::BinaryOperatorTypeMismatch,
                "left operand of '||' must be boolean or integer, got '" + left.to_string() + "'");
            reported = true;
        }

        if (!is_bool_type(right) && !right.is_integer()) {
            report_error(expr->right->location, ErrorCode::BinaryOperatorTypeMismatch,
                "right operand of '||' must be boolean or integer, got '" + right.to_string() + "'");
            reported = true;
        }
        return reported ? AST::Type::make_error() : AST::Type::make_bool();
    }

    AST::Type TypeChecker::check_conditional(AST::ConditionalExpression* expr) {
        AST::Type condition = decay_array_type(check_expression(expr->condition.get()));
        if (!condition.is_error() && !is_bool_type(condition) && !condition.is_integer()) {
            report_error(expr->condition->location, ErrorCode::ConditionNotBoolean,
                "condition of '?:' must be boolean or integer, got '" +
                condition.to_string() + "'");
        }

        const AST::Type* saved_expected = expected_type_;
        expected_type_ = nullptr;
        AST::Type left = decay_array_type(check_expression(expr->then_expr.get()));
        AST::Type right = decay_array_type(check_expression(expr->else_expr.get()));
        expected_type_ = saved_expected;

        if (condition.is_error() || left.is_error() || right.is_error()) {
            return AST::Type::make_error();
        }

        if (left.kind == TypeKind::Void || right.kind == TypeKind::Void) {
            report_error(expr->location, ErrorCode::BinaryOperatorTypeMismatch,
                "operator '?:' requires value operands, got '" + left.to_string() +
                "' and '" + right.to_string() + "'");
            return AST::Type::make_error();
        }

        if (left == right) {
            return left;
        }

        if (is_numeric_type(left) && is_numeric_type(right)) {
            return usual_arithmetic_conversion(left, right);
        }

        if (left.kind == TypeKind::Pointer && is_null_literal_expr(expr->else_expr.get())) {
            return left;
        }

        if (right.kind == TypeKind::Pointer && is_null_literal_expr(expr->then_expr.get())) {
            return right;
        }

        if (left.kind == TypeKind::Function && is_null_literal_expr(expr->else_expr.get())) {
            return left;
        }

        if (right.kind == TypeKind::Function && is_null_literal_expr(expr->then_expr.get())) {
            return right;
        }

        if (left.kind == TypeKind::File && is_null_literal_expr(expr->else_expr.get())) {
            return left;
        }

        if (right.kind == TypeKind::File && is_null_literal_expr(expr->then_expr.get())) {
            return right;
        }

        if (left.kind == TypeKind::Pointer && right.kind == TypeKind::Pointer &&
            left.pointee_type != nullptr && right.pointee_type != nullptr &&
            (left.pointee_type->kind == TypeKind::Void ||
                right.pointee_type->kind == TypeKind::Void)) {
            return left.pointee_type->kind == TypeKind::Void ? left : right;
        }

        if (left.kind == TypeKind::Function && right.kind == TypeKind::Function &&
            function_signatures_match(left, right)) {
            return left;
        }

        report_error(expr->location, ErrorCode::BinaryOperatorTypeMismatch,
            "operator '?:' operands must have a common type, got '" +
            left.to_string() + "' and '" + right.to_string() + "'");
        return AST::Type::make_error();
    }

    AST::Type TypeChecker::check_bitwise(AST::BitwiseExpression* expr) {
        AST::Type left = decay_array_type(check_expression(expr->left.get()));
        AST::Type right = decay_array_type(check_expression(expr->right.get()));
        if (left.is_error() || right.is_error()) {
            return AST::Type::make_error();
        }
        const char* op_text = "&";
        switch (expr->op) {
        case AST::BitwiseExpression::Operator::And: op_text = "&"; break;
        case AST::BitwiseExpression::Operator::Xor: op_text = "^"; break;
        case AST::BitwiseExpression::Operator::Or: op_text = "|"; break;
        }

        if (left.kind == TypeKind::Array || right.kind == TypeKind::Array) {
            report_error(expr->location, ErrorCode::ArrayOperatorNotSupported,
                "array type does not support operator '" + std::string(op_text) + "'");
            return AST::Type::make_error();
        }

        if (left.is_integer() && right.is_integer()) {
            return usual_arithmetic_conversion(left, right);
        }
        report_error(expr->location, ErrorCode::BinaryOperatorTypeMismatch,
            "operator '" + std::string(op_text) + "' requires integer types, got '" +
            left.to_string() + "' and '" + right.to_string() + "'");
        return AST::Type::make_error();
    }

    AST::Type TypeChecker::check_shift(AST::ShiftExpression* expr) {
        AST::Type left = decay_array_type(check_expression(expr->left.get()));
        AST::Type right = decay_array_type(check_expression(expr->right.get()));
        if (left.is_error() || right.is_error()) {
            return AST::Type::make_error();
        }
        const char* op_text =
            expr->op == AST::ShiftExpression::Operator::Left ? "<<" : ">>";

        if (left.kind == TypeKind::Array || right.kind == TypeKind::Array) {
            report_error(expr->location, ErrorCode::ArrayOperatorNotSupported,
                "array type does not support operator '" + std::string(op_text) + "'");
            return AST::Type::make_error();
        }

        if (left.is_integer() && right.is_integer()) {
            return usual_arithmetic_conversion(left, right);
        }
        report_error(expr->location, ErrorCode::BinaryOperatorTypeMismatch,
            "operator '" + std::string(op_text) + "' requires integer types, got '" +
            left.to_string() + "' and '" + right.to_string() + "'");
        return AST::Type::make_error();
    }

    AST::Type TypeChecker::check_logical_and(AST::LogicalAndExpression* expr) {
        AST::Type left = check_expression(expr->left.get());
        AST::Type right = check_expression(expr->right.get());
        if (left.is_error() || right.is_error()) {
            return AST::Type::make_error();
        }
        bool reported = false;
        if (!is_bool_type(left) && !left.is_integer()) {
            report_error(expr->left->location, ErrorCode::BinaryOperatorTypeMismatch,
                "left operand of '&&' must be boolean or integer, got '" + left.to_string() + "'");
            reported = true;
        }

        if (!is_bool_type(right) && !right.is_integer()) {
            report_error(expr->right->location, ErrorCode::BinaryOperatorTypeMismatch,
                "right operand of '&&' must be boolean or integer, got '" + right.to_string() + "'");
            reported = true;
        }
        return reported ? AST::Type::make_error() : AST::Type::make_bool();
    }

    AST::Type TypeChecker::check_comparison(AST::ComparisonExpression* expr) {
        AST::Type left = decay_array_type(check_expression(expr->left.get()));
        AST::Type right = decay_array_type(check_expression(expr->right.get()));
        if (left.is_error() || right.is_error()) {
            return AST::Type::make_error();
        }
        bool ok = false;
        bool reported = false;

        if (is_numeric_type(left) && is_numeric_type(right)) {
            ok = true;
        } else if (left.kind == TypeKind::Pointer && right.kind == TypeKind::Pointer) {
            if (left.pointee_type && right.pointee_type) {
                if (left.pointee_type->kind == TypeKind::Void || right.pointee_type->kind == TypeKind::Void) {
                    ok = true;
                } else if (*left.pointee_type == *right.pointee_type) {
                    ok = true;
                }
            }
        } else if (left.kind == TypeKind::Pointer && right.is_integer()) {
            if (is_null_literal_expr(expr->right.get())) {
                ok = true;
            } else {
                report_error(expr->location, ErrorCode::PointerArithmeticInvalid,
                    "pointer and integer cannot be compared; got '" + left.to_string() +
                    "' and '" + right.to_string() + "'");
                reported = true;
            }
        } else if (left.is_integer() && right.kind == TypeKind::Pointer) {
            if (is_null_literal_expr(expr->left.get())) {
                ok = true;
            } else {
                report_error(expr->location, ErrorCode::PointerArithmeticInvalid,
                    "pointer and integer cannot be compared; got '" + left.to_string() +
                    "' and '" + right.to_string() + "'");
                reported = true;
            }
        } else if (left.kind == TypeKind::Pointer && is_null_literal_expr(expr->right.get())) {
            ok = true;
        } else if (right.kind == TypeKind::Pointer && is_null_literal_expr(expr->left.get())) {
            ok = true;
        } else if (left.kind == TypeKind::File && right.kind == TypeKind::File) {
            ok = true;
        } else if ((left.kind == TypeKind::File || is_file_pointer_type(left)) &&
            is_null_literal_expr(expr->right.get())) {
            ok = true;
        } else if ((right.kind == TypeKind::File || is_file_pointer_type(right)) &&
            is_null_literal_expr(expr->left.get())) {
            ok = true;
        } else if (left.kind == TypeKind::Function || right.kind == TypeKind::Function) {
            bool is_equal_op = (expr->op == AST::ComparisonExpression::Operator::Equal ||
                expr->op == AST::ComparisonExpression::Operator::NotEqual);
            const AST::Type& fn_side = (left.kind == TypeKind::Function) ? left : right;
            const AST::Type& other_side = (left.kind == TypeKind::Function) ? right : left;
            bool other_is_null = is_null_literal_expr(left.kind == TypeKind::Function
                ? expr->right.get() : expr->left.get());
            if (!is_equal_op) {
                report_error(expr->location, ErrorCode::BinaryOperatorTypeMismatch,
                    "relational comparison is not allowed for operands of type '" +
                    left.to_string() + "' and '" + right.to_string() + "'");
                reported = true;
            } else if (other_is_null) {
                ok = true;
            } else if (other_side.kind == TypeKind::Function) {
                bool same_signature = fn_side.parameter_types.size() ==
                    other_side.parameter_types.size();
                if (same_signature) {
                    for (std::size_t i = 0; i < fn_side.parameter_types.size(); ++i) {
                        if (!(fn_side.parameter_types[i] == other_side.parameter_types[i])) {
                            same_signature = false;
                            break;
                        }
                    }
                }
                if (same_signature) {
                    same_signature = fn_side.return_type && other_side.return_type &&
                        (*fn_side.return_type == *other_side.return_type);
                }
                if (same_signature) {
                    ok = true;
                } else {
                    report_error(expr->location, ErrorCode::FuncPtrTypeMismatch,
                        "function pointer signature mismatch in comparison");
                    reported = true;
                }
            } else {
                report_error(expr->location, ErrorCode::BinaryOperatorTypeMismatch,
                    "comparison operands must be compatible function pointers, got '" +
                    left.to_string() + "' and '" + right.to_string() + "'");
                reported = true;
            }
        }

        if (!ok) {
            if (!reported) {
                report_error(expr->location, ErrorCode::BinaryOperatorTypeMismatch,
                    "comparison operands must be arithmetic types or compatible pointers, got '" +
                    left.to_string() + "' and '" + right.to_string() + "'");
            }
            return AST::Type::make_error();
        }
        return AST::Type::make_bool();
    }

    AST::Type TypeChecker::check_additive(AST::AdditiveExpression* expr) {
        AST::Type left = decay_array_type(check_expression(expr->left.get()));
        AST::Type right = decay_array_type(check_expression(expr->right.get()));

        if (left.is_error() || right.is_error()) {
            return AST::Type::make_error();
        }

        if (expr->op == AST::AdditiveExpression::Operator::Plus) {
            if (left.kind == TypeKind::String || right.kind == TypeKind::String) {
                if (left.kind == TypeKind::String && right.kind == TypeKind::String) {
                    return AST::Type::make_string();
                }
                if (is_numeric_type(left) && is_numeric_type(right)) {
                } else {
                    report_error(expr->location, ErrorCode::BinaryOperatorTypeMismatch,
                        "operator '+' cannot mix string and numeric operands, got '" +
                        left.to_string() + "' and '" + right.to_string() + "'");
                    return AST::Type::make_error();
                }
            }
            if (left.kind == TypeKind::Pointer && right.is_integer()) {
                return left;
            } else if (left.is_integer() && right.kind == TypeKind::Pointer) {
                return right;
            } else if (is_numeric_type(left) && is_numeric_type(right)) {
                return usual_arithmetic_conversion(left, right);
            } else {
                report_error(expr->location, ErrorCode::BinaryOperatorTypeMismatch,
                    "operator '+' requires arithmetic types or pointer and integer, got '" +
                    left.to_string() + "' and '" + right.to_string() + "'");
                return AST::Type::make_error();
            }
        } else {
            if (left.kind == TypeKind::Pointer && right.is_integer()) {
                return left;
            } else if (left.kind == TypeKind::Pointer && right.kind == TypeKind::Pointer) {
                if (left.pointee_type && right.pointee_type &&
                    (*left.pointee_type == *right.pointee_type ||
                        left.pointee_type->kind == TypeKind::Void ||
                        right.pointee_type->kind == TypeKind::Void)) {
                    return AST::Type::make_int();
                } else {
                    report_error(expr->location, ErrorCode::BinaryOperatorTypeMismatch,
                        "pointer subtraction requires compatible pointer types");
                    return AST::Type::make_error();
                }
            } else if (is_numeric_type(left) && is_numeric_type(right)) {
                return usual_arithmetic_conversion(left, right);
            } else {
                report_error(expr->location, ErrorCode::BinaryOperatorTypeMismatch,
                    "operator '-' requires arithmetic types or pointer and integer, got '" +
                    left.to_string() + "' and '" + right.to_string() + "'");
                return AST::Type::make_error();
            }
        }
    }

    AST::Type TypeChecker::check_multiplicative(AST::MultiplicativeExpression* expr) {
        AST::Type left = check_expression(expr->left.get());
        AST::Type right = check_expression(expr->right.get());
        if (left.is_error() || right.is_error()) {
            return AST::Type::make_error();
        }
        if (left.kind == TypeKind::Array || right.kind == TypeKind::Array) {
            report_error(expr->location, ErrorCode::ArrayOperatorNotSupported,
                "array type does not support operator '" +
                std::string(expr->op == AST::MultiplicativeExpression::Operator::Multiply ? "*" :
                    (expr->op == AST::MultiplicativeExpression::Operator::Divide ? "/" : "%")) +
                "'");
            return AST::Type::make_error();
        }

        if (expr->op == AST::MultiplicativeExpression::Operator::Remainder) {
            if (left.is_integer() && right.is_integer()) {
                return usual_arithmetic_conversion(left, right);
            }
            report_error(expr->location, ErrorCode::BinaryOperatorTypeMismatch,
                "operator '%' requires integer types, got '" +
                left.to_string() + "' and '" + right.to_string() + "'");
            return AST::Type::make_error();
        }

        if (is_numeric_type(left) && is_numeric_type(right)) {
            return usual_arithmetic_conversion(left, right);
        } else {
            report_error(expr->location, ErrorCode::BinaryOperatorTypeMismatch,
                "operator '" + std::string(expr->op == AST::MultiplicativeExpression::Operator::Multiply ? "*" : "/") +
                "' requires arithmetic types, got '" +
                left.to_string() + "' and '" + right.to_string() + "'");
            return AST::Type::make_error();
        }
    }

    AST::Type TypeChecker::check_power(AST::PowerExpression* expr) {
        AST::Type left = check_expression(expr->left.get());
        AST::Type right = check_expression(expr->right.get());
        if (left.is_error() || right.is_error()) {
            return AST::Type::make_error();
        }
        if (left.kind == TypeKind::Array || right.kind == TypeKind::Array) {
            report_error(expr->location, ErrorCode::ArrayOperatorNotSupported,
                "array type does not support operator '**'");
            return AST::Type::make_error();
        }

        if (is_numeric_type(left) && is_numeric_type(right)) {
            return usual_arithmetic_conversion(left, right);
        } else {
            report_error(expr->location, ErrorCode::BinaryOperatorTypeMismatch,
                "operator '**' requires arithmetic types, got '" +
                left.to_string() + "' and '" + right.to_string() + "'");
            return AST::Type::make_error();
        }
    }

    AST::Type TypeChecker::check_unary(AST::UnaryExpression* expr) {
        if (expr->op == AST::UnaryExpression::Operator::AddressOf) {
            std::function<void(AST::Expression*)> mark_address_taken =
                [&](AST::Expression* candidate) {
                if (candidate == nullptr) { return; }
                while (auto* parens =
                    dynamic_cast<AST::PrimaryExpression*>(candidate)) {
                    if (parens->kind != AST::PrimaryExpression::Kind::Parens ||
                        parens->paren_expr == nullptr) {
                        break;
                    }
                    candidate = parens->paren_expr.get();
                }

                auto* primary = dynamic_cast<AST::PrimaryExpression*>(candidate);
                if (primary != nullptr &&
                    primary->kind == AST::PrimaryExpression::Kind::Identifier) {
                    Symbol* symbol = sym_table_.lookup(primary->identifier);
                    if (symbol != nullptr &&
                        symbol->kind == SymbolKind::Variable &&
                        symbol->variable_node != nullptr) {
                        const bool object_is_const = symbol->type.is_const ||
                            (symbol->type.kind == TypeKind::Array &&
                                symbol->type.element_type &&
                                symbol->type.element_type->is_const);
                        if (object_is_const) {
                            symbol->variable_node->address_taken = true;
                        }
                    }
                    return;
                }

                auto* postfix = dynamic_cast<AST::PostfixExpression*>(candidate);
                if (postfix != nullptr &&
                    (postfix->op == AST::PostfixExpression::Operator::Subscript ||
                        postfix->op == AST::PostfixExpression::Operator::Dot ||
                        postfix->op == AST::PostfixExpression::Operator::Arrow)) {
                    mark_address_taken(postfix->base.get());
                }
            };
            mark_address_taken(expr->operand.get());

            AST::Expression* address_target = expr->operand.get();
            while (true) {
                auto* parens = dynamic_cast<AST::PrimaryExpression*>(address_target);
                if (parens == nullptr ||
                    parens->kind != AST::PrimaryExpression::Kind::Parens ||
                    parens->paren_expr == nullptr) {
                    break;
                }
                address_target = parens->paren_expr.get();
            }
            if (auto* prim = dynamic_cast<AST::PrimaryExpression*>(address_target)) {
                if (prim->kind == AST::PrimaryExpression::Kind::Identifier) {
                    std::vector<Symbol>* set = sym_table_.lookup_overloads(prim->identifier);
                    if (set != nullptr && !set->empty()) {
                        const std::size_t resolution_errors_before = diag_.error_count();
                        Symbol* chosen = nullptr;
                        if (set->size() == 1) {
                            chosen = &(*set)[0];
                        } else if (expected_type_ != nullptr) {
                            chosen = select_overload_by_target_type(*set, *expected_type_,
                                prim->identifier, expr->location);
                        } else {
                            report_error_template(expr->location,
                                ErrorCode::OverloadAmbiguous,
                                { prim->identifier });
                        }
                        if (chosen == nullptr) {
                            if (diag_.error_count() == resolution_errors_before) {
                                report_error(expr->location, ErrorCode::FuncPtrTypeMismatch,
                                    "no overload of '" + prim->identifier +
                                    "' matches the target type '" +
                                    (expected_type_ != nullptr
                                        ? expected_type_->to_string() : std::string("?")) +
                                    "'");
                            }

                            return AST::Type::make_error();
                        }
                        record_function_resolution(prim, *chosen);
                        note_builtin_reference(*chosen);
                        AST::Type function =
                            function_type_of(*chosen);
                        function.function_pointer = true;
                        return function;
                    }
                }
            }
        }

        AST::Type operand = check_expression(expr->operand.get());
        if (operand.is_error()) {
            return AST::Type::make_error();
        }
        switch (expr->op) {
        case AST::UnaryExpression::Operator::Increment:
        case AST::UnaryExpression::Operator::Decrement: {
            bool reported = false;
            if (!expr->operand->is_lvalue()) {
                report_error(expr->operand->location, ErrorCode::ExpressionSyntaxError,
                    "operand of increment/decrement must be an lvalue");
                reported = true;
            }
            if (operand.is_const) {
                report_error_template(expr->operand->location,
                    ErrorCode::ConstModification,
                    { expression_display_name(expr->operand.get()) });
                reported = true;
            }
            if (!is_numeric_type(operand) && operand.kind != TypeKind::Pointer) {
                report_error(expr->location, ErrorCode::UnaryOperatorTypeMismatch,
                    "increment/decrement requires arithmetic or pointer type, got '" +
                    operand.to_string() + "'");
                reported = true;
            }
            return reported ? AST::Type::make_error() : operand;
        }
        case AST::UnaryExpression::Operator::LogicalNot:
            if (!is_bool_type(operand) && !operand.is_integer()) {
                report_error(expr->location, ErrorCode::UnaryOperatorTypeMismatch,
                    "operator '!' requires boolean or integer type, got '" +
                    operand.to_string() + "'");
                return AST::Type::make_error();
            }
            return AST::Type::make_bool();
        case AST::UnaryExpression::Operator::BitwiseNot:
            if (operand.kind == TypeKind::Array) {
                report_error(expr->location, ErrorCode::ArrayOperatorNotSupported,
                    "array type does not support operator '~'");
                return AST::Type::make_error();
            }
            if (!operand.is_integer()) {
                report_error(expr->location, ErrorCode::UnaryOperatorTypeMismatch,
                    "operator '~' requires integer type, got '" +
                    operand.to_string() + "'");
                return AST::Type::make_error();
            }
            return operand;
        case AST::UnaryExpression::Operator::UnaryPlus:
        case AST::UnaryExpression::Operator::UnaryMinus: {
            const char* op_text =
                (expr->op == AST::UnaryExpression::Operator::UnaryMinus) ? "-" : "+";
            if (!is_numeric_type(operand)) {
                report_error(expr->location, ErrorCode::UnaryOperatorTypeMismatch,
                    std::string("unary operator '") + op_text +
                    "' requires arithmetic type, got '" + operand.to_string() + "'");
                return AST::Type::make_error();
            }
            return operand;
        }
        case AST::UnaryExpression::Operator::AddressOf:
            if (operand.kind == TypeKind::Function) {
                operand.function_pointer = true;
                return operand;
            }
            if (!expr->operand->is_lvalue()) {
                report_error(expr->operand->location, ErrorCode::AddressOfNonLValue,
                    "address-of operator requires an lvalue");
            }
            return AST::Type::make_pointer(std::make_shared<AST::Type>(operand));
        case AST::UnaryExpression::Operator::Dereference:
            if (operand.kind != TypeKind::Pointer) {
                report_error(expr->location, ErrorCode::DerefNonPointer,
                    "dereference operator requires pointer type, got '" +
                    operand.to_string() + "'");
                return AST::Type::make_error();
            }
            if (operand.pointee_type) {
                if (operand.pointee_type->kind == TypeKind::Void) {
                    report_error(expr->location, ErrorCode::DerefNonPointer,
                        "dereference operator cannot be applied to 'void*'");
                    return AST::Type::make_error();
                }
                return *operand.pointee_type;
            } else {
                report_error(expr->location, ErrorCode::ExpressionSyntaxError,
                    "pointer has no pointee type");
                return AST::Type::make_error();
            }
        default:
            report_error(expr->location, ErrorCode::ExpressionSyntaxError,
                "unknown unary operator");
            return AST::Type::make_error();
        }
    }

    AST::Type TypeChecker::check_postfix(AST::PostfixExpression* expr) {
        {
            auto resolved = resolved_overload_calls_.find(expr);

            if (resolved != resolved_overload_calls_.end()) {
                auto cached = expression_types_.find(expr);

                if (cached != expression_types_.end()) {
                    return cached->second;
                }
            }
        }

        bool reflection_handled = false;
        AST::Type reflection_type =
            check_reflection_postfix(expr, reflection_handled);
        if (reflection_handled) {
            return reflection_type;
        }

        if (auto* bitcopy =
            dynamic_cast<AST::PostfixExpression*>(expr->base.get())) {
            if (bitcopy->op == AST::PostfixExpression::Operator::Cast &&
                bitcopy->is_bitcopy) {
                if (expr->op == AST::PostfixExpression::Operator::Subscript &&
                    bitcopy->cast_type.kind == TypeKind::Array) {
                    report_error(expr->location, ErrorCode::InvalidTypeCast,
                        "an array bitcopy result cannot be subscripted directly");
                    return AST::Type::make_error();
                }
                if (expr->op == AST::PostfixExpression::Operator::FunctionCall &&
                    bitcopy->cast_type.kind == TypeKind::Function) {
                    report_error(expr->location, ErrorCode::InvalidTypeCast,
                        "a function bitcopy result cannot be called directly");
                    return AST::Type::make_error();
                }
            }
        }

        if (expr->op == AST::PostfixExpression::Operator::Dot ||
            expr->op == AST::PostfixExpression::Operator::Arrow) {
            if (auto* prim = dynamic_cast<AST::PrimaryExpression*>(expr->base.get())) {
                if (prim->kind == AST::PrimaryExpression::Kind::Identifier) {
                    const Symbol* base_symbol = sym_table_.lookup(prim->identifier);
                    if (base_symbol != nullptr && base_symbol->kind == SymbolKind::Struct) {
                        report_error_template(expr->location,
                            ErrorCode::UndefinedIdentifier, { prim->identifier });
                        return AST::Type::make_error();
                    }
                }
            }
        }

        if (expr->op == AST::PostfixExpression::Operator::Subscript ||
            expr->op == AST::PostfixExpression::Operator::Dot) {
            std::string base_name;
            if (pack_base_identifier(expr->base.get(), base_name)) {
                const VariadicPack* pack = find_variadic_pack(base_name);
                if (pack != nullptr) {
                    if (expr->op == AST::PostfixExpression::Operator::Subscript) {
                        return check_pack_subscript(expr, *pack);
                    }
                    if (expr->member_name == "get") {
                        report_error_template(expr->location,
                            ErrorCode::ParameterPackPropertyNotApplicable,
                            { expr->member_name });
                        return AST::Type::make_error();
                    }
                    return check_pack_property(expr, *pack);
                }
            }
        }

        if (expr->op == AST::PostfixExpression::Operator::FunctionCall) {
            if (auto* member = dynamic_cast<AST::PostfixExpression*>(expr->base.get())) {
                if (member->op == AST::PostfixExpression::Operator::Dot &&
                    member->member_name == "get") {
                    std::string base_name;
                    if (pack_base_identifier(member->base.get(), base_name)) {
                        const VariadicPack* pack = find_variadic_pack(base_name);
                        if (pack != nullptr) {
                            return check_pack_get(expr, *pack);
                        }
                    }
                }
            }
        }

        if (expr->op == AST::PostfixExpression::Operator::PackExpand) {
            report_error(expr->location, ErrorCode::PackExpansionNotAllowedHere,
                "a pack expansion may only appear in an argument list or an initializer list");
            return AST::Type::make_error();
        }

        if (expr->op == AST::PostfixExpression::Operator::FunctionCall) {
            if (auto* prim = dynamic_cast<AST::PrimaryExpression*>(expr->base.get())) {
                if (prim->kind == AST::PrimaryExpression::Kind::Identifier) {
                    const std::string& callee_name = prim->identifier;
                    const bool declared =
                        sym_table_.lookup_overloads(callee_name) != nullptr ||
                        sym_table_.lookup(callee_name) != nullptr;
                    if (!declared) {
                        if (!is_source_identifier_text(callee_name)) {
                            for (auto& arg : expr->arguments) {
                                check_expression(arg.get());
                            }

                            return AST::Type::make_error();
                        }

                        report_error_template(expr->location,
                            ErrorCode::UndefinedFunction, { callee_name });
                        for (auto& arg : expr->arguments) {
                            check_expression(arg.get());
                        }
                        return AST::Type::make_error();
                    }
                }
            }
        }

        AST::Type base_type = check_expression(expr->base.get());

        if (base_type.is_error()) {
            if (expr->subscript_expr) {
                check_expression(expr->subscript_expr.get());
            }
            for (auto& arg : expr->arguments) {
                check_expression(arg.get());
            }
            return AST::Type::make_error();
        }

        if (expr->op == AST::PostfixExpression::Operator::Subscript ||
            expr->op == AST::PostfixExpression::Operator::Arrow ||
            expr->op == AST::PostfixExpression::Operator::Increment ||
            expr->op == AST::PostfixExpression::Operator::Decrement) {
            AST::Type operator_type;
            if (try_user_defined_operator(expr, operator_type)) {
                return operator_type;
            }
        }

        switch (expr->op) {
        case AST::PostfixExpression::Operator::Subscript: {
            if (base_type.kind != TypeKind::Array && base_type.kind != TypeKind::Pointer) {
                report_error(expr->location, ErrorCode::ExpressionSyntaxError,
                    "subscript operator requires array or pointer type, got '" +
                    base_type.to_string() + "'");
                return AST::Type::make_error();
            }

            if (expr->subscript_expr) {
                AST::Type index_type = check_expression(expr->subscript_expr.get());
                if (!index_type.is_error() && !index_type.is_integer()) {
                    report_error(expr->subscript_expr->location, ErrorCode::SubscriptNotInteger,
                        "array index must be integer type, got '" + index_type.to_string() + "'");
                }
            }

            if (base_type.kind == TypeKind::Array) {
                if (base_type.element_type) {
                    return *base_type.element_type;
                }
            } else if (base_type.kind == TypeKind::Pointer) {
                if (base_type.pointee_type) {
                    return *base_type.pointee_type;
                }
            }
            return AST::Type::make_void();
        }
        case AST::PostfixExpression::Operator::FunctionCall: {
            std::string func_name;
            AST::PrimaryExpression* direct_primary = nullptr;
            if (auto* prim = dynamic_cast<AST::PrimaryExpression*>(expr->base.get())) {
                if (prim->kind == AST::PrimaryExpression::Kind::Identifier) {
                    func_name = prim->identifier;
                    direct_primary = prim;
                }
            }

            if (func_name == "static_assert") {
                return check_static_assert_call(expr);
            }

            if (direct_primary != nullptr && !func_name.empty()) {
                std::vector<Symbol>* set = sym_table_.lookup_overloads(func_name);
                if (set != nullptr && set->size() > 1) {
                    Symbol* chosen = resolve_overload_call(func_name, expr, direct_primary);
                    if (chosen == nullptr) { return AST::Type::make_error(); }
                    resolved_overload_calls_.insert(expr);
                    check_constexpr_call(expr, *chosen);
                    return chosen->type;
                }
            }

            const builtin_catalog::BuiltinFunctionInfo* builtin =
                builtin_catalog::find_internal_function(func_name);
            if (builtin != nullptr) {
                const std::string name(builtin->name);
                if (builtin->family ==
                    builtin_catalog::BuiltinFamily::File) {
                    return check_file_builtin_call(expr, name);
                }
                if (builtin->family ==
                    builtin_catalog::BuiltinFamily::String) {
                    return check_string_builtin_call(expr, name);
                }
            }

            if (func_name == "output" || func_name == "erroutput") {
                for (std::size_t i = 0; i < expr->arguments.size(); ++i) {
                    auto* expansion = dynamic_cast<AST::PostfixExpression*>(
                        expr->arguments[i].get());
                    if (expansion != nullptr && expansion->op ==
                        AST::PostfixExpression::Operator::PackExpand) {
                        std::string name;
                        if (pack_base_identifier(expansion->base.get(), name)) {
                            const VariadicPack* pack = find_variadic_pack(name);
                            if (pack == nullptr) {
                                report_error_template(
                                    expansion->location,
                                    ErrorCode::PackExpansionTargetNotPack, { name });
                                continue;
                            }
                            const bool printable = pack->element.is_arithmetic() ||
                                pack->element.kind == TypeKind::Bool ||
                                pack->element.kind == TypeKind::String ||
                                pack->element.kind == TypeKind::Pointer ||
                                pack->element.kind == TypeKind::Function ||
                                pack->element.kind == TypeKind::Array;
                            if (!printable) {
                                report_error_template(
                                    expansion->location,
                                    ErrorCode::FunctionArgTypeMismatch,
                                    { std::to_string(i + 1), "printable value",
                                      pack->element.to_string() });
                            }
                            continue;
                        }
                    }

                    AST::Type arg_type = check_expression(expr->arguments[i].get());
                    const bool printable = arg_type.is_arithmetic() ||
                        arg_type.kind == TypeKind::Bool ||
                        arg_type.kind == TypeKind::String ||
                        arg_type.kind == TypeKind::Pointer ||
                        arg_type.kind == TypeKind::Function ||
                        arg_type.kind == TypeKind::Array;
                    if (!arg_type.is_error() && !printable) {
                        if (arg_type.kind == TypeKind::Reflect) {
                            report_error(
                                expr->arguments[i]->location,
                                ErrorCode::ReflectRuntimeContext,
                                "reflect value cannot be used in a runtime context");
                        } else {
                            report_error_template(
                                expr->arguments[i]->location,
                                ErrorCode::FunctionArgTypeMismatch,
                                { std::to_string(i + 1),
                                  "printable value",
                                  arg_type.to_string() });
                        }
                    }
                }
                return AST::Type::make_void();
            } else if (func_name == "size" || func_name == "align") {
                if (expr->arguments.size() != 1) {
                    report_error(expr->location, ErrorCode::FunctionArgCountMismatch,
                        func_name + " expects exactly one argument");

                    for (auto& argument : expr->arguments) {
                        check_expression(argument.get());
                    }

                    return AST::Type::make_error();
                }
                auto* arg = expr->arguments[0].get();
                if (auto* prim_arg = dynamic_cast<AST::PrimaryExpression*>(arg)) {
                    if (prim_arg->is_layout_type) {
                        if (prim_arg->layout_type.kind == TypeKind::Void) {
                            report_error(arg->location, ErrorCode::InvalidTypeCast,
                                "cannot take size/align of void");
                            return AST::Type::make_error();
                        }

                        std::size_t size = 0;
                        std::size_t align = 1;
                        bind_struct_type_identity(prim_arg->layout_type);
                        if (!can_query_layout_type(prim_arg->layout_type) ||
                            !type_layout(prim_arg->layout_type, size, align)) {
                            report_error(arg->location, ErrorCode::InvalidTypeCast,
                                "cannot determine the layout of type '" +
                                prim_arg->layout_type.to_source_string() + "'");
                            return AST::Type::make_error();
                        }
                        return AST::Type::make_int();
                    }
                }

                bool is_type_name = false;
                if (auto* prim_arg = dynamic_cast<AST::PrimaryExpression*>(arg)) {
                    if (prim_arg->kind == AST::PrimaryExpression::Kind::Identifier) {
                        std::string name = prim_arg->identifier;
                        if (AST::Type::is_builtin_name(name)) {
                            is_type_name = true;
                        } else if (get_struct_definition(name) != nullptr) {
                            is_type_name = true;
                        }
                    }
                }

                if (is_type_name) {
                    return AST::Type::make_int();
                } else {
                    AST::Type arg_type = check_expression(arg);
                    if (!arg_type.is_error() && arg_type.kind == TypeKind::Void) {
                        report_error(arg->location, ErrorCode::InvalidTypeCast,
                            "cannot take size/align of void");
                    }
                    if (!arg_type.is_error() &&
                        arg_type.kind == TypeKind::Reflect) {
                        report_error(arg->location,
                            ErrorCode::ReflectRuntimeContext,
                            "reflect value cannot be used in a runtime context");
                    }
                    return AST::Type::make_int();
                }
            } else if (func_name == "free") {
                if (expr->arguments.size() != 1) {
                    report_error(expr->location, ErrorCode::FunctionArgCountMismatch,
                        "free expects exactly one argument");

                    for (auto& argument : expr->arguments) {
                        check_expression(argument.get());
                    }

                    return AST::Type::make_error();
                }
                AST::Type arg_type = check_expression(expr->arguments[0].get());
                if (!arg_type.is_error() && arg_type.kind != TypeKind::Pointer) {
                    report_error(expr->arguments[0]->location, ErrorCode::FreeNonPointer,
                        "free requires pointer type, got '" + arg_type.to_string() + "'");
                    return AST::Type::make_error();
                }
                return AST::Type::make_void();
            } else if (func_name == "input") {
                if (expr->arguments.empty()) {
                    return AST::Type::make_int();
                }

                bool reported = false;
                for (std::size_t i = 0; i < expr->arguments.size(); ++i) {
                    AST::Expression* arg = expr->arguments[i].get();
                    AST::Type arg_type = check_expression(arg);
                    if (arg_type.is_error()) {
                        reported = true;
                        continue;
                    }

                    AST::Expression* address_target = arg;
                    while (auto* parens =
                        dynamic_cast<AST::PrimaryExpression*>(address_target)) {
                        if (parens->kind != AST::PrimaryExpression::Kind::Parens ||
                            parens->paren_expr == nullptr) {
                            break;
                        }
                        address_target = parens->paren_expr.get();
                    }

                    auto* address =
                        dynamic_cast<AST::UnaryExpression*>(address_target);
                    if (address == nullptr ||
                        address->op != AST::UnaryExpression::Operator::AddressOf) {
                        report_error_template(arg->location,
                            ErrorCode::FunctionArgTypeMismatch,
                            { std::to_string(i + 1),
                              "address of a non-const lvalue",
                              arg_type.to_string() });
                        reported = true;
                        continue;
                    }

                    if (arg_type.kind != TypeKind::Pointer ||
                        !arg_type.pointee_type) {
                        report_error_template(arg->location,
                            ErrorCode::FunctionArgTypeMismatch,
                            { std::to_string(i + 1),
                              "address of a non-const lvalue",
                              arg_type.to_string() });
                        reported = true;
                        continue;
                    }

                    const AST::Type& target_type = *arg_type.pointee_type;
                    if (target_type.is_const) {
                        report_error_template(arg->location,
                            ErrorCode::ConstModification,
                            { expression_display_name(address->operand.get()) });
                        reported = true;
                        continue;
                    }

                    const bool supported = target_type.kind == TypeKind::Int ||
                        target_type.kind == TypeKind::Uint ||
                        target_type.kind == TypeKind::Lint ||
                        target_type.kind == TypeKind::Luint ||
                        target_type.kind == TypeKind::Sint ||
                        target_type.kind == TypeKind::Suint ||
                        target_type.kind == TypeKind::Char ||
                        target_type.kind == TypeKind::Uchar ||
                        target_type.kind == TypeKind::Bool ||
                        target_type.kind == TypeKind::Float ||
                        target_type.kind == TypeKind::Double ||
                        target_type.kind == TypeKind::String;
                    if (!supported) {
                        report_error_template(arg->location,
                            ErrorCode::FunctionArgTypeMismatch,
                            { std::to_string(i + 1),
                              "input-compatible type",
                              target_type.to_string() });
                        reported = true;
                    }
                }

                return reported ? AST::Type::make_error() :
                    AST::Type::make_void();
            }

            if (direct_primary != nullptr &&
                get_struct_definition(func_name) != nullptr) {
                std::vector<AST::Type> arg_types;
                std::vector<bool> arg_is_null;

                for (auto& arg : expr->arguments) {
                    arg_types.push_back(check_expression(arg.get()));
                    bool is_null = false;
                    if (auto* prim = dynamic_cast<AST::PrimaryExpression*>(arg.get())) {
                        if (prim->kind == AST::PrimaryExpression::Kind::Null) { is_null = true; }
                    }
                    arg_is_null.push_back(is_null);
                }

                for (const AST::Type& argument_type : arg_types) {
                    if (argument_type.is_error()) {
                        return AST::Type::make_error();
                    }
                }

                bool has_declared_constructor = false;
                if (AST::StructDefinition* definition = get_struct_definition(func_name)) {
                    for (const auto& member : definition->special_members) {
                        if (member->kind ==
                            AST::SpecialMemberFunction::Kind::Constructor) {
                            has_declared_constructor = true;
                        }
                    }
                }

                if (!has_declared_constructor && arg_types.size() == 1 &&
                    (arg_types[0].kind == TypeKind::Pointer ||
                        arg_types[0].kind == TypeKind::Function)) {
                    AST::Type converted_type = AST::Type::make_struct(func_name);
                    expr->cast_type = converted_type;
                    expr->base = std::move(expr->arguments[0]);
                    expr->arguments.clear();
                    expr->op = AST::PostfixExpression::Operator::Cast;
                    expression_types_[expr] = converted_type;
                    return converted_type;
                }

                Symbol* ctor = resolve_constructor_overload(func_name, arg_types, arg_is_null,
                    expr->location);
                if (ctor != nullptr && ctor->function_node != nullptr) {
                    resolved_functions_[direct_primary] = ctor->function_node;
                    bool argument_reported = false;
                    for (std::size_t i = 0; i < arg_types.size() &&
                        i + 1 < ctor->param_types.size(); ++i) {
                        bool compatible = can_implicit_convert(arg_types[i],
                            ctor->param_types[i + 1]);
                        if (!compatible && arg_is_null[i] &&
                            ctor->param_types[i + 1].kind == TypeKind::Pointer) {
                            compatible = true;
                        }
                        if (!compatible) {
                            report_error(expr->arguments[i]->location,
                                ErrorCode::FunctionArgTypeMismatch,
                                "constructor argument " + std::to_string(i + 1) +
                                " type '" + arg_types[i].to_string() +
                                "' does not match parameter type '" +
                                ctor->param_types[i + 1].to_string() + "'");
                            argument_reported = true;
                        }
                    }
                    if (argument_reported) {
                        return AST::Type::make_error();
                    }
                }
                return AST::Type::make_struct(func_name);
            }

            AST::Type func_type;
            bool is_direct_function = false;
            const Symbol* callee_symbol = nullptr;
            if (direct_primary != nullptr) {
                Symbol* symbol = sym_table_.lookup(direct_primary->identifier);
                if (symbol != nullptr && symbol->kind == SymbolKind::Function) {
                    func_type = function_type_of(*symbol);
                    is_direct_function = true;
                    callee_symbol = symbol;
                }
            }

            if (!is_direct_function) {
                func_type = base_type;
                if (func_type.kind == TypeKind::Pointer && func_type.pointee_type &&
                    func_type.pointee_type->kind == TypeKind::Function) {
                    func_type = *func_type.pointee_type;
                }
            }

            if (func_type.kind != TypeKind::Function) {
                report_error(expr->location, ErrorCode::ExpressionSyntaxError,
                    "function call requires a function or function pointer, got '" +
                    base_type.to_string() + "'");
                return AST::Type::make_error();
            }

            const bool variadic = func_type.is_variadic &&
                func_type.variadic_element_type != nullptr;
            const bool c_variadic = callee_symbol != nullptr &&
                callee_symbol->extern_node != nullptr &&
                callee_symbol->extern_node->c_variadic;
            const AST::Type pack_element = variadic
                ? *func_type.variadic_element_type : AST::Type::make_void();
            size_t expected = func_type.parameter_types.size();
            size_t provided = expr->arguments.size();
            std::vector<AST::Expression*> defaults;

            if (direct_primary != nullptr) {
                Symbol* callee_sym = sym_table_.lookup(direct_primary->identifier);
                if (callee_sym != nullptr && callee_sym->function_node != nullptr) {
                    for (auto& d : callee_sym->function_node->param_defaults) {
                        defaults.push_back(d.get());
                    }
                }
            }

            size_t required = expected;
            const size_t default_limit = std::min(defaults.size(), expected);

            for (size_t i = default_limit; i > 0; --i) {
                if (defaults[i - 1] != nullptr) {
                    required = i - 1;
                } else {
                    break;
                }
            }

            if ((!variadic && !c_variadic && provided > expected) ||
                provided < required) {
                report_error(expr->location, ErrorCode::FunctionArgCountMismatch,
                    "function expects " + std::to_string(expected) +
                    " arguments, but " + std::to_string(provided) + " provided");

                for (auto& argument : expr->arguments) {
                    check_expression(argument.get());
                }

                return AST::Type::make_error();
            }

            if (provided < expected) {
                for (size_t i = provided; i < expected; ++i) {
                    if (i < defaults.size() && defaults[i] != nullptr) {
                        expr->appended_defaults.push_back(defaults[i]);
                    }
                }
            }

            if (variadic) {
                check_variadic_argument_list(expr, func_type.parameter_types,
                    pack_element, callee_symbol != nullptr
                        ? callee_symbol->function_node : nullptr);
            } else if (!c_variadic) {
                report_expansion_against_fixed_signature(expr,
                    func_type.parameter_types);
            }

            if (c_variadic) {
                for (std::size_t i = expected; i < expr->arguments.size(); ++i) {
                    AST::Type extra = check_expression(expr->arguments[i].get());
                    if (!extra.is_error() && extra.kind == TypeKind::Void) {
                        report_error(expr->arguments[i]->location,
                            ErrorCode::FunctionArgTypeMismatch,
                            "argument " + std::to_string(i + 1) +
                            " of variadic extern function '" + func_name +
                            "' cannot be of void type");
                    }
                }
            }

            for (size_t i = 0; i < expected; ++i) {
                if (i < expr->arguments.size()) {
                    auto* expansion = dynamic_cast<AST::PostfixExpression*>(
                        expr->arguments[i].get());
                    if (expansion != nullptr && expansion->op ==
                        AST::PostfixExpression::Operator::PackExpand) {
                        continue;
                    }

                    const AST::Type* saved_expected = expected_type_;
                    expected_type_ = &func_type.parameter_types[i];
                    AST::Type arg_type = check_expression(expr->arguments[i].get());
                    expected_type_ = saved_expected;

                    if (arg_type.is_error()) {
                        continue;
                    }

                    if (arg_type.kind == TypeKind::Reflect &&
                        func_type.parameter_types[i].kind !=
                            TypeKind::Reflect) {
                        report_error(expr->arguments[i]->location,
                            ErrorCode::ReflectRuntimeContext,
                            "reflect value cannot be used in a runtime context");
                        continue;
                    }

                    if (func_type.parameter_types[i].kind == TypeKind::Struct &&
                        arg_type.kind == TypeKind::Struct &&
                        arg_type.struct_name == func_type.parameter_types[i].struct_name) {
                        if (is_move_source(expr->arguments[i].get())) {
                            if (!type_is_move_constructible(
                                func_type.parameter_types[i])) {
                                report_error_template(expr->arguments[i]->location,
                                    move_violation_code(
                                        func_type.parameter_types[i], false),
                                    { func_type.parameter_types[i].struct_name });
                            }
                        } else if (!type_is_copy_constructible(
                            func_type.parameter_types[i])) {
                            report_error_template(expr->arguments[i]->location,
                                copy_violation_code(
                                    func_type.parameter_types[i], false),
                                { func_type.parameter_types[i].struct_name });
                        }
                    }

                    bool compatible = can_implicit_convert(arg_type, func_type.parameter_types[i]);
                    if (!compatible && expr->is_constructor_initializer_call &&
                        i == 0 && constructor_this_pointer_compatible(
                            arg_type, func_type.parameter_types[i])) {
                        compatible = true;
                    }
                    if (!compatible && arg_type.kind == TypeKind::Pointer &&
                        arg_type.pointee_type && arg_type.pointee_type->kind == TypeKind::Void &&
                        func_type.parameter_types[i].kind == TypeKind::Pointer) {
                        if (auto* prim = dynamic_cast<AST::PrimaryExpression*>(expr->arguments[i].get())) {
                            if (prim->kind == AST::PrimaryExpression::Kind::Null) {
                                compatible = true;
                            }
                        }
                    }
                    if (!compatible &&
                        func_type.parameter_types[i].kind ==
                            TypeKind::Function &&
                        func_type.parameter_types[i].function_pointer &&
                        is_null_literal_expr(
                            expr->arguments[i].get())) {
                        compatible = true;
                    }

                    if (!compatible) {
                        report_error(expr->arguments[i]->location, ErrorCode::FunctionArgTypeMismatch,
                            "argument " + std::to_string(i + 1) + " type '" + arg_type.to_string() +
                            "' does not match expected type '" + func_type.parameter_types[i].to_string() + "'");
                    }
                }
            }

            if (func_type.return_type) {
                if (callee_symbol != nullptr) {
                    check_constexpr_call(expr, *callee_symbol);
                }
                return *func_type.return_type;
            }
            return AST::Type::make_void();
        }
        case AST::PostfixExpression::Operator::Cast: {
            if (expr->cast_type.kind == TypeKind::Reflect) {
                report_error(expr->location,
                    expr->is_bitcopy
                    ? ErrorCode::ReflectRuntimeContext
                    : ErrorCode::ReflectCreationFromValue,
                    expr->is_bitcopy
                    ? "reflect value cannot be used in a runtime context"
                    : "a reflect type cannot be created from an ordinary value through constructors, type conversions, or any other means");
                return AST::Type::make_error();
            }
            if (expr->is_bitcopy &&
                !is_null_literal_expr(expr->base.get())) {
                return expr->cast_type;
            }

            if (!is_complete_type(expr->cast_type) &&
                expr->cast_type.kind != TypeKind::Void) {
                report_error(expr->location, ErrorCode::ExpressionSyntaxError,
                    "cast target type is incomplete");
                return AST::Type::make_error();
            }

            if (expr->cast_type.kind == TypeKind::Void) {
                return expr->cast_type;
            }

            if (expr->is_bitcopy &&
                is_null_literal_expr(expr->base.get())) {
                return expr->cast_type;
            }

            if (is_null_literal_expr(expr->base.get())) {
                if (supports_zero_value(expr->cast_type)) {
                    return expr->cast_type;
                }
                report_error(expr->location, ErrorCode::InvalidTypeCast,
                    "cast of null has no zero value for target type '" +
                    expr->cast_type.to_string() + "'");
                return AST::Type::make_error();
            }

            if (is_numeric_type(base_type) &&
                is_numeric_type(expr->cast_type)) {
                return expr->cast_type;
            }

            if (base_type.kind != TypeKind::Pointer &&
                base_type.kind != TypeKind::Array &&
                base_type.kind != TypeKind::Function &&
                expr->cast_type.kind != TypeKind::Pointer &&
                expr->cast_type.kind != TypeKind::Function &&
                types_equal_ignoring_top_level_const(base_type,
                    expr->cast_type)) {
                if (expr->cast_type.kind == TypeKind::Struct &&
                    !type_is_copy_constructible(expr->cast_type)) {
                    report_error_template(expr->location,
                        copy_violation_code(expr->cast_type, false),
                        { expr->cast_type.struct_name });
                    return AST::Type::make_error();
                }
                return expr->cast_type;
            }

            if (cast_pointer_conversion_allowed(base_type, expr->cast_type)) {
                return expr->cast_type;
            }

            report_error(expr->location, ErrorCode::InvalidTypeCast,
                "cannot cast type '" + base_type.to_string() +
                "' to '" + expr->cast_type.to_string() + "'");
            return AST::Type::make_error();
        }
        case AST::PostfixExpression::Operator::Increment:
        case AST::PostfixExpression::Operator::Decrement: {
            bool reported = false;
            if (!expr->base->is_lvalue()) {
                report_error(expr->base->location, ErrorCode::ExpressionSyntaxError,
                    "operand of increment/decrement must be an lvalue");
                reported = true;
            }
            if (base_type.is_const) {
                report_error_template(expr->base->location,
                    ErrorCode::ConstModification,
                    { expression_display_name(expr->base.get()) });
                reported = true;
            }
            if (!is_numeric_type(base_type) && base_type.kind != TypeKind::Pointer) {
                report_error(expr->location, ErrorCode::UnaryOperatorTypeMismatch,
                    "increment/decrement requires arithmetic or pointer type, got '" +
                    base_type.to_string() + "'");
                reported = true;
            }
            return reported ? AST::Type::make_error() : base_type;
        }
        case AST::PostfixExpression::Operator::Dot: {
            if (base_type.kind != TypeKind::Struct) {
                report_error(expr->location, ErrorCode::DotOnNonStruct,
                    "dot operator requires struct type, got '" + base_type.to_string() + "'");
                return AST::Type::make_error();
            }

            const auto* member = get_struct_member(base_type, expr->member_name);
            if (expr->member_name == "destructor") {
                const AST::StructDefinition* def =
                    get_struct_definition(base_type.struct_name);
                if (def != nullptr && def->no_dtor) {
                    report_error_template(expr->location,
                        ErrorCode::NoDestructorViolation, { def->name });
                }
                return AST::Type::make_function(
                    std::make_shared<AST::Type>(AST::Type::make_void()),
                    std::vector<AST::Type>{});
            }

            if (!member) {
                report_error(expr->location, ErrorCode::StructMemberNotFound,
                   "struct has no member named '" + expr->member_name + "'");
                return AST::Type::make_error();
            }

            AST::Type member_type = member->type;
            if (base_type.is_const) {
                member_type.is_const = true;
            }
            return member_type;
        }
        case AST::PostfixExpression::Operator::Arrow: {
            if (base_type.kind == TypeKind::Struct &&
               operator_overloads_.count("operator->") != 0) {
                std::vector<AST::Expression*> arrow_operands = { expr->base.get() };
                std::vector<AST::Type> arrow_operand_types = { base_type };
                AST::FunctionDefinition* arrow_operator =
                   resolve_user_operator("->", arrow_operands, arrow_operand_types,
                       expr->location);
                if (arrow_operator != nullptr) {
                    resolved_operators_[expr->base.get()] = arrow_operator;
                    base_type = arrow_operator->return_type;
                }
            }

            if (base_type.kind != TypeKind::Pointer) {
                report_error(expr->location, ErrorCode::ArrowOnNonStructPtr,
                   "arrow operator requires pointer to struct, got '" + base_type.to_string() + "'");
                return AST::Type::make_error();
            }

            auto pointee = base_type.pointee_type;
            if (!pointee || pointee->kind != TypeKind::Struct) {
                report_error(expr->location, ErrorCode::ArrowOnNonStructPtr,
                   "arrow operator requires pointer to struct, got '" + base_type.to_string() + "'");
                return AST::Type::make_error();
            }

            if (expr->member_name == "destructor") {
                const AST::StructDefinition* def =
                    get_struct_definition(pointee->struct_name);
                if (def != nullptr && def->no_dtor) {
                    report_error_template(expr->location,
                        ErrorCode::NoDestructorViolation, { def->name });
                }
                return AST::Type::make_function(
                    std::make_shared<AST::Type>(AST::Type::make_void()),
                    std::vector<AST::Type>{});
            }

            const auto* member = get_struct_member(*pointee, expr->member_name);
            if (!member) {
                report_error(expr->location, ErrorCode::StructMemberNotFound,
                   "struct has no member named '" + expr->member_name + "'");
                return AST::Type::make_error();
            }

            AST::Type member_type = member->type;
            if (pointee->is_const) {
                member_type.is_const = true;
            }
            return member_type;
        }
        default:
            report_error(expr->location, ErrorCode::ExpressionSyntaxError,
                "unknown postfix operator");
            return AST::Type::make_error();
        }
    }

    AST::Type TypeChecker::check_string_builtin_call(AST::PostfixExpression* expr,
        const std::string& func_name) {
        const builtin_catalog::BuiltinFunctionInfo* info =
            builtin_catalog::find_function(func_name);
        if (info == nullptr ||
            info->family != builtin_catalog::BuiltinFamily::String) {
            return AST::Type::make_void();
        }

        AST::Type result_type =
            builtin_catalog::result_type(info->result);

        if (expr->arguments.size() != info->parameters.size()) {
            report_error_template(expr->location,
                ErrorCode::FunctionArgCountMismatch,
                { std::to_string(info->parameters.size()),
                  std::to_string(expr->arguments.size()) });
            for (auto& arg : expr->arguments) {
                check_expression(arg.get());
            }
            return AST::Type::make_error();
        }

        bool reported = false;

        for (size_t i = 0; i < expr->arguments.size(); ++i) {
            AST::Expression* arg = expr->arguments[i].get();
            AST::Type arg_type = check_expression(arg);
            const std::string index = std::to_string(i + 1);

            if (arg_type.is_error()) {
                continue;
            }

            bool is_null_literal = false;
            if (auto* prim = dynamic_cast<AST::PrimaryExpression*>(arg)) {
                if (prim->kind == AST::PrimaryExpression::Kind::Null) {
                    is_null_literal = true;
                }
            }

            switch (info->parameters[i]) {
            case builtin_catalog::BuiltinParameterKind::StringValue:
                if (arg_type.kind != TypeKind::String) {
                    report_error_template(arg->location,
                        ErrorCode::FunctionArgTypeMismatch,
                        { index, "string", arg_type.to_string() });
                    reported = true;
                }
                break;
            case builtin_catalog::BuiltinParameterKind::StringPointer:
                if (is_null_literal) {
                    break;
                }
                if (arg_type.kind != TypeKind::Pointer ||
                    !arg_type.pointee_type ||
                    arg_type.pointee_type->kind != TypeKind::String) {
                    report_error_template(arg->location,
                        ErrorCode::FunctionArgTypeMismatch,
                        { index, "string*", arg_type.to_string() });
                    reported = true;
                } else if (arg_type.pointee_type->is_const) {
                    report_error_template(arg->location,
                        ErrorCode::ConstModification,
                        { expression_display_name(arg) });
                    reported = true;
                }
                break;
            case builtin_catalog::BuiltinParameterKind::IntValue:
                if (!arg_type.is_integer()) {
                    report_error_template(arg->location,
                        ErrorCode::FunctionArgTypeMismatch,
                        { index, "int", arg_type.to_string() });
                    reported = true;
                }
                break;
            case builtin_catalog::BuiltinParameterKind::CharValue:
                if (!arg_type.is_integer()) {
                    report_error_template(arg->location,
                        ErrorCode::FunctionArgTypeMismatch,
                        { index, "char", arg_type.to_string() });
                    reported = true;
                }
                break;
            case builtin_catalog::BuiltinParameterKind::FileHandle:
                if (!is_file_pointer_type(arg_type) && !is_null_literal) {
                    report_error_template(arg->location,
                        ErrorCode::FunctionArgTypeMismatch,
                        { index, "file*", arg_type.to_string() });
                    reported = true;
                }
                break;
            default:
                break;
            }
        }
        return reported ? AST::Type::make_error() : result_type;
    }

    AST::Type TypeChecker::check_file_builtin_call(AST::PostfixExpression* expr,
        const std::string& func_name) {
        const builtin_catalog::BuiltinFunctionInfo* info =
            builtin_catalog::find_function(func_name);
        if (info == nullptr ||
            info->family != builtin_catalog::BuiltinFamily::File) {
            return AST::Type::make_void();
        }

        AST::Type result_type =
            builtin_catalog::result_type(info->result);

        if (expr->arguments.size() != info->parameters.size()) {
            report_error(expr->location, ErrorCode::FileArgCountMismatch,
                "file operation '" + func_name + "' expects " +
                std::to_string(info->parameters.size()) + " argument(s), but " +
                std::to_string(expr->arguments.size()) + " provided");
            for (auto& arg : expr->arguments) {
                check_expression(arg.get());
            }
            return AST::Type::make_error();
        }

        bool reported = false;

        for (size_t i = 0; i < expr->arguments.size(); ++i) {
            AST::Expression* arg = expr->arguments[i].get();
            AST::Type arg_type = check_expression(arg);
            const std::string index = std::to_string(i + 1);

            if (arg_type.is_error()) {
                continue;
            }

            bool is_null_literal = false;
            if (auto* prim = dynamic_cast<AST::PrimaryExpression*>(arg)) {
                if (prim->kind == AST::PrimaryExpression::Kind::Null) {
                    is_null_literal = true;
                }
            }

            switch (info->parameters[i]) {
            case builtin_catalog::BuiltinParameterKind::FileHandle:
                if (!is_file_pointer_type(arg_type) && !is_null_literal) {
                    report_error(arg->location, ErrorCode::FileHandleRequired,
                        "file operation '" + func_name + "' argument " + index +
                        " requires 'file*', got '" + arg_type.to_string() + "'");
                    reported = true;
                }
                break;
            case builtin_catalog::BuiltinParameterKind::Buffer:
                if (arg_type.kind != TypeKind::Pointer && arg_type.kind != TypeKind::Array) {
                    report_error(arg->location, ErrorCode::FileBufferNotPointer,
                        "file operation '" + func_name + "' argument " + index +
                        " buffer must be a pointer, got '" + arg_type.to_string() + "'");
                    reported = true;
                }
                break;
            case builtin_catalog::BuiltinParameterKind::IntValue:
                if (!arg_type.is_integer()) {
                    report_error(arg->location, ErrorCode::FileArgTypeMismatch,
                        "file operation '" + func_name + "' argument " + index +
                        " type mismatch: expected 'int', got '" + arg_type.to_string() + "'");
                    reported = true;
                }
                break;
            case builtin_catalog::BuiltinParameterKind::SizeValue:
                if (!arg_type.is_integer()) {
                    report_error(arg->location, ErrorCode::FileSizeNotInt,
                        "file operation '" + func_name + "' argument " + index +
                        " size must be 'int', got '" + arg_type.to_string() + "'");
                    reported = true;
                }
                break;
            case builtin_catalog::BuiltinParameterKind::StringValue:
                if (arg_type.kind != TypeKind::String) {
                    report_error(arg->location, ErrorCode::FilePathOrModeNotString,
                        "file operation '" + func_name + "' argument " + index +
                        " must be 'string', got '" + arg_type.to_string() + "'");
                    reported = true;
                }
                break;
            case builtin_catalog::BuiltinParameterKind::TextValue:
                if (arg_type.kind != TypeKind::String) {
                    report_error(arg->location, ErrorCode::FileArgTypeMismatch,
                        "file operation '" + func_name + "' argument " + index +
                        " type mismatch: expected 'string', got '" + arg_type.to_string() + "'");
                    reported = true;
                }
                break;
            case builtin_catalog::BuiltinParameterKind::SeekOrigin:
                if (!arg_type.is_integer()) {
                    report_error(arg->location, ErrorCode::FileArgTypeMismatch,
                        "file operation '" + func_name + "' argument " + index +
                        " type mismatch: expected 'int', got '" + arg_type.to_string() + "'");
                    reported = true;
                }
                break;
            default:
                break;
            }

        }
        return reported ? AST::Type::make_error() : result_type;
    }

    AST::Type TypeChecker::check_primary(AST::PrimaryExpression* expr) {
        switch (expr->kind) {
        case AST::PrimaryExpression::Kind::Literal: {
            switch (expr->literal_token.type) {
            case TokenType::IntegerLiteral:
                return AST::Type::integer_literal_type(expr->literal_token.lexeme);
            case TokenType::FloatLiteral:
                return AST::Type::float_literal_type(expr->literal_token.lexeme);
            case TokenType::CharLiteral:
                return AST::Type::make_char();
            case TokenType::StringLiteral:
                return AST::Type::make_string();
            case TokenType::BoolLiteral:
                return AST::Type::make_bool();
            default:
                report_error(expr->location, ErrorCode::ExpressionSyntaxError,
                    "unknown literal type");
                return AST::Type::make_error();
            }
        }
        case AST::PrimaryExpression::Kind::Identifier: {
            if (expr->is_layout_type) {
                report_error(expr->location, ErrorCode::InvalidTypeCast,
                    "type name cannot be used as a value");
                return AST::Type::make_error();
            }

            if (const VariadicPack* pack = find_variadic_pack(expr->identifier)) {
                report_error(expr->location, ErrorCode::ParameterPackUsedAsValue,
                    "parameter pack '" + pack->name +
                    "' cannot be assigned, addressed, returned or used as an ordinary value");
                return AST::Type::make_error();
            }

            if (std::vector<Symbol>* set = sym_table_.lookup_overloads(expr->identifier)) {
                if (set->size() > 1 && expected_type_ != nullptr) {
                    Symbol* chosen = select_overload_by_target_type(*set, *expected_type_,
                        expr->identifier, expr->location);
                    if (chosen != nullptr) {
                        record_function_resolution(expr, *chosen);
                        return AST::Type::make_function(
                            std::make_shared<AST::Type>(chosen->type), chosen->param_types);
                    }
                }
            }

            auto* sym = sym_table_.lookup(expr->identifier);
            if (sym) {
                if (sym->kind == SymbolKind::Function) {
                    record_function_resolution(expr, *sym);
                    note_builtin_reference(*sym);
                    return function_type_of(*sym);
                }
                return sym->type;
            }

            if (sym_table_.was_declared(expr->identifier)) {
                report_error_template(expr->location,
                    ErrorCode::IdentifierNotInScope, { expr->identifier });
            } else {
                report_error(expr->location, ErrorCode::UndefinedIdentifier,
                    "undefined identifier '" + expr->identifier + "'");
            }
            return AST::Type::make_error();
        }
        case AST::PrimaryExpression::Kind::Parens: {
            if (expr->paren_expr) {
                return check_expression(expr->paren_expr.get());
            }
            return AST::Type::make_void();
        }
        case AST::PrimaryExpression::Kind::Null: {
            return AST::Type::make_pointer(std::make_shared<AST::Type>(AST::Type::make_void()));
        }
        case AST::PrimaryExpression::Kind::Heap: {
            if (!is_complete_type(expr->heap_type) && expr->heap_type.kind != TypeKind::Void) {
                report_error(expr->location, ErrorCode::HeapFirstArgNotType,
                    "heap() first argument must be a complete type");
                return AST::Type::make_error();
            }

            if (expr->heap_size) {
                AST::Type size_type = check_expression(expr->heap_size.get());
                if (size_type.is_error()) {
                    return AST::Type::make_error();
                }
                if (!size_type.is_integer()) {
                    report_error(expr->heap_size->location, ErrorCode::HeapSecondArgNotInteger,
                        "heap() second argument must be integer type, got '" + size_type.to_string() + "'");
                    return AST::Type::make_error();
                }
                return AST::Type::make_pointer(std::make_shared<AST::Type>(expr->heap_type));
            } else {
                return AST::Type::make_pointer(std::make_shared<AST::Type>(expr->heap_type));
            }
        }
        case AST::PrimaryExpression::Kind::Construct:
        case AST::PrimaryExpression::Kind::PlacementConstruct: {
            if (expr->construct_type.kind != TypeKind::Struct) {
                report_error_template(expr->location, ErrorCode::SpecialMemberOnNonStruct,
                    { expr->construct_type.to_string() });
                return AST::Type::make_error();
            }
            if (!is_complete_type(expr->construct_type)) {
                report_error(expr->location, ErrorCode::ExpressionSyntaxError,
                    "construct target type is incomplete");
                return AST::Type::make_error();
            }

            for (auto& arg : expr->construct_args) {
                check_expression(arg.get());
            }

            for (auto& arg : expr->construct_args) {
                auto found = expression_types_.find(arg.get());
                if (found != expression_types_.end() && found->second.is_error()) {
                    return AST::Type::make_error();
                }
            }

            bool argument_reported = false;

            {
                std::vector<AST::Type> arg_types;
                std::vector<bool> arg_is_null;

                for (auto& arg : expr->construct_args) {
                    const AST::Type* cached = nullptr;
                    auto found = expression_types_.find(arg.get());
                    if (found != expression_types_.end()) { cached = &found->second; }
                    arg_types.push_back(cached != nullptr ? *cached : AST::Type::make_void());
                    bool is_null = false;
                    if (auto* prim = dynamic_cast<AST::PrimaryExpression*>(arg.get())) {
                        if (prim->kind == AST::PrimaryExpression::Kind::Null) { is_null = true; }
                    }
                    arg_is_null.push_back(is_null);
                }

                Symbol* ctor = resolve_constructor_overload(expr->construct_type.struct_name,
                    arg_types, arg_is_null, expr->location);
                if (ctor != nullptr && ctor->function_node != nullptr) {
                    resolved_functions_[expr] = ctor->function_node;

                    for (std::size_t i = 0; i < arg_types.size() &&
                        i + 1 < ctor->param_types.size(); ++i) {
                        bool compatible = can_implicit_convert(arg_types[i],
                            ctor->param_types[i + 1]);
                        if (!compatible && arg_is_null[i] &&
                            ctor->param_types[i + 1].kind == TypeKind::Pointer) {
                            compatible = true;
                        }
                        if (!compatible) {
                            report_error(expr->construct_args[i]->location,
                                ErrorCode::FunctionArgTypeMismatch,
                                "constructor argument " + std::to_string(i + 1) +
                                " type '" + arg_types[i].to_string() +
                                "' does not match parameter type '" +
                                ctor->param_types[i + 1].to_string() + "'");
                            argument_reported = true;
                        }
                    }
                }
            }

            if (expr->kind == AST::PrimaryExpression::Kind::PlacementConstruct) {
                AST::Type target_type = check_expression(expr->placement_target.get());
                if (target_type.is_error()) {
                    return AST::Type::make_error();
                }
                if (target_type.kind != TypeKind::Pointer) {
                    report_error(expr->location, ErrorCode::ExpressionSyntaxError,
                        "placement construction target must be a pointer");
                }
            }

            if (argument_reported) {
                return AST::Type::make_error();
            }
            return AST::Type::make_pointer(
                std::make_shared<AST::Type>(expr->construct_type));
        }
        case AST::PrimaryExpression::Kind::CopyMove: {
            AST::Type operand = check_expression(expr->paren_expr.get());
            return operand.is_error() ? AST::Type::make_error() : operand;
        }
        case AST::PrimaryExpression::Kind::QualifiedName: {
            report_error(expr->location, ErrorCode::GenericUndefined,
                expr->generic_ref ? expr->generic_ref->generic_name : std::string());
            return AST::Type::make_error();
        }
        case AST::PrimaryExpression::Kind::NamespaceQualified:
            return AST::Type::make_error();
        default:
            report_error(expr->location, ErrorCode::ExpressionSyntaxError,
                "unknown primary expression kind");
            return AST::Type::make_error();
        }
    }

    bool TypeChecker::can_implicit_convert(const AST::Type& from, const AST::Type& to) {
        return implicitly_convertible(from, to);
    }

    AST::Type TypeChecker::usual_arithmetic_conversion(const AST::Type& left, const AST::Type& right) {
        auto without_const = [](AST::Type t) {
            t.is_const = false;
            return t;
        };
        if (left == right) { return without_const(left); }
        const int rank_left = left.promotion_rank();
        const int rank_right = right.promotion_rank();
        return without_const((rank_left >= rank_right) ? left : right);
    }

    bool TypeChecker::is_numeric_type(const AST::Type& type) const {
        return type.is_arithmetic();
    }

    bool TypeChecker::is_integer_type(const AST::Type& type) const {
        return type.is_integer();
    }

    bool TypeChecker::is_bool_type(const AST::Type& type) const {
        return type.kind == TypeKind::Bool;
    }

    bool TypeChecker::is_pointer_type(const AST::Type& type) const {
        return type.kind == TypeKind::Pointer;
    }

    bool TypeChecker::is_struct_type(const AST::Type& type) const {
        return type.kind == TypeKind::Struct;
    }

    bool TypeChecker::is_function_type(const AST::Type& type) const {
        return type.kind == TypeKind::Function;
    }

    bool TypeChecker::is_array_type(const AST::Type& type) const {
        return type.kind == TypeKind::Array;
    }

    AST::Type TypeChecker::decay_array_type(const AST::Type& type) {
        if (type.kind == TypeKind::Array && type.element_type) {
            return AST::Type::make_pointer(
                std::make_shared<AST::Type>(*type.element_type));
        }
        return type;
    }

    bool TypeChecker::function_signatures_match(const AST::Type& expected,
        const AST::Type& actual) {
        return function_signatures_equal(expected, actual);
    }

    bool TypeChecker::is_void_type(const AST::Type& type) const {
        return type.kind == TypeKind::Void;
    }

    bool TypeChecker::is_file_type(const AST::Type& type) const {
        return type.kind == TypeKind::File;
    }

    bool TypeChecker::is_file_pointer_type(const AST::Type& type) const {
        return type.kind == TypeKind::Pointer && type.pointee_type &&
            type.pointee_type->kind == TypeKind::File;
    }

}
