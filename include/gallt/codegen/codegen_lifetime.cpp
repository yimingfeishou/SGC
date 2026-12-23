#include "codegen.hpp"
#include "codegen_detail.hpp"
#include "../semantic/lifecycle_transfer.hpp"
#include <algorithm>

using namespace gallt::AST;

namespace gallt {
    using namespace codegen_detail;

    bool CodeGenerator::type_is_copyable(const AST::Type& type) const {
        auto definition = [this](const AST::Type& candidate) {
            return lookup_struct_definition(candidate);
        };
        return lifecycle_transfer::is_operation_available(type,
            lifecycle_transfer::LifecycleOperation::CopyConstruct,
            definition);
    }

    bool CodeGenerator::type_is_movable(const AST::Type& type) const {
        auto definition = [this](const AST::Type& candidate) {
            return lookup_struct_definition(candidate);
        };
        return lifecycle_transfer::is_operation_available(type,
            lifecycle_transfer::LifecycleOperation::MoveConstruct,
            definition);
    }

    bool CodeGenerator::type_is_copy_assignable(const AST::Type& type) const {
        auto definition = [this](const AST::Type& candidate) {
            return lookup_struct_definition(candidate);
        };
        return lifecycle_transfer::is_operation_available(type,
            lifecycle_transfer::LifecycleOperation::CopyAssign,
            definition);
    }

    bool CodeGenerator::type_is_move_assignable(const AST::Type& type) const {
        auto definition = [this](const AST::Type& candidate) {
            return lookup_struct_definition(candidate);
        };
        return lifecycle_transfer::is_operation_available(type,
            lifecycle_transfer::LifecycleOperation::MoveAssign,
            definition);
    }

    bool CodeGenerator::type_is_trivial(const AST::Type& type) const {
        auto definition = [this](const AST::Type& candidate) {
            return lookup_struct_definition(candidate);
        };

        return lifecycle_transfer::is_trivial_operation(type,
                lifecycle_transfer::TrivialOperation::Construct,
                definition) &&
            lifecycle_transfer::is_trivial_operation(type,
                lifecycle_transfer::TrivialOperation::Destruct,
                definition) &&
            lifecycle_transfer::is_trivial_operation(type,
                lifecycle_transfer::TrivialOperation::Copy,
                definition) &&
            lifecycle_transfer::is_trivial_operation(type,
                lifecycle_transfer::TrivialOperation::Move,
                definition) &&
            lifecycle_transfer::is_trivial_operation(type,
                lifecycle_transfer::TrivialOperation::Assign,
                definition);
    }

    bool CodeGenerator::type_is_implementation_trivial(
        const AST::Type& type) const {
        auto definition = [this](const AST::Type& candidate) {
            return lookup_struct_definition(candidate);
        };

        return lifecycle_transfer::is_implementation_trivial(type,
                lifecycle_transfer::LifecycleOperation::Construct,
                definition) &&
            lifecycle_transfer::is_implementation_trivial(type,
                lifecycle_transfer::LifecycleOperation::Destruct,
                definition) &&
            lifecycle_transfer::is_implementation_trivial(type,
                lifecycle_transfer::LifecycleOperation::CopyConstruct,
                definition) &&
            lifecycle_transfer::is_implementation_trivial(type,
                lifecycle_transfer::LifecycleOperation::MoveConstruct,
                definition) &&
            lifecycle_transfer::is_implementation_trivial(type,
                lifecycle_transfer::LifecycleOperation::CopyAssign,
                definition) &&
            lifecycle_transfer::is_implementation_trivial(type,
                lifecycle_transfer::LifecycleOperation::MoveAssign,
                definition);
    }

    bool CodeGenerator::type_has_observable_transfer(
        const AST::Type& type) const {
        if (type.kind == TypeKind::Array && type.element_type) {
            return type_has_observable_transfer(*type.element_type);
        }
        if (!type.is_struct_or_union()) { return false; }
        if (type.kind == TypeKind::Union) { return false; }

        const AST::StructDefinition* def = lookup_struct_definition(type);
        if (def == nullptr) { return false; }
        if (!def->destructor_name.empty() ||
            !def->copy_constructor_name.empty() ||
            !def->move_constructor_name.empty() ||
            !def->copy_assignment_name.empty() ||
            !def->move_assignment_name.empty()) {
            return true;
        }
        for (const auto& member : def->members) {
            if (type_has_observable_transfer(member.type)) {
                return true;
            }
        }
        return false;
    }

