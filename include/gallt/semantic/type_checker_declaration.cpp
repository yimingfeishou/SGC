#include "../semantic/type_checker.hpp"
#include "../semantic/diagnosed_registry.hpp"
#include "type_checker_detail.hpp"
#include "lifecycle_transfer.hpp"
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

    void TypeChecker::check_extern_declaration(AST::ExternDeclaration* node) {
        if (node->return_type.contains(TypeKind::Reflect)) {
            report_error(node->location,
                ErrorCode::ReflectRuntimeContext,
                "reflect value cannot be used in a runtime context");
        }
        if (node->return_type.is_non_object_function_type()) {
            report_error(node->location, ErrorCode::ExpressionSyntaxError,
                "extern function cannot return an ordinary function type");
        }
        if (!is_complete_type(node->return_type) && node->return_type.kind != TypeKind::Void) {
            report_error(node->location, ErrorCode::ExpressionSyntaxError,
                "invalid return type in extern declaration");
            return;
        }

        for (const auto& p : node->parameters) {
            if (p.contains(TypeKind::Reflect)) {
                report_error(node->location,
                    ErrorCode::ReflectRuntimeContext,
                    "reflect value cannot be used in a runtime context");
            }
            if (p.kind == TypeKind::Void) {
                report_error(node->location, ErrorCode::VoidParameter,
                    "parameter cannot have void type in extern declaration");
            }
            if (p.is_non_object_function_type()) {
                report_error(node->location, ErrorCode::ExpressionSyntaxError,
                    "parameter cannot have ordinary function type in extern declaration");
            }

            if (!is_complete_type(p)) {
                report_error(node->location, ErrorCode::ExpressionSyntaxError,
                    "incomplete parameter type in extern declaration");
            }
        }

        Symbol sym = Symbol::make_function(
            node->name, node->return_type,
            node->parameters, node->param_names,
            node->location, nullptr);
        sym.c_variadic = node->c_variadic;
        sym.extern_node = node;
        Symbol* existing = sym_table_.lookup_current(node->name);

        if (existing != nullptr) {
            if (existing->kind != SymbolKind::Function) {
                report_error(node->location, ErrorCode::RedefinedIdentifier,
                    "identifier '" + node->name + "' already declared");
                return;
            }

            if (!sym_table_.declare_overload(sym)) {
                report_error(node->location, ErrorCode::RedefinedFunction,
                    "function '" + node->name +
                    "' already declared with the same parameter list");
                return;
            }

            if (std::vector<Symbol>* set = sym_table_.lookup_overloads(node->name)) {
                for (const Symbol& other : *set) {
                    if (&other == &(*set).back()) { continue; }

                    if (overloads_ambiguous_by_defaults(other, (*set).back())) {
                        report_error_template(node->location,
                            ErrorCode::OverloadAmbiguous, { node->name });
                        break;
                    }
                }
            }

            mangle_overload_set(node->name);
            return;
        }

        if (!sym_table_.declare(sym)) {
            report_error(node->location, ErrorCode::RedefinedFunction,
                "function '" + node->name + "' already declared");
            return;
        }

        sym_table_.declare_overload(sym);
    }

    bool TypeChecker::validate_export_function(AST::FunctionDefinition* node) {
        if (node->name == "main") {
            report_error(node->location, ErrorCode::ExportMainNotAllowed,
                "'main' cannot be declared export");
            return false;
        }
        if (node->is_variadic) {
            report_error_template(node->location,
                ErrorCode::ExportFunctionVariadic, { node->name });
            return false;
        }

        bool overloaded = false;

        for (auto& top : program_->top_levels) {
            if (top.get() == node) { continue; }
            if (auto* other = dynamic_cast<AST::FunctionDefinition*>(top.get())) {
                if (other->name == node->name) {
                    overloaded = true;
                    break;
                }
            } else if (auto* ext = dynamic_cast<AST::ExternDeclaration*>(top.get())) {
                if (ext->name == node->name) {
                    overloaded = true;
                    break;
                }
            }
        }

        if (!overloaded) {
            if (const std::vector<Symbol>* set = sym_table_.lookup_overloads(
                node->name)) {
                if (set->size() > 1) { overloaded = true; }
            }
        }

        if (overloaded) {
            report_error_template(node->location,
                ErrorCode::ExportFunctionCannotBeOverloaded, { node->name });
            return false;
        }

        std::string conflict_kind;

        if (const Symbol* existing = sym_table_.lookup(node->name)) {
            if (existing->kind != SymbolKind::Function) {
                conflict_kind = export_conflict_kind_name(existing->kind);
            }
        }

        if (conflict_kind.empty()) {
            for (auto& top : program_->top_levels) {
                if (top.get() == node) { continue; }
                if (auto* var = dynamic_cast<AST::VariableDeclaration*>(top.get())) {
                    if (var->name == node->name) {
                        conflict_kind = "variable";
                        break;
                    }
                } else if (auto* def = dynamic_cast<AST::StructDefinition*>(top.get())) {
                    if (def->name == node->name) {
                        conflict_kind = "type";
                        break;
                    }
                }
            }
        }

        if (!conflict_kind.empty()) {
            report_error_template(node->location,
                ErrorCode::ExportFunctionDeclarationConflict,
                { node->name, conflict_kind });
            return false;
        }
        return true;
    }

    bool TypeChecker::register_function_symbol(AST::FunctionDefinition* node) {
        const bool redefinition_already_reported =
            node->is_operator && redefined_operators_.count(node) != 0;

        if (auto* existing = sym_table_.lookup(node->name)) {
            if (existing->kind == SymbolKind::Function) {
                if (existing->function_node == nullptr) {
                    bool same_signature = !existing->c_variadic &&
                        !existing->is_variadic &&
                        existing->param_types.size() == node->parameters.size() &&
                        std::equal(existing->param_types.begin(), existing->param_types.end(),
                            node->parameters.begin());
                    if (same_signature) {
                        if (existing->type != node->return_type) {
                            report_error(node->location, ErrorCode::FunctionReturnTypeMismatch,
                                "function '" + node->name +
                                "' does not match its extern declaration return type");
                        }
                        existing->function_node = node;
                        existing->parameter_name_declarations.push_back(
                            node->param_names);

                        if (existing->param_names.empty() && !node->param_names.empty()) {
                            existing->param_names = node->param_names;
                        }
                    } else {
                        Symbol overload_sym = Symbol::make_function(node->name, node->return_type,
                            node->parameters, node->param_names, node->location, node,
                            node->is_variadic);
                        if (!sym_table_.declare_overload(overload_sym)) {
                            if (!redefinition_already_reported) {
                                report_error(node->location, ErrorCode::RedefinedFunction,
                                    "function '" + node->name +
                                    "' already defined with the same parameter list");
                            }
                            return false;
                        }

                        if (std::vector<Symbol>* set = sym_table_.lookup_overloads(node->name)) {
                            for (const Symbol& other : *set) {
                                if (&other == &(*set).back()) { continue; }
                                if (overloads_ambiguous_by_defaults(other, (*set).back())) {
                                    report_error_template(node->location,
                                        ErrorCode::OverloadAmbiguous,
                                        { node->name });
                                    break;
                                }
                            }
                        }

                        mangle_overload_set(node->name);
                    }
                } else {
                    Symbol overload_sym = Symbol::make_function(
                        node->name, node->return_type, node->parameters, node->param_names,
                        node->location, node, node->is_variadic);
                    if (!sym_table_.declare_overload(overload_sym)) {
                        if (!redefinition_already_reported) {
                            report_error(node->location, ErrorCode::RedefinedFunction,
                                "function '" + node->name +
                                "' already defined with the same parameter list");
                        }
                        return false;
                    }

                    if (std::vector<Symbol>* set = sym_table_.lookup_overloads(node->name)) {
                        for (const Symbol& other : *set) {
                            if (&other == &(*set).back()) { continue; }
                            if (overloads_ambiguous_by_defaults(other, (*set).back())) {
                                report_error_template(node->location,
                                    ErrorCode::OverloadAmbiguous,
                                    { node->name });
                                break;
                            }
                        }
                    }

                    mangle_overload_set(node->name);
                }
            } else {
                report_error(node->location, ErrorCode::RedefinedIdentifier,
                    "identifier '" + node->name + "' already declared as non-function");
                return false;
            }
        } else {
            Symbol sym = Symbol::make_function(
                node->name, node->return_type,
                node->parameters, node->param_names,
                node->location, node, node->is_variadic
            );
            if (!sym_table_.declare(sym)) {
                if (!redefinition_already_reported) {
                    report_error(node->location, ErrorCode::RedefinedFunction,
                        "function '" + node->name + "' already declared");
                }
                return false;
            }
            sym_table_.declare_overload(sym);
        }

        return true;
    }

    void TypeChecker::check_function_definition(AST::FunctionDefinition* node) {
        const std::size_t pack_depth = variadic_packs_.size();
        const AST::FunctionDefinition* saved_constexpr_owner = constexpr_owner_;

        if (node->name == "main" && node->is_constexpr_function) {
            report_error(node->location, ErrorCode::MainSignatureError,
                "main function may not be a compile-time function expression");
        }

        bool uses_reflect =
            node->return_type.contains(TypeKind::Reflect);
        if (node->return_type.kind != TypeKind::Reflect &&
            uses_reflect) {
            report_error(node->location,
                ErrorCode::ReflectRuntimeContext,
                "reflect value cannot be used in a runtime context");
        }
        for (const AST::Type& parameter : node->parameters) {
            uses_reflect = uses_reflect ||
                parameter.contains(TypeKind::Reflect);
            if (parameter.kind != TypeKind::Reflect &&
                parameter.contains(TypeKind::Reflect)) {
                report_error(node->location,
                    ErrorCode::ReflectRuntimeContext,
                    "reflect value cannot be used in a runtime context");
            }
        }
        if (uses_reflect && !node->is_constexpr_function) {
            report_error_template(node->location,
                ErrorCode::ReflectFunctionNotCompileTime,
                { node->name });
        }

        if (node->is_constexpr_function) {
            constexpr_owner_ = node;
            ++constexpr_owner_depth_;
        }

        if (node->is_export) {
            validate_export_function(node);
        }

        if (node->is_variadic) {
            if (node->parameters.empty() ||
                node->param_names.size() < node->parameters.size() ||
                node->param_names.back().empty()) {
                report_error(node->location, ErrorCode::VariadicParameterNotLast,
                    "a variadic parameter must be the last parameter in the parameter list");
            }

        if (node->name == "main") {
            report_error(node->location, ErrorCode::MainSignatureError,
                "main function may not declare a variadic parameter");
            }
        }

        if (node->return_type.is_non_object_function_type()) {
            report_error(node->location, ErrorCode::ExpressionSyntaxError,
                "function cannot return an ordinary function type");
            return;
        }

        if (!is_complete_type(node->return_type) && node->return_type.kind != TypeKind::Void) {
            report_error(node->location, ErrorCode::ExpressionSyntaxError,
                "invalid return type in function definition");
            return;
        }

        for (size_t i = 0; i < node->parameters.size(); ++i) {
            const auto& p = node->parameters[i];
            if (p.kind == TypeKind::Void) {
                report_error(node->location, ErrorCode::VoidParameter,
                    "parameter cannot have void type");
            }
            if (p.is_non_object_function_type()) {
                report_error(node->location, ErrorCode::ExpressionSyntaxError,
                    "parameter cannot have ordinary function type");
            }

            if (!is_complete_type(p) && p.kind != TypeKind::Void) {
                report_error(node->location, ErrorCode::ExpressionSyntaxError,
                    "incomplete parameter type for parameter " + std::to_string(i));
            }

            if (i < node->param_names.size() && !node->param_names[i].empty()) {
                for (size_t j = 0; j < i; ++j) {
                    if (node->param_names[j] == node->param_names[i]) {
                        report_error(node->location, ErrorCode::RedefinedIdentifier,
                            "parameter '" + node->param_names[i] + "' already declared");
                        break;
                    }
                }
            }
        }

        if (preregistered_functions_.count(node) == 0) {
            if (!register_function_symbol(node)) {
                return;
            }
        }

        enter_scope();

        for (size_t i = 0; i < node->parameters.size(); ++i) {
            std::string pname = (i < node->param_names.size() && !node->param_names[i].empty())
                ? node->param_names[i]
                : "_param" + std::to_string(i);
            AST::Type parameter_type = node->parameters[i];
            bind_struct_type_identity(parameter_type, node->owning_struct);
            Symbol param_sym = Symbol::make_parameter(
                pname, std::move(parameter_type),
                node->location, i
            );
            if (!sym_table_.declare(param_sym)) {
                report_error(node->location, ErrorCode::RedefinedIdentifier,
                    "parameter '" + pname + "' already declared");
            }
        }

        current_function_ = node;

        if (node->is_variadic && !node->parameters.empty() &&
            node->param_names.size() == node->parameters.size() &&
            !node->param_names.back().empty()) {
            VariadicPack pack;
            pack.name = node->param_names.back();
            pack.element = node->parameters.back();
            variadic_packs_.push_back(std::move(pack));
        }

        for (size_t i = 0; i < node->param_defaults.size() && i < node->parameters.size(); ++i) {
            if (node->param_defaults[i] == nullptr) { continue; }
            AST::Type default_type = check_expression(node->param_defaults[i].get());

            if (!default_type.is_error() &&
                !can_implicit_convert(default_type, node->parameters[i])) {
                report_error(node->param_defaults[i]->location,
                    ErrorCode::FunctionArgTypeMismatch,
                    "default argument " + std::to_string(i + 1) + " of function '" +
                    node->name + "' has type '" + default_type.to_string() +
                    "' which does not match parameter type '" +
                    node->parameters[i].to_string() + "'");
            }
        }

        if (node->body) {
            check_statement(node->body.get());
        }

        if (node->is_constexpr_function &&
            node->return_type.kind != TypeKind::Void) {
            bool has_return = false;
            std::function<void(AST::Statement*)> check_return_presence = [&](AST::Statement* stmt) {
                if (auto* ret = dynamic_cast<AST::ReturnStatement*>(stmt)) {
                    has_return = true;
                } else if (auto* block = dynamic_cast<AST::Block*>(stmt)) {
                    for (auto& s : block->statements) {
                        check_return_presence(s.get());
                    }
                } else if (auto* ifs = dynamic_cast<AST::IfStatement*>(stmt)) {
                    check_return_presence(ifs->then_block.get());
                    if (ifs->else_block) {
                        check_return_presence(ifs->else_block.get());
                    }
                } else if (auto* for_ = dynamic_cast<AST::ForStatement*>(stmt)) {
                    check_return_presence(for_->body.get());
                } else if (auto* while_ = dynamic_cast<AST::WhileStatement*>(stmt)) {
                    check_return_presence(while_->body.get());
                }
                };

            check_return_presence(node->body.get());

            if (!has_return) {
                report_error(node->location, ErrorCode::MissingReturnStatement,
                    "non-void compile-time function expression '" + node->name +
                    "' is missing a return statement");
            }
        }

        exit_scope();
        variadic_packs_.resize(pack_depth);
        current_function_ = nullptr;

        if (node->is_constexpr_function) {
            validate_constexpr_types(node);

            if (node->body != nullptr) {
                validate_constexpr_statement(node->body.get());
            }

            --constexpr_owner_depth_;
            constexpr_owner_ = saved_constexpr_owner;
        }
    }

    void TypeChecker::check_struct_definition(AST::StructDefinition* node) {
        if (node->is_union && !node->special_members.empty()) {
            report_error_template(node->location,
                ErrorCode::SpecialMemberOnNonStruct, { node->name });
        }

        for (const auto& special : node->special_members) {
            for (const AST::Type& parameter : special->parameters) {
                if (parameter.is_non_object_function_type()) {
                    report_error(special->location,
                        ErrorCode::ExpressionSyntaxError,
                        "special member parameter cannot have ordinary function type");
                }
            }
        }

        for (size_t i = 0; i < node->members.size(); ++i) {
            for (size_t j = i + 1; j < node->members.size(); ++j) {
                if (node->members[i].name == node->members[j].name) {
                    report_error(node->members[j].location, ErrorCode::RedefinedIdentifier,
                        "aggregate member '" + node->members[j].name +
                        "' already defined");
                }
            }
        }

        for (auto& member : node->members) {
            const AST::Type member_type = member.effective_type();
            if (member_type.is_non_object_function_type()) {
                report_error(member.location, ErrorCode::ExpressionSyntaxError,
                    "aggregate member cannot have ordinary function type");
                continue;
            }
            if (node->is_union) {
                const StructDefinitionLookup lookup =
                    [this](const AST::Type& candidate)
                        -> const AST::StructDefinition* {
                    return get_struct_definition(candidate.struct_name);
                };
                const bool trivial =
                    lifecycle_transfer::is_implementation_trivial(
                        member_type,
                        lifecycle_transfer::LifecycleOperation::Construct,
                        lookup) &&
                    lifecycle_transfer::is_implementation_trivial(
                        member_type,
                        lifecycle_transfer::LifecycleOperation::Destruct,
                        lookup) &&
                    lifecycle_transfer::is_implementation_trivial(
                        member_type,
                        lifecycle_transfer::LifecycleOperation::CopyConstruct,
                        lookup) &&
                    lifecycle_transfer::is_implementation_trivial(
                        member_type,
                        lifecycle_transfer::LifecycleOperation::MoveConstruct,
                        lookup) &&
                    lifecycle_transfer::is_implementation_trivial(
                        member_type,
                        lifecycle_transfer::LifecycleOperation::CopyAssign,
                        lookup) &&
                    lifecycle_transfer::is_implementation_trivial(
                        member_type,
                        lifecycle_transfer::LifecycleOperation::MoveAssign,
                        lookup);
                if (!trivial) {
                    report_error_template(member.location,
                        ErrorCode::UnionNonTrivialMember,
                        { node->name, member_type.to_string() });
                }
            }
            if (member.type.contains(TypeKind::Reflect) ||
                (member.function_pointer_type.has_value() &&
                    member.function_pointer_type->contains(
                        TypeKind::Reflect))) {
                report_error(member.location,
                    ErrorCode::ReflectRuntimeContext,
                    "reflect value cannot be used in a runtime context");
            }

            if (member.array_size.has_value() && !member.type.array_size.has_value() &&
                member.type.kind == TypeKind::Array) {
                member.type.array_size = member.array_size;
            }

            if (member.type.kind == TypeKind::Array && !member.array_size.has_value() &&
                member.array_size_expr != nullptr) {
                auto value = evaluate_const_integer_expression(member.array_size_expr.get());
                if (value.has_value() && *value > 0) {
                    member.array_size = static_cast<std::size_t>(*value);
                    member.type.array_size = member.array_size;
                } else {
                    report_error(member.location, ErrorCode::ArraySizeNotConstant,
                    "array size in a declaration must be a constant integer expression");
                }
            }

            AST::Type& mem_type = member.type;
            std::vector<std::string> containment_visited;
            containment_visited.push_back(node->name);
            if (type_contains_struct_by_value(mem_type, node->name,
                containment_visited)) {
                report_error(member.location, ErrorCode::StructSelfRefNonPtr,
                    "aggregate cannot directly contain itself; use pointer");
            }

            if (mem_type.kind == TypeKind::Pointer && mem_type.pointee_type) {
                if (mem_type.pointee_type->is_struct_or_union() &&
                    mem_type.pointee_type->struct_name == node->name) {
                }
            }

            if (!is_complete_type(mem_type) && mem_type.kind != TypeKind::Void) {
                if (!(mem_type.kind == TypeKind::Pointer && mem_type.pointee_type &&
                    mem_type.pointee_type->is_struct_or_union() &&
                    get_struct_definition(mem_type.pointee_type->struct_name) == nullptr)) {
                    report_error(member.location, ErrorCode::ExpressionSyntaxError,
                        "incomplete type for aggregate member '" + member.name + "'");
                }
            }

            if (mem_type.kind == TypeKind::Function) {
                if (!is_complete_type(*mem_type.return_type) && mem_type.return_type->kind != TypeKind::Void) {
                    report_error(member.location, ErrorCode::ExpressionSyntaxError,
                        "invalid return type in function pointer member '" + member.name + "'");
                }
                for (const auto& p : mem_type.parameter_types) {
                    if (p.kind == TypeKind::Void) {
                        report_error(member.location, ErrorCode::VoidParameter,
                            "parameter cannot have void type in function pointer member");
                    }
                }
            }

            if (member.array_size.has_value() && member.array_size.value() == 0) {
                report_error(member.location, ErrorCode::ExpressionSyntaxError,
                    "array size must be positive");
            }

            if (member.initializer && !node->is_union) {
                if (auto* expr_init = dynamic_cast<AST::ExpressionInitializer*>(member.initializer.get())) {
                    AST::Type init_type = check_expression(expr_init->expr.get());
                    if (!init_type.is_error() && !can_implicit_convert(init_type, mem_type)) {
                        report_error(member.location, ErrorCode::StructMemberTypeMismatch,
                            "initializer type '" + init_type.to_string() +
                            "' cannot be converted to member type '" + mem_type.to_string() + "'");
                    }
                    if (!init_type.is_error()) {
                        check_copy_move_initialization(expr_init->expr.get(), init_type,
                            mem_type, member.location);
                    }
                } else if (auto* arr_init = dynamic_cast<AST::ArrayInitializer*>(member.initializer.get())) {
                    if (mem_type.kind != TypeKind::Array) {
                        report_error(member.location, ErrorCode::StructMemberTypeMismatch,
                            "array initializer for non-array member");
                    } else {
                        size_t elem_count = arr_init->elements.size();
                        if (!mem_type.array_size.has_value()) {
                            if (elem_count == 0) {
                                report_error(member.location, ErrorCode::EmptyArrayInitializer,
                                    "cannot infer array size from empty initializer");
                            } else {
                                mem_type.array_size = elem_count;
                                member.array_size = elem_count;
                            }
                        }

                        if (mem_type.array_size.has_value() && mem_type.array_size.value() != elem_count) {
                            report_error(member.location, ErrorCode::ArrayLengthMismatch,
                                "array initializer size " + std::to_string(elem_count) +
                                " does not match declared size " + std::to_string(mem_type.array_size.value()));
                        }

                        auto elem_type = mem_type.element_type;
                        for (auto& elem : arr_init->elements) {
                            if (auto* e = dynamic_cast<AST::ExpressionInitializer*>(elem.get())) {
                                AST::Type etype = check_expression(e->expr.get());
                                if (!etype.is_error() &&
                                    !can_implicit_convert(etype, *elem_type)) {
                                    report_error(member.location, ErrorCode::StructMemberTypeMismatch,
                                        "array element type mismatch");
                                }
                                if (!etype.is_error()) {
                                    check_copy_move_initialization(e->expr.get(), etype,
                                        *elem_type, member.location);
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    void TypeChecker::check_copy_move_initialization(const AST::Expression* expr,
        const AST::Type& source_type, const AST::Type& target_type, SourceLocation loc) {
        if (expr == nullptr) { return; }
        if (!target_type.is_struct_or_union() ||
            !source_type.is_struct_or_union()) {
            return;
        }
        if (target_type.struct_name != source_type.struct_name) { return; }

        if (auto* primary = dynamic_cast<const AST::PrimaryExpression*>(expr)) {
            if (primary->kind == AST::PrimaryExpression::Kind::CopyMove &&
                (primary->copy_move_kind ==
                        AST::PrimaryExpression::CopyMoveKind::DeepCopy ||
                    primary->copy_move_kind ==
                        AST::PrimaryExpression::CopyMoveKind::ShallowCopy)) {
                return;
            }
        }

        if (is_move_source(expr)) {
            const bool relaxed = lifecycle_transfer::is_temporary_source(expr);
            if (!relaxed && !type_is_move_constructible(target_type)) {
                report_error_template(loc,
                    move_violation_code(target_type, false),
                    { target_type.struct_name });
            }
        } else if (!type_is_copy_constructible(target_type)) {
            report_error_template(loc,
                copy_violation_code(target_type, false),
                { target_type.struct_name });
        }
    }

    void TypeChecker::check_variable_declaration(AST::VariableDeclaration* decl) {
        const std::size_t errors_before = diag_.error_count();
        bind_struct_type_identity(decl->type, current_function_ != nullptr
            ? current_function_->owning_struct : nullptr);
        if (decl->type.is_non_object_function_type()) {
            report_error(decl->location, ErrorCode::ExpressionSyntaxError,
                "variable cannot have ordinary function type");
            return;
        }
        const bool object_is_const = decl->type.is_const ||
            (decl->type.kind == TypeKind::Array && decl->type.element_type &&
                decl->type.element_type->is_const);

        const bool direct_reflect =
            decl->type.kind == TypeKind::Reflect;
        const bool nested_reflect =
            decl->type.contains(TypeKind::Reflect) && !direct_reflect;
        const bool runtime_function =
            current_function_ != nullptr &&
            !current_function_->is_constexpr_function;
        if (nested_reflect ||
            (direct_reflect &&
                (runtime_function || !object_is_const ||
                decl->initializer == nullptr))) {
            report_error(decl->location,
                ErrorCode::ReflectRuntimeContext,
                "reflect value cannot be used in a runtime context");
        }

        if (type_has_unresolved_generic(decl->type)) {
            check_initializer_expressions(decl->initializer.get());
            Symbol sym = Symbol::make_variable(decl->name, decl->type, decl->location,
                  decl->initializer != nullptr);
            sym.variable_node = decl;
            if (object_is_const) { sym.is_mutable = false; }
            sym_table_.declare(sym);
            return;
        }

        if (object_is_const) {
            check_const_declaration(decl);
        }

        if (decl->type.kind == TypeKind::Array) {
            if (decl->array_size.has_value() && !decl->type.array_size.has_value()) {
                decl->type.array_size = decl->array_size;
            }
            if (!decl->array_size.has_value() && decl->type.array_size.has_value()) {
                decl->array_size = decl->type.array_size;
            }
            if (!decl->array_size.has_value() && decl->array_size_expr != nullptr) {
                if (expression_mentions_variadic_pack(decl->array_size_expr.get())) {
                    report_error(decl->array_size_expr->location,
                        ErrorCode::ParameterPackInConstantExpression,
                        "a variadic parameter pack cannot be used in a compile-time constant expression");
                }
                auto value = evaluate_const_integer_expression(decl->array_size_expr.get());
                if (value.has_value() && *value > 0) {
                    decl->type.array_size = static_cast<std::size_t>(*value);
                    decl->array_size = static_cast<std::size_t>(*value);
                } else {
                    report_error(decl->array_size_expr->location,
                        ErrorCode::ArraySizeNotConstant,
                        "array size in a declaration must be a constant integer expression");
                }
            }
        }

        if (decl->type.kind == TypeKind::Array && !decl->array_size.has_value()) {
            if (auto* arr_init = dynamic_cast<AST::ArrayInitializer*>(decl->initializer.get())) {
                if (!arr_init->elements.empty()) {
                    decl->type.array_size = arr_init->elements.size();
                    decl->array_size = arr_init->elements.size();
                } else {
                    report_error(decl->location, ErrorCode::EmptyArrayInitializer,
                        "cannot infer array size from an empty initializer");
                    return;
                }
            }
        }

        if (!is_complete_type(decl->type) && decl->type.kind != TypeKind::Void) {
            report_error(decl->location, ErrorCode::ExpressionSyntaxError,
                "incomplete type in variable declaration");
            return;
        }

        if (decl->type.kind == TypeKind::Void) {
            report_error(decl->location, ErrorCode::ExpressionSyntaxError,
                "variable cannot have void type");
            return;
        }

        if (auto* existing = sym_table_.lookup_current(decl->name)) {
            report_error(decl->location, ErrorCode::RedefinedIdentifier,
                "variable '" + decl->name + "' already declared in this scope");
            return;
        }

        if (const std::vector<Symbol>* set =
                sym_table_.current_scope().overloads(decl->name)) {
            if (!set->empty()) {
                report_error(decl->location, ErrorCode::RedefinedIdentifier,
                    "variable '" + decl->name +
                    "' conflicts with a function of the same name in this scope");
                return;
            }
        }

        if (decl->type.kind == TypeKind::Array) {
            if (!decl->array_size.has_value()) {
                if (decl->initializer) {
                    if (auto* arr_init = dynamic_cast<AST::ArrayInitializer*>(decl->initializer.get())) {
                        size_t size = arr_init->elements.size();
                        if (size == 0) {
                            report_error(decl->location, ErrorCode::EmptyArrayInitializer,
                                "cannot infer array size from empty initializer");
                            return;
                        }
                        decl->type.array_size = size;
                        decl->array_size = size;
                    } else if (auto* expr_init = dynamic_cast<AST::ExpressionInitializer*>(decl->initializer.get())) {
                        report_error(decl->location, ErrorCode::ExpressionSyntaxError,
                            "array initializer must be a braced list");
                        return;
                    } else {
                        report_error(decl->location, ErrorCode::ExpressionSyntaxError,
                            "array size must be specified or inferred from initializer");
                        return;
                    }
                } else {
                    report_error(decl->location, ErrorCode::ArraySizeNotConstant,
                        "array size must be specified");
                    return;
                }
            } else if (decl->array_size.value() == 0) {
                report_error(decl->location, ErrorCode::ExpressionSyntaxError,
                    "array size must be positive");
                return;
            }
        }

        if (decl->initializer) {
            if (decl->type.is_struct_or_union()) {
                if (auto* arr_init =
                    dynamic_cast<AST::ArrayInitializer*>(decl->initializer.get())) {
                    if (arr_init->from_paren_call && arr_init->elements.size() == 1) {
                        if (auto* element = dynamic_cast<AST::ExpressionInitializer*>(
                            arr_init->elements[0].get())) {
                            AST::Type element_type = check_expression(element->expr.get());
                            if (element_type.kind == TypeKind::Pointer ||
                                element_type.kind == TypeKind::Function) {
                                auto conversion = std::make_unique<AST::PostfixExpression>(
                                    decl->location, std::move(element->expr),
                                    AST::PostfixExpression::Operator::Cast, nullptr,
                                    std::vector<std::unique_ptr<AST::Expression>>{},
                                    decl->type);
                                decl->initializer =
                                    std::make_unique<AST::ExpressionInitializer>(
                                        decl->location, std::move(conversion));
                            }
                        }
                    }
                }
            }

            if (auto* expr_init = dynamic_cast<AST::ExpressionInitializer*>(decl->initializer.get())) {
                const AST::Type* saved_expected = expected_type_;
                expected_type_ = &decl->type;
                AST::Type init_type = check_expression(expr_init->expr.get());
                expected_type_ = saved_expected;

                if (init_type.kind == TypeKind::Reflect &&
                    decl->type.kind != TypeKind::Reflect) {
                    report_error(expr_init->location,
                        ErrorCode::ReflectRuntimeContext,
                        "reflect value cannot be used in a runtime context");
                }

                check_copy_move_initialization(expr_init->expr.get(), init_type,
                    decl->type, decl->location);

                bool is_null = false;
                if (auto* primary = dynamic_cast<AST::PrimaryExpression*>(expr_init->expr.get())) {
                    if (primary->kind == AST::PrimaryExpression::Kind::Null) {
                        is_null = true;
                    }
                }

                bool const_drop_reported = false;
                if (decl->type.kind == TypeKind::Pointer &&
                    init_type.kind == TypeKind::Pointer &&
                    decl->type.pointee_type && init_type.pointee_type &&
                    !const_qualification_ok(*init_type.pointee_type,
                        *decl->type.pointee_type) &&
                    is_address_of_const_identifier(expr_init->expr.get())) {
                    report_error(expr_init->location, ErrorCode::ConstModification,
                        "cannot remove const qualification from an address-of expression");
                    const_drop_reported = true;
                }

                if (decl->type.kind == TypeKind::Function &&
                    init_type.kind == TypeKind::Function &&
                    !function_signatures_match(decl->type, init_type)) {
                    if (decl->type.is_variadic || init_type.is_variadic ||
                        decl->type.is_c_variadic || init_type.is_c_variadic) {
                        report_error_template(decl->location,
                            ErrorCode::VariadicFunctionPointerSignatureMismatch,
                            { decl->type.to_string(), init_type.to_string() });
                    } else {
                        report_error(decl->location, ErrorCode::FuncPtrTypeMismatch,
                            "function pointer type mismatch: expected '" +
                            decl->type.to_string() + "', got '" +
                            init_type.to_string() + "'");
                    }
                } else if (decl->type.kind == TypeKind::Pointer &&
                    init_type.kind == TypeKind::Pointer &&
                    decl->type.pointee_type && init_type.pointee_type &&
                    decl->type.pointee_type->kind != TypeKind::Void &&
                    init_type.pointee_type->kind != TypeKind::Void &&
                    !(types_equal_modulo_const(*decl->type.pointee_type,
                        *init_type.pointee_type) &&
                        const_qualification_ok(*init_type.pointee_type,
                            *decl->type.pointee_type)) &&
                    !const_drop_reported) {
                    report_error(decl->location, ErrorCode::PointerTypeMismatch,
                        "cannot initialize pointer '" + decl->name +
                        "' of type '" + decl->type.to_string() + "' with '" +
                        init_type.to_string() + "'");
                } else if (!init_type.is_error() &&
                   (!is_null ||
                       (decl->type.kind != TypeKind::Pointer &&
                           !(decl->type.kind == TypeKind::Function &&
                               decl->type.function_pointer))) &&
                   !const_drop_reported) {
                    if (!can_implicit_convert(init_type, decl->type)) {
                        report_error(decl->location, ErrorCode::AssignmentTypeMismatch,
                           "cannot initialize variable '" + decl->name +
                           "' with type '" + init_type.to_string() +
                           "' (expected '" + decl->type.to_string() + "')");
                    }
                }
            } else if (auto* arr_init = dynamic_cast<AST::ArrayInitializer*>(decl->initializer.get())) {
                if (decl->type.is_struct_or_union()) {
                    check_struct_initializer(arr_init, decl->type, decl->location);
                } else if (decl->type.kind != TypeKind::Array) {
                    report_error(decl->location, ErrorCode::AssignmentTypeMismatch,
                        "array initializer for non-array variable");
                } else {
                    check_array_initializer(arr_init, decl->type, decl->location);
                }
            }
        }
        if (object_is_const &&
            (decl->initializer || decl->constructed_by_lowering) &&
            !initializer_has_side_effect(decl->initializer.get()) &&
            initializer_has_implicit_side_effect(decl)) {
            report_error_template(decl->location,
                ErrorCode::ConstantInitializerSideEffect,
                { decl->name });
        }

        Symbol sym = Symbol::make_variable(decl->name, decl->type, decl->location,
            decl->initializer != nullptr);
        sym.variable_node = decl;
        if (constexpr_owner_ != nullptr &&
            current_function_ == constexpr_owner_) {
            constexpr_local_declarations_.insert(decl);
        }
        if (object_is_const) {
            sym.is_mutable = false;
        }

        if (!sym_table_.declare(sym)) {
            report_error(decl->location, ErrorCode::RedefinedIdentifier,
                "variable '" + decl->name + "' already declared");
        }

        if (diag_.error_count() == errors_before) {
            record_constexpr_declaration(decl);
        }
    }

    void TypeChecker::check_struct_initializer(AST::ArrayInitializer* init,
        const AST::Type& struct_type, SourceLocation loc) {
        if (init == nullptr) { return; }
        AST::StructDefinition* def = struct_type.resolved_struct;
        if (def == nullptr) {
            def = get_struct_definition(struct_type.struct_name);
        }
        if (def == nullptr) {
            if (type_has_unresolved_generic(struct_type)) {
                check_initializer_expressions(init);
                return;
            }
            report_error(loc, ErrorCode::ExpressionSyntaxError,
                "unknown struct type '" + struct_type.struct_name + "'");
            return;
        }

        if (report_runtime_pack_expansion_in_initializer(init)) {
            return;
        }

        if (!def->constructor_names.empty()) {
            std::vector<AST::Expression*> arguments;
            std::vector<AST::Type> argument_types;
            std::vector<bool> argument_is_null;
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

            if (!expressions_only) {
                check_initializer_expressions(init);
                report_error(init->location,
                    ErrorCode::FunctionArgTypeMismatch,
                    "constructor arguments for type '" +
                    struct_type.struct_name + "' must be expressions");
                return;
            }

            bool arity_matches = false;
            for (const auto& member : def->special_members) {
                if (member == nullptr ||
                    member->kind != AST::SpecialMemberFunction::Kind::Constructor) {
                    continue;
                }

                std::size_t required = member->parameters.size();
                for (std::size_t i = member->parameter_defaults.size(); i > 0; --i) {
                    if (member->parameter_defaults[i - 1] != nullptr) {
                        required = i - 1;
                    } else {
                        break;
                    }
                }

                if (arguments.size() >= required &&
                    arguments.size() <= member->parameters.size()) {
                    arity_matches = true;
                    break;
                }
            }

            if (!arity_matches) {
                check_initializer_expressions(init);
                report_error(init->location,
                    ErrorCode::FunctionArgCountMismatch,
                    "no constructor of '" + struct_type.struct_name +
                    "' matches " + std::to_string(arguments.size()) +
                    " argument(s)");
                return;
            }

            for (AST::Expression* argument : arguments) {
                argument_types.push_back(check_expression(argument));
                bool is_null = false;
                if (auto* primary =
                    dynamic_cast<AST::PrimaryExpression*>(argument)) {
                    is_null = primary->kind == AST::PrimaryExpression::Kind::Null;
                }
                argument_is_null.push_back(is_null);
            }

            Symbol* ctor = resolve_constructor_overload(
                struct_type.struct_name, argument_types, argument_is_null,
                init->location);
            if (ctor != nullptr && ctor->function_node != nullptr) {
                init->lowered_ctor = ctor->function_node->name;
            }
            return;
        }

        if (def->is_union && init->elements.size() > 1) {
            report_error(init->location,
                ErrorCode::UnionInitializerTooManyMembers, "");
            return;
        }

        if (init->elements.size() > def->members.size()) {
            report_error(loc, ErrorCode::StructInitLengthMismatch,
                "struct initializer has too many elements; expected at most " +
                std::to_string(def->members.size()) + ", got " +
                std::to_string(init->elements.size()));
            return;
        }

        auto check_member_expression = [&](AST::Expression* e, const AST::Type& target) {
            const AST::Type* saved = expected_type_;
            expected_type_ = &target;
            AST::Type result = check_expression(e);
            expected_type_ = saved;
            return result;
        };
        for (std::size_t i = 0; i < init->elements.size(); ++i) {
            const auto& member = def->members[i];
            const AST::Type member_type =
                member.function_pointer_type.has_value()
                ? *member.function_pointer_type
                : member.type;
            AST::Initializer* element = init->elements[i].get();
            if (auto* nested = dynamic_cast<AST::ArrayInitializer*>(element)) {
                if (member_type.is_struct_or_union()) {
                    check_struct_initializer(nested, member_type, loc);
                } else if (member_type.kind == TypeKind::Array) {
                    check_array_initializer(nested, member_type, loc);
                } else {
                    report_error(element->location, ErrorCode::ExpressionSyntaxError,
                        "struct member requires an expression initializer");
                }
                continue;
            }

            auto* e = dynamic_cast<AST::ExpressionInitializer*>(element);
            if (e == nullptr) { continue; }

            if (member_type.kind == TypeKind::Array) {
                report_error(e->location, ErrorCode::StructMemberTypeMismatch,
                    "array member '" + member.name + "' requires a braced initializer");
                check_member_expression(e->expr.get(), member_type);
                continue;
            }

            AST::Type init_type = check_member_expression(e->expr.get(), member_type);
            if (member_type.kind == TypeKind::Function &&
                member_type.function_pointer &&
                init_type.kind == TypeKind::Function &&
                !init_type.function_pointer) {
                init_type.function_pointer = true;
            }
            bool compatible = can_implicit_convert(init_type, member_type);
            if (!compatible &&
                member_type.kind == TypeKind::Function &&
                member_type.function_pointer &&
                is_null_literal_expr(e->expr.get())) {
                compatible = true;
            }
            if (!init_type.is_error() && !compatible) {
                report_error(e->location, ErrorCode::StructMemberTypeMismatch,
                    "initializer for member '" + member.name + "' does not match its type");
            }
            if (!init_type.is_error()) {
                check_copy_move_initialization(e->expr.get(), init_type, member_type,
                    e->location);
            }
        }
    }

    void TypeChecker::check_array_initializer(AST::ArrayInitializer* init,
        const AST::Type& array_type, SourceLocation loc) {
        if (init == nullptr || array_type.kind != TypeKind::Array) { return; }
        if (type_has_unresolved_generic(array_type)) {
            check_initializer_expressions(init);
            return;
        }
        AST::Type element = array_type.element_type ? *array_type.element_type
            : AST::Type::make_void();

        if (report_runtime_pack_expansion_in_initializer(init)) {
            return;
        }

        const std::size_t provided = init->elements.size();
        if (array_type.array_size.has_value()) {
            if (provided != array_type.array_size.value()) {
                report_error(loc, ErrorCode::ArrayLengthMismatch,
                    "initializer length " + std::to_string(provided) +
                    " does not match array size " +
                    std::to_string(array_type.array_size.value()));
            }
        } else if (provided == 0) {
            report_error(loc, ErrorCode::EmptyArrayInitializer,
                "cannot infer array size from empty initializer");
        }

        for (auto& item : init->elements) {
            if (auto* nested = dynamic_cast<AST::ArrayInitializer*>(item.get())) {
                if (element.is_struct_or_union()) {
                    check_struct_initializer(nested, element, item->location);
                } else if (element.kind == TypeKind::Array) {
                    check_array_initializer(nested, element, item->location);
                } else {
                    report_error(item->location, ErrorCode::AssignmentTypeMismatch,
                        "nested braced initializer for a non-aggregate element");
                }
                continue;
            }

            auto* e = dynamic_cast<AST::ExpressionInitializer*>(item.get());
            if (e == nullptr) { continue; }
            const AST::Type* saved_expected = expected_type_;
            expected_type_ = &element;
            AST::Type value_type = check_expression(e->expr.get());
            expected_type_ = saved_expected;

            if (element.kind == TypeKind::Array) {
                report_error(e->location, ErrorCode::AssignmentTypeMismatch,
                    "array element requires a braced initializer");
                continue;
            }
            if (!value_type.is_error() && !can_implicit_convert(value_type, element)) {
                report_error(e->location, ErrorCode::AssignmentTypeMismatch,
                    "array element type mismatch");
            }
            if (!value_type.is_error()) {
                check_copy_move_initialization(e->expr.get(), value_type, element,
                    e->location);
            }
        }
    }

    void TypeChecker::check_initializer_expressions(AST::Initializer* init) {
        if (init == nullptr) { return; }

        if (auto* expr_init = dynamic_cast<AST::ExpressionInitializer*>(init)) {
            check_expression(expr_init->expr.get());
            return;
        }

        if (auto* arr_init = dynamic_cast<AST::ArrayInitializer*>(init)) {
            for (auto& element : arr_init->elements) {
                check_initializer_expressions(element.get());
            }
        }
    }

}
