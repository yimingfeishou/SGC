#include "codegen.hpp"
#include "codegen_detail.hpp"
#include "../semantic/constant_folding.hpp"
#include "../semantic/operator_resolution.hpp"
#include "../semantic/lifecycle_transfer.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <sstream>
#include <stdexcept>
#include <system_error>

using namespace gallt::AST;

namespace gallt {
    using namespace codegen_detail;

    bool CodeGenerator::gen_operator_call(AST::Expression* expr, ExprValue& out) {
        auto found = resolved_operators_.find(expr);
        if (found == resolved_operators_.end() || found->second == nullptr) {
            return false;
        }

        AST::FunctionDefinition* callee = found->second;
        std::vector<AST::Expression*> final_arguments;
        bool postfix_dummy = false;

        if (auto* comp = dynamic_cast<AST::ComparisonExpression*>(expr)) {
            final_arguments = { comp->left.get(), comp->right.get() };
        } else if (auto* add = dynamic_cast<AST::AdditiveExpression*>(expr)) {
            final_arguments = { add->left.get(), add->right.get() };
        } else if (auto* mul = dynamic_cast<AST::MultiplicativeExpression*>(expr)) {
            final_arguments = { mul->left.get(), mul->right.get() };
        } else if (auto* bit = dynamic_cast<AST::BitwiseExpression*>(expr)) {
            final_arguments = { bit->left.get(), bit->right.get() };
        } else if (auto* shift = dynamic_cast<AST::ShiftExpression*>(expr)) {
            final_arguments = { shift->left.get(), shift->right.get() };
        } else if (auto* cond = dynamic_cast<AST::ConditionalExpression*>(expr)) {
            final_arguments = { cond->condition.get(), cond->then_expr.get(),
                cond->else_expr.get() };
        } else if (auto* pow = dynamic_cast<AST::PowerExpression*>(expr)) {
            final_arguments = { pow->left.get(), pow->right.get() };
        } else if (auto* land = dynamic_cast<AST::LogicalAndExpression*>(expr)) {
            final_arguments = { land->left.get(), land->right.get() };
        } else if (auto* lor = dynamic_cast<AST::LogicalOrExpression*>(expr)) {
            final_arguments = { lor->left.get(), lor->right.get() };
        } else if (auto* unary = dynamic_cast<AST::UnaryExpression*>(expr)) {
            final_arguments = { unary->operand.get() };
        } else if (auto* post = dynamic_cast<AST::PostfixExpression*>(expr)) {
            final_arguments = { post->base.get() };
            postfix_dummy = post->op == AST::PostfixExpression::Operator::Increment ||
                post->op == AST::PostfixExpression::Operator::Decrement;
            if (post->op == AST::PostfixExpression::Operator::Subscript &&
                post->subscript_expr != nullptr) {
                final_arguments.push_back(post->subscript_expr.get());
            }
        } else if (auto* assign = dynamic_cast<AST::AssignmentExpression*>(expr)) {
            if (assign->op == AST::AssignmentExpression::Operator::Assign) {
                return false;
            }
            final_arguments = { assign->left.get(), assign->right.get() };
        } else {
            return false;
        }

        out = emit_operator_invocation(callee, final_arguments, postfix_dummy,
            expr->location);
        return true;
    }

    CodeGenerator::ExprValue CodeGenerator::emit_operator_invocation(
        AST::FunctionDefinition* callee,
        std::vector<AST::Expression*>& final_arguments, bool postfix_dummy,
        SourceLocation loc) {
        if (postfix_dummy && callee->parameters.size() != 2) {
            postfix_dummy = false;
        }

        std::vector<std::unique_ptr<AST::Expression>> address_wrappers;
        std::vector<AST::UnaryExpression*> borrowed_wrappers;

        for (std::size_t i = 0; i < final_arguments.size(); ++i) {
            AST::Expression* operand = final_arguments[i];
            if (operand == nullptr || i >= callee->parameters.size()) {
                continue;
            }
            AST::Type operand_type = resolved_type(operand);
            if (!operator_resolution::implicitly_takes_address(operand_type,
                operand->is_lvalue(), callee->parameters[i])) {
                continue;
            }
            auto wrapper = std::make_unique<AST::UnaryExpression>(operand->location,
                AST::UnaryExpression::Operator::AddressOf,
                std::unique_ptr<AST::Expression>(operand));
            AST::UnaryExpression* wrapper_ptr = wrapper.get();
            expression_types_[wrapper_ptr] = AST::Type::make_pointer(
                std::make_shared<AST::Type>(operand_type));
            final_arguments[i] = wrapper_ptr;
            borrowed_wrappers.push_back(wrapper_ptr);
            address_wrappers.push_back(std::move(wrapper));
        }

        if (postfix_dummy) {
            lexeme_pool_.push_back("0");
            Token dummy(TokenType::IntegerLiteral, loc,
                std::string_view(lexeme_pool_.back()));
            auto dummy_node = std::make_unique<AST::PrimaryExpression>(loc, dummy);
            final_arguments.push_back(dummy_node.get());
            address_wrappers.push_back(std::move(dummy_node));
        }

        lexeme_pool_.push_back(callee->name);
        auto callee_name = std::make_unique<AST::PrimaryExpression>(loc,
            std::string_view(lexeme_pool_.back()));
        auto* callee_ptr = callee_name.get();
        auto call = std::make_unique<AST::PostfixExpression>(loc,
            std::unique_ptr<AST::Expression>(callee_name.release()),
            AST::PostfixExpression::Operator::FunctionCall);
        call->borrowed_arguments = final_arguments;
        AST::PostfixExpression* call_ptr = call.get();
        operator_extra_nodes_.push_back(std::move(call));

        for (auto& wrapper : address_wrappers) {
            operator_extra_nodes_.push_back(std::move(wrapper));
        }

        resolved_functions_[callee_ptr] = callee;
        expression_types_[call_ptr] = callee->return_type;
        ExprValue result = gen_postfix(call_ptr);

        for (AST::UnaryExpression* wrapper : borrowed_wrappers) {
            if (wrapper->operand != nullptr) {
                wrapper->operand.release();
            }
        }
        return result;
    }

    bool CodeGenerator::append_call_argument(
        const AbiParamPlan& parameter, const AST::Type& want,
        AST::Expression* argument, bool direct_c_extern,
        std::vector<std::string>& rendered_args,
        std::vector<std::string>& owned_args) {
        bool explicit_move = false;
        bool explicit_copy = false;
        AST::Expression* source = unwrap_copy_move_argument(argument,
            explicit_move, explicit_copy);
        ExprValue arg = gen_aggregate_argument_source(source, want);
        if (!arg.owned_string.empty()) {
            owned_args.push_back(arg.owned_string);
        }
        const bool move_argument = !explicit_copy &&
            (explicit_move || !expression_is_lvalue(source));
        const bool transfer_object = !direct_c_extern;
        auto fail = [&]() {
            if (diagnostics_ != nullptr) {
                diagnostics_->report_error(argument->location,
                    ErrorCode::ExpressionSyntaxError,
                    "function argument cannot be materialized");
            }
            return false;
        };

        std::string materialized;
        switch (parameter.kind) {
        case AbiParamKind::Value: {
            if (want.is_struct_or_union()) {
                aggregate_value(arg);
            }
            materialized = convert_value(arg.value, arg.type, want);
            if (materialized.empty()) { return fail(); }
            std::string text =
                abi_physical_ir_type(parameter.type);
            const std::string attribute =
                abi_attribute_text(parameter.attribute);
            if (!attribute.empty()) {
                text += " " + attribute;
            }
            text += " " + materialized;
            rendered_args.push_back(std::move(text));
            return true;
        }
        case AbiParamKind::GalltPointer: {
            materialized = aggregate_call_argument(
                want, arg, move_argument);
            if (materialized.empty()) { return fail(); }
            rendered_args.push_back("ptr align " +
                std::to_string(parameter.align) + " " + materialized);
            return true;
        }
        case AbiParamKind::CStringPointer: {
            std::string address = !arg.address.empty()
                ? arg.address : arg.value;
            if (address.empty()) { return fail(); }
            materialized = string_cstr_pointer(address);
            rendered_args.push_back("ptr " + materialized);
            return true;
        }
        case AbiParamKind::CIndirectPointer: {
            if (transfer_object) {
                materialized = transfer_parameter_object(
                    want, arg, move_argument);
            } else {
                std::string source_address =
                    abi_source_address(want, arg, "cabi_arg");
                if (!source_address.empty()) {
                    materialized = emit_alloca(
                        llvm_type(want), "cabi_copy");
                    if (type_size(want) > 0) {
                        emit_line(
                            "call void @llvm.memcpy.p0.p0.i64(ptr align " +
                            std::to_string(type_align(want)) +
                            " " + materialized +
                            ", ptr align " +
                            std::to_string(type_align(want)) +
                            " " + source_address + ", i64 " +
                            std::to_string(type_size(want)) +
                            ", i1 false)");
                    }
                }
            }
            if (materialized.empty()) { return fail(); }
            rendered_args.push_back("ptr align " +
                std::to_string(parameter.align) + " " + materialized);
            return true;
        }
        case AbiParamKind::CByVal: {
            materialized = transfer_object
                ? transfer_parameter_object(
                    want, arg, move_argument)
                : abi_source_address(want, arg, "cabi_arg");
            if (materialized.empty()) { return fail(); }
            rendered_args.push_back("ptr byval(" +
                abi_byval_type(parameter) + ") align " +
                std::to_string(parameter.align) + " " + materialized);
            return true;
        }
        case AbiParamKind::AggregateDirect: {
            materialized = transfer_object
                ? transfer_parameter_object(
                    want, arg, move_argument)
                : abi_source_address(want, arg, "cabi_arg");
            if (materialized.empty() || parameter.pieces.empty()) {
                return fail();
            }
            const AbiPiece& piece = parameter.pieces.front();
            std::string value = pack_abi_piece(materialized, piece);
            rendered_args.push_back(
                abi_piece_ir_type(piece) + " " + value);
            return true;
        }
        case AbiParamKind::AggregateSplit: {
            materialized = transfer_object
                ? transfer_parameter_object(
                    want, arg, move_argument)
                : abi_source_address(want, arg, "cabi_arg");
            if (materialized.empty()) { return fail(); }
            for (const AbiPiece& piece : parameter.pieces) {
                std::string value = pack_abi_piece(materialized, piece);
                rendered_args.push_back(
                    abi_piece_ir_type(piece) + " " + value);
            }
            return true;
        }
        }
        return false;
    }

