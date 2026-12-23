#include "generic_expander.hpp"
#include "generic_expander_detail.hpp"
#include "type_checker_detail.hpp"
#include "constant_folding.hpp"
#include "../lexer/lexer.hpp"
#include "../parser/parser.hpp"
#include <algorithm>
#include <cstdlib>
#include <cstdio>
#include <functional>
#include <iomanip>
#include <limits>
#include <map>
#include <set>
#include <sstream>

using namespace gallt::AST;

namespace gallt {
    using namespace generic_expander_detail;
    using namespace type_checker_detail;

    namespace {
    }

    std::string generic_expander_internal::ConstantValue::canonical() const {
        AST::Type canonical_type = type;
        canonical_type.is_const = false;
        const std::string type_text = canonical_type.kind == TypeKind::Void
            ? std::string() : canonical_type.to_source_string();

        if (is_null) {
            return type_text + ":null";
        }

        if (is_symbol) {
            return type_text + ":" +
                (symbol_is_function ? "function:" : "object:") + symbol;
        }

        if (is_string) {
            return "string:\"" +
                literal::escape_string_contents(string_value) + "\"";
        }

        if (is_aggregate()) {
            std::string result = type_text + ":{";

            for (std::size_t i = 0; i < elements.size(); ++i) {
                if (i != 0) {
                    result += ",";
                }
                result += elements[i].canonical();
            }

            result += "}";
            return result;
        }

        if (is_float) {
            std::ostringstream format;
            format << type_text << ":"
                << AST::Type::format_source_double(float_value);
            return format.str();
        }

        return type_text + ":" + std::to_string(int_value);
    }

    GenericExpander::ConstantValue GenericExpander::constant_from_constexpr(
        const ConstexprValue& value) {
        ConstantValue result;
        result.type = value.type;
        result.is_string = value.type.kind == TypeKind::String;
        result.string_value = value.string_value;
        result.is_float = value.type.is_floating();
        result.float_value = value.float_value;
        result.int_value = value.int_value;

        for (const ConstexprValue& element : value.elements) {
            result.elements.push_back(constant_from_constexpr(element));
        }

        return result;
    }

    ConstexprValue GenericExpander::constant_to_constexpr(
        const ConstantValue& value) {
        if (value.is_string) {
            ConstexprValue result = ConstexprValue::make_string(value.string_value);
            result.type = value.type.kind == TypeKind::Void
                ? Type::make_string() : value.type;
            return result;
        }

        if (value.is_float) {
            ConstexprValue result = ConstexprValue::make_floating(
                value.float_value, value.type.is_floating()
                    ? value.type : Type::make_double());
            return result;
        }

        if (value.is_aggregate()) {
            if (value.type.kind == TypeKind::Array) {
                ConstexprValue result = ConstexprValue::make_array(
                    *value.type.element_type, {});
                result.elements.clear();
                for (const ConstantValue& element : value.elements) {
                    result.elements.push_back(constant_to_constexpr(element));
                }
                result.type = value.type;
                return result;
            }

            ConstexprValue result = ConstexprValue::make_struct(
                value.type.struct_name, {});
            result.elements.clear();
            for (const ConstantValue& element : value.elements) {
                result.elements.push_back(constant_to_constexpr(element));
            }
            result.type = value.type;
            return result;
        }

        return ConstexprValue::make_integer(value.int_value,
            value.type.is_integer() ? value.type : Type::make_int());
    }

    bool GenericExpander::convert_constant(ConstantValue& value,
        const AST::Type& target) {
        AST::Type converted_type = target;
        converted_type.is_const = false;

        if (converted_type.kind == TypeKind::String) {
            return value.is_string;
        }

        if (converted_type.kind == TypeKind::Pointer ||
            converted_type.kind == TypeKind::Function) {
            if (value.is_null) {
                value.type = converted_type;
                return true;
            }

            if (!value.is_symbol) {
                return false;
            }

            if (converted_type.kind == TypeKind::Function) {
                if (!value.symbol_is_function) {
                    return false;
                }
                if (value.type.kind == TypeKind::Function &&
                    value.type != converted_type) {
                    return false;
                }
            } else if (value.symbol_is_function) {
                return false;
            } else if (value.type.kind == TypeKind::Pointer &&
                converted_type.pointee_type && value.type.pointee_type &&
                !(*converted_type.pointee_type ==
                    *value.type.pointee_type)) {
                return false;
            }

            value.type = converted_type;
            return true;
        }

        if (converted_type.is_aggregate()) {
            if (value.type.kind != converted_type.kind) {
                if (!(value.type.is_struct_or_union() &&
                    converted_type.is_struct_or_union())) {
                    return false;
                }
            }

            if (converted_type.is_struct_or_union() &&
                value.type.is_struct_or_union() &&
                value.type.struct_name != converted_type.struct_name) {
                return false;
            }

            value.type = converted_type;
            return true;
        }

        if (!converted_type.is_arithmetic()) {
            return false;
        }

        if (value.is_string || value.is_symbol || value.is_aggregate() ||
            value.is_null) {
            return false;
        }

        if (converted_type.is_floating()) {
            if (!value.is_float) {
                value.float_value = static_cast<double>(value.int_value);
                value.is_float = true;
            }
            value.type = converted_type;
            return true;
        }

        long long integer = value.is_float
            ? static_cast<long long>(value.float_value) : value.int_value;
        value.int_value = ConstexprInterpreter::wrap_integer(
            integer, converted_type.kind);
        value.float_value = static_cast<double>(value.int_value);
        value.is_float = false;
        value.type = converted_type;
        return true;
    }

    bool GenericExpander::name_is_known_type(const std::string& name,
        const Substitution& sub) const {
        const ShortBinding* short_binding = lookup_short_binding(name);
        return Type::is_builtin_name(name) ||
            struct_defs_.find(name) != struct_defs_.end() ||
            (short_binding != nullptr && short_binding->is_type) ||
            sub.types.find(name) != sub.types.end();
    }

