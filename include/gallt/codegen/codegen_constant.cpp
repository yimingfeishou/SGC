#include "codegen.hpp"
#include "codegen_detail.hpp"
#include "../semantic/constant_folding.hpp"
#include "../semantic/lifecycle_transfer.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <sstream>
#include <stdexcept>
#include <system_error>

using namespace gallt::AST;

namespace gallt {
    using namespace codegen_detail;

    bool CodeGenerator::evaluate_scalar_constant(const AST::Expression* expr,
        const AST::Type& type, ConstantNumeric& out, bool resolve_layout) {
        ConstantEvaluationContext ctx;
        if (resolve_layout) {
            ctx.type_layout = [this](const std::string& name,
                std::size_t& size, std::size_t& align) {
                const std::optional<AST::Type> layout_type =
                    AST::Type::from_builtin_name(name);
                if (!layout_type.has_value()) { return false; }
                size = type_size(*layout_type);
                align = type_align(*layout_type);
                return true;
            };
        }
        ctx.lookup_constant = [this](const std::string& name,
            long long& int_value, double& float_value, bool& is_float) {
            const ConstantNumeric* value = lookup_constant_numeric(name);
            if (value == nullptr) { return false; }
            int_value = value->int_value;
            float_value = value->float_value;
            is_float = value->is_float;
            return true;
        };

        long long int_value = 0;
        double float_value = 0.0;
        bool is_float = false;
        if (!evaluate_constant_expression(
            expr, int_value, float_value, is_float, ctx)) {
            return false;
        }

        ConstantNumeric value;
        if (type.is_floating()) {
            double result = is_float
                ? float_value : static_cast<double>(int_value);
            if (type.kind == TypeKind::Float) {
                result = static_cast<double>(static_cast<float>(result));
            }
            value.is_float = true;
            value.float_value = result;
            value.int_value = static_cast<long long>(result);
        } else {
            long long result = is_float
                ? static_cast<long long>(float_value) : int_value;
            switch (type.kind) {
            case TypeKind::Char:
                result = static_cast<long long>(
                    static_cast<signed char>(result));
                break;
            case TypeKind::Sint:
                result = static_cast<long long>(static_cast<short>(result));
                break;
            case TypeKind::Uchar:
                result = static_cast<long long>(
                    static_cast<unsigned char>(result));
                break;
            case TypeKind::Suint:
                result = static_cast<long long>(
                    static_cast<unsigned short>(result));
                break;
            case TypeKind::Bool:
                result = result != 0 ? 1 : 0;
                break;
            case TypeKind::Int:
            case TypeKind::Uint:
                result = static_cast<long long>(static_cast<int>(
                    static_cast<unsigned int>(result)));
                break;
            case TypeKind::Luint:
                result = static_cast<long long>(
                    static_cast<unsigned long long>(result));
                break;
            default:
                break;
            }
            value.is_float = false;
            value.int_value = result;
            value.float_value = static_cast<double>(result);
        }
        out = value;
        return true;
    }

    bool CodeGenerator::fold_constant_declaration(AST::VariableDeclaration* decl,
        LocalInfo& info) {
        if (decl == nullptr || decl->initializer == nullptr) {
            return false;
        }

        auto* expr_init = dynamic_cast<AST::ExpressionInitializer*>(decl->initializer.get());
        if (expr_init == nullptr || expr_init->expr == nullptr) {
            return false;
        }

        AST::Expression* expr = expr_init->expr.get();
        info = LocalInfo{};
        info.type = decl->type;
        info.is_constant = true;
        if (decl->type.kind == TypeKind::String ||
            decl->type.kind == TypeKind::Pointer || decl->type.kind == TypeKind::Function) {
            info.constant_expr = expr;
            return true;
        }

        if (!decl->type.is_scalar()) {
            if (fold_constant_aggregate(decl, info)) {
                return true;
            }
            info.is_constant = false;
            return false;
        }

        ConstantNumeric value;
        if (!evaluate_scalar_constant(expr, decl->type, value, true)) {
            info.is_constant = false;
            return false;
        }
        if (value.is_float) {
            info.constant_text = llvm_float_constant_text(
                AST::Type::format_source_double(value.float_value));
        } else {
            info.constant_text = std::to_string(value.int_value);
        }

        if (scopes_.empty() || constant_scopes_.empty()) {
            constant_values_[decl->name] = value;
        } else {
            constant_scopes_.back()[decl->name] = value;
        }
        return true;
    }

