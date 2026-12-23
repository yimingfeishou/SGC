#include "generic_expander.hpp"
#include "generic_expander_detail.hpp"
#include "constant_folding.hpp"
#include "../lexer/lexer.hpp"
#include "../parser/parser.hpp"
#include <algorithm>
#include <cstdlib>
#include <cstdio>
#include <functional>
#include <iomanip>
#include <limits>
#include <map>
#include <set>
#include <sstream>

using namespace gallt::AST;

namespace gallt {
    using namespace generic_expander_detail;

    AST::StructDefinition::Member GenericExpander::clone_member(
        const StructDefinition::Member& member, const Substitution& sub) {
        return clone_member_impl(member, sub);
    }

    AST::StructDefinition::Member GenericExpander::clone_member_impl(
        const StructDefinition::Member& member, const Substitution& sub) {
        Type type = member.type;
        Type substituted = Type::make_void();
        if (!substitute_type(type, sub, substituted)) {
            substituted = Type::make_void();
        }

        std::optional<Type> func_ptr = std::nullopt;
        if (member.function_pointer_type.has_value()) {
            Type fp = Type::make_void();
            substitute_type(*member.function_pointer_type, sub, fp);
            func_ptr = fp;
        }

        std::unique_ptr<Initializer> init = member.initializer
            ? clone_initializer(member.initializer.get(), sub) : nullptr;
        StructDefinition::Member clone(member.location, std::move(substituted), member.name,
            member.array_size, std::move(func_ptr), std::move(init));
        clone.initializer_text = member.initializer_text;
        if (member.array_size_expr) {
            bool resolved = false;
            long long length = 0;
            ConstexprValue constexpr_value;

            if (evaluate_constexpr_with_substitution(
                member.array_size_expr.get(), sub, constexpr_value) &&
                constexpr_value.type.is_integer()) {
                length = constexpr_value.as_integer();
                resolved = true;
            } else {
                ConstantValue value;

                if (evaluate_constant_with_members(
                    member.array_size_expr.get(), sub, value)) {
                    length = value.is_float
                        ? static_cast<long long>(value.float_value)
                        : value.int_value;
                    resolved = true;
                }
            }

            if (resolved && length > 0) {
                clone.array_size = static_cast<std::size_t>(length);
                clone.type.array_size = static_cast<std::size_t>(length);
            }
        }

        return clone;
    }

    std::unique_ptr<Initializer> GenericExpander::clone_initializer(
        const Initializer* init, const Substitution& sub) {
        if (auto* expr_init = dynamic_cast<const ExpressionInitializer*>(init)) {
            return std::make_unique<ExpressionInitializer>(init->location,
                clone_expression(expr_init->expr.get(), sub));
        }

        if (auto* arr_init = dynamic_cast<const ArrayInitializer*>(init)) {
            std::vector<std::unique_ptr<Initializer>> elements;

            for (const auto& element : arr_init->elements) {
                if (auto* expr_init =
                        dynamic_cast<const ExpressionInitializer*>(element.get())) {
                    auto* post = dynamic_cast<const PostfixExpression*>(
                        expr_init->expr.get());
                    std::string pack_name;

                    if (post != nullptr &&
                        post->op == PostfixExpression::Operator::PackExpand &&
                        pack_identifier_name(post->base.get(), pack_name)) {
                        auto fixed = sub.fixed_pack_members.find(pack_name);

                        if (fixed != sub.fixed_pack_members.end()) {
                            for (const std::string& member : fixed->second) {
                                elements.push_back(
                                    std::make_unique<ExpressionInitializer>(
                                        element->location,
                                        std::make_unique<PrimaryExpression>(
                                            element->location, member)));
                            }

                            continue;
                        }

                        auto const_pack = sub.const_packs.find(pack_name);

                        if (const_pack != sub.const_packs.end()) {
                            auto declared = sub.const_pack_element.find(pack_name);
                            for (const ConstantValue& value : const_pack->second) {
                                std::unique_ptr<Expression> literal =
                                    declared != sub.const_pack_element.end()
                                    ? make_typed_constant_literal(element->location,
                                        value, declared->second)
                                    : make_constant_literal(element->location, value);
                                elements.push_back(
                                    std::make_unique<ExpressionInitializer>(
                                        element->location, std::move(literal)));
                            }

                            continue;
                        }

                        if (sub.type_packs.count(pack_name) != 0) {
                            report(element->location,
                                ErrorCode::ParameterPackPropertyNotApplicable,
                                std::vector<std::string>{ "value", pack_name });
                            continue;
                        }
                    }
                }

                elements.push_back(clone_initializer(element.get(), sub));
            }

            auto clone = std::make_unique<ArrayInitializer>(init->location,
                std::move(elements));
            clone->from_paren_call = arr_init->from_paren_call;
            clone->lowered_ctor = arr_init->lowered_ctor;
            return clone;
        }
        return nullptr;
    }

    std::unique_ptr<Expression> GenericExpander::make_constant_literal(SourceLocation loc,
        const ConstantValue& value) {
        std::string text;
        TokenType type = TokenType::IntegerLiteral;
        if (value.is_string) {
            text = "\"";

            for (char c : value.string_value) {
                switch (c) {
                case '\\': text += "\\\\"; break;
                case '"':  text += "\\\""; break;
                case '\n': text += "\\n"; break;
                case '\t': text += "\\t"; break;
                case '\r': text += "\\r"; break;
                    default:   text.push_back(c); break;
                }
            }

            text += "\"";
            type = TokenType::StringLiteral;
        } else if (value.is_float) {
            text = AST::Type::format_source_double(value.float_value);
            type = TokenType::FloatLiteral;
        } else {
            text = std::to_string(value.int_value);
        }
        lexeme_pool_.push_back(text);
        Token literal(type, loc, lexeme_pool_.back());
        return std::make_unique<PrimaryExpression>(loc, literal);
    }

    std::unique_ptr<Initializer> GenericExpander::make_constant_initializer(
        SourceLocation loc, const ConstantValue& value, const AST::Type& type) {
        if (type.is_aggregate()) {
            std::vector<std::unique_ptr<Initializer>> elements;
            elements.reserve(value.elements.size());

            for (const ConstantValue& element : value.elements) {
                const AST::Type element_type = type.kind == TypeKind::Array
                    ? (type.element_type ? *type.element_type : element.type)
                    : element.type;
                elements.push_back(make_constant_initializer(
                    loc, element, element_type));
            }

            auto init = std::make_unique<ArrayInitializer>(
                loc, std::move(elements));
            return init;
        }

        auto expression = make_constant_expression(loc, value);
        if (expression == nullptr) {
            return nullptr;
        }

        return std::make_unique<ExpressionInitializer>(
            loc, std::move(expression));
    }

    std::unique_ptr<Expression> GenericExpander::make_constant_expression(
        SourceLocation loc, const ConstantValue& value) {
        if (value.is_null) {
            return PrimaryExpression::make_null(loc);
        }

        if (value.is_symbol) {
            std::unique_ptr<Expression> target;
            const std::size_t separator = value.symbol.find("::");
            if (separator == std::string::npos) {
                target = std::make_unique<PrimaryExpression>(
                    loc, value.symbol);
            } else {
                std::vector<std::string> path;
                std::string current;
                for (std::size_t i = 0; i < value.symbol.size(); ++i) {
                    if (i + 1 < value.symbol.size() &&
                        value.symbol[i] == ':' &&
                        value.symbol[i + 1] == ':') {
                        path.push_back(current);
                        current.clear();
                        ++i;
                    } else {
                        current.push_back(value.symbol[i]);
                    }
                }
                path.push_back(current);
                target = std::make_unique<PrimaryExpression>(
                    loc, std::move(path));
            }
            if (value.symbol_is_element) {
                target = std::make_unique<PostfixExpression>(
                    loc, std::move(target),
                    PostfixExpression::Operator::Subscript,
                    std::make_unique<PrimaryExpression>(
                        loc, Token(TokenType::IntegerLiteral, loc, "0")));
            }
            return std::make_unique<UnaryExpression>(
                loc, UnaryExpression::Operator::AddressOf,
                std::move(target));
        }

        if (value.is_aggregate()) {
            return std::make_unique<PrimaryExpression>(
                loc, materialize_constant(loc, value));
        }

        return make_typed_constant_literal(loc, value,
            value.type.kind == TypeKind::Void ? AST::Type::make_int()
                                             : value.type);
    }

