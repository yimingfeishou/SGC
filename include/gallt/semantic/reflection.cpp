#include "reflection.hpp"
#include "type_checker_detail.hpp"
#include <string>

namespace gallt {

    namespace {

        const AST::Type* callable_type(const AST::Type& source) {
            const AST::Type& type = reflection_underlying_type(source);
            if (type.kind == AST::TypeKind::Function) {
                return &type;
            }
            if (type.kind == AST::TypeKind::Pointer &&
                type.pointee_type != nullptr &&
                type.pointee_type->kind == AST::TypeKind::Function) {
                return type.pointee_type.get();
            }
            return nullptr;
        }

        AST::Type function_pointee_type(const AST::Type& source) {
            AST::Type function = source;
            function.function_pointer = false;
            if (function.alias_name.ends_with(" const")) {
                function.alias_name.resize(
                    function.alias_name.size() - 6);
            }
            if (function.alias_name.ends_with('*')) {
                function.alias_name.pop_back();
            }
            return function;
        }

        std::string field_declaration(
            const AST::StructDefinition& definition,
            const AST::StructDefinition::Member& member) {
            return definition.reflection_declaration_text(member);
        }

        void set_string(ReflectionPropertyResult& result,
            std::string value) {
            result.value.type = AST::Type::make_string();
            result.value.string_value = std::move(value);
        }

        void set_integer(ReflectionPropertyResult& result,
            long long value) {
            result.value.type = AST::Type::make_int();
            result.value.integer_value = value;
        }

        void set_evaluation_bool(
            ReflectionEvaluation& result, bool value) {
            result.value.type = AST::Type::make_bool();
            result.value.integer_value = value ? 1 : 0;
            result.has_value = true;
            result.state = ReflectionStateKind::Invalid;
        }

        void set_not_applicable(ReflectionPropertyResult& result) {
            result.error = ReflectionPropertyError::NotApplicable;
        }

    }

    const AST::Type& reflection_underlying_type(const AST::Type& type) {
        const AST::Type* current = &type;
        while (current->alias_target != nullptr) {
            current = current->alias_target.get();
        }
        return *current;
    }

    std::string reflection_category(const AST::Type& type) {
        const AST::Type& underlying = reflection_underlying_type(type);
        switch (underlying.kind) {
        case AST::TypeKind::Int:
        case AST::TypeKind::Lint:
        case AST::TypeKind::Sint:
        case AST::TypeKind::Uint:
        case AST::TypeKind::Luint:
        case AST::TypeKind::Suint:
            return "int";
        case AST::TypeKind::Float:
            return "float";
        case AST::TypeKind::Double:
            return "double";
        case AST::TypeKind::Char:
        case AST::TypeKind::Uchar:
            return "char";
        case AST::TypeKind::Bool:
            return "bool";
        case AST::TypeKind::String:
            return "string";
        case AST::TypeKind::Struct:
            return "struct";
        case AST::TypeKind::Union:
            return "union";
        case AST::TypeKind::Pointer:
            return "pointer";
        case AST::TypeKind::Array:
            return "array";
        case AST::TypeKind::Function:
            return underlying.function_pointer ? "pointer" : "function";
        case AST::TypeKind::Void:
            return "void";
        case AST::TypeKind::Reflect:
            return "reflect";
        case AST::TypeKind::Error:
            return "error";
        }
        return "void";
    }

    const AST::Expression* reflection_target_primary(
        const AST::Expression* expression) {
        while (auto* parens =
            dynamic_cast<const AST::PrimaryExpression*>(expression)) {
            if (parens->kind !=
                    AST::PrimaryExpression::Kind::Parens ||
                parens->paren_expr == nullptr) {
                break;
            }
            expression = parens->paren_expr.get();
        }
        while (auto* postfix =
            dynamic_cast<const AST::PostfixExpression*>(expression)) {
            if (postfix->op !=
                    AST::PostfixExpression::Operator::Subscript &&
                postfix->op !=
                    AST::PostfixExpression::Operator::Dot &&
                postfix->op !=
                    AST::PostfixExpression::Operator::Arrow) {
                break;
            }
            expression = postfix->base.get();
        }
        return expression;
    }