    CodeGenerator::ExprValue CodeGenerator::gen_expr(AST::Expression* expr) {
        if (expr == nullptr) {
            return ExprValue{};
        }
        if (dynamic_cast<AST::ReflectExpression*>(expr) != nullptr) {
            ExprValue result;
            result.type = AST::Type::make_reflect();
            return result;
        }
        {
            ExprValue operator_value;
            if (gen_operator_call(expr, operator_value)) {
                return operator_value;
            }
        }

        if (auto* assign = dynamic_cast<AST::AssignmentExpression*>(expr)) {
            ExprValue left;
            std::string assigned_value;
            left.type = resolved_type(assign->left.get());
            left.address = gen_address(assign->left.get());
            left.is_lvalue = !left.address.empty();
            if (left.address.empty()) {
                left = gen_expr(assign->left.get());
            }
            if (left.address.empty()) { return ExprValue{}; }

            const bool prefer_move =
                assign->op == AST::AssignmentExpression::Operator::Assign &&
                lifecycle_transfer::is_move_source(assign->right.get());

            if (assign->op == AST::AssignmentExpression::Operator::Assign) {
                AST::Expression* source_expr = assign->right.get();

                if (auto* cm = dynamic_cast<AST::PrimaryExpression*>(source_expr)) {
                    if (cm->kind == AST::PrimaryExpression::Kind::CopyMove) {
                        source_expr = cm->paren_expr.get();
                    }
                }

                if (left.type.is_struct_or_union() && source_expr != nullptr) {
                    std::string source_address = operand_address(source_expr);
                    if (!source_address.empty()) {
                        if (prefer_move) {
                            emit_memberwise_move(left.type, left.address, source_address, true);
                        } else {
                            emit_memberwise_copy(left.type, left.address, source_address, true);
                        }
                        ExprValue result;
                        result.type = left.type;
                        result.address = left.address;
                        return result;
                    }
                }
            }

            ExprValue right = gen_expr(assign->right.get());

            if (assign->op == AST::AssignmentExpression::Operator::Assign) {
                assigned_value = emit_aggregate_assign(
                    left.address, left.type, right, true, prefer_move);
            } else {
                std::string old_value = new_temp("old");
                std::string type_text = llvm_type(left.type);
                emit_line(old_value + " = load " + type_text + ", ptr " + left.address);
                std::string right_value = right.value;
                AST::Type rhs_type = right.type;

                if (left.type.kind == TypeKind::Pointer && rhs_type.is_integer()) {
                    std::string idx64 = convert_value(right_value, rhs_type, Type::make_int());
                    std::string idx = new_temp("pari");
                    emit_line(idx + " = sext i32 " + idx64 + " to i64");
                    std::string pointee_type = left.type.pointee_type ? llvm_type(*left.type.pointee_type) : "i8";
                    std::string result = new_temp("parr");
                    if (assign->op == AST::AssignmentExpression::Operator::MinusAssign) {
                        std::string neg = new_temp("neg");
                        emit_line(neg + " = sub i64 0, " + idx);
                        emit_line(result + " = getelementptr " + pointee_type +
                            ", ptr " + old_value + ", i64 " + neg);
                    } else {
                        emit_line(result + " = getelementptr " + pointee_type +
                            ", ptr " + old_value + ", i64 " + idx);
                    }
                    emit_line("store ptr " + result + ", ptr " + left.address);
                    assigned_value = result;
                } else {
                    std::string result = new_temp("cmpd");
                    std::string type_text2 = llvm_type(left.type);
                    AST::Type op_type = left.type;

                    if (left.type.is_integer() &&
                        left.type.integer_bit_width() <= 8) {
                        op_type = Type::make_int();
                    }

                    std::string lv = convert_value(old_value, left.type, op_type);
                    std::string rv = convert_value(right_value, rhs_type, op_type);
                    std::string opcode;
                    std::string ir_type = llvm_type(op_type);
                    bool applied = true;

                    if (op_type.kind == TypeKind::Float || op_type.kind == TypeKind::Double) {
                        if (assign->op == AST::AssignmentExpression::Operator::PlusAssign) {
                            opcode = "fadd";
                        } else if (assign->op == AST::AssignmentExpression::Operator::MinusAssign) {
                            opcode = "fsub";
                        } else if (assign->op == AST::AssignmentExpression::Operator::StarAssign) {
                            opcode = "fmul";
                        } else if (assign->op == AST::AssignmentExpression::Operator::SlashAssign) {
                            opcode = "fdiv";
                        } else {
                            applied = false;
                        }
                    } else {
                        switch (assign->op) {
                        case AST::AssignmentExpression::Operator::PlusAssign:
                            opcode = "add"; break;
                        case AST::AssignmentExpression::Operator::MinusAssign:
                            opcode = "sub"; break;
                        case AST::AssignmentExpression::Operator::StarAssign:
                            opcode = "mul"; break;
                        case AST::AssignmentExpression::Operator::SlashAssign:
                            opcode = left.type.is_unsigned_integer() ? "udiv" : "sdiv";
                            break;
                        case AST::AssignmentExpression::Operator::PercentAssign:
                            opcode = left.type.is_unsigned_integer() ? "urem" : "srem";
                            break;
                        case AST::AssignmentExpression::Operator::AndAssign:
                            opcode = "and"; break;
                        case AST::AssignmentExpression::Operator::OrAssign:
                            opcode = "or"; break;
                        case AST::AssignmentExpression::Operator::XorAssign:
                            opcode = "xor"; break;
                        case AST::AssignmentExpression::Operator::ShiftLeftAssign:
                            opcode = "shl"; break;
                        case AST::AssignmentExpression::Operator::ShiftRightAssign:
                            opcode = left.type.is_unsigned_integer() ? "lshr" : "ashr";
                            break;
                        default:
                            applied = false;
                            break;
                        }
                    }

                    if (applied) {
                        emit_line(result + " = " + opcode + " " + ir_type + " " +
                            lv + ", " + rv);
                    }

                    std::string converted = convert_value(result, op_type, left.type);
                    emit_line("store " + type_text2 + " " + converted + ", ptr " + left.address);
                    assigned_value = converted;
                }
            }

            ExprValue result;
            result.type = resolved_type(expr);
            result.address = left.address;
            result.value = assigned_value;
            return result;
        }

        if (auto* paren = dynamic_cast<AST::PrimaryExpression*>(expr)) {
            return gen_primary(paren);
        }

        if (auto* unary = dynamic_cast<AST::UnaryExpression*>(expr)) {
            return gen_unary(unary);
        }

        if (auto* post = dynamic_cast<AST::PostfixExpression*>(expr)) {
            return gen_postfix(post);
        }

        if (auto* logical = dynamic_cast<AST::LogicalOrExpression*>(expr)) {
            ExprValue left = gen_expr(logical->left.get());
            std::string left_i1 = truth_condition(left.value, left.type);
            std::string eval_label = new_label("oreval");
            std::string true_label = new_label("ortrue");
            std::string end_label = new_label("orend");
            emit_line("br i1 " + left_i1 + ", label %" + true_label +
                ", label %" + eval_label);

            start_block(eval_label);
            ExprValue right = gen_expr(logical->right.get());
            std::string rhs_i1 = truth_condition(right.value, right.type);
            std::string rhs_block = current_label_.empty() ? eval_label : current_label_;
            emit_line("br label %" + end_label);

            start_block(true_label);
            emit_line("br label %" + end_label);

            start_block(end_label);
            ExprValue result;
            result.type = Type::make_bool();
            std::string boolean = new_temp("or_result");
            emit_line(boolean + " = phi i1 [ true, %" + true_label +
                " ], [ " + rhs_i1 + ", %" + rhs_block + " ]");
            result.value = new_temp("or_bool");
            emit_line(result.value + " = zext i1 " + boolean + " to i8");
            return result;
        }

        if (auto* logical_and = dynamic_cast<AST::LogicalAndExpression*>(expr)) {
            ExprValue left = gen_expr(logical_and->left.get());
            std::string left_i1 = truth_condition(left.value, left.type);
            std::string eval_label = new_label("andeval");
            std::string false_label = new_label("andfalse");
            std::string end_label = new_label("andend");
            emit_line("br i1 " + left_i1 + ", label %" + eval_label +
                ", label %" + false_label);

            start_block(eval_label);
            ExprValue right = gen_expr(logical_and->right.get());
            std::string rhs_i1 = truth_condition(right.value, right.type);
            std::string rhs_block = current_label_.empty() ? eval_label : current_label_;
            emit_line("br label %" + end_label);

            start_block(false_label);
            emit_line("br label %" + end_label);

            start_block(end_label);
            ExprValue result;
            result.type = Type::make_bool();
            std::string boolean = new_temp("and_result");
            emit_line(boolean + " = phi i1 [ false, %" + false_label +
                " ], [ " + rhs_i1 + ", %" + rhs_block + " ]");
            result.value = new_temp("and_bool");
            emit_line(result.value + " = zext i1 " + boolean + " to i8");
            return result;
        }

        if (auto* comp = dynamic_cast<AST::ComparisonExpression*>(expr)) {
            ExprValue l = gen_expr(comp->left.get());
            ExprValue r = gen_expr(comp->right.get());
            std::string cmp = "icmp ";
            if (l.type.kind == TypeKind::Float || r.type.kind == TypeKind::Float ||
                l.type.kind == TypeKind::Double || r.type.kind == TypeKind::Double) {
                AST::Type common = (l.type.kind == TypeKind::Double || r.type.kind == TypeKind::Double)
                    ? Type::make_double() : Type::make_float();
                std::string lv = convert_value(l.value, l.type, common);
                std::string rv = convert_value(r.value, r.type, common);
                cmp = "fcmp ";
                cmp += (common.kind == TypeKind::Double ? "double " : "float ");
                std::string op;
                switch (comp->op) {
                case AST::ComparisonExpression::Operator::Equal: op = "oeq"; break;
                case AST::ComparisonExpression::Operator::NotEqual: op = "une"; break;
                case AST::ComparisonExpression::Operator::Greater: op = "ogt"; break;
                case AST::ComparisonExpression::Operator::Less: op = "olt"; break;
                case AST::ComparisonExpression::Operator::GreaterEqual: op = "oge"; break;
                case AST::ComparisonExpression::Operator::LessEqual: op = "ole"; break;
                }
                std::string t = new_temp("fcmp");
                emit_line(t + " = fcmp " + op + " " + (common.kind == TypeKind::Double ? "double" : "float") +
                    " " + lv + ", " + rv);
                ExprValue result;
                result.type = Type::make_bool();
                result.value = new_temp("bool");
                emit_line(result.value + " = zext i1 " + t + " to i8");
                return result;
            }

            bool left_is_address = l.type.kind == TypeKind::Pointer ||
                l.type.kind == TypeKind::Function;
            bool right_is_address = r.type.kind == TypeKind::Pointer ||
                r.type.kind == TypeKind::Function;
            if (left_is_address && right_is_address) {
                std::string op;
                switch (comp->op) {
                case AST::ComparisonExpression::Operator::Equal: op = "eq"; break;
                case AST::ComparisonExpression::Operator::NotEqual: op = "ne"; break;
                case AST::ComparisonExpression::Operator::Greater: op = "ugt"; break;
                case AST::ComparisonExpression::Operator::Less: op = "ult"; break;
                case AST::ComparisonExpression::Operator::GreaterEqual: op = "uge"; break;
                case AST::ComparisonExpression::Operator::LessEqual: op = "ule"; break;
                }
                std::string t = new_temp("ptrcmp");
                emit_line(t + " = icmp " + op + " ptr " + l.value + ", " + r.value);
                ExprValue result;
                result.type = Type::make_bool();
                result.value = new_temp("bool");
                emit_line(result.value + " = zext i1 " + t + " to i8");
                return result;
            }
            if (left_is_address || right_is_address) {
                std::string lv;
                std::string rv;

                if (left_is_address) {
                    lv = new_temp("ptrtoint_l");
                    emit_line(lv + " = ptrtoint ptr " + l.value + " to i64");
                } else {
                    lv = to_i64_value(l.value, l.type);
                }

                if (right_is_address) {
                    rv = new_temp("ptrtoint_r");
                    emit_line(rv + " = ptrtoint ptr " + r.value + " to i64");
                } else {
                    rv = to_i64_value(r.value, r.type);
                }

                std::string op;
                switch (comp->op) {
                case AST::ComparisonExpression::Operator::Equal: op = "eq"; break;
                case AST::ComparisonExpression::Operator::NotEqual: op = "ne"; break;
                case AST::ComparisonExpression::Operator::Greater: op = "sgt"; break;
                case AST::ComparisonExpression::Operator::Less: op = "slt"; break;
                case AST::ComparisonExpression::Operator::GreaterEqual: op = "sge"; break;
                case AST::ComparisonExpression::Operator::LessEqual: op = "sle"; break;
                }
                std::string t = new_temp("icmp");
                emit_line(t + " = icmp " + op + " i64 " + lv + ", " + rv);
                ExprValue result;
                result.type = Type::make_bool();
                result.value = new_temp("bool");
                emit_line(result.value + " = zext i1 " + t + " to i8");
                return result;
            }

            AST::Type common = Type::make_int();
            if (l.type.integer_bit_width() > 0 && r.type.integer_bit_width() > 0) {
                common = (l.type.promotion_rank() >= r.type.promotion_rank())
                    ? l.type : r.type;
                if (common.integer_bit_width() == 8) {
                    common = Type::make_int();
                }
            }

            if (common.kind == TypeKind::Float || common.kind == TypeKind::Double) {
                return ExprValue{};
            }

            std::string lv = convert_value(l.value, l.type, common);
            std::string rv = convert_value(r.value, r.type, common);
            const char* prefix = common.is_unsigned_integer() ? "u" : "s";
            std::string op;

            switch (comp->op) {
            case AST::ComparisonExpression::Operator::Equal: op = "eq"; break;
            case AST::ComparisonExpression::Operator::NotEqual: op = "ne"; break;
            case AST::ComparisonExpression::Operator::Greater: op = std::string(prefix) + "gt"; break;
            case AST::ComparisonExpression::Operator::Less: op = std::string(prefix) + "lt"; break;
            case AST::ComparisonExpression::Operator::GreaterEqual: op = std::string(prefix) + "ge"; break;
            case AST::ComparisonExpression::Operator::LessEqual: op = std::string(prefix) + "le"; break;
            }

            std::string t = new_temp("icmp");
            emit_line(t + " = icmp " + op + " " + llvm_type(common) + " " + lv + ", " + rv);
            ExprValue result;
            result.type = Type::make_bool();
            result.value = new_temp("bool");
            emit_line(result.value + " = zext i1 " + t + " to i8");
            return result;
        }

        if (auto* bit = dynamic_cast<AST::BitwiseExpression*>(expr)) {
            ExprValue l = gen_expr(bit->left.get());
            ExprValue r = gen_expr(bit->right.get());
            ExprValue v;
            v.type = resolved_type(expr);

            if (!l.type.is_integer() || !r.type.is_integer()) {
                return v;
            }

            AST::Type work = v.type.is_integer() ? v.type : Type::make_int();
            if (work.integer_bit_width() == 8) {
                work = Type::make_int();
            }

            std::string ir_type = llvm_type(work);
            std::string lv = convert_value(l.value, l.type, work);
            std::string rv = convert_value(r.value, r.type, work);
            std::string opcode = "and";
            if (bit->op == AST::BitwiseExpression::Operator::Xor) {
                opcode = "xor";
            } else if (bit->op == AST::BitwiseExpression::Operator::Or) {
                opcode = "or";
            }
            std::string tmp = new_temp("bitop");
            emit_line(tmp + " = " + opcode + " " + ir_type + " " + lv + ", " + rv);
            v.value = convert_value(tmp, work, v.type);
            return v;
        }

        if (auto* shift = dynamic_cast<AST::ShiftExpression*>(expr)) {
            ExprValue l = gen_expr(shift->left.get());
            ExprValue r = gen_expr(shift->right.get());
            ExprValue v;
            v.type = resolved_type(expr);

            if (!l.type.is_integer() || !r.type.is_integer()) {
                return v;
            }

            AST::Type work = v.type.is_integer() ? v.type : Type::make_int();
            if (work.integer_bit_width() == 8) {
                work = Type::make_int();
            }

            const bool unsigned_shift = v.type.is_unsigned_integer();
            std::string opcode;

            if (shift->op == AST::ShiftExpression::Operator::Left) {
                opcode = "shl";
            } else {
                opcode = unsigned_shift ? "lshr" : "ashr";
            }
            std::string ir_type = llvm_type(work);
            std::string lv = convert_value(l.value, l.type, work);
            std::string rv = convert_value(r.value, r.type, work);
            std::string tmp = new_temp("shiftop");
            emit_line(tmp + " = " + opcode + " " + ir_type + " " + lv + ", " + rv);
            v.value = convert_value(tmp, work, v.type);
            return v;
        }

        if (auto* cond = dynamic_cast<AST::ConditionalExpression*>(expr)) {
            ExprValue v;
            v.type = resolved_type(expr);

            ExprValue condition = gen_expr(cond->condition.get());
            std::string predicate = truth_condition(condition.value, condition.type);
            const bool scalar_result = v.type.is_scalar();
            std::string slot;
            if (!scalar_result) {
                slot = emit_alloca(llvm_type(v.type), "cond_slot");
            }

            std::string then_label = new_label("condthen");
            std::string else_label = new_label("condelse");
            std::string end_label = new_label("condend");
            emit_line("br i1 " + predicate + ", label %" + then_label +
                ", label %" + else_label);
            start_block(then_label);
            ExprValue taken = gen_expr(cond->then_expr.get());
            std::string taken_value;
            std::string taken_block;
            if (scalar_result) {
                taken_value = convert_value(taken.value, taken.type, v.type);
                taken_block = current_label_;
            } else {
                emit_aggregate_assign(slot, v.type, taken);
            }
            emit_line("br label %" + end_label);
            start_block(else_label);
            ExprValue alternative = gen_expr(cond->else_expr.get());
            std::string alternative_value;
            std::string alternative_block;
            if (scalar_result) {
                alternative_value = convert_value(
                    alternative.value, alternative.type, v.type);
                alternative_block = current_label_;
            } else {
                emit_aggregate_assign(slot, v.type, alternative);
            }
            emit_line("br label %" + end_label);
            start_block(end_label);

            if (scalar_result) {
                v.value = new_temp("condval");
                emit_line(v.value + " = phi " + llvm_type(v.type) + " [ " +
                    taken_value + ", %" + taken_block + " ], [ " +
                    alternative_value + ", %" + alternative_block + " ]");
                return v;
            }

            v.address = slot;

            if (v.type.kind == TypeKind::String) {
                v.owned_string = slot;
            } else if (type_needs_cleanup(v.type)) {
                CleanupRecord record;
                record.type = v.type;
                record.address = slot;
                statement_temporaries_.push_back(record);
            }

            if (v.type.is_aggregate()) {
                return v;
            }

            v.value = new_temp("condval");
            emit_line(v.value + " = load " + llvm_type(v.type) + ", ptr " + slot);
            return v;
        }

        if (auto* add = dynamic_cast<AST::AdditiveExpression*>(expr)) {
            AST::Type result_type = resolved_type(expr);
            if (result_type.kind == TypeKind::String) {
                return gen_binary_string_plus(add->left.get(), add->right.get());
            }
            ExprValue l = gen_expr(add->left.get());
            ExprValue r = gen_expr(add->right.get());

            if (l.type.kind == TypeKind::Pointer || r.type.kind == TypeKind::Pointer) {
                bool left_ptr = l.type.kind == TypeKind::Pointer;
                AST::Type ptr_type = left_ptr ? l.type : r.type;
                std::string pointee_ir = ptr_type.pointee_type ? llvm_type(*ptr_type.pointee_type) : "i8";
                std::string base_ptr = left_ptr ? l.value : r.value;
                std::string out = new_temp("ptrmath");

                if (add->op == AST::AdditiveExpression::Operator::Minus &&
                    l.type.kind == TypeKind::Pointer && r.type.kind == TypeKind::Pointer) {
                    std::string ia = new_temp("pia");
                    std::string ib = new_temp("pib");
                    emit_line(ia + " = ptrtoint ptr " + l.value + " to i64");
                    emit_line(ib + " = ptrtoint ptr " + r.value + " to i64");
                    std::string diff = new_temp("pd");
                    emit_line(diff + " = sub i64 " + ia + ", " + ib);
                    std::size_t elem_size = ptr_type.pointee_type ? type_size(*ptr_type.pointee_type) : 1u;
                    out = new_temp("ptrsub");
                    emit_line(out + " = sdiv exact i64 " + diff + ", " +
                        std::to_string(elem_size));
                    std::string truncated = new_temp("ptrsubint");
                    emit_line(truncated + " = trunc i64 " + out + " to i32");
                    out = truncated;
                    ExprValue v;
                    v.type = result_type;
                    v.value = out;
                    return v;
                }

                AST::Type int_type = left_ptr ? r.type : l.type;
                std::string int_val = left_ptr ? r.value : l.value;
                std::string idx = to_i64_value(int_val, int_type);

                if (add->op == AST::AdditiveExpression::Operator::Plus) {
                    emit_line(out + " = getelementptr " + pointee_ir +
                        ", ptr " + base_ptr + ", i64 " + idx);
                } else {
                    std::string neg = new_temp("negi");
                    emit_line(neg + " = sub i64 0, " + idx);
                    emit_line(out + " = getelementptr " + pointee_ir +
                        ", ptr " + base_ptr + ", i64 " + neg);
                }
                ExprValue v;
                v.type = result_type;
                v.value = out;
                return v;
            }

            AST::Type common = result_type;
            std::string opcode;
            std::string lv = convert_value(l.value, l.type, common);
            std::string rv = convert_value(r.value, r.type, common);
            std::string ir_type = llvm_type(common);

            if (common.kind == TypeKind::Float || common.kind == TypeKind::Double) {
                opcode = add->op == AST::AdditiveExpression::Operator::Plus ? "fadd" : "fsub";
            } else {
                if (common.integer_bit_width() == 8) {
                    common = Type::make_int();
                }
                AST::Type wide = common;
                lv = convert_value(l.value, l.type, wide);
                rv = convert_value(r.value, r.type, wide);
                ir_type = llvm_type(wide);
                opcode = add->op == AST::AdditiveExpression::Operator::Plus ? "add" : "sub";
            }

            std::string tmp = new_temp("arith");
            emit_line(tmp + " = " + opcode + " " + ir_type + " " + lv + ", " + rv);
            ExprValue v;
            v.type = result_type;
            v.value = convert_value(tmp, common, result_type);
            return v;
        }

        if (auto* mul = dynamic_cast<AST::MultiplicativeExpression*>(expr)) {
            ExprValue l = gen_expr(mul->left.get());
            ExprValue r = gen_expr(mul->right.get());
            AST::Type result_type = resolved_type(expr);
            AST::Type common = result_type;
            std::string lv = convert_value(l.value, l.type, common);
            std::string rv = convert_value(r.value, r.type, common);
            std::string ir_type = llvm_type(common);
            std::string opcode;

            if (common.kind == TypeKind::Float || common.kind == TypeKind::Double) {
                opcode = mul->op == AST::MultiplicativeExpression::Operator::Multiply ? "fmul" : "fdiv";
            } else {
                if (common.integer_bit_width() == 8) {
                    common = Type::make_int();
                }
                AST::Type wide = common;
                lv = convert_value(l.value, l.type, wide);
                rv = convert_value(r.value, r.type, wide);
                ir_type = llvm_type(wide);
                const bool unsigned_op = result_type.is_unsigned_integer();
                switch (mul->op) {
                case AST::MultiplicativeExpression::Operator::Multiply: opcode = "mul"; break;
                case AST::MultiplicativeExpression::Operator::Divide:
                    opcode = unsigned_op ? "udiv" : "sdiv"; break;
                case AST::MultiplicativeExpression::Operator::Remainder:
                    opcode = unsigned_op ? "urem" : "srem"; break;
                }
            }

            std::string tmp = new_temp("mul");
            emit_line(tmp + " = " + opcode + " " + ir_type + " " + lv + ", " + rv);
            ExprValue v;
            v.type = result_type;
            v.value = convert_value(tmp, common, result_type);
            return v;
        }

        if (auto* pow = dynamic_cast<AST::PowerExpression*>(expr)) {
            ExprValue l = gen_expr(pow->left.get());
            ExprValue r = gen_expr(pow->right.get());
            AST::Type result_type = resolved_type(expr);

            if (result_type.is_integer() && l.type.is_integer() &&
                r.type.is_integer()) {
                AST::Type work_type = result_type;
                if (work_type.integer_bit_width() == 8) {
                    work_type = Type::make_int();
                }

                std::string work_ir = llvm_type(work_type);
                std::string base = convert_value(l.value, l.type, work_type);
                std::string initial_accumulator = convert_value(
                    "1", Type::make_int(), work_type);
                std::string exponent = to_i64_value(r.value, r.type);
                std::string cond_label = new_label("powcond");
                std::string body_label = new_label("powbody");
                std::string end_label = new_label("powend");
                std::string next_index = new_temp("pownext");
                std::string product = new_temp("powmul");
                std::string initial_block = current_label_;
                emit_line("br label %" + cond_label);
                start_block(cond_label);
                std::string index = new_temp("powi");
                emit_line(index + " = phi i64 [ 0, %" + initial_block +
                    " ], [ " + next_index + ", %" + body_label + " ]");
                std::string accumulator = new_temp("powaccv");
                emit_line(accumulator + " = phi " + work_ir + " [ " +
                    initial_accumulator + ", %" + initial_block + " ], [ " +
                    product + ", %" + body_label + " ]");
                std::string in_range = new_temp("powin");
                emit_line(in_range + " = icmp slt i64 " + index + ", " + exponent);
                emit_line("br i1 " + in_range + ", label %" + body_label +
                    ", label %" + end_label);
                start_block(body_label);
                emit_line(product + " = mul " + work_ir + " " +
                    accumulator + ", " + base);
                emit_line(next_index + " = add i64 " + index + ", 1");
                emit_line("br label %" + cond_label);
                start_block(end_label);
                ExprValue v;
                v.type = result_type;
                v.value = convert_value(accumulator, work_type, result_type);
                return v;
            }

            std::string ld = convert_value(l.value, l.type, Type::make_double());
            std::string rd = convert_value(r.value, r.type, Type::make_double());
            std::string tmp = new_temp("pow");
            emit_line(tmp + " = call double @llvm.pow.f64(double " + ld +
                ", double " + rd + ")");
            ExprValue v;
            v.type = result_type;
            v.value = convert_value(tmp, Type::make_double(), result_type);
            return v;
        }
        return ExprValue{};
    }

