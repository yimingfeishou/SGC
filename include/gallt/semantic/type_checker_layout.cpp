#include "../semantic/type_checker.hpp"
#include "../semantic/diagnosed_registry.hpp"
#include "type_checker_detail.hpp"
#include "lifecycle_transfer.hpp"
#include "../parser/ast.hpp"
#include "../semantic/constant_folding.hpp"
#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdlib>
#include <system_error>
#include <unordered_set>
#include <functional>

using namespace gallt::AST;

namespace gallt {
    using namespace type_checker_detail;

    void TypeChecker::collect_local_structs(AST::Statement* stmt) {
        if (stmt == nullptr) { return; }
        if (auto* def = dynamic_cast<AST::StructDefinition*>(stmt)) {
            if (struct_defs_.find(def->name) == struct_defs_.end() &&
                predeclared_structs_.find(def->name) == predeclared_structs_.end()) {
                predeclared_structs_[def->name] = def;
            }
        }

        if (auto* block = dynamic_cast<AST::Block*>(stmt)) {
            for (auto& inner : block->statements) {
                collect_local_structs(inner.get());
            }

            return;
        }

        if (auto* ifs = dynamic_cast<AST::IfStatement*>(stmt)) {
            collect_local_structs(ifs->then_block.get());
            if (ifs->else_block) { collect_local_structs(ifs->else_block.get()); }
            return;
        }

        if (auto* for_stmt = dynamic_cast<AST::ForStatement*>(stmt)) {
            if (for_stmt->init) { collect_local_structs(for_stmt->init.get()); }
            if (for_stmt->body) { collect_local_structs(for_stmt->body.get()); }
            return;
        }

        if (auto* while_stmt = dynamic_cast<AST::WhileStatement*>(stmt)) {
            if (while_stmt->body) { collect_local_structs(while_stmt->body.get()); }
            return;
        }

        if (auto* switch_stmt = dynamic_cast<AST::SwitchCaseStatement*>(stmt)) {
            for (AST::SwitchCaseStatement::Clause& clause : switch_stmt->clauses) {
                for (std::unique_ptr<AST::Statement>& child : clause.statements) {
                    collect_local_structs(child.get());
                }
            }
            return;
        }
    }

    bool TypeChecker::type_contains_struct_by_value(const AST::Type& type,
        const std::string& target, std::vector<std::string>& visited) {
        if (type.kind == TypeKind::Array) {
            return type.element_type != nullptr &&
                type_contains_struct_by_value(*type.element_type, target, visited);
        }

        if (type.kind != TypeKind::Struct) {
            return false;
        }

        if (type.struct_name == target) {
            return true;
        }

        if (std::find(visited.begin(), visited.end(), type.struct_name) != visited.end()) {
            return false;
        }

        visited.push_back(type.struct_name);
        AST::StructDefinition* def = get_struct_definition(type.struct_name);
        if (def == nullptr) { return false; }

        for (const auto& member : def->members) {
            if (type_contains_struct_by_value(member.type, target, visited)) {
                return true;
            }
        }
        return false;
    }

    std::size_t TypeChecker::type_size_of(const AST::Type& type) {
        std::size_t size = 0;
        std::size_t align = 1;
        const StructDefinitionLookup lookup =
            [this](const AST::Type& candidate)
                -> const AST::StructDefinition* {
            return get_struct_definition(candidate.struct_name);
        };
        return type_layout_of(type, lookup, size, align) ? size : 0;
    }

    std::size_t TypeChecker::type_align_of(const AST::Type& type) {
        std::size_t size = 0;
        std::size_t align = 1;
        const StructDefinitionLookup lookup =
            [this](const AST::Type& candidate)
                -> const AST::StructDefinition* {
            return get_struct_definition(candidate.struct_name);
        };
        return type_layout_of(type, lookup, size, align) ? align : 1;
    }

    bool TypeChecker::type_layout_of_name(const std::string& name, std::size_t& size,
        std::size_t& align) {
        AST::Type named;
        const std::optional<AST::Type> builtin =
            AST::Type::from_builtin_name(name);
        if (builtin.has_value()) {
            named = *builtin;
        } else if (get_struct_definition(name) != nullptr) {
            named = AST::Type::make_struct(name);
        } else {
            const Symbol* symbol = sym_table_.lookup(name);
            if (symbol == nullptr || symbol->kind == SymbolKind::Function) {
                return false;
            }
            named = symbol->type;
        }
        size = type_size_of(named);
        align = type_align_of(named);
        return size > 0;
    }

    bool TypeChecker::is_complete_type(const AST::Type& type) {
        if (type.kind == TypeKind::Void) { return true; }
        if (type_has_unresolved_generic(type)) { return true; }
        if (type.kind == TypeKind::Int || type.kind == TypeKind::Lint ||
            type.kind == TypeKind::Uint || type.kind == TypeKind::Luint ||
            type.kind == TypeKind::Sint || type.kind == TypeKind::Suint ||
            type.kind == TypeKind::Float ||
            type.kind == TypeKind::Double || type.kind == TypeKind::Char ||
            type.kind == TypeKind::Uchar ||
            type.kind == TypeKind::Bool || type.kind == TypeKind::String ||
            type.kind == TypeKind::File ||
            type.kind == TypeKind::Reflect) {
            return true;
        }
        if (type.kind == TypeKind::Pointer) {
            return true;
        }
        if (type.kind == TypeKind::Array) {
            if (!type.array_size.has_value() || type.array_size.value() == 0) { return false; }
            if (type.element_type) { return is_complete_type(*type.element_type); }
            return false;
        }
        if (type.kind == TypeKind::Struct) {
            return get_struct_definition(type.struct_name) != nullptr;
        }
        if (type.kind == TypeKind::Function) {
            if (type.return_type && !is_complete_type(*type.return_type) && type.return_type->kind != TypeKind::Void) {
                return false;
            }
            for (const auto& p : type.parameter_types) {
                if (!is_complete_type(p) && p.kind != TypeKind::Void) {
                    return false;
                }
            }
            return true;
        }
        return false;
    }

    std::optional<size_t> TypeChecker::evaluate_const_expression(AST::Expression* expr) {
        if (auto* prim = dynamic_cast<AST::PrimaryExpression*>(expr)) {
            if (prim->kind == AST::PrimaryExpression::Kind::Literal &&
                prim->literal_token.type == TokenType::IntegerLiteral) {
                std::string_view lexeme = AST::Type::strip_integer_suffix(
                    prim->literal_token.lexeme);
                int base = 10;
                if (lexeme.size() > 2 && lexeme[0] == '0' &&
                    (lexeme[1] == 'x' || lexeme[1] == 'X')) {
                    base = 16;
                    lexeme = lexeme.substr(2);
                } else if (lexeme.size() > 1 && lexeme[0] == '0') {
                    base = 8;
                    lexeme = lexeme.substr(1);
                }
                size_t value = 0;
                auto [ptr, ec] = std::from_chars(lexeme.data(),
                    lexeme.data() + lexeme.size(), value, base);
                if (ec == std::errc()) { return value; }
            }
        }
        return std::nullopt;
    }

