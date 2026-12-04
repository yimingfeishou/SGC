#include "generic_expander.hpp"
#include "generic_expander_detail.hpp"
#include "reflection.hpp"
#include "type_checker_detail.hpp"
#include "../parser/ast_visitor.hpp"
#include "constant_folding.hpp"
#include "../lexer/lexer.hpp"
#include "../parser/parser.hpp"
#include <algorithm>
#include <cstdlib>
#include <cstdio>
#include <functional>
#include <map>
#include <set>

using namespace gallt::AST;

namespace gallt {
    using namespace generic_expander_detail;
    using namespace type_checker_detail;

    std::unique_ptr<Expression> GenericExpander::rewrite_property_expression(
        const PostfixExpression* expr, const Substitution& sub) {
        if (expr == nullptr ||
            expr->op ==
                PostfixExpression::Operator::FunctionCall) {
            return nullptr;
        }
        if (auto reflection =
            rewrite_reflection_property(expr, sub)) {
            return reflection;
        }
        if (expr == nullptr ||
            expr->op != PostfixExpression::Operator::Dot) {
            return nullptr;
        }
        std::string parameter;
        AST::Type receiver_type;
        if (!property_receiver_type(expr->base.get(), sub, receiver_type, parameter)) {
            return nullptr;
        }

        if (expr->member_name == "size" || expr->member_name == "align") {
            long long value = 0;
            std::size_t size = 0;
            std::size_t align = 0;
            const bool resolved = layout_of_composite_type(
                receiver_type, size, align, sub);
            if (!resolved) {
                report(expr->location, ErrorCode::CompileTimePropertyNotApplicable,
                    std::vector<std::string>{ expr->member_name, parameter });
                value = 0;
            } else {
                value = static_cast<long long>(
                    expr->member_name == "align" ? align : size);
            }

            return make_constant_literal(expr->location,
                ConstantValue{ value, 0.0, false, false, std::string() });
        }
        if (expr->member_name == "typename") {
            ConstantValue value;
            value.is_string = true;
            if (auto* prim = dynamic_cast<const PrimaryExpression*>(expr->base.get())) {
                auto constant_type = sub.constant_types.find(prim->identifier);
                if (constant_type != sub.constant_types.end() &&
                    constant_type->second.kind == TypeKind::String) {
                    auto constant = sub.constants.find(prim->identifier);
                    if (constant != sub.constants.end() && constant->second.is_string) {
                        value.string_value = constant->second.string_value;
                        return make_constant_literal(expr->location, value);
                    }
                }
            }
            value.string_value = receiver_type.to_reflection_string();
            return make_constant_literal(expr->location, value);
        }

        if (expr->member_name.rfind("is_", 0) == 0 ||
            expr->member_name.rfind("has_", 0) == 0) {
            bool value = false;
            const std::size_t errors_before = diag_.error_count();

            if (eval_bool_property(expr->base.get(), expr->member_name, {}, sub, value)) {
                return make_bool_literal(expr->location, value);
            }

            if (diag_.error_count() == errors_before &&
                !is_bool_property_name(expr->member_name)) {
                report(expr->location,
                    ErrorCode::UnknownCompileTimeProperty,
                    std::vector<std::string>{ expr->member_name });
            } else if (diag_.error_count() == errors_before) {
                report(expr->location,
                    ErrorCode::CompileTimePropertyNotApplicable,
                    std::vector<std::string>{
                        expr->member_name, parameter });
            }
            return make_bool_literal(expr->location, false);
        }

        return nullptr;
    }