    AST::ReflectTargetKind reflection_resolved_target_kind(
        const AST::ReflectExpression& reflection) {
        if (reflection.target_kind !=
            AST::ReflectTargetKind::Unresolved) {
            return reflection.target_kind;
        }
        if (reflection.has_type_target) {
            return AST::ReflectTargetKind::Type;
        }
        if (reflection.target_expression != nullptr) {
            return AST::ReflectTargetKind::Expression;
        }
        return AST::ReflectTargetKind::Unresolved;
    }

    struct ReflectionPropertyDescriptor {
        std::string_view name;
        bool indexed;
    };

    inline constexpr ReflectionPropertyDescriptor kReflectionProperties[] = {
        { "typename", false },
        { "type_category", false },
        { "pointee_type", false },
        { "element_type", false },
        { "array_length", false },
        { "fields", false },
        { "field_count", false },
        { "field", true },
        { "field_name", true },
        { "field_type", true },
        { "return_type", false },
        { "parameter_count", false },
        { "parameter_type", true },
        { "alias_target", false },
        { "argument_count", false },
        { "argument_type", true },
        { "argument_value", true },
        { "annotation", false },
        { "has_stable_name", false },
        { "structure", false },
    };

    bool reflection_property_is_indexed(std::string_view property) {
        for (const ReflectionPropertyDescriptor& descriptor :
            kReflectionProperties) {
            if (descriptor.name == property) {
                return descriptor.indexed;
            }
        }
        return false;
    }

    bool reflection_property_name(std::string_view property) {
        for (const ReflectionPropertyDescriptor& descriptor :
            kReflectionProperties) {
            if (descriptor.name == property) { return true; }
        }
        return false;
    }