    std::string CodeGenerator::to_i64_value(const std::string& value, const AST::Type& type) {
        const int bits = type.integer_bit_width();

        if (bits > 0) {
            if (bits == 64) { return value; }
            std::string out = new_temp("int64");
            const char* from_ir = (bits == 32) ? "i32" :
                (bits == 16 ? "i16" : "i8");
            const char* opcode = type.is_unsigned_integer() ? "zext" : "sext";
            emit_line(out + " = " + opcode + " " + from_ir + " " + value + " to i64");
            return out;
        }

        if (type.kind == TypeKind::Float) {
            std::string out = new_temp("fptosi");
            emit_line(out + " = fptosi float " + value + " to i64");
            return out;
        }

        if (type.kind == TypeKind::Double) {
            std::string out = new_temp("fptosi");
            emit_line(out + " = fptosi double " + value + " to i64");
            return out;
        }
        return value;
    }

    std::string CodeGenerator::convert_value(const std::string& value,
        const AST::Type& from, const AST::Type& to) {
        AST::Type from_type = from;
        AST::Type to_type = to;
        from_type.is_const = false;
        to_type.is_const = false;

        if (from_type == to_type) { return value; }

        auto int_ir = [](int bits) -> const char* {
            switch (bits) {
            case 64: return "i64";
            case 32: return "i32";
            case 16: return "i16";
            default: return "i8";
            }
        };

        if (from.kind == TypeKind::Array &&
            (to.kind == TypeKind::Pointer || to.kind == TypeKind::Function)) {
            return value;
        }

        if (from.kind == TypeKind::Pointer || from.kind == TypeKind::Function) {
            if (to.kind == TypeKind::Pointer || to.kind == TypeKind::Function) {
                return value;
            }

            if (to.kind == TypeKind::String || to.is_struct_or_union() ||
                to.kind == TypeKind::Array) {
                return "zeroinitializer";
            }

            const int to_bits = to.integer_bit_width();
            if (to_bits > 0) {
                std::string converted = new_temp("ptrtoint");
                emit_line(converted + " = ptrtoint ptr " + value + " to " +
                    int_ir(to_bits));
                return converted;
            }
            if (to.kind == TypeKind::Float || to.kind == TypeKind::Double) {
                std::string converted = new_temp("ptrtoint");
                emit_line(converted + " = ptrtoint ptr " + value + " to i64");
                std::string result = new_temp("cast");
                emit_line(result + " = sitofp i64 " + converted + " to " +
                    (to.kind == TypeKind::Float ? "float" : "double"));
                return result;
            }
            return value;
        }
        if (to.kind == TypeKind::Pointer || to.kind == TypeKind::Function) {
            std::string out = new_temp("inttoptr");
            const int from_bits = from.integer_bit_width();
            if (from_bits > 0) {
                emit_line(out + " = inttoptr " + int_ir(from_bits) + " " + value +
                    " to ptr");
            } else {
                emit_line(out + " = inttoptr i64 0 to ptr");
            }
            return out;
        }
        std::string tmp = new_temp("cast");
        if (to.kind == TypeKind::Bool) {
            std::string truth = new_temp("tobool");

            if (from.kind == TypeKind::Float || from.kind == TypeKind::Double) {
                emit_line(truth + " = fcmp une " +
                    std::string(from.kind == TypeKind::Float ? "float" : "double") + " " +
                    value + ", 0.0");
            } else if (from.kind == TypeKind::Pointer || from.kind == TypeKind::Function) {
                emit_line(truth + " = icmp ne ptr " + value + ", null");
            } else {
                const int bits = from.integer_bit_width();
                if (bits <= 0) { return value; }
                emit_line(truth + " = icmp ne " + std::string(int_ir(bits)) + " " +
                    value + ", 0");
            }

            emit_line(tmp + " = zext i1 " + truth + " to i8");
            return tmp;
        }
        if (to.kind == TypeKind::Float) {
            if (from.kind == TypeKind::Double) {
                emit_line(tmp + " = fptrunc double " + value + " to float");
                return tmp;
            } else if (from.integer_bit_width() > 0) {
                const bool unsigned_from = from.is_unsigned_integer();
                emit_line(tmp + std::string(" = ") + (unsigned_from ? "uitofp " : "sitofp ") +
                    int_ir(from.integer_bit_width()) + " " + value + " to float");
                return tmp;
            }
            return value;
        }
        if (to.kind == TypeKind::Double) {
            if (from.kind == TypeKind::Float) {
                emit_line(tmp + " = fpext float " + value + " to double");
                return tmp;
            } else if (from.integer_bit_width() > 0) {
                const bool unsigned_from = from.is_unsigned_integer();
                emit_line(tmp + std::string(" = ") + (unsigned_from ? "uitofp " : "sitofp ") +
                    int_ir(from.integer_bit_width()) + " " + value + " to double");
                return tmp;
            }
            return value;
        }
        if (from.kind == TypeKind::Float || from.kind == TypeKind::Double) {
            const int to_bits = to.integer_bit_width();
            if (to_bits <= 0) { return value; }
            const bool unsigned_to = to.is_unsigned_integer();
            emit_line(tmp + std::string(" = ") + (unsigned_to ? "fptoui " : "fptosi ") +
                (from.kind == TypeKind::Float ? "float" : "double") + " " + value +
                " to " + int_ir(to_bits));
            return tmp;
        }
        const int from_bits = from.integer_bit_width();
        const int to_bits = to.integer_bit_width();
        if (from_bits <= 0 || to_bits <= 0) { return value; }
        if (from_bits == to_bits) { return value; }
        const char* from_ir = int_ir(from_bits);
        const char* to_ir = int_ir(to_bits);
        if (from_bits < to_bits) {
            const char* opcode = from.is_unsigned_integer() ? "zext" : "sext";
            emit_line(tmp + " = " + opcode + " " + from_ir + " " + value + " to " + to_ir);
        } else {
            emit_line(tmp + " = trunc " + from_ir + " " + value + " to " + to_ir);
        }
        return tmp;
    }