    bool GenericExpander::prepare_generic_reference(
        AST::GenericRef& reference, const Substitution& sub,
        SourceLocation loc) {
        reference.location = loc;

        for (GenericArgument& argument : reference.arguments) {
            if (!substitute_generic_argument(argument, sub)) {
                return false;
            }
        }

        expand_pack_arguments(reference.arguments, sub, loc);
        return true;
    }

    bool GenericExpander::substitute_generic_argument(GenericArgument& arg,
        const Substitution& sub) {
        if (arg.is_ambiguous_name) {
            const std::string name = arg.type.is_struct_or_union()
                ? arg.type.struct_name : arg.text;

            if (!name_is_known_type(name, sub)) {
                auto constant = sub.constants.find(name);

                if (constant != sub.constants.end()) {
                    arg.is_type = false;
                    arg.is_ambiguous_name = false;

                    if (constant->second.is_string) {
                        arg.is_string_constant = true;
                        arg.constant_actual_type = AST::Type::make_string();
                        arg.string_constant = constant->second.string_value;
                    } else if (constant->second.is_float) {
                        arg.float_constant = true;
                        arg.float_value = constant->second.float_value;
                    } else {
                        arg.int_value = constant->second.int_value;
                    }

                    arg.constant_actual_type = constant->second.type;
                    arg.normalized_constant =
                        constant->second.canonical();
                    arg.text = arg.normalize();
                    return true;
                }
            }

            arg.is_ambiguous_name = false;
        }

        if (arg.is_type) {
            Type substituted = Type::make_void();

            if (substitute_type(arg.type, sub, substituted)) {
                arg.type = std::move(substituted);
                arg.text = arg.type.to_string();
                arg.source_text = arg.type.to_source_string();
                return true;
            }

            return false;
        }

        if (arg.expression != nullptr) {
            ConstantValue resolved;
            if (resolve_constant_argument(arg, &sub, nullptr, resolved)) {
                arg.expression.reset();
                arg.expression_constant = false;
                arg.is_string_constant = resolved.is_string;
                arg.string_constant = resolved.string_value;
                arg.float_constant = resolved.is_float;
                arg.float_value = resolved.float_value;
                arg.int_value = resolved.int_value;
                arg.constant_actual_type = resolved.type;
                arg.normalized_constant = resolved.canonical();
                arg.text = arg.normalize();
                return true;
            }
        }

        auto found = sub.constants.find(arg.text);

        if (found == sub.constants.end()) { return true; }

        if (found->second.is_string) {
            arg.is_string_constant = true;
            arg.constant_actual_type = AST::Type::make_string();
            arg.string_constant = found->second.string_value;
            arg.normalized_constant = found->second.canonical();
        } else if (found->second.is_float) {
            arg.float_constant = true;
            arg.float_value = found->second.float_value;
            arg.constant_actual_type = found->second.type;
            arg.normalized_constant = found->second.canonical();
        } else {
            arg.int_value = found->second.int_value;
            arg.constant_actual_type = found->second.type;
            arg.normalized_constant = found->second.canonical();
        }

        arg.text = arg.normalize();
        return true;
    }

    bool GenericExpander::resolve_type_pack_projection(
        const Substitution& sub, const std::string& pack_name,
        PackProjectionKind projection,
        const Expression* index_expression,
        std::optional<std::size_t> literal_index,
        SourceLocation location, std::string_view index_text,
        bool report_missing, Type& out) {
        auto pack = sub.type_packs.find(pack_name);
        if (pack == sub.type_packs.end()) {
            if (report_missing) {
                report(location, ErrorCode::ParameterPackPropertyNotApplicable,
                    std::vector<std::string>{ "type", pack_name });
                out = Type::make_void();
            }
            return false;
        }

        long long raw_index = 0;
        bool resolved = true;
        if (projection == PackProjectionKind::First) {
            resolved = !pack->second.empty();
        } else if (projection == PackProjectionKind::Last) {
            resolved = !pack->second.empty();
            raw_index = resolved
                ? static_cast<long long>(pack->second.size() - 1) : 0;
        } else if (index_expression != nullptr) {
            ConstantValue value;
            resolved = evaluate_constant_with_members(
                index_expression, sub, value);
            if (resolved && value.is_float) {
                report(location, ErrorCode::PackSubscriptNotInteger,
                    std::vector<std::string>{ std::string(index_text) });
                out = Type::make_void();
                return false;
            }
            raw_index = value.int_value;
        } else if (literal_index.has_value()) {
            raw_index = static_cast<long long>(*literal_index);
        } else {
            resolved = false;
        }

        if (!resolved || raw_index < 0 ||
            static_cast<std::size_t>(raw_index) >= pack->second.size()) {
            report(location, ErrorCode::ExpressionSyntaxError,
                std::string("type parameter pack index is out of bounds"));
            out = Type::make_void();
            return false;
        }

        out = pack->second[static_cast<std::size_t>(raw_index)];
        return true;
    }

