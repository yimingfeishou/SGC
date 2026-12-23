#ifndef GALLT_SEMANTIC_REFLECTION_HPP
#define GALLT_SEMANTIC_REFLECTION_HPP

#include "../parser/ast.hpp"
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace gallt {

    enum class ReflectionPropertyError {
        None,
        NotApplicable,
        Unknown,
        UnknownStructure,
        FieldNotFound,
        Incomplete,
        IndexRequired,
        IndexNotConstant,
        IndexOutOfRange,
        MissingType,
        ParameterNameUnstable,
    };

    enum class ReflectionStateKind {
        Invalid,
        Type,
        Structure,
        IndexedProperty,
        FieldSelector,
        ParameterSelector,
        ArgumentSelector,
        Field,
        Parameter,
        Argument,
    };

    enum class ReflectionIndexKind {
        Integer,
        String,
    };

    struct ReflectionIndexValue {
        ReflectionIndexKind kind = ReflectionIndexKind::Integer;
        long long integer_value = 0;
        std::string string_value;
    };

    struct ReflectionPropertyValue {
        AST::Type type;
        std::string string_value;
        long long integer_value = 0;
    };

    struct ReflectionPropertyResult {
        ReflectionPropertyValue value;
        ReflectionPropertyError error = ReflectionPropertyError::None;
        std::string query;
        std::string reflected_type;
        std::string category;
        long long count = 0;
    };

    struct ReflectionEvaluation {
        ReflectionStateKind state = ReflectionStateKind::Invalid;
        AST::Type type;
        std::string property;
        std::size_t index = 0;
        std::string selected_name;
        ReflectionPropertyValue value;
        ReflectionPropertyError error = ReflectionPropertyError::None;
        std::string query;
        std::string reflected_type;
        std::string category;
        std::string function_name;
        long long count = 0;
        bool has_value = false;
    };

    using ReflectionStructLookup =
        std::function<const AST::StructDefinition*(const AST::Type&)>;

    const AST::Type& reflection_underlying_type(const AST::Type& type);
    std::string reflection_category(const AST::Type& type);
    const AST::Expression* reflection_target_primary(
        const AST::Expression* expression);
    AST::ReflectTargetKind reflection_resolved_target_kind(
        const AST::ReflectExpression& reflection);
    bool reflection_property_is_indexed(std::string_view property);
    bool reflection_property_name(std::string_view property);
    ReflectionPropertyResult evaluate_reflection_property(
        const AST::Type& reflected_type,
        std::string_view property,
        bool index_supplied,
        std::optional<long long> index,
        const ReflectionStructLookup& lookup_struct);
    ReflectionEvaluation reflection_type_state(
        const AST::Type& reflected_type);
    ReflectionEvaluation reflection_apply_property(
        const ReflectionEvaluation& state,
        std::string_view property,
        const ReflectionStructLookup& lookup_struct);
    ReflectionEvaluation reflection_apply_index(
        const ReflectionEvaluation& state,
        const ReflectionIndexValue& index,
        const ReflectionStructLookup& lookup_struct);

}

#endif