    std::string GenericExpander::materialize_constant(SourceLocation loc,
        const ConstantValue& value) {
        const std::string key = value.canonical();
        auto existing = materialized_constants_.find(key);
        if (existing != materialized_constants_.end()) {
            return existing->second;
        }

        const std::string name =
            "__sgc_nttp_" + std::to_string(materialized_constant_counter_++);
        AST::Type type = value.type;
        type.is_const = true;
        auto initializer = make_constant_initializer(loc, value, type);
        auto variable = std::make_unique<VariableDeclaration>(
            loc, type, name, std::nullopt, std::nullopt,
            std::move(initializer));
        variable_defs_[name] = variable.get();
        materialized_constants_[key] = name;
        add_top_level(std::move(variable));
        return name;
    }

    std::unique_ptr<Expression> GenericExpander::clone_expression(
        const Expression* expr, const Substitution& sub) {
        if (expr == nullptr) { return nullptr; }
        std::function<bool(const Expression*)> constant_parameter_root =
            [&](const Expression* candidate) -> bool {
            if (candidate == nullptr) {
                return false;
            }
            if (auto* primary = dynamic_cast<const PrimaryExpression*>(
                candidate)) {
                if (primary->kind == PrimaryExpression::Kind::Identifier) {
                    return sub.constants.count(primary->identifier) != 0;
                }
                return primary->kind == PrimaryExpression::Kind::Parens &&
                    constant_parameter_root(primary->paren_expr.get());
            }
            if (auto* postfix = dynamic_cast<const PostfixExpression*>(
                candidate)) {
                return constant_parameter_root(postfix->base.get());
            }
            if (auto* unary = dynamic_cast<const UnaryExpression*>(candidate)) {
                return constant_parameter_root(unary->operand.get());
            }
            return false;
        };
        if (auto* e = dynamic_cast<const PostfixExpression*>(expr)) {
            if (auto rewritten = rewrite_pack_expression(e, sub)) {
                return rewritten;
            }
            if (auto rewritten = rewrite_property_expression(e, sub)) {
                return rewritten;
            }
        }
        if (auto* e = dynamic_cast<const CompileTimePropertyExpression*>(expr)) {
            std::vector<const Expression*> args;
            for (const auto& arg : e->arguments) { args.push_back(arg.get()); }
            bool value = false;
            const std::size_t errors_before = diag_.error_count();
            if (eval_bool_property(e->receiver.get(), e->property, args, sub, value)) {
                return make_bool_literal(e->location, value);
            }
            auto* receiver = dynamic_cast<const PrimaryExpression*>(e->receiver.get());
            if (diag_.error_count() == errors_before &&
                !is_bool_property_name(e->property)) {
                report(e->location, ErrorCode::UnknownCompileTimeProperty,
                    std::vector<std::string>{ e->property });
            } else if (diag_.error_count() == errors_before) {
                report(e->location,
                    ErrorCode::CompileTimePropertyNotApplicable,
                    std::vector<std::string>{ e->property,
                        receiver != nullptr
                            ? receiver->identifier
                            : std::string("<expr>") });
            }
            return make_bool_literal(e->location, false);
        }
        if (auto* e = dynamic_cast<const ReflectExpression*>(expr)) {
            const ReflectTargetKind target_kind =
                reflect_target_kind(*e, sub);
            Type type_target = Type::make_void();
            if (e->has_type_target &&
                !substitute_type(e->target_type, sub,
                    type_target)) {
                return nullptr;
            }
            if (target_kind == ReflectTargetKind::Type) {
                if (!e->has_type_target) {
                    return nullptr;
                }
                resolve_type(type_target, e->location);
                return std::make_unique<ReflectExpression>(
                    e->location, std::move(type_target));
            }

            std::unique_ptr<Expression> expression_target;
            if (e->target_expression != nullptr) {
                expression_target =
                    clone_expression(e->target_expression.get(), sub);
                if (expression_target == nullptr) {
                    return nullptr;
                }
            }

            if (target_kind == ReflectTargetKind::Expression) {
                if (expression_target == nullptr) {
                    return nullptr;
                }
                return std::make_unique<ReflectExpression>(
                    e->location, std::move(expression_target));
            }

            if (!e->has_type_target ||
                expression_target == nullptr) {
                return nullptr;
            }
            return std::make_unique<ReflectExpression>(
                e->location, std::move(type_target),
                std::move(expression_target));
        }
        if (auto* e = dynamic_cast<const AssignmentExpression*>(expr)) {
            if (constant_parameter_root(e->left.get())) {
                auto* target =
                    dynamic_cast<const PrimaryExpression*>(e->left.get());
                const std::string name = target != nullptr
                    ? target->identifier : AST::expression_text(e->left.get());
                report(e->left->location,
                    ErrorCode::GenericConstantParameterRuntimeUse,
                    std::vector<std::string>{ name });
            }
            std::unique_ptr<Expression> left =
                clone_expression(e->left.get(), sub);
            std::unique_ptr<Expression> right =
                clone_expression(e->right.get(), sub);
            return std::make_unique<AssignmentExpression>(e->location,
                std::move(left), e->op, std::move(right));
        }
        if (auto* e = dynamic_cast<const LogicalOrExpression*>(expr)) {
            std::unique_ptr<Expression> left =
                clone_expression(e->left.get(), sub);
            std::unique_ptr<Expression> right =
                clone_expression(e->right.get(), sub);
            return std::make_unique<LogicalOrExpression>(e->location,
                std::move(left), std::move(right));
        }
        if (auto* e = dynamic_cast<const LogicalAndExpression*>(expr)) {
            std::unique_ptr<Expression> left =
                clone_expression(e->left.get(), sub);
            std::unique_ptr<Expression> right =
                clone_expression(e->right.get(), sub);
            return std::make_unique<LogicalAndExpression>(e->location,
                std::move(left), std::move(right));
        }
        if (auto* e = dynamic_cast<const ComparisonExpression*>(expr)) {
            std::unique_ptr<Expression> left =
                clone_expression(e->left.get(), sub);
            std::unique_ptr<Expression> right =
                clone_expression(e->right.get(), sub);
            return std::make_unique<ComparisonExpression>(e->location,
                std::move(left), e->op, std::move(right));
        }
        if (auto* e = dynamic_cast<const AdditiveExpression*>(expr)) {
            std::unique_ptr<Expression> left =
                clone_expression(e->left.get(), sub);
            std::unique_ptr<Expression> right =
                clone_expression(e->right.get(), sub);
            return std::make_unique<AdditiveExpression>(e->location,
                std::move(left), e->op, std::move(right));
        }
        if (auto* e = dynamic_cast<const MultiplicativeExpression*>(expr)) {
            std::unique_ptr<Expression> left =
                clone_expression(e->left.get(), sub);
            std::unique_ptr<Expression> right =
                clone_expression(e->right.get(), sub);
            return std::make_unique<MultiplicativeExpression>(e->location,
                std::move(left), e->op, std::move(right));
        }
        if (auto* e = dynamic_cast<const PowerExpression*>(expr)) {
            std::unique_ptr<Expression> left =
                clone_expression(e->left.get(), sub);
            std::unique_ptr<Expression> right =
                clone_expression(e->right.get(), sub);
            return std::make_unique<PowerExpression>(e->location,
                std::move(left), std::move(right));
        }
        if (auto* e = dynamic_cast<const BitwiseExpression*>(expr)) {
            std::unique_ptr<Expression> left =
                clone_expression(e->left.get(), sub);
            std::unique_ptr<Expression> right =
                clone_expression(e->right.get(), sub);
            return std::make_unique<BitwiseExpression>(e->location,
                std::move(left), e->op, std::move(right));
        }
        if (auto* e = dynamic_cast<const ShiftExpression*>(expr)) {
            std::unique_ptr<Expression> left =
                clone_expression(e->left.get(), sub);
            std::unique_ptr<Expression> right =
                clone_expression(e->right.get(), sub);
            return std::make_unique<ShiftExpression>(e->location,
                std::move(left), e->op, std::move(right));
        }
        if (auto* e = dynamic_cast<const ConditionalExpression*>(expr)) {
            std::unique_ptr<Expression> condition =
                clone_expression(e->condition.get(), sub);
            std::unique_ptr<Expression> then_expr =
                clone_expression(e->then_expr.get(), sub);
            std::unique_ptr<Expression> else_expr =
                clone_expression(e->else_expr.get(), sub);
            return std::make_unique<ConditionalExpression>(e->location,
                std::move(condition), std::move(then_expr),
                std::move(else_expr));
        }
        if (auto* e = dynamic_cast<const UnaryExpression*>(expr)) {
            if (e->op == UnaryExpression::Operator::AddressOf ||
                e->op == UnaryExpression::Operator::Increment ||
                e->op == UnaryExpression::Operator::Decrement) {
                if (constant_parameter_root(e->operand.get())) {
                    auto* operand = dynamic_cast<const PrimaryExpression*>(
                        e->operand.get());
                    const std::string name = operand != nullptr
                        ? operand->identifier
                        : AST::expression_text(e->operand.get());
                    report(e->operand->location,
                        ErrorCode::GenericConstantParameterRuntimeUse,
                        std::vector<std::string>{ name });
                }
            }
            return std::make_unique<UnaryExpression>(e->location, e->op,
                clone_expression(e->operand.get(), sub));
        }
        if (auto* e = dynamic_cast<const PostfixExpression*>(expr)) {
            if (e->op == PostfixExpression::Operator::Cast) {
                if (auto* prim = dynamic_cast<const PrimaryExpression*>(e->base.get())) {
                    if (prim->kind == PrimaryExpression::Kind::Identifier) {
                        auto constant = sub.constants.find(prim->identifier);
                        if (constant != sub.constants.end()) {
                            auto clone = std::make_unique<PostfixExpression>(e->location,
                                make_constant_literal(e->location, constant->second), e->op);
                            clone->is_bitcopy = e->is_bitcopy;
                            Type cast = Type::make_void();
                            substitute_type(e->cast_type, sub, cast);
                            clone->cast_type = std::move(cast);
                            return clone;
                        }
                    }
                }
            }
            std::unique_ptr<Expression> callee;
            std::unique_ptr<Expression> member_receiver;
            if (e->op ==
                PostfixExpression::Operator::FunctionCall) {
                auto* member = dynamic_cast<const PostfixExpression*>(
                    e->base.get());
                if (member != nullptr &&
                    member->op == PostfixExpression::Operator::Dot &&
                    dynamic_cast<const ReflectExpression*>(
                        member->base.get()) != nullptr) {
                    std::string member_target =
                        member->member_name;
                    auto bound = sub.members.find(
                        member->member_name);
                    if (bound != sub.members.end()) {
                        member_target = bound->second;
                    }
                    if (!sub.instance.generic_name.empty() &&
                        !member->member_name.empty()) {
                        GenericRef dependency = sub.instance;
                        dependency.member = member->member_name;
                        dependency.location = member->location;
                        if (!defer_instantiation_dependency(
                            dependency)) {
                            ensure_instantiation(dependency, false);
                        }
                    }
                    member_receiver = clone_expression(
                        member->base.get(), sub);
                    callee = std::make_unique<PrimaryExpression>(
                        member->location, member_target);
                }
            }
            if (callee == nullptr) {
                callee = clone_expression(e->base.get(), sub);
            }
            auto clone = std::make_unique<PostfixExpression>(e->location,
                std::move(callee), e->op);
            clone->is_bitcopy = e->is_bitcopy;
            clone->is_constructor_initializer_call =
                e->is_constructor_initializer_call;
            clone->subscript_expr = clone_expression(e->subscript_expr.get(), sub);
            for (const auto& arg : e->arguments) {
                if (e->op == PostfixExpression::Operator::FunctionCall) {
                    auto* expansion = dynamic_cast<const PostfixExpression*>(
                        arg.get());
                    std::string pack_name;
                    if (expansion != nullptr &&
                        expansion->op == PostfixExpression::Operator::PackExpand &&
                        pack_identifier_name(expansion->base.get(), pack_name)) {
                        auto fixed = sub.fixed_pack_members.find(pack_name);
                        if (fixed != sub.fixed_pack_members.end()) {
                            for (const std::string& member : fixed->second) {
                                clone->arguments.push_back(
                                    std::make_unique<PrimaryExpression>(
                                        arg->location, member));
                            }
                            continue;
                        }
                        auto constants = sub.const_packs.find(pack_name);
                        if (constants != sub.const_packs.end()) {
                            auto declared = sub.const_pack_element.find(pack_name);
                            for (const ConstantValue& value : constants->second) {
                                std::unique_ptr<Expression> literal =
                                    declared != sub.const_pack_element.end()
                                    ? make_typed_constant_literal(arg->location,
                                        value, declared->second)
                                    : make_constant_literal(arg->location, value);
                                clone->arguments.push_back(
                                    std::move(literal));
                            }
                            continue;
                        }
                    }
                }
                clone->arguments.push_back(clone_expression(arg.get(), sub));
            }
            if (member_receiver != nullptr) {
                clone->arguments.insert(clone->arguments.begin(),
                    std::move(member_receiver));
            }
            Type cast = Type::make_void();
            substitute_type(e->cast_type, sub, cast);
            clone->cast_type = std::move(cast);
            clone->member_name = e->member_name;
            return clone;
        }
        if (auto* e = dynamic_cast<const PrimaryExpression*>(expr)) {
            if (e->is_layout_type) {
                Type layout_type = Type::make_void();
                if (!substitute_type(e->layout_type, sub, layout_type)) {
                    return nullptr;
                }
                resolve_type(layout_type, e->location);
                return PrimaryExpression::make_layout_type(e->location,
                    std::move(layout_type));
            }

            switch (e->kind) {
            case PrimaryExpression::Kind::Literal:
                return std::make_unique<PrimaryExpression>(e->location, e->literal_token);
            case PrimaryExpression::Kind::Identifier: {
                if (is_pack_name(sub, e->identifier) ||
                    sub.fixed_pack_members.count(e->identifier) != 0) {
                    report(e->location, ErrorCode::ParameterPackUsedAsValue,
                        std::vector<std::string>{ e->identifier });
                    return make_constant_literal(e->location,
                        ConstantValue{ 0LL, 0.0, false, false, std::string() });
                }
                if (sub.locals.count(e->identifier) != 0) {
                    return std::make_unique<PrimaryExpression>(
                        e->location, e->identifier);
                }
                auto found = sub.types.find(e->identifier);
                if (found != sub.types.end()) {
                    return std::make_unique<PrimaryExpression>(e->location,
                        found->second.to_source_string());
                }
                auto constant = sub.constants.find(e->identifier);
                if (constant != sub.constants.end()) {
                    AST::Type declared = AST::Type::make_int();
                    auto declared_type = sub.constant_types.find(e->identifier);
                    if (declared_type != sub.constant_types.end()) {
                        declared = declared_type->second;
                    }
                    return make_typed_constant_literal(e->location, constant->second, declared);
                }
                auto member = sub.members.find(e->identifier);
                if (member != sub.members.end()) {
                    GenericRef dependency = sub.instance;
                    dependency.member = e->identifier;
                    dependency.location = e->location;
                    if (!defer_instantiation_dependency(dependency)) {
                        ensure_instantiation(dependency, false);
                    }
                    return std::make_unique<PrimaryExpression>(e->location, member->second);
                }
                if (const ShortBinding* binding =
                        lookup_short_binding(e->identifier)) {
                    if (binding->ambiguous) {
                        report(e->location, ErrorCode::GenericShortNameAmbiguous,
                            std::vector<std::string>{ e->identifier });
                    }
                    return std::make_unique<PrimaryExpression>(
                        e->location, binding->target);
                }
                {
                    auto clone = std::make_unique<PrimaryExpression>(
                        e->location, e->identifier);
                    clone->source_identifier = e->source_identifier;
                    return clone;
                }
            }
            case PrimaryExpression::Kind::Parens:
                return std::make_unique<PrimaryExpression>(e->location,
                    clone_expression(e->paren_expr.get(), sub));
            case PrimaryExpression::Kind::Null:
                return PrimaryExpression::make_null(e->location);
            case PrimaryExpression::Kind::Heap: {
                Type heap_type = Type::make_void();
                substitute_type(e->heap_type, sub, heap_type);
                return std::make_unique<PrimaryExpression>(e->location,
                    std::move(heap_type), clone_expression(e->heap_size.get(), sub));
            }

            case PrimaryExpression::Kind::QualifiedName: {
                GenericRef ref = *e->generic_ref;
                if (!prepare_generic_reference(ref, sub, e->location)) {
                    return nullptr;
                }
                if (defer_instantiation_dependency(ref)) {
                    return std::make_unique<PrimaryExpression>(e->location,
                        ref.mangle());
                }

                auto mangled = ensure_instantiation(ref, false);
                if (mangled.has_value()) {
                    return std::make_unique<PrimaryExpression>(e->location, *mangled);
                }

                return std::make_unique<PrimaryExpression>(e->location, ref.to_string());
            }

            case PrimaryExpression::Kind::Construct:
            case PrimaryExpression::Kind::PlacementConstruct: {
                Type construct_type = Type::make_void();
                substitute_type(e->construct_type, sub, construct_type);
                std::vector<std::unique_ptr<Expression>> args;

                for (const auto& arg : e->construct_args) {
                    auto* expansion = dynamic_cast<const PostfixExpression*>(
                        arg.get());
                    std::string pack_name;
                    if (expansion != nullptr &&
                        expansion->op == PostfixExpression::Operator::PackExpand &&
                        pack_identifier_name(expansion->base.get(), pack_name)) {
                        auto fixed = sub.fixed_pack_members.find(pack_name);
                        if (fixed != sub.fixed_pack_members.end()) {
                            for (const std::string& member : fixed->second) {
                                args.push_back(
                                    std::make_unique<PrimaryExpression>(
                                        arg->location, member));
                            }
                            continue;
                        }
                        auto constants = sub.const_packs.find(pack_name);
                        if (constants != sub.const_packs.end()) {
                            auto declared = sub.const_pack_element.find(pack_name);
                            for (const ConstantValue& value : constants->second) {
                                std::unique_ptr<Expression> literal =
                                    declared != sub.const_pack_element.end()
                                    ? make_typed_constant_literal(arg->location,
                                        value, declared->second)
                                    : make_constant_literal(arg->location, value);
                                args.push_back(
                                    std::move(literal));
                            }
                            continue;
                        }
                    }
                    args.push_back(clone_expression(arg.get(), sub));
                }

                return std::make_unique<PrimaryExpression>(e->location, std::move(construct_type),
                    std::move(args), clone_expression(e->placement_target.get(), sub));
            }

            case PrimaryExpression::Kind::CopyMove:
                return std::make_unique<PrimaryExpression>(e->location, e->copy_move_kind,
                    clone_expression(e->paren_expr.get(), sub));

            case PrimaryExpression::Kind::NamespaceQualified:
                return std::make_unique<PrimaryExpression>(e->location, e->qualified_path);
            }
        }

        return nullptr;
    }

