#ifndef GALLT_SEMANTIC_TYPE_CHECKER_DETAIL_HPP
#define GALLT_SEMANTIC_TYPE_CHECKER_DETAIL_HPP

#include "../semantic/type_checker.hpp"
#include "../parser/ast.hpp"
#include "../semantic/constant_folding.hpp"
#include "builtin_catalog.hpp"
#include "../common/unicode_identifier.hpp"
#include <algorithm>
#include <cctype>
#include <charconv>
#include <limits>
#include <system_error>
#include <unordered_set>
#include <functional>

namespace gallt {
    using namespace AST;

    namespace type_checker_detail {
        inline bool is_null_literal_expr(const AST::Expression* expr) {
            auto* prim = dynamic_cast<const AST::PrimaryExpression*>(expr);
            return prim != nullptr && prim->kind == AST::PrimaryExpression::Kind::Null;
        }

        inline bool is_source_identifier_text(std::string_view name) {
            if (name.empty()) { return false; }

            std::size_t offset = 0;
            bool first = true;
            while (offset < name.size()) {
                if (name[offset] == '$') {
                    ++offset;
                    first = false;
                    continue;
                }

                const unicode_identifier::Utf8Codepoint codepoint =
                    unicode_identifier::decode_utf8(name, offset);
                if (codepoint.length == 0) { return false; }

                const bool valid = first
                    ? unicode_identifier::is_identifier_start(codepoint.value)
                    : unicode_identifier::is_identifier_continue(codepoint.value);
                if (!valid) { return false; }

                offset += codepoint.length;
                first = false;
            }

            return true;
        }

        inline const char* export_conflict_kind_name(SymbolKind kind) {
            switch (kind) {
            case SymbolKind::Variable: return "variable";
            case SymbolKind::Parameter: return "variable";
            case SymbolKind::Struct: return "type";
            case SymbolKind::FunctionPointer: return "function pointer declaration";
            default: return "declaration";
            }
        }

        inline bool is_valid_file_open_mode(std::string_view mode) {
            static const char* kModes[] = {
                "r", "w", "a", "r+", "w+", "a+",
                "rb", "wb", "ab", "r+b", "w+b", "a+b",
            };

            for (const char* candidate : kModes) {
                if (mode == candidate) { return true; }
            }

            return false;
        }

        inline bool string_literal_content(std::string_view lexeme, std::string& out) {
            if (is_literal_string_lexeme(lexeme)) {
                out.assign(literal_string_content(lexeme));
                return true;
            }

            if (lexeme.size() < 2 || lexeme.front() != '"' || lexeme.back() != '"') {
                return false;
            }

            std::string_view inner = lexeme.substr(1, lexeme.size() - 2);
            if (inner.find('\\') != std::string_view::npos) {
                return false;
            }

            out.assign(inner);
            return true;
        }

        inline bool types_equal_modulo_const(const AST::Type& a, const AST::Type& b) {
            if (a.kind != b.kind) { return false; }

            switch (a.kind) {
            case TypeKind::Array:
                if (a.array_size.has_value() != b.array_size.has_value()) { return false; }
                if (a.array_size.has_value() && *a.array_size != *b.array_size) { return false; }
                if ((a.element_type == nullptr) != (b.element_type == nullptr)) { return false; }
                return a.element_type
                    ? types_equal_modulo_const(*a.element_type, *b.element_type)
                    : true;
            case TypeKind::Pointer:
                if ((a.pointee_type == nullptr) != (b.pointee_type == nullptr)) { return false; }
                return a.pointee_type
                    ? types_equal_modulo_const(*a.pointee_type, *b.pointee_type)
                    : true;
            case TypeKind::Struct:
                return a.struct_name == b.struct_name;
            case TypeKind::Function:
                if (a.function_pointer != b.function_pointer) {
                    return false;
                }

                if (a.parameter_types.size() != b.parameter_types.size()) { return false; }

                for (std::size_t i = 0; i < a.parameter_types.size(); ++i) {
                    if (!types_equal_modulo_const(a.parameter_types[i],
                        b.parameter_types[i])) {
                        return false;
                    }
                }

                if ((a.return_type == nullptr) != (b.return_type == nullptr)) { return false; }
                return a.return_type
                    ? types_equal_modulo_const(*a.return_type, *b.return_type)
                    : true;
            default:
                return true;
            }
        }