    AST::ReflectTargetKind GenericExpander::reflect_target_kind(
        const AST::ReflectExpression& reflection,
        const Substitution& sub) const {
        if (reflection.target_kind !=
            ReflectTargetKind::Unresolved) {
            return reflection.target_kind;
        }
        if (!reflection.has_type_target) {
            return reflection.target_expression != nullptr
                ? ReflectTargetKind::Expression
                : ReflectTargetKind::Unresolved;
        }
        if (reflection.target_expression == nullptr) {
            return ReflectTargetKind::Type;
        }

        const Type& candidate = reflection.target_type;
        const Expression* target =
            reflection_target_primary(
                reflection.target_expression.get());

        if (auto* primary =
            dynamic_cast<const PrimaryExpression*>(target)) {
            if (primary->kind ==
                PrimaryExpression::Kind::Identifier) {
                const ShortBinding* binding =
                    lookup_short_binding(primary->identifier);
                if (binding != nullptr && !binding->ambiguous) {
                    return binding->is_type
                        ? ReflectTargetKind::Type
                        : ReflectTargetKind::Expression;
                }
                if (sub.locals.count(primary->identifier) != 0 ||
                    sub.constants.count(primary->identifier) != 0 ||
                    sub.const_packs.count(primary->identifier) != 0 ||
                    sub.fixed_pack_members.count(
                        primary->identifier) != 0) {
                    return ReflectTargetKind::Expression;
                }
                if (sub.types.count(primary->identifier) != 0 ||
                    sub.type_packs.count(primary->identifier) != 0 ||
                    struct_defs_.count(primary->identifier) != 0 ||
                    generic_definitions_.count(primary->identifier) != 0) {
                    return ReflectTargetKind::Type;
                }
            } else if (primary->kind ==
                PrimaryExpression::Kind::QualifiedName) {
                return ReflectTargetKind::Type;
            }
        }

        if (reflection_type_candidate_is_intrinsic(candidate) ||
            sub.types.count(candidate.struct_name) != 0 ||
            sub.type_packs.count(candidate.struct_name) != 0 ||
            struct_defs_.count(candidate.struct_name) != 0 ||
            generic_definitions_.count(candidate.struct_name) != 0) {
            return ReflectTargetKind::Type;
        }
        return ReflectTargetKind::Expression;
    }