    bool CodeGenerator::build_constant_scalar(const AST::Expression* expr,
        const AST::Type& type, std::string& out) {
        if (expr == nullptr) { return false; }

        if (type.kind == TypeKind::String) {
            auto* prim = dynamic_cast<const AST::PrimaryExpression*>(expr);
            if (prim == nullptr ||
                prim->kind != AST::PrimaryExpression::Kind::Literal ||
                prim->literal_token.type != TokenType::StringLiteral) {
                return false;
            }

            std::string bytes;
            literal::decode_escaped_bytes(
                prim->literal_token.lexeme, '"', false, bytes);
            if (bytes.size() > 15) { return false; }
            std::string buffer(bytes);
            buffer.resize(16, '\0');
            out = "%struct.gallt.string { i64 " + std::to_string(bytes.size()) +
                ", i64 16, [16 x i8] " + llvm_escape_bytes(buffer) + " }";
            return true;
        }

        if (type.kind == TypeKind::Pointer ||
            type.kind == TypeKind::Function) {
            auto* prim = dynamic_cast<const AST::PrimaryExpression*>(expr);
            if (prim != nullptr && prim->kind == AST::PrimaryExpression::Kind::Null) {
                out = llvm_type(type) + " null";
                return true;
            }

            if (type.kind == TypeKind::Pointer) {
                return false;
            }
            return false;
        }

        ConstantNumeric value;
        if (!evaluate_scalar_constant(expr, type, value, false)) {
            return false;
        }

        if (value.is_float) {
            out = llvm_type(type) + " " + llvm_float_constant_text(
                AST::Type::format_source_double(value.float_value));
            return true;
        }
        out = llvm_type(type) + " " + std::to_string(value.int_value);
        return true;
    }

    const AST::Initializer* CodeGenerator::struct_member_initializer(
        const AST::ArrayInitializer* init,
        const AST::StructDefinition* definition,
        std::size_t index) const {
        if (definition == nullptr || index >= definition->members.size()) {
            return nullptr;
        }
        const AST::StructDefinition::Member& member =
            definition->members[index];
        if (init != nullptr && index < init->elements.size()) {
            return init->elements[index].get();
        }
        return member.initializer.get();
    }

    std::size_t CodeGenerator::initializer_element_count(
        const AST::Type& type, const AST::ArrayInitializer* init) const {
        const std::size_t provided =
            init == nullptr ? 0 : init->elements.size();
        return type.kind == TypeKind::Array
            ? type.array_size.value_or(provided) : provided;
    }

    bool CodeGenerator::build_constant_initializer(const AST::Initializer* init,
        const AST::Type& type, std::string& out, bool include_type) {
        if (init == nullptr) { return false; }

        if (auto* expr_init = dynamic_cast<const AST::ExpressionInitializer*>(init)) {
            if (!build_constant_scalar(expr_init->expr.get(), type, out)) {
                return false;
            }

            if (!include_type) {
                const std::string prefix = llvm_type(type) + " ";
                if (out.rfind(prefix, 0) == 0) {
                    out.erase(0, prefix.size());
                }
            }
            return true;
        }

        auto* arr_init = dynamic_cast<const AST::ArrayInitializer*>(init);
        if (arr_init == nullptr) { return false; }

        if (type.kind == TypeKind::Array) {
            if (!type.element_type) { return false; }
            const std::size_t count =
                initializer_element_count(type, arr_init);
            std::string text = "[";

            for (std::size_t i = 0; i < count; ++i) {
                if (i != 0) { text += ", "; }

                if (i < arr_init->elements.size()) {
                    std::string element;

                    if (!build_constant_initializer(arr_init->elements[i].get(),
                        *type.element_type, element)) {
                        return false;
                    }

                    text += element;
                } else {
                    text += llvm_type(*type.element_type) + " zeroinitializer";
                }
            }

            text += "]";
            out = include_type ? llvm_type(type) + " " + text : text;
            return true;
        }

        if (type.kind == TypeKind::Struct) {
            const AST::StructDefinition* def =
                lookup_struct_definition(type.struct_name);
            if (def == nullptr) { return false; }
            if (arr_init->elements.size() > def->members.size()) { return false; }
            std::string text = "{";

            for (std::size_t i = 0; i < def->members.size(); ++i) {
                if (i != 0) { text += ", "; }
                const AST::StructDefinition::Member& member = def->members[i];
                const AST::Initializer* element =
                    struct_member_initializer(arr_init, def, i);
                if (element == nullptr) {
                    text += llvm_type(member.type) + " zeroinitializer";
                    continue;
                }

                std::string value;
                if (!build_constant_initializer(element, member.type, value)) {
                    return false;
                }

                text += value;
            }

            text += "}";
            out = include_type ? llvm_type(type) + " " + text : text;
            return true;
        }
        if (type.kind == TypeKind::Union) {
            const AST::StructDefinition* def =
                lookup_struct_definition(type.struct_name);
            const UnionInitialization selection =
                union_initialization(def, arr_init, true);
            if (!selection.valid) { return false; }
            if (selection.member == nullptr) {
                out = include_type
                    ? llvm_type(type) + " zeroinitializer"
                    : std::string("zeroinitializer");
                return true;
            }
            std::string text = "{";
            if (selection.initializer != nullptr) {
                std::string value;
                if (!build_constant_initializer(
                    selection.initializer,
                    selection.member->effective_type(), value)) {
                    return false;
                }
                text += value;
            } else {
                text += llvm_type(selection.member->effective_type()) +
                    " zeroinitializer";
            }
            type_layout::UnionStorageLayout layout;
            if (!union_storage_layout(def, layout)) { return false; }
            text += ", [" + std::to_string(layout.tail_padding) +
                " x i8] zeroinitializer}";
            text.pop_back();
            text += ", [0 x i" +
                std::to_string(layout.align * 8) +
                "] zeroinitializer}";
            out = include_type ? llvm_type(type) + " " + text : text;
            return true;
        }
        return false;
    }