    std::string CodeGenerator::truth_condition(const std::string& value, const AST::Type& type) {
        if (type.kind == TypeKind::Bool) {
            std::string tmp = new_temp("cond");
            emit_line(tmp + " = icmp ne i8 " + value + ", 0");
            return tmp;
        }
        if (type.integer_bit_width() > 0) {
            std::string tmp = new_temp("cond");
            const int bits = type.integer_bit_width();
            emit_line(tmp + " = icmp ne " + std::string(bits == 64 ? "i64" :
                (bits == 32 ? "i32" : (bits == 16 ? "i16" : "i8"))) +
                " " + value + ", 0");
            return tmp;
        }
        if (type.kind == TypeKind::Float) {
            std::string tmp = new_temp("cond");
            emit_line(tmp + " = fcmp une float " + value + ", 0.0");
            return tmp;
        }

        if (type.kind == TypeKind::Double) {
            std::string tmp = new_temp("cond");
            emit_line(tmp + " = fcmp une double " + value + ", 0.0");
            return tmp;
        }

        if (type.kind == TypeKind::Pointer || type.kind == TypeKind::Function) {
            std::string tmp = new_temp("cond");
            emit_line(tmp + " = icmp ne ptr " + value + ", null");
            return tmp;
        }
        return "true";
    }

    std::string CodeGenerator::equality_predicate(const ExprValue& left,
        const ExprValue& right) {
        const AST::Type ltype = left.type;
        const AST::Type rtype = right.type;

        if (ltype.kind == TypeKind::Float || ltype.kind == TypeKind::Double ||
            rtype.kind == TypeKind::Float || rtype.kind == TypeKind::Double) {
            const AST::Type common = (ltype.kind == TypeKind::Double ||
                rtype.kind == TypeKind::Double)
                ? AST::Type::make_double() : AST::Type::make_float();
            const std::string lv = convert_value(left.value, ltype, common);
            const std::string rv = convert_value(right.value, rtype, common);
            std::string result = new_temp("fcmp");
            emit_line(result + " = fcmp oeq " +
                std::string(common.kind == TypeKind::Double ? "double" : "float") +
                " " + lv + ", " + rv);
            return result;
        }

        const bool left_address = ltype.kind == TypeKind::Pointer ||
            ltype.kind == TypeKind::Function;
        const bool right_address = rtype.kind == TypeKind::Pointer ||
            rtype.kind == TypeKind::Function;

        if (left_address && right_address) {
            std::string result = new_temp("ptrcmp");
            emit_line(result + " = icmp eq ptr " + left.value + ", " + right.value);
            return result;
        }

        if (left_address || right_address) {
            std::string lv;
            std::string rv;

            if (left_address) {
                lv = new_temp("ptrtoint_l");
                emit_line(lv + " = ptrtoint ptr " + left.value + " to i64");
            } else {
                lv = to_i64_value(left.value, ltype);
            }

            if (right_address) {
                rv = new_temp("ptrtoint_r");
                emit_line(rv + " = ptrtoint ptr " + right.value + " to i64");
            } else {
                rv = to_i64_value(right.value, rtype);
            }

            std::string result = new_temp("icmp");
            emit_line(result + " = icmp eq i64 " + lv + ", " + rv);
            return result;
        }

        AST::Type common = AST::Type::make_int();
        if (ltype.integer_bit_width() > 0 && rtype.integer_bit_width() > 0) {
            common = (ltype.promotion_rank() >= rtype.promotion_rank())
                ? ltype : rtype;
            if (common.integer_bit_width() == 8) {
                common = AST::Type::make_int();
            }
        }

        const std::string lv = convert_value(left.value, ltype, common);
        const std::string rv = convert_value(right.value, rtype, common);
        std::string result = new_temp("icmp");
        emit_line(result + " = icmp eq " + llvm_type(common) + " " + lv + ", " + rv);
        return result;
    }

    CodeGenerator::ExprValue CodeGenerator::gen_primary(AST::PrimaryExpression* expr) {
        ExprValue out;
        out.type = resolved_type(expr);

        if (expr->is_layout_type) {
            if (diagnostics_ != nullptr) {
                diagnostics_->report_error(expr->location, ErrorCode::InvalidTypeCast,
                    "type name cannot be used as a value");
            }
            return out;
        }

        switch (expr->kind) {
        case AST::PrimaryExpression::Kind::Literal: {
            switch (expr->literal_token.type) {
            case TokenType::IntegerLiteral: {
                std::string_view lexeme =
                    AST::Type::strip_integer_suffix(expr->literal_token.lexeme);
                int base = 10;
                if (lexeme.size() > 2 && lexeme[0] == '0' &&
                    (lexeme[1] == 'x' || lexeme[1] == 'X')) {
                    base = 16;
                    lexeme = lexeme.substr(2);
                } else if (lexeme.size() > 1 && lexeme[0] == '0') {
                    base = 8;
                    lexeme = lexeme.substr(1);
                }

                long long value = 0;
                auto res = std::from_chars(lexeme.data(), lexeme.data() + lexeme.size(),
                    value, base);
                if (res.ec == std::errc()) {
                    out.value = std::to_string(value);
                } else {
                    unsigned long long uvalue = 0;
                    auto ures = std::from_chars(lexeme.data(),
                        lexeme.data() + lexeme.size(), uvalue, base);
                    out.value = (ures.ec == std::errc())
                        ? std::to_string(uvalue)
                        : "0";
                }
                break;
            }
            case TokenType::FloatLiteral: {
                std::string text = std::string(expr->literal_token.lexeme);
                bool single_precision = false;
                if (!text.empty() && (text.back() == 'f' || text.back() == 'F')) {
                    text.pop_back();
                    single_precision = true;
                }

                double d = std::strtod(text.c_str(), nullptr);
                if (single_precision || resolved_type(expr).kind == TypeKind::Float) {
                    d = static_cast<double>(static_cast<float>(d));
                }

                out.value = llvm_float_constant_text(
                    AST::Type::format_source_double(d));
                break;
            }
            case TokenType::CharLiteral: {
                std::string bytes;
                literal::decode_escaped_bytes(
                    expr->literal_token.lexeme, '\'', true, bytes);
                out.value = std::to_string(static_cast<int>(static_cast<unsigned char>(
                    bytes.empty() ? '\0' : bytes[0])));
                break;
            }
            case TokenType::BoolLiteral:
                out.value = expr->literal_token.lexeme == "true" ? "1" : "0";
                break;
            case TokenType::StringLiteral: {
                std::string type_text = llvm_type(Type::make_string());
                std::string temp = emit_alloca(type_text, "stringtemp");
                std::string bytes;
                literal::decode_escaped_bytes(
                    expr->literal_token.lexeme, '"', false, bytes);
                auto found = string_literal_ids_.find(bytes);
                std::string global;

                if (found != string_literal_ids_.end()) {
                    global = found->second;
                } else {
                    global = "str" + std::to_string(string_literals_.size());
                    string_literal_ids_[bytes] = global;
                    string_literals_.push_back({ bytes, global });
                }

                std::string ptr = new_temp("strdata");
                std::size_t array_len = bytes.empty() ? 1u : bytes.size();
                emit_line(ptr + " = getelementptr inbounds [" + std::to_string(array_len) +
                    " x i8], ptr @" + global + ", i64 0, i64 0");
                emit_line("call void @gallt_string_init(ptr " + temp +
                    ", ptr " + ptr + ", i64 " + std::to_string(bytes.size()) + ")");
                out.value = temp;
                out.owned_string = temp;
                break;
            }
            default:
                break;
            }
            return out;
        }
        case AST::PrimaryExpression::Kind::Identifier: {
            LocalInfo* local = lookup_local(expr->identifier);
            if (local != nullptr) {
                if (local->is_constant) {
                    out.type = local->type;
                    if (!local->address.empty()) {
                        out.address = local->address;
                        if (local->type.kind == TypeKind::Array &&
                            local->type.element_type) {
                            out.value = new_temp("constdecay");
                            emit_line(out.value + " = getelementptr inbounds " +
                                llvm_type(local->type) + ", ptr " + local->address +
                                ", i64 0, i64 0");
                            out.value_is_pointer_value = true;
                            return out;
                        }
                        out.is_lvalue = true;
                        out.value = new_temp("constload");
                        emit_line(out.value + " = load " + llvm_type(local->type) +
                            ", ptr " + local->address);
                        return out;
                    }
                    if (local->constant_expr != nullptr) {
                        return gen_expr(const_cast<AST::Expression*>(local->constant_expr));
                    }
                    out.value = local->constant_text;
                    return out;
                }

                out.is_lvalue = true;
                out.address = local->address;

                if (local->type.kind == TypeKind::Array) {
                    out.value = new_temp("arraydecay");
                    std::string elem_type = llvm_type(*local->type.element_type);
                    std::size_t n = local->type.array_size.value_or(0);
                    std::string array_type = "[" + std::to_string(n) + " x " + elem_type + "]";
                    emit_line(out.value + " = getelementptr inbounds " + array_type +
                        ", ptr " + local->address + ", i64 0, i64 0");
                    out.value_is_pointer_value = true;
                } else {
                    std::string type_text = llvm_type(local->type);
                    out.value = new_temp("load");
                    emit_line(out.value + " = load " + type_text + ", ptr " + local->address);
                }
                return out;
            }
            {
                std::string reference = function_address_reference_for(expr);
                if (reference.empty()) {
                    reference = function_address_reference(expr->identifier);
                }
                if (!reference.empty()) {
                    out.value = reference;
                    return out;
                }
            }
            return out;
        }
        case AST::PrimaryExpression::Kind::Parens:
            return gen_expr(expr->paren_expr.get());
        case AST::PrimaryExpression::Kind::Null:
            out.value = "null";
            return out;
        case AST::PrimaryExpression::Kind::Heap: {
            AST::Type alloc_type = expr->heap_type;
            require_lifecycle_functions(alloc_type);
            std::string count = "1";

            if (expr->heap_size) {
                ExprValue n = gen_expr(expr->heap_size.get());
                count = to_i64_value(n.value, n.type);
            }

            std::size_t elem_size = type_size(alloc_type);
            std::string total = new_temp("heapsize");
            emit_line(total + " = mul i64 " + count + ", " + std::to_string(elem_size));
            out.value = new_temp("heap");
            emit_line(out.value + " = call ptr @gallt_alloc_bytes(i64 " + total + ")");
            return out;
        }
        case AST::PrimaryExpression::Kind::Construct:
        case AST::PrimaryExpression::Kind::PlacementConstruct: {
            AST::Type constructed = expr->construct_type;
            require_lifecycle_functions(constructed);
            std::string storage;

            if (expr->kind == AST::PrimaryExpression::Kind::PlacementConstruct) {
                ExprValue target = gen_expr(expr->placement_target.get());
                storage = target.value;
            } else {
                std::size_t elem_size = type_size(constructed);
                storage = new_temp("construct");
                emit_line(storage + " = call ptr @gallt_alloc_bytes(i64 " +
                    std::to_string(elem_size) + ")");
            }

            out.type = AST::Type::make_pointer(std::make_shared<AST::Type>(constructed));
            out.value = storage;

            if (!expr->lowered_ctor.empty()) {
                std::string ctor_name = expr->lowered_ctor;
                const AST::FunctionDefinition* resolved_ctor = nullptr;
                if (auto resolved = resolved_functions_.find(expr);
                    resolved != resolved_functions_.end() && resolved->second != nullptr) {
                    ctor_name = resolved->second->name;
                    resolved_ctor = resolved->second;
                }
                std::vector<AST::Expression*> ctor_args;
                for (auto& arg : expr->construct_args) {
                    ctor_args.push_back(arg.get());
                }
                emit_constructor_call(storage, ctor_name, resolved_ctor,
                    std::move(ctor_args));
                return out;
            }

            AST::ArrayInitializer empty_init(expr->location,
                std::vector<std::unique_ptr<AST::Initializer>>{});
            emit_struct_brace_initialization(storage, constructed, &empty_init);
            return out;
        }
        case AST::PrimaryExpression::Kind::CopyMove: {
            AST::Type operand_type;
            std::string source_address = operand_address(expr->paren_expr.get(), &operand_type);
            if (source_address.empty() ||
                (!operand_type.is_struct_or_union() &&
                    operand_type.kind != AST::TypeKind::String)) {
                return gen_expr(expr->paren_expr.get());
            }

            std::string temp = emit_alloca(llvm_type(operand_type), "copy_move_temp");

            switch (expr->copy_move_kind) {
            case AST::PrimaryExpression::CopyMoveKind::Copy:
                emit_memberwise_copy(operand_type, temp, source_address, false);
                break;
            case AST::PrimaryExpression::CopyMoveKind::Move:
                emit_memberwise_move(operand_type, temp, source_address, false);
                break;
            case AST::PrimaryExpression::CopyMoveKind::DeepCopy:
                emit_deep_copy(operand_type, temp, source_address);
                break;
            case AST::PrimaryExpression::CopyMoveKind::ShallowCopy:
                emit_shallow_copy(operand_type, temp, source_address);
                break;
            }

            bool needs_cleanup = operand_type.kind == AST::TypeKind::String ||
                type_contains_string(operand_type);

            if (!needs_cleanup && operand_type.kind == AST::TypeKind::Struct) {
                const AST::StructDefinition* def =
                    lookup_struct_definition(operand_type.struct_name);
                needs_cleanup = def != nullptr && def->needs_destruction;
            }

            if (needs_cleanup && expr->copy_move_kind !=
                AST::PrimaryExpression::CopyMoveKind::ShallowCopy) {
                CleanupRecord record;
                record.type = operand_type;
                record.address = temp;
                statement_temporaries_.push_back(record);
            }

            out.type = operand_type;
            out.address = temp;
            out.ownership = expr->copy_move_kind ==
                AST::PrimaryExpression::CopyMoveKind::ShallowCopy
                ? ResourceOwnership::NonOwning
                : ResourceOwnership::Owning;
            return out;
        }
        case AST::PrimaryExpression::Kind::QualifiedName:
            return out;
        case AST::PrimaryExpression::Kind::NamespaceQualified:
            return out;
        }
        return out;
    }