    bool CodeGenerator::type_has_nontrivial_transfer(
        const AST::Type& type) const {
        if (!type.is_struct_or_union()) { return false; }
        auto definition = [this](const AST::Type& candidate) {
            return lookup_struct_definition(candidate);
        };
        return !lifecycle_transfer::is_trivial_operation(type,
                lifecycle_transfer::TrivialOperation::Copy,
                definition) ||
            !lifecycle_transfer::is_trivial_operation(type,
                lifecycle_transfer::TrivialOperation::Move,
                definition);
    }

    bool CodeGenerator::type_contains_pointer(const AST::Type& type) const {
        if (type.kind == TypeKind::Pointer) { return true; }
        if (type.kind == TypeKind::Array && type.element_type) {
            return type_contains_pointer(*type.element_type);
        }
        if (!type.is_struct_or_union()) { return false; }

        const AST::StructDefinition* def = lookup_struct_definition(type);
        if (def == nullptr) { return false; }
        for (const auto& member : def->members) {
            if (type_contains_pointer(member.effective_type())) {
                return true;
            }
        }
        return false;
    }

    bool CodeGenerator::deep_copyable_pointee(const AST::Type& pointer_type) const {
        if (pointer_type.kind != TypeKind::Pointer || !pointer_type.pointee_type) { return false; }
        const AST::Type& pointee = *pointer_type.pointee_type;
        if (pointee.kind == TypeKind::Void || pointee.kind == TypeKind::Function) { return false; }
        return type_size(pointee) > 0;
    }

    void CodeGenerator::emit_shallow_copy(const AST::Type& type, const std::string& dst,
        const std::string& src) {
        std::size_t size = type_size(type);
        if (size == 0) { return; }
        const std::string alignment = std::to_string(type_align(type));
        emit_line("call void @llvm.memcpy.p0.p0.i64(ptr align " + alignment +
            " " + dst + ", ptr align " + alignment + " " + src + ", i64 " +
            std::to_string(size) + ", i1 false)");
    }

    void CodeGenerator::emit_memberwise_copy(const AST::Type& type, const std::string& dst,
        const std::string& src, bool is_assignment) {
        if ((type.is_struct_or_union() ||
                type.kind == TypeKind::Array) &&
            type_is_trivial(type)) {
            emit_shallow_copy(type, dst, src);
            return;
        }

        require_lifecycle_functions(type);

        if (type.kind == TypeKind::String) {
            emit_line("call void " +
                std::string(is_assignment ? "@gallt_string_assign"
                                          : "@gallt_string_copy") +
                "(ptr " + dst + ", ptr " + src + ")");
            return;
        }

        if (type.kind == TypeKind::Array && type.element_type) {
            std::size_t count = type.array_size.value_or(0);
            std::string ir = llvm_type(type);

            for (std::size_t i = 0; i < count; ++i) {
                std::string element_dst = new_temp("cp_dst");
                std::string element_src = new_temp("cp_src");
                emit_line(element_dst + " = getelementptr inbounds " + ir + ", ptr " + dst +
                    ", i64 0, i64 " + std::to_string(i));
                emit_line(element_src + " = getelementptr inbounds " + ir + ", ptr " + src +
                    ", i64 0, i64 " + std::to_string(i));
                emit_memberwise_copy(*type.element_type, element_dst, element_src,
                    is_assignment);
            }

            return;
        }

        if (type.is_struct_or_union()) {
            const AST::StructDefinition* def = lookup_struct_definition(type);
            if (def != nullptr) {
                const std::string& user_fn = is_assignment ? def->copy_assignment_name
                                                           : def->copy_constructor_name;

                if (!user_fn.empty() && lifecycle_owner_ != def) {
                    std::string callee = function_reference(user_fn);

                    if (!callee.empty()) {
                        emit_line("call void " + callee + "(ptr " + dst + ", ptr " + src + ")");
                        return;
                    }
                }

                std::string ir = llvm_type(type);

                for (std::size_t i = 0; i < def->members.size(); ++i) {
                    std::string field_dst = new_temp("cp_field_dst");
                    std::string field_src = new_temp("cp_field_src");
                    emit_line(field_dst + " = getelementptr inbounds " + ir + ", ptr " + dst +
                        ", i32 0, i32 " + std::to_string(i));
                    emit_line(field_src + " = getelementptr inbounds " + ir + ", ptr " + src +
                        ", i32 0, i32 " + std::to_string(i));
                    emit_memberwise_copy(def->members[i].type, field_dst, field_src,
                        is_assignment);
                }

                return;
            }
        }

        std::string type_text = llvm_type(type);
        std::string value = new_temp("cp_load");
        emit_line(value + " = load " + type_text + ", ptr " + src);
        emit_line("store " + type_text + " " + value + ", ptr " + dst);
    }