    bool TypeChecker::is_constant_integer_expression(AST::Expression* expr, size_t* out_value) {
        if (auto val = evaluate_const_expression(expr)) {
            if (out_value) { *out_value = *val; }
            return true;
        }
        return false;
    }

    std::optional<long long> TypeChecker::evaluate_const_integer_expression(
        AST::Expression* expr) {
        if (expr == nullptr) { return std::nullopt; }
        ConstantEvaluationContext ctx;
        ctx.type_layout = [this](const std::string& type_name, std::size_t& size,
            std::size_t& align) {
            return type_layout_of_name(type_name, size, align);
        };
        ctx.lookup_constant = [this](const std::string& name, long long& int_value,
            double& float_value, bool& is_float) {
            for (auto it = const_values_.rbegin(); it != const_values_.rend(); ++it) {
                auto found = it->find(name);
                if (found != it->end()) {
                    int_value = found->second.int_value;
                    float_value = found->second.float_value;
                    is_float = found->second.is_float;
                    return true;
                }
            }
            return false;
        };
        long long int_value = 0;
        double float_value = 0.0;
        bool is_float = false;
        if (!evaluate_constant_expression(expr, int_value, float_value, is_float, ctx)) {
            check_expression(expr);

            ConstexprValue value;
            if (!evaluate_constexpr_expression(expr, value)) {
                return std::nullopt;
            }

            if (value.type.kind == TypeKind::String ||
                !value.type.is_arithmetic()) {
                return std::nullopt;
            }

            is_float = value.type.is_floating();
            int_value = value.as_integer();
            float_value = value.as_floating();
        }
        if (is_float) {
            const auto truncated = static_cast<long long>(float_value);
            if (static_cast<double>(truncated) != float_value) { return std::nullopt; }
            int_value = truncated;
        }
        if (int_value < 0) { return std::nullopt; }
        return int_value;
    }

    std::optional<long long> TypeChecker::evaluate_signed_const_integer_expression(
        AST::Expression* expr) {
        if (expr == nullptr) { return std::nullopt; }
        ConstantEvaluationContext ctx;
        ctx.type_layout = [this](const std::string& type_name, std::size_t& size,
            std::size_t& align) {
            return type_layout_of_name(type_name, size, align);
        };
        ctx.lookup_constant = [this](const std::string& name, long long& int_value,
            double& float_value, bool& is_float) {
            for (auto it = const_values_.rbegin(); it != const_values_.rend(); ++it) {
                auto found = it->find(name);
                if (found != it->end()) {
                    int_value = found->second.int_value;
                    float_value = found->second.float_value;
                    is_float = found->second.is_float;
                    return true;
                }
            }
            return false;
        };
        long long int_value = 0;
        double float_value = 0.0;
        bool is_float = false;
        if (!evaluate_constant_expression(expr, int_value, float_value, is_float, ctx)) {
            return std::nullopt;
        }
        if (is_float) {
            const auto truncated = static_cast<long long>(float_value);
            if (static_cast<double>(truncated) != float_value) { return std::nullopt; }
            int_value = truncated;
        }
        return int_value;
    }

    void TypeChecker::record_const_value(const std::string& name, AST::Expression* initializer,
        const AST::Type& type) {
        if (!type.is_integer() && !type.is_floating()) { return; }
        ConstantEvaluationContext ctx;
        ctx.type_layout = [this](const std::string& type_name, std::size_t& size,
            std::size_t& align) {
            return type_layout_of_name(type_name, size, align);
        };
        ctx.lookup_constant = [this](const std::string& lookup, long long& int_value,
            double& float_value, bool& is_float) {
            for (auto it = const_values_.rbegin(); it != const_values_.rend(); ++it) {
                auto found = it->find(lookup);
                if (found != it->end()) {
                    int_value = found->second.int_value;
                    float_value = found->second.float_value;
                    is_float = found->second.is_float;
                    return true;
                }
            }
            return false;
        };
        long long int_value = 0;
        double float_value = 0.0;
        bool is_float = false;
        if (!evaluate_constant_expression(initializer, int_value, float_value, is_float, ctx)) {
            return;
        }
        ConstValue value;
        if (type.is_floating()) {
            value.is_float = true;
            value.float_value = is_float ? float_value : static_cast<double>(int_value);
            value.int_value = static_cast<long long>(value.float_value);
        } else {
            value.is_float = false;
            value.int_value = is_float ? static_cast<long long>(float_value) : int_value;
            value.float_value = static_cast<double>(value.int_value);
        }
        if (const_values_.empty()) {
            const_values_.emplace_back();
        }
        const_values_.back()[name] = value;
    }

    std::string TypeChecker::expression_display_name(const AST::Expression* expr) {
        using namespace AST;
        if (expr == nullptr) { return "<expression>"; }
        if (auto* prim = dynamic_cast<const PrimaryExpression*>(expr)) {
            switch (prim->kind) {
            case PrimaryExpression::Kind::Identifier:
                if (prim->is_layout_type) {
                    return prim->layout_type.to_source_string();
                }
                return prim->identifier;
            case PrimaryExpression::Kind::Parens:
                return expression_display_name(prim->paren_expr.get());
            default:
                return "<expression>";
            }
        }
        if (auto* post = dynamic_cast<const PostfixExpression*>(expr)) {
            switch (post->op) {
            case PostfixExpression::Operator::Subscript:
            case PostfixExpression::Operator::Increment:
            case PostfixExpression::Operator::Decrement:
                return expression_display_name(post->base.get());
            case PostfixExpression::Operator::Dot:
            case PostfixExpression::Operator::Arrow:
                if (!post->member_name.empty()) { return post->member_name; }
                return expression_display_name(post->base.get());
            default:
                return "<expression>";
            }
        }
        if (auto* un = dynamic_cast<const UnaryExpression*>(expr)) {
            if (un->op == UnaryExpression::Operator::Dereference ||
                un->op == UnaryExpression::Operator::Increment ||
                un->op == UnaryExpression::Operator::Decrement) {
                return expression_display_name(un->operand.get());
            }
        }
        return "<expression>";
    }