        inline bool const_qualification_ok(const AST::Type& from, const AST::Type& to) {
            if (from.kind != to.kind) { return false; }
            if (from.is_const && !to.is_const) { return false; }

            switch (from.kind) {
            case TypeKind::Array:
                if (from.element_type && to.element_type) {
                    return const_qualification_ok(*from.element_type, *to.element_type);
                }
                return true;
            case TypeKind::Pointer:
                if (from.pointee_type && to.pointee_type) {
                    return const_qualification_ok(*from.pointee_type, *to.pointee_type);
                }
                return true;
            case TypeKind::Function:
                if (from.function_pointer != to.function_pointer) {
                    return false;
                }

                if ((from.return_type == nullptr) != (to.return_type == nullptr)) {
                    return false;
                }

                if (from.return_type && !const_qualification_ok(*from.return_type,
                    *to.return_type)) {
                    return false;
                }

                if (from.parameter_types.size() != to.parameter_types.size()) {
                    return false;
                }

                for (std::size_t i = 0; i < from.parameter_types.size(); ++i) {
                    if (!const_qualification_ok(from.parameter_types[i],
                        to.parameter_types[i])) {
                        return false;
                    }
                }

                return true;
            default:
                return true;
            }
        }

        inline bool constructor_this_pointer_compatible(const AST::Type& from,
            const AST::Type& to) {
            if (from.kind != AST::TypeKind::Pointer ||
                to.kind != AST::TypeKind::Pointer ||
                from.pointee_type == nullptr || to.pointee_type == nullptr) {
                return false;
            }

            return from.pointee_type->is_const &&
                !to.pointee_type->is_const &&
                from.pointee_type->kind == AST::TypeKind::Struct &&
                to.pointee_type->kind == AST::TypeKind::Struct &&
                from.pointee_type->struct_name == to.pointee_type->struct_name;
        }

        inline AST::Type without_top_level_const(AST::Type type) {
            type.is_const = false;
            return type;
        }

        inline bool const_qualification_equal(const AST::Type& left,
            const AST::Type& right) {
            if (left.is_const != right.is_const) { return false; }
            if (left.kind != right.kind) { return true; }

            switch (left.kind) {
            case TypeKind::Array:
                return !left.element_type || !right.element_type ||
                    const_qualification_equal(*left.element_type,
                        *right.element_type);
            case TypeKind::Pointer:
                return !left.pointee_type || !right.pointee_type ||
                    const_qualification_equal(*left.pointee_type,
                        *right.pointee_type);
            case TypeKind::Function:
                if ((left.return_type == nullptr) !=
                        (right.return_type == nullptr) ||
                    left.function_pointer != right.function_pointer ||
                    left.parameter_types.size() != right.parameter_types.size()) {
                    return false;
                }
                if (left.return_type &&
                    !const_qualification_equal(*left.return_type,
                        *right.return_type)) {
                    return false;
                }
                for (std::size_t i = 0; i < left.parameter_types.size(); ++i) {
                    if (!const_qualification_equal(left.parameter_types[i],
                        right.parameter_types[i])) {
                        return false;
                    }
                }
                return true;
            default:
                return true;
            }
        }

        inline bool types_equal_ignoring_top_level_const(AST::Type left,
            AST::Type right) {
            left.is_const = false;
            right.is_const = false;
            return left == right;
        }

        using StructDefinitionLookup =
            std::function<const AST::StructDefinition*(const AST::Type&)>;

        inline const AST::StructDefinition* struct_definition_for(
            const AST::Type& type,
            const StructDefinitionLookup& lookup_struct) {
            if (type.kind != TypeKind::Struct) { return nullptr; }
            if (type.resolved_struct != nullptr) {
                return type.resolved_struct;
            }
            return lookup_struct ? lookup_struct(type) : nullptr;
        }

        inline const AST::StructDefinition::Member* struct_member_for(
            const AST::Type& type, std::string_view name,
            const StructDefinitionLookup& lookup_struct) {
            const AST::StructDefinition* definition =
                struct_definition_for(type, lookup_struct);
            if (definition == nullptr) { return nullptr; }

            for (const AST::StructDefinition::Member& member :
                definition->members) {
                if (member.name == name) { return &member; }
            }

            return nullptr;
        }