    void CodeGenerator::emit_memberwise_move(const AST::Type& type, const std::string& dst,
        const std::string& src, bool is_assignment) {
        if ((type.is_struct_or_union() ||
                type.kind == TypeKind::Array) &&
            type_is_trivial(type) && !type_contains_pointer(type)) {
            emit_shallow_copy(type, dst, src);
            return;
        }

        require_lifecycle_functions(type);

        if (type.kind == TypeKind::String) {
            if (!is_assignment) {
                emit_line("call void @gallt_string_move(ptr " + dst + ", ptr " +
                    src + ")");
                return;
            }

            emit_line("call void @gallt_string_destroy(ptr " + dst + ")");
            std::string value = new_temp("mv_string");
            emit_line(value + " = load %struct.gallt.string, ptr " + src);
            emit_line("store %struct.gallt.string " + value + ", ptr " + dst);
            emit_line("call void @llvm.memset.p0.i64(ptr align 8 " + src +
                ", i8 0, i64 32, i1 false)");
            return;
        }

        if (type.kind == TypeKind::Array && type.element_type) {
            std::size_t count = type.array_size.value_or(0);
            std::string ir = llvm_type(type);

            for (std::size_t i = 0; i < count; ++i) {
                std::string element_dst = new_temp("mv_dst");
                std::string element_src = new_temp("mv_src");
                emit_line(element_dst + " = getelementptr inbounds " + ir + ", ptr " + dst +
                    ", i64 0, i64 " + std::to_string(i));
                emit_line(element_src + " = getelementptr inbounds " + ir + ", ptr " + src +
                    ", i64 0, i64 " + std::to_string(i));
                emit_memberwise_move(*type.element_type, element_dst, element_src,
                    is_assignment);
            }

            return;
        }

        if (type.is_struct_or_union() && type.kind != TypeKind::Union) {
            const AST::StructDefinition* def =
                lookup_struct_definition(type.struct_name);
            if (def != nullptr) {
                const std::string& user_fn = is_assignment ? def->move_assignment_name
                                                           : def->move_constructor_name;

                if (!user_fn.empty() && lifecycle_owner_ != def) {
                    std::string callee = function_reference(user_fn);

                    if (!callee.empty()) {
                        emit_line("call void " + callee + "(ptr " + dst + ", ptr " + src + ")");
                        return;
                    }
                }

                const std::string& fallback_fn = is_assignment ? def->copy_assignment_name
                                                               : def->copy_constructor_name;

                if (!fallback_fn.empty() && lifecycle_owner_ != def) {
                    std::string fallback = function_reference(fallback_fn);

                    if (!fallback.empty()) {
                        emit_line("call void " + fallback + "(ptr " + dst + ", ptr " + src + ")");
                        return;
                    }
                }

                std::string ir = llvm_type(type);

                for (std::size_t i = 0; i < def->members.size(); ++i) {
                    std::string field_dst = new_temp("mv_field_dst");
                    std::string field_src = new_temp("mv_field_src");
                    emit_line(field_dst + " = getelementptr inbounds " + ir + ", ptr " + dst +
                        ", i32 0, i32 " + std::to_string(i));
                    emit_line(field_src + " = getelementptr inbounds " + ir + ", ptr " + src +
                        ", i32 0, i32 " + std::to_string(i));
                    emit_memberwise_move(def->members[i].type, field_dst, field_src,
                        is_assignment);
                }

                return;
            }
        }

        if (type.kind == TypeKind::Pointer || type.kind == TypeKind::Function) {
            std::string value = new_temp("mv_ptr");
            emit_line(value + " = load ptr, ptr " + src);
            emit_line("store ptr " + value + ", ptr " + dst);
            emit_line("store ptr null, ptr " + src);
            return;
        }

        std::string type_text = llvm_type(type);
        std::string value = new_temp("mv_load");
        emit_line(value + " = load " + type_text + ", ptr " + src);
        emit_line("store " + type_text + " " + value + ", ptr " + dst);
    }