    bool GenericExpander::substitute_type(const Type& in, const Substitution& sub, Type& out) {
        switch (in.kind) {
        case TypeKind::Array: {
            if (in.pack_projection != PackProjectionKind::None &&
                in.element_type != nullptr &&
                in.element_type->is_struct_or_union() &&
                !in.element_type->generic_ref) {
                if (!resolve_type_pack_projection(sub,
                    in.element_type->struct_name, in.pack_projection,
                    in.pack_projection_index.get(), in.array_size,
                    in.pack_projection_location,
                    in.pack_projection_index_text, true, out)) {
                    return false;
                }
                if (in.is_const) {
                    out.is_const = true;
                }
                return true;
            }

            if (in.element_type && in.element_type->is_struct_or_union() &&
                !in.element_type->generic_ref && in.array_size.has_value()) {
                auto pack = sub.type_packs.find(in.element_type->struct_name);
                if (pack != sub.type_packs.end()) {
                    const std::size_t index = *in.array_size;
                    if (index >= pack->second.size()) {
                        report(SourceLocation{}, ErrorCode::ExpressionSyntaxError,
                            std::string("type parameter pack index is out of bounds"));
                        out = Type::make_void();
                        return false;
                    }
                    out = pack->second[index];
                    return true;
                }
            }

            Type elem = Type::make_void();
            bool ok = in.element_type ? substitute_type(*in.element_type, sub, elem) : false;
            out = Type::make_array(std::make_shared<Type>(std::move(elem)), in.array_size);
            out.array_suffix_from_type_specifier =
                in.array_suffix_from_type_specifier;
            out.pack_projection = in.pack_projection;
            out.pack_projection_index = in.pack_projection_index;
            out.pack_projection_index_text =
                in.pack_projection_index_text;
            out.pack_projection_location = in.pack_projection_location;
            out.is_const = in.is_const;
            return ok;
        }
        case TypeKind::Pointer: {
            Type pointee = Type::make_void();
            bool ok = in.pointee_type ? substitute_type(*in.pointee_type, sub, pointee) : false;
            out = Type::make_pointer(std::make_shared<Type>(std::move(pointee)));
            out.is_const = in.is_const;
            return ok;
        }
        case TypeKind::Function: {
            Type ret = Type::make_void();
            bool ok = in.return_type ? substitute_type(*in.return_type, sub, ret) : true;
            std::vector<Type> params;

            for (const Type& p : in.parameter_types) {
                Type substituted = Type::make_void();
                if (!substitute_type(p, sub, substituted)) { ok = false; }
                params.push_back(std::move(substituted));
            }

            std::shared_ptr<Type> variadic_element;
            if (in.variadic_element_type) {
                Type substituted = Type::make_void();
                if (!substitute_type(*in.variadic_element_type, sub,
                    substituted)) {
                    ok = false;
                }
                variadic_element =
                    std::make_shared<Type>(std::move(substituted));
            }
            out = Type::make_function(std::make_shared<Type>(std::move(ret)),
                params, in.is_variadic, std::move(variadic_element),
                in.function_pointer);
            out.is_c_variadic = in.is_c_variadic;
            out.parameter_names = in.parameter_names;
            out.function_parameter_origin =
                in.function_parameter_origin;
            out.is_const = in.is_const;
            return ok;
        }
        case TypeKind::Struct:
        case TypeKind::Union: {
            if (in.generic_ref) {
                GenericRef ref = *in.generic_ref;

                for (GenericArgument& arg : ref.arguments) {
                    if (!substitute_generic_argument(arg, sub)) { return false; }
                }

                expand_pack_arguments(ref.arguments, sub, in.generic_ref->location);
                if (ref.member.empty()) {
                    GenericRef resolved_ref;
                    auto instance_key = ensure_instantiation(ref, true, &resolved_ref);
                    if (!instance_key.has_value()) { return false; }
                    ref = std::move(resolved_ref);

                    auto members = instance_struct_members_.find(*instance_key);
                    if (members == instance_struct_members_.end() ||
                        members->second.size() != 1) {
                        report(ref.location,
                            ErrorCode::GenericMemberNotInInstantiation,
                            std::vector<std::string>{
                                ref.generic_name, ref.generic_name });
                        return false;
                    }

                    ref.member = members->second.front();
                }

                if (defer_instantiation_dependency(ref)) {
                    out = in.kind == TypeKind::Union
                        ? Type::make_union(ref.mangle())
                        : Type::make_struct(ref.mangle());
                    out.is_const = in.is_const;
                    out.generic_ref = std::make_shared<GenericRef>(ref);
                    return true;
                }

                GenericRef resolved_ref;
                auto mangled = ensure_instantiation(ref, false, &resolved_ref);
                if (!mangled.has_value()) { return false; }
                out = in.kind == TypeKind::Union
                    ? Type::make_union(*mangled)
                    : Type::make_struct(*mangled);
                out.is_const = in.is_const;
                out.generic_ref = std::make_shared<GenericRef>(std::move(resolved_ref));
                auto resolved = instantiated_structs_.find(*mangled);
                if (resolved != instantiated_structs_.end()) {
                    out.resolved_struct = resolved->second;
                    out.kind = resolved->second->is_union
                        ? TypeKind::Union : TypeKind::Struct;
                }
                return true;
            }

            auto member = sub.members.find(in.struct_name);
            if (member != sub.members.end()) {
                GenericRef dependency = sub.instance;
                dependency.member = in.struct_name;
                if (!defer_instantiation_dependency(dependency)) {
                    ensure_instantiation(dependency, false);
                }
            }

            auto found = sub.types.find(in.struct_name);
            if (found != sub.types.end()) {
                if (found->second.generic_ref) {
                    return substitute_type(found->second, sub, out);
                }

                out = found->second;
                return true;
            }
            out = in;
            if (const AST::StructDefinition* definition =
                    lookup_struct_definition(out)) {
                out.kind = definition->is_union
                    ? TypeKind::Union : TypeKind::Struct;
                out.resolved_struct =
                    const_cast<AST::StructDefinition*>(definition);
            }
            return true;
        }
        default:
            out = in;
            return true;
        }
    }