    bool CodeGenerator::emit_constant_storage_initializer(
        const AST::Initializer* init, const AST::Type& type,
        const std::string& address, bool zero_initialize_unprovided) {
        if (init == nullptr) { return false; }

        std::function<bool(const AST::Initializer*, const AST::Type&)> supported;
        supported = [&](const AST::Initializer* candidate,
            const AST::Type& candidate_type) -> bool {
            if (candidate == nullptr) { return false; }

            std::string ignored;
            if (build_constant_initializer(candidate, candidate_type, ignored)) {
                return true;
            }

            if (candidate_type.kind == TypeKind::String) {
                auto* expression =
                    dynamic_cast<const AST::ExpressionInitializer*>(candidate);
                auto* literal = expression == nullptr ? nullptr :
                    dynamic_cast<const AST::PrimaryExpression*>(
                        expression->expr.get());
                return literal != nullptr &&
                    literal->kind == AST::PrimaryExpression::Kind::Literal &&
                    literal->literal_token.type == TokenType::StringLiteral;
            }

            auto* elements =
                dynamic_cast<const AST::ArrayInitializer*>(candidate);
            if (elements == nullptr) { return false; }

            if (candidate_type.kind == TypeKind::Struct) {
                const AST::StructDefinition* def =
                    lookup_struct_definition(candidate_type.struct_name);
                if (def == nullptr) { return false; }
                for (std::size_t i = 0; i < def->members.size(); ++i) {
                    const AST::StructDefinition::Member& member = def->members[i];
                    const AST::Initializer* element =
                        struct_member_initializer(elements, def, i);
                    if (element != nullptr) {
                        if (!supported(element, member.type)) { return false; }
            } else if (member.effective_type().is_struct_or_union() ||
                member.type.kind == TypeKind::Array) {
                        AST::ArrayInitializer empty(candidate->location,
                            std::vector<std::unique_ptr<AST::Initializer>>{});
                        if (!supported(&empty, member.type)) { return false; }
                    }
                }
                return true;
            }
            if (candidate_type.kind == TypeKind::Union) {
                const AST::StructDefinition* def =
                    lookup_struct_definition(candidate_type.struct_name);
                const UnionInitialization selection =
                    union_initialization(def, elements, true);
                if (!selection.valid) { return false; }
                if (selection.member == nullptr) { return true; }
                if (selection.initializer == nullptr) { return true; }
                return supported(selection.initializer,
                    selection.member->effective_type());
            }

            if (candidate_type.kind == TypeKind::Array &&
                candidate_type.element_type) {
                const std::size_t total =
                    initializer_element_count(candidate_type, elements);
                for (std::size_t i = 0; i < total; ++i) {
                    if (i < elements->elements.size()) {
                        if (!supported(elements->elements[i].get(),
                            *candidate_type.element_type)) {
                            return false;
                        }
                    } else if (candidate_type.element_type->kind ==
                            TypeKind::Struct ||
                        candidate_type.element_type->kind ==
                            TypeKind::Union ||
                        candidate_type.element_type->kind ==
                            TypeKind::Array) {
                        AST::ArrayInitializer empty(candidate->location,
                            std::vector<std::unique_ptr<AST::Initializer>>{});
                        if (!supported(&empty, *candidate_type.element_type)) {
                            return false;
                        }
                    }
                }
                return true;
            }

            return false;
        };

        if (!supported(init, type)) { return false; }

        std::string constant;
        if (build_constant_initializer(init, type, constant)) {
            emit_line("store " + constant + ", ptr " + address);
            return true;
        }

        if (type.kind == TypeKind::String) {
            auto* expression = dynamic_cast<const AST::ExpressionInitializer*>(init);
            auto* literal = expression == nullptr ? nullptr :
                dynamic_cast<const AST::PrimaryExpression*>(expression->expr.get());
            if (literal == nullptr ||
                literal->kind != AST::PrimaryExpression::Kind::Literal ||
                literal->literal_token.type != TokenType::StringLiteral) {
                return false;
            }

            std::string bytes;
            literal::decode_escaped_bytes(
                literal->literal_token.lexeme, '"', false, bytes);
            std::string global;
            auto found = string_literal_ids_.find(bytes);
            if (found != string_literal_ids_.end()) {
                global = found->second;
            } else {
                global = "str" + std::to_string(string_literals_.size());
                string_literal_ids_[bytes] = global;
                string_literals_.push_back({ bytes, global });
            }

            const std::size_t array_len = bytes.empty() ? 1u : bytes.size();
            const std::string data = new_temp("conststr");
            emit_line(data + " = getelementptr inbounds [" + std::to_string(array_len) +
                " x i8], ptr @" + global + ", i64 0, i64 0");
            emit_line("call void @gallt_string_init(ptr " + address + ", ptr " +
                data + ", i64 " + std::to_string(bytes.size()) + ")");
            return true;
        }

        auto* elements = dynamic_cast<const AST::ArrayInitializer*>(init);
        if (elements == nullptr) { return false; }

        if (type.kind == TypeKind::Struct) {
            const AST::StructDefinition* def =
                lookup_struct_definition(type.struct_name);
            if (def == nullptr) { return false; }
            const std::string struct_type = llvm_type(type);

            for (std::size_t i = 0; i < def->members.size(); ++i) {
                const AST::StructDefinition::Member& member = def->members[i];
                const AST::Initializer* element =
                    struct_member_initializer(elements, def, i);
                std::string field = new_temp("constfield");
                emit_line(field + " = getelementptr inbounds " + struct_type + ", ptr " +
                    address + ", i32 0, i32 " + std::to_string(i));
                if (element != nullptr) {
                    if (!emit_constant_storage_initializer(element, member.type,
                        field, zero_initialize_unprovided)) {
                        return false;
                    }
            } else if (member.effective_type().is_struct_or_union() ||
                member.type.kind == TypeKind::Array) {
                    AST::ArrayInitializer empty(init->location,
                        std::vector<std::unique_ptr<AST::Initializer>>{});
                    if (!emit_constant_storage_initializer(&empty, member.type,
                        field, zero_initialize_unprovided)) {
                        return false;
                    }
                } else if (zero_initialize_unprovided) {
                    emit_line("store " + llvm_type(member.type) +
                        " zeroinitializer, ptr " + field);
                }
            }
            return true;
        }
        if (type.kind == TypeKind::Union) {
            const AST::StructDefinition* def =
                lookup_struct_definition(type.struct_name);
            const UnionInitialization selection =
                union_initialization(def, elements, true);
            if (!selection.valid) { return false; }
            if (selection.member == nullptr) {
                if (zero_initialize_unprovided) {
                    emit_line("store " + llvm_type(type) +
                        " zeroinitializer, ptr " + address);
                }
                return true;
            }
            if (selection.initializer == nullptr) {
                if (zero_initialize_unprovided) {
                    emit_line("store " + llvm_type(type) +
                        " zeroinitializer, ptr " + address);
                }
                return true;
            }
            return emit_constant_storage_initializer(
                selection.initializer, selection.member->effective_type(),
                address, zero_initialize_unprovided);
        }

        if (type.kind == TypeKind::Array && type.element_type) {
            const std::size_t total =
                initializer_element_count(type, elements);
            const std::string array_type = llvm_type(type);

            for (std::size_t i = 0; i < total; ++i) {
                std::string element_address = new_temp("constelement");
                emit_line(element_address + " = getelementptr inbounds " + array_type +
                    ", ptr " + address + ", i64 0, i64 " + std::to_string(i));
                if (i < elements->elements.size()) {
                    if (!emit_constant_storage_initializer(
                        elements->elements[i].get(), *type.element_type,
                        element_address, zero_initialize_unprovided)) {
                        return false;
                    }
                } else if (type.element_type->is_struct_or_union() ||
                    type.element_type->kind == TypeKind::Array) {
                    AST::ArrayInitializer empty(init->location,
                        std::vector<std::unique_ptr<AST::Initializer>>{});
                    if (!emit_constant_storage_initializer(&empty,
                        *type.element_type, element_address,
                        zero_initialize_unprovided)) {
                        return false;
                    }
                } else if (zero_initialize_unprovided) {
                    emit_line("store " + llvm_type(*type.element_type) +
                        " zeroinitializer, ptr " + element_address);
                }
            }
            return true;
        }

        return false;
    }