        inline bool function_signatures_equal(const AST::Type& expected,
            const AST::Type& actual) {
            if (expected.kind != TypeKind::Function ||
                actual.kind != TypeKind::Function) {
                return false;
            }
            if (!expected.return_type || !actual.return_type) {
                return false;
            }
            if (!(*expected.return_type == *actual.return_type)) {
                return false;
            }
            if (expected.is_variadic != actual.is_variadic) {
                return false;
            }
            if (expected.is_variadic) {
                if (static_cast<bool>(expected.variadic_element_type) !=
                    static_cast<bool>(actual.variadic_element_type)) {
                    return false;
                }
                if (expected.variadic_element_type &&
                    actual.variadic_element_type &&
                    !(*expected.variadic_element_type ==
                        *actual.variadic_element_type)) {
                    return false;
                }
            }
            if (expected.parameter_types.size() !=
                actual.parameter_types.size()) {
                return false;
            }
            for (std::size_t i = 0;
                i < expected.parameter_types.size(); ++i) {
                if (!(expected.parameter_types[i] ==
                    actual.parameter_types[i])) {
                    return false;
                }
            }
            return true;
        }

        inline bool implicitly_convertible(const AST::Type& from,
            const AST::Type& to) {
            AST::Type unqualified_from = from;
            AST::Type unqualified_to = to;
            unqualified_from.is_const = false;
            unqualified_to.is_const = false;

            if (unqualified_from == unqualified_to) { return true; }

            auto documented_lattice_rank =
                [](const AST::Type& type) -> int {
                switch (type.kind) {
                case TypeKind::Char: return 0;
                case TypeKind::Uchar: return 1;
                case TypeKind::Sint: return 2;
                case TypeKind::Suint: return 3;
                case TypeKind::Int: return 4;
                case TypeKind::Uint: return 5;
                case TypeKind::Lint: return 6;
                case TypeKind::Luint: return 7;
                case TypeKind::Float: return 8;
                case TypeKind::Double: return 9;
                default: return -1;
                }
            };

            if (documented_lattice_rank(from) >= 0 &&
                documented_lattice_rank(to) >= 0) {
                return true;
            }
            if (to.kind == TypeKind::Bool && from.is_arithmetic()) {
                return true;
            }
            if (from.kind == TypeKind::Bool && to.is_arithmetic()) {
                return true;
            }
            if (from.kind == TypeKind::Pointer &&
                to.kind == TypeKind::Pointer) {
                if (from.pointee_type && to.pointee_type &&
                    (from.pointee_type->kind == TypeKind::Void ||
                        to.pointee_type->kind == TypeKind::Void)) {
                    return !from.pointee_type->is_const ||
                        to.pointee_type->is_const;
                }
                if (!from.pointee_type || !to.pointee_type ||
                    !const_qualification_ok(*from.pointee_type,
                        *to.pointee_type)) {
                    return false;
                }
                return types_equal_modulo_const(*from.pointee_type,
                    *to.pointee_type);
            }
            if (from.kind == TypeKind::Function &&
                to.kind == TypeKind::Function &&
                !from.function_pointer && to.function_pointer) {
                return function_signatures_equal(from, to);
            }
            if (from.kind == TypeKind::Array &&
                to.kind == TypeKind::Pointer) {
                if (from.element_type && to.pointee_type) {
                    if (to.pointee_type->kind == TypeKind::Void) {
                        return !from.element_type->is_const ||
                            to.pointee_type->is_const;
                    }
                    if (!const_qualification_ok(*from.element_type,
                        *to.pointee_type)) {
                        return false;
                    }
                    return types_equal_modulo_const(*from.element_type,
                        *to.pointee_type);
                }
            }
            return false;
        }

        inline bool aligned_offset(std::size_t value,
            std::size_t alignment, std::size_t& out) {
            if (alignment <= 1) {
                out = value;
                return true;
            }
            const std::size_t limit =
                std::numeric_limits<std::size_t>::max();
            if (value > limit - (alignment - 1)) { return false; }
            out = (value + alignment - 1) / alignment * alignment;
            return true;
        }

        inline bool type_layout_of(const AST::Type& type,
            const StructDefinitionLookup& lookup_struct,
            std::size_t& size, std::size_t& align,
            std::size_t depth = 0) {
            if (type.primitive_layout(size, align)) { return true; }

            switch (type.kind) {
            case TypeKind::Array: {
                if (!type.array_size.has_value() ||
                    type.element_type == nullptr) {
                    return false;
                }
                std::size_t element_size = 0;
                std::size_t element_align = 1;
                if (!type_layout_of(*type.element_type, lookup_struct,
                    element_size, element_align, depth)) {
                    return false;
                }
                const std::size_t count = *type.array_size;
                if (count != 0 &&
                    element_size >
                        std::numeric_limits<std::size_t>::max() / count) {
                    return false;
                }
                size = element_size * count;
                align = element_align;
                return true;
            }
            case TypeKind::Struct: {
                if (depth >= 64) { return false; }
                const AST::StructDefinition* definition =
                    struct_definition_for(type, lookup_struct);
                if (definition == nullptr) { return false; }

                std::size_t offset = 0;
                std::size_t max_align = 1;
                for (const AST::StructDefinition::Member& member :
                    definition->members) {
                    std::size_t member_size = 0;
                    std::size_t member_align = 1;
                    if (!type_layout_of(member.effective_type(),
                        lookup_struct, member_size, member_align,
                        depth + 1)) {
                        return false;
                    }
                    max_align = std::max(max_align, member_align);
                    if (!aligned_offset(offset, member_align, offset)) {
                        return false;
                    }
                    if (member_size >
                        std::numeric_limits<std::size_t>::max() - offset) {
                        return false;
                    }
                    offset += member_size;
                }
                if (!aligned_offset(offset, max_align, size)) {
                    return false;
                }
                align = max_align;
                return true;
            }
            default:
                return false;
            }
        }