    void GenericExpander::resolve_type(Type& type, SourceLocation loc) {
        switch (type.kind) {
        case TypeKind::Array:
            if (type.element_type) { resolve_type(*type.element_type, loc); }
            break;
        case TypeKind::Pointer:
            if (type.pointee_type) { resolve_type(*type.pointee_type, loc); }
            break;
        case TypeKind::Function:
            if (type.return_type) { resolve_type(*type.return_type, loc); }
            for (Type& p : type.parameter_types) { resolve_type(p, loc); }
            if (type.variadic_element_type) {
                resolve_type(*type.variadic_element_type, loc);
            }
            break;
        case TypeKind::Struct:
        case TypeKind::Union: {
            if (type.generic_ref) {
                GenericRef ref = *type.generic_ref;
                if (ref.member.empty()) {
                    GenericRef resolved_ref;
                    auto instance_key = ensure_instantiation(ref, true, &resolved_ref);

                    if (!instance_key.has_value()) {
                        break;
                    }
                    ref = std::move(resolved_ref);

                    auto members = instance_struct_members_.find(*instance_key);

                    if (members != instance_struct_members_.end() && members->second.size() == 1) {
                        ref.member = members->second.front();
                    } else {
                        report(type.generic_ref->location, ErrorCode::GenericMemberNotInInstantiation, std::vector<std::string>{ ref.generic_name, ref.generic_name });
                        break;
                    }
                }

                if (defer_instantiation_dependency(ref)) {
                    type.struct_name = ref.mangle();
                    type.generic_ref = std::make_shared<GenericRef>(ref);
                    break;
                }

                GenericRef resolved_ref;
                auto mangled = ensure_instantiation(ref, false, &resolved_ref);
                if (mangled.has_value()) {
                    type.struct_name = *mangled;
                    type.generic_ref = std::make_shared<GenericRef>(std::move(resolved_ref));
                    type.resolved_struct = nullptr;
                    auto resolved = instantiated_structs_.find(*mangled);
                    if (resolved != instantiated_structs_.end()) {
                        type.resolved_struct = resolved->second;
                        type.kind = resolved->second->is_union
                            ? TypeKind::Union : TypeKind::Struct;
                    }
                }
                break;
            }

            if (const ShortBinding* found =
                    lookup_short_binding(type.struct_name)) {
                if (found->is_type) {
                    if (found->ambiguous) {
                        report(loc, ErrorCode::GenericShortNameAmbiguous,
                            std::vector<std::string>{ type.struct_name });
                    }
                    type.struct_name = found->target;
                    if (const AST::StructDefinition* definition =
                            lookup_struct_definition(type)) {
                        type.kind = definition->is_union
                            ? TypeKind::Union : TypeKind::Struct;
                        type.resolved_struct =
                            const_cast<AST::StructDefinition*>(definition);
                    }
                }
            }
            if (const AST::StructDefinition* definition =
                    lookup_struct_definition(type)) {
                type.kind = definition->is_union
                    ? TypeKind::Union : TypeKind::Struct;
                type.resolved_struct =
                    const_cast<AST::StructDefinition*>(definition);
            }
            break;
        }
        default:
            break;
        }
    }