    bool CodeGenerator::fold_constant_aggregate(AST::VariableDeclaration* decl,
        LocalInfo& info) {
        if (decl == nullptr || decl->initializer == nullptr) { return false; }
        if (!decl->type.is_aggregate()) {
            return false;
        }

        std::string text;
        if (!build_constant_initializer(decl->initializer.get(), decl->type, text,
            false)) {
            return false;
        }

        std::string name = "@__sgc_const$" + decl->name + "$" +
            std::to_string(constant_aggregate_counter_++);
        constant_aggregate_globals_.push_back(name +
            " = private unnamed_addr constant " + llvm_type(decl->type) + " " + text);
        info = LocalInfo{};
        info.type = decl->type;
        info.is_constant = true;
        info.address = name;
        return true;
    }

    bool CodeGenerator::build_static_global_initializer(
        AST::VariableDeclaration* decl, std::string& initializer) {
        if (decl == nullptr) { return false; }

        if (decl->type.kind == TypeKind::Struct) {
            const AST::StructDefinition* definition =
                lookup_struct_definition(decl->type.struct_name);
            const bool has_user_constructor =
                definition != nullptr &&
                !definition->constructor_names.empty();
            const bool empty_initializer =
                decl->initializer == nullptr ||
                (dynamic_cast<AST::ArrayInitializer*>(
                    decl->initializer.get()) != nullptr &&
                    static_cast<AST::ArrayInitializer*>(
                        decl->initializer.get())->elements.empty());

            if (has_user_constructor && empty_initializer) { return false; }
        }

        if (decl->initializer == nullptr) {
            if (decl->type.kind == TypeKind::Struct) {
                const AST::StructDefinition* definition =
                    lookup_struct_definition(decl->type.struct_name);
                bool all_zero = definition != nullptr;
                if (all_zero) {
                    for (const AST::StructDefinition::Member& member :
                        definition->members) {
                        if (member.initializer != nullptr) {
                            all_zero = false;
                            break;
                        }
                    }
                }
                if (all_zero) {
                    initializer = "zeroinitializer";
                    return true;
                }

                AST::ArrayInitializer empty(decl->location,
                    std::vector<std::unique_ptr<AST::Initializer>>{});
                return build_constant_initializer(&empty, decl->type,
                    initializer, false);
            }

            initializer = "zeroinitializer";
            return true;
        }

        if (decl->type.is_aggregate()) {
            return build_constant_initializer(decl->initializer.get(),
                decl->type, initializer, false);
        }

        LocalInfo info;
        if (!fold_constant_declaration(decl, info)) { return false; }
        if (!info.constant_text.empty()) {
            initializer = info.constant_text;
            return true;
        }
        if (info.constant_expr != nullptr) {
            std::string value;
            if (!build_constant_scalar(info.constant_expr, decl->type, value)) {
                return false;
            }
            const std::string prefix = llvm_type(decl->type) + " ";
            if (value.rfind(prefix, 0) == 0) {
                value.erase(0, prefix.size());
            }
            initializer = std::move(value);
            return true;
        }
        return false;
    }