    std::string CodeGenerator::gen_address(AST::Expression* expr) {
        if (auto* prim = dynamic_cast<AST::PrimaryExpression*>(expr)) {
            if (prim->kind == AST::PrimaryExpression::Kind::Identifier) {
                LocalInfo* local = lookup_local(prim->identifier);
                if (local != nullptr) {
                    return local->address;
                }
            }
            if (prim->kind == AST::PrimaryExpression::Kind::Parens && prim->paren_expr) {
                return gen_address(prim->paren_expr.get());
            }
            return std::string();
        }

        if (auto* unary = dynamic_cast<AST::UnaryExpression*>(expr)) {
            if (unary->op == AST::UnaryExpression::Operator::Dereference) {
                ExprValue p = gen_expr(unary->operand.get());
                return p.value;
            }
            return std::string();
        }

        if (auto* post = dynamic_cast<AST::PostfixExpression*>(expr)) {
            if (post->op == AST::PostfixExpression::Operator::Subscript) {
                std::string pack_name;
                if (pack_identifier_base(post->base.get(), pack_name)) {
                    const VariadicPackLocal* pack = find_variadic_local(pack_name);
                    if (pack != nullptr && post->subscript_expr != nullptr) {
                        ExprValue idx = gen_expr(post->subscript_expr.get());
                        std::string index_text = convert_value(idx.value, idx.type,
                            AST::Type::make_int());
                        return pack_element_address(*pack, index_text);
                    }
                }

                AST::Type base_type = resolved_type(post->base.get());
                ExprValue base;
                std::string elem_type;
                std::string base_pointer;

                if (base_type.kind == TypeKind::Array &&
                    base_type.element_type) {
                    elem_type = llvm_type(*base_type.element_type);
                    base_pointer = gen_address(post->base.get());
                    if (base_pointer.empty()) {
                        base = gen_expr(post->base.get());
                        if (base.value_is_pointer_value &&
                            !base.value.empty()) {
                            base_pointer = base.value;
                        } else if (materialize_value_view(base, "arraybase")) {
                            base_pointer = base.address;
                        } else {
                            if (diagnostics_ != nullptr) {
                                diagnostics_->report_error(post->location,
                                    ErrorCode::ExpressionSyntaxError,
                                    "array subscript base cannot be materialized");
                            }
                            return std::string();
                        }
                    }
                } else if (base_type.kind == TypeKind::Pointer &&
                    base_type.pointee_type) {
                    base = gen_expr(post->base.get());
                    elem_type = llvm_type(*base_type.pointee_type);
                    base_pointer = base.value;
                } else {
                    return std::string();
                }

                ExprValue idx = gen_expr(post->subscript_expr.get());
                std::string i64 = to_i64_value(idx.value, idx.type);
                if (base_pointer.empty() && base.value_is_pointer_value &&
                    !base.value.empty()) {
                    base_pointer = base.value;
                }
                if (base_pointer.empty()) {
                    if (materialize_value_view(base, "arraybase")) {
                        base_pointer = base.address;
                    } else {
                        if (diagnostics_ != nullptr) {
                            diagnostics_->report_error(post->location,
                                ErrorCode::ExpressionSyntaxError,
                                "array subscript base cannot be materialized");
                        }
                        return std::string();
                    }
                }
                std::string ptr = new_temp("indexptr");
                emit_line(ptr + " = getelementptr " + elem_type +
                    ", ptr " + base_pointer + ", i64 " + i64);
                return ptr;
            }

            if (post->op == AST::PostfixExpression::Operator::Dot ||
                post->op == AST::PostfixExpression::Operator::Arrow) {
                ExprValue base;
                bool operator_arrow = false;

                if (post->op == AST::PostfixExpression::Operator::Arrow) {
                    auto arrow_it = resolved_operators_.find(post->base.get());
                    if (arrow_it != resolved_operators_.end() &&
                        arrow_it->second != nullptr) {
                        std::vector<AST::Expression*> arrow_arguments = {
                            post->base.get()
                        };
                        ExprValue arrow_result = emit_operator_invocation(
                            arrow_it->second, arrow_arguments, false, post->location);
                        if (arrow_result.type.kind == TypeKind::Pointer) {
                            base = arrow_result;
                            operator_arrow = true;
                        }
                    }
                }

                AST::Type struct_type;
                std::string base_addr;

                if (post->op == AST::PostfixExpression::Operator::Arrow) {
                    if (!operator_arrow) {
                        base = gen_expr(post->base.get());
                    }
                    if (base.type.kind == TypeKind::Pointer && base.type.pointee_type) {
                        struct_type = *base.type.pointee_type;
                    }
                    base_addr = base.value;
                } else {
                    struct_type = resolved_type(post->base.get());
                    base_addr = gen_address(post->base.get());
                    if (base_addr.empty()) {
                        base = gen_expr(post->base.get());
                        struct_type = base.type;
                        if (!base.address.empty()) {
                            base_addr = base.address;
                        } else if (struct_type.is_struct_or_union() &&
                            !base.value.empty()) {
                            base_addr = emit_alloca(llvm_type(struct_type),
                                "member_base");
                            emit_line("store " + llvm_type(struct_type) + " " +
                                base.value + ", ptr " + base_addr);
                        } else {
                            return std::string();
                        }
                    }
                }

                if (!struct_type.is_struct_or_union()) { return std::string(); }
                const AST::StructDefinition* struct_def =
                    lookup_struct_definition(struct_type);
                if (struct_def == nullptr) { return std::string(); }

                size_t index = 0;
                bool found = false;

                for (size_t i = 0; i < struct_def->members.size(); ++i) {
                    if (struct_def->members[i].name == post->member_name) {
                        index = i;
                        found = true;
                        break;
                    }
                }

                if (!found) { return std::string(); }
                if (struct_type.kind == TypeKind::Union) {
                    return base_addr;
                }
                std::string ptr = new_temp("memberptr");
                emit_line(ptr + " = getelementptr inbounds " + llvm_type(struct_type) +
                    ", ptr " + base_addr + ", i32 0, i32 " + std::to_string(index));
                return ptr;
            }
            if (post->op == AST::PostfixExpression::Operator::Cast ||
                post->op == AST::PostfixExpression::Operator::Increment ||
                post->op == AST::PostfixExpression::Operator::Decrement) {
                return std::string();
            }
        }
        return std::string();
    }

    std::string CodeGenerator::gen_pointer_value(AST::Expression* expr) {
        return gen_expr(expr).value;
    }