    bool GenericExpander::resolve_constant_argument(const GenericArgument& arg,
        const Substitution* sub, const AST::Type* target,
        ConstantValue& out) {
        if (arg.is_type && arg.expression == nullptr) { return false; }

        if (arg.expression != nullptr) {
            Substitution empty;
            const Substitution& context =
                sub != nullptr ? *sub : empty;
            ReflectionEvaluation reflection;
            if (evaluate_reflection_state(
                arg.expression.get(), context, reflection)) {
                if (reflection.error !=
                        ReflectionPropertyError::None ||
                    !reflection.has_value) {
                    return false;
                }
                out = ConstantValue{};
                out.type = reflection.value.type;
                if (reflection.value.type.kind ==
                    TypeKind::String) {
                    out.is_string = true;
                    out.string_value =
                        reflection.value.string_value;
                } else {
                    out.int_value =
                        reflection.value.integer_value;
                }
                return true;
            }
        }

        auto expression_name = [](const Expression* expression,
            std::string& name) -> bool {
            auto* primary =
                dynamic_cast<const PrimaryExpression*>(expression);
            if (primary == nullptr) {
                return false;
            }
            if (primary->kind == PrimaryExpression::Kind::Identifier) {
                name = primary->identifier;
                return true;
            }
            if (primary->kind !=
                PrimaryExpression::Kind::NamespaceQualified) {
                return false;
            }
            name.clear();
            for (const std::string& part : primary->qualified_path) {
                if (!name.empty()) {
                    name += "::";
                }
                name += part;
            }
            return true;
        };
        auto resolve_address = [&](const Expression* expression,
            bool implicit_decay) -> bool {
            const Expression* operand = expression;

            if (auto* unary = dynamic_cast<const UnaryExpression*>(expression)) {
                if (unary->op != UnaryExpression::Operator::AddressOf) {
                    return false;
                }
                operand = unary->operand.get();
            } else if (!implicit_decay) {
                return false;
            }

            bool element_address = false;
            if (auto* subscript = dynamic_cast<const PostfixExpression*>(operand)) {
                if (subscript->op != PostfixExpression::Operator::Subscript) {
                    return false;
                }
                auto* index = dynamic_cast<const PrimaryExpression*>(
                    subscript->subscript_expr.get());
                if (index == nullptr ||
                    index->kind != PrimaryExpression::Kind::Literal ||
                    index->literal_token.type != TokenType::IntegerLiteral ||
                    index->literal_token.lexeme != "0") {
                    return false;
                }
                operand = subscript->base.get();
                element_address = true;
            }

            std::string name;
            if (!expression_name(operand, name)) {
                return false;
            }
            auto variable = variable_defs_.find(name);
            if (variable != variable_defs_.end()) {
                AST::Type source_type = variable->second->type;
                if (source_type.kind != TypeKind::Array &&
                    variable->second->array_size.has_value()) {
                    source_type = Type::make_array(
                        std::make_shared<Type>(source_type),
                        variable->second->array_size);
                }

                AST::Type pointee = source_type;
                if (source_type.kind == TypeKind::Array &&
                    source_type.element_type) {
                    if (target != nullptr &&
                        target->kind == TypeKind::Array) {
                        if (!target->element_type ||
                            !(*target->element_type ==
                                *source_type.element_type) ||
                            (target->array_size.has_value() &&
                                target->array_size !=
                                    source_type.array_size)) {
                            return false;
                        }
                    }
                    pointee = *source_type.element_type;
                    element_address = true;
                }

                out = ConstantValue{};
                out.is_symbol = true;
                out.symbol = name;
                out.symbol_is_element = element_address;
                out.type = Type::make_pointer(
                    std::make_shared<Type>(std::move(pointee)));
                return true;
            }

            auto function = func_defs_.find(name);
            if (function != func_defs_.end() && !function->second.empty()) {
                const FunctionDefinition* definition = nullptr;
                Type selected_type;
                for (const FunctionDefinition* candidate :
                    function->second) {
                    if (candidate == nullptr) {
                        continue;
                    }
                    Type candidate_type = Type::make_function(
                        std::make_shared<Type>(candidate->return_type),
                        candidate->parameters,
                        candidate->is_variadic);
                    candidate_type.function_pointer = true;
                    if (definition == nullptr) {
                        definition = candidate;
                        selected_type = candidate_type;
                    }
                    if (target != nullptr &&
                        target->kind == TypeKind::Function &&
                        candidate_type == *target) {
                        definition = candidate;
                        selected_type = std::move(candidate_type);
                        break;
                    }
                }
                if (definition == nullptr) {
                    return false;
                }
                out = ConstantValue{};
                out.is_symbol = true;
                out.symbol = name;
                out.symbol_is_function = true;
                out.type = std::move(selected_type);
                return true;
            }

            return false;
        };

        if (arg.constant_actual_type.kind == TypeKind::String) {
            if (arg.is_string_constant) {
                if (arg.expression != nullptr) {
                    if (auto* prim = dynamic_cast<const PrimaryExpression*>(
                        arg.expression.get())) {
                        if (prim->kind == PrimaryExpression::Kind::Literal &&
                            prim->literal_token.type == TokenType::StringLiteral) {
                            out = ConstantValue{};
                            out.is_string = true;
                            out.is_float = false;
                            out.type = Type::make_string();
                            return literal::decode_escaped_bytes(
                                prim->literal_token.lexeme, '"',
                                false, out.string_value);
                        }
                    }
                }

                out = ConstantValue{};
                out.is_string = true;
                out.is_float = false;
                out.string_value = arg.string_constant;
                out.type = Type::make_string();
                return true;
            }

            if (arg.expression != nullptr) {
                if (auto* prim = dynamic_cast<const PrimaryExpression*>(arg.expression.get())) {
                    if (prim->kind == PrimaryExpression::Kind::Literal &&
                        prim->literal_token.type == TokenType::StringLiteral) {
                        out = ConstantValue{};
                        out.is_string = true;
                        out.is_float = false;
                        out.type = Type::make_string();

                        if (!literal::decode_escaped_bytes(
                            prim->literal_token.lexeme, '"',
                            false, out.string_value)) {
                            return false;
                        }

                        return true;
                    }
                }

                Substitution empty;
                const Substitution& string_env = sub != nullptr ? *sub : empty;
                ConstexprValue value;
                if (evaluate_constexpr_with_substitution(arg.expression.get(),
                    string_env, value) && value.type.kind == TypeKind::String) {
                    out = ConstantValue{};
                    out.is_string = true;
                    out.is_float = false;
                    out.string_value = value.string_value;
                    out.type = value.type;
                    return true;
                }
            }
            return false;
        }

        if (arg.expression != nullptr) {
            Substitution empty;
            const Substitution& env = sub != nullptr ? *sub : empty;

            if (auto* cast = dynamic_cast<const PostfixExpression*>(
                arg.expression.get())) {
                const auto* null_value = dynamic_cast<const PrimaryExpression*>(
                    cast->base.get());
                if (cast->op == PostfixExpression::Operator::Cast &&
                    !cast->is_bitcopy && null_value != nullptr &&
                    null_value->kind == PrimaryExpression::Kind::Null &&
                    target != nullptr && supports_zero_value(*target)) {
                    out = zero_constant(*target);
                    return true;
                }
            }

            if (auto* primary = dynamic_cast<const PrimaryExpression*>(
                arg.expression.get())) {
                if (primary->kind == PrimaryExpression::Kind::Null) {
                    out = ConstantValue{};
                    out.is_null = true;
                    if (target != nullptr) {
                        out.type = *target;
                    }
                    return true;
                }
            }

            if (auto* unary = dynamic_cast<const UnaryExpression*>(
                arg.expression.get())) {
                if (unary->op == UnaryExpression::Operator::AddressOf &&
                    resolve_address(arg.expression.get(), false)) {
                    return true;
                }
            }

            if (auto* primary = dynamic_cast<const PrimaryExpression*>(
                arg.expression.get())) {
                if (primary->kind == PrimaryExpression::Kind::QualifiedName &&
                    primary->generic_ref) {
                    GenericRef reference = *primary->generic_ref;
                    auto target = ensure_instantiation(reference, false);
                    if (target.has_value()) {
                        auto constant = constant_member_values_.find(*target);
                        if (constant != constant_member_values_.end()) {
                            out = constant_from_constexpr(constant->second);
                            return true;
                        }
                    }
                }

                if (primary->kind == PrimaryExpression::Kind::Identifier &&
                    target != nullptr &&
                    (target->kind == TypeKind::Pointer ||
                        target->kind == TypeKind::Function ||
                        target->kind == TypeKind::Array)) {
                    auto variable = variable_defs_.find(primary->identifier);
                    auto function = func_defs_.find(primary->identifier);
                    const bool decayable_variable =
                        variable != variable_defs_.end() &&
                        (variable->second->type.kind == TypeKind::Array ||
                            variable->second->array_size.has_value());
                    const bool decayable_function =
                        function != func_defs_.end() &&
                        !function->second.empty();

                    if ((decayable_variable || decayable_function) &&
                        resolve_address(arg.expression.get(), true)) {
                        return true;
                    }
                }
                if (primary->kind ==
                    PrimaryExpression::Kind::NamespaceQualified &&
                    target != nullptr &&
                    (target->kind == TypeKind::Pointer ||
                        target->kind == TypeKind::Function ||
                        target->kind == TypeKind::Array)) {
                    std::string name;
                    expression_name(primary, name);
                    auto variable = variable_defs_.find(name);
                    auto function = func_defs_.find(name);
                    const bool decayable_variable =
                        variable != variable_defs_.end() &&
                        (variable->second->type.kind == TypeKind::Array ||
                            variable->second->array_size.has_value());
                    const bool decayable_function =
                        function != func_defs_.end() &&
                        !function->second.empty();

                    if ((decayable_variable || decayable_function) &&
                        resolve_address(arg.expression.get(), true)) {
                        return true;
                    }
                }
            }

            ConstexprValue value;
            if (evaluate_constexpr_with_substitution(arg.expression.get(), env,
                value)) {
                out = constant_from_constexpr(value);
                return true;
            }

            if (evaluate_constant_with_members(arg.expression.get(), env, out)) {
                if (out.type.kind == TypeKind::Void) {
                    auto* primary = dynamic_cast<const PrimaryExpression*>(
                        arg.expression.get());
                    out.type = primary != nullptr
                        ? arg.constant_actual_type : AST::Type{};
                }
                return true;
            }

            return false;
        }

        if (arg.float_constant) {
            out = ConstantValue{};
            out.is_float = true;
            out.float_value = arg.float_value;
            out.type = arg.constant_actual_type.is_floating()
                ? arg.constant_actual_type : Type::make_double();
            return true;
        }

        if (!arg.text.empty() && sub != nullptr) {
            auto found = sub->constants.find(arg.text);

            if (found != sub->constants.end()) {
                out = found->second;
                return true;
            }
        }

        out = ConstantValue{};
        out.is_float = false;
        out.int_value = arg.int_value;
        out.type = arg.constant_actual_type.is_integer()
            ? arg.constant_actual_type : Type::make_int();
        return true;
    }