    void CodeGenerator::emit_deep_copy(const AST::Type& type, const std::string& dst,
        const std::string& src, bool root) {
        if (type_is_implementation_trivial(type) &&
            (root || type.kind != TypeKind::Pointer)) {
            emit_shallow_copy(type, dst, src);
            return;
        }
        if (type.kind == TypeKind::Union) {
            emit_shallow_copy(type, dst, src);
            return;
        }
        require_lifecycle_functions(type);

        if (type.kind == TypeKind::String) {
            emit_line("call void @gallt_string_copy(ptr " + dst + ", ptr " + src + ")");
            return;
        }

        if (type.kind == TypeKind::Array && type.element_type) {
            std::size_t count = type.array_size.value_or(0);
            std::string ir = llvm_type(type);

            for (std::size_t i = 0; i < count; ++i) {
                std::string element_dst = new_temp("dc_dst");
                std::string element_src = new_temp("dc_src");
                emit_line(element_dst + " = getelementptr inbounds " + ir + ", ptr " + dst +
                    ", i64 0, i64 " + std::to_string(i));
                emit_line(element_src + " = getelementptr inbounds " + ir + ", ptr " + src +
                    ", i64 0, i64 " + std::to_string(i));
                emit_deep_copy(*type.element_type, element_dst, element_src,
                    false);
            }

            return;
        }

        if (type.kind == TypeKind::Pointer) {
            if (!deep_copyable_pointee(type)) {
                std::string value = new_temp("dc_ptr");
                emit_line(value + " = load ptr, ptr " + src);
                emit_line("store ptr " + value + ", ptr " + dst);
                return;
            }

            std::string original = new_temp("dc_src_ptr");
            emit_line(original + " = load ptr, ptr " + src);
            std::string is_null = new_temp("dc_is_null");
            emit_line(is_null + " = icmp eq ptr " + original + ", null");
            std::string null_label = new_label("dc_null");
            std::string copy_label = new_label("dc_alloc");
            std::string end_label = new_label("dc_end");
            emit_line("br i1 " + is_null + ", label %" + null_label + ", label %" + copy_label);

            start_block(null_label);
            emit_line("store ptr null, ptr " + dst);
            emit_line("br label %" + end_label);

            start_block(copy_label);
            std::size_t pointee_size = type_size(*type.pointee_type);
            std::string allocated = new_temp("dc_alloc_ptr");
            emit_line(allocated + " = call ptr @gallt_alloc_bytes(i64 " +
                std::to_string(pointee_size) + ")");
            emit_deep_copy(*type.pointee_type, allocated, original, false);
            emit_line("store ptr " + allocated + ", ptr " + dst);
            emit_line("br label %" + end_label);

            start_block(end_label);
            return;
        }

        if (type.kind == TypeKind::Struct) {
            const AST::StructDefinition* def =
                lookup_struct_definition(type.struct_name);
            if (def != nullptr) {
                std::string ir = llvm_type(type);

                for (std::size_t i = 0; i < def->members.size(); ++i) {
                    std::string field_dst = new_temp("dc_field_dst");
                    std::string field_src = new_temp("dc_field_src");
                    emit_line(field_dst + " = getelementptr inbounds " + ir + ", ptr " + dst +
                        ", i32 0, i32 " + std::to_string(i));
                    emit_line(field_src + " = getelementptr inbounds " + ir + ", ptr " + src +
                        ", i32 0, i32 " + std::to_string(i));
                    emit_deep_copy(def->members[i].effective_type(),
                        field_dst, field_src, false);
                }

                return;
            }
        }

        std::string type_text = llvm_type(type);
        std::string value = new_temp("dc_load");
        emit_line(value + " = load " + type_text + ", ptr " + src);
        emit_line("store " + type_text + " " + value + ", ptr " + dst);
    }

    std::string CodeGenerator::operand_address(AST::Expression* expr, AST::Type* out_type) {
        if (expr == nullptr) { return std::string(); }
        AST::Type type = resolved_type(expr);
        if (out_type != nullptr) { *out_type = type; }
        std::string address = gen_address(expr);
        if (!address.empty()) { return address; }
        ExprValue value = gen_expr(expr);
        if (out_type != nullptr) { *out_type = value.type; }
        if (!value.address.empty()) { return value.address; }
        if (value.value_is_pointer_value) {
            return value.value;
        }
        if (!materialize_value_view(value, "operand_tmp")) {
            if (diagnostics_ != nullptr) {
                diagnostics_->report_error(expr->location,
                    ErrorCode::ExpressionSyntaxError,
                    "expression cannot be materialized as an address");
            }
            return std::string();
        }
        return value.address;
    }