    std::unique_ptr<Statement> GenericExpander::clone_statement(
        const Statement* stmt, const Substitution& sub) {
        return clone_statement_impl(stmt, sub);
    }

    std::unique_ptr<Statement> GenericExpander::clone_substatement(
        const Statement* stmt, const Substitution& sub) {
        if (stmt == nullptr) {
            return nullptr;
        }

        return clone_statement_impl(stmt, sub);
    }

    bool GenericExpander::record_compile_time_local_constant(
        const VariableDeclaration* declaration, Substitution& sub) {
        if (declaration == nullptr || !declaration->type.is_const) {
            return true;
        }

        Type type = Type::make_void();
        if (!substitute_type(declaration->type, sub, type)) {
            return false;
        }

        ConstantValue value = zero_constant(type);

        if (declaration->initializer != nullptr) {
            auto* expression = dynamic_cast<const ExpressionInitializer*>(
                declaration->initializer.get());

            if (expression == nullptr ||
                !evaluate_constant_with_members(
                    expression->expr.get(), sub, value)) {
                return true;
            }

            if (!convert_constant(value, type)) {
                return true;
            }
        }

        sub.constant_types[declaration->name] = type;
        sub.constants[declaration->name] = std::move(value);
        sub.locals.erase(declaration->name);
        return true;
    }

