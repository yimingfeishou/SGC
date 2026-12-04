#include "type_checker.hpp"
#include "reflection.hpp"

using namespace gallt::AST;

namespace gallt {

    namespace {

        struct AbstractReflection {
            bool recognized = false;
            bool terminal = false;
            AST::Type type;
            ReflectionStateKind state =
                ReflectionStateKind::Invalid;
            std::string property;
        };

        AST::Type direct_property_type(
            std::string_view property) {
            if (property == "array_length" ||
                property == "field_count" ||
                property == "parameter_count" ||
                property == "argument_count") {
                return AST::Type::make_int();
            }
            return AST::Type::make_string();
        }

    }

    std::optional<AST::ReflectTargetKind>
        TypeChecker::reflection_target_kind(
            const AST::ReflectExpression* reflection) const {
        if (reflection == nullptr) {
            return std::nullopt;
        }
        if (reflection->target_kind !=
            ReflectTargetKind::Unresolved) {
            return reflection->target_kind;
        }
        if (!reflection->has_type_target) {
            return reflection->target_expression != nullptr
                ? std::optional<ReflectTargetKind>(
                    ReflectTargetKind::Expression)
                : std::nullopt;
        }
        if (reflection->target_expression == nullptr) {
            return ReflectTargetKind::Type;
        }

        const AST::Type& candidate = reflection->target_type;
        const AST::Expression* target =
            reflection_target_primary(
                reflection->target_expression.get());

        if (auto* primary =
            dynamic_cast<const AST::PrimaryExpression*>(target)) {
            if (primary->kind ==
                PrimaryExpression::Kind::Identifier) {
                const Symbol* symbol =
                    sym_table_.lookup(primary->identifier);
                if (symbol != nullptr) {
                    return symbol->kind == SymbolKind::Struct
                        ? ReflectTargetKind::Type
                        : ReflectTargetKind::Expression;
                }
            } else if (primary->kind ==
                PrimaryExpression::Kind::QualifiedName) {
                return ReflectTargetKind::Type;
            }
        }

        if (reflection_type_candidate_is_intrinsic(candidate)) {
            return ReflectTargetKind::Type;
        }
        if (get_struct_definition(candidate.struct_name) !=
            nullptr) {
            return ReflectTargetKind::Type;
        }
        return ReflectTargetKind::Expression;
    }

    bool TypeChecker::reflection_operand_type(
        const Expression* receiver, AST::Type& out) {
        if (receiver == nullptr) {
            return false;
        }

        auto known = reflection_values_.find(receiver);
        if (known != reflection_values_.end()) {
            out = known->second;
            return true;
        }

        ReflectionEvaluation evaluated;
        if (!evaluate_reflection_expression(receiver, evaluated) ||
            evaluated.error != ReflectionPropertyError::None ||
            evaluated.has_value ||
            evaluated.state != ReflectionStateKind::Type) {
            return false;
        }
        out = evaluated.type;
        return true;
    }