    CodeGenerator::ExprValue CodeGenerator::gen_unary(AST::UnaryExpression* expr) {
        ExprValue out;
        out.type = resolved_type(expr);

        if (expr->op == AST::UnaryExpression::Operator::AddressOf) {
            if (auto* prim = dynamic_cast<AST::PrimaryExpression*>(expr->operand.get())) {
                if (prim->kind == AST::PrimaryExpression::Kind::Identifier &&
                    lookup_local(prim->identifier) == nullptr) {
                    std::string reference = function_address_reference_for(prim);
                    if (reference.empty()) {
                        reference = function_address_reference(prim->identifier);
                    }
                    if (!reference.empty()) {
                        out.value = reference;
                        return out;
                    }
                }
            }

            std::string address = gen_address(expr->operand.get());
            if (!address.empty()) {
                out.value = address;
            }
            return out;
        }

        if (expr->op == AST::UnaryExpression::Operator::Dereference) {
            ExprValue p = gen_expr(expr->operand.get());
            if (p.type.kind != TypeKind::Pointer) { return out; }
            out.is_lvalue = true;
            out.address = p.value;
            out.type = resolved_type(expr);
            std::string type_text = llvm_type(out.type);
            out.value = new_temp("deref");
            emit_line(out.value + " = load " + type_text + ", ptr " + p.value);
            return out;
        }

        if (expr->op == AST::UnaryExpression::Operator::LogicalNot) {
            ExprValue v = gen_expr(expr->operand.get());
            std::string cond = truth_condition(v.value, v.type);
            std::string notval = new_temp("notcond");
            emit_line(notval + " = xor i1 " + cond + ", true");
            out.value = new_temp("notbool");
            emit_line(out.value + " = zext i1 " + notval + " to i8");
            return out;
        }

        if (expr->op == AST::UnaryExpression::Operator::BitwiseNot) {
            ExprValue v = gen_expr(expr->operand.get());
            if (!v.type.is_integer()) { return out; }
            AST::Type work = v.type.integer_bit_width() == 8 ? Type::make_int() : v.type;
            std::string operand_value = convert_value(v.value, v.type, work);
            std::string inverted = new_temp("bitnot");
            emit_line(inverted + " = xor " + llvm_type(work) + " " + operand_value + ", -1");
            out.type = resolved_type(expr);
            out.value = convert_value(inverted, work, out.type);
            return out;
        }

        if (expr->op == AST::UnaryExpression::Operator::UnaryPlus ||
            expr->op == AST::UnaryExpression::Operator::UnaryMinus) {
            ExprValue v = gen_expr(expr->operand.get());
            out.type = resolved_type(expr);

            if (expr->op == AST::UnaryExpression::Operator::UnaryPlus) {
                out.value = convert_value(v.value, v.type, out.type);
                return out;
            }

            if (out.type.kind == TypeKind::Float || out.type.kind == TypeKind::Double) {
                std::string type_text = llvm_type(out.type);
                std::string operand_value = convert_value(v.value, v.type, out.type);
                out.value = new_temp("fneg");
                emit_line(out.value + " = fneg " + type_text + " " + operand_value);
                return out;
            }

            AST::Type neg_type = v.type;
            if (neg_type.integer_bit_width() <= 0) {
                neg_type = Type::make_int();
            } else if (neg_type.integer_bit_width() == 8) {
                neg_type = Type::make_int();
            }

            std::string operand_value = convert_value(v.value, v.type, neg_type);
            std::string negated = new_temp("neg");
            emit_line(negated + " = sub " + llvm_type(neg_type) + " 0, " + operand_value);
            out.value = convert_value(negated, neg_type, out.type);
            return out;
        }

        if (expr->op == AST::UnaryExpression::Operator::Increment ||
            expr->op == AST::UnaryExpression::Operator::Decrement) {
            std::string address = gen_address(expr->operand.get());
            if (address.empty()) { return out; }
            ExprValue old;
            old.type = resolved_type(expr->operand.get());
            old.address = address;
            old.is_lvalue = true;
            std::string one;
            std::string type_text = llvm_type(old.type);
            old.value = new_temp("old");
            emit_line(old.value + " = load " + type_text +
                ", ptr " + old.address);

            if (old.type.kind == TypeKind::Pointer) {
                std::string pointee = old.type.pointee_type ? llvm_type(*old.type.pointee_type) : "i8";
                std::string delta = expr->op == AST::UnaryExpression::Operator::Increment ? "1" : "-1";
                std::string ptr = new_temp("incptr");
                emit_line(ptr + " = getelementptr " + pointee + ", ptr " + old.value +
                    ", i64 " + delta);
                emit_line("store ptr " + ptr + ", ptr " + address);
                out.value = ptr;
                return out;
            }

            std::string opcode;
            if (old.type.kind == TypeKind::Float || old.type.kind == TypeKind::Double) {
                opcode = expr->op == AST::UnaryExpression::Operator::Increment ? "fadd" : "fsub";
                one = (old.type.kind == TypeKind::Double) ? "1.0" : "1.0";
            } else {
                opcode = expr->op == AST::UnaryExpression::Operator::Increment ? "add" : "sub";
                one = "1";
            }
            std::string updated = new_temp("updated");
            emit_line(updated + " = " + opcode + " " + type_text + " " + old.value + ", " + one);
            emit_line("store " + type_text + " " + updated + ", ptr " + address);
            out.value = updated;
            return out;
        }
        return out;
    }