        inline bool cast_pointer_conversion_allowed(const AST::Type& from,
            const AST::Type& to) {
            if (from.kind == TypeKind::Array && to.kind == TypeKind::Pointer) {
                return from.element_type && to.pointee_type &&
                    const_qualification_equal(*from.element_type, *to.pointee_type) &&
                    types_equal_ignoring_top_level_const(*from.element_type,
                        *to.pointee_type);
            }

            if (from.kind == TypeKind::Function &&
                to.kind == TypeKind::Function) {
                return const_qualification_equal(from, to) &&
                    types_equal_ignoring_top_level_const(from, to);
            }

            if (from.kind != TypeKind::Pointer ||
                to.kind != TypeKind::Pointer ||
                !from.pointee_type || !to.pointee_type) {
                return false;
            }

            if (!const_qualification_equal(*from.pointee_type,
                *to.pointee_type)) {
                return false;
            }

            if (from.pointee_type->kind == TypeKind::Void ||
                to.pointee_type->kind == TypeKind::Void) {
                return true;
            }

            return types_equal_ignoring_top_level_const(*from.pointee_type,
                *to.pointee_type);
        }

        inline bool supports_zero_value(const AST::Type& type) {
            return type.kind == TypeKind::Bool ||
                type.kind == TypeKind::Char ||
                type.kind == TypeKind::Uchar ||
                type.kind == TypeKind::Int ||
                type.kind == TypeKind::Uint ||
                type.kind == TypeKind::Sint ||
                type.kind == TypeKind::Suint ||
                type.kind == TypeKind::Lint ||
                type.kind == TypeKind::Luint ||
                type.kind == TypeKind::Float ||
                type.kind == TypeKind::Double ||
                type.kind == TypeKind::String ||
                type.kind == TypeKind::Pointer ||
                type.kind == TypeKind::Function;
        }

        inline void collect_struct_names_from_type(const AST::Type& type,
            std::unordered_set<std::string>& out) {
            switch (type.kind) {
            case TypeKind::Struct:
                if (!type.struct_name.empty()) { out.insert(type.struct_name); }
                break;
            case TypeKind::Pointer:
                if (type.pointee_type) {
                    collect_struct_names_from_type(*type.pointee_type, out);
                }
                break;
            case TypeKind::Array:
                if (type.element_type) {
                    collect_struct_names_from_type(*type.element_type, out);
                }
                break;
            default:
                break;
            }
        }

        inline bool type_has_unresolved_generic(const AST::Type& type) {
            if (type.kind == TypeKind::Error) { return true; }
            if (type.generic_ref) {
                return type.struct_name.find('$') == std::string::npos;
            }
            if (type.element_type && type_has_unresolved_generic(*type.element_type)) {
                return true;
            }
            if (type.pointee_type && type_has_unresolved_generic(*type.pointee_type)) {
                return true;
            }
            if (type.return_type && type_has_unresolved_generic(*type.return_type)) {
                return true;
            }
            for (const AST::Type& parameter : type.parameter_types) {
                if (type_has_unresolved_generic(parameter)) { return true; }
            }
            return false;
        }

        inline std::string sanitize_identifier(std::string_view text) {
            std::string out;
            out.reserve(text.size());

            for (char c : text) {
                switch (c) {
                case '<': out += 'L'; break;
                case '>': out += 'G'; break;
                case '*': out += 'P'; break;
                case '[': out += 'A'; break;
                case ']': out += 'Z'; break;
                case ',': out += 'C'; break;
                case '.': out += 'D'; break;
                case ' ': break;
                default: out += c; break;
                }
            }

            return out;
        }

    }
}

#endif