    bool TypeChecker::is_address_of_const_identifier(const AST::Expression* expr) {
        auto* unary = dynamic_cast<const AST::UnaryExpression*>(expr);
        if (unary == nullptr ||
            unary->op != AST::UnaryExpression::Operator::AddressOf) {
            return false;
        }
        auto* target = dynamic_cast<const AST::PrimaryExpression*>(unary->operand.get());
        if (target == nullptr ||
            target->kind != AST::PrimaryExpression::Kind::Identifier) {
            return false;
        }
        const Symbol* symbol = sym_table_.lookup(target->identifier);
        return symbol != nullptr && symbol->kind != SymbolKind::Function &&
            symbol->type.is_const;
    }

    bool TypeChecker::is_compile_time_constant_expression(AST::Expression* expr,
        bool allow_object_address) {
        using namespace AST;
        if (expr == nullptr) { return false; }

        if (reflection_properties_.find(expr) !=
                reflection_properties_.end() ||
            reflection_values_.find(expr) !=
                reflection_values_.end()) {
            return true;
        }

        if (dynamic_cast<ReflectExpression*>(expr) != nullptr) {
            return true;
        }

        std::function<bool(const Expression*)> is_object_path =
            [&](const Expression* expression) -> bool {
            if (auto* primary = dynamic_cast<const PrimaryExpression*>(expression)) {
                switch (primary->kind) {
                case PrimaryExpression::Kind::Identifier:
                case PrimaryExpression::Kind::QualifiedName:
                case PrimaryExpression::Kind::NamespaceQualified:
                    return true;
                case PrimaryExpression::Kind::Parens:
                    return is_object_path(primary->paren_expr.get());
                default:
                    return false;
                }
            }

            if (auto* postfix = dynamic_cast<const PostfixExpression*>(expression)) {
                switch (postfix->op) {
                case PostfixExpression::Operator::Subscript:
                case PostfixExpression::Operator::Dot:
                case PostfixExpression::Operator::Arrow:
                    return is_object_path(postfix->base.get());
                default:
                    return false;
                }
            }

            return false;
        };

        std::function<bool(const Expression*, std::string&)> address_text =
            [&](const Expression* expression, std::string& out) -> bool {
            if (auto* primary = dynamic_cast<const PrimaryExpression*>(expression)) {
                switch (primary->kind) {
                case PrimaryExpression::Kind::Identifier:
                    out = primary->identifier;
                    return true;
                case PrimaryExpression::Kind::QualifiedName:
                    if (primary->generic_ref) {
                        out = primary->generic_ref->to_string();
                        return true;
                    }
                    return false;
                case PrimaryExpression::Kind::NamespaceQualified:
                    out.clear();
                    for (const std::string& part : primary->qualified_path) {
                        if (!out.empty()) { out += "::"; }
                        out += part;
                    }
                    return !out.empty();
                case PrimaryExpression::Kind::Parens:
                    return address_text(primary->paren_expr.get(), out);
                default:
                    return false;
                }
            }

            if (auto* postfix = dynamic_cast<const PostfixExpression*>(expression)) {
                std::string base;
                if (!address_text(postfix->base.get(), base)) { return false; }

                if (postfix->op == PostfixExpression::Operator::Subscript) {
                    std::string index;
                    if (auto* primary = dynamic_cast<const PrimaryExpression*>(
                        postfix->subscript_expr.get())) {
                        if (primary->kind == PrimaryExpression::Kind::Literal) {
                            index = std::string(primary->literal_token.lexeme);
                        } else if (primary->kind ==
                            PrimaryExpression::Kind::Identifier) {
                            index = primary->identifier;
                        }
                    }
                    if (index.empty()) { return false; }
                    out = base + "[" + index + "]";
                    return true;
                }

                if (postfix->op == PostfixExpression::Operator::Dot ||
                    postfix->op == PostfixExpression::Operator::Arrow) {
                    if (postfix->member_name.empty()) { return false; }
                    out = base +
                        (postfix->op == PostfixExpression::Operator::Dot
                            ? "." : "->") +
                        postfix->member_name;
                    return true;
                }
            }

            return false;
        };

        if (auto* prim = dynamic_cast<PrimaryExpression*>(expr)) {
            if (prim->is_layout_type) {
                std::size_t size = 0;
                std::size_t align = 1;
                return can_query_layout_type(prim->layout_type) &&
                    type_layout(prim->layout_type, size, align);
            }

            switch (prim->kind) {
            case PrimaryExpression::Kind::Literal:
                return true;
            case PrimaryExpression::Kind::Parens:
                return is_compile_time_constant_expression(
                    prim->paren_expr.get(), allow_object_address);
            case PrimaryExpression::Kind::Identifier: {
                Symbol* sym = lookup_symbol(prim->identifier, false);
                const bool constexpr_parameter =
                    constexpr_owner_ != nullptr &&
                    sym != nullptr &&
                    sym->kind == SymbolKind::Parameter;
                const bool constexpr_local =
                    constexpr_owner_ != nullptr &&
                    sym != nullptr &&
                    sym->variable_node != nullptr &&
                    constexpr_local_declarations_.count(
                        sym->variable_node) != 0;
                return sym != nullptr &&
                    (sym->type.is_const ||
                        sym->type.kind == TypeKind::Reflect ||
                        constexpr_parameter ||
                        constexpr_local);
            }
            case PrimaryExpression::Kind::Null:
                return true;
            default:
                return false;
            }
        }

        if (auto* un = dynamic_cast<UnaryExpression*>(expr)) {
            switch (un->op) {
            case UnaryExpression::Operator::UnaryPlus:
            case UnaryExpression::Operator::UnaryMinus:
            case UnaryExpression::Operator::LogicalNot:
            case UnaryExpression::Operator::BitwiseNot:
                return is_compile_time_constant_expression(
                    un->operand.get(), allow_object_address);
            case UnaryExpression::Operator::AddressOf: {
                if (!allow_object_address ||
                    !is_object_path(un->operand.get())) {
                    return false;
                }

                ConstantEvaluationContext ctx;
                ctx.lookup_address = [&](const Expression* operand,
                    std::string& address, bool& is_function) {
                    if (!is_object_path(operand)) { return false; }
                    if (!address_text(operand, address)) { return false; }

                    if (auto* primary =
                        dynamic_cast<const PrimaryExpression*>(operand)) {
                        if (primary->kind ==
                            PrimaryExpression::Kind::Identifier) {
                            Symbol* symbol =
                                lookup_symbol(primary->identifier, false);
                            is_function = symbol != nullptr &&
                                symbol->kind == SymbolKind::Function;
                        }
                    }
                    return true;
                };

                ConstantFoldingResult result;
                return evaluate_constant_expression(un, result, ctx) &&
                    result.is_address;
            }
            default:
                return false;
            }
        }
        if (auto* e = dynamic_cast<AdditiveExpression*>(expr)) {
            return is_compile_time_constant_expression(
                    e->left.get(), allow_object_address) &&
                is_compile_time_constant_expression(
                    e->right.get(), allow_object_address);
        }

        if (auto* e = dynamic_cast<MultiplicativeExpression*>(expr)) {
            return is_compile_time_constant_expression(
                    e->left.get(), allow_object_address) &&
                is_compile_time_constant_expression(
                    e->right.get(), allow_object_address);
        }

        if (auto* e = dynamic_cast<PowerExpression*>(expr)) {
            return is_compile_time_constant_expression(
                    e->left.get(), allow_object_address) &&
                is_compile_time_constant_expression(
                    e->right.get(), allow_object_address);
        }

        if (auto* e = dynamic_cast<ComparisonExpression*>(expr)) {
            return is_compile_time_constant_expression(
                    e->left.get(), allow_object_address) &&
                is_compile_time_constant_expression(
                    e->right.get(), allow_object_address);
        }

        if (auto* e = dynamic_cast<BitwiseExpression*>(expr)) {
            return is_compile_time_constant_expression(
                    e->left.get(), allow_object_address) &&
                is_compile_time_constant_expression(
                    e->right.get(), allow_object_address);
        }

        if (auto* e = dynamic_cast<ShiftExpression*>(expr)) {
            return is_compile_time_constant_expression(
                    e->left.get(), allow_object_address) &&
                is_compile_time_constant_expression(
                    e->right.get(), allow_object_address);
        }

        if (auto* e = dynamic_cast<ConditionalExpression*>(expr)) {
            std::optional<long long> condition =
                evaluate_signed_const_integer_expression(e->condition.get());
            if (!condition.has_value()) { return false; }
            return is_compile_time_constant_expression(
                *condition != 0 ? e->then_expr.get() : e->else_expr.get(),
                allow_object_address);
        }

        if (auto* e = dynamic_cast<LogicalAndExpression*>(expr)) {
            return is_compile_time_constant_expression(
                    e->left.get(), allow_object_address) &&
                is_compile_time_constant_expression(
                    e->right.get(), allow_object_address);
        }

        if (auto* e = dynamic_cast<LogicalOrExpression*>(expr)) {
            return is_compile_time_constant_expression(
                    e->left.get(), allow_object_address) &&
                is_compile_time_constant_expression(
                    e->right.get(), allow_object_address);
        }

        if (auto* post = dynamic_cast<PostfixExpression*>(expr)) {
            switch (post->op) {
            case PostfixExpression::Operator::Cast:
                if (post->is_bitcopy) {
                    return false;
                }
                return is_compile_time_constant_expression(
                        post->base.get(), allow_object_address) &&
                    (post->cast_type.is_arithmetic() ||
                        post->cast_type.kind == TypeKind::String);
            case PostfixExpression::Operator::FunctionCall: {
                auto* callee = dynamic_cast<PrimaryExpression*>(post->base.get());
                if (callee == nullptr ||
                    callee->kind != PrimaryExpression::Kind::Identifier) {
                    auto* member =
                        dynamic_cast<PostfixExpression*>(
                            post->base.get());
                    if (member == nullptr ||
                        member->op !=
                            PostfixExpression::Operator::Dot ||
                        dynamic_cast<ReflectExpression*>(
                            member->base.get()) == nullptr) {
                        return false;
                    }
                    for (const auto& argument : post->arguments) {
                        if (!is_compile_time_constant_expression(
                            argument.get(), allow_object_address)) {
                            return false;
                        }
                    }
                    return true;
                }
                if (is_constexpr_call_expression(post)) { return true; }
                if (callee->identifier != "size" && callee->identifier != "align") {
                    return false;
                }
                if (post->arguments.size() != 1) {
                    return false;
                }

                if (auto* prim_arg = dynamic_cast<PrimaryExpression*>(
                    post->arguments[0].get())) {
                    if (prim_arg->kind == PrimaryExpression::Kind::Identifier) {
                        std::size_t size = 0;
                        std::size_t align = 0;

                        if (type_layout_of_name(prim_arg->identifier, size, align)) {
                            return true;
                        }
                    }
                }
                return is_compile_time_constant_expression(
                    post->arguments[0].get(), allow_object_address);
            }
            case PostfixExpression::Operator::Dot:
                return is_compile_time_constant_expression(
                    post->base.get(), allow_object_address);
            case PostfixExpression::Operator::Subscript:
                return is_compile_time_constant_expression(
                        post->base.get(), allow_object_address) &&
                    is_compile_time_constant_expression(
                        post->subscript_expr.get(),
                        allow_object_address);
            default:
                return false;
            }
        }

        return false;
    }