    ReflectionPropertyResult evaluate_reflection_property(
        const AST::Type& reflected_type,
        std::string_view property,
        bool index_supplied,
        std::optional<long long> index,
        const ReflectionStructLookup& lookup_struct) {
        ReflectionPropertyResult result;
        result.query = std::string(property);
        result.reflected_type = reflected_type.to_reflection_string();
        result.category = reflection_category(reflected_type);

        const AST::Type& underlying = reflection_underlying_type(reflected_type);
        if (property == "typename") {
            set_string(result, reflected_type.to_reflection_string());
            return result;
        }
        if (property == "type_category") {
            set_string(result, reflection_category(reflected_type));
            return result;
        }
        if (property == "structure") {
            result.error = ReflectionPropertyError::Incomplete;
            return result;
        }
        if (property == "pointee_type") {
            if (underlying.kind == AST::TypeKind::Pointer &&
                underlying.pointee_type != nullptr) {
                set_string(result,
                    underlying.pointee_type->to_reflection_string());
                return result;
            }
            if (underlying.kind == AST::TypeKind::Function &&
                underlying.function_pointer) {
                AST::Type function =
                    function_pointee_type(underlying);
                set_string(result, function.to_reflection_string());
                return result;
            }
            set_not_applicable(result);
            return result;
        }
        if (property == "element_type") {
            if (underlying.kind == AST::TypeKind::Array &&
                underlying.element_type != nullptr) {
                set_string(result,
                    underlying.element_type->to_reflection_string());
                return result;
            }
            set_not_applicable(result);
            return result;
        }
        if (property == "array_length") {
            if (underlying.kind == AST::TypeKind::Array &&
                underlying.array_size.has_value()) {
                set_integer(result,
                    static_cast<long long>(*underlying.array_size));
                return result;
            }
            set_not_applicable(result);
            return result;
        }
        if (property == "alias_target") {
            if (reflected_type.alias_target != nullptr) {
                set_string(result,
                    reflected_type.alias_target->to_reflection_string());
                return result;
            }
            set_not_applicable(result);
            return result;
        }

        const AST::Type* callable = callable_type(reflected_type);
        if (property == "return_type") {
            if (callable != nullptr && callable->return_type != nullptr) {
                set_string(result,
                    callable->return_type->to_reflection_string());
                return result;
            }
            set_not_applicable(result);
            return result;
        }
        if (property == "parameter_count") {
            if (callable != nullptr) {
                std::size_t count = callable->parameter_types.size();
                if (callable->is_variadic) {
                    ++count;
                }
                set_integer(result, static_cast<long long>(count));
                return result;
            }
            set_not_applicable(result);
            return result;
        }

        if (property == "argument_count") {
            if (underlying.generic_ref != nullptr) {
                set_integer(result, static_cast<long long>(
                    underlying.generic_ref->arguments.size()));
                return result;
            }
            set_not_applicable(result);
            return result;
        }

        if (property == "annotation") {
            if (underlying.is_struct_or_union()) {
                const AST::StructDefinition* definition =
                    underlying.resolved_struct != nullptr
                    ? underlying.resolved_struct
                    : (lookup_struct ? lookup_struct(underlying) : nullptr);
                if (definition == nullptr) {
                    result.error = ReflectionPropertyError::MissingType;
                    return result;
                }
                std::string text;
                for (const std::string& annotation :
                    definition->annotations) {
                    if (!text.empty()) {
                        text += " ";
                    }
                    text += annotation;
                }
                set_string(result, std::move(text));
                return result;
            }
            set_not_applicable(result);
            return result;
        }

        const AST::StructDefinition* definition = nullptr;
        if (underlying.is_struct_or_union()) {
            definition = underlying.resolved_struct != nullptr
                ? underlying.resolved_struct
                : (lookup_struct ? lookup_struct(underlying) : nullptr);
        }

        if (property == "fields" || property == "field_count") {
            if (definition == nullptr) {
                result.error = ReflectionPropertyError::NotApplicable;
                return result;
            }
            if (property == "field_count") {
                set_integer(result,
                    static_cast<long long>(definition->members.size()));
                return result;
            }
            std::string text;
            for (const AST::StructDefinition::Member& member :
                definition->members) {
                if (!text.empty()) {
                    text += "\n";
                }
                text += field_declaration(*definition, member);
            }
            set_string(result, std::move(text));
            return result;
        }

        if (reflection_property_is_indexed(property)) {
            if (!index_supplied) {
                result.error = ReflectionPropertyError::IndexRequired;
                return result;
            }
            if (!index.has_value()) {
                result.error = ReflectionPropertyError::IndexNotConstant;
                return result;
            }
            if (*index < 0) {
                result.error = ReflectionPropertyError::IndexOutOfRange;
                result.count = 0;
                return result;
            }
            const std::size_t position = static_cast<std::size_t>(*index);

            if (property == "field" ||
                property == "field_name" ||
                property == "field_type") {
                if (definition == nullptr) {
                    set_not_applicable(result);
                    return result;
                }
                result.count =
                    static_cast<long long>(definition->members.size());
                if (position >= definition->members.size()) {
                    result.error =
                        ReflectionPropertyError::IndexOutOfRange;
                    return result;
                }
                const AST::StructDefinition::Member& member =
                    definition->members[position];
                if (property == "field_name") {
                    set_string(result, member.name);
                } else if (property == "field_type") {
                    set_string(result,
                        definition->reflection_type_text(member));
                } else {
                    set_string(result,
                        field_declaration(*definition, member));
                }
                return result;
            }

            if (property == "parameter_type") {
                if (callable == nullptr) {
                    set_not_applicable(result);
                    return result;
                }
                std::size_t count = callable->parameter_types.size();
                if (callable->is_variadic) {
                    ++count;
                }
                result.count = static_cast<long long>(count);
                if (position >= count) {
                    result.error =
                        ReflectionPropertyError::IndexOutOfRange;
                    return result;
                }
                if (position < callable->parameter_types.size()) {
                    set_string(result,
                        callable->parameter_types[position].
                            to_reflection_string());
                } else if (callable->variadic_element_type != nullptr) {
                    set_string(result,
                        callable->variadic_element_type->
                            to_reflection_string());
                }
                return result;
            }

            if (property == "argument_type" ||
                property == "argument_value") {
                if (underlying.generic_ref == nullptr) {
                    set_not_applicable(result);
                    return result;
                }
                const std::vector<AST::GenericArgument>& arguments =
                    underlying.generic_ref->arguments;
                result.count = static_cast<long long>(arguments.size());
                if (position >= arguments.size()) {
                    result.error =
                        ReflectionPropertyError::IndexOutOfRange;
                    return result;
                }
                const AST::GenericArgument& argument = arguments[position];
                if (property == "argument_type") {
                    if (!argument.is_type) {
                        set_not_applicable(result);
                        return result;
                    }
                    set_string(result,
                        argument.type.to_reflection_string());
                } else {
                    if (argument.is_type) {
                        set_not_applicable(result);
                        return result;
                    }
                    set_string(result,
                        argument.to_reflection_text());
                }
                return result;
            }
        }

        result.error = ReflectionPropertyError::Unknown;
        return result;
    }