    bool TypeChecker::evaluate_reflection_expression(
        const Expression* expression, ReflectionEvaluation& out) {
        if (expression == nullptr) {
            return false;
        }

        auto known_type = reflection_values_.find(expression);
        if (known_type != reflection_values_.end()) {
            out = reflection_type_state(known_type->second);
            return true;
        }

        if (auto* reflection =
            dynamic_cast<const ReflectExpression*>(expression)) {
            const std::optional<ReflectTargetKind> target_kind =
                reflection_target_kind(reflection);
            if (target_kind == ReflectTargetKind::Type &&
                reflection->has_type_target) {
                AST::Type target = reflection->target_type;
                bind_struct_type_identity(target,
                    current_function_ != nullptr
                    ? current_function_->owning_struct
                    : nullptr);
                out = reflection_type_state(target);
                return true;
            }
            if (target_kind != ReflectTargetKind::Expression ||
                reflection->target_expression == nullptr) {
                return false;
            }
            AST::Type target = check_expression(
                reflection->target_expression.get());
            if (target.is_error()) {
                return false;
            }
            bind_struct_type_identity(target,
                current_function_ != nullptr
                ? current_function_->owning_struct
                : nullptr);
            out = reflection_type_state(target);
            return true;
        }

        if (auto* primary =
            dynamic_cast<const PrimaryExpression*>(expression)) {
            if (primary->kind != PrimaryExpression::Kind::Identifier) {
                return false;
            }
            for (auto scope = constexpr_values_.rbegin();
                scope != constexpr_values_.rend(); ++scope) {
                auto found = scope->find(primary->identifier);
                if (found == scope->end()) {
                    continue;
                }
                if (found->second.type.kind != TypeKind::Reflect ||
                    found->second.reflected_type == nullptr) {
                    return false;
                }
                out = reflection_type_state(
                    *found->second.reflected_type);
                return true;
            }
            return false;
        }

        if (auto* call =
            dynamic_cast<const PostfixExpression*>(expression)) {
            if (call->op ==
                PostfixExpression::Operator::FunctionCall) {
                auto found = constexpr_calls_.find(call);
                if (found == constexpr_calls_.end()) {
                    check_expression(const_cast<PostfixExpression*>(call));
                    found = constexpr_calls_.find(call);
                }
                if (found == constexpr_calls_.end() ||
                    found->second.type.kind != TypeKind::Reflect ||
                    found->second.reflected_type == nullptr) {
                    return false;
                }
                out = reflection_type_state(
                    *found->second.reflected_type);
                return true;
            }

            ReflectionEvaluation base;
            if (!evaluate_reflection_expression(
                call->base.get(), base)) {
                return false;
            }
            if (call->op == PostfixExpression::Operator::Dot) {
                out = reflection_apply_property(base,
                    call->member_name,
                    [this](const AST::Type& type) {
                        return reflection_struct(type);
                    });
                return true;
            }
            if (call->op ==
                PostfixExpression::Operator::Subscript) {
                ReflectionPropertyError index_error =
                    ReflectionPropertyError::None;
                const ReflectionIndexValue index =
                    evaluate_reflection_index(
                        call->subscript_expr.get(), index_error);
                if (index_error != ReflectionPropertyError::None) {
                    out = base;
                    out.error = index_error;
                    out.query = call->member_name;
                    return true;
                }
                out = reflection_apply_index(base, index,
                    [this](const AST::Type& type) {
                        return reflection_struct(type);
                    });
                return true;
            }
        }

        return false;
    }

    ReflectionIndexValue TypeChecker::evaluate_reflection_index(
        AST::Expression* expression,
        ReflectionPropertyError& error) {
        ReflectionIndexValue index;
        error = ReflectionPropertyError::None;
        if (expression == nullptr) {
            error = ReflectionPropertyError::IndexNotConstant;
            return index;
        }

        AST::Type type = check_expression(expression);
        if (type.is_error()) {
            error = ReflectionPropertyError::IndexNotConstant;
            return index;
        }
        if (type.is_integer()) {
            std::optional<long long> value =
                evaluate_const_integer_expression(expression);
            if (!value.has_value()) {
                error = ReflectionPropertyError::IndexNotConstant;
                return index;
            }
            index.kind = ReflectionIndexKind::Integer;
            index.integer_value = *value;
            return index;
        }
        if (type.kind == TypeKind::String) {
            ConstexprValue value;
            if (!evaluate_constexpr_expression(expression, value) ||
                value.type.kind != TypeKind::String) {
                error = ReflectionPropertyError::IndexNotConstant;
                return index;
            }
            index.kind = ReflectionIndexKind::String;
            index.string_value = value.string_value;
            return index;
        }

        error = ReflectionPropertyError::IndexNotConstant;
        return index;
    }

