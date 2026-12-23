#ifndef GALLT_SEMANTIC_BUILTIN_CATALOG_HPP
#define GALLT_SEMANTIC_BUILTIN_CATALOG_HPP

#include "../parser/ast.hpp"
#include <span>
#include <string_view>

namespace gallt {

    namespace builtin_catalog {

        inline constexpr std::string_view kNamespaceName = "builtin";
        inline constexpr std::string_view kInternalNamespacePrefix = "builtin$";

        enum class BuiltinFamily {
            String,
        };

        enum class BuiltinParameterKind {
            IntValue,
            StringValue,
            StringPointer,
            CharValue,
        };

        enum class BuiltinResultKind {
            Bool,
            Int,
            Char,
            String,
            Void,
        };

        struct BuiltinFunctionInfo {
            std::string_view name;
            BuiltinFamily family;
            std::span<const BuiltinParameterKind> parameters;
            BuiltinResultKind result;
            std::string_view runtime_symbol;
            bool wrapper;
        };

        inline constexpr BuiltinParameterKind kStringValueParameter[] = {
            BuiltinParameterKind::StringValue,
        };

        inline constexpr BuiltinParameterKind kTwoStringParameters[] = {
            BuiltinParameterKind::StringValue,
            BuiltinParameterKind::StringValue,
        };

        inline constexpr BuiltinParameterKind kStringMoveParameters[] = {
            BuiltinParameterKind::StringPointer,
        };

        inline constexpr BuiltinParameterKind kStringSubstrParameters[] = {
            BuiltinParameterKind::StringValue,
            BuiltinParameterKind::IntValue,
            BuiltinParameterKind::IntValue,
        };

        inline constexpr BuiltinParameterKind kThreeStringParameters[] = {
            BuiltinParameterKind::StringValue,
            BuiltinParameterKind::StringValue,
            BuiltinParameterKind::StringValue,
        };

        inline constexpr BuiltinParameterKind kStringCharAtParameters[] = {
            BuiltinParameterKind::StringValue,
            BuiltinParameterKind::IntValue,
        };

        inline constexpr BuiltinParameterKind kStringSetCharParameters[] = {
            BuiltinParameterKind::StringPointer,
            BuiltinParameterKind::IntValue,
            BuiltinParameterKind::CharValue,
        };

        inline constexpr BuiltinParameterKind kStringSplitGetParameters[] = {
            BuiltinParameterKind::StringValue,
            BuiltinParameterKind::StringValue,
            BuiltinParameterKind::IntValue,
        };

        inline constexpr BuiltinFunctionInfo kBuiltinFunctions[] = {
            { "strlen", BuiltinFamily::String, kStringValueParameter, BuiltinResultKind::Int, "@gallt_string_length", false },
            { "strconcat", BuiltinFamily::String, kTwoStringParameters, BuiltinResultKind::String, "", true },
            { "strcopy", BuiltinFamily::String, kStringValueParameter, BuiltinResultKind::String, "", true },
            { "strmove", BuiltinFamily::String, kStringMoveParameters, BuiltinResultKind::String, "", true },
            { "strcompare", BuiltinFamily::String, kTwoStringParameters, BuiltinResultKind::Int, "@gallt_string_compare", false },
            { "strcontains", BuiltinFamily::String, kTwoStringParameters, BuiltinResultKind::Bool, "@gallt_string_contains", false },
            { "strsubstr", BuiltinFamily::String, kStringSubstrParameters, BuiltinResultKind::String, "", true },
            { "strfind", BuiltinFamily::String, kTwoStringParameters, BuiltinResultKind::Int, "@gallt_string_find", false },
            { "strreplace", BuiltinFamily::String, kThreeStringParameters, BuiltinResultKind::String, "", true },
            { "strupper", BuiltinFamily::String, kStringValueParameter, BuiltinResultKind::String, "", true },
            { "strlower", BuiltinFamily::String, kStringValueParameter, BuiltinResultKind::String, "", true },
            { "strtrim", BuiltinFamily::String, kStringValueParameter, BuiltinResultKind::String, "", true },
            { "strcharat", BuiltinFamily::String, kStringCharAtParameters, BuiltinResultKind::Char, "@gallt_string_char_at", false },
            { "strsetchar", BuiltinFamily::String, kStringSetCharParameters, BuiltinResultKind::Bool, "@gallt_string_set_char", false },
            { "strsplitcount", BuiltinFamily::String, kTwoStringParameters, BuiltinResultKind::Int, "@gallt_string_split_count", false },
            { "strsplitget", BuiltinFamily::String, kStringSplitGetParameters, BuiltinResultKind::String, "", true },
            { "strread", BuiltinFamily::String, {}, BuiltinResultKind::String, "", true },
            { "strwrite", BuiltinFamily::String, kStringValueParameter, BuiltinResultKind::Void, "@gallt_string_write", false },
        };

        inline const BuiltinFunctionInfo* find_function(
            std::string_view name) {
            for (const BuiltinFunctionInfo& function : kBuiltinFunctions) {
                if (function.name == name) {
                    return &function;
                }
            }
            return nullptr;
        }

        inline std::string internal_name(std::string_view name) {
            return std::string(kInternalNamespacePrefix) + std::string(name);
        }

        inline const BuiltinFunctionInfo* find_internal_function(
            std::string_view name) {
            if (!name.starts_with(kInternalNamespacePrefix)) {
                return nullptr;
            }
            return find_function(name.substr(kInternalNamespacePrefix.size()));
        }

        inline bool is_family(std::string_view name,
            BuiltinFamily family) {
            const BuiltinFunctionInfo* function = find_function(name);
            return function != nullptr && function->family == family;
        }

        inline bool is_internal_family(std::string_view name,
            BuiltinFamily family) {
            const BuiltinFunctionInfo* function = find_internal_function(name);
            return function != nullptr && function->family == family;
        }

        inline bool has_side_effect(std::string_view name) {
            return name == "strmove" || name == "strsetchar" ||
                name == "strread" || name == "strwrite";
        }

        inline bool is_constexpr_callable(std::string_view name) {
            return is_family(name, BuiltinFamily::String) &&
                !has_side_effect(name);
        }

        inline AST::Type parameter_type(BuiltinParameterKind kind) {
            switch (kind) {
            case BuiltinParameterKind::IntValue:
                return AST::Type::make_int();
            case BuiltinParameterKind::StringValue:
                return AST::Type::make_string();
            case BuiltinParameterKind::StringPointer:
                return AST::Type::make_pointer(
                    std::make_shared<AST::Type>(AST::Type::make_string()));
            case BuiltinParameterKind::CharValue:
                return AST::Type::make_char();
            }
            return AST::Type::make_void();
        }

        inline AST::Type result_type(BuiltinResultKind kind) {
            switch (kind) {
            case BuiltinResultKind::Bool:
                return AST::Type::make_bool();
            case BuiltinResultKind::Int:
                return AST::Type::make_int();
            case BuiltinResultKind::Char:
                return AST::Type::make_char();
            case BuiltinResultKind::String:
                return AST::Type::make_string();
            case BuiltinResultKind::Void:
                return AST::Type::make_void();
            }
            return AST::Type::make_void();
        }

    }

}

#endif