    namespace {

        void set_evaluation_string(
            ReflectionEvaluation& result, std::string value) {
            result.value.type = AST::Type::make_string();
            result.value.string_value = std::move(value);
            result.has_value = true;
            result.state = ReflectionStateKind::Invalid;
        }

        void set_evaluation_integer(
            ReflectionEvaluation& result, long long value) {
            result.value.type = AST::Type::make_int();
            result.value.integer_value = value;
            result.has_value = true;
            result.state = ReflectionStateKind::Invalid;
        }

        ReflectionEvaluation evaluation_from_property(
            const ReflectionPropertyResult& property) {
            ReflectionEvaluation result;
            result.error = property.error;
            result.query = property.query;
            result.reflected_type = property.reflected_type;
            result.category = property.category;
            result.count = property.count;
            if (property.error == ReflectionPropertyError::None) {
                result.value = property.value;
                result.has_value = true;
            }
            return result;
        }

        ReflectionEvaluation evaluation_error(
            ReflectionPropertyError error, std::string query) {
            ReflectionEvaluation result;
            result.error = error;
            result.query = std::move(query);
            return result;
        }

        const AST::Type* function_type(const AST::Type& source) {
            return callable_type(source);
        }

        AST::Type parameter_type(
            const AST::Type& function, std::size_t index) {
            if (index < function.parameter_types.size()) {
                return function.parameter_types[index];
            }
            if (function.variadic_element_type != nullptr) {
                return *function.variadic_element_type;
            }
            return AST::Type::make_error();
        }

        struct ParameterNameStatus {
            bool stable = false;
            bool conflict = false;
            std::string name;
        };

        ParameterNameStatus parameter_name_status(
            const AST::Type& function, std::size_t index) {
            ParameterNameStatus result;
            const AST::FunctionParameterOrigin* origin =
                function.function_parameter_origin.get();

            if (origin == nullptr ||
                !origin->complete_declaration_set) {
                if (index < function.parameter_names.size() &&
                    !function.parameter_names[index].empty()) {
                    result.conflict = true;
                }
                return result;
            }

            bool found_name = false;
            for (const std::vector<std::string>& declaration :
                origin->declarations) {
                if (index >= declaration.size() ||
                    declaration[index].empty()) {
                    continue;
                }
                if (!found_name) {
                    result.name = declaration[index];
                    found_name = true;
                } else if (result.name != declaration[index]) {
                    result.conflict = true;
                    result.name.clear();
                    return result;
                }
            }

            result.stable = found_name;
            return result;
        }

        const AST::StructDefinition* struct_definition(
            const AST::Type& type,
            const ReflectionStructLookup& lookup_struct) {
            const AST::Type& underlying =
                reflection_underlying_type(type);
            return type_checker_detail::struct_definition_for(
                underlying, lookup_struct);
        }

    }