    bool GenericExpander::initialize_compile_time_loop(
        const Statement* init, Substitution& sub) {
        if (init == nullptr) {
            return true;
        }

        if (auto* declaration = dynamic_cast<const VariableDeclaration*>(init)) {
            Type type = Type::make_void();
            if (!substitute_type(declaration->type, sub, type)) {
                return false;
            }

            ConstantValue value = zero_constant(type);

            if (declaration->initializer != nullptr) {
                auto* expression = dynamic_cast<const ExpressionInitializer*>(
                    declaration->initializer.get());

                if (expression == nullptr ||
                    !evaluate_constant_with_members(
                        expression->expr.get(), sub, value) ||
                    !convert_constant(value, type)) {
                    return false;
                }
            }

            sub.constant_types[declaration->name] = type;
            sub.constants[declaration->name] = std::move(value);
            sub.locals.erase(declaration->name);
            return true;
        }

        if (auto* expression = dynamic_cast<const ExpressionStatement*>(init)) {
            return apply_compile_time_loop_step(expression->expr.get(), sub);
        }

        return false;
    }

    bool GenericExpander::apply_compile_time_loop_step(
        const Expression* step, Substitution& sub) {
        if (step == nullptr) {
            return true;
        }

        auto identifier_name = [](const Expression* expression) {
            while (auto* parens =
                dynamic_cast<const PrimaryExpression*>(expression)) {
                if (parens->kind != PrimaryExpression::Kind::Parens ||
                    parens->paren_expr == nullptr) {
                    break;
                }

                expression = parens->paren_expr.get();
            }

            auto* primary = dynamic_cast<const PrimaryExpression*>(expression);
            if (primary == nullptr ||
                primary->kind != PrimaryExpression::Kind::Identifier) {
                return std::string();
            }

            return primary->identifier;
        };

        auto adjust = [&](const std::string& name, long long amount) {
            auto current = sub.constants.find(name);
            auto declared = sub.constant_types.find(name);

            if (current == sub.constants.end() ||
                declared == sub.constant_types.end()) {
                return false;
            }

            ConstantValue value = current->second;

            if (value.is_float) {
                value.float_value += static_cast<double>(amount);
                value.int_value = static_cast<long long>(value.float_value);
            } else {
                value.int_value += amount;
                value.float_value = static_cast<double>(value.int_value);
            }

            if (!convert_constant(value, declared->second)) {
                return false;
            }

            current->second = std::move(value);
            return true;
        };

        if (auto* unary = dynamic_cast<const UnaryExpression*>(step)) {
            if (unary->op == UnaryExpression::Operator::Increment ||
                unary->op == UnaryExpression::Operator::Decrement) {
                const std::string name =
                    identifier_name(unary->operand.get());
                const long long amount =
                    unary->op == UnaryExpression::Operator::Increment ? 1 : -1;
                return !name.empty() && adjust(name, amount);
            }
        }

        if (auto* postfix = dynamic_cast<const PostfixExpression*>(step)) {
            if (postfix->op == PostfixExpression::Operator::Increment ||
                postfix->op == PostfixExpression::Operator::Decrement) {
                const std::string name =
                    identifier_name(postfix->base.get());
                const long long amount =
                    postfix->op == PostfixExpression::Operator::Increment ? 1 : -1;
                return !name.empty() && adjust(name, amount);
            }
        }

        auto* assignment = dynamic_cast<const AssignmentExpression*>(step);
        if (assignment == nullptr) {
            return false;
        }

        const std::string name = identifier_name(assignment->left.get());
        auto current = sub.constants.find(name);
        auto declared = sub.constant_types.find(name);

        if (name.empty() ||
            current == sub.constants.end() ||
            declared == sub.constant_types.end()) {
            return false;
        }

        ConstantValue right;
        if (!evaluate_constant_with_members(
            assignment->right.get(), sub, right)) {
            return false;
        }

        ConstantValue result = current->second;
        const bool floating =
            result.is_float || right.is_float;
        const double left_number =
            result.is_float ? result.float_value
                            : static_cast<double>(result.int_value);
        const double right_number =
            right.is_float ? right.float_value
                           : static_cast<double>(right.int_value);
        const long long left_integer = result.int_value;
        const long long right_integer = right.int_value;

        switch (assignment->op) {
        case AssignmentExpression::Operator::Assign:
            result = std::move(right);
            break;
        case AssignmentExpression::Operator::PlusAssign:
            result.is_float = floating;
            result.float_value = left_number + right_number;
            result.int_value = floating
                ? static_cast<long long>(result.float_value)
                : left_integer + right_integer;
            break;
        case AssignmentExpression::Operator::MinusAssign:
            result.is_float = floating;
            result.float_value = left_number - right_number;
            result.int_value = floating
                ? static_cast<long long>(result.float_value)
                : left_integer - right_integer;
            break;
        case AssignmentExpression::Operator::StarAssign:
            result.is_float = floating;
            result.float_value = left_number * right_number;
            result.int_value = floating
                ? static_cast<long long>(result.float_value)
                : left_integer * right_integer;
            break;
        case AssignmentExpression::Operator::SlashAssign:
            if (right_number == 0.0) {
                return false;
            }
            result.is_float = floating;
            result.float_value = left_number / right_number;
            result.int_value = floating
                ? static_cast<long long>(result.float_value)
                : left_integer / right_integer;
            break;
        case AssignmentExpression::Operator::PercentAssign:
            if (right_integer == 0) {
                return false;
            }
            result.is_float = false;
            result.int_value = left_integer % right_integer;
            result.float_value = static_cast<double>(result.int_value);
            break;
        case AssignmentExpression::Operator::AndAssign:
            result.is_float = false;
            result.int_value = left_integer & right_integer;
            result.float_value = static_cast<double>(result.int_value);
            break;
        case AssignmentExpression::Operator::OrAssign:
            result.is_float = false;
            result.int_value = left_integer | right_integer;
            result.float_value = static_cast<double>(result.int_value);
            break;
        case AssignmentExpression::Operator::XorAssign:
            result.is_float = false;
            result.int_value = left_integer ^ right_integer;
            result.float_value = static_cast<double>(result.int_value);
            break;
        case AssignmentExpression::Operator::ShiftLeftAssign:
            if (right_integer < 0 || right_integer >= 64) {
                return false;
            }
            result.is_float = false;
            result.int_value = left_integer << right_integer;
            result.float_value = static_cast<double>(result.int_value);
            break;
        case AssignmentExpression::Operator::ShiftRightAssign:
            if (right_integer < 0 || right_integer >= 64) {
                return false;
            }
            result.is_float = false;
            result.int_value = left_integer >> right_integer;
            result.float_value = static_cast<double>(result.int_value);
            break;
        }

        if (!convert_constant(result, declared->second)) {
            return false;
        }

        current->second = std::move(result);
        return true;
    }