    const StructDefinition* TypeChecker::reflection_struct(
        const AST::Type& type) const {
        const AST::Type& underlying =
            reflection_underlying_type(type);
        if (underlying.resolved_struct != nullptr) {
            return underlying.resolved_struct;
        }
        return get_struct_definition(underlying.struct_name);
    }

    void TypeChecker::report_reflection_error(
        const ReflectionEvaluation& result,
        SourceLocation loc, const AST::Expression* index) {
        const std::string query = result.query.empty()
            ? result.property : result.query;
        const std::string reflected = !result.reflected_type.empty()
            ? result.reflected_type
            : result.type.to_reflection_string();
        const std::string category = !result.category.empty()
            ? result.category
            : reflection_category(result.type);

        switch (result.error) {
        case ReflectionPropertyError::None:
            return;
        case ReflectionPropertyError::Unknown:
            report_error_template(loc,
                ErrorCode::UnknownCompileTimeProperty,
                { query });
            return;
        case ReflectionPropertyError::UnknownStructure:
            report_error_template(loc,
                ErrorCode::UnknownReflectionStructureQuery,
                { query });
            return;
        case ReflectionPropertyError::FieldNotFound:
            report_error_template(loc,
                ErrorCode::ReflectionFieldNotFound,
                { result.selected_name, reflected });
            return;
        case ReflectionPropertyError::Incomplete:
            report_error_template(loc,
                ErrorCode::ReflectionStructureQueryIncomplete,
                { query });
            return;
        case ReflectionPropertyError::IndexRequired:
        case ReflectionPropertyError::IndexNotConstant:
            report_error_template(loc,
                ErrorCode::ReflectionSubscriptNotConstant,
                { index != nullptr
                    ? expression_display_name(index)
                    : query });
            return;
        case ReflectionPropertyError::IndexOutOfRange:
            report_error_template(loc,
                ErrorCode::ReflectionSubscriptOutOfRange,
                { index != nullptr
                    ? expression_display_name(index)
                    : std::string("-1"),
                  query,
                  std::to_string(result.count) });
            return;
        case ReflectionPropertyError::MissingType:
        case ReflectionPropertyError::NotApplicable:
            report_error_template(loc,
                ErrorCode::ReflectionQueryNotApplicable,
                { query, reflected, category });
            return;
        case ReflectionPropertyError::ParameterNameUnstable:
            report_error_template(loc,
                ErrorCode::ReflectionParameterNameUnstable,
                { !result.function_name.empty()
                    ? result.function_name : reflected,
                  std::to_string(result.index) });
            return;
        }
    }