    bool TypeChecker::call_has_side_effect(const AST::PostfixExpression* call) {
        if (call == nullptr) { return false; }

        if (is_constexpr_call_expression(call)) {
            for (const auto& argument : call->arguments) {
                if (expression_has_side_effect(argument.get())) { return true; }
            }

            for (const Expression* argument : call->appended_defaults) {
                if (expression_has_side_effect(argument)) { return true; }
            }

            return false;
        }

        auto* callee = dynamic_cast<const PrimaryExpression*>(call->base.get());

        if (callee != nullptr &&
            callee->kind == PrimaryExpression::Kind::Identifier) {
            if (callee->identifier == "size" || callee->identifier == "align") {
                for (const auto& argument : call->arguments) {
                    if (expression_has_side_effect(argument.get())) { return true; }
                }

                return false;
            }

        }

        return true;
    }

    bool TypeChecker::expression_has_side_effect(const AST::Expression* expr) {
        using namespace AST;
        if (expr == nullptr) { return false; }

        if (dynamic_cast<const ReflectExpression*>(expr) != nullptr) {
            return false;
        }

        if (dynamic_cast<const AssignmentExpression*>(expr) != nullptr) {
            return true;
        }

        if (auto* primary = dynamic_cast<const PrimaryExpression*>(expr)) {
            switch (primary->kind) {
            case PrimaryExpression::Kind::Parens:
                return expression_has_side_effect(primary->paren_expr.get());
            case PrimaryExpression::Kind::Heap:
            case PrimaryExpression::Kind::Construct:
            case PrimaryExpression::Kind::PlacementConstruct:
            case PrimaryExpression::Kind::CopyMove:
                return true;
            case PrimaryExpression::Kind::Literal:
            case PrimaryExpression::Kind::Identifier:
            case PrimaryExpression::Kind::Null:
            case PrimaryExpression::Kind::QualifiedName:
            case PrimaryExpression::Kind::NamespaceQualified:
                return false;
            }
        }

        if (auto* unary = dynamic_cast<const UnaryExpression*>(expr)) {
            if (unary->op == UnaryExpression::Operator::Increment ||
                unary->op == UnaryExpression::Operator::Decrement) {
                return true;
            }

            return expression_has_side_effect(unary->operand.get());
        }

        if (auto* postfix = dynamic_cast<const PostfixExpression*>(expr)) {
            if (postfix->op == PostfixExpression::Operator::Increment ||
                postfix->op == PostfixExpression::Operator::Decrement) {
                return true;
            }

            if (postfix->op == PostfixExpression::Operator::FunctionCall &&
                call_has_side_effect(postfix)) {
                return true;
            }

            if (expression_has_side_effect(postfix->base.get()) ||
                expression_has_side_effect(postfix->subscript_expr.get())) {
                return true;
            }

            for (const auto& argument : postfix->arguments) {
                if (expression_has_side_effect(argument.get())) { return true; }
            }

            return false;
        }

        if (auto* binary = dynamic_cast<const AdditiveExpression*>(expr)) {
            return expression_has_side_effect(binary->left.get()) ||
                expression_has_side_effect(binary->right.get());
        }

        if (auto* binary = dynamic_cast<const MultiplicativeExpression*>(expr)) {
            return expression_has_side_effect(binary->left.get()) ||
                expression_has_side_effect(binary->right.get());
        }

        if (auto* binary = dynamic_cast<const PowerExpression*>(expr)) {
            return expression_has_side_effect(binary->left.get()) ||
                expression_has_side_effect(binary->right.get());
        }

        if (auto* binary = dynamic_cast<const ComparisonExpression*>(expr)) {
            return expression_has_side_effect(binary->left.get()) ||
                expression_has_side_effect(binary->right.get());
        }

        if (auto* binary = dynamic_cast<const BitwiseExpression*>(expr)) {
            return expression_has_side_effect(binary->left.get()) ||
                expression_has_side_effect(binary->right.get());
        }

        if (auto* binary = dynamic_cast<const ShiftExpression*>(expr)) {
            return expression_has_side_effect(binary->left.get()) ||
                expression_has_side_effect(binary->right.get());
        }

        if (auto* binary = dynamic_cast<const LogicalAndExpression*>(expr)) {
            return expression_has_side_effect(binary->left.get()) ||
                expression_has_side_effect(binary->right.get());
        }

        if (auto* binary = dynamic_cast<const LogicalOrExpression*>(expr)) {
            return expression_has_side_effect(binary->left.get()) ||
                expression_has_side_effect(binary->right.get());
        }

        if (auto* conditional = dynamic_cast<const ConditionalExpression*>(expr)) {
            return expression_has_side_effect(conditional->condition.get()) ||
                expression_has_side_effect(conditional->then_expr.get()) ||
                expression_has_side_effect(conditional->else_expr.get());
        }

        if (auto* property = dynamic_cast<const CompileTimePropertyExpression*>(expr)) {
            if (expression_has_side_effect(property->receiver.get())) { return true; }

            for (const auto& argument : property->arguments) {
                if (expression_has_side_effect(argument.get())) { return true; }
            }
        }

        return false;
    }