    std::unique_ptr<Statement> GenericExpander::clone_compile_time_for(
        const ForStatement* statement, const Substitution& sub) {
        Substitution loop_sub = sub;
        std::vector<std::unique_ptr<Statement>> statements;

        if (!initialize_compile_time_loop(statement->init.get(), loop_sub)) {
            report(statement->location,
                ErrorCode::CompileTimeConditionNotBoolean,
                std::vector<std::string>{ std::string() });
            return std::make_unique<Block>(
                statement->location, std::move(statements));
        }

        std::function<CompileTimeFlow(
            const Statement*, Substitution&,
            std::vector<std::unique_ptr<Statement>>&)> clone_body_item;

        clone_body_item = [&](const Statement* item, Substitution& body_sub,
            std::vector<std::unique_ptr<Statement>>& output) {
            if (item == nullptr) {
                return CompileTimeFlow::Normal;
            }

            if (auto* break_statement =
                dynamic_cast<const BreakStatement*>(item)) {
                if (!break_statement->is_compile_time) {
                    report(item->location,
                        ErrorCode::GenericStatementNotAllowed,
                        std::vector<std::string>());
                    return CompileTimeFlow::Error;
                }

                return CompileTimeFlow::Break;
            }

            if (auto* continue_statement =
                dynamic_cast<const ContinueStatement*>(item)) {
                if (!continue_statement->is_compile_time) {
                    report(item->location,
                        ErrorCode::GenericStatementNotAllowed,
                        std::vector<std::string>());
                    return CompileTimeFlow::Error;
                }

                return CompileTimeFlow::Continue;
            }

            if (auto* block = dynamic_cast<const Block*>(item)) {
                Substitution block_sub = body_sub;
                std::vector<std::unique_ptr<Statement>> block_output;

                for (const auto& child : block->statements) {
                    CompileTimeFlow flow =
                        clone_body_item(
                            child.get(), block_sub, block_output);

                    if (flow != CompileTimeFlow::Normal) {
                        return flow;
                    }
                }

                output.push_back(std::make_unique<Block>(
                    block->location, std::move(block_output)));
                return CompileTimeFlow::Normal;
            }

            if (auto* compile_if = dynamic_cast<const IfStatement*>(item)) {
                if (compile_if->is_compile_time) {
                    bool condition = false;

                    if (!eval_compile_time_condition(
                        compile_if->condition.get(), body_sub, condition)) {
                        report(compile_if->location,
                            ErrorCode::CompileTimeConditionNotBoolean,
                            std::vector<std::string>{
                                AST::expression_text(
                                    compile_if->condition.get()) });
                        return CompileTimeFlow::Error;
                    }

                    const Statement* branch = condition
                        ? compile_if->then_block.get()
                        : compile_if->else_block.get();

                    if (branch == nullptr) {
                        return CompileTimeFlow::Normal;
                    }

                    return clone_body_item(branch, body_sub, output);
                }
            }

            if (auto* declaration =
                dynamic_cast<const VariableDeclaration*>(item)) {
                if (declaration->type.is_const &&
                    !record_compile_time_local_constant(
                        declaration, body_sub)) {
                    report(declaration->location,
                        ErrorCode::CompileTimeConditionNotBoolean,
                        std::vector<std::string>{ declaration->name });
                    return CompileTimeFlow::Error;
                }
            }

            std::unique_ptr<Statement> clone =
                clone_substatement(item, body_sub);

            if (clone == nullptr) {
                return CompileTimeFlow::Error;
            }

            output.push_back(std::move(clone));
            return CompileTimeFlow::Normal;
        };

        for (;;) {
            bool condition = true;

            if (statement->condition != nullptr &&
                !eval_compile_time_condition(
                    statement->condition.get(), loop_sub, condition)) {
                report(statement->location,
                    ErrorCode::CompileTimeConditionNotBoolean,
                    std::vector<std::string>{
                        AST::expression_text(statement->condition.get()) });
                return std::make_unique<Block>(
                    statement->location, std::move(statements));
            }

            if (!condition) {
                break;
            }

            std::vector<std::unique_ptr<Statement>> iteration_statements;
            CompileTimeFlow flow = clone_body_item(
                statement->body.get(), loop_sub, iteration_statements);

            if (flow == CompileTimeFlow::Error) {
                return std::make_unique<Block>(
                    statement->location, std::move(statements));
            }

            for (auto& iteration_statement : iteration_statements) {
                statements.push_back(std::move(iteration_statement));
            }

            if (flow == CompileTimeFlow::Break) {
                break;
            }

            if (!apply_compile_time_loop_step(
                statement->step.get(), loop_sub)) {
                report(statement->location,
                    ErrorCode::CompileTimeConditionNotBoolean,
                    std::vector<std::string>{
                        AST::expression_text(statement->step.get()) });
                return std::make_unique<Block>(
                    statement->location, std::move(statements));
            }

            if (flow == CompileTimeFlow::Continue) {
                continue;
            }
        }

        return std::make_unique<Block>(
            statement->location, std::move(statements));
    }

