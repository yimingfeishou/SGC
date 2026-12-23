#ifndef GALLT_SEMANTIC_GENERIC_EXPANDER_INTERNAL_HPP
#define GALLT_SEMANTIC_GENERIC_EXPANDER_INTERNAL_HPP

#include "../parser/ast.hpp"
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace gallt {

    namespace generic_expander_internal {

        struct GenericEntry {
            AST::GenericDefinition* primary = nullptr;
            std::vector<AST::GenericDefinition*> specializations;
        };

        struct ConstantValue {
            long long int_value = 0;
            double float_value = 0.0;
            bool is_float = false;
            bool is_string = false;
            std::string string_value;
            AST::Type type;
            std::vector<ConstantValue> elements;
            bool is_null = false;
            bool is_symbol = false;
            bool symbol_is_function = false;
            bool symbol_is_element = false;
            std::string symbol;

            bool is_aggregate() const {
                return type.kind == AST::TypeKind::Array ||
                    type.kind == AST::TypeKind::Struct ||
                    type.kind == AST::TypeKind::Union;
            }

            std::string canonical() const;
        };

        struct Substitution {
            std::unordered_map<std::string, AST::Type> types;
            std::unordered_map<std::string, ConstantValue> constants;
            std::unordered_map<std::string, AST::Type> constant_types;
            std::unordered_map<std::string, std::string> members;
            std::unordered_map<std::string, std::vector<AST::Type>> type_packs;
            std::unordered_map<std::string, std::vector<ConstantValue>> const_packs;
            std::unordered_map<std::string, AST::Type> const_pack_element;
            std::unordered_map<std::string, std::vector<std::string>>
                fixed_pack_members;
            std::unordered_set<std::string> locals;
            AST::GenericRef instance;
            const AST::GenericDefinition* instantiated_definition =
                nullptr;
        };

        struct BoolPropertyCall {
            std::string property;
            std::string receiver_name;
            AST::Type receiver_type;
            bool receiver_is_type = false;
            bool receiver_is_pack = false;
            bool pack_empty = false;
            bool resolved = false;
            bool resolved_value = false;
        };

        struct ShortBinding {
            std::string target;
            bool is_type = false;
            std::string instance;
            bool ambiguous = false;
        };

        struct DeferredInstantiation {
            AST::GenericRef reference;
            std::string parent_target;
            std::size_t depth = 0;
        };

        struct DeferredInstantiationFrame {
            std::vector<DeferredInstantiation> tasks;
            std::size_t next = 0;
        };

        enum class CompileTimeFlow {
            Normal,
            Break,
            Continue,
            Error,
        };

    }

}

#endif