    bool TypeChecker::initializer_has_side_effect(const AST::Initializer* init) {
        using namespace AST;
        if (init == nullptr) { return false; }

        if (auto* expression = dynamic_cast<const ExpressionInitializer*>(init)) {
            return expression_has_side_effect(expression->expr.get());
        }

        if (auto* array = dynamic_cast<const ArrayInitializer*>(init)) {
            for (const auto& element : array->elements) {
                if (initializer_has_side_effect(element.get())) { return true; }
            }
        }

        return false;
    }

    bool TypeChecker::function_has_observable_side_effect(
        const AST::FunctionDefinition* function,
        const AST::StructDefinition* owner) {
        if (function == nullptr) { return false; }

        for (const auto& value : function->param_defaults) {
            if (expression_has_side_effect(value.get())) { return true; }
        }

        std::unordered_set<std::string> local_names;
        for (const std::string& name : function->param_names) {
            if (!name.empty()) { local_names.insert(name); }
        }

        std::unordered_set<std::string> member_names;
        if (owner != nullptr) {
            for (const StructDefinition::Member& value : owner->members) {
                member_names.insert(value.name);
            }
        }

        std::function<bool(const Statement*)> statement_has_observable_effect;
        std::function<bool(const Expression*)> expression_has_observable_effect;

        std::function<bool(const Expression*)> targets_current_object =
            [&](const Expression* expr) -> bool {
            if (expr == nullptr) { return false; }

            if (auto* primary = dynamic_cast<const PrimaryExpression*>(expr)) {
                if (primary->kind == PrimaryExpression::Kind::Parens) {
                    return targets_current_object(primary->paren_expr.get());
                }
                if (primary->kind != PrimaryExpression::Kind::Identifier) {
                    return false;
                }
                return primary->identifier == "this" ||
                    local_names.count(primary->identifier) != 0 ||
                    member_names.count(primary->identifier) != 0;
            }

            if (auto* postfix = dynamic_cast<const PostfixExpression*>(expr)) {
                switch (postfix->op) {
                case PostfixExpression::Operator::Dot:
                case PostfixExpression::Operator::Subscript:
                case PostfixExpression::Operator::Increment:
                case PostfixExpression::Operator::Decrement:
                    return targets_current_object(postfix->base.get());
                case PostfixExpression::Operator::Arrow:
                    return dynamic_cast<const PrimaryExpression*>(
                        postfix->base.get()) != nullptr &&
                        dynamic_cast<const PrimaryExpression*>(
                            postfix->base.get())->kind ==
                            PrimaryExpression::Kind::Identifier &&
                        dynamic_cast<const PrimaryExpression*>(
                            postfix->base.get())->identifier == "this";
                default:
                    return false;
                }
            }

            if (auto* unary = dynamic_cast<const UnaryExpression*>(expr)) {
                if (unary->op != UnaryExpression::Operator::Dereference) {
                    return false;
                }
                auto* primary = dynamic_cast<const PrimaryExpression*>(
                    unary->operand.get());
                return primary != nullptr &&
                    primary->kind == PrimaryExpression::Kind::Identifier &&
                    primary->identifier == "this";
            }

            return false;
        };

        expression_has_observable_effect = [&](const Expression* expr) -> bool {
            if (expr == nullptr) { return false; }

            if (auto* assignment = dynamic_cast<const AssignmentExpression*>(expr)) {
                return !targets_current_object(assignment->left.get()) ||
                    expression_has_observable_effect(assignment->right.get());
            }

            if (auto* primary = dynamic_cast<const PrimaryExpression*>(expr)) {
                switch (primary->kind) {
                case PrimaryExpression::Kind::Parens:
                    return expression_has_observable_effect(
                        primary->paren_expr.get());
                case PrimaryExpression::Kind::Heap:
                case PrimaryExpression::Kind::Construct:
                case PrimaryExpression::Kind::PlacementConstruct:
                case PrimaryExpression::Kind::CopyMove:
                    return true;
                case PrimaryExpression::Kind::Literal:
                case PrimaryExpression::Kind::Identifier:
                case PrimaryExpression::Kind::Null:
                case PrimaryExpression::Kind::QualifiedName:
                case PrimaryExpression::Kind::NamespaceQualified:
                    return false;
                default:
                    return false;
                }
            }

            if (auto* unary = dynamic_cast<const UnaryExpression*>(expr)) {
                if (unary->op == UnaryExpression::Operator::Increment ||
                    unary->op == UnaryExpression::Operator::Decrement) {
                    return !targets_current_object(unary->operand.get());
                }
                return expression_has_observable_effect(unary->operand.get());
            }

            if (auto* postfix = dynamic_cast<const PostfixExpression*>(expr)) {
                if (postfix->op == PostfixExpression::Operator::Increment ||
                    postfix->op == PostfixExpression::Operator::Decrement) {
                    return !targets_current_object(postfix->base.get());
                }

                if (postfix->op == PostfixExpression::Operator::FunctionCall &&
                    call_has_side_effect(postfix)) {
                    return true;
                }

                if (expression_has_observable_effect(postfix->base.get()) ||
                    expression_has_observable_effect(
                        postfix->subscript_expr.get())) {
                    return true;
                }

                for (const auto& argument : postfix->arguments) {
                    if (expression_has_observable_effect(argument.get())) {
                        return true;
                    }
                }
                return false;
            }

            if (auto* binary = dynamic_cast<const AdditiveExpression*>(expr)) {
                return expression_has_observable_effect(binary->left.get()) ||
                    expression_has_observable_effect(binary->right.get());
            }

            if (auto* binary =
                dynamic_cast<const MultiplicativeExpression*>(expr)) {
                return expression_has_observable_effect(binary->left.get()) ||
                    expression_has_observable_effect(binary->right.get());
            }

            if (auto* binary = dynamic_cast<const PowerExpression*>(expr)) {
                return expression_has_observable_effect(binary->left.get()) ||
                    expression_has_observable_effect(binary->right.get());
            }

            if (auto* binary = dynamic_cast<const ComparisonExpression*>(expr)) {
                return expression_has_observable_effect(binary->left.get()) ||
                    expression_has_observable_effect(binary->right.get());
            }

            if (auto* binary = dynamic_cast<const BitwiseExpression*>(expr)) {
                return expression_has_observable_effect(binary->left.get()) ||
                    expression_has_observable_effect(binary->right.get());
            }

            if (auto* binary = dynamic_cast<const ShiftExpression*>(expr)) {
                return expression_has_observable_effect(binary->left.get()) ||
                    expression_has_observable_effect(binary->right.get());
            }

            if (auto* binary = dynamic_cast<const LogicalAndExpression*>(expr)) {
                return expression_has_observable_effect(binary->left.get()) ||
                    expression_has_observable_effect(binary->right.get());
            }

            if (auto* binary = dynamic_cast<const LogicalOrExpression*>(expr)) {
                return expression_has_observable_effect(binary->left.get()) ||
                    expression_has_observable_effect(binary->right.get());
            }

            if (auto* conditional =
                dynamic_cast<const ConditionalExpression*>(expr)) {
                return expression_has_observable_effect(
                        conditional->condition.get()) ||
                    expression_has_observable_effect(
                        conditional->then_expr.get()) ||
                    expression_has_observable_effect(
                        conditional->else_expr.get());
            }

            if (auto* property =
                dynamic_cast<const CompileTimePropertyExpression*>(expr)) {
                if (expression_has_observable_effect(property->receiver.get())) {
                    return true;
                }

                for (const auto& argument : property->arguments) {
                    if (expression_has_observable_effect(argument.get())) {
                        return true;
                    }
                }
            }

            return false;
        };

        statement_has_observable_effect = [&](const Statement* stmt) -> bool {
            if (stmt == nullptr) { return false; }

            if (auto* block = dynamic_cast<const Block*>(stmt)) {
                for (const auto& child : block->statements) {
                    if (statement_has_observable_effect(child.get())) {
                        return true;
                    }
                }
                return false;
            }

            if (auto* declaration =
                dynamic_cast<const VariableDeclaration*>(stmt)) {
                bool result =
                    expression_has_observable_effect(
                        declaration->array_size_expr.get()) ||
                    initializer_has_side_effect(declaration->initializer.get());
                local_names.insert(declaration->name);
                return result;
            }

            if (auto* statement = dynamic_cast<const IfStatement*>(stmt)) {
                return expression_has_observable_effect(
                        statement->condition.get()) ||
                    statement_has_observable_effect(statement->then_block.get()) ||
                    statement_has_observable_effect(statement->else_block.get());
            }

            if (auto* statement = dynamic_cast<const ForStatement*>(stmt)) {
                return statement_has_observable_effect(statement->init.get()) ||
                    expression_has_observable_effect(
                        statement->condition.get()) ||
                    expression_has_observable_effect(statement->step.get()) ||
                    statement_has_observable_effect(statement->body.get());
            }

            if (auto* statement = dynamic_cast<const WhileStatement*>(stmt)) {
                return expression_has_observable_effect(
                        statement->condition.get()) ||
                    statement_has_observable_effect(statement->body.get());
            }

            if (auto* statement =
                dynamic_cast<const SwitchCaseStatement*>(stmt)) {
                if (expression_has_observable_effect(
                    statement->condition.get())) {
                    return true;
                }

                for (const SwitchCaseStatement::Clause& clause :
                    statement->clauses) {
                    if (expression_has_observable_effect(
                        clause.condition.get())) {
                        return true;
                    }

                    for (const std::unique_ptr<Statement>& child :
                        clause.statements) {
                        if (statement_has_observable_effect(child.get())) {
                            return true;
                        }
                    }
                }
                return false;
            }

            if (auto* statement = dynamic_cast<const ReturnStatement*>(stmt)) {
                return expression_has_observable_effect(statement->value.get());
            }

            if (auto* statement =
                dynamic_cast<const ExpressionStatement*>(stmt)) {
                return expression_has_observable_effect(statement->expr.get());
            }

            if (dynamic_cast<const DestructStatement*>(stmt) != nullptr ||
                dynamic_cast<const EmitStatement*>(stmt) != nullptr) {
                return true;
            }

            return false;
        };

        return statement_has_observable_effect(function->body.get());
    }