    bool GenericExpander::evaluate_reflection_state(
        const Expression* expression, const Substitution& sub,
        ReflectionEvaluation& out) {
        if (expression == nullptr) {
            return false;
        }
        if (auto* reflection =
            dynamic_cast<const ReflectExpression*>(expression)) {
            const AST::ReflectTargetKind target_kind =
                reflect_target_kind(*reflection, sub);
            if (target_kind == ReflectTargetKind::Type &&
                reflection->has_type_target) {
                AST::Type type;
                if (!substitute_type(reflection->target_type, sub, type)) {
                    return false;
                }
                resolve_type(type, reflection->location);
                out = reflection_type_state(type);
                return true;
            }
            if (target_kind != ReflectTargetKind::Expression ||
                reflection->target_expression == nullptr) {
                return false;
            }

            const Expression* target =
                reflection->target_expression.get();
            bool function_pointer = false;
            while (auto* parens =
                dynamic_cast<const PrimaryExpression*>(target)) {
                if (parens->kind != PrimaryExpression::Kind::Parens ||
                    parens->paren_expr == nullptr) {
                    break;
                }
                target = parens->paren_expr.get();
            }
            if (auto* address =
                dynamic_cast<const UnaryExpression*>(target)) {
                if (address->op !=
                    UnaryExpression::Operator::AddressOf) {
                    return false;
                }
                function_pointer = true;
                target = address->operand.get();
            }
            auto* primary =
                dynamic_cast<const PrimaryExpression*>(target);
            if (primary == nullptr ||
                primary->kind != PrimaryExpression::Kind::Identifier ||
                sub.instantiated_definition == nullptr) {
                return false;
            }

            const FunctionDefinition* function = nullptr;
            for (const std::unique_ptr<TopLevel>& member :
                sub.instantiated_definition->members) {
                auto* candidate =
                    dynamic_cast<const FunctionDefinition*>(
                        member.get());
                if (candidate == nullptr ||
                    candidate->name != primary->identifier) {
                    continue;
                }
                if (function != nullptr) {
                    return false;
                }
                function = candidate;
            }
            if (function == nullptr) {
                return false;
            }

            std::vector<Type> parameters;
            for (const Type& parameter : function->parameters) {
                Type substituted = Type::make_void();
                if (!substitute_type(parameter, sub, substituted)) {
                    return false;
                }
                resolve_type(substituted, reflection->location);
                parameters.push_back(std::move(substituted));
            }
            Type result = Type::make_void();
            if (!substitute_type(
                function->return_type, sub, result)) {
                return false;
            }
            resolve_type(result, reflection->location);

            std::shared_ptr<Type> variadic_element;
            bool variadic = function->is_variadic;
            if (variadic && !parameters.empty()) {
                variadic_element =
                    std::make_shared<Type>(parameters.back());
                parameters.pop_back();
            }

            auto origin =
                std::make_shared<FunctionParameterOrigin>();
            origin->function_name = function->name;
            origin->complete_declaration_set = true;
            origin->declarations =
                function->reflection_parameter_declarations;
            if (origin->declarations.empty()) {
                origin->declarations.push_back(
                    function->param_names);
            }

            auto generic =
                generic_definitions_.find(
                    sub.instance.generic_name);
            if (generic != generic_definitions_.end() &&
                generic->second.primary != nullptr &&
                generic->second.primary !=
                    sub.instantiated_definition) {
                for (const std::unique_ptr<TopLevel>& member :
                    generic->second.primary->members) {
                    auto* primary_function =
                        dynamic_cast<const FunctionDefinition*>(
                            member.get());
                    if (primary_function == nullptr ||
                        primary_function->name != function->name ||
                        primary_function->parameters.size() !=
                            function->parameters.size()) {
                        continue;
                    }
                    origin->declarations.push_back(
                        primary_function->param_names);
                    break;
                }
            }

            Type type = Type::make_function(
                std::make_shared<Type>(std::move(result)),
                parameters, variadic,
                std::move(variadic_element), function_pointer);
            type.parameter_names = function->param_names;
            if (variadic && !type.parameter_names.empty()) {
                type.parameter_names.pop_back();
            }
            type.function_parameter_origin = std::move(origin);
            out = reflection_type_state(type);
            return true;
        }
        auto* post = dynamic_cast<const PostfixExpression*>(expression);
        if (post == nullptr ||
            (post->op != PostfixExpression::Operator::Dot &&
                post->op != PostfixExpression::Operator::Subscript)) {
            return false;
        }

        ReflectionEvaluation base;
        if (!evaluate_reflection_state(
            post->base.get(), sub, base)) {
            return false;
        }
        const ReflectionStructLookup lookup =
            [this](const AST::Type& type)
                -> const StructDefinition* {
            const AST::Type& underlying =
                reflection_underlying_type(type);
            const StructDefinitionLookup struct_lookup =
                [this](const AST::Type& candidate)
                    -> const StructDefinition* {
                return lookup_struct_definition(candidate);
            };
            return struct_definition_for(underlying, struct_lookup);
        };

        if (post->op == PostfixExpression::Operator::Dot) {
            out = reflection_apply_property(
                base, post->member_name, lookup);
            return true;
        }

        ConstantValue index_value;
        if (!evaluate_constant_with_members(
            post->subscript_expr.get(), sub, index_value)) {
            out = base;
            out.error =
                ReflectionPropertyError::IndexNotConstant;
            out.query = post->member_name;
            return true;
        }
        ReflectionIndexValue index;
        if (index_value.is_string) {
            index.kind = ReflectionIndexKind::String;
            index.string_value = index_value.string_value;
        } else if (!index_value.is_float) {
            index.kind = ReflectionIndexKind::Integer;
            index.integer_value = index_value.int_value;
        } else {
            out = base;
            out.error =
                ReflectionPropertyError::IndexNotConstant;
            out.query = post->member_name;
            return true;
        }
        out = reflection_apply_index(base, index, lookup);
        return true;
    }