    std::unique_ptr<Statement> GenericExpander::clone_statement_impl(
        const Statement* stmt, const Substitution& sub) {
        if (stmt == nullptr) { return nullptr; }

        if (auto* s = dynamic_cast<const StructDefinition*>(stmt)) {
            return clone_struct_definition(s, sub);
        }

        if (auto* s = dynamic_cast<const EmitStatement*>(stmt)) {
            std::vector<std::unique_ptr<Statement>> emitted;
            std::vector<const EmitStatement*> emits{ s };

            if (!expand_statement_emit_run(emits, sub, emitted)) {
                return std::make_unique<Block>(s->location,
                    std::vector<std::unique_ptr<Statement>>{});
            }

            return std::make_unique<Block>(s->location, std::move(emitted));
        }

        if (auto* s = dynamic_cast<const Block*>(stmt)) {
            std::vector<std::unique_ptr<Statement>> statements;
            Substitution block_sub = sub;

            for (std::size_t index = 0; index < s->statements.size();) {
                std::vector<const EmitStatement*> emits;

                while (index < s->statements.size() &&
                    dynamic_cast<const EmitStatement*>(s->statements[index].get()) != nullptr) {
                    emits.push_back(static_cast<const EmitStatement*>(
                        s->statements[index].get()));
                    ++index;
                }

                if (!emits.empty()) {
                    if (!expand_statement_emit_run(
                        emits, block_sub, statements)) {
                        return std::make_unique<Block>(s->location,
                            std::vector<std::unique_ptr<Statement>>{});
                    }
                    continue;
                }

                if (auto* instantiation =
                    dynamic_cast<const InstantiationStatement*>(
                        s->statements[index].get())) {
                    GenericRef reference = instantiation->reference;
                    for (GenericArgument& argument : reference.arguments) {
                        substitute_generic_argument(argument, block_sub);
                    }
                    expand_pack_arguments(reference.arguments, block_sub,
                        instantiation->location);
                    ensure_instantiation(reference,
                        reference.member.empty());
                    ++index;
                    continue;
                }

                if (auto* declaration =
                    dynamic_cast<const VariableDeclaration*>(
                        s->statements[index].get())) {
                    if (declaration->type.is_const) {
                        if (!record_compile_time_local_constant(
                            declaration, block_sub)) {
                            report(declaration->location,
                                ErrorCode::CompileTimeConditionNotBoolean,
                                std::vector<std::string>{
                                    declaration->name });
                        }
                    } else {
                        block_sub.locals.insert(declaration->name);
                    }
                } else if (auto* definition =
                    dynamic_cast<const StructDefinition*>(
                        s->statements[index].get())) {
                    block_sub.locals.insert(definition->name);
                }

                statements.push_back(
                    clone_substatement(s->statements[index].get(), block_sub));
                ++index;
            }

            return std::make_unique<Block>(s->location, std::move(statements));
        }

        if (auto* s = dynamic_cast<const VariableDeclaration*>(stmt)) {
            Type type = Type::make_void();
            substitute_type(s->type, sub, type);
            auto clone = std::make_unique<VariableDeclaration>(s->location, std::move(type),
                s->name, s->array_size, std::nullopt,
                s->initializer ? clone_initializer(s->initializer.get(), sub) : nullptr);
            if (s->function_pointer_type.has_value()) {
                Type fp = Type::make_void();
                substitute_type(*s->function_pointer_type, sub, fp);
                clone->function_pointer_type = fp;
            }

            if (s->array_size_expr) {
                bool resolved = false;
                long long length = 0;
                ConstexprValue constexpr_value;

                if (evaluate_constexpr_with_substitution(
                    s->array_size_expr.get(), sub, constexpr_value) &&
                    constexpr_value.type.is_integer()) {
                    length = constexpr_value.as_integer();
                    resolved = true;
                } else {
                    ConstantValue value;

                    if (evaluate_constant_with_members(
                        s->array_size_expr.get(), sub, value)) {
                        length = value.is_float
                            ? static_cast<long long>(value.float_value)
                            : value.int_value;
                        resolved = true;
                    }
                }

                if (resolved && length > 0) {
                    clone->array_size = static_cast<std::size_t>(length);
                    clone->type.array_size = static_cast<std::size_t>(length);
                }
            }

            return clone;
        }

        if (auto* s = dynamic_cast<const IfStatement*>(stmt)) {
            if (s->is_compile_time) {
                bool taken = false;
                const std::size_t condition_errors_before = diag_.error_count();

                if (!eval_compile_time_condition(s->condition.get(), sub, taken)) {
                    if (diag_.error_count() == condition_errors_before) {
                        report(s->location, ErrorCode::CompileTimeConditionNotBoolean,
                            std::vector<std::string>{ AST::expression_text(s->condition.get()) });
                    }
                    return std::make_unique<Block>(s->location,
                        std::vector<std::unique_ptr<Statement>>{});
                }

                const Statement* branch = taken ? s->then_block.get() : s->else_block.get();

                if (branch == nullptr) {
                    return std::make_unique<Block>(s->location,
                        std::vector<std::unique_ptr<Statement>>{});
                }
                if (dynamic_cast<const Block*>(branch) != nullptr) {
                    return clone_substatement(branch, sub);
                }

                std::vector<std::unique_ptr<Statement>> wrapped;
                wrapped.push_back(clone_substatement(branch, sub));
                return std::make_unique<Block>(s->location, std::move(wrapped));
            }

            std::unique_ptr<Expression> condition =
                clone_expression(s->condition.get(), sub);
            std::unique_ptr<Statement> then_block =
                clone_substatement(s->then_block.get(), sub);
            std::unique_ptr<Statement> else_block =
                clone_substatement(s->else_block.get(), sub);
            return std::make_unique<IfStatement>(s->location,
                std::move(condition), std::move(then_block),
                std::move(else_block));
        }

        if (auto* s = dynamic_cast<const ForStatement*>(stmt)) {
            if (s->is_compile_time) {
                return clone_compile_time_for(s, sub);
            }

            Substitution loop_sub = sub;
            if (auto* declaration =
                dynamic_cast<const VariableDeclaration*>(s->init.get())) {
                loop_sub.locals.insert(declaration->name);
            }
            std::unique_ptr<Statement> init =
                clone_substatement(s->init.get(), loop_sub);
            std::unique_ptr<Expression> condition =
                clone_expression(s->condition.get(), loop_sub);
            std::unique_ptr<Expression> step =
                clone_expression(s->step.get(), loop_sub);
            std::unique_ptr<Statement> body =
                clone_substatement(s->body.get(), loop_sub);
            return std::make_unique<ForStatement>(s->location,
                std::move(init), std::move(condition), std::move(step),
                std::move(body));
        }

        if (auto* s = dynamic_cast<const WhileStatement*>(stmt)) {
            std::unique_ptr<Expression> condition =
                clone_expression(s->condition.get(), sub);
            std::unique_ptr<Statement> body =
                clone_substatement(s->body.get(), sub);
            return std::make_unique<WhileStatement>(s->location,
                std::move(condition), std::move(body));
        }

        if (auto* s = dynamic_cast<const SwitchCaseStatement*>(stmt)) {
            auto clone = std::make_unique<SwitchCaseStatement>(s->location,
                clone_expression(s->condition.get(), sub));

            for (const SwitchCaseStatement::Clause& clause : s->clauses) {
                SwitchCaseStatement::Clause copied;
                Substitution clause_sub = sub;
                copied.is_default = clause.is_default;
                copied.condition = clone_expression(clause.condition.get(), sub);
                copied.location = clause.location;

                for (const std::unique_ptr<Statement>& child : clause.statements) {
                    if (auto* declaration =
                        dynamic_cast<const VariableDeclaration*>(child.get())) {
                        clause_sub.locals.insert(declaration->name);
                    } else if (auto* definition =
                        dynamic_cast<const StructDefinition*>(child.get())) {
                        clause_sub.locals.insert(definition->name);
                    }

                    copied.statements.push_back(
                        clone_substatement(child.get(), clause_sub));
                }

                clone->clauses.push_back(std::move(copied));
            }

            return clone;
        }

        if (auto* s = dynamic_cast<const BreakStatement*>(stmt)) {
            return std::make_unique<BreakStatement>(
                s->location, s->is_compile_time);
        }

        if (auto* s = dynamic_cast<const ContinueStatement*>(stmt)) {
            return std::make_unique<ContinueStatement>(
                s->location, s->is_compile_time);
        }

        if (auto* s = dynamic_cast<const FallthroughStatement*>(stmt)) {
            return std::make_unique<FallthroughStatement>(s->location);
        }

        if (auto* s = dynamic_cast<const ReturnStatement*>(stmt)) {
            return std::make_unique<ReturnStatement>(s->location,
                clone_expression(s->value.get(), sub));
        }

        if (auto* s = dynamic_cast<const ExpressionStatement*>(stmt)) {
            std::unique_ptr<Expression> expression;
            if (s->expr != nullptr) {
                expression = clone_expression(s->expr.get(), sub);
            }
            auto clone = std::make_unique<ExpressionStatement>(
                s->location, std::move(expression));
            clone->has_type_candidate = s->has_type_candidate;
            clone->prefer_type = s->prefer_type;
            clone->resolved_as_type = s->resolved_as_type;
            if (s->has_type_candidate) {
                Type type = Type::make_void();
                if (!substitute_type(s->type_candidate, sub, type)) {
                    type = s->type_candidate;
                }
                clone->type_candidate = std::move(type);
                if (!clone->resolved_as_type) {
                    resolve_type_candidate(clone.get());
                }
            }
            return clone;
        }

        if (auto* s = dynamic_cast<const DestructStatement*>(stmt)) {
            return std::make_unique<DestructStatement>(s->location,
                clone_expression(s->target.get(), sub));
        }

        if (auto* s = dynamic_cast<const EmptyStatement*>(stmt)) {
            return std::make_unique<EmptyStatement>(s->location);
        }

        if (auto* s = dynamic_cast<const InstantiationStatement*>(stmt)) {
            GenericRef reference = s->reference;

            for (GenericArgument& arg : reference.arguments) {
                substitute_generic_argument(arg, sub);
            }

            expand_pack_arguments(reference.arguments, sub, s->location);
            return std::make_unique<InstantiationStatement>(s->location, reference);
        }

        if (auto* s = dynamic_cast<const ConditionDefinition*>(stmt)) {
            return std::make_unique<ConditionDefinition>(s->location, s->name,
                clone_expression(s->value.get(), sub));
        }

        if (auto* s = dynamic_cast<const ConditionRemoval*>(stmt)) {
            return std::make_unique<ConditionRemoval>(s->location, s->name);
        }

        if (auto* s = dynamic_cast<const ConditionalBlock*>(stmt)) {
            std::unique_ptr<Expression> condition =
                clone_expression(s->condition.get(), sub);
            std::unique_ptr<Statement> then_block =
                clone_substatement(s->then_block.get(), sub);
            std::unique_ptr<Statement> else_block =
                clone_substatement(s->else_block.get(), sub);
            return std::make_unique<ConditionalBlock>(s->location,
                std::move(condition), std::move(then_block),
                std::move(else_block));
        }

        return nullptr;
    }

