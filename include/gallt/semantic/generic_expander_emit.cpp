#include "generic_expander.hpp"
#include "generic_expander_detail.hpp"
#include "reflection.hpp"
#include "type_checker_detail.hpp"
#include "../parser/ast_visitor.hpp"
#include "constant_folding.hpp"
#include "../lexer/lexer.hpp"
#include "../parser/parser.hpp"
#include <algorithm>
#include <cstdlib>
#include <cstdio>
#include <functional>
#include <map>
#include <set>

using namespace gallt::AST;

namespace gallt {
    using namespace generic_expander_detail;

    bool GenericExpander::emit_constant_value_text(SourceLocation loc,
        const ConstantValue& value, std::string& out) {
        if (value.is_null) {
            out += "null";
            return true;
        }

        if (value.is_symbol) {
            out += "&";
            out += value.symbol;
            if (value.symbol_is_element) {
                out += "[0]";
            }
            return true;
        }

        if (value.is_string) {
            out += value.string_value;
            return true;
        }

        if (value.is_aggregate()) {
            std::unique_ptr<Expression> expression =
                make_constant_expression(loc, value);
            auto* primary = dynamic_cast<PrimaryExpression*>(expression.get());

            if (primary == nullptr ||
                primary->kind != PrimaryExpression::Kind::Identifier) {
                return false;
            }

            out += primary->identifier;
            return true;
        }

        if (value.is_float) {
            out += AST::Type::format_source_double(value.float_value);
            if (value.type.kind == TypeKind::Float) {
                out += "f";
            }
            return true;
        }

        switch (value.type.kind) {
        case TypeKind::Bool:
            out += value.int_value != 0 ? "true" : "false";
            return true;
        case TypeKind::Char: {
            char buffer[8];
            std::snprintf(buffer, sizeof(buffer), "'\\x%02x'",
                static_cast<unsigned>(
                    static_cast<unsigned char>(value.int_value)));
            out += buffer;
            return true;
        }
        case TypeKind::Uchar:
            out += "cast<uchar>(";
            out += std::to_string(
                static_cast<unsigned>(
                    static_cast<unsigned char>(value.int_value)));
            out += ")";
            return true;
        case TypeKind::Uint:
            out += std::to_string(
                static_cast<unsigned int>(value.int_value));
            out += "u";
            return true;
        case TypeKind::Lint:
            out += std::to_string(value.int_value);
            out += "l";
            return true;
        case TypeKind::Sint:
            out += std::to_string(static_cast<short>(value.int_value));
            out += "s";
            return true;
        case TypeKind::Luint:
            out += std::to_string(
                static_cast<unsigned long long>(value.int_value));
            out += "lu";
            return true;
        case TypeKind::Suint:
            out += std::to_string(
                static_cast<unsigned short>(value.int_value));
            out += "su";
            return true;
        case TypeKind::Int:
            out += std::to_string(value.int_value);
            return true;
        default:
            return false;
        }
    }

    bool GenericExpander::emit_constant_expression_text(const Expression* expr,
        const Substitution& sub, std::string& out) {
        if (expr == nullptr) { return false; }

        ConstexprValue interpreted;
        if (evaluate_constexpr_with_substitution(expr, sub, interpreted)) {
            ConstantValue value = constant_from_constexpr(interpreted);
            if (emit_constant_value_text(expr->location, value, out)) {
                return true;
            }
        }

        ConstantValue resolved;
        if (!evaluate_constant_with_members(expr, sub, resolved)) {
            return false;
        }

        if (resolved.type.kind == TypeKind::Void) {
            resolved.type = AST::Type::make_int();
        }
        return emit_constant_value_text(expr->location, resolved, out);
    }