    std::unique_ptr<Expression> GenericExpander::rewrite_reflection_property(
        const PostfixExpression* expr, const Substitution& sub) {
        ReflectionEvaluation result;
        if (expr == nullptr ||
            !evaluate_reflection_state(expr, sub, result)) {
            return nullptr;
        }

        auto failed = [&]() {
            return make_constant_literal(expr->location,
                ConstantValue{});
        };
        switch (result.error) {
        case ReflectionPropertyError::None:
            break;
        case ReflectionPropertyError::Unknown:
            report(expr->location,
                ErrorCode::UnknownCompileTimeProperty,
                std::vector<std::string>{ result.query });
            return failed();
        case ReflectionPropertyError::UnknownStructure:
            report(expr->location,
                ErrorCode::UnknownReflectionStructureQuery,
                std::vector<std::string>{ result.query });
            return failed();
        case ReflectionPropertyError::FieldNotFound:
            report(expr->location,
                ErrorCode::ReflectionFieldNotFound,
                std::vector<std::string>{
                    result.selected_name,
                    result.reflected_type });
            return failed();
        case ReflectionPropertyError::Incomplete:
            report(expr->location,
                ErrorCode::ReflectionStructureQueryIncomplete,
                std::vector<std::string>{ result.query });
            return failed();
        case ReflectionPropertyError::IndexRequired:
        case ReflectionPropertyError::IndexNotConstant:
            report(expr->location,
                ErrorCode::ReflectionSubscriptNotConstant,
                std::vector<std::string>{ result.query });
            return failed();
        case ReflectionPropertyError::IndexOutOfRange:
            report(expr->location,
                ErrorCode::ReflectionSubscriptOutOfRange,
                std::vector<std::string>{
                    std::string("-1"),
                    result.query,
                    std::to_string(result.count) });
            return failed();
        case ReflectionPropertyError::MissingType:
        case ReflectionPropertyError::NotApplicable:
            report(expr->location,
                ErrorCode::ReflectionQueryNotApplicable,
                std::vector<std::string>{
                    result.query,
                    result.reflected_type,
                    result.category });
            return failed();
        case ReflectionPropertyError::ParameterNameUnstable:
            report(expr->location,
                ErrorCode::ReflectionParameterNameUnstable,
                std::vector<std::string>{
                    !result.function_name.empty()
                    ? result.function_name : result.reflected_type,
                    std::to_string(result.index) });
            return failed();
        }

        if (result.has_value) {
            ConstantValue value;
            value.type = result.value.type;
            value.is_string =
                result.value.type.kind == TypeKind::String;
            value.string_value = result.value.string_value;
            value.int_value = result.value.integer_value;
            return make_constant_literal(expr->location, value);
        }
        if (result.state == ReflectionStateKind::Type) {
            return std::make_unique<ReflectExpression>(
                expr->location, result.type);
        }
        result.error = ReflectionPropertyError::Incomplete;
        report(expr->location,
            ErrorCode::ReflectionStructureQueryIncomplete,
            std::vector<std::string>{ result.query });
        return failed();
    }