    bool GenericExpander::evaluate_with_substitution(const AST::Expression* expr,
        const Substitution& sub, ConstantValue& out) {
        ConstantEvaluationContext context;
        context.lookup_constant = [&](const std::string& name, long long& int_value,
            double& float_value, bool& is_float) {
            auto found = sub.constants.find(name);
            if (found == sub.constants.end()) { return false; }
            int_value = found->second.int_value;
            float_value = found->second.float_value;
            is_float = found->second.is_float;
            return true;
        };
        context.type_layout = [&](const std::string& name, std::size_t& size,
            std::size_t& align) { return resolve_type_layout(name, size, align, sub); };

        long long int_value = 0;
        double float_value = 0.0;
        bool is_float = false;

        if (!evaluate_constant_expression(expr, int_value, float_value, is_float, context)) {
            return false;
        }

        out.int_value = int_value;
        out.float_value = float_value;
        out.is_float = is_float;
        return true;
    }

    bool GenericExpander::resolve_type_layout(const std::string& type_name, std::size_t& size,
        std::size_t& align, const Substitution& sub) const {
        const std::optional<AST::Type> builtin =
            AST::Type::from_builtin_name(type_name);
        if (builtin.has_value()) {
            return layout_of_composite_type(
                *builtin, size, align, sub);
        }
        auto bound = sub.types.find(type_name);
        if (bound != sub.types.end()) {
            return layout_of_composite_type(
                bound->second, size, align, sub);
        }

        auto declared_constant = sub.constant_types.find(type_name);
        if (declared_constant != sub.constant_types.end()) {
            return layout_of_composite_type(
                declared_constant->second, size, align, sub);
        }

        return layout_of_composite_type(
            AST::Type::make_struct(type_name), size, align, sub);
    }

    std::unique_ptr<Expression> GenericExpander::make_typed_constant_literal(SourceLocation loc,
        const ConstantValue& value, const AST::Type& type) {
        if (type.kind == TypeKind::Pointer ||
            type.kind == TypeKind::Function ||
            type.is_aggregate()) {
            return make_constant_expression(loc, value);
        }

        if (type.kind == TypeKind::String) {
            return make_constant_literal(loc, value);
        }

        std::string text;
        TokenType token_type = TokenType::IntegerLiteral;

        switch (type.kind) {
        case TypeKind::Bool:
            text = value.int_value != 0 ? "true" : "false";
            token_type = TokenType::BoolLiteral;
            break;
        case TypeKind::Char: {
            char buffer[8];
            std::snprintf(buffer, sizeof(buffer), "'\\x%02x'",
                static_cast<unsigned>(static_cast<unsigned char>(value.int_value)));
            text = buffer;
            token_type = TokenType::CharLiteral;
            break;
        }
        case TypeKind::Float:
        case TypeKind::Double: {
            std::ostringstream format;
            format << AST::Type::format_source_double(value.float_value);
            if (type.kind == TypeKind::Float) {
                format << 'f';
            }
            text = format.str();
            token_type = TokenType::FloatLiteral;
            break;
        }
        case TypeKind::Uint:
            text = std::to_string(static_cast<unsigned int>(value.int_value)) + "u";
            break;
        case TypeKind::Lint:
            text = std::to_string(value.int_value) + "l";
            break;
        case TypeKind::Sint:
            text = std::to_string(static_cast<short>(value.int_value)) + "s";
            break;
        case TypeKind::Luint:
            text = std::to_string(
                static_cast<unsigned long long>(value.int_value)) + "lu";
            break;
        case TypeKind::Suint:
            text = std::to_string(
                static_cast<unsigned short>(value.int_value)) + "su";
            break;
        case TypeKind::Int:
            text = std::to_string(value.int_value);
            break;
        case TypeKind::Uchar:
            text = std::to_string(
                static_cast<unsigned>(static_cast<unsigned char>(value.int_value)));
            break;
        default:
            return make_constant_literal(loc, value);
        }

        lexeme_pool_.push_back(text);
        Token literal(token_type, loc, lexeme_pool_.back());
        std::unique_ptr<Expression> expression =
            std::make_unique<PrimaryExpression>(loc, literal);
        if (type.kind == TypeKind::Uchar) {
            AST::Type target = type;
            target.is_const = false;
            return std::make_unique<PostfixExpression>(loc,
                std::move(expression), PostfixExpression::Operator::Cast,
                nullptr, std::vector<std::unique_ptr<Expression>>{},
                std::move(target));
        }
        return expression;
    }