    bool CodeGenerator::materialize_value_view(ExprValue& value, const char* hint) {
        if (!value.address.empty()) {
            return true;
        }
        if (value.value.empty()) {
            return false;
        }

        value.address = emit_alloca(llvm_type(value.type), hint);
        emit_line("store " + llvm_type(value.type) + " " + value.value +
            ", ptr " + value.address);
        value.ownership = ResourceOwnership::NonOwning;
        return true;
    }

    std::string CodeGenerator::aggregate_value(ExprValue& value) {
        if (!value.type.is_struct_or_union() &&
            value.type.kind != TypeKind::Array &&
            value.type.kind != TypeKind::String) {
            return value.value;
        }
        if (!value.value.empty() && value.value != value.address) {
            return value.value;
        }
        if (value.address.empty()) {
            return value.value;
        }
        value.value = new_temp("aggregate_value");
        emit_line(value.value + " = load " + llvm_type(value.type) +
            ", ptr " + value.address);
        return value.value;
    }

    CodeGenerator::ExprValue CodeGenerator::gen_aggregate_argument_source(
        AST::Expression* expr, const AST::Type& want) {
        if ((want.is_struct_or_union() || want.kind == TypeKind::String) &&
            aggregate_parameter_uses_pointer(want) &&
            expression_is_lvalue(expr)) {
            ExprValue value;
            value.type = resolved_type(expr);
            value.address = gen_address(expr);
            value.is_lvalue = !value.address.empty();
            if (!value.address.empty()) {
                return value;
            }
        }
        return gen_expr(expr);
    }

    bool CodeGenerator::type_needs_cleanup(const AST::Type& type) {
        if (type.kind == TypeKind::String) { return true; }

        if (type.kind == TypeKind::Array && type.element_type) {
            return type_needs_cleanup(*type.element_type);
        }

        if (type.kind == TypeKind::Union) {
            return false;
        }

        if (type.kind == TypeKind::Struct) {
            const AST::StructDefinition* def =
                lookup_struct_definition(type.struct_name);
            if (def == nullptr || def->no_dtor) { return false; }
            return type_contains_string(type) || def->needs_destruction;
        }

        return false;
    }

    bool CodeGenerator::expression_is_lvalue(const AST::Expression* expr) {
        if (auto* prim = dynamic_cast<const AST::PrimaryExpression*>(expr)) {
            if (prim->kind == AST::PrimaryExpression::Kind::Parens &&
                prim->paren_expr != nullptr) {
                return expression_is_lvalue(prim->paren_expr.get());
            }
        }

        return expr != nullptr && expr->is_lvalue();
    }

    std::string CodeGenerator::transfer_parameter_object(const AST::Type& type,
        ExprValue& value, bool move) {
        std::string source = abi_source_address(type, value, "param_source");

        if (source.empty()) {
            source = aggregate_argument_pointer(type, value);
        }

        if (source.empty()) { return std::string(); }

        std::string storage = emit_alloca(llvm_type(type), "paramvalue");

        if (move) {
            emit_memberwise_move(type, storage, source, false);
        } else {
            emit_memberwise_copy(type, storage, source, false);
        }

        return storage;
    }

    AST::Expression* CodeGenerator::unwrap_copy_move_argument(AST::Expression* argument,
        bool& explicit_move, bool& explicit_copy) {
        if (auto* cm = dynamic_cast<AST::PrimaryExpression*>(argument)) {
            if (cm->kind == AST::PrimaryExpression::Kind::CopyMove &&
                cm->paren_expr != nullptr) {
                if (cm->copy_move_kind == AST::PrimaryExpression::CopyMoveKind::Move) {
                    explicit_move = true;
                    return cm->paren_expr.get();
                }

                if (cm->copy_move_kind == AST::PrimaryExpression::CopyMoveKind::Copy) {
                    explicit_copy = true;
                    return cm->paren_expr.get();
                }
            }
        }

        return argument;
    }

    std::string CodeGenerator::aggregate_call_argument(const AST::Type& want,
        ExprValue& value, bool move) {
        if (aggregate_parameter_uses_pointer(want) && want.kind == value.type.kind) {
            return transfer_parameter_object(want, value, move);
        }

        return aggregate_argument_pointer(want, value);
    }