    bool GenericExpander::resolve_constant_subvalue(const Expression* expr,
        const Substitution& sub, ConstantValue& out) {
        if (expr == nullptr) { return false; }

        if (auto* primary = dynamic_cast<const PrimaryExpression*>(expr)) {
            if (primary->kind == PrimaryExpression::Kind::Parens) {
                return resolve_constant_subvalue(
                    primary->paren_expr.get(), sub, out);
            }

            if (primary->kind != PrimaryExpression::Kind::Identifier) {
                return false;
            }

            auto found = sub.constants.find(primary->identifier);
            if (found == sub.constants.end()) { return false; }
            out = found->second;
            return true;
        }

        auto* postfix = dynamic_cast<const PostfixExpression*>(expr);
        if (postfix == nullptr) { return false; }

        ConstantValue base;
        if (!resolve_constant_subvalue(postfix->base.get(), sub, base)) {
            return false;
        }

        if (postfix->op == PostfixExpression::Operator::Subscript) {
            ConstantValue index;
            if (!evaluate_constant_with_members(
                postfix->subscript_expr.get(), sub, index) ||
                index.is_float || index.is_string ||
                index.int_value < 0) {
                return false;
            }

            const std::size_t position =
                static_cast<std::size_t>(index.int_value);

            if (base.is_string) {
                if (position >= base.string_value.size()) { return false; }
                out = ConstantValue{};
                out.int_value = static_cast<unsigned char>(
                    base.string_value[position]);
                out.type = AST::Type::make_char();
                return true;
            }

            if (base.type.kind != TypeKind::Array ||
                position >= base.elements.size()) {
                return false;
            }

            out = base.elements[position];
            return true;
        }

        if (postfix->op != PostfixExpression::Operator::Dot ||
            !base.type.is_struct_or_union()) {
            return false;
        }

        const StructDefinition* definition = nullptr;
        auto instantiated = instantiated_structs_.find(base.type.struct_name);
        if (instantiated != instantiated_structs_.end()) {
            definition = instantiated->second;
        } else {
            auto declared = struct_defs_.find(base.type.struct_name);
            if (declared != struct_defs_.end()) {
                definition = declared->second;
            }
        }

        if (definition == nullptr) { return false; }

        for (std::size_t i = 0; i < definition->members.size(); ++i) {
            if (definition->members[i].name != postfix->member_name) {
                continue;
            }
            const std::size_t element =
                base.type.kind == TypeKind::Union ? 0 : i;
            if (element >= base.elements.size()) { return false; }
            out = base.elements[element];
            return true;
        }

        return false;
    }

    bool GenericExpander::emit_pack_element_text(
        const PostfixExpression* expr, const Substitution& sub,
        std::string& out) {
        if (expr == nullptr) { return false; }

        const Expression* index_expr = nullptr;
        std::string pack_name;
        bool is_first_last = false;
        bool is_last = false;

        if (expr->op == PostfixExpression::Operator::Dot &&
            (expr->member_name == "first" || expr->member_name == "last")) {
            if (!pack_identifier_name(expr->base.get(), pack_name)) {
                return false;
            }
            is_first_last = true;
            is_last = expr->member_name == "last";
        } else if (expr->op == PostfixExpression::Operator::Subscript) {
            if (!pack_identifier_name(expr->base.get(), pack_name)) {
                return false;
            }
            index_expr = expr->subscript_expr.get();
        } else if (expr->op == PostfixExpression::Operator::FunctionCall) {
            auto* member =
                dynamic_cast<const PostfixExpression*>(expr->base.get());
            if (member == nullptr ||
                member->op != PostfixExpression::Operator::Dot ||
                member->member_name != "get" ||
                expr->arguments.size() != 1 ||
                !pack_identifier_name(member->base.get(), pack_name)) {
                return false;
            }
            index_expr = expr->arguments[0].get();
        } else {
            return false;
        }

        auto pack = sub.const_packs.find(pack_name);
        if (pack == sub.const_packs.end()) { return false; }

        AST::Type element_type;
        auto declared = sub.const_pack_element.find(pack_name);
        if (declared != sub.const_pack_element.end()) {
            element_type = declared->second;
        }

        if (is_first_last) {
            if (pack->second.empty()) {
                return emit_constant_value_text(expr->location,
                    pack_element_zero(element_type), out);
            }

            const std::size_t index =
                is_last ? pack->second.size() - 1 : 0;
            return emit_constant_value_text(
                expr->location, pack->second[index], out);
        }

        ConstantValue index;
        if (!evaluate_constant_with_members(index_expr, sub, index)) {
            report(index_expr->location, ErrorCode::PackSubscriptNotInteger,
                std::vector<std::string>{
                    AST::expression_text(index_expr) });
            return false;
        }

        if (index.is_float) {
            report(index_expr->location, ErrorCode::PackSubscriptNotInteger,
                std::vector<std::string>{
                    AST::expression_text(index_expr) });
            return false;
        }

        if (index.int_value < 0 ||
            static_cast<std::size_t>(index.int_value) >=
                pack->second.size()) {
            return emit_constant_value_text(expr->location,
                pack_element_zero(element_type), out);
        }

        return emit_constant_value_text(expr->location,
            pack->second[static_cast<std::size_t>(index.int_value)], out);
    }