    bool TypeChecker::initializer_has_implicit_side_effect(
        const AST::VariableDeclaration* decl) {
        using namespace AST;
        if (decl == nullptr || decl->type.kind != TypeKind::Struct) {
            return false;
        }

        const StructDefinition* def =
            get_struct_definition(decl->type.struct_name);
        if (def == nullptr) {
            return false;
        }

        auto find_function = [&](const std::string& name)
            -> const FunctionDefinition* {
            if (name.empty()) { return nullptr; }

            for (const auto& top : program_->top_levels) {
                auto* function = dynamic_cast<const FunctionDefinition*>(
                    top.get());
                if (function != nullptr && function->name == name) {
                    return function;
                }
            }
            return nullptr;
        };

        if (decl->constructed_by_lowering) {
            for (AST::Expression* argument : decl->lowered_initializer_arguments) {
                if (expression_has_side_effect(argument)) { return true; }
            }

            if (const FunctionDefinition* function =
                find_function(decl->lowered_initializer_function)) {
                return function_has_observable_side_effect(function, def);
            }

            return false;
        }

        auto default_initialization_has_side_effect =
            [&](const Type& type, auto&& self) -> bool {
            if (type.kind == TypeKind::Array) {
                return type.element_type &&
                    self(*type.element_type, self);
            }
            if (type.kind != TypeKind::Struct) { return false; }
            const StructDefinition* nested =
                get_struct_definition(type.struct_name);
            if (nested == nullptr) {
                return false;
            }

            for (const std::string& name : nested->constructor_names) {
                const FunctionDefinition* constructor = find_function(name);
                if (constructor == nullptr) { continue; }

                std::size_t required = constructor->parameters.size();
                for (std::size_t i = constructor->param_defaults.size();
                    i > 0; --i) {
                    if (constructor->param_defaults[i - 1] != nullptr) {
                        required = i - 1;
                    } else {
                        break;
                    }
                }

                if (required == 1 &&
                    function_has_observable_side_effect(
                        constructor, nested)) {
                    return true;
                }
            }

            for (const StructDefinition::Member& member : nested->members) {
                if (member.initializer != nullptr &&
                    initializer_has_side_effect(member.initializer.get())) {
                    return true;
                }
                if (member.initializer == nullptr &&
                    self(member.type, self)) {
                    return true;
                }
            }
            return false;
        };

        auto copy_move_initialization_has_side_effect =
            [&](const Type& type, bool moving, auto&& self) -> bool {
            if (type.kind == TypeKind::Array) {
                return type.element_type &&
                    self(*type.element_type, moving, self);
            }
            if (type.kind != TypeKind::Struct) { return false; }

            const StructDefinition* nested =
                get_struct_definition(type.struct_name);
            if (nested == nullptr) { return false; }

            const std::string& special_name = moving
                ? nested->move_constructor_name
                : nested->copy_constructor_name;
            if (const FunctionDefinition* constructor =
                find_function(special_name)) {
                return function_has_observable_side_effect(
                    constructor, nested);
            }

            for (const StructDefinition::Member& member : nested->members) {
                if (self(member.type, moving, self)) { return true; }
            }
            return false;
        };

        if (auto* array = dynamic_cast<const ArrayInitializer*>(
            decl->initializer.get())) {
            if (!def->constructor_names.empty()) {
                if (const FunctionDefinition* constructor =
                    find_function(array->lowered_ctor)) {
                    return function_has_observable_side_effect(
                        constructor, def);
                }

                if (default_initialization_has_side_effect(
                    decl->type, default_initialization_has_side_effect)) {
                    return true;
                }
            }

            for (std::size_t i = array->elements.size();
                i < def->members.size(); ++i) {
                const StructDefinition::Member& member = def->members[i];
                if (member.initializer != nullptr &&
                    initializer_has_side_effect(member.initializer.get())) {
                    return true;
                }
                if (member.initializer == nullptr &&
                    default_initialization_has_side_effect(member.type,
                        default_initialization_has_side_effect)) {
                    return true;
                }
            }
            return false;
        }

        if (auto* expression = dynamic_cast<const ExpressionInitializer*>(
            decl->initializer.get())) {
            auto resolved_operator = resolved_operators_.find(
                expression->expr.get());
            if (resolved_operator != resolved_operators_.end() &&
                function_has_observable_side_effect(
                    resolved_operator->second,
                    resolved_operator->second->owning_struct)) {
                return true;
            }

            if (auto* call = dynamic_cast<const PostfixExpression*>(
                expression->expr.get())) {
                if (is_constexpr_call_expression(call)) { return false; }
            }

            auto type = expression_types_.find(expression->expr.get());
            if (type != expression_types_.end() &&
                type->second.kind == TypeKind::Struct &&
                type->second.struct_name == decl->type.struct_name) {
                const bool moving = is_move_source(expression->expr.get());
                const std::string& special_name = moving
                    ? def->move_constructor_name
                    : def->copy_constructor_name;
                if (const FunctionDefinition* constructor =
                    find_function(special_name)) {
                    return function_has_observable_side_effect(
                        constructor, def);
                }

                return copy_move_initialization_has_side_effect(
                    decl->type, moving, copy_move_initialization_has_side_effect);
            }
        }

        return false;
    }