    void CodeGenerator::collect_constructor_defaults(const std::string& ctor_name,
        std::vector<AST::Expression*>& args) {
        auto it = function_by_name_.find(ctor_name);
        if (it == function_by_name_.end() || it->second == nullptr) { return; }
        AST::FunctionDefinition* def = it->second;
        const std::size_t arg_offset = def->parameters.empty() ? 0 : 1;
        const std::size_t total_args = def->parameters.size() - arg_offset;
        if (args.size() >= total_args) { return; }

        for (std::size_t j = args.size(); j < total_args; ++j) {
            const std::size_t param_index = j + arg_offset;

            if (param_index < def->param_defaults.size() &&
                def->param_defaults[param_index] != nullptr) {
                args.push_back(def->param_defaults[param_index].get());
            }
        }
    }

    bool CodeGenerator::is_sret_returning_call(AST::Expression* expr) const {
        auto* call = dynamic_cast<AST::PostfixExpression*>(expr);
        if (call == nullptr ||
            call->op != AST::PostfixExpression::Operator::FunctionCall) {
            return false;
        }
        auto returns_sret = [](const AbiReturnPlan& plan) {
            return plan.kind == AbiReturnKind::Sret;
        };

        auto* base = dynamic_cast<AST::PrimaryExpression*>(call->base.get());
        if (base != nullptr &&
            base->kind == AST::PrimaryExpression::Kind::Identifier) {
            const AST::FunctionDefinition* function = nullptr;
            auto resolved_function = resolved_functions_.find(base);
            if (resolved_function != resolved_functions_.end()) {
                function = resolved_function->second;
            } else {
                auto named_function = function_by_name_.find(base->identifier);
                if (named_function != function_by_name_.end()) {
                    function = named_function->second;
                }
            }
            if (function != nullptr) {
                FunctionAbiPlan plan = function_definition_plan(function);
                return returns_sret(plan.return_plan);
            }

            const AST::ExternDeclaration* external = nullptr;
            auto resolved_extern = resolved_externs_.find(base);
            if (resolved_extern != resolved_externs_.end()) {
                external = resolved_extern->second;
            } else {
                auto named_extern = extern_by_name_.find(base->identifier);
                if (named_extern != extern_by_name_.end()) {
                    external = named_extern->second;
                }
            }
            if (external != nullptr) {
                FunctionAbiPlan plan = plan_function_abi(
                    extern_call_convention(external),
                    extern_call_boundary(),
                    external->return_type, external->parameters,
                    external->c_variadic);
                return returns_sret(plan.return_plan);
            }
        }

        AST::Type function_type = resolved_type(call->base.get());
        if (function_type.kind == TypeKind::Pointer &&
            function_type.pointee_type != nullptr &&
            function_type.pointee_type->kind == TypeKind::Function) {
            function_type = *function_type.pointee_type;
        }
        if (function_type.kind != TypeKind::Function ||
            function_type.return_type == nullptr) {
            return false;
        }
        const AbiConvention convention = function_type.is_c_variadic
            ? AbiConvention::PlatformC : function_pointer_convention();
        const AbiBoundaryKind boundary = function_type.is_c_variadic
            ? AbiBoundaryKind::ExternC : function_pointer_boundary();
        FunctionAbiPlan plan = plan_function_abi(convention, boundary,
            *function_type.return_type, function_type.parameter_types,
            function_type.is_c_variadic);
        return returns_sret(plan.return_plan);
    }

    void CodeGenerator::emit_struct_return(AST::Expression* expr, const AST::Type& type,
        const std::string& sret) {
        require_lifecycle_functions(type);

        AST::Expression* source_expr = expr;
        if (auto* cm = dynamic_cast<AST::PrimaryExpression*>(expr)) {
            if (cm->kind == AST::PrimaryExpression::Kind::CopyMove) {
                source_expr = cm->paren_expr.get();
            }
        }
        const bool is_move = lifecycle_transfer::is_move_source(expr);

        if (is_sret_returning_call(source_expr) &&
            !type_has_observable_transfer(type)) {
            const std::size_t pending_size =
                pending_sret_destinations_.size();
            pending_sret_destinations_.push_back(sret);
            ExprValue value = gen_expr(source_expr);
            pending_sret_destinations_.resize(pending_size);
            (void)value;
            return;
        }

        AST::Type source_type;
        std::string source_address = operand_address(source_expr, &source_type);
        if (source_address.empty()) { return; }

        AST::StructDefinition* def = const_cast<AST::StructDefinition*>(
            lookup_struct_definition(type));

        if (is_move && def != nullptr && !def->move_constructor_name.empty()) {
            std::string callee = function_reference(def->move_constructor_name);

            if (!callee.empty()) {
                emit_line("call void " + callee + "(ptr " + sret + ", ptr " +
                    source_address + ")");
                return;
            }
        }

        if (!is_move && def != nullptr && !def->copy_constructor_name.empty()) {
            std::string callee = function_reference(def->copy_constructor_name);

            if (!callee.empty()) {
                emit_line("call void " + callee + "(ptr " + sret + ", ptr " +
                    source_address + ")");
                return;
            }
        }

        if (is_move) {
            emit_memberwise_move(type, sret, source_address, false);
        } else {
            emit_memberwise_copy(type, sret, source_address, false);
        }
    }