    bool GenericExpander::eval_emit_piece(const Expression* expr, const Substitution& sub,
        std::string& out) {
        if (expr == nullptr) { return false; }
        if (auto* e = dynamic_cast<const AdditiveExpression*>(expr)) {
            if (e->op != AdditiveExpression::Operator::Plus) {
                return false;
            }

            if (emit_constant_expression_text(expr, sub, out)) {
                return true;
            }

            std::string left_string;
            std::string right_string;
            const bool left_is_string =
                constexpr_string_value(e->left.get(), sub, left_string);
            const bool right_is_string =
                constexpr_string_value(e->right.get(), sub, right_string);

            if (!left_is_string && !right_is_string) {
                return false;
            }

            std::string left;
            std::string right;
            if (!eval_emit_piece(e->left.get(), sub, left) ||
                !eval_emit_piece(e->right.get(), sub, right)) {
                return false;
            }

            out += left;
            out += right;
            return true;
        }
        if (auto* e = dynamic_cast<const PrimaryExpression*>(expr)) {
            if (e->kind == PrimaryExpression::Kind::Literal) {
                switch (e->literal_token.type) {
                case TokenType::StringLiteral: {
                    std::string decoded;
                    literal::decode_escaped_bytes(
                        e->literal_token.lexeme, '"', false, decoded);
                    out += decoded;
                    return true;
                }
                case TokenType::IntegerLiteral:
                case TokenType::FloatLiteral:
                case TokenType::CharLiteral:
                case TokenType::BoolLiteral:
                    out += std::string(e->literal_token.lexeme);
                    return true;
                default:
                    return false;
                }
            }
            if (e->kind == PrimaryExpression::Kind::Identifier) {
                auto constant = sub.constants.find(e->identifier);
                if (constant != sub.constants.end()) {
                    return emit_constant_value_text(
                        expr->location, constant->second, out);
                }

                if (e->identifier.rfind("__sgc_nttp_", 0) == 0 &&
                    variable_defs_.find(e->identifier) !=
                        variable_defs_.end()) {
                    out += e->identifier;
                    return true;
                }
            }

            return emit_constant_expression_text(expr, sub, out);
        }
        if (auto* e = dynamic_cast<const PostfixExpression*>(expr)) {
            if (e->op == PostfixExpression::Operator::PackExpand) {
                auto* prim = dynamic_cast<const PrimaryExpression*>(
                    e->base.get());

                if (prim == nullptr ||
                    prim->kind != PrimaryExpression::Kind::Identifier) {
                    return false;
                }

                auto pack = sub.const_packs.find(prim->identifier);
                if (pack == sub.const_packs.end()) { return false; }

                for (std::size_t i = 0; i < pack->second.size(); ++i) {
                    if (i != 0) { out += ", "; }
                    if (!emit_constant_value_text(
                        expr->location, pack->second[i], out)) {
                        return false;
                    }
                }

                return true;
            }

            if (emit_pack_element_text(e, sub, out)) {
                return true;
            }

            ReflectionEvaluation reflection;
            if (evaluate_reflection_state(e, sub, reflection)) {
                if (reflection.error !=
                    ReflectionPropertyError::None) {
                    return false;
                }
                if (reflection.has_value) {
                    if (reflection.value.type.kind ==
                        TypeKind::String) {
                        out += reflection.value.string_value;
                    } else {
                        out += std::to_string(
                            reflection.value.integer_value);
                    }
                    return true;
                }
                if (reflection.state == ReflectionStateKind::Type) {
                    out += reflection.type.to_reflection_string();
                    return true;
                }
            }

            ConstantValue subvalue;
            if (resolve_constant_subvalue(expr, sub, subvalue) &&
                emit_constant_value_text(expr->location, subvalue, out)) {
                return true;
            }

            if (e->op == PostfixExpression::Operator::FunctionCall) {
                if (eval_constexpr_call(e, sub, out)) {
                    return true;
                }

                if (emit_constant_expression_text(expr, sub, out)) {
                    return true;
                }

                auto* callee =
                    dynamic_cast<const PrimaryExpression*>(e->base.get());

                if (callee == nullptr ||
                    callee->kind != PrimaryExpression::Kind::Identifier) {
                    return false;
                }

                auto symbol = sub.constants.find(callee->identifier);
                if (symbol == sub.constants.end() ||
                    !symbol->second.is_symbol ||
                    !symbol->second.symbol_is_function) {
                    return false;
                }

                std::string target;
                if (!emit_constant_value_text(
                    e->location, symbol->second, target)) {
                    return false;
                }

                out += "(";
                out += target;
                out += ")(";

                for (std::size_t i = 0; i < e->arguments.size(); ++i) {
                    if (i != 0) { out += ", "; }
                    std::string argument = AST::expression_text(
                        e->arguments[i].get());
                    if (argument == "<expression>") {
                        argument.clear();
                        if (!eval_emit_piece(
                            e->arguments[i].get(), sub, argument)) {
                            return false;
                        }
                    }
                    out += argument;
                }

                out += ")";
                return true;
            }

            if (e->op != PostfixExpression::Operator::Dot) {
                return emit_constant_expression_text(expr, sub, out);
            }

            if (e->member_name.rfind("is_", 0) == 0 ||
                e->member_name.rfind("has_", 0) == 0) {
                bool value = false;
                const std::size_t errors_before = diag_.error_count();

                if (eval_bool_property(e->base.get(), e->member_name, {}, sub, value)) {
                    out += value ? "true" : "false";
                    return true;
                }

                if (diag_.error_count() == errors_before &&
                    !is_bool_property_name(e->member_name)) {
                    report(e->location,
                        ErrorCode::UnknownCompileTimeProperty,
                        std::vector<std::string>{ e->member_name });
                } else if (diag_.error_count() == errors_before) {
                    report(e->location,
                        ErrorCode::CompileTimePropertyNotApplicable,
                        std::vector<std::string>{
                            e->member_name,
                            AST::expression_text(e->base.get()) });
                }
                return false;
            }
            if (e->member_name == "typename") {
                if (auto* access = dynamic_cast<const PostfixExpression*>(
                        e->base.get())) {
                    std::string projected;
                    if (pack_type_projection(access, sub, projected)) {
                        out += projected;
                        return true;
                    }
                }
            }
            auto* prim = dynamic_cast<const PrimaryExpression*>(e->base.get());
            if (prim == nullptr || prim->kind != PrimaryExpression::Kind::Identifier) {
                return false;
            }
            const std::string& parameter = prim->identifier;
            if (is_pack_name(sub, parameter)) {
                auto type_pack = sub.type_packs.find(parameter);
                auto const_pack = sub.const_packs.find(parameter);
                if (e->member_name == "typename") {
                    if (type_pack != sub.type_packs.end()) {
                        for (std::size_t i = 0; i < type_pack->second.size(); ++i) {
                            if (i != 0) { out += ", "; }
                            out += type_pack->second[i].
                                to_reflection_string();
                        }
                    } else if (const_pack != sub.const_packs.end()) {
                        auto element = sub.const_pack_element.find(parameter);
                        if (element != sub.const_pack_element.end()) {
                            out += element->second.to_source_string();
                        }
                    }
                    return true;
                }
                const std::size_t length = type_pack != sub.type_packs.end()
                    ? type_pack->second.size() : const_pack->second.size();
                if (e->member_name == "length") {
                    out += std::to_string(length);
                    return true;
                }

                if (e->member_name == "empty") {
                    out += length == 0 ? "true" : "false";
                    return true;
                }

                return false;
            }
            bool is_type_param = (sub.types.find(parameter) != sub.types.end());
            bool is_constant_param =
                (sub.constant_types.find(parameter) != sub.constant_types.end());

            if (!is_type_param && !is_constant_param) { return false; }

            if (e->member_name == "typename") {
                if (!is_type_param) {
                    report(e->location, ErrorCode::CompileTimePropertyNotApplicable, std::vector<std::string>{ e->member_name, parameter });
                    return false;
                }

                out +=
                    sub.types.at(parameter).to_reflection_string();
                return true;
            }

            if (e->member_name == "size" || e->member_name == "align") {
                long long value = 0;

                if (!eval_size_align_property(parameter, e->member_name, sub, value)) {
                    report(e->location, ErrorCode::CompileTimePropertyNotApplicable, std::vector<std::string>{ e->member_name, parameter });
                    return false;
                }

                out += std::to_string(value);
                return true;
            }

            return false;
        }
        if (auto* e = dynamic_cast<const CompileTimePropertyExpression*>(expr)) {
            std::vector<const Expression*> args;

            for (const auto& arg : e->arguments) { args.push_back(arg.get()); }

            bool value = false;
            const std::size_t errors_before = diag_.error_count();

            if (!eval_bool_property(e->receiver.get(), e->property, args, sub, value)) {
                if (diag_.error_count() == errors_before &&
                    !is_bool_property_name(e->property)) {
                    report(e->location,
                        ErrorCode::UnknownCompileTimeProperty,
                        std::vector<std::string>{ e->property });
                } else if (diag_.error_count() == errors_before) {
                    auto* receiver = dynamic_cast<const PrimaryExpression*>(
                        e->receiver.get());
                    report(e->location,
                        ErrorCode::CompileTimePropertyNotApplicable,
                        std::vector<std::string>{ e->property,
                            receiver != nullptr
                                ? receiver->identifier
                                : std::string("<expr>") });
                }
                return false;
            }

            out += value ? "true" : "false";
            return true;
        }
        return emit_constant_expression_text(expr, sub, out);
    }

