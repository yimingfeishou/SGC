#include "ast.hpp"
#include <cctype>
#include <sstream>

namespace gallt {
    namespace AST {

        std::string_view Type::strip_integer_suffix(std::string_view lexeme) noexcept {
            std::size_t count = 0;

            while (count < 2 && count + 1 < lexeme.size()) {
                const char c = lexeme[lexeme.size() - 1 - count];
                if (c == 'l' || c == 'L' || c == 's' || c == 'S' ||
                    c == 'u' || c == 'U') {
                    ++count;
                } else {
                    break;
                }
            }

            if (count != 0) {
                lexeme.remove_suffix(count);
            }

            return lexeme;
        }

        Type Type::integer_literal_type(std::string_view lexeme) noexcept {
            const std::string_view digits = strip_integer_suffix(lexeme);
            std::string_view suffix = lexeme.substr(digits.size());

            auto lower = [](char c) {
                return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            };

            if (suffix.size() == 2 && lower(suffix[0]) == 'l' && lower(suffix[1]) == 'u') {
                return make_luint();
            }

            if (suffix.size() == 2 && lower(suffix[0]) == 's' && lower(suffix[1]) == 'u') {
                return make_suint();
            }

            if (suffix.size() == 1 && lower(suffix[0]) == 'l') {
                return make_lint();
            }

            if (suffix.size() == 1 && lower(suffix[0]) == 's') {
                return make_sint();
            }

            if (suffix.size() == 1 && lower(suffix[0]) == 'u') {
                return make_uint();
            }

            return make_int();
        }

        Type Type::float_literal_type(std::string_view lexeme) noexcept {
            if (!lexeme.empty()) {
                const char last = lexeme.back();
                if (last == 'f' || last == 'F') {
                    return make_float();
                }
            }
            return make_double();
        }

        std::string Type::format_source_double(double value) {
            std::ostringstream format;
            format << std::setprecision(
                std::numeric_limits<double>::max_digits10) << value;
            return format.str();
        }

        std::optional<Type> Type::from_builtin_name(
            std::string_view name) {
            if (name == "int") { return make_int(); }
            if (name == "lint") { return make_lint(); }
            if (name == "sint") { return make_sint(); }
            if (name == "uint") { return make_uint(); }
            if (name == "luint") { return make_luint(); }
            if (name == "suint") { return make_suint(); }
            if (name == "float") { return make_float(); }
            if (name == "double") { return make_double(); }
            if (name == "char") { return make_char(); }
            if (name == "uchar") { return make_uchar(); }
            if (name == "bool") { return make_bool(); }
            if (name == "string") { return make_string(); }
            if (name == "void") { return make_void(); }
            return std::nullopt;
        }

        bool Type::is_builtin_name(std::string_view name) {
            return from_builtin_name(name).has_value();
        }

        bool Type::contains(TypeKind target) const {
            if (kind == target) {
                return true;
            }
            if (element_type != nullptr && element_type->contains(target)) {
                return true;
            }
            if (pointee_type != nullptr && pointee_type->contains(target)) {
                return true;
            }
            if (return_type != nullptr && return_type->contains(target)) {
                return true;
            }
            for (const Type& parameter : parameter_types) {
                if (parameter.contains(target)) {
                    return true;
                }
            }
            return variadic_element_type != nullptr &&
                variadic_element_type->contains(target);
        }

        bool Type::primitive_layout(std::size_t& size,
            std::size_t& align) const {
            switch (kind) {
            case TypeKind::Int:
            case TypeKind::Uint:
            case TypeKind::Float:
                size = 4;
                align = 4;
                return true;
            case TypeKind::Sint:
            case TypeKind::Suint:
                size = 2;
                align = 2;
                return true;
            case TypeKind::Lint:
            case TypeKind::Luint:
            case TypeKind::Double:
                size = 8;
                align = 8;
                return true;
            case TypeKind::Char:
            case TypeKind::Uchar:
            case TypeKind::Bool:
                size = 1;
                align = 1;
                return true;
            case TypeKind::String:
                size = 32;
                align = 8;
                return true;
            case TypeKind::Pointer:
                size = 8;
                align = 8;
                return true;
            case TypeKind::Function:
                if (!function_pointer) { return false; }
                size = 8;
                align = 8;
                return true;
            case TypeKind::Void:
                size = 0;
                align = 1;
                return true;
            default:
                return false;
            }
        }