    bool CodeGenerator::materialize_constexpr_aggregate(
        const AST::Initializer* init, const AST::Type& type, ExprValue& out) {
        if (init == nullptr ||
            !type.is_aggregate()) {
            return false;
        }

        std::string address = emit_alloca(llvm_type(type),
            "constexpr_aggregate");
        if (!emit_constant_storage_initializer(init, type, address)) {
            return false;
        }

        if (type_needs_cleanup(type)) {
            CleanupRecord record;
            record.type = type;
            record.address = address;
            statement_temporaries_.push_back(record);
        }

        out = ExprValue{};
        out.type = type;
        out.value = address;
        out.address = address;
        return true;
    }

    void CodeGenerator::emit_constant_aggregate_globals() {
        if (constant_aggregate_globals_.empty()) { return; }
        current_label_.clear();

        for (const std::string& line : constant_aggregate_globals_) {
            emit_line(line);
        }

        constant_aggregate_globals_.clear();
    }

    void CodeGenerator::emit_variable_declaration(AST::VariableDeclaration* decl) {
        if (decl->type.kind == TypeKind::Reflect) {
            return;
        }
        require_lifecycle_functions(decl->type);

        const bool declaration_is_const = decl->type.is_const ||
            (decl->type.kind == TypeKind::Array &&
                decl->type.element_type &&
                decl->type.element_type->is_const);
        if (declaration_is_const) {
            LocalInfo constant;
            const bool folded = decl->type.kind != TypeKind::String &&
                (!decl->address_taken ||
                decl->type.is_scalar()) &&
                fold_constant_declaration(decl, constant);
            if (folded && !decl->address_taken) {
                if (scopes_.empty()) { push_scope(); }
                scopes_.back()[decl->name] = std::move(constant);
                return;
            }
        }

        std::string type_text = llvm_type(decl->type);
        std::string address = emit_alloca(type_text, ("alloca_" + decl->name).c_str());
        LocalInfo info;
        info.type = decl->type;
        info.address = address;
        if (scopes_.empty()) { push_scope(); }
        scopes_.back()[decl->name] = std::move(info);
        emit_debug_local_variable(decl->name, decl->type, address, decl->location);

        if (decl->type.kind != TypeKind::Struct &&
            type_contains_string(decl->type) &&
            decl->initializer == nullptr) {
            emit_initialize_string_members(decl->type, address);
        }

        bool shallow_initializer = false;
        if (auto* expression = dynamic_cast<AST::ExpressionInitializer*>(
                decl->initializer.get())) {
            if (auto* primary = dynamic_cast<AST::PrimaryExpression*>(
                    expression->expr.get())) {
                shallow_initializer =
                    primary->kind ==
                        AST::PrimaryExpression::Kind::CopyMove &&
                    primary->copy_move_kind ==
                        AST::PrimaryExpression::CopyMoveKind::ShallowCopy;
            }
        }

        if (type_needs_cleanup(decl->type) && !shallow_initializer) {
            register_string_cleanup(address, decl->type);
        }

        if (declaration_is_const && decl->address_taken &&
            decl->initializer != nullptr &&
            emit_constant_storage_initializer(decl->initializer.get(),
                decl->type, address)) {
            return;
        }

        if (!decl->initializer) {
            if (declaration_is_const) {
                std::string n = std::to_string(type_size(decl->type));
                emit_line("call void @llvm.memset.p0.i64(ptr align " +
                    std::to_string(type_align(decl->type)) + " " + address +
                    ", i8 0, i64 " + n + ", i1 false)");
                return;
            }

            if (!decl->constructed_by_lowering && decl->type.kind == TypeKind::Struct) {
                AST::ArrayInitializer empty_init(decl->location,
                    std::vector<std::unique_ptr<AST::Initializer>>{});
                emit_struct_brace_initialization(address, decl->type, &empty_init);
            }

            return;
        }

        if (auto* expr_init = dynamic_cast<AST::ExpressionInitializer*>(decl->initializer.get())) {
            if (auto* bitcopy = dynamic_cast<AST::PostfixExpression*>(
                expr_init->expr.get())) {
                if (bitcopy->op == AST::PostfixExpression::Operator::Cast &&
                    bitcopy->is_bitcopy) {
                    AST::Type source_type = resolved_type(bitcopy->base.get());
                    AST::Type target_type = bitcopy->cast_type;
                    AST::Type declaration_type = decl->type;
                    source_type.is_const = false;
                    target_type.is_const = false;
                    declaration_type.is_const = false;

                    if (source_type.is_struct_or_union() &&
                        source_type == target_type &&
                        target_type == declaration_type) {
                        std::string source_address = operand_address(
                            bitcopy->base.get());
                        if (!source_address.empty()) {
                            emit_line("call void @llvm.memcpy.p0.p0.i64(ptr align " +
                                std::to_string(type_align(decl->type)) + " " +
                                address + ", ptr align " +
                                std::to_string(type_align(decl->type)) + " " +
                                source_address + ", i64 " +
                                std::to_string(type_size(decl->type)) +
                                ", i1 false)");
                            return;
                        }
                    }
                }
            }

            if (auto* cm = dynamic_cast<AST::PrimaryExpression*>(expr_init->expr.get())) {
                if (cm->kind == AST::PrimaryExpression::Kind::CopyMove) {
                    AST::Type source_type;
                    std::string source_address = operand_address(cm->paren_expr.get(),
                        &source_type);

                    if (!source_address.empty()) {
                        switch (cm->copy_move_kind) {
                        case AST::PrimaryExpression::CopyMoveKind::Copy:
                            emit_memberwise_copy(decl->type, address, source_address, false);
                            break;
                        case AST::PrimaryExpression::CopyMoveKind::Move:
                            emit_memberwise_move(decl->type, address, source_address, false);
                            break;
                        case AST::PrimaryExpression::CopyMoveKind::DeepCopy:
                            emit_deep_copy(decl->type, address, source_address);
                            break;
                        case AST::PrimaryExpression::CopyMoveKind::ShallowCopy:
                            emit_shallow_copy(decl->type, address, source_address);
                            break;
                        }

                        return;
                    }
                }
            }

            if (is_sret_returning_call(expr_init->expr.get())) {
                const std::size_t pending_size =
                    pending_sret_destinations_.size();
                pending_sret_destinations_.push_back(address);
                gen_expr(expr_init->expr.get());
                pending_sret_destinations_.resize(pending_size);
                return;
            }

            ExprValue value = gen_expr(expr_init->expr.get());
            emit_aggregate_assign(address, decl->type, value, false,
                lifecycle_transfer::is_move_source(expr_init->expr.get()));
            return;
        }

        auto* arr_init = dynamic_cast<AST::ArrayInitializer*>(decl->initializer.get());
        if (arr_init && decl->type.kind == TypeKind::Array) {
            emit_array_brace_initialization(address, decl->type, arr_init);
            return;
        }

        if (arr_init && decl->type.is_struct_or_union()) {
            emit_struct_brace_initialization(address, decl->type, arr_init);
            return;
        }
    }