    bool GenericExpander::duplicate_pattern_signature(const GenericEntry& entry,
        GenericDefinition* def) const {
        auto known_type = [&](std::string_view candidate) {
            const std::string name(candidate);
            const ShortBinding* binding =
                lookup_short_binding(name);
            return struct_defs_.find(name) != struct_defs_.end() ||
                (binding != nullptr && binding->is_type);
        };
        auto same_signature = [&](GenericDefinition* other) {
            if (other == def) { return false; }
            if (other->patterns.size() != def->patterns.size()) { return false; }

            for (std::size_t i = 0; i < def->patterns.size(); ++i) {
                if (generic_pattern::pattern_signature(
                        other->patterns[i], known_type) !=
                    generic_pattern::pattern_signature(
                        def->patterns[i], known_type)) {
                    return false;
                }
            }

            return true;
        };

        if (entry.primary != nullptr && same_signature(entry.primary)) { return true; }

        for (GenericDefinition* spec : entry.specializations) {
            if (same_signature(spec)) { return true; }
        }

        return false;
    }

    bool GenericExpander::resolve_pattern_constant(
        const GenericParameter& parameter, GenericPatternArg& pattern) {
        if (parameter.is_type) { return false; }

        if (pattern.is_constant) {
            if (pattern.free_constant ||
                !pattern.normalized_constant.empty() ||
                pattern.expression == nullptr) {
                return true;
            }

            GenericArgument argument;
            argument.is_type = false;
            argument.expression = pattern.expression;
            argument.text = AST::expression_text(
                pattern.expression.get());
            argument.source_text = argument.text;

            ConstantValue value;
            const AST::Type* target =
                parameter.constant_type.kind == TypeKind::Void
                ? nullptr : &parameter.constant_type;
            if (!resolve_constant_argument(
                    argument, nullptr, target, value)) {
                return false;
            }
            if (target != nullptr &&
                !convert_constant(value, *target)) {
                return false;
            }

            pattern.constant_type = value.type;
            pattern.normalized_constant = value.canonical();
            pattern.string_constant = value.is_string;
            pattern.string_value = value.string_value;
            pattern.float_constant = value.is_float;
            pattern.float_value = value.float_value;
            pattern.int_value = value.int_value;
            deferred_constant_patterns_.erase(&pattern);
            return true;
        }

        ConstantValue value;

        if (pattern.type.is_struct_or_union() &&
            pattern.type.generic_ref == nullptr) {
            const ShortBinding* binding =
                lookup_short_binding(pattern.type.struct_name);

            if (binding == nullptr || binding->is_type) { return false; }

            auto found = constant_member_values_.find(binding->target);
            if (found == constant_member_values_.end()) { return false; }

            value = constant_from_constexpr(found->second);
        } else if (pattern.type.is_struct_or_union() &&
            pattern.type.generic_ref != nullptr) {
            GenericArgument argument;
            argument.is_type = false;
            argument.expression = std::make_shared<PrimaryExpression>(
                pattern.type.generic_ref->location,
                *pattern.type.generic_ref);
            argument.text = AST::expression_text(argument.expression.get());
            argument.source_text = argument.text;

            const AST::Type* target =
                parameter.constant_type.kind == TypeKind::Void
                ? nullptr : &parameter.constant_type;
            if (!resolve_constant_argument(
                    argument, nullptr, target, value)) {
                return false;
            }
        } else {
            return false;
        }

        if (parameter.constant_type.kind != TypeKind::Void &&
            !convert_constant(value, parameter.constant_type)) {
            return false;
        }

        pattern.is_constant = true;
        pattern.constant_type = value.type;
        pattern.normalized_constant = value.canonical();
        pattern.string_constant = value.is_string;
        pattern.string_value = value.string_value;
        pattern.float_constant = value.is_float;
        pattern.float_value = value.float_value;
        pattern.int_value = value.int_value;
        return true;
    }