    void TypeChecker::check_const_declaration(AST::VariableDeclaration* decl) {
        const std::string& name = decl->name;
        if (decl->initializer == nullptr) {
            if (decl->type.is_arithmetic()) {
                ConstValue value;
                value.is_float = decl->type.is_floating();
                if (const_values_.empty()) { const_values_.emplace_back(); }
                const_values_.back()[name] = value;
            }
            return;
        }

        if (initializer_has_side_effect(decl->initializer.get())) {
            report_error_template(decl->location,
                ErrorCode::ConstantInitializerSideEffect, { name });
            return;
        }

        if (auto* expr_init = dynamic_cast<AST::ExpressionInitializer*>(decl->initializer.get())) {
            record_const_value(name, expr_init->expr.get(), decl->type);
        }

        std::function<void(AST::Initializer*)> check_initializer =
            [&](AST::Initializer* init) {
                if (init == nullptr) { return; }
                if (auto* expr_init = dynamic_cast<AST::ExpressionInitializer*>(init)) {
                    if (expression_mentions_variadic_pack(expr_init->expr.get())) {
                        report_error_template(init->location,
                        ErrorCode::ParameterPackInConstantExpression, { name });
                        return;
                    }

                    if (!is_compile_time_constant_expression(
                        expr_init->expr.get(), true)) {
                        report_error_template(init->location,
                            ErrorCode::ConstCannotStoreVariable, { name });
                    }

                    return;
                }

                if (auto* arr_init = dynamic_cast<AST::ArrayInitializer*>(init)) {
                    for (auto& element : arr_init->elements) {
                        check_initializer(element.get());
                    }
                }
            };

        check_initializer(decl->initializer.get());
    }