    bool GenericExpander::emit_text_is_complete(const std::string& text) const {
        std::vector<LineSplice> splices;
        const std::string buffer = splice_line_continuations(text, splices);

        if (text_contains_compile_time_statement(buffer)) {
            return false;
        }

        std::string name = "<emit-probe>";
        DiagnosticEngine probe_diag;
        Lexer lexer(buffer, name, probe_diag,
            splices.empty() ? nullptr : &splices);
        Parser parser(lexer, probe_diag, true);
        auto program = parser.parse();
        return program != nullptr && !probe_diag.has_errors();
    }

    bool GenericExpander::flush_emit_string(const std::string& text, SourceLocation loc,
        const Substitution& sub,
        std::vector<AST::TopLevel*>& member_ptrs,
        std::vector<std::unique_ptr<AST::TopLevel>>& owner) {
        if (text.empty()) { return true; }

        std::vector<LineSplice> splices;
        emit_source_pool_.push_back(splice_line_continuations(text, splices));
        std::string& buffer = emit_source_pool_.back();

        if (text_contains_compile_time_statement(buffer)) {
            report(loc, ErrorCode::CompileTimeConditionOutsideGenericBlock,
                std::vector<std::string>());
            return false;
        }

        std::string name = "<emit>";
        std::string_view source_view(buffer);
        std::string_view name_view(name);
        DiagnosticEngine emit_diag;
        Lexer lexer(source_view, name_view, emit_diag,
            splices.empty() ? nullptr : &splices);
        Parser parser(lexer, emit_diag, true);
        std::unordered_set<std::string> non_type_names;
        std::unordered_set<std::string> type_names;

        for (const auto& type : sub.types) {
            type_names.insert(type.first);
        }

        for (const auto& pack : sub.type_packs) {
            type_names.insert(pack.first);
        }

        for (const auto& constant : sub.constants) {
            non_type_names.insert(constant.first);
        }

        for (const auto& pack : sub.const_packs) {
            non_type_names.insert(pack.first);
        }

        parser.seed_generic_type_names(type_names);
        parser.seed_generic_non_type_names(non_type_names);
        auto program = parser.parse();

        if (program == nullptr || emit_diag.has_errors()) {
            report(loc, ErrorCode::EmitBlockNotExpandable, std::vector<std::string>());
            return false;
        }

        std::vector<std::unique_ptr<TopLevel>> pending;
        auto flush_pending = [&]() -> bool {
            return adopt_emit_top_levels(pending, sub, member_ptrs, owner);
        };

        for (auto& top : program->top_levels) {
            if (!validate_emit_generated_node(top.get())) {
                return false;
            }

            if (auto* wrapped = dynamic_cast<TopLevelStatement*>(top.get())) {
                if (!flush_pending()) { return false; }

                std::vector<std::unique_ptr<Statement>> items;
                items.push_back(std::move(wrapped->statement));
                emit_parse_transients_.push_back(std::move(top));

                std::string nested_text;
                SourceLocation nested_loc = loc;

                if (!process_compile_time_items(items, sub, nested_text,
                    nested_loc, member_ptrs, owner, true)) {
                    return false;
                }

                if (!flush_emit_string(nested_text, nested_loc, sub,
                    member_ptrs, owner)) {
                    return false;
                }
                emit_statement_transients_.push_back(std::move(items));
                continue;
            }

            if (auto* generic =
                    dynamic_cast<GenericDefinition*>(top.get())) {
                if (!flush_pending()) { return false; }
                top.release();
                std::unique_ptr<GenericDefinition> owned(generic);
                if (!register_generated_generic_definition_in_context(
                    std::move(owned), sub, loc)) {
                    return false;
                }
                continue;
            }

            if (auto* instantiation =
                    dynamic_cast<InstantiationStatement*>(top.get())) {
                if (!flush_pending()) { return false; }
                ensure_instantiation(instantiation->reference,
                    instantiation->reference.member.empty());
                drain_deferred_instantiations();
                continue;
            }

            pending.push_back(std::move(top));
        }

        return flush_pending();
    }