        bool Type::operator==(const Type& other) const {
            if (kind != other.kind) {
                return false;
            }

            if (is_const != other.is_const) {
                return false;
            }

            switch (kind) {
            case TypeKind::Int:
            case TypeKind::Lint:
            case TypeKind::Sint:
            case TypeKind::Uint:
            case TypeKind::Luint:
            case TypeKind::Suint:
            case TypeKind::Float:
            case TypeKind::Double:
            case TypeKind::Char:
            case TypeKind::Uchar:
            case TypeKind::Bool:
            case TypeKind::String:
            case TypeKind::Void:
            case TypeKind::Reflect:
            case TypeKind::Error:
                return true;
            case TypeKind::Array:
                if (pack_projection != other.pack_projection) {
                    return false;
                }

                if (pack_projection_index_text != other.pack_projection_index_text) {
                    return false;
                }

                if (array_size.has_value() != other.array_size.has_value()) {
                    return false;
                }

                if (array_size.has_value() && *array_size != *other.array_size) {
                    return false;
                }

                return element_type && other.element_type
                    ? *element_type == *other.element_type
                    : element_type == other.element_type;
            case TypeKind::Pointer:
                return pointee_type && other.pointee_type
                    ? *pointee_type == *other.pointee_type
                    : pointee_type == other.pointee_type;
            case TypeKind::Struct:
            case TypeKind::Union:
                return struct_name == other.struct_name;
            case TypeKind::Function:
                if (function_pointer != other.function_pointer) {
                    return false;
                }

                if (is_variadic != other.is_variadic) {
                    return false;
                }

                if (is_c_variadic != other.is_c_variadic) {
                    return false;
                }

                if (parameter_types.size() != other.parameter_types.size()) {
                    return false;
                }

                for (size_t i = 0; i < parameter_types.size(); ++i) {
                    if (!(parameter_types[i] == other.parameter_types[i])) {
                        return false;
                    }
                }

                if (is_variadic) {
                    if (static_cast<bool>(variadic_element_type) !=
                        static_cast<bool>(other.variadic_element_type)) {
                        return false;
                    }

                    if (variadic_element_type && other.variadic_element_type &&
                        !(*variadic_element_type == *other.variadic_element_type)) {
                        return false;
                    }
                }

                return return_type && other.return_type
                    ? *return_type == *other.return_type
                    : return_type == other.return_type;
            }

            return false;
        }

        namespace {
            void append_type_text(const Type& type, bool source_form,
                std::ostringstream& out, bool reflection_form);

            void append_function_parameters(const Type& type,
                bool source_form, std::ostringstream& out,
                bool reflection_form) {
                out << '(';
                for (size_t i = 0; i < type.parameter_types.size(); ++i) {
                    if (i != 0) {
                        out << ", ";
                    }

                    append_type_text(type.parameter_types[i], source_form, out,
                        reflection_form);
                }

                if (type.is_variadic) {
                    if (!type.parameter_types.empty()) {
                        out << ", ";
                    }

                    if (type.variadic_element_type) {
                        append_type_text(*type.variadic_element_type,
                            source_form, out, reflection_form);
                    }

                    out << "...";
                } else if (type.is_c_variadic) {
                    if (!type.parameter_types.empty()) {
                        out << ", ";
                    }

                    out << "...";
                }
                out << ')';
            }