    bool TypeChecker::type_layout(const AST::Type& type, std::size_t& size,
        std::size_t& align) const {
        const StructDefinitionLookup lookup =
            [this](const AST::Type& candidate)
                -> const AST::StructDefinition* {
            return get_struct_definition(candidate.struct_name);
        };
        return type_layout_of(type, lookup, size, align);
    }

    bool TypeChecker::can_query_layout_type(const AST::Type& type) const {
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
        case TypeKind::File:
        case TypeKind::Void:
            return true;
        case TypeKind::Pointer:
            return type.pointee_type && can_query_layout_type(*type.pointee_type);
        case TypeKind::Array:
            return type.array_size.has_value() && type.array_size.value() > 0 &&
                type.element_type && can_query_layout_type(*type.element_type);
        case TypeKind::Struct:
            return get_struct_definition(type.struct_name) != nullptr;
        case TypeKind::Reflect:
            return false;
        case TypeKind::Function:
            if (type.return_type && !can_query_layout_type(*type.return_type)) {
                return false;
            }
            for (const AST::Type& parameter : type.parameter_types) {
                if (!can_query_layout_type(parameter)) {
                    return false;
                }
            }
            return true;
        case TypeKind::Error:
            return false;
        }
        return false;
    }

    bool TypeChecker::type_is_copyable(const AST::Type& type) const {
        switch (type.kind) {
        case TypeKind::Array:
            return type.element_type ? type_is_copyable(*type.element_type) : true;
        case TypeKind::Struct: {
            AST::StructDefinition* def =
                get_struct_definition(type.struct_name);
            if (def == nullptr) { return true; }
            if (def->no_copy) { return false; }

            for (const auto& member : def->members) {
                if (!type_is_copyable(member.type)) { return false; }
            }

            return true;
        }
        default:
            return true;
        }
    }

    bool TypeChecker::type_is_movable(const AST::Type& type) const {
        switch (type.kind) {
        case TypeKind::Array:
            return type.element_type ? type_is_movable(*type.element_type) : true;
        case TypeKind::Struct: {
            AST::StructDefinition* def =
                get_struct_definition(type.struct_name);
            if (def == nullptr) { return true; }
            if (def->no_move) { return false; }

            for (const auto& member : def->members) {
                if (!type_is_movable(member.type)) { return false; }
            }

            return true;
        }
        default:
            return true;
        }
    }

    bool TypeChecker::type_is_copy_constructible(const AST::Type& type) const {
        switch (type.kind) {
        case TypeKind::Array:
            return type.element_type
                ? type_is_copy_constructible(*type.element_type) : true;
        case TypeKind::Struct: {
            AST::StructDefinition* def = get_struct_definition(type.struct_name);
            if (def == nullptr) { return true; }
            if (def->no_copy || def->no_copy_ctor) { return false; }

            for (const auto& special : def->special_members) {
                if (special != nullptr &&
                    special->kind == SpecialMemberFunction::Kind::CopyConstructor) {
                    return true;
                }
            }

            for (const auto& member : def->members) {
                if (!type_is_copy_constructible(member.type)) { return false; }
            }

            return true;
        }
        default:
            return true;
        }
    }

    bool TypeChecker::type_is_move_constructible(const AST::Type& type) const {
        switch (type.kind) {
        case TypeKind::Array:
            return type.element_type
                ? type_is_move_constructible(*type.element_type) : true;
        case TypeKind::Struct: {
            AST::StructDefinition* def = get_struct_definition(type.struct_name);
            if (def == nullptr) { return true; }
            if (def->no_move || def->no_move_ctor) { return false; }

            for (const auto& special : def->special_members) {
                if (special != nullptr &&
                    special->kind == SpecialMemberFunction::Kind::MoveConstructor) {
                    return true;
                }
            }

            for (const auto& member : def->members) {
                if (!type_is_move_constructible(member.type)) { return false; }
            }

            return true;
        }
        default:
            return true;
        }
    }

    bool TypeChecker::type_is_copy_assignable(const AST::Type& type) const {
        switch (type.kind) {
        case TypeKind::Array:
            return type.element_type
                ? type_is_copy_assignable(*type.element_type) : true;
        case TypeKind::Struct: {
            AST::StructDefinition* def = get_struct_definition(type.struct_name);
            if (def == nullptr) { return true; }
            if (def->no_copy || def->no_copy_assign) { return false; }

            for (const auto& special : def->special_members) {
                if (special != nullptr &&
                    special->kind == SpecialMemberFunction::Kind::CopyAssignment) {
                    return true;
                }
            }

            for (const auto& member : def->members) {
                if (!type_is_copy_assignable(member.type)) { return false; }
            }

            return true;
        }
        default:
            return true;
        }
    }

    bool TypeChecker::type_is_move_assignable(const AST::Type& type) const {
        switch (type.kind) {
        case TypeKind::Array:
            return type.element_type
                ? type_is_move_assignable(*type.element_type) : true;
        case TypeKind::Struct: {
            AST::StructDefinition* def = get_struct_definition(type.struct_name);
            if (def == nullptr) { return true; }
            if (def->no_move || def->no_move_assign) { return false; }

            for (const auto& special : def->special_members) {
                if (special != nullptr &&
                    special->kind == SpecialMemberFunction::Kind::MoveAssignment) {
                    return true;
                }
            }

            for (const auto& member : def->members) {
                if (!type_is_move_assignable(member.type)) { return false; }
            }

            return true;
        }
        default:
            return true;
        }
    }

    ErrorCode TypeChecker::copy_violation_code(const AST::Type& type,
        bool assignment) const {
        AST::StructDefinition* def = type.kind == TypeKind::Struct
            ? get_struct_definition(type.struct_name) : nullptr;
        if (def != nullptr && !def->no_copy) {
            if (assignment && def->no_copy_assign) {
                return ErrorCode::NoCopyAssignmentViolation;
            }
            if (!assignment && def->no_copy_ctor) {
                return ErrorCode::NoCopyConstructorViolation;
            }
        }
        return ErrorCode::NoCopyViolation;
    }

    ErrorCode TypeChecker::move_violation_code(const AST::Type& type,
        bool assignment) const {
        AST::StructDefinition* def = type.kind == TypeKind::Struct
            ? get_struct_definition(type.struct_name) : nullptr;
        if (def != nullptr && !def->no_move) {
            if (assignment && def->no_move_assign) {
                return ErrorCode::NoMoveAssignmentViolation;
            }
            if (!assignment && def->no_move_ctor) {
                return ErrorCode::NoMoveConstructorViolation;
            }
        }
        return ErrorCode::NoMoveViolation;
    }

    bool TypeChecker::is_move_source(const AST::Expression* expr) {
        return lifecycle_transfer::is_move_source(expr);
    }

}