    std::unique_ptr<FunctionDefinition> GenericExpander::clone_function(
        const FunctionDefinition* func, const Substitution& sub, const std::string& name) {
        std::vector<std::string> param_names = func->param_names;
        Substitution body_sub = sub;
        register_local_struct_names(func->body.get(), body_sub);
        for (const std::string& name : param_names) {
            if (!name.empty()) { body_sub.locals.insert(name); }
        }
        Type ret = Type::make_void();
        substitute_type(func->return_type, sub, ret);
        std::vector<Type> params;
        bool variadic = func->is_variadic;
        bool expanded_pack = false;

        if (variadic && !func->parameters.empty()) {
            const Type& last = func->parameters.back();
            std::string pack_type_name;
            if (last.is_struct_or_union() && !last.generic_ref) {
                pack_type_name = last.struct_name;
            }
            auto type_pack = sub.type_packs.find(pack_type_name);
            if (!pack_type_name.empty() && type_pack != sub.type_packs.end()) {
                const std::size_t limit = func->parameters.size() - 1;
                variadic = false;
                expanded_pack = true;
                const std::string base = param_names.size() ==
                        func->parameters.size()
                    ? param_names.back() : std::string();
                std::vector<std::string> members;
                members.reserve(type_pack->second.size());

                for (std::size_t i = 0; i < type_pack->second.size(); ++i) {
                    members.push_back(base + "$" + std::to_string(i + 1));
                }

                if (!base.empty()) {
                    body_sub.fixed_pack_members[base] = members;
                }

                for (const Type& p : func->parameters) {
                    Type substituted = Type::make_void();
                    substitute_type(p, sub, substituted);
                    params.push_back(std::move(substituted));
                }
                params.resize(limit);
                param_names.resize(limit);

                for (std::size_t i = 0; i < type_pack->second.size(); ++i) {
                    params.push_back(type_pack->second[i]);
                    param_names.push_back(members[i]);
                }
            }
        }

        if (!expanded_pack) {
            for (const Type& p : func->parameters) {
                Type substituted = Type::make_void();
                substitute_type(p, sub, substituted);
                params.push_back(std::move(substituted));
            }
        }

        auto clone = std::make_unique<FunctionDefinition>(func->location, std::move(ret), name,
            params, param_names, clone_statement(func->body.get(), body_sub));
        clone->is_variadic = variadic;
        clone->is_operator = func->is_operator;
        clone->overloaded_operator = func->overloaded_operator;
        clone->is_conversion_operator = func->is_conversion_operator;
        clone->is_constexpr_function = func->is_constexpr_function;
        clone->is_export = func->is_export;
        clone->reflection_parameter_declarations.push_back(param_names);

        auto generic = generic_definitions_.find(
            sub.instance.generic_name);
        if (generic != generic_definitions_.end() &&
            generic->second.primary != nullptr) {
            for (const std::unique_ptr<TopLevel>& member :
                generic->second.primary->members) {
                const auto* primary_function =
                    dynamic_cast<const FunctionDefinition*>(member.get());
                if (primary_function == nullptr ||
                    primary_function->name != func->name ||
                    primary_function->parameters.size() !=
                        func->parameters.size()) {
                    continue;
                }
                clone->reflection_parameter_declarations.push_back(
                    primary_function->param_names);
                break;
            }
        }

        if (func->is_conversion_operator) {
            Type target = Type::make_void();
            substitute_type(func->conversion_target_type, sub, target);
            clone->conversion_target_type = std::move(target);
        } else {
            clone->conversion_target_type = func->conversion_target_type;
        }

        clone->param_defaults.reserve(func->param_defaults.size());

        for (const auto& default_value : func->param_defaults) {
            if (default_value == nullptr) {
                clone->param_defaults.push_back(nullptr);
            } else {
                clone->param_defaults.push_back(
                    clone_expression(default_value.get(), body_sub));
            }
        }

        return clone;
    }