    CodeGenerator::ExprValue CodeGenerator::gen_postfix(AST::PostfixExpression* expr) {
        ExprValue out;
        out.type = resolved_type(expr);

        if (expr->op == AST::PostfixExpression::Operator::Subscript ||
            expr->op == AST::PostfixExpression::Operator::Dot) {
            std::string base_name;
            if (pack_identifier_base(expr->base.get(), base_name)) {
                const VariadicPackLocal* pack = find_variadic_local(base_name);
                if (pack != nullptr) {
                    if (expr->op == AST::PostfixExpression::Operator::Subscript) {
                        return gen_pack_subscript(expr, *pack);
                    }
                    return gen_pack_property(expr, *pack);
                }
            }
        }
        if (expr->op == AST::PostfixExpression::Operator::PackExpand) {
            return out;
        }
        switch (expr->op) {
        case AST::PostfixExpression::Operator::PackExpand:
            return out;
        case AST::PostfixExpression::Operator::Subscript: {
            std::string address = gen_address(expr);
            if (address.empty()) {
                if (diagnostics_ != nullptr) {
                    diagnostics_->report_error(expr->location,
                        ErrorCode::ExpressionSyntaxError,
                        "subscript expression has no materialized address");
                }
                return out;
            }
            out.is_lvalue = true;
            out.address = address;
            if (out.type.kind == TypeKind::Array && out.type.element_type) {
                out.value = new_temp("arraydecay");
                emit_line(out.value + " = getelementptr inbounds " + llvm_type(out.type) +
                    ", ptr " + address + ", i64 0, i64 0");
                out.value_is_pointer_value = true;
                return out;
            }

            std::string type_text = llvm_type(out.type);
            out.value = new_temp("subscript_load");
            emit_line(out.value + " = load " + type_text + ", ptr " + address);
            return out;
        }
        case AST::PostfixExpression::Operator::Dot:
        case AST::PostfixExpression::Operator::Arrow: {
            std::string address = gen_address(expr);
            if (address.empty()) {
                if (diagnostics_ != nullptr) {
                    diagnostics_->report_error(expr->location,
                        ErrorCode::ExpressionSyntaxError,
                        "member access expression has no materialized address");
                }
                return out;
            }
            out.is_lvalue = true;
            out.address = address;
            if (out.type.kind == TypeKind::Array && out.type.element_type) {
                out.value = new_temp("arraydecay");
                emit_line(out.value + " = getelementptr inbounds " + llvm_type(out.type) +
                    ", ptr " + address + ", i64 0, i64 0");
                out.value_is_pointer_value = true;
                return out;
            }

            std::string type_text = llvm_type(out.type);
            out.value = new_temp("member_load");
            emit_line(out.value + " = load " + type_text + ", ptr " + address);
            return out;
        }
        case AST::PostfixExpression::Operator::Cast: {
            ExprValue operand = gen_expr(expr->base.get());
            if (expr->cast_type.kind == TypeKind::Void) {
                out.type = AST::Type::make_void();
                destroy_owned_string(operand);
                return out;
            }

            if (expr->is_bitcopy) {
                out.type = expr->cast_type;
                AST::Type source_type = operand.type;
                const bool decays_array = source_type.kind == TypeKind::Array &&
                    source_type.element_type &&
                    expression_is_lvalue(expr->base.get());
                if (decays_array) {
                    source_type = AST::Type::make_pointer(source_type.element_type);
                }
                const std::size_t source_size = type_size(source_type);
                const std::size_t target_size = type_size(expr->cast_type);

                if (source_size == 0 || target_size == 0) {
                    destroy_owned_string(operand);
                    return out;
                }

                AST::Type target_type = expr->cast_type;
                source_type.is_const = false;
                target_type.is_const = false;

                std::string source_storage;
                if (!decays_array && !operand.address.empty()) {
                    source_storage = operand.address;
                } else {
                    if (operand.value.empty()) {
                        destroy_owned_string(operand);
                        return out;
                    }
                    source_storage =
                        emit_alloca(llvm_type(source_type), "bitcopysource");
                    emit_line("store " + llvm_type(source_type) + " " + operand.value +
                        ", ptr " + source_storage);
                }
                const std::string target_storage =
                    emit_alloca(llvm_type(target_type), "bitcopytarget");
                const std::size_t copy_size = std::min(source_size, target_size);
                emit_line("call void @llvm.memcpy.p0.p0.i64(ptr align " +
                    std::to_string(type_align(target_type)) + " " +
                    target_storage + ", ptr align " +
                    std::to_string(type_align(source_type)) + " " +
                    source_storage + ", i64 " +
                    std::to_string(copy_size) + ", i1 false)");
                if (target_type.kind == TypeKind::String ||
                    target_type.is_struct_or_union() ||
                    target_type.kind == TypeKind::Array) {
                    out.value = target_storage;
                    out.address = target_storage;
                } else {
                    out.value = new_temp("bitcopy");
                    emit_line(out.value + " = load " + llvm_type(target_type) +
                        ", ptr " + target_storage);
                }
                out.ownership = ResourceOwnership::NonOwning;
                destroy_owned_string(operand);
                return out;
            }

            AST::Type cast_source_type = operand.type;
            AST::Type cast_target_type = expr->cast_type;
            cast_source_type.is_const = false;
            cast_target_type.is_const = false;
            if (cast_source_type.is_struct_or_union() &&
                cast_target_type.is_struct_or_union() &&
                cast_source_type == cast_target_type) {
                std::string source_address = operand.address;
                if (source_address.empty()) {
                    if (operand.value.empty()) {
                        destroy_owned_string(operand);
                        return ExprValue{};
                    }
                    source_address = emit_alloca(llvm_type(cast_source_type),
                        "cast_source");
                    emit_line("store " + llvm_type(cast_source_type) + " " +
                        operand.value + ", ptr " + source_address);
                }

                std::string cast_temp = emit_alloca(llvm_type(cast_target_type),
                    "cast_temp");
                emit_memberwise_copy(cast_target_type, cast_temp,
                    source_address, false);
                if (type_needs_cleanup(cast_target_type)) {
                    CleanupRecord record;
                    record.type = cast_target_type;
                    record.address = cast_temp;
                    statement_temporaries_.push_back(record);
                }

                out.type = expr->cast_type;
                out.address = cast_temp;
                out.value = new_temp("cast_value");
                out.ownership = ResourceOwnership::Owning;
                emit_line(out.value + " = load " +
                    llvm_type(cast_target_type) + ", ptr " + cast_temp);
                return out;
            }

            AST::Expression* zero_source = expr->base.get();
            while (auto* parens =
                dynamic_cast<AST::PrimaryExpression*>(zero_source)) {
                if (parens->kind != AST::PrimaryExpression::Kind::Parens ||
                    parens->paren_expr == nullptr) {
                    break;
                }
                zero_source = parens->paren_expr.get();
            }
            auto* zero_primary =
                dynamic_cast<AST::PrimaryExpression*>(zero_source);
            if (zero_primary != nullptr &&
                zero_primary->kind == AST::PrimaryExpression::Kind::Null) {
                out.type = expr->cast_type;
                if (expr->cast_type.kind == TypeKind::String) {
                    std::string storage =
                        emit_alloca(llvm_type(expr->cast_type), "zerostring");
                    emit_line("call void @llvm.memset.p0.i64(ptr align 8 " +
                        storage + ", i8 0, i64 32, i1 false)");
                    out.value = storage;
                    out.owned_string = storage;
                } else if (expr->cast_type.is_struct_or_union() ||
                    expr->cast_type.kind == TypeKind::Array) {
                    std::string storage =
                        emit_alloca(llvm_type(expr->cast_type), "zeroaggregate");
                    emit_line("call void @llvm.memset.p0.i64(ptr align " +
                        std::to_string(type_align(expr->cast_type)) + " " +
                        storage + ", i8 0, i64 " +
                        std::to_string(type_size(expr->cast_type)) +
                        ", i1 false)");
                    if (type_needs_cleanup(expr->cast_type)) {
                        CleanupRecord record;
                        record.type = expr->cast_type;
                        record.address = storage;
                        statement_temporaries_.push_back(record);
                    }
                    out.value = storage;
                    out.address = storage;
                } else {
                    out.value = zero_initializer_text(expr->cast_type);
                }
                destroy_owned_string(operand);
                return out;
            }

            std::string cast_operand_value = operand.value;
            if (operand.type.is_struct_or_union() &&
                !operand.address.empty()) {
                cast_operand_value = new_temp("cast_source");
                emit_line(cast_operand_value + " = load " +
                    llvm_type(operand.type) + ", ptr " + operand.address);
            }
            out.value = convert_value(cast_operand_value, operand.type,
                expr->cast_type);
            if (expr->cast_type.kind == TypeKind::Array) {
                out.value_is_pointer_value = operand.value_is_pointer_value;
            }
            if (expr->cast_type.kind == TypeKind::String &&
                operand.type.kind == TypeKind::String &&
                !operand.owned_string.empty()) {
                out.address = operand.address;
                out.owned_string = operand.owned_string;
                operand.owned_string.clear();
            }
            destroy_owned_string(operand);
            return out;
        }
        case AST::PostfixExpression::Operator::Increment:
        case AST::PostfixExpression::Operator::Decrement: {
            std::string address = gen_address(expr->base.get());
            if (address.empty()) { return out; }
            std::string type_text = llvm_type(out.type);
            std::string old_val = new_temp("postold");
            emit_line(old_val + " = load " + type_text + ", ptr " + address);
            std::string updated = new_temp("postnew");
            std::string one = (out.type.kind == TypeKind::Float ||
                out.type.kind == TypeKind::Double) ? "1.0" : "1";
            std::string opcode;

            if (out.type.kind == TypeKind::Float || out.type.kind == TypeKind::Double) {
                opcode = expr->op == AST::PostfixExpression::Operator::Increment ? "fadd" : "fsub";
            } else if (out.type.kind == TypeKind::Pointer) {
                std::string pointee = out.type.pointee_type ? llvm_type(*out.type.pointee_type) : "i8";
                std::string step = expr->op == AST::PostfixExpression::Operator::Increment ? "1" : "-1";
                updated = new_temp("postptr");
                emit_line(updated + " = getelementptr " + pointee + ", ptr " + old_val +
                    ", i64 " + step);
                emit_line("store ptr " + updated + ", ptr " + address);
                out.value = old_val;
                return out;
            } else {
                opcode = expr->op == AST::PostfixExpression::Operator::Increment ? "add" : "sub";
            }
            emit_line(updated + " = " + opcode + " " + type_text + " " + old_val + ", " + one);
            emit_line("store " + type_text + " " + updated + ", ptr " + address);
            out.value = old_val;
            return out;
        }
        case AST::PostfixExpression::Operator::FunctionCall: {
            if (constexpr_initializers_ != nullptr) {
                auto found = constexpr_initializers_->find(expr);
                if (found != constexpr_initializers_->end() &&
                    materialize_constexpr_aggregate(
                        found->second, resolved_type(expr), out)) {
                    return out;
                }
            }

            if (auto* member = dynamic_cast<AST::PostfixExpression*>(expr->base.get())) {
                if (member->op == AST::PostfixExpression::Operator::Dot &&
                    member->member_name == "get") {
                    std::string base_name;
                    if (pack_identifier_base(member->base.get(), base_name)) {
                        const VariadicPackLocal* pack = find_variadic_local(base_name);
                        if (pack != nullptr && expr->arguments.size() == 1) {
                            ExprValue index = gen_expr(expr->arguments[0].get());
                            std::string index_text = convert_value(index.value,
                                index.type, AST::Type::make_int());
                            return pack_guarded_element(*pack, index_text);
                        }
                    }
                }
            }

            AST::PrimaryExpression* direct = nullptr;
            if (auto* prim = dynamic_cast<AST::PrimaryExpression*>(expr->base.get())) {
                if (prim->kind == AST::PrimaryExpression::Kind::Identifier) {
                    direct = prim;
                }
            }

            std::string direct_name = direct ? direct->identifier : std::string();

            if (direct_name == "static_assert") {
                out.type = AST::Type::make_void();
                return out;
            }

            if (direct_name == "output" || direct_name == "erroutput") {
                emit_output_call(expr, direct_name == "erroutput");
                return out;
            }

            if (direct_name == "input") {
                emit_input_call(expr, out);
                return out;
            }

            if (direct_name == "free") {
                emit_free_call(expr);
                return out;
            }

            const builtin_catalog::BuiltinFunctionInfo* builtin =
                builtin_catalog::find_internal_function(direct_name);
            if (builtin != nullptr) {
                const std::string name(builtin->name);
                return emit_string_builtin_call(expr, name);
            }

            if (direct_name == "size" || direct_name == "align") {
                return emit_size_align_call(expr, direct_name == "size");
            }

            if (direct != nullptr) {
                const AST::StructDefinition* def =
                    lookup_struct_definition(direct->identifier);
                if (def != nullptr &&
                    def->constructor_names.empty() &&
                    expr->arguments.empty()) {
                    require_lifecycle_functions(def);
                    AST::Type temp_type = def->is_union
                        ? AST::Type::make_union(direct->identifier)
                        : AST::Type::make_struct(direct->identifier);
                    const bool direct_destination =
                        !pending_sret_destinations_.empty() &&
                        !type_has_observable_transfer(temp_type);
                    std::string storage = direct_destination
                        ? pending_sret_destinations_.back()
                        : emit_alloca(llvm_type(temp_type), "value_temp");
                    if (direct_destination) {
                        pending_sret_destinations_.pop_back();
                    }
                    std::string callee = function_reference(
                        lifecycle_symbol(def, LifecycleKind::Constructor));
                    if (!callee.empty()) {
                        emit_line("call void " + callee + "(ptr " + storage + ")");
                    }

                    if (def->needs_destruction && !direct_destination) {
                        CleanupRecord record;
                        record.type = temp_type;
                        record.address = storage;
                        statement_temporaries_.push_back(record);
                    }

                    out.type = temp_type;
                    out.value = storage;
                    out.address = storage;
                    out.is_lvalue = true;
                    return out;
                }

                const AST::StructDefinition* ctor_def =
                    lookup_struct_definition(direct->identifier);
                if (ctor_def != nullptr && !ctor_def->constructor_names.empty()) {
                    const AST::StructDefinition* def = ctor_def;
                    require_lifecycle_functions(def);
                    AST::Type temp_type = def->is_union
                        ? AST::Type::make_union(direct->identifier)
                        : AST::Type::make_struct(direct->identifier);
                    const bool direct_destination =
                        !pending_sret_destinations_.empty() &&
                        !type_has_observable_transfer(temp_type);
                    std::string storage = direct_destination
                        ? pending_sret_destinations_.back()
                        : emit_alloca(llvm_type(temp_type), "value_temp");
                    if (direct_destination) {
                        pending_sret_destinations_.pop_back();
                    }
                    const AST::FunctionDefinition* resolved_ctor = nullptr;
                    if (auto resolved = resolved_functions_.find(direct);
                        resolved != resolved_functions_.end() && resolved->second != nullptr) {
                        resolved_ctor = resolved->second;
                    }

                    std::size_t index = 0;

                    for (std::size_t i = 0; i < def->constructor_names.size(); ++i) {
                        const std::vector<AST::Type>& params = def->constructor_param_types[i];
                        bool viable = expr->arguments.size() <= params.size();
                        auto fit = function_by_name_.find(def->constructor_names[i]);
                        if (fit != function_by_name_.end() && fit->second != nullptr) {
                            const std::vector<std::unique_ptr<AST::Expression>>& defaults =
                                fit->second->param_defaults;
                            for (std::size_t arg = expr->arguments.size();
                                viable && arg < params.size(); ++arg) {
                                const std::size_t parameter_index = arg + 1;
                                if (parameter_index >= defaults.size() ||
                                    defaults[parameter_index] == nullptr) {
                                    viable = false;
                                }
                            }
                        }
                        if (viable) {
                            index = i;
                            break;
                        }
                    }

                    std::string ctor_name = resolved_ctor == nullptr
                        ? def->constructor_names[index] : resolved_ctor->name;
                    std::vector<AST::Expression*> ctor_args;
                    for (auto& arg : expr->arguments) {
                        ctor_args.push_back(arg.get());
                    }
                    emit_constructor_call(storage, ctor_name, resolved_ctor,
                        std::move(ctor_args));

                    if (def->needs_destruction && !direct_destination) {
                        CleanupRecord record;
                        record.type = temp_type;
                        record.address = storage;
                        statement_temporaries_.push_back(record);
                    }

                    out.type = temp_type;
                    out.value = storage;
                    out.address = storage;
                    out.is_lvalue = true;
                    return out;
                }
            }

            if (direct == nullptr) {
                if (auto* member_access = dynamic_cast<AST::PostfixExpression*>(expr->base.get())) {
                    if ((member_access->op == AST::PostfixExpression::Operator::Dot ||
                        member_access->op == AST::PostfixExpression::Operator::Arrow) &&
                        member_access->member_name == "destructor") {
                        AST::Type owner = resolved_type(member_access->base.get());
                            if (member_access->op == AST::PostfixExpression::Operator::Arrow &&
                                owner.kind == TypeKind::Pointer && owner.pointee_type) {
                                owner = *owner.pointee_type;
                            }

                            if (owner.is_struct_or_union()) {
                            ExprValue base_value = gen_expr(member_access->base.get());
                            std::string address = base_value.value;
                            if (member_access->op == AST::PostfixExpression::Operator::Dot) {
                                std::string object_address =
                                    gen_address(member_access->base.get());
                                if (!object_address.empty()) { address = object_address; }
                            }

                        const AST::StructDefinition* def =
                            lookup_struct_definition(owner.struct_name);
                        if (def != nullptr) {
                            std::string symbol = def->destructor_name;
                            if (symbol.empty()) {
                                symbol = lifecycle_symbol(def, LifecycleKind::Destructor);
                            }

                            std::string callee = function_reference(symbol);
                                if (!callee.empty() && !address.empty()) {
                                    emit_line("call void " + callee + "(ptr " + address + ")");
                                }
                            }
                        }
                        return out;
                    }
                }
            }

            AST::Type return_type = out.type;
            AST::Type func_type;
            std::vector<AST::Type> params;
            std::string callee;
            bool variadic_callee = false;
            bool c_variadic_callee = false;
            const AST::FunctionDefinition* direct_function = nullptr;
            const AST::ExternDeclaration* direct_extern = nullptr;

            if (!direct_name.empty()) {
                if (AST::PrimaryExpression* callee_node =
                    dynamic_cast<AST::PrimaryExpression*>(expr->base.get())) {
                    auto resolved = resolved_functions_.find(callee_node);
                    if (resolved != resolved_functions_.end() && resolved->second != nullptr) {
                        direct_function = resolved->second;
                    } else {
                        auto resolved_ext = resolved_externs_.find(callee_node);
                        if (resolved_ext != resolved_externs_.end() &&
                            resolved_ext->second != nullptr) {
                            direct_extern = resolved_ext->second;
                        }
                    }
                }
                if (direct_function == nullptr && direct_extern == nullptr) {
                    auto fit = function_by_name_.find(direct_name);
                    if (fit != function_by_name_.end()) {
                        direct_function = fit->second;
                    } else {
                        auto eit = extern_by_name_.find(direct_name);
                        if (eit != extern_by_name_.end()) {
                            direct_extern = eit->second;
                        }
                    }
                }

                if (direct_function != nullptr) {
                    callee = source_function_symbol(direct_function->name);
                    params = direct_function->parameters;
                    variadic_callee =
                        function_has_pack_parameter(direct_function);
                    func_type = AST::Type::make_function(
                        std::make_shared<AST::Type>(
                            direct_function->return_type), params);
                } else if (direct_extern != nullptr) {
                    callee = llvm_identifier_operand('@',
                        extern_ir_symbol(direct_extern));
                    params = direct_extern->parameters;
                    c_variadic_callee = direct_extern->c_variadic;
                    func_type = AST::Type::make_function(
                        std::make_shared<AST::Type>(
                            direct_extern->return_type), params, false,
                        nullptr, false, c_variadic_callee);
                } else {
                    direct_name.clear();
                }
            }

            if (direct_name.empty()) {
                    ExprValue base = gen_expr(expr->base.get());
                    if (base.type.kind == TypeKind::Function) {
                        func_type = base.type;
                    } else if (base.type.kind == TypeKind::Pointer &&
                        base.type.pointee_type &&
                        base.type.pointee_type->kind == TypeKind::Function) {
                        func_type = *base.type.pointee_type;
                    }
                    variadic_callee = func_type.is_variadic &&
                        func_type.variadic_element_type != nullptr;
                    c_variadic_callee = func_type.is_c_variadic;
                    params = func_type.parameter_types;
                    if (variadic_callee) {
                        params.push_back(*func_type.variadic_element_type);
                    }
                    callee = base.value;
            }

            if (callee.empty() || func_type.return_type == nullptr) {
                return out;
            }

            return_type = *func_type.return_type;
            const AbiConvention callee_convention =
                direct_function != nullptr
                ? function_definition_convention()
                : (direct_extern != nullptr
                    ? extern_call_convention(direct_extern)
                    : (c_variadic_callee
                        ? AbiConvention::PlatformC
                        : function_pointer_convention()));
            const AbiBoundaryKind callee_boundary =
                direct_function != nullptr
                ? function_definition_boundary(direct_function)
                : (direct_extern != nullptr
                    ? extern_call_boundary()
                    : (c_variadic_callee
                        ? AbiBoundaryKind::ExternC
                        : function_pointer_boundary()));
            std::vector<AST::Type> abi_params = params;
            if (variadic_callee && !abi_params.empty()) {
                abi_params.pop_back();
            }
            FunctionAbiPlan plan = direct_function != nullptr
                ? function_definition_plan(direct_function)
                : plan_function_abi(callee_convention, callee_boundary,
                    return_type,
                    abi_params, c_variadic_callee);
            const bool c_extern_call =
                direct_extern != nullptr || c_variadic_callee;
            std::string ret_ir = abi_return_llvm_type(plan.return_plan);
            bool sret_call = plan.return_plan.kind == AbiReturnKind::Sret;
            std::string sret_storage;

            if (sret_call) {
                if (!pending_sret_destinations_.empty()) {
                    sret_storage = pending_sret_destinations_.back();
                    pending_sret_destinations_.pop_back();
                } else {
                    sret_storage = emit_alloca(llvm_type(return_type), "sret_temp");
                    bool needs_cleanup = type_contains_string(return_type);
                    if (!needs_cleanup) {
                        const AST::StructDefinition* def =
                            lookup_struct_definition(return_type.struct_name);
                        needs_cleanup = def != nullptr && def->needs_destruction;
                    }
                    if (needs_cleanup) {
                        CleanupRecord record;
                        record.type = return_type;
                        record.address = sret_storage;
                        statement_temporaries_.push_back(record);
                    }
                }
                ret_ir = "void";
            }

            std::vector<std::string> rendered_args;
            std::vector<std::string> owned_args;
            std::string pack_heap;
            std::vector<AST::Expression*> all_args;

            if (!expr->arguments.empty() || !expr->appended_defaults.empty()) {
                all_args.reserve(expr->arguments.size() + expr->appended_defaults.size());
                for (auto& a : expr->arguments) { all_args.push_back(a.get()); }
                for (AST::Expression* d : expr->appended_defaults) { all_args.push_back(d); }
            } else {
                all_args = expr->borrowed_arguments;
            }

            bool argument_missing = false;
            auto report_missing_argument = [&](AST::Expression* source) {
                argument_missing = true;
                if (diagnostics_ != nullptr) {
                    diagnostics_->report_error(source->location,
                        ErrorCode::ExpressionSyntaxError,
                        "function argument cannot be materialized");
                }
            };

            if (variadic_callee && !params.empty()) {
                const std::size_t fixed = params.size() - 1;
                for (std::size_t i = 0; i < fixed && i < all_args.size(); ++i) {
                    if (!append_call_argument(plan.params[i], params[i],
                        all_args[i], c_extern_call, rendered_args,
                        owned_args)) {
                        argument_missing = true;
                        break;
                    }
                }
                if (argument_missing) {
                    return out;
                }
                std::vector<std::string> raw_args;
                std::vector<std::string> raw_types;
                gen_variadic_call_arguments(all_args, params.back(), fixed,
                    raw_args, raw_types, owned_args, pack_heap);
                for (std::size_t i = 0; i < raw_args.size(); ++i) {
                    if (i < raw_types.size()) {
                        rendered_args.push_back(
                            raw_types[i] + " " + raw_args[i]);
                    }
                }
            } else {
                for (size_t i = 0; i < all_args.size(); ++i) {
                    if (i < params.size() && i < plan.params.size()) {
                        if (!append_call_argument(plan.params[i], params[i],
                            all_args[i], c_extern_call, rendered_args,
                            owned_args)) {
                            argument_missing = true;
                            break;
                        }
                    } else {
                        AST::Expression* argument = all_args[i];
                        bool explicit_move = false;
                        bool explicit_copy = false;
                        AST::Expression* source = unwrap_copy_move_argument(
                            argument, explicit_move, explicit_copy);
                        AST::Type want = (i < params.size())
                            ? params[i] : resolved_type(source);
                        ExprValue arg =
                            gen_aggregate_argument_source(source, want);
                        if (!arg.owned_string.empty()) {
                            owned_args.push_back(arg.owned_string);
                        }
                        if (c_extern_call &&
                            arg.type.kind == TypeKind::String) {
                            std::string address = !arg.address.empty()
                                ? arg.address : arg.value;
                            rendered_args.push_back(
                                "ptr " + string_cstr_pointer(address));
                        } else if (arg.type.kind == TypeKind::Float) {
                            std::string promoted = new_temp("cvararg");
                            emit_line(promoted + " = fpext float " +
                                arg.value + " to double");
                            rendered_args.push_back(
                                "double " + promoted);
                        } else if (arg.type.kind == TypeKind::Char) {
                            std::string promoted = new_temp("cvararg");
                            emit_line(promoted + " = sext i8 " + arg.value +
                                " to i32");
                            rendered_args.push_back(
                                "i32 " + promoted);
                        } else if (arg.type.kind == TypeKind::Uchar ||
                            arg.type.kind == TypeKind::Bool) {
                            std::string promoted = new_temp("cvararg");
                            emit_line(promoted + " = zext i8 " + arg.value +
                                " to i32");
                            rendered_args.push_back(
                                "i32 " + promoted);
                        } else if (arg.type.kind == TypeKind::Sint) {
                            std::string promoted = new_temp("cvararg");
                            emit_line(promoted + " = sext i16 " + arg.value +
                                " to i32");
                            rendered_args.push_back(
                                "i32 " + promoted);
                        } else if (arg.type.kind == TypeKind::Suint) {
                            std::string promoted = new_temp("cvararg");
                            emit_line(promoted + " = zext i16 " + arg.value +
                                " to i32");
                            rendered_args.push_back(
                                "i32 " + promoted);
                        } else {
                            if (arg.type.is_struct_or_union()) {
                                aggregate_value(arg);
                            }
                            std::string value = convert_value(
                                arg.value, arg.type, arg.type);
                            if (value.empty()) {
                                report_missing_argument(source);
                                break;
                            }
                            rendered_args.push_back(
                                llvm_type(arg.type) + " " + value);
                        }
                    }
                    if (argument_missing) {
                        break;
                    }
                }
            }
            if (argument_missing) {
                return out;
            }

            std::string call_text = "call ";
            const std::string return_attribute =
                abi_attribute_text(plan.return_plan.attribute);
            if (!return_attribute.empty()) {
                call_text += return_attribute + " ";
            }
            call_text += ret_ir;
            if (c_variadic_callee) {
                call_text += " (";
                bool has_parameter_type = false;
                if (sret_call) {
                    call_text += "ptr";
                    has_parameter_type = true;
                }
                for (const std::string& parameter_type :
                    abi_parameter_ir_types(plan)) {
                    if (has_parameter_type) { call_text += ", "; }
                    call_text += parameter_type;
                    has_parameter_type = true;
                }
                if (has_parameter_type) { call_text += ", "; }
                call_text += "...)";
            }
            call_text += " " + callee + "(";
            bool has_call_argument = false;
            if (sret_call) {
                call_text += "ptr " +
                    abi_sret_attribute(plan.return_plan) +
                    " " + sret_storage;
                has_call_argument = true;
            }
            for (const std::string& argument : rendered_args) {
                if (has_call_argument) { call_text += ", "; }
                call_text += argument;
                has_call_argument = true;
            }
            call_text += ")";

            if (sret_call) {
                emit_line(call_text);
                out.type = return_type;
                out.address = sret_storage;
                if (return_type.kind == TypeKind::String) {
                    out.value = new_temp("sret_value");
                    emit_line(out.value + " = load " + llvm_type(return_type) +
                        ", ptr " + sret_storage);
                }
            } else if (plan.return_plan.kind == AbiReturnKind::Void) {
                emit_line(call_text);
            } else if (return_type.is_struct_or_union() &&
                (plan.return_plan.kind ==
                    AbiReturnKind::AggregateDirect ||
                plan.return_plan.kind ==
                    AbiReturnKind::AggregateCoerced)) {
                std::string call_result = new_temp("aggregate_result");
                emit_line(call_result + " = " + call_text);
                std::string storage = abi_unpack_return_object(
                    return_type, plan.return_plan, call_result,
                    "abi_return");
                out.type = return_type;
                out.address = storage;
                out.value = new_temp("aggregate_value");
                emit_line(out.value + " = load " + llvm_type(return_type) +
                    ", ptr " + storage);
                if (type_needs_cleanup(return_type)) {
                    CleanupRecord record;
                    record.type = return_type;
                    record.address = storage;
                    statement_temporaries_.push_back(record);
                }
            } else {
                out.type = return_type;
                out.value = new_temp("callresult");
                emit_line(out.value + " = " + call_text);
                if (return_type.kind == TypeKind::String) {
                    std::string storage;
                    if (plan.return_plan.type.kind ==
                        AbiPhysicalKind::Pointer) {
                        const std::string returned_pointer = out.value;
                        storage = c_string_to_gallt_string(
                            returned_pointer, "string_return");
                        emit_extern_string_return_cleanup(direct_extern,
                            returned_pointer,
                            plan.return_plan.transfer);
                    } else {
                        storage = emit_alloca(
                            "%struct.gallt.string", "string_return");
                        emit_line("store %struct.gallt.string " + out.value +
                            ", ptr " + storage);
                    }
                    out.value = storage;
                    out.address = storage;
                    out.owned_string = storage;
                }
            }

            for (const std::string& owned : owned_args) {
                emit_line("call void @gallt_string_destroy(ptr " + owned + ")");
            }

            if (!pack_heap.empty()) {
                emit_line("call void @gallt_free_ptr(ptr " + pack_heap + ")");
            }
            return out;
        }
        }
        return out;
    }