    ReflectionEvaluation reflection_type_state(
        const AST::Type& reflected_type) {
        ReflectionEvaluation result;
        result.state = ReflectionStateKind::Type;
        result.type = reflected_type;
        result.reflected_type =
            reflected_type.to_reflection_string();
        result.category = reflection_category(reflected_type);
        if (reflected_type.function_parameter_origin != nullptr) {
            result.function_name =
                reflected_type.function_parameter_origin->function_name;
        }
        return result;
    }

    ReflectionEvaluation reflection_apply_property(
        const ReflectionEvaluation& state,
        std::string_view property,
        const ReflectionStructLookup& lookup_struct) {
        const std::string query(property);
        if (state.error != ReflectionPropertyError::None) {
            return state;
        }

        switch (state.state) {
        case ReflectionStateKind::Type: {
            if (property == "structure") {
                ReflectionEvaluation result = state;
                result.state = ReflectionStateKind::Structure;
                result.property = query;
                return result;
            }
            if (reflection_property_is_indexed(property)) {
                ReflectionEvaluation result = state;
                result.state =
                    ReflectionStateKind::IndexedProperty;
                result.property = query;
                return result;
            }
            return evaluation_from_property(
                evaluate_reflection_property(state.type, property,
                    false, std::nullopt, lookup_struct));
        }
        case ReflectionStateKind::Structure: {
            ReflectionEvaluation result = state;
            if (property == "field") {
                result.state = ReflectionStateKind::FieldSelector;
                result.property = query;
                return result;
            }
            if (property == "parameter") {
                result.state =
                    ReflectionStateKind::ParameterSelector;
                result.property = query;
                return result;
            }
            if (property == "argument") {
                result.state =
                    ReflectionStateKind::ArgumentSelector;
                result.property = query;
                return result;
            }
            if (property == "element") {
                const AST::Type& underlying =
                    reflection_underlying_type(state.type);
                if (underlying.kind == AST::TypeKind::Array &&
                    underlying.element_type != nullptr) {
                    return reflection_type_state(
                        *underlying.element_type);
                }
                return evaluation_error(
                    ReflectionPropertyError::NotApplicable,
                    "structure.element");
            }
            if (property == "pointee") {
                const AST::Type& underlying =
                    reflection_underlying_type(state.type);
                if (underlying.kind == AST::TypeKind::Pointer &&
                    underlying.pointee_type != nullptr) {
                    return reflection_type_state(
                        *underlying.pointee_type);
                }
                if (underlying.kind == AST::TypeKind::Function &&
                    underlying.function_pointer) {
                    AST::Type function =
                        function_pointee_type(underlying);
                    return reflection_type_state(function);
                }
                return evaluation_error(
                    ReflectionPropertyError::NotApplicable,
                    "structure.pointee");
            }
            if (property == "result") {
                const AST::Type* callable =
                    function_type(state.type);
                if (callable != nullptr &&
                    callable->return_type != nullptr) {
                    return reflection_type_state(
                        *callable->return_type);
                }
                return evaluation_error(
                    ReflectionPropertyError::NotApplicable,
                    "structure.result");
            }
            if (property == "underlying") {
                if (state.type.alias_target != nullptr) {
                    return reflection_type_state(
                        *state.type.alias_target);
                }
                return evaluation_error(
                    ReflectionPropertyError::NotApplicable,
                    "structure.underlying");
            }
            return evaluation_error(
                ReflectionPropertyError::UnknownStructure,
                "structure." + query);
        }
        case ReflectionStateKind::Field: {
            const AST::StructDefinition* definition =
                struct_definition(state.type, lookup_struct);
            if (definition == nullptr ||
                state.index >= definition->members.size()) {
                return evaluation_error(
                    ReflectionPropertyError::MissingType,
                    query);
            }
            const AST::StructDefinition::Member& member =
                definition->members[state.index];
            if (property == "name") {
                ReflectionEvaluation result = state;
                set_evaluation_string(result, member.name);
                return result;
            }
            if (property == "type") {
                return reflection_type_state(
                    member.effective_type());
            }
            if (property == "declaration") {
                ReflectionEvaluation result = state;
                set_evaluation_string(result,
                    field_declaration(*definition, member));
                return result;
            }
            if (property == "annotation") {
                ReflectionEvaluation result = state;
                set_evaluation_string(result, std::string());
                return result;
            }
            return evaluation_error(
                ReflectionPropertyError::UnknownStructure,
                query);
        }
        case ReflectionStateKind::Parameter: {
            const AST::Type* callable =
                function_type(state.type);
            if (callable == nullptr) {
                return evaluation_error(
                    ReflectionPropertyError::NotApplicable,
                    query);
            }
            const AST::Type type =
                parameter_type(*callable, state.index);
            if (type.is_error()) {
                return evaluation_error(
                    ReflectionPropertyError::IndexOutOfRange,
                    query);
            }
            if (property == "name") {
                const ParameterNameStatus status =
                    parameter_name_status(*callable, state.index);
                if (status.conflict) {
                    ReflectionEvaluation result = state;
                    result.error =
                        ReflectionPropertyError::ParameterNameUnstable;
                    result.query = query;
                    return result;
                }
                ReflectionEvaluation result = state;
                set_evaluation_string(result,
                    status.name);
                return result;
            }
            if (property == "type") {
                return reflection_type_state(type);
            }
            if (property == "has_stable_name") {
                const ParameterNameStatus status =
                    parameter_name_status(*callable, state.index);
                ReflectionEvaluation result = state;
                set_evaluation_bool(result, status.stable);
                return result;
            }
            if (property == "declaration") {
                const ParameterNameStatus status =
                    parameter_name_status(*callable, state.index);
                if (status.conflict) {
                    ReflectionEvaluation result = state;
                    result.error =
                        ReflectionPropertyError::ParameterNameUnstable;
                    result.query = query;
                    return result;
                }
                ReflectionEvaluation result = state;
                set_evaluation_string(result,
                    type.to_declaration_string(status.name));
                return result;
            }
            return evaluation_error(
                ReflectionPropertyError::UnknownStructure,
                query);
        }
        case ReflectionStateKind::Argument: {
            const AST::Type& underlying =
                reflection_underlying_type(state.type);
            if (underlying.generic_ref == nullptr ||
                state.index >=
                    underlying.generic_ref->arguments.size()) {
                return evaluation_error(
                    ReflectionPropertyError::MissingType,
                    query);
            }
            const AST::GenericArgument& argument =
                underlying.generic_ref->arguments[state.index];
            if (property == "type") {
                if (!argument.is_type) {
                    if (argument.constant_actual_type.kind !=
                        AST::TypeKind::Void) {
                        return reflection_type_state(
                            argument.constant_actual_type);
                    }
                    return evaluation_error(
                        ReflectionPropertyError::NotApplicable, query);
                }
                return reflection_type_state(argument.type);
            }
            if (property == "value") {
                if (argument.is_type) {
                    return evaluation_error(
                        ReflectionPropertyError::NotApplicable,
                        query);
                }
                ReflectionEvaluation result = state;
                set_evaluation_string(result,
                    argument.to_reflection_text());
                return result;
            }
            return evaluation_error(
                ReflectionPropertyError::UnknownStructure,
                query);
        }
        case ReflectionStateKind::FieldSelector:
        case ReflectionStateKind::ParameterSelector:
        case ReflectionStateKind::ArgumentSelector:
        case ReflectionStateKind::IndexedProperty:
            return evaluation_error(
                ReflectionPropertyError::Incomplete,
                query);
        case ReflectionStateKind::Invalid:
            return state;
        }
        return state;
    }