    std::unique_ptr<SpecialMemberFunction> GenericExpander::clone_special_member(
        const SpecialMemberFunction* member, const Substitution& sub) {
        Substitution body_sub = sub;
        register_local_struct_names(member->body.get(), body_sub);
        if (!member->parameter_name.empty()) {
            body_sub.locals.insert(member->parameter_name);
        }
        auto clone = std::make_unique<SpecialMemberFunction>(member->location, member->kind);
        for (const Type& param : member->parameters) {
            Type substituted = Type::make_void();
            substitute_type(param, sub, substituted);
            clone->parameters.push_back(std::move(substituted));
        }

        clone->parameter_names = member->parameter_names;
        clone->parameter_defaults.reserve(member->parameter_defaults.size());

        for (const auto& default_value : member->parameter_defaults) {
            if (default_value == nullptr) {
                clone->parameter_defaults.push_back(nullptr);
            } else {
                clone->parameter_defaults.push_back(clone_expression(default_value.get(), sub));
            }
        }

        Type source = Type::make_void();
        substitute_type(member->parameter_type, sub, source);
        clone->parameter_type = std::move(source);
        clone->parameter_name = member->parameter_name;
        clone->body = clone_statement(member->body.get(), body_sub);
        return clone;
    }

    std::unique_ptr<StructDefinition> GenericExpander::clone_struct_definition(
        const StructDefinition* def, const Substitution& sub) {
        if (def == nullptr) { return nullptr; }

        std::string name = def->name;
        auto bound = sub.types.find(def->name);

        if (bound != sub.types.end() &&
            bound->second.is_struct_or_union()) {
            name = bound->second.struct_name;
        }

        auto clone = std::make_unique<StructDefinition>(def->location, name,
            std::vector<StructDefinition::Member>{});
        clone->is_union = def->is_union;
        clone->no_ctor = def->no_ctor;
        clone->no_dtor = def->no_dtor;
        clone->no_copy = def->no_copy;
        clone->no_move = def->no_move;
        clone->no_copy_ctor = def->no_copy_ctor;
        clone->no_copy_assign = def->no_copy_assign;
        clone->no_move_ctor = def->no_move_ctor;
        clone->no_move_assign = def->no_move_assign;
        clone->annotations = def->annotations;

        for (const auto& m : def->members) {
            clone->members.push_back(clone_member(m, sub));
        }

        for (const auto& special : def->special_members) {
            clone->special_members.push_back(clone_special_member(special.get(), sub));
        }

        return clone;
    }

    void GenericExpander::register_local_struct_names(const Statement* stmt,
        Substitution& sub) const {
        if (stmt == nullptr) { return; }

        if (auto* def = dynamic_cast<const StructDefinition*>(stmt)) {
            if (sub.types.find(def->name) == sub.types.end() &&
                !sub.instance.generic_name.empty()) {
                const std::string target =
                    instance_identity(sub.instance,
                        sub.instantiated_definition) + "$" + def->name;
                sub.types[def->name] = def->is_union
                    ? Type::make_union(target)
                    : Type::make_struct(target);
            }
            return;
        }

        if (auto* block = dynamic_cast<const Block*>(stmt)) {
            for (const auto& inner : block->statements) {
                register_local_struct_names(inner.get(), sub);
            }
            return;
        }

        if (auto* top_statement =
                dynamic_cast<const TopLevelStatement*>(stmt)) {
            register_local_struct_names(
                top_statement->statement.get(), sub);
            return;
        }

        if (auto* top_block = dynamic_cast<const TopLevelBlock*>(stmt)) {
            for (const auto& item : top_block->items) {
                register_local_struct_names(
                    dynamic_cast<const Statement*>(item.get()), sub);
            }
            return;
        }

        if (auto* if_stmt = dynamic_cast<const IfStatement*>(stmt)) {
            register_local_struct_names(if_stmt->then_block.get(), sub);
            register_local_struct_names(if_stmt->else_block.get(), sub);
            return;
        }

        if (auto* for_stmt = dynamic_cast<const ForStatement*>(stmt)) {
            register_local_struct_names(for_stmt->init.get(), sub);
            register_local_struct_names(for_stmt->body.get(), sub);
            return;
        }

        if (auto* while_stmt = dynamic_cast<const WhileStatement*>(stmt)) {
            register_local_struct_names(while_stmt->body.get(), sub);
            return;
        }

        if (auto* switch_stmt = dynamic_cast<const SwitchCaseStatement*>(stmt)) {
            for (const SwitchCaseStatement::Clause& clause : switch_stmt->clauses) {
                for (const auto& child : clause.statements) {
                    register_local_struct_names(child.get(), sub);
                }
            }
        }
    }

    bool GenericExpander::expand_statement_emit_run(
        const std::vector<const EmitStatement*>& emits, const Substitution& sub,
        std::vector<std::unique_ptr<Statement>>& out) {
        std::string text;
        SourceLocation text_loc;

        auto flush_text = [&]() -> bool {
            if (text.empty()) { return true; }

            std::vector<LineSplice> splices;
            const std::string body_text = splice_line_continuations(text, splices);
            text.clear();

            if (text_contains_compile_time_statement(body_text)) {
                report(text_loc, ErrorCode::CompileTimeConditionOutsideGenericBlock,
                    std::vector<std::string>());
                return false;
            }

            emit_source_pool_.push_back(
                "void __glt_emit_body() {\n" + body_text + "\n}\n");
            std::string& wrapper = emit_source_pool_.back();
            std::string name = "<emit>";
            std::string_view source_view(wrapper);
            std::string_view name_view(name);
            DiagnosticEngine emit_diag;
            Lexer lexer(source_view, name_view, emit_diag);
            Parser parser(lexer, emit_diag, true);
            auto program = parser.parse();
            auto* function = program != nullptr && program->top_levels.size() == 1
                ? dynamic_cast<FunctionDefinition*>(program->top_levels.front().get())
                : nullptr;
            auto* body = function != nullptr
                ? dynamic_cast<Block*>(function->body.get()) : nullptr;

            if (emit_diag.has_errors() || body == nullptr) {
                report(text_loc, ErrorCode::EmitBlockNotExpandable,
                    std::vector<std::string>());
                return false;
            }

            for (const auto& stmt : body->statements) {
                if (!namespaces_.rewrite_new_generated_statement(stmt.get())) {
                    return false;
                }

                auto clone = clone_statement(stmt.get(), sub);

                if (clone == nullptr) {
                    report(stmt->location, ErrorCode::EmitBlockNotExpandable,
                        std::vector<std::string>());
                    return false;
                }

                out.push_back(std::move(clone));
            }

            return true;
        };

        for (const EmitStatement* emit : emits) {
            if (emit == nullptr) { continue; }
            if (!validate_emit_generated_node(emit)) { return false; }

            if (emit->is_block) {
                if (!flush_text()) { return false; }

                for (const auto& node : emit->block_items) {
                    auto* statement = dynamic_cast<Statement*>(node.get());

                    if (statement == nullptr) {
                        report(node != nullptr ? node->location : SourceLocation(),
                            ErrorCode::EmitBlockNotExpandable,
                            std::vector<std::string>());
                        return false;
                    }

                    if (!namespaces_.rewrite_new_generated_statement(statement)) {
                        return false;
                    }

                    auto clone = clone_statement(statement, sub);

                    if (clone == nullptr) {
                        report(statement->location, ErrorCode::EmitBlockNotExpandable,
                            std::vector<std::string>());
                        return false;
                    }

                    out.push_back(std::move(clone));
                }

                continue;
            }

            if (text.empty()) { text_loc = emit->location; }

            for (const auto& piece : emit->pieces) {
                std::string piece_text;

                if (!eval_emit_piece(piece.get(), sub, piece_text)) {
                    report(piece->location, ErrorCode::EmitStringNotConstant,
                        std::vector<std::string>{ AST::expression_text(piece.get()) });
                    return false;
                }

                text += piece_text;
            }
        }

        return flush_text();
    }

}