    AST::Type TypeChecker::check_reflection_postfix(
        PostfixExpression* expr, bool& handled) {
        handled = false;
        if (expr == nullptr) {
            return AST::Type::make_void();
        }

        if (expr->op ==
            PostfixExpression::Operator::FunctionCall) {
            auto* member =
                dynamic_cast<PostfixExpression*>(expr->base.get());
            if (member != nullptr &&
                member->op == PostfixExpression::Operator::Dot) {
                ReflectionEvaluation receiver;
                if (evaluate_reflection_expression(
                    member->base.get(), receiver) &&
                    receiver.error == ReflectionPropertyError::None &&
                    !receiver.has_value &&
                    receiver.state == ReflectionStateKind::Type) {
                    std::unique_ptr<Expression> argument =
                        std::move(member->base);
                    const SourceLocation location = member->location;
                    const std::string name = member->member_name;
                    expr->base = std::make_unique<PrimaryExpression>(
                        location, name);
                    expr->arguments.insert(expr->arguments.begin(),
                        std::move(argument));
                    return AST::Type::make_void();
                }
            }
            return AST::Type::make_void();
        }

        if (expr->op != PostfixExpression::Operator::Dot &&
            expr->op != PostfixExpression::Operator::Subscript) {
            return AST::Type::make_void();
        }

        ReflectionEvaluation result;
        if (!evaluate_reflection_expression(expr, result)) {
            std::function<bool(const Expression*,
                AbstractReflection&)> infer;
            infer = [&](const Expression* expression,
                AbstractReflection& output) -> bool {
                if (expression == nullptr) {
                    return false;
                }
                auto known =
                    expression_types_.find(expression);
                if (known != expression_types_.end() &&
                    known->second.kind == TypeKind::Reflect) {
                    output.recognized = true;
                    output.state = ReflectionStateKind::Type;
                    output.type = known->second;
                    return true;
                }
                if (dynamic_cast<const ReflectExpression*>(
                    expression) != nullptr) {
                    output.recognized = true;
                    output.state = ReflectionStateKind::Type;
                    output.type = AST::Type::make_reflect();
                    return true;
                }
                if (auto* primary =
                    dynamic_cast<const PrimaryExpression*>(
                        expression)) {
                    if (primary->kind !=
                        PrimaryExpression::Kind::Identifier) {
                        return false;
                    }
                    Symbol* symbol = sym_table_.lookup(
                        primary->identifier);
                    if (symbol == nullptr ||
                        symbol->type.kind != TypeKind::Reflect) {
                        return false;
                    }
                    output.recognized = true;
                    output.state = ReflectionStateKind::Type;
                    output.type = symbol->type;
                    return true;
                }
                auto* post =
                    dynamic_cast<const PostfixExpression*>(
                        expression);
                if (post == nullptr ||
                    (post->op !=
                        PostfixExpression::Operator::Dot &&
                        post->op !=
                        PostfixExpression::Operator::Subscript)) {
                    return false;
                }
                AbstractReflection base;
                if (!infer(post->base.get(), base)) {
                    return false;
                }
                if (base.state == ReflectionStateKind::Invalid &&
                    base.terminal &&
                    base.type.kind == TypeKind::Reflect) {
                    base.state = ReflectionStateKind::Type;
                    base.terminal = false;
                }
                output = base;
                output.terminal = false;
                if (post->op ==
                    PostfixExpression::Operator::Subscript) {
                    switch (base.state) {
                    case ReflectionStateKind::IndexedProperty:
                        output.state =
                            ReflectionStateKind::Invalid;
                        output.terminal = true;
                        output.type =
                            direct_property_type(base.property);
                        return true;
                    case ReflectionStateKind::FieldSelector:
                        output.state =
                            ReflectionStateKind::Field;
                        return true;
                    case ReflectionStateKind::ParameterSelector:
                        output.state =
                            ReflectionStateKind::Parameter;
                        return true;
                    case ReflectionStateKind::ArgumentSelector:
                        output.state =
                            ReflectionStateKind::Argument;
                        return true;
                    default:
                        return false;
                    }
                }

                const std::string& property =
                    post->member_name;
                if (base.state == ReflectionStateKind::Type) {
                    if (property == "structure") {
                        output.state =
                            ReflectionStateKind::Structure;
                        return true;
                    }
                    if (reflection_property_is_indexed(
                        property)) {
                        output.state =
                            ReflectionStateKind::IndexedProperty;
                        output.property = property;
                        return true;
                    }
                    output.state =
                        ReflectionStateKind::Invalid;
                    output.terminal = true;
                    output.type =
                        direct_property_type(property);
                    return true;
                }
                if (base.state ==
                    ReflectionStateKind::Structure) {
                    if (property == "field") {
                        output.state =
                            ReflectionStateKind::FieldSelector;
                        return true;
                    }
                    if (property == "parameter") {
                        output.state =
                            ReflectionStateKind::ParameterSelector;
                        return true;
                    }
                    if (property == "argument") {
                        output.state =
                            ReflectionStateKind::ArgumentSelector;
                        return true;
                    }
                    if (property == "element" ||
                        property == "pointee" ||
                        property == "result" ||
                        property == "underlying") {
                        output.state =
                            ReflectionStateKind::Invalid;
                        output.terminal = true;
                        output.type =
                            AST::Type::make_reflect();
                        return true;
                    }
                    return true;
                }
                if (base.state ==
                    ReflectionStateKind::Field) {
                    output.state =
                        ReflectionStateKind::Invalid;
                    output.terminal = true;
                    output.type = property == "type"
                        ? AST::Type::make_reflect()
                        : AST::Type::make_string();
                    return true;
                }
                if (base.state ==
                    ReflectionStateKind::Parameter) {
                    output.state =
                        ReflectionStateKind::Invalid;
                    output.terminal = true;
                    output.type = property == "type"
                        ? AST::Type::make_reflect()
                        : (property == "has_stable_name"
                            ? AST::Type::make_bool()
                            : AST::Type::make_string());
                    return true;
                }
                if (base.state ==
                    ReflectionStateKind::Argument) {
                    output.state =
                        ReflectionStateKind::Invalid;
                    output.terminal = true;
                    output.type = property == "type"
                        ? AST::Type::make_reflect()
                        : AST::Type::make_string();
                    return true;
                }
                return false;
            };

            AbstractReflection abstract;
            if (!infer(expr, abstract) ||
                !abstract.recognized) {
                const PostfixExpression* property = expr;
                const Expression* receiver = expr->base.get();
                if (expr->op ==
                    PostfixExpression::Operator::Subscript) {
                    property = dynamic_cast<
                        const PostfixExpression*>(
                            expr->base.get());
                    if (property != nullptr &&
                        property->op ==
                            PostfixExpression::Operator::Dot) {
                        receiver = property->base.get();
                    } else {
                        property = nullptr;
                    }
                }
                if (property != nullptr &&
                    reflection_property_name(
                        property->member_name)) {
                    AST::Type receiver_type =
                        check_expression(
                            const_cast<Expression*>(receiver));
                    if (!receiver_type.is_error() &&
                        receiver_type.kind != TypeKind::Reflect &&
                        receiver_type.kind != TypeKind::Struct) {
                        report_error_template(expr->location,
                            ErrorCode::ReflectionOperandNotReflect,
                            { property->member_name,
                              receiver_type.to_string() });
                        handled = true;
                        return AST::Type::make_error();
                    }
                }
                return AST::Type::make_void();
            }
            handled = true;
            if (abstract.terminal) {
                return abstract.type;
            }
            ReflectionEvaluation incomplete;
            incomplete.error =
                ReflectionPropertyError::Incomplete;
            incomplete.query =
                expr->op == PostfixExpression::Operator::Dot
                ? expr->member_name : std::string("structure");
            report_reflection_error(
                incomplete, expr->location, nullptr);
            return AST::Type::make_error();
        }
        handled = true;

        if (result.error != ReflectionPropertyError::None) {
            report_reflection_error(result, expr->location,
                expr->op == PostfixExpression::Operator::Subscript
                ? expr->subscript_expr.get() : nullptr);
            return AST::Type::make_error();
        }

        if (result.has_value) {
            ConstexprValue value;
            if (result.value.type.kind == TypeKind::String) {
                value = ConstexprValue::make_string(
                    result.value.string_value);
            } else if (result.value.type.kind == TypeKind::Bool) {
                value = ConstexprValue::make_bool(
                    result.value.integer_value != 0);
            } else {
                value = ConstexprValue::make_integer(
                    result.value.integer_value, Type::make_int());
            }
            reflection_properties_[expr] = value;
            return result.value.type;
        }

        if (result.state == ReflectionStateKind::Type) {
            reflection_values_[expr] = result.type;
            return AST::Type::make_reflect();
        }

        result.error = ReflectionPropertyError::Incomplete;
        result.query = expr->op ==
            PostfixExpression::Operator::Dot
            ? expr->member_name : std::string("structure");
        report_reflection_error(result, expr->location,
            expr->op == PostfixExpression::Operator::Subscript
            ? expr->subscript_expr.get() : nullptr);
        return AST::Type::make_error();
    }

}