    type_layout::StructDefinitionLookup
    CodeGenerator::struct_definition_lookup() const {
        return [this](const AST::Type& candidate) {
            return lookup_struct_definition(candidate);
        };
    }

    bool CodeGenerator::storage_layout_of(const AST::Type& type,
        std::size_t& size, std::size_t& align) const {
        return type_layout::storage_layout(
            type, struct_definition_lookup(), size, align);
    }

    std::size_t CodeGenerator::type_size(const AST::Type& type) const {
        std::size_t size = 0;
        std::size_t align = 1;
        if (type.kind == TypeKind::Reflect ||
            type.kind == TypeKind::Error ||
            type.is_non_object_function_type()) {
            return 0;
        }
        if (storage_layout_of(type, size, align)) {
            return size;
        }
        std::abort();
    }

    std::size_t CodeGenerator::type_align(const AST::Type& type) const {
        std::size_t size = 0;
        std::size_t align = 1;
        if (type.kind == TypeKind::Reflect ||
            type.kind == TypeKind::Error ||
            type.is_non_object_function_type()) {
            return 1;
        }
        if (storage_layout_of(type, size, align)) {
            return align;
        }
        std::abort();
    }

    bool CodeGenerator::union_storage_layout(
        const AST::StructDefinition* definition,
        type_layout::UnionStorageLayout& layout) const {
        if (definition == nullptr) { return false; }
        return type_layout::union_storage_layout(
            *definition, struct_definition_lookup(), layout);
    }

}