    std::string CodeGenerator::lifecycle_symbol(const AST::StructDefinition* def,
        LifecycleKind kind) const {
        if (def == nullptr) { return std::string(); }
        std::string suffix = def->name;
        auto ir_name = struct_ir_names_.find(def);
        if (ir_name != struct_ir_names_.end()) { suffix = ir_name->second; }
        switch (kind) {
        case LifecycleKind::Constructor:
            if (def->no_ctor) { return std::string(); }
            return def->constructor_names.empty()
                ? ("__sgc_ctor$" + suffix) : std::string();
        case LifecycleKind::Destructor:
            if (def->no_dtor) { return std::string(); }
            return def->destructor_name.empty()
                ? ("__sgc_dtor$" + suffix) : std::string();
        case LifecycleKind::CopyConstructor:
            if (def->no_copy || def->no_copy_ctor ||
                ast_function_exists(def->copy_constructor_name)) {
                return std::string();
            }
            return "__sgc_copyctor$" + suffix;
        case LifecycleKind::MoveConstructor:
            if (def->no_move || def->no_move_ctor ||
                ast_function_exists(def->move_constructor_name)) {
                return std::string();
            }
            return "__sgc_movector$" + suffix;
        case LifecycleKind::CopyAssignment:
            if (def->no_copy || def->no_copy_assign ||
                ast_function_exists(def->copy_assignment_name)) {
                return std::string();
            }
            return "__sgc_copyassign$" + suffix;
        case LifecycleKind::MoveAssignment:
            if (def->no_move || def->no_move_assign ||
                ast_function_exists(def->move_assignment_name)) {
                return std::string();
            }
            return "__sgc_moveassign$" + suffix;
        }
        return std::string();
    }

    void CodeGenerator::emit_lifecycle_functions() {
        const LifecycleKind kinds[] = {
            LifecycleKind::Constructor,
            LifecycleKind::Destructor,
            LifecycleKind::CopyConstructor,
            LifecycleKind::MoveConstructor,
            LifecycleKind::CopyAssignment,
            LifecycleKind::MoveAssignment,
        };

        for (AST::StructDefinition* def : struct_defs_) {
            if (def == nullptr || instantiated_structs_.count(def) == 0) { continue; }

            for (LifecycleKind kind : kinds) {
                const std::string symbol = lifecycle_symbol(def, kind);

                if (symbol.empty() || lifecycle_catalog_.count(symbol) == 0) { continue; }
                if (emitted_lifecycle_bodies_.count(symbol) != 0) { continue; }
                emit_lifecycle_body(def, kind, symbol);
            }
        }
    }

    void CodeGenerator::register_lifecycle_symbols() {
        const LifecycleKind kinds[] = {
            LifecycleKind::Constructor,
            LifecycleKind::Destructor,
            LifecycleKind::CopyConstructor,
            LifecycleKind::MoveConstructor,
            LifecycleKind::CopyAssignment,
            LifecycleKind::MoveAssignment,
        };

        lifecycle_catalog_.clear();

        for (AST::StructDefinition* def : struct_defs_) {
            if (def == nullptr) { continue; }
            const AST::Type struct_type = AST::Type::make_struct(def->name);

            for (LifecycleKind kind : kinds) {
                std::string symbol = lifecycle_symbol(def, kind);
                if (symbol.empty()) { continue; }
                if (kind == LifecycleKind::CopyConstructor) {
                    if (!type_is_copyable(struct_type)) { continue; }
                }

                if (kind == LifecycleKind::CopyAssignment) {
                    if (!type_is_copy_assignable(struct_type)) { continue; }
                }

                if (kind == LifecycleKind::MoveConstructor) {
                    if (!type_is_movable(struct_type)) { continue; }
                }

                if (kind == LifecycleKind::MoveAssignment) {
                    if (!type_is_move_assignable(struct_type)) { continue; }
                }

                lifecycle_catalog_[symbol] = std::make_pair(def, kind);
            }
        }
    }