    bool GenericExpander::property_receiver_type(const Expression* receiver,
        const Substitution& sub, AST::Type& out, std::string& name) {
        if (receiver == nullptr) { return false; }

        if (auto* prim = dynamic_cast<const PrimaryExpression*>(receiver)) {
            if (prim->kind != PrimaryExpression::Kind::Identifier) { return false; }
            name = prim->identifier;
            return param_type_of(name, sub, out);
        }

        auto* access = dynamic_cast<const PostfixExpression*>(receiver);
        if (access == nullptr) { return false; }

        std::string pack_name;
        if (!pack_identifier_name(access->base.get(), pack_name)) { return false; }
        auto type_pack = sub.type_packs.find(pack_name);
        if (type_pack == sub.type_packs.end()) { return false; }

        long long raw_index = 0;
        bool resolved = true;
        if (access->op == PostfixExpression::Operator::Subscript) {
            ConstantValue value;
            resolved = evaluate_constant_with_members(
                access->subscript_expr.get(), sub, value);
            if (resolved && value.is_float) {
                report(access->location, ErrorCode::PackSubscriptNotInteger,
                    std::vector<std::string>{
                        AST::expression_text(access->subscript_expr.get()) });
                return false;
            }
            raw_index = value.int_value;
        } else if (access->op == PostfixExpression::Operator::Dot &&
            access->member_name == "first") {
            resolved = !type_pack->second.empty();
        } else if (access->op == PostfixExpression::Operator::Dot &&
            access->member_name == "last") {
            resolved = !type_pack->second.empty();
            raw_index = resolved
                ? static_cast<long long>(type_pack->second.size() - 1) : 0;
        } else {
            return false;
        }

        if (!resolved || raw_index < 0 ||
            static_cast<size_t>(raw_index) >= type_pack->second.size()) {
            report(access->location, ErrorCode::ExpressionSyntaxError,
                std::string("type parameter pack index is out of bounds"));
            return false;
        }

        out = type_pack->second[static_cast<size_t>(raw_index)];
        name = AST::expression_text(receiver);
        return true;
    }

    bool GenericExpander::param_type_of(const std::string& name,
        const Substitution& sub, AST::Type& out) const {
        auto type_param = sub.types.find(name);
        if (type_param != sub.types.end()) {
            out = type_param->second;
            return true;
        }

        auto constant_param = sub.constant_types.find(name);
        if (constant_param != sub.constant_types.end()) {
            out = constant_param->second;
            return true;
        }

        return false;
    }

    const AST::StructDefinition* GenericExpander::lookup_struct_definition(
        const AST::Type& type) const {
        auto instantiated = instantiated_structs_.find(type.struct_name);
        if (instantiated != instantiated_structs_.end()) {
            return instantiated->second;
        }
        auto declared = struct_defs_.find(type.struct_name);
        return declared == struct_defs_.end() ? nullptr : declared->second;
    }

    bool GenericExpander::property_argument_type(
        const AST::Expression* expression, const Substitution& sub,
        AST::Type& out) {
        const auto* primary =
            dynamic_cast<const PrimaryExpression*>(expression);
        if (primary == nullptr || !primary->is_layout_type) {
            return false;
        }

        AST::Type type;
        if (!substitute_type(primary->layout_type, sub, type)) {
            return false;
        }
        resolve_type(type, primary->location);
        if (type.kind == TypeKind::Error) { return false; }
        if (type.kind == TypeKind::Struct &&
            type.resolved_struct == nullptr &&
            !type.generic_ref &&
            lookup_struct_definition(type) == nullptr) {
            const std::string name = type.source_name.empty()
                ? type.struct_name : type.source_name;
            report(primary->location, ErrorCode::UndefinedIdentifier,
                std::vector<std::string>{ name });
            return false;
        }
        out = std::move(type);
        return true;
    }

    bool GenericExpander::eval_size_align_property(const std::string& parameter,
        const std::string& property, const Substitution& sub, long long& out) {
        bool want_align = (property == "align");
        AST::Type type;
        if (!param_type_of(parameter, sub, type)) { return false; }
        std::size_t size = 0;
        std::size_t align = 0;
        if (!layout_of_composite_type(type, size, align, sub)) {
            return false;
        }
        out = static_cast<long long>(want_align ? align : size);
        return true;
    }

    bool GenericExpander::layout_of_composite_type(const AST::Type& type,
        std::size_t& size, std::size_t& align, const Substitution& sub) const {
        (void)sub;
        const StructDefinitionLookup lookup =
            [this](const AST::Type& candidate)
                -> const AST::StructDefinition* {
            return lookup_struct_definition(candidate);
        };
        return type_layout_of(type, lookup, size, align);
    }

}