            void append_type_text(const Type& type, bool source_form,
                std::ostringstream& out, bool reflection_form = false) {
                if (!type.alias_name.empty()) {
                    out << type.alias_name;
                    return;
                }

                switch (type.kind) {
                case TypeKind::Int:
                case TypeKind::Lint:
                case TypeKind::Sint:
                case TypeKind::Uint:
                case TypeKind::Luint:
                case TypeKind::Suint:
                case TypeKind::Float:
                case TypeKind::Double:
                case TypeKind::Char:
                case TypeKind::Uchar:
                case TypeKind::Bool:
                case TypeKind::String:
                case TypeKind::Void:
                case TypeKind::Reflect:
                case TypeKind::Error:
                    if (type.is_const) {
                        out << "const ";
                    }

                    switch (type.kind) {
                    case TypeKind::Int:    out << "int"; break;
                    case TypeKind::Lint:   out << "lint"; break;
                    case TypeKind::Sint:   out << "sint"; break;
                    case TypeKind::Uint:   out << "uint"; break;
                    case TypeKind::Luint:  out << "luint"; break;
                    case TypeKind::Suint:  out << "suint"; break;
                    case TypeKind::Float:  out << "float"; break;
                    case TypeKind::Double: out << "double"; break;
                    case TypeKind::Char:   out << "char"; break;
                    case TypeKind::Uchar:  out << "uchar"; break;
                    case TypeKind::Bool:   out << "bool"; break;
                    case TypeKind::String: out << "string"; break;
                    case TypeKind::Void:   out << "void"; break;
                    case TypeKind::Reflect: out << "reflect"; break;
                    case TypeKind::Error:  out << "error"; break;
                    default: break;
                    }
                    break;
                case TypeKind::Array:
                    {
                        std::vector<const Type*> arrays;
                        const Type* element = &type;
                        while (element->kind == TypeKind::Array &&
                            element->element_type != nullptr) {
                            arrays.push_back(element);
                            element = element->element_type.get();
                        }
                        append_type_text(*element, source_form, out,
                            reflection_form);
                        for (const Type* array : arrays) {
                            if (array->pack_projection ==
                                PackProjectionKind::First) {
                                out << ".first";
                            } else if (array->pack_projection ==
                                PackProjectionKind::Last) {
                                out << ".last";
                            } else {
                                out << '[';
                                if (!array->pack_projection_index_text.empty()) {
                                    out << array->pack_projection_index_text;
                                } else if (array->array_size.has_value()) {
                                    out << *array->array_size;
                                }
                                out << ']';
                            }
                        }
                    }
                    if (type.is_const) {
                        out << " const";
                    }
                    break;
                case TypeKind::Pointer:
                    {
                        std::vector<const Type*> pointers;
                        const Type* current = &type;
                        while (current->kind == TypeKind::Pointer &&
                            current->pointee_type != nullptr) {
                            pointers.push_back(current);
                            current = current->pointee_type.get();
                        }

                        if (current->kind == TypeKind::Pointer) {
                            out << "void";
                        } else {
                            append_type_text(*current, source_form, out,
                                reflection_form);
                        }

                        const bool function_pointer_chain =
                            current->kind == TypeKind::Function &&
                            current->function_pointer;
                        for (auto pointer = pointers.rbegin();
                            pointer != pointers.rend(); ++pointer) {
                            if (function_pointer_chain) {
                                out << ' ';
                            }
                            out << '*';
                            if ((*pointer)->is_const) {
                                out << " const";
                            }
                        }
                    }
                    break;
                case TypeKind::Struct:
                case TypeKind::Union:
                    if (type.is_const) {
                        out << "const ";
                    }

                    if (type.generic_ref) {
                        out << (source_form
                            ? type.generic_ref->to_string()
                            : type.generic_ref->internal_string());
                    } else if (source_form) {
                        out << (type.source_name.empty()
                            ? type.struct_name : type.source_name);
                    } else {
                        out << (type.kind == TypeKind::Union
                            ? "union " : "struct ") << type.struct_name;
                    }
                    break;
                case TypeKind::Function:
                    if (type.return_type) {
                        append_type_text(*type.return_type, source_form, out,
                            reflection_form);
                    } else {
                        out << "void";
                    }

                    append_function_parameters(type, source_form, out,
                        reflection_form);
                    if (type.function_pointer) {
                        out << '*';
                    }
                    if (type.is_const) {
                        out << " const";
                    }
                    break;
                }
            }

            std::string type_text(const Type& type, bool source_form) {
                std::ostringstream out;
                append_type_text(type, source_form, out);
                return out.str();
            }

            std::string reflection_type_text(const Type& type) {
                std::ostringstream out;
                append_type_text(type, true, out, true);
                return out.str();
            }

            std::string function_declaration_text(const Type& type,
                std::string_view name) {
                std::ostringstream out;
                if (type.return_type) {
                    append_type_text(*type.return_type, true, out, true);
                } else {
                    out << "void";
                }

                append_function_parameters(type, true, out, true);
                if (type.function_pointer) {
                    out << '*';
                }
                out << ' ' << name;

                if (type.is_const) {
                    out << " const";
                }
                return out.str();
            }
        }

        std::string Type::to_string() const {
            return type_text(*this, false);
        }

        std::string Type::to_source_string() const {
            return type_text(*this, true);
        }

        std::string Type::to_reflection_string() const {
            return reflection_type_text(*this);
        }

        std::string Type::to_declaration_string(std::string_view name) const {
            if (name.empty()) {
                return to_reflection_string();
            }
            if (!alias_name.empty()) {
                return to_reflection_string() + " " + std::string(name);
            }

            const Type* base = this;
            std::string dimensions;
            while (base->kind == TypeKind::Array) {
                if (base->pack_projection != PackProjectionKind::None ||
                    base->element_type == nullptr) {
                    return to_reflection_string() + " " + std::string(name);
                }
                dimensions += '[';
                if (base->array_size.has_value()) {
                    dimensions += std::to_string(*base->array_size);
                }
                dimensions += ']';
                base = base->element_type.get();
            }

            if (!dimensions.empty()) {
                return base->to_reflection_string() + " " +
                    std::string(name) + dimensions;
            }
            if (kind == TypeKind::Function) {
                return function_declaration_text(*this, name);
            }
            return to_reflection_string() + " " + std::string(name);
        }

    }
}
