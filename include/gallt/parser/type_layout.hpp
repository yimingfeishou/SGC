#ifndef GALLT_PARSER_TYPE_LAYOUT_HPP
#define GALLT_PARSER_TYPE_LAYOUT_HPP

#include "ast.hpp"
#include <algorithm>
#include <functional>
#include <limits>

namespace gallt {
    namespace type_layout {

        using StructDefinitionLookup =
            std::function<const AST::StructDefinition*(const AST::Type&)>;

        struct UnionStorageLayout {
            AST::Type first_type = AST::Type::make_bool();
            std::size_t first_size = 1;
            std::size_t size = 1;
            std::size_t align = 1;
            std::size_t tail_padding = 0;
        };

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

        inline bool storage_layout(const AST::Type& type,
            const StructDefinitionLookup& lookup_struct,
            std::size_t& size, std::size_t& align,
            std::size_t depth = 0);

        inline bool union_storage_layout(
            const AST::StructDefinition& definition,
            const StructDefinitionLookup& lookup_struct,
            UnionStorageLayout& out, std::size_t depth = 0) {
            if (depth >= 64) { return false; }
            if (definition.members.empty()) {
                out.first_type = AST::Type::make_bool();
                out.first_size = 1;
                out.size = 1;
                out.align = 1;
                out.tail_padding = 0;
                return true;
            }

            std::size_t max_size = 0;
            std::size_t max_align = 1;
            if (!storage_layout(
                definition.members.front().effective_type(),
                lookup_struct, out.first_size, max_align, depth + 1)) {
                return false;
            }
            max_size = out.first_size;
            for (const AST::StructDefinition::Member& member :
                definition.members) {
                std::size_t member_size = 0;
                std::size_t member_align = 1;
                if (!storage_layout(member.effective_type(),
                    lookup_struct, member_size, member_align, depth + 1)) {
                    return false;
                }
                max_size = std::max(max_size, member_size);
                max_align = std::max(max_align, member_align);
            }
            if (!aligned_offset(max_size, max_align, out.size)) {
                return false;
            }
            out.first_type =
                definition.members.front().effective_type();
            out.align = max_align;
            out.tail_padding = out.size - out.first_size;
            return true;
        }

        inline bool storage_layout(const AST::Type& type,
            const StructDefinitionLookup& lookup_struct,
            std::size_t& size, std::size_t& align,
            std::size_t depth) {
            if (type.primitive_layout(size, align)) { return true; }

            switch (type.kind) {
            case AST::TypeKind::Array: {
                if (!type.array_size.has_value() ||
                    type.element_type == nullptr) {
                    return false;
                }
                std::size_t element_size = 0;
                std::size_t element_align = 1;
                if (!storage_layout(*type.element_type, lookup_struct,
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
            case AST::TypeKind::Struct:
            case AST::TypeKind::Union: {
                if (depth >= 64) { return false; }
                const AST::StructDefinition* definition =
                    type.resolved_struct != nullptr
                        ? type.resolved_struct
                        : (lookup_struct ? lookup_struct(type) : nullptr);
                if (definition == nullptr) { return false; }
                if (type.kind == AST::TypeKind::Union ||
                    definition->is_union) {
                    UnionStorageLayout union_layout;
                    if (!union_storage_layout(*definition, lookup_struct,
                        union_layout, depth)) {
                        return false;
                    }
                    size = union_layout.size;
                    align = union_layout.align;
                    return true;
                }

                std::size_t offset = 0;
                std::size_t max_align = 1;
                for (const AST::StructDefinition::Member& member :
                    definition->members) {
                    std::size_t member_size = 0;
                    std::size_t member_align = 1;
                    if (!storage_layout(member.effective_type(),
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

    }
}

#endif