    std::string CodeGenerator::string_cstr_pointer(const std::string& value) {
        std::string tmp = new_temp("cstr");
        emit_line(tmp + " = call ptr @gallt_string_cstr(ptr " + value + ")");
        return tmp;
    }

    std::string CodeGenerator::owned_c_string_pointer(
        const std::string& value) {
        const std::string source_label = current_label_;
        std::string length32 = new_temp("cstrlen");
        emit_line(length32 + " = call i32 @gallt_string_length(ptr " +
            value + ")");
        std::string length64 = new_temp("cstrlen64");
        emit_line(length64 + " = sext i32 " + length32 + " to i64");
        std::string allocation_size = new_temp("cstrsize");
        emit_line(allocation_size + " = add i64 " + length64 + ", 1");
        std::string allocated = new_temp("cstrown");
        emit_line(allocated + " = call ptr @gallt_alloc_bytes(i64 " +
            allocation_size + ")");
        std::string available = new_temp("cstrown_ok");
        emit_line(available + " = icmp ne ptr " + allocated + ", null");
        std::string copy_label = new_label("cstrcopy");
        std::string done_label = new_label("cstrdone");
        emit_line("br i1 " + available + ", label %" + copy_label +
            ", label %" + done_label);
        start_block(copy_label);
        std::string source = new_temp("cstrsource");
        emit_line(source + " = call ptr @gallt_string_cstr(ptr " + value +
            ")");
        emit_line("call void @llvm.memcpy.p0.p0.i64(ptr align 1 " +
            allocated + ", ptr align 1 " + source + ", i64 " + length64 +
            ", i1 false)");
        std::string terminator = new_temp("cstrterm");
        emit_line(terminator + " = getelementptr inbounds i8, ptr " +
            allocated + ", i64 " + length64);
        emit_line("store i8 0, ptr " + terminator);
        emit_line("br label %" + done_label);
        start_block(done_label);
        std::string result = new_temp("cstrown_result");
        emit_line(result + " = phi ptr [ null, %" + source_label +
            " ], [ " + allocated + ", %" + copy_label + " ]");
        return result;
    }

    std::string CodeGenerator::c_string_to_gallt_string(
        const std::string& value, const char* hint) {
        std::string storage = emit_alloca("%struct.gallt.string", hint);
        emit_line("call void @gallt_string_from_cstr(ptr " + storage +
            ", ptr " + value + ")");
        return storage;
    }

    CodeGenerator::ExprValue CodeGenerator::gen_binary_string_plus(
        AST::Expression* left, AST::Expression* right) {
        ExprValue l = gen_expr(left);
        ExprValue r = gen_expr(right);
        ExprValue out;
        out.type = Type::make_string();
        bool ls_owned = false;
        bool rs_owned = false;
        std::string ls = string_value_or_converted(l, &ls_owned);
        std::string rs = string_value_or_converted(r, &rs_owned);

        out.value = emit_alloca(llvm_type(Type::make_string()), "concat_result");
        emit_line("call void @gallt_string_concat(ptr " + out.value +
            ", ptr " + ls + ", ptr " + rs + ")");

        if (ls_owned) {
            emit_line("call void @gallt_string_destroy(ptr " + ls + ")");
        }

        if (rs_owned) {
            emit_line("call void @gallt_string_destroy(ptr " + rs + ")");
        }

        destroy_owned_string(l);
        destroy_owned_string(r);
        out.owned_string = out.value;
        return out;
    }

    std::string CodeGenerator::string_value_or_converted(const ExprValue& v, bool* owned_temp) {
        if (owned_temp != nullptr) { *owned_temp = false; }

        if (v.type.kind == TypeKind::String) {
            return !v.address.empty() ? v.address : v.value;
        }

        std::string result = emit_alloca(llvm_type(Type::make_string()), "scalarstring");
        if (owned_temp != nullptr) { *owned_temp = true; }

        switch (v.type.kind) {
        case TypeKind::Int:
            emit_line("call void @gallt_string_from_i32(ptr " + result +
                ", i32 " + v.value + ")");
            break;
        case TypeKind::Uint:
            emit_line("call void @gallt_string_from_u32(ptr " + result +
                ", i32 " + v.value + ")");
            break;
        case TypeKind::Lint:
            emit_line("call void @gallt_string_from_i64(ptr " + result +
                ", i64 " + v.value + ")");
            break;
        case TypeKind::Luint:
            emit_line("call void @gallt_string_from_u64(ptr " + result +
                ", i64 " + v.value + ")");
            break;
        case TypeKind::Sint: {
            std::string extended = new_temp("sintstr");
            emit_line(extended + " = sext i16 " + v.value + " to i32");
            emit_line("call void @gallt_string_from_i32(ptr " + result +
                ", i32 " + extended + ")");
            break;
        }
        case TypeKind::Suint: {
            std::string extended = new_temp("suintstr");
            emit_line(extended + " = zext i16 " + v.value + " to i32");
            emit_line("call void @gallt_string_from_u32(ptr " + result +
                ", i32 " + extended + ")");
            break;
        }
        case TypeKind::Float:
            emit_line("call void @gallt_string_from_f32(ptr " + result +
                ", float " + v.value + ")");
            break;
        case TypeKind::Double:
            emit_line("call void @gallt_string_from_f64(ptr " + result +
                ", double " + v.value + ")");
            break;
        case TypeKind::Char:
            emit_line("call void @gallt_string_from_char(ptr " + result +
                ", i8 " + v.value + ")");
            break;
        case TypeKind::Uchar:
            emit_line("call void @gallt_string_from_char(ptr " + result +
                ", i8 " + v.value + ")");
            break;
        case TypeKind::Bool:
            emit_line("call void @gallt_string_from_bool(ptr " + result +
                ", i8 " + v.value + ")");
            break;
        default:
            break;
        }
        return result;
    }

}
