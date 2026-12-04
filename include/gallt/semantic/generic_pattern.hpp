#ifndef GALLT_SEMANTIC_GENERIC_PATTERN_HPP
#define GALLT_SEMANTIC_GENERIC_PATTERN_HPP

#include "../parser/ast.hpp"
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace gallt {

    namespace generic_pattern {

        enum class PatternOrder {
            Better,
            Equal,
            Worse,
            Incomparable,
        };

        inline std::vector<AST::GenericPatternArg> parameters_as_free_patterns(
            const AST::GenericDefinition& definition) {
            if (!definition.patterns.empty()) {
                return definition.patterns;
            }

            std::vector<AST::GenericPatternArg> patterns;

            for (const AST::GenericParameter& parameter :
                definition.parameters) {
                AST::GenericPatternArg pattern;

                if (parameter.is_type) {
                    pattern.type =
                        AST::Type::make_struct(parameter.name);
                    pattern.text = parameter.name;
                } else {
                    pattern.is_constant = true;
                    pattern.free_constant = true;
                    pattern.text = parameter.name;
                }
                patterns.push_back(std::move(pattern));
            }

            return patterns;
        }

        template <typename KnownType>
        bool is_free_identifier(std::string_view name,
            const KnownType& known_type) {
            return !AST::Type::is_builtin_name(name) &&
                !known_type(name);
        }

        template <typename KnownType>
        PatternOrder compare_type(const AST::Type& first,
            const AST::Type& second,
            const KnownType& known_type) {
            auto matches = [&](const AST::Type& pattern,
                const AST::Type& actual,
                const auto& self) -> bool {
                const bool pattern_free =
                    pattern.kind == AST::TypeKind::Struct &&
                    !pattern.generic_ref &&
                    is_free_identifier(pattern.struct_name, known_type);
                if (!pattern_free &&
                    pattern.is_const != actual.is_const) {
                    return false;
                }

                if (pattern.kind == AST::TypeKind::Array) {
                    if (actual.kind != AST::TypeKind::Array ||
                        !pattern.element_type ||
                        !actual.element_type) {
                        return false;
                    }
                    if (pattern.array_size.has_value() &&
                        (!actual.array_size.has_value() ||
                            *pattern.array_size != *actual.array_size)) {
                        return false;
                    }
                    return self(*pattern.element_type,
                        *actual.element_type, self);
                }

                if (pattern.kind == AST::TypeKind::Pointer) {
                    if (actual.kind != AST::TypeKind::Pointer ||
                        !pattern.pointee_type ||
                        !actual.pointee_type) {
                        return false;
                    }
                    return self(*pattern.pointee_type,
                        *actual.pointee_type, self);
                }

                if (pattern.kind == AST::TypeKind::Struct &&
                    pattern.generic_ref != nullptr) {
                    if (actual.kind != AST::TypeKind::Struct ||
                        actual.generic_ref == nullptr) {
                        return false;
                    }

                    const AST::GenericRef& left = *pattern.generic_ref;
                    const AST::GenericRef& right = *actual.generic_ref;
                    if (left.generic_name != right.generic_name ||
                        left.namespace_path != right.namespace_path ||
                        left.member != right.member ||
                        left.arguments.size() != right.arguments.size()) {
                        return false;
                    }
                    for (std::size_t i = 0;
                        i < left.arguments.size(); ++i) {
                        const AST::GenericArgument& left_argument =
                            left.arguments[i];
                        const AST::GenericArgument& right_argument =
                            right.arguments[i];
                        if (left_argument.is_pack_expansion ||
                            right_argument.is_pack_expansion) {
                            if (left_argument.is_pack_expansion !=
                                    right_argument.is_pack_expansion ||
                                left_argument.pack_name !=
                                    right_argument.pack_name) {
                                return false;
                            }
                            continue;
                        }
                        if (left_argument.is_type ||
                            right_argument.is_type) {
                            if (!left_argument.is_type ||
                                !right_argument.is_type ||
                                !self(left_argument.type,
                                    right_argument.type, self)) {
                                return false;
                            }
                            continue;
                        }
                        if (left_argument.normalize() !=
                            right_argument.normalize()) {
                            return false;
                        }
                    }
                    return true;
                }

                if (pattern_free) { return true; }
                return pattern == actual;
            };

            auto compare_reference = [&](const AST::GenericRef& left,
                const AST::GenericRef& right,
                const auto& self) -> PatternOrder {
                if (left.generic_name != right.generic_name ||
                    left.namespace_path != right.namespace_path ||
                    left.member != right.member ||
                    left.arguments.size() != right.arguments.size()) {
                    return PatternOrder::Incomparable;
                }

                bool has_better = false;
                bool has_worse = false;

                for (std::size_t i = 0;
                    i < left.arguments.size(); ++i) {
                    const AST::GenericArgument& first_argument =
                        left.arguments[i];
                    const AST::GenericArgument& second_argument =
                        right.arguments[i];
                    PatternOrder order = PatternOrder::Incomparable;

                    if (first_argument.is_pack_expansion ||
                        second_argument.is_pack_expansion) {
                        order =
                            first_argument.is_pack_expansion ==
                                second_argument.is_pack_expansion &&
                            first_argument.pack_name ==
                                second_argument.pack_name
                            ? PatternOrder::Equal
                            : PatternOrder::Incomparable;
                    } else if (first_argument.is_type ||
                        second_argument.is_type) {
                        if (first_argument.is_type &&
                            second_argument.is_type) {
                            order = compare_type(first_argument.type,
                                second_argument.type, known_type);
                        }
                    } else {
                        order =
                            first_argument.normalize() ==
                                second_argument.normalize()
                            ? PatternOrder::Equal
                            : PatternOrder::Incomparable;
                    }

                    if (order == PatternOrder::Incomparable) {
                        return PatternOrder::Incomparable;
                    }
                    if (order == PatternOrder::Better) {
                        has_better = true;
                    } else if (order == PatternOrder::Worse) {
                        has_worse = true;
                    }
                }

                if (has_better && has_worse) {
                    return PatternOrder::Incomparable;
                }
                if (has_better) { return PatternOrder::Better; }
                if (has_worse) { return PatternOrder::Worse; }
                return PatternOrder::Equal;
            };

            if (first.kind == AST::TypeKind::Array &&
                second.kind == AST::TypeKind::Array) {
                const bool first_matches_second =
                    matches(first, second, matches);
                const bool second_matches_first =
                    matches(second, first, matches);
                if (first_matches_second && second_matches_first) {
                    return PatternOrder::Equal;
                }
                if (second_matches_first) {
                    return PatternOrder::Better;
                }
                if (first_matches_second) {
                    return PatternOrder::Worse;
                }
                return PatternOrder::Incomparable;
            }

            if (first.kind == AST::TypeKind::Struct &&
                second.kind == AST::TypeKind::Struct &&
                (first.generic_ref != nullptr ||
                    second.generic_ref != nullptr)) {
                if (first.generic_ref == nullptr ||
                    second.generic_ref == nullptr) {
                    return PatternOrder::Incomparable;
                }
                return compare_reference(*first.generic_ref,
                    *second.generic_ref, compare_reference);
            }

            const bool first_free =
                first.kind == AST::TypeKind::Struct &&
                !first.generic_ref &&
                is_free_identifier(first.struct_name, known_type);
            const bool second_free =
                second.kind == AST::TypeKind::Struct &&
                !second.generic_ref &&
                is_free_identifier(second.struct_name, known_type);
            if (first_free && second_free) {
                return PatternOrder::Equal;
            }
            if (first_free) { return PatternOrder::Worse; }
            if (second_free) { return PatternOrder::Better; }

            const bool first_composite =
                first.kind == AST::TypeKind::Pointer ||
                first.kind == AST::TypeKind::Array;
            const bool second_composite =
                second.kind == AST::TypeKind::Pointer ||
                second.kind == AST::TypeKind::Array;
            if (!first_composite && !second_composite) {
                return first == second
                    ? PatternOrder::Equal
                    : PatternOrder::Incomparable;
            }
            if (first.is_const != second.is_const) {
                return PatternOrder::Incomparable;
            }
            if (first_composite && !second_composite) {
                return PatternOrder::Worse;
            }
            if (!first_composite && second_composite) {
                return PatternOrder::Better;
            }
            if (first.kind != second.kind) {
                return PatternOrder::Incomparable;
            }
            if (first.kind == AST::TypeKind::Pointer) {
                if (!first.pointee_type || !second.pointee_type) {
                    return PatternOrder::Incomparable;
                }
                return compare_type(*first.pointee_type,
                    *second.pointee_type, known_type);
            }
            if (!first.element_type || !second.element_type) {
                return PatternOrder::Incomparable;
            }
            if (first.array_size.has_value() !=
                second.array_size.has_value()) {
                return PatternOrder::Incomparable;
            }
            if (first.array_size.has_value() &&
                *first.array_size != *second.array_size) {
                return PatternOrder::Incomparable;
            }
            return compare_type(*first.element_type,
                *second.element_type, known_type);
        }

        template <typename KnownType>
        PatternOrder compare_pattern(
            const AST::GenericPatternArg& first,
            const AST::GenericPatternArg& second,
            const KnownType& known_type) {
            if (first.is_constant && second.is_constant) {
                if (first.free_constant && second.free_constant) {
                    return PatternOrder::Equal;
                }
                if (first.free_constant) {
                    return PatternOrder::Worse;
                }
                if (second.free_constant) {
                    return PatternOrder::Better;
                }
                if (first.string_constant ||
                    second.string_constant) {
                    if (first.string_constant !=
                        second.string_constant) {
                        return PatternOrder::Incomparable;
                    }
                    return first.string_value == second.string_value
                        ? PatternOrder::Equal
                        : PatternOrder::Incomparable;
                }
                if (first.float_constant !=
                    second.float_constant) {
                    return PatternOrder::Incomparable;
                }
                const bool same = first.float_constant
                    ? first.float_value == second.float_value
                    : first.int_value == second.int_value;
                return same
                    ? PatternOrder::Equal
                    : PatternOrder::Incomparable;
            }
            if (first.is_constant || second.is_constant) {
                return PatternOrder::Incomparable;
            }
            return compare_type(first.type, second.type, known_type);
        }

        template <typename KnownType>
        bool at_least_as_specialized(
            const std::vector<AST::GenericPatternArg>& first,
            const std::vector<AST::GenericPatternArg>& second,
            const KnownType& known_type) {
            if (first.size() != second.size()) { return false; }
            for (std::size_t i = 0; i < first.size(); ++i) {
                const PatternOrder order =
                    compare_pattern(first[i], second[i], known_type);
                if (order == PatternOrder::Worse ||
                    order == PatternOrder::Incomparable) {
                    return false;
                }
            }
            return true;
        }

        template <typename KnownType>
        std::string declaration_shape_signature(
            const AST::GenericPatternArg& pattern,
            const KnownType&) {
            auto type_signature = [&](const AST::Type& type,
                const auto& self) -> std::string {
                const std::string qualifier =
                    type.is_const ? "C:" : "";
                if (type.kind == AST::TypeKind::Struct) {
                    return qualifier + type.struct_name;
                }
                if (type.kind == AST::TypeKind::Pointer) {
                    return qualifier +
                        (type.pointee_type
                            ? self(*type.pointee_type, self)
                            : std::string("?")) + "*";
                }
                if (type.kind == AST::TypeKind::Array) {
                    return qualifier +
                        (type.element_type
                            ? self(*type.element_type, self)
                            : std::string("?")) + "[]";
                }
                return type.to_string();
            };

            if (pattern.is_constant) {
                return "C=" + pattern.text;
            }
            return type_signature(pattern.type, type_signature);
        }

        template <typename KnownType>
        std::string pattern_signature(
            const AST::GenericPatternArg& pattern,
            const KnownType& known_type) {
            auto type_signature = [&](const AST::Type& type,
                const auto& self) -> std::string {
                const std::string qualifier =
                    type.is_const ? "C:" : "";
                switch (type.kind) {
                case AST::TypeKind::Struct:
                    if (!type.generic_ref &&
                        is_free_identifier(
                            type.struct_name, known_type)) {
                        return qualifier + "F";
                    }
                    if (type.generic_ref) {
                        std::string out = qualifier + "G(";
                        for (const std::string& part :
                            type.generic_ref->namespace_path) {
                            out += part + "::";
                        }
                        out += type.generic_ref->generic_name + ";";
                        for (std::size_t i = 0;
                            i < type.generic_ref->arguments.size(); ++i) {
                            if (i != 0) { out += ","; }
                            const AST::GenericArgument& argument =
                                type.generic_ref->arguments[i];
                            if (argument.is_type) {
                                out += self(argument.type, self);
                            } else if (!argument.normalized_constant.empty()) {
                                out += argument.normalized_constant;
                            } else {
                                out += argument.normalize();
                            }
                        }
                        out += ";" + type.generic_ref->member + ")";
                        return out;
                    }
                    return qualifier + "S:" + type.struct_name;
                case AST::TypeKind::Pointer:
                    return qualifier + "P(" +
                        (type.pointee_type
                            ? self(*type.pointee_type, self)
                            : std::string("?")) + ")";
                case AST::TypeKind::Array:
                    return qualifier + "A(" +
                        (type.element_type
                            ? self(*type.element_type, self)
                            : std::string("?")) +
                        (type.array_size.has_value()
                            ? "," + std::to_string(*type.array_size)
                            : "") + ")";
                default:
                    return type.to_string();
                }
            };

            std::string signature;
            if (pattern.is_constant) {
                if (pattern.free_constant) {
                    signature = "FC";
                } else if (!pattern.normalized_constant.empty()) {
                    signature = "C:" + pattern.normalized_constant;
                } else if (pattern.string_constant) {
                    signature = "CS:" + pattern.string_value;
                } else if (pattern.float_constant) {
                    signature = "C:" +
                        AST::Type::format_source_double(
                            pattern.float_value);
                } else {
                    signature = "C:" +
                        std::to_string(pattern.int_value);
                }
            } else {
                signature = type_signature(pattern.type, type_signature);
            }

            if (pattern.has_constraint) {
                signature += "@" + pattern.constrained_parameter + ":" +
                    pattern.constraint.to_string();
            }
            return signature;
        }

    }

}

#endif
