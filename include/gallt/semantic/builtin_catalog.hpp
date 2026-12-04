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
            File,
            String,
        };

        enum class BuiltinParameterKind {
            FileHandle,
            Buffer,
            IntValue,
            SizeValue,
            StringValue,
            TextValue,
            SeekOrigin,
            StringPointer,
            CharValue,
        };

        enum class BuiltinResultKind {
            FileHandlePointer,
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

        inline constexpr BuiltinParameterKind kFileHandleParameter[] = {
            BuiltinParameterKind::FileHandle,
        };

        inline constexpr BuiltinParameterKind kFileReadParameters[] = {
            BuiltinParameterKind::FileHandle,
            BuiltinParameterKind::Buffer,
            BuiltinParameterKind::SizeValue,
        };

        inline constexpr BuiltinParameterKind kFileWriteParameters[] = {
            BuiltinParameterKind::FileHandle,
            BuiltinParameterKind::TextValue,
        };

        inline constexpr BuiltinParameterKind kFilePutcParameters[] = {
            BuiltinParameterKind::FileHandle,
            BuiltinParameterKind::IntValue,
        };

        inline constexpr BuiltinParameterKind kFileSeekParameters[] = {
            BuiltinParameterKind::FileHandle,
            BuiltinParameterKind::IntValue,
            BuiltinParameterKind::SeekOrigin,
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

        inline constexpr BuiltinParameterKind kStringWriteFileParameters[] = {
            BuiltinParameterKind::FileHandle,
            BuiltinParameterKind::StringValue,
        };

        inline constexpr BuiltinFunctionInfo kBuiltinFunctions[] = {
            { "fileopen", BuiltinFamily::File, kTwoStringParameters, BuiltinResultKind::FileHandlePointer, "@gallt_file_open", false },
            { "fileclose", BuiltinFamily::File, kFileHandleParameter, BuiltinResultKind::Bool, "@gallt_file_close", false },
            { "fileflush", BuiltinFamily::File, kFileHandleParameter, BuiltinResultKind::Bool, "@gallt_file_flush", false },
            { "fileread", BuiltinFamily::File, kFileReadParameters, BuiltinResultKind::Int, "@gallt_file_read", false },
            { "filewrite", BuiltinFamily::File, kFileWriteParameters, BuiltinResultKind::Int, "@gallt_file_write", false },
            { "filewritebytes", BuiltinFamily::File, kFileReadParameters, BuiltinResultKind::Int, "@gallt_file_write_bytes", false },
            { "filegetc", BuiltinFamily::File, kFileHandleParameter, BuiltinResultKind::Int, "@gallt_file_getc", false },
            { "fileputc", BuiltinFamily::File, kFilePutcParameters, BuiltinResultKind::Int, "@gallt_file_putc", false },
            { "filereadline", BuiltinFamily::File, kFileHandleParameter, BuiltinResultKind::String, "", true },
            { "filewriteline", BuiltinFamily::File, kFileWriteParameters, BuiltinResultKind::Int, "@gallt_file_writeline", false },
            { "fileseek", BuiltinFamily::File, kFileSeekParameters, BuiltinResultKind::Bool, "@gallt_file_seek", false },
            { "filetell", BuiltinFamily::File, kFileHandleParameter, BuiltinResultKind::Int, "@gallt_file_tell", false },
            { "fileeof", BuiltinFamily::File, kFileHandleParameter, BuiltinResultKind::Bool, "@gallt_file_eof", false },
            { "fileerror", BuiltinFamily::File, kFileHandleParameter, BuiltinResultKind::Int, "@gallt_file_error", false },
            { "fileremove", BuiltinFamily::File, kStringValueParameter, BuiltinResultKind::Bool, "@gallt_file_remove", false },
            { "filerename", BuiltinFamily::File, kTwoStringParameters, BuiltinResultKind::Bool, "@gallt_file_rename", false },
            { "fileexists", BuiltinFamily::File, kStringValueParameter, BuiltinResultKind::Bool, "@gallt_file_exists", false },
            { "filesize", BuiltinFamily::File, kStringValueParameter, BuiltinResultKind::Int, "@gallt_file_size", false },
            { "filecopy", BuiltinFamily::File, kTwoStringParameters, BuiltinResultKind::Bool, "@gallt_file_copy", false },
            { "filemkdir", BuiltinFamily::File, kStringValueParameter, BuiltinResultKind::Bool, "@gallt_file_mkdir", false },
            { "fileremovedir", BuiltinFamily::File, kStringValueParameter, BuiltinResultKind::Bool, "@gallt_file_removedir", false },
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
            { "strwritefile", BuiltinFamily::String, kStringWriteFileParameters, BuiltinResultKind::Int, "@gallt_string_write_file", false },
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
            return is_family(name, BuiltinFamily::File) ||
                name == "strmove" || name == "strsetchar" ||
                name == "strread" || name == "strwrite" ||
                name == "strwritefile";
        }

        inline bool is_constexpr_callable(std::string_view name) {
            return is_family(name, BuiltinFamily::String) &&
                !has_side_effect(name);
        }

        inline AST::Type parameter_type(BuiltinParameterKind kind) {
            switch (kind) {
            case BuiltinParameterKind::FileHandle:
                return AST::Type::make_pointer(
                    std::make_shared<AST::Type>(AST::Type::make_file()));
            case BuiltinParameterKind::Buffer:
                return AST::Type::make_pointer(
                    std::make_shared<AST::Type>(AST::Type::make_void()));
            case BuiltinParameterKind::IntValue:
            case BuiltinParameterKind::SizeValue:
            case BuiltinParameterKind::SeekOrigin:
                return AST::Type::make_int();
            case BuiltinParameterKind::StringValue:
            case BuiltinParameterKind::TextValue:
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
            case BuiltinResultKind::FileHandlePointer:
                return AST::Type::make_pointer(
                    std::make_shared<AST::Type>(AST::Type::make_file()));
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