    void CodeGenerator::require_lifecycle_functions(const AST::Type& type) {
        if (type.kind == TypeKind::Struct) {
            const AST::StructDefinition* def = lookup_struct_definition(type);
            if (def != nullptr) {
                require_lifecycle_functions(def);
            }
            return;
        }

        if (type.kind == TypeKind::Array && type.element_type) {
            require_lifecycle_functions(*type.element_type);
        }
    }

    void CodeGenerator::require_lifecycle_functions(const AST::StructDefinition* def) {
        if (def == nullptr) { return; }
        if (!instantiated_structs_.insert(def).second) { return; }

        for (const AST::StructDefinition::Member& member : def->members) {
            require_lifecycle_functions(member.type);
        }
    }

    void CodeGenerator::emit_lifecycle_body(AST::StructDefinition* def,
        LifecycleKind kind, const std::string& name) {
        debug_subprogram_id_ = 0;
        debug_location_valid_ = false;
        const AST::Type struct_type = AST::Type::make_struct(def->name);
        scopes_.clear();
        cleanup_scopes_.clear();
        constant_scopes_.clear();
        struct_scopes_.clear();
        struct_name_scopes_.clear();
        push_scope();
        struct_scopes_.back()[def->name] = def;
        emitted_labels_.clear();
        current_label_.clear();
        break_labels_.clear();
        current_function_ = nullptr;
        hoisted_allocas_.clear();
        hoist_insert_index_ = 0;
        current_block_terminated_ = true;
        current_sret_pointer_.clear();
        pending_sret_destinations_.clear();
        current_function_plan_ = FunctionAbiPlan{};
        statement_temporaries_.clear();

        const bool two_parameters = kind != LifecycleKind::Constructor &&
            kind != LifecycleKind::Destructor;
        const std::string symbol_name =
            llvm_mangle_identifier("glt_" + name);
        std::string header = "define " +
            function_linkage(symbol_name, false, false) + "void " +
            llvm_identifier_operand('@', symbol_name) + "(ptr %this";
        if (two_parameters) { header += ", ptr %source"; }
        header += ") nounwind {";
        emit_line(header);
        start_block(new_label("entry"));
        hoist_insert_index_ = lines_.size();

        emitting_lifecycle_body_ = true;
        lifecycle_owner_ = def;
        auto definition = [this](const AST::Type& type) {
            return lookup_struct_definition(type);
        };

        switch (kind) {
        case LifecycleKind::Constructor: {
            if (lifecycle_transfer::is_trivial_operation(struct_type,
                lifecycle_transfer::TrivialOperation::Construct,
                definition)) {
                break;
            }
            AST::ArrayInitializer empty(def->location,
                std::vector<std::unique_ptr<AST::Initializer>>{});
            emit_struct_brace_initialization("%this", struct_type, &empty);
            break;
        }
        case LifecycleKind::Destructor: {
            if (lifecycle_transfer::is_trivial_operation(struct_type,
                lifecycle_transfer::TrivialOperation::Destruct,
                definition)) {
                break;
            }
            const std::string ir = llvm_type(struct_type);

            for (std::size_t i = def->members.size(); i-- > 0;) {
                if (!type_needs_cleanup(def->members[i].type)) { continue; }
                std::string field = new_temp("dtor_field");
                emit_line(field + " = getelementptr inbounds " + ir + ", ptr %this, i32 0, i32 " +
                    std::to_string(i));
                emit_destroy_string_at(def->members[i].type, field);
            }

            break;
        }
        case LifecycleKind::CopyConstructor:
            emit_memberwise_copy(struct_type, "%this", "%source", false);
            break;
        case LifecycleKind::MoveConstructor:
            emit_memberwise_move(struct_type, "%this", "%source", false);
            break;
        case LifecycleKind::CopyAssignment:
            emit_memberwise_copy(struct_type, "%this", "%source", true);
            break;
        case LifecycleKind::MoveAssignment:
            emit_memberwise_move(struct_type, "%this", "%source", true);
            break;
        }

        lifecycle_owner_ = nullptr;
        emitting_lifecycle_body_ = false;

        if (!current_block_terminated_) {
            destroy_active_cleanup_scopes(0);
            emit_line("ret void");
        }
        flush_hoisted_allocas();
        emit_line("}");
        discard_current_cleanup_scope();
        pop_scope();
        emitted_lifecycle_bodies_.insert(name);
    }

}