    std::string GenericExpander::generated_namespace_context(
        const Substitution& sub) const {
        std::string internal_name = sub.instance.generic_name;
        if (sub.instantiated_definition != nullptr &&
            !sub.instantiated_definition->name.empty()) {
            internal_name = sub.instantiated_definition->name;
        }
        return namespaces_.namespace_context_for_generic(internal_name);
    }

    bool GenericExpander::register_generated_generic_definition_in_context(
        std::unique_ptr<GenericDefinition> definition,
        const Substitution& sub, SourceLocation loc) {
        if (definition == nullptr) { return true; }
        const std::string namespace_context =
            generated_namespace_context(sub);
        if (!namespace_context.empty()) {
            std::vector<std::unique_ptr<TopLevel>> lowered;
            lowered.push_back(std::move(definition));
            if (!namespaces_.lower_new_top_levels(
                lowered, namespace_context, true)) {
                return false;
            }
            if (lowered.size() != 1) {
                report(loc, ErrorCode::EmitBlockNotExpandable,
                    std::vector<std::string>());
                return false;
            }
            auto* lowered_generic =
                dynamic_cast<GenericDefinition*>(lowered.front().get());
            if (lowered_generic == nullptr) {
                report(loc, ErrorCode::EmitBlockNotExpandable,
                    std::vector<std::string>());
                return false;
            }
            lowered.front().release();
            definition.reset(lowered_generic);
        }
        return register_generated_generic_definition(std::move(definition));
    }

    bool GenericExpander::adopt_emit_top_levels(
        std::vector<std::unique_ptr<TopLevel>>& nodes, const Substitution& sub,
        std::vector<TopLevel*>& member_ptrs,
        std::vector<std::unique_ptr<TopLevel>>& owner) {
        if (nodes.empty()) { return true; }
        if (!namespaces_.lower_new_top_levels(
            nodes, generated_namespace_context(sub))) {
            return false;
        }

        for (auto& top : nodes) {
            if (auto* external = dynamic_cast<ExternDeclaration*>(top.get())) {
                if (!materialize_emit_extern(external, sub)) {
                    return false;
                }
                continue;
            }

            member_ptrs.push_back(top.get());
            owner.push_back(std::move(top));
        }

        nodes.clear();
        return true;
    }

}