    ReflectionEvaluation reflection_apply_index(
        const ReflectionEvaluation& state,
        const ReflectionIndexValue& index,
        const ReflectionStructLookup& lookup_struct) {
        if (state.error != ReflectionPropertyError::None) {
            return state;
        }
        if (index.kind == ReflectionIndexKind::Integer &&
            index.integer_value < 0) {
            ReflectionEvaluation result =
                evaluation_error(
                    ReflectionPropertyError::IndexOutOfRange,
                    state.property);
            result.count = 0;
            return result;
        }

        if (state.state == ReflectionStateKind::IndexedProperty) {
            if (index.kind != ReflectionIndexKind::Integer) {
                return evaluation_error(
                    ReflectionPropertyError::IndexNotConstant,
                    state.property);
            }
            return evaluation_from_property(
                evaluate_reflection_property(state.type,
                    state.property, true,
                    index.integer_value, lookup_struct));
        }

        const AST::StructDefinition* definition =
            struct_definition(state.type, lookup_struct);
        if (state.state == ReflectionStateKind::FieldSelector) {
            if (definition == nullptr) {
                return evaluation_error(
                    ReflectionPropertyError::NotApplicable,
                    "structure.field");
            }
            std::size_t position = 0;
            if (index.kind == ReflectionIndexKind::String) {
                bool found = false;
                for (std::size_t i = 0;
                    i < definition->members.size(); ++i) {
                    if (definition->members[i].name ==
                        index.string_value) {
                        position = i;
                        found = true;
                        break;
                    }
                }
                if (!found) {
                    ReflectionEvaluation result =
                        evaluation_error(
                            ReflectionPropertyError::FieldNotFound,
                            index.string_value);
                    result.selected_name = index.string_value;
                    return result;
                }
            } else {
                position = static_cast<std::size_t>(
                    index.integer_value);
            }
            if (position >= definition->members.size()) {
                ReflectionEvaluation result =
                    evaluation_error(
                        ReflectionPropertyError::IndexOutOfRange,
                        "structure.field");
                result.count = static_cast<long long>(
                    definition->members.size());
                return result;
            }
            ReflectionEvaluation result = state;
            result.state = ReflectionStateKind::Field;
            result.index = position;
            result.count = static_cast<long long>(
                definition->members.size());
            result.selected_name =
                definition->members[position].name;
            return result;
        }

        if (state.state ==
            ReflectionStateKind::ParameterSelector ||
            state.state ==
            ReflectionStateKind::ArgumentSelector) {
            if (index.kind != ReflectionIndexKind::Integer) {
                return evaluation_error(
                    ReflectionPropertyError::IndexNotConstant,
                    state.property);
            }
            const std::size_t position =
                static_cast<std::size_t>(index.integer_value);
            if (state.state ==
                ReflectionStateKind::ParameterSelector) {
                const AST::Type* callable =
                    function_type(state.type);
                if (callable == nullptr) {
                    return evaluation_error(
                        ReflectionPropertyError::NotApplicable,
                        "structure.parameter");
                }
                std::size_t count =
                    callable->parameter_types.size();
                if (callable->is_variadic) {
                    ++count;
                }
                if (position >= count) {
                    ReflectionEvaluation result =
                        evaluation_error(
                            ReflectionPropertyError::
                                IndexOutOfRange,
                            "structure.parameter");
                    result.count =
                        static_cast<long long>(count);
                    return result;
                }
                ReflectionEvaluation result = state;
                result.state =
                    ReflectionStateKind::Parameter;
                result.index = position;
                result.count =
                    static_cast<long long>(count);
                return result;
            }

            const AST::Type& underlying =
                reflection_underlying_type(state.type);
            if (underlying.generic_ref == nullptr) {
                return evaluation_error(
                    ReflectionPropertyError::NotApplicable,
                    "structure.argument");
            }
            const std::vector<AST::GenericArgument>& arguments =
                underlying.generic_ref->arguments;
            if (position >= arguments.size()) {
                ReflectionEvaluation result =
                    evaluation_error(
                        ReflectionPropertyError::IndexOutOfRange,
                        "structure.argument");
                result.count = static_cast<long long>(
                    arguments.size());
                return result;
            }
            ReflectionEvaluation result = state;
            result.state = ReflectionStateKind::Argument;
            result.index = position;
            result.count = static_cast<long long>(
                arguments.size());
            return result;
        }

        return evaluation_error(
            ReflectionPropertyError::NotApplicable,
            state.property);
    }

}
