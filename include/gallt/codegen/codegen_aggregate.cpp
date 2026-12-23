#include "codegen.hpp"
#include "codegen_detail.hpp"
#include "../semantic/constant_folding.hpp"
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

    void CodeGenerator::emit_destroy_string_at(const AST::Type& type,
        const std::string& address) {
        if (type_is_trivial(type)) { return; }

        if (type.kind == TypeKind::String) {
            emit_line("call void @gallt_string_destroy(ptr " + address + ")");
            return;
        }

        if (type.kind == TypeKind::Array && type.element_type) {
            std::string array_ir = llvm_type(type);
            std::size_t n = type.array_size.value_or(0);

            for (std::size_t i = n; i-- > 0;) {
                std::string elem = new_temp("cleanup_elem");
                emit_line(elem + " = getelementptr inbounds " + array_ir +
                    ", ptr " + address + ", i64 0, i64 " + std::to_string(i));
                emit_destroy_string_at(*type.element_type, elem);
            }

            return;
        }

        if (type.kind == TypeKind::Struct) {
            const AST::StructDefinition* def = lookup_struct_definition(type.struct_name);
            if (def == nullptr) { return; }
            if (def->no_dtor) { return; }
            std::string struct_ir = llvm_type(type);
            require_lifecycle_functions(def);

            if (!def->destructor_name.empty()) {
                std::string callee = function_reference(def->destructor_name);
                if (!callee.empty()) {
                    emit_line("call void " + callee + "(ptr " + address + ")");
                }
                return;
            }

            if (lifecycle_owner_ != def) {
                std::string callee = function_reference(
                    lifecycle_symbol(def, LifecycleKind::Destructor));
                if (!callee.empty()) {
                    emit_line("call void " + callee + "(ptr " + address + ")");
                    return;
                }
            }

            for (std::size_t i = def->members.size(); i-- > 0;) {
                if (!type_needs_cleanup(def->members[i].type)) { continue; }
                std::string field = new_temp("cleanup_field");
                emit_line(field + " = getelementptr inbounds " + struct_ir +
                    ", ptr " + address + ", i32 0, i32 " + std::to_string(i));
                emit_destroy_string_at(def->members[i].type, field);
            }
        }
    }

    void CodeGenerator::emit_initialize_string_members(const AST::Type& type,
        const std::string& address) {
        if (!type_contains_string(type)) { return; }

        if (type.kind == TypeKind::String) {
            emit_line("store %struct.gallt.string zeroinitializer, ptr " +
                address);
            return;
        }

        if (type.kind == TypeKind::Array && type.element_type) {
            const std::string array_ir = llvm_type(type);
            const std::size_t count = type.array_size.value_or(0);
            for (std::size_t i = 0; i < count; ++i) {
                std::string element = new_temp("init_string_elem");
                emit_line(element + " = getelementptr inbounds " + array_ir +
                    ", ptr " + address + ", i64 0, i64 " +
                    std::to_string(i));
                emit_initialize_string_members(*type.element_type, element);
            }
            return;
        }

        if (type.kind != TypeKind::Struct) { return; }
        const AST::StructDefinition* def = lookup_struct_definition(type);
        if (def == nullptr) { return; }
        const std::string struct_ir = llvm_type(type);
        for (std::size_t i = 0; i < def->members.size(); ++i) {
            if (!type_contains_string(def->members[i].type)) { continue; }
            std::string field = new_temp("init_string_field");
            emit_line(field + " = getelementptr inbounds " + struct_ir + ", ptr " +
                address + ", i32 0, i32 " + std::to_string(i));
            emit_initialize_string_members(def->members[i].type, field);
        }
    }

    void CodeGenerator::emit_string_assign(const std::string& dest_address, const ExprValue& source) {
        std::string src_addr = !source.address.empty() ? source.address : source.value;
        emit_line("call void @gallt_string_assign(ptr " + dest_address +
            ", ptr " + src_addr + ")");
    }

    std::string CodeGenerator::emit_aggregate_assign(const std::string& dest_address,
        const AST::Type& dest_type, ExprValue& source, bool is_assignment,
        bool prefer_move) {
        if (source.value.empty() && source.address.empty()) {
            if (diagnostics_ != nullptr) {
                diagnostics_->report_error(SourceLocation{},
                    ErrorCode::ExpressionSyntaxError,
                    "aggregate assignment source cannot be materialized");
            }
            return std::string();
        }

        if (dest_type.kind == TypeKind::String) {
            if (is_assignment) {
                emit_string_assign(dest_address, source);
            } else {
                std::string src_addr = !source.address.empty()
                    ? source.address : source.value;
                emit_line("call void @gallt_string_copy(ptr " + dest_address +
                    ", ptr " + src_addr + ")");
            }
            destroy_owned_string(source);
            return std::string();
        }

        if (!dest_type.is_struct_or_union() &&
            dest_type.kind != TypeKind::Array) {
            if (source.value.empty()) {
                if (diagnostics_ != nullptr) {
                    diagnostics_->report_error(SourceLocation{},
                    ErrorCode::ExpressionSyntaxError,
                    "aggregate assignment source has no value");
                }
                return std::string();
            }
            std::string converted = convert_value(source.value, source.type, dest_type);
            std::string type_text = llvm_type(dest_type);
            emit_line("store " + type_text + " " + converted + ", ptr " + dest_address);
            return converted;
        }

        if (dest_type.kind == TypeKind::Array) {
            std::string type_text = llvm_type(dest_type);
            if (!source.address.empty()) {
                std::string loaded = new_temp("arraycopy");
                emit_line(loaded + " = load " + type_text + ", ptr " + source.address);
                emit_line("store " + type_text + " " + loaded + ", ptr " + dest_address);
            } else if (!source.value.empty()) {
                emit_line("store " + type_text + " " + source.value + ", ptr " + dest_address);
            }
            return std::string();
        }

        if (dest_type.is_struct_or_union()) {
            std::string type_text = llvm_type(dest_type);
            if (!materialize_value_view(source, "agg_temp")) {
                if (diagnostics_ != nullptr) {
                    diagnostics_->report_error(SourceLocation{},
                    ErrorCode::ExpressionSyntaxError,
                    "aggregate assignment source cannot be materialized");
                }
                return std::string();
            }

            if (prefer_move) {
                emit_memberwise_move(dest_type, dest_address, source.address, is_assignment);
            } else {
                emit_memberwise_copy(dest_type, dest_address, source.address, is_assignment);
            }
            return std::string();
        }
        return std::string();
    }

    CodeGenerator::UnionInitialization CodeGenerator::union_initialization(
        const AST::StructDefinition* definition,
        const AST::ArrayInitializer* init, bool zero_if_empty) const {
        UnionInitialization result;
        if (definition == nullptr || init == nullptr ||
            init->elements.size() > 1) {
            return result;
        }
        if (definition->members.empty()) {
            result.valid = init->elements.empty();
            return result;
        }
        result.valid = true;
        result.member = &definition->members.front();
        if (!init->elements.empty()) {
            result.initializer = init->elements.front().get();
        } else {
            result.zero_initialize = zero_if_empty;
        }
        return result;
    }

    int CodeGenerator::default_constructor_index(const AST::StructDefinition* def) {
        if (def == nullptr) { return -1; }
        if (def->constructor_names.empty()) { return 0; }

        int result = -1;

        for (std::size_t i = 0; i < def->constructor_names.size(); ++i) {
            const std::size_t user_params = i < def->constructor_param_types.size()
                ? def->constructor_param_types[i].size() : 0;
            AST::FunctionDefinition* ctor = constructor_function_for(def,
                i < def->constructor_param_types.size()
                    ? def->constructor_param_types[i]
                    : std::vector<AST::Type>{});
            std::vector<AST::Expression*> supplied_defaults;
            if (ctor != nullptr) {
                collect_constructor_defaults(ctor->name, supplied_defaults);
            }
            if (supplied_defaults.size() >= user_params) {
                if (result >= 0) {
                    return -1;
                }
                result = static_cast<int>(i) + 1;
            }
        }

        return result;
    }

    AST::FunctionDefinition* CodeGenerator::constructor_function_for(
        const AST::StructDefinition* def,
        const std::vector<AST::Type>& user_parameters) const {
        if (def == nullptr) { return nullptr; }

        for (const auto& top : program_->top_levels) {
            auto* function = dynamic_cast<AST::FunctionDefinition*>(top.get());

            if (function == nullptr || function->owning_struct != def ||
                function->name.rfind("__sgc_ctor$", 0) != 0 ||
                function->parameters.empty() ||
                function->parameters.size() - 1 != user_parameters.size()) {
                continue;
            }

            bool matches = true;

            for (std::size_t i = 0; i < user_parameters.size(); ++i) {
                if (!(function->parameters[i + 1] == user_parameters[i])) {
                    matches = false;
                    break;
                }
            }

            if (matches) { return function; }
        }

        return nullptr;
    }

    bool CodeGenerator::emit_constructor_call(
        const std::string& address,
        const std::string& ctor_name,
        const AST::FunctionDefinition* ctor_def,
        std::vector<AST::Expression*> arguments) {
        if (ctor_def == nullptr) {
            auto found = function_by_name_.find(ctor_name);
            if (found != function_by_name_.end()) {
                ctor_def = found->second;
            }
        }
        if (ctor_def == nullptr) { return false; }

        collect_constructor_defaults(ctor_def->name, arguments);
        const FunctionAbiPlan plan = function_definition_plan(ctor_def);
        if (plan.params.empty()) { return false; }

        std::vector<std::string> rendered_args;
        std::vector<std::string> owned_args;
        for (std::size_t i = 0; i < arguments.size(); ++i) {
            const std::size_t parameter_index = i + 1;
            if (parameter_index >= plan.params.size() ||
                parameter_index >= ctor_def->parameters.size()) {
                return false;
            }
            if (!append_call_argument(plan.params[parameter_index],
                ctor_def->parameters[parameter_index], arguments[i], false,
                rendered_args, owned_args)) {
                return false;
            }
        }

        std::string callee = function_reference(ctor_def->name);
        if (callee.empty()) {
            callee = source_function_symbol(ctor_def->name);
        }
        if (callee.empty()) { return false; }

        std::string call_text = "call " +
            abi_return_llvm_type(plan.return_plan) + " " + callee + "(" +
            abi_parameter_signature(plan.params[0], "") + " " + address;
        for (const std::string& argument : rendered_args) {
            call_text += ", " + argument;
        }
        call_text += ")";
        emit_line(call_text);
        for (const std::string& owned : owned_args) {
            emit_line("call void @gallt_string_destroy(ptr " + owned + ")");
        }
        return true;
    }

    bool CodeGenerator::emit_struct_default_constructor(const std::string& address,
        const AST::StructDefinition* def, SourceLocation loc) {
        if (def == nullptr) { return false; }
        require_lifecycle_functions(def);
        if (lifecycle_owner_ == def) { return false; }
        const int ctor_index = default_constructor_index(def);

        if (ctor_index < 0) {
            std::size_t required = 0;

            if (!def->constructor_param_types.empty()) {
                required = def->constructor_param_types.front().size();

                for (const std::vector<AST::Type>& params : def->constructor_param_types) {
                    if (params.size() < required) { required = params.size(); }
                }
            }

            if (diagnostics_ != nullptr) {
                diagnostics_->report_error_template(loc,
                    ErrorCode::FunctionArgCountMismatch,
                    { std::to_string(required), "0" });
            }

            return true;
        }

        if (ctor_index == 0) {
            std::string callee = function_reference(
                lifecycle_symbol(def, LifecycleKind::Constructor));
            if (callee.empty()) { return false; }
            emit_line("call void " + callee + "(ptr " + address + ")");
            return true;
        }

        const std::size_t index = static_cast<std::size_t>(ctor_index - 1);
        const std::string& ctor_name = def->constructor_names[index];
        const std::vector<AST::Type>* params =
            index < def->constructor_param_types.size()
                ? &def->constructor_param_types[index] : nullptr;
        AST::FunctionDefinition* ctor = constructor_function_for(def,
            params != nullptr ? *params : std::vector<AST::Type>{});
        std::vector<AST::Expression*> ctor_args;
        return emit_constructor_call(address, ctor_name, ctor,
            std::move(ctor_args));
    }

    void CodeGenerator::emit_explicit_constructor_call(
        const std::string& address, const std::string& ctor_name,
        std::vector<AST::Expression*>& arguments, SourceLocation loc) {
        std::string callee = function_reference(ctor_name);
        if (callee.empty()) {
            callee = source_function_symbol(ctor_name);
        }
        const AST::FunctionDefinition* ctor_def =
            function_for_reference(callee);
        emit_constructor_call(address, ctor_name, ctor_def, arguments);
        (void)loc;
    }

    bool CodeGenerator::struct_member_needs_default_initialization(
        const AST::StructDefinition::Member& member) {
        const AST::Type type = member.effective_type();
        bool needs_initialization = member.initializer != nullptr;
        if (!needs_initialization &&
            (type.kind == TypeKind::String ||
                (type.kind == TypeKind::Array &&
                    type_contains_string(type)))) {
            needs_initialization = true;
        }
        if (!needs_initialization && type.is_struct_or_union()) {
            const AST::StructDefinition* definition =
                lookup_struct_definition(member.type);
            needs_initialization = definition != nullptr &&
                default_constructor_index(definition) >= 0 &&
                !lifecycle_transfer::is_trivial_operation(member.type,
                    lifecycle_transfer::TrivialOperation::Construct,
                    [this](const AST::Type& candidate) {
                        return lookup_struct_definition(candidate);
                    });
        }
        return needs_initialization;
    }

    bool CodeGenerator::emit_struct_member_initialization(
        const AST::StructDefinition::Member& member,
        const std::string& field_address,
        bool fallback_after_declared_initializer) {
        bool handled = false;
        if (member.initializer != nullptr) {
            if (auto* nested = dynamic_cast<AST::ArrayInitializer*>(
                member.initializer.get())) {
                if (member.type.kind == TypeKind::Array) {
                    emit_array_brace_initialization(
                        field_address, member.type, nested);
                    handled = true;
                } else if (member.effective_type().is_struct_or_union()) {
                    emit_struct_brace_initialization(
                        field_address, member.type, nested);
                    handled = true;
                }
            } else if (auto* expression =
                dynamic_cast<AST::ExpressionInitializer*>(
                    member.initializer.get())) {
                ExprValue value = gen_expr(expression->expr.get());
                emit_aggregate_assign(field_address, member.type, value,
                    false, lifecycle_transfer::is_move_source(
                        expression->expr.get()));
                handled = true;
            }
            if (!fallback_after_declared_initializer) {
                return handled;
            }
        }

        if (handled) { return true; }
        const AST::Type type = member.effective_type();
        if (type.kind == TypeKind::String ||
            (type.kind == TypeKind::Array &&
                type_contains_string(type))) {
            emit_initialize_string_members(type, field_address);
            return true;
        }
        if (type.is_struct_or_union()) {
            const AST::StructDefinition* definition =
                lookup_struct_definition(member.type.struct_name);
            if (definition != nullptr &&
                default_constructor_index(definition) >= 0) {
                return emit_struct_default_constructor(
                    field_address, definition, member.location);
            }
        }
        return false;
    }

    void CodeGenerator::emit_struct_brace_initialization(const std::string& address,
        const AST::Type& struct_type, AST::ArrayInitializer* init) {
        require_lifecycle_functions(struct_type);

        AST::StructDefinition* def = const_cast<AST::StructDefinition*>(
            lookup_struct_definition(struct_type.struct_name));
        if (def == nullptr) { return; }

        if (def->is_union) {
            const bool global_initialization =
                !address.empty() && address.front() == '@';
            const UnionInitialization selection =
                union_initialization(def, init, global_initialization);
            if (!selection.valid) {
                return;
            }
            if (selection.member == nullptr) { return; }
            if (selection.zero_initialize) {
                return;
            }
            if (selection.initializer == nullptr) { return; }
            AST::Initializer* initializer =
                const_cast<AST::Initializer*>(selection.initializer);
            if (auto* nested =
                dynamic_cast<AST::ArrayInitializer*>(
                    initializer)) {
                if (selection.member->effective_type().is_struct_or_union()) {
                    emit_struct_brace_initialization(address,
                        selection.member->effective_type(), nested);
                } else if (selection.member->effective_type().kind ==
                    TypeKind::Array) {
                    emit_array_brace_initialization(address,
                        selection.member->effective_type(), nested);
                }
            } else if (auto* expression =
                dynamic_cast<AST::ExpressionInitializer*>(
                    initializer)) {
                ExprValue value = gen_expr(expression->expr.get());
                emit_aggregate_assign(address,
                    selection.member->effective_type(),
                    value, false,
                    lifecycle_transfer::is_move_source(
                        expression->expr.get()));
            }
            return;
        }

        if (init != nullptr && !def->constructor_names.empty()) {
            std::vector<AST::Expression*> arguments;
            bool expressions_only = true;

            for (const auto& element : init->elements) {
                auto* expression = dynamic_cast<AST::ExpressionInitializer*>(
                    element.get());
                if (expression == nullptr) {
                    expressions_only = false;
                    break;
                }
                arguments.push_back(expression->expr.get());
            }

            if (expressions_only && !init->lowered_ctor.empty()) {
                emit_explicit_constructor_call(address, init->lowered_ctor,
                    arguments, init->location);
                return;
            }
        }

        if (init != nullptr && init->elements.empty() &&
            def->constructor_names.empty()) {
            if (emit_struct_default_constructor(address, def, init->location)) {
                return;
            }
        }

        std::string struct_ir_type = llvm_type(struct_type);

        for (size_t i = 0; i < init->elements.size(); ++i) {
            if (i >= def->members.size()) { break; }
            const AST::StructDefinition::Member& member = def->members[i];
            std::string field_ptr = new_temp("field");
            emit_line(field_ptr + " = getelementptr inbounds " + struct_ir_type +
                ", ptr " + address + ", i32 0, i32 " + std::to_string(i));
            AST::Initializer* element = init->elements[i].get();

            if (auto* nested = dynamic_cast<AST::ArrayInitializer*>(element)) {
                if (member.effective_type().is_struct_or_union()) {
                    emit_struct_brace_initialization(field_ptr, member.type, nested);
                } else if (member.type.kind == TypeKind::Array) {
                    emit_array_brace_initialization(field_ptr, member.type, nested);
                }
            } else if (auto* e = dynamic_cast<AST::ExpressionInitializer*>(element)) {
                ExprValue value = gen_expr(e->expr.get());
                emit_aggregate_assign(field_ptr, member.type, value, false,
                    lifecycle_transfer::is_move_source(e->expr.get()));
            }
        }

        for (size_t i = init->elements.size(); i < def->members.size(); ++i) {
            const AST::StructDefinition::Member& member = def->members[i];
            if (!struct_member_needs_default_initialization(member)) {
                continue;
            }

            std::string field_ptr = new_temp("defaultfield");
            emit_line(field_ptr + " = getelementptr inbounds " + struct_ir_type +
                ", ptr " + address + ", i32 0, i32 " + std::to_string(i));
            emit_struct_member_initialization(member, field_ptr, true);
        }
    }

    void CodeGenerator::emit_constructor_member_defaults(const std::string& address,
        const AST::StructDefinition* def) {
        if (def == nullptr) { return; }

        const AST::Type struct_type = AST::Type::make_struct(def->name);
        const std::string struct_ir_type = llvm_type(struct_type);
        for (std::size_t i = 0; i < def->members.size(); ++i) {
            const AST::StructDefinition::Member& member = def->members[i];
            if (!struct_member_needs_default_initialization(member)) {
                continue;
            }

            std::string field_ptr = new_temp("constructor_default");
            emit_line(field_ptr + " = getelementptr inbounds " + struct_ir_type +
                ", ptr " + address + ", i32 0, i32 " + std::to_string(i));
            emit_struct_member_initialization(member, field_ptr, false);
        }
    }

    void CodeGenerator::emit_array_brace_initialization(const std::string& address,
        const AST::Type& array_type, AST::ArrayInitializer* init) {
        if (init == nullptr || !array_type.element_type) { return; }
        require_lifecycle_functions(array_type);
        const AST::Type& element_type = *array_type.element_type;
        const size_t provided = init->elements.size();
        const size_t count = std::min<size_t>(array_type.array_size.value_or(provided), provided);
        const std::string array_ir = llvm_type(array_type);

        for (size_t i = 0; i < count; ++i) {
            std::string element_ptr = new_temp("arrayelem");
            emit_line(element_ptr + " = getelementptr inbounds " + array_ir +
                ", ptr " + address + ", i64 0, i64 " + std::to_string(i));
            AST::Initializer* element = init->elements[i].get();
            if (auto* nested = dynamic_cast<AST::ArrayInitializer*>(element)) {
                if (element_type.is_struct_or_union()) {
                    emit_struct_brace_initialization(element_ptr, element_type, nested);
                } else if (element_type.kind == TypeKind::Array) {
                    emit_array_brace_initialization(element_ptr, element_type, nested);
                }
                continue;
            }

            if (auto* e = dynamic_cast<AST::ExpressionInitializer*>(element)) {
                ExprValue value = gen_expr(e->expr.get());
                emit_aggregate_assign(element_ptr, element_type, value, false,
                    lifecycle_transfer::is_move_source(e->expr.get()));
            }
        }

        const size_t total = array_type.array_size.value_or(count);
        bool needs_default_initialization = false;
            if (element_type.is_struct_or_union()) {
            const AST::StructDefinition* element_def =
                lookup_struct_definition(element_type);
            needs_default_initialization = element_def != nullptr &&
                default_constructor_index(element_def) >= 0 &&
                !lifecycle_transfer::is_trivial_operation(element_type,
                    lifecycle_transfer::TrivialOperation::Construct,
                    [this](const AST::Type& type) {
                        return lookup_struct_definition(type);
                    });
        }
        if (!needs_default_initialization) { return; }

        for (size_t i = count; i < total; ++i) {
            std::string element_ptr = new_temp("arrayfill");
            emit_line(element_ptr + " = getelementptr inbounds " + array_ir +
                ", ptr " + address + ", i64 0, i64 " + std::to_string(i));
            AST::ArrayInitializer empty(init->location,
                std::vector<std::unique_ptr<AST::Initializer>>{});
            emit_struct_brace_initialization(element_ptr, element_type, &empty);
        }
    }

}