    GenericExpander::MatchResult GenericExpander::match_specialization(
        GenericDefinition* def, const GenericDefinition* primary,
        const GenericRef& ref) {
        MatchResult result;
        if (def->patterns.size() != ref.arguments.size()) { return result; }

        std::function<bool(const Type&, const Type&)> match;
        std::function<bool(const GenericRef&, const GenericRef&)> reference_match;
        reference_match = [&](const GenericRef& pattern,
            const GenericRef& actual) -> bool {
            if (pattern.generic_name != actual.generic_name ||
                pattern.namespace_path != actual.namespace_path ||
                pattern.member != actual.member ||
                pattern.arguments.size() != actual.arguments.size()) {
                return false;
            }

            for (std::size_t i = 0; i < pattern.arguments.size(); ++i) {
                const GenericArgument& left = pattern.arguments[i];
                const GenericArgument& right = actual.arguments[i];

                if (left.is_pack_expansion || right.is_pack_expansion) {
                    if (left.is_pack_expansion != right.is_pack_expansion ||
                        left.pack_name != right.pack_name) {
                        return false;
                    }
                    continue;
                }

                if (left.is_type || right.is_type) {
                    if (!left.is_type || !right.is_type ||
                        !match(left.type, right.type)) {
                        return false;
                    }
                    continue;
                }

                if (left.normalize() != right.normalize()) {
                    return false;
                }
            }

            return true;
        };

        match = [&](const Type& pattern, const Type& actual) -> bool {
            std::string pattern_struct_name = pattern.struct_name;
            bool short_type = false;

            if (pattern.is_struct_or_union() &&
                pattern.generic_ref == nullptr) {
                if (const ShortBinding* binding =
                        lookup_short_binding(pattern.struct_name)) {
                    if (binding->is_type) {
                        if (binding->ambiguous) {
                            report(def->location,
                                ErrorCode::GenericShortNameAmbiguous,
                                std::vector<std::string>{
                                    pattern.struct_name });
                        }
                        pattern_struct_name = binding->target;
                        short_type = true;
                    }
                }
            }

            const bool pattern_free = pattern.is_struct_or_union() &&
                !pattern.generic_ref && !short_type &&
                is_free_identifier(pattern.struct_name, struct_defs_);
            if (!pattern_free && pattern.is_const != actual.is_const) {
                return false;
            }

            switch (pattern.kind) {
            case TypeKind::Struct:
            case TypeKind::Union:
                if (pattern_free) {
                    auto found = result.substitution.types.find(pattern.struct_name);
                    if (found == result.substitution.types.end()) {
                        result.substitution.types[pattern.struct_name] = actual;
                    } else if (!(found->second == actual)) {
                        report(def->location, ErrorCode::GenericPatternDeductionMismatch, std::vector<std::string>{ pattern.struct_name });
                        return false;
                    }
                    return true;
                }
                if (pattern.generic_ref != nullptr) {
                    return actual.is_struct_or_union() &&
                        actual.generic_ref != nullptr &&
                        reference_match(*pattern.generic_ref,
                            *actual.generic_ref);
                }
                return pattern_struct_name == actual.struct_name &&
                    actual.is_struct_or_union();
            case TypeKind::Pointer:
                if (actual.kind != TypeKind::Pointer || !actual.pointee_type || !pattern.pointee_type) {
                    return false;
                }
                return match(*pattern.pointee_type, *actual.pointee_type);
            case TypeKind::Array:
                if (actual.kind != TypeKind::Array || !actual.element_type || !pattern.element_type) {
                    return false;
                }
                if (pattern.array_size.has_value() &&
                    (!actual.array_size.has_value() ||
                        pattern.array_size.value() != actual.array_size.value())) {
                    return false;
                }
                return match(*pattern.element_type, *actual.element_type);
            default:
                return pattern == actual;
            }
        };

        for (std::size_t i = 0; i < def->patterns.size(); ++i) {
            GenericPatternArg& pattern = def->patterns[i];
            const GenericArgument& arg = ref.arguments[i];

            if (i < primary->parameters.size()) {
                resolve_pattern_constant(primary->parameters[i], pattern);
            }

            if (pattern.is_constant) {
                if (arg.is_type) { return MatchResult{}; }
                if (pattern.free_constant) { continue; }
                if (!pattern.normalized_constant.empty() &&
                    !arg.normalized_constant.empty()) {
                    if (pattern.normalized_constant !=
                        arg.normalized_constant) {
                        return MatchResult{};
                    }
                    continue;
                }
                ConstantValue value;
                if (!resolve_constant_argument(arg, nullptr, nullptr, value)) {
                    return MatchResult{};
                }
                if (pattern.string_constant) {
                    if (!value.is_string) { return MatchResult{}; }
                    if (pattern.string_value != value.string_value) { return MatchResult{}; }
                    continue;
                }
                if (value.is_string) { return MatchResult{}; }
                if (pattern.float_constant != value.is_float) { return MatchResult{}; }

                if (pattern.float_constant) {
                    if (pattern.float_value != value.float_value) { return MatchResult{}; }
                } else if (pattern.int_value != value.int_value) {
                    return MatchResult{};
                }
            } else {
                if (!arg.is_type) { return MatchResult{}; }
                if (!match(pattern.type, arg.type)) { return MatchResult{}; }
                if (pattern.has_constraint) {
                    auto deduced = result.substitution.types.find(
                        pattern.constrained_parameter);
                    if (deduced == result.substitution.types.end() ||
                        !constraint_satisfied(pattern.constraint,
                            deduced->second)) {
                        return MatchResult{};
                    }
                }
            }
        }

        result.matched = true;
        return result;
    }

    bool GenericExpander::constraint_satisfied(const GenericConstraint& constraint,
        const Type& arg) {
        switch (constraint.kind) {
        case GenericConstraint::Kind::Any:
            return true;
        case GenericConstraint::Kind::Struct:
            return arg.kind == TypeKind::Struct;
        case GenericConstraint::Kind::Union:
            return arg.kind == TypeKind::Union;
        case GenericConstraint::Kind::Pointer:
            return arg.kind == TypeKind::Pointer ||
                arg.is_function_pointer();
        case GenericConstraint::Kind::Array:
            return arg.kind == TypeKind::Array;
        case GenericConstraint::Kind::Types:
            for (const Type& allowed : constraint.types) {
                if (allowed.is_struct_or_union() &&
                    arg.is_struct_or_union()) {
                    Type resolved = allowed;

                    if (resolved.generic_ref) {
                        resolve_type(resolved);
                    }

                    if (resolved.struct_name == arg.struct_name) { return true; }
                    continue;
                }

                if (allowed == arg) { return true; }
            }
            return false;
        }
        return false;
    }

    bool GenericExpander::non_type_parameter_type_allowed(
        const AST::Type& type) const {
        switch (type.kind) {
        case TypeKind::Void:
        case TypeKind::Error:
            return false;
        case TypeKind::Pointer:
            return type.pointee_type != nullptr &&
                type.pointee_type->kind != TypeKind::Void &&
                non_type_parameter_type_allowed(*type.pointee_type);
        case TypeKind::Array:
            return type.element_type != nullptr &&
                non_type_parameter_type_allowed(*type.element_type);
        case TypeKind::Function:
            if (!type.function_pointer) {
                return false;
            }
            if (type.return_type &&
                type.return_type->kind != TypeKind::Void &&
                !non_type_parameter_type_allowed(*type.return_type)) {
                return false;
            }
            for (const Type& parameter : type.parameter_types) {
                if (!non_type_parameter_type_allowed(parameter)) {
                    return false;
                }
            }
            return true;
        case TypeKind::Struct:
        case TypeKind::Union: {
            auto structure = struct_defs_.find(type.struct_name);
            if (structure == struct_defs_.end() ||
                structure->second == nullptr) {
                return true;
            }
            if (!structure->second->constructor_names.empty()) {
                return false;
            }
            for (const auto& member : structure->second->special_members) {
                if (member != nullptr &&
                    member->kind ==
                        AST::SpecialMemberFunction::Kind::Constructor) {
                    return false;
                }
            }
            for (const auto& member : structure->second->members) {
                if (!non_type_parameter_type_allowed(member.type)) {
                    return false;
                }
            }
            return true;
        }
        default:
            return true;
        }
    }

}
