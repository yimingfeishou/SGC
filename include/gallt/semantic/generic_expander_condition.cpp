#include "generic_expander.hpp"
#include "generic_expander_detail.hpp"
#include "reflection.hpp"
#include "type_checker_detail.hpp"
#include "../parser/ast_visitor.hpp"
#include "constant_folding.hpp"
#include "../lexer/lexer.hpp"
#include "../parser/parser.hpp"
#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstdio>
#include <functional>
#include <map>
#include <set>

using namespace gallt::AST;

namespace gallt {
    using namespace generic_expander_detail;
    using namespace type_checker_detail;

    bool GenericExpander::is_bool_property_name(
        const std::string& property) const {
        static constexpr std::array<std::string_view, 32> kProperties = {
            "is_integer",
            "is_floating_point",
            "is_float",
            "is_double",
            "is_char",
            "is_bool",
            "is_struct",
            "is_string",
            "is_pointer",
            "is_array",
            "is_const",
            "is_scalar",
            "is_aggregate",
            "is_constructed",
            "is_special",
            "is_trivial",
            "is_trivially_construct",
            "is_trivially_destruct",
            "is_trivially_copy",
            "is_trivially_move",
            "is_trivially_assign",
            "is_same",
            "is_convertible",
            "has_member",
            "has_noctor",
            "has_nodtor",
            "has_nocopy",
            "has_nocopyctor",
            "has_nocopyassign",
            "has_nomove",
            "has_nomovector",
            "has_nomoveassign",
        };
        return std::find(kProperties.begin(), kProperties.end(),
            property) != kProperties.end();
    }

    bool GenericExpander::eval_bool_property(const Expression* receiver,
        const std::string& property,
        const std::vector<const Expression*>& args,
        const Substitution& sub, bool& out) {
        BoolPropertyCall call;
        if (!prepare_bool_property(receiver, property, args, sub, call)) {
            return false;
        }
        return evaluate_bool_property(call, out);
    }

    bool GenericExpander::prepare_bool_property(
        const Expression* receiver, const std::string& property,
        const std::vector<const Expression*>& args,
        const Substitution& sub, BoolPropertyCall& out) {
        out = BoolPropertyCall{};
        out.property = property;
        if (receiver == nullptr) { return false; }

        const auto* primary =
            dynamic_cast<const PrimaryExpression*>(receiver);
        std::string parameter;
        AST::Type type;
        bool is_type_param = false;

        const auto* projected =
            dynamic_cast<const PostfixExpression*>(receiver);
        std::string projected_pack_name;
        if (projected != nullptr &&
            (projected->op == PostfixExpression::Operator::Subscript ||
                (projected->op == PostfixExpression::Operator::Dot &&
                    (projected->member_name == "first" ||
                        projected->member_name == "last"))) &&
            pack_identifier_name(
                projected->base.get(), projected_pack_name) &&
            sub.const_packs.find(projected_pack_name) !=
                sub.const_packs.end()) {
            report(receiver->location,
                ErrorCode::CompileTimePropertyNotApplicable,
                std::vector<std::string>{
                    property, projected_pack_name });
            return false;
        }

        if (primary != nullptr &&
            primary->kind == PrimaryExpression::Kind::Identifier) {
            parameter = primary->identifier;
            is_type_param =
                sub.types.find(parameter) != sub.types.end();

            if (is_pack_name(sub, parameter)) {
                if (property != "empty") { return false; }
                const auto type_pack = sub.type_packs.find(parameter);
                const auto const_pack = sub.const_packs.find(parameter);
                out.receiver_name = parameter;
                out.receiver_is_pack = true;
                if (type_pack != sub.type_packs.end()) {
                    out.pack_empty = type_pack->second.empty();
                    return true;
                }
                if (const_pack != sub.const_packs.end()) {
                    out.pack_empty = const_pack->second.empty();
                    return true;
                }
                return false;
            }

            const bool is_constant_param =
                sub.constant_types.find(parameter) !=
                    sub.constant_types.end();
            if (!is_type_param && !is_constant_param) {
                return false;
            }
            if (!param_type_of(parameter, sub, type)) {
                return false;
            }
        } else {
            if (!property_receiver_type(
                receiver, sub, type, parameter)) {
                return false;
            }

            const auto* access =
                dynamic_cast<const PostfixExpression*>(receiver);
            std::string pack_name;
            if (access != nullptr &&
                (access->op == PostfixExpression::Operator::Subscript ||
                    (access->op == PostfixExpression::Operator::Dot &&
                        (access->member_name == "first" ||
                            access->member_name == "last"))) &&
                pack_identifier_name(access->base.get(), pack_name) &&
                sub.type_packs.find(pack_name) != sub.type_packs.end()) {
                is_type_param = true;
            }
        }

        out.receiver_name = parameter;
        out.receiver_type = std::move(type);
        out.receiver_is_type = is_type_param;

        if (property == "is_same" || property == "is_convertible" ||
            property == "has_member") {
            if (!is_type_param) {
                report(receiver->location,
                    ErrorCode::CompileTimePropertyNotApplicable,
                    std::vector<std::string>{ property, parameter });
                return false;
            }
            if (args.empty()) {
                report(receiver->location,
                    ErrorCode::CompileTimePropertyArgCountMismatch,
                    std::vector<std::string>{
                        property, "1", "0" });
                return false;
            }
            if (property == "has_member") {
                out.member_arguments.reserve(args.size());
                for (std::size_t i = 0; i < args.size(); ++i) {
                    const std::size_t errors_before =
                        diag_.error_count();
                    std::string member_name;
                    if (!constexpr_string_value(
                        args[i], sub, member_name)) {
                        if (diag_.error_count() == errors_before) {
                            report(receiver->location,
                                ErrorCode::CompileTimePropertyArgNotString,
                                std::vector<std::string>{
                                    std::to_string(i + 1), property });
                        }
                        return false;
                    }
                    out.member_arguments.push_back(
                        std::move(member_name));
                }
                return true;
            }

            out.type_arguments.reserve(args.size());
            for (const Expression* argument : args) {
                AST::Type argument_type;
                if (!property_argument_type(
                    argument, sub, argument_type)) {
                    return false;
                }
                out.type_arguments.push_back(
                    std::move(argument_type));
            }
            return true;
        }

        const bool type_property = property == "is_integer" ||
            property == "is_floating_point" ||
            property == "is_float" || property == "is_double" ||
            property == "is_char" || property == "is_bool" ||
            property == "is_struct" || property == "is_string" ||
            property == "is_pointer" || property == "is_array" ||
            property == "is_scalar" || property == "is_aggregate" ||
            property == "is_const" ||
            property == "is_constructed" || property == "is_special" ||
            property == "is_trivial" ||
            property == "is_trivially_construct" ||
            property == "is_trivially_destruct" ||
            property == "is_trivially_copy" ||
            property == "is_trivially_move" ||
            property == "is_trivially_assign";
        if (type_property && !is_type_param) {
            report(receiver->location,
                ErrorCode::CompileTimePropertyNotApplicable,
                std::vector<std::string>{ property, parameter });
            return false;
        }

        if (property == "has_noctor" || property == "has_nodtor" ||
            property == "has_nocopy" || property == "has_nocopyctor" ||
            property == "has_nocopyassign" || property == "has_nomove" ||
            property == "has_nomovector" ||
            property == "has_nomoveassign") {
            if (!is_type_param) {
                report(receiver->location,
                    ErrorCode::CompileTimePropertyNotApplicable,
                    std::vector<std::string>{ property, parameter });
                return false;
            }
            if (!args.empty()) {
                report(receiver->location,
                    ErrorCode::CompileTimePropertyArgCountMismatch,
                    std::vector<std::string>{ property, "0",
                        std::to_string(args.size()) });
                return false;
            }
        }

        return is_bool_property_name(property);
    }

    bool GenericExpander::evaluate_bool_property(
        const BoolPropertyCall& call, bool& out) const {
        const std::string& property = call.property;
        const AST::Type& type = call.receiver_type;

        if (call.receiver_is_pack) {
            if (property != "empty") { return false; }
            out = call.pack_empty;
            return true;
        }

        const StructDefinitionLookup struct_lookup =
            [this](const AST::Type& candidate)
                -> const AST::StructDefinition* {
            return lookup_struct_definition(candidate);
        };

        if (property == "is_same" || property == "is_convertible" ||
            property == "has_member") {
            if (property == "has_member") {
                const StructDefinition* def =
                    struct_definition_for(type, struct_lookup);
                if (def == nullptr) {
                    out = false;
                    return true;
                }
                for (const std::string& member_name :
                    call.member_arguments) {
                    if (struct_member_for(type, member_name,
                        struct_lookup) == nullptr) {
                        out = false;
                        return true;
                    }
                }
                out = true;
                return true;
            }
            for (const AST::Type& arg_type : call.type_arguments) {
                if (property == "is_same") {
                    if (!(type == arg_type)) { out = false; return true; }
                } else {
                    if (!implicitly_convertible(type, arg_type)) {
                        out = false;
                        return true;
                    }
                }
            }
            out = true;
            return true;
        }

        auto matches = [&](TypeKind kind) { out = (type.kind == kind); return true; };

        auto struct_definition = [&](const AST::Type& candidate)
            -> const AST::StructDefinition* {
            return struct_definition_for(candidate, struct_lookup);
        };
        if (property == "has_noctor" || property == "has_nodtor" ||
            property == "has_nocopy" || property == "has_nocopyctor" ||
            property == "has_nocopyassign" || property == "has_nomove" ||
            property == "has_nomovector" || property == "has_nomoveassign") {
            const AST::StructDefinition* definition =
                struct_definition(type);
            if (definition == nullptr) {
                out = false;
                return true;
            }
            if (property == "has_noctor") {
                out = definition->no_ctor;
            } else if (property == "has_nodtor") {
                out = definition->no_dtor;
            } else if (property == "has_nocopy") {
                out = definition->no_copy;
            } else if (property == "has_nocopyctor") {
                out = definition->no_copy_ctor;
            } else if (property == "has_nocopyassign") {
                out = definition->no_copy_assign;
            } else if (property == "has_nomove") {
                out = definition->no_move;
            } else if (property == "has_nomovector") {
                out = definition->no_move_ctor;
            } else {
                out = definition->no_move_assign;
            }
            return true;
        }
        auto is_constructed = [&](const AST::Type& candidate) {
            const AST::StructDefinition* definition =
                struct_definition(candidate);
            if (definition == nullptr) { return false; }
            if (!definition->constructor_names.empty()) { return true; }
            for (const auto& member : definition->special_members) {
                if (member != nullptr &&
                    member->kind ==
                        AST::SpecialMemberFunction::Kind::Constructor) {
                    return true;
                }
            }
            return false;
        };
        enum class TrivialOperation {
            Construct,
            Destruct,
            Copy,
            Move,
            Assign
        };
        auto has_special_member = [&](const AST::StructDefinition* definition,
            AST::SpecialMemberFunction::Kind kind) {
            for (const auto& member : definition->special_members) {
                if (member != nullptr && member->kind == kind) {
                    return true;
                }
            }
            return false;
        };
        std::unordered_set<const AST::StructDefinition*> active_structs;
        std::function<bool(const AST::Type&, TrivialOperation)> is_trivially =
            [&](const AST::Type& candidate, TrivialOperation operation) -> bool {
            if (candidate.is_scalar()) {
                return true;
            }
            if (candidate.kind == TypeKind::Function) { return false; }
            if (candidate.kind == TypeKind::File) { return true; }
            if (candidate.kind == TypeKind::Array) {
                return candidate.element_type &&
                    is_trivially(*candidate.element_type, operation);
            }
            if (candidate.kind != TypeKind::Struct) { return false; }
            const AST::StructDefinition* definition =
                struct_definition(candidate);
            if (definition == nullptr) {
                return false;
            }
            switch (operation) {
            case TrivialOperation::Construct:
                if (definition->no_ctor ||
                    is_constructed(candidate) ||
                    has_special_member(definition,
                        AST::SpecialMemberFunction::Kind::Constructor)) {
                    return false;
                }
                for (const auto& member : definition->members) {
                    if (member.initializer != nullptr) {
                        return false;
                    }
                }
                break;
            case TrivialOperation::Destruct:
                if (definition->no_dtor ||
                    has_special_member(definition,
                        AST::SpecialMemberFunction::Kind::Destructor)) {
                    return false;
                }
                break;
            case TrivialOperation::Copy:
                if (definition->no_copy ||
                    definition->no_copy_ctor ||
                    has_special_member(definition,
                        AST::SpecialMemberFunction::Kind::CopyConstructor)) {
                    return false;
                }
                break;
            case TrivialOperation::Move:
                if (definition->no_move ||
                    definition->no_move_ctor ||
                    has_special_member(definition,
                        AST::SpecialMemberFunction::Kind::MoveConstructor)) {
                    return false;
                }
                break;
            case TrivialOperation::Assign:
                if (definition->no_copy ||
                    definition->no_copy_assign ||
                    definition->no_move ||
                    definition->no_move_assign ||
                    has_special_member(definition,
                        AST::SpecialMemberFunction::Kind::CopyAssignment) ||
                    has_special_member(definition,
                        AST::SpecialMemberFunction::Kind::MoveAssignment)) {
                    return false;
                }
                break;
            }
            if (!active_structs.insert(definition).second) {
                return false;
            }
            for (const auto& member : definition->members) {
                if (!is_trivially(member.type, operation)) {
                    active_structs.erase(definition);
                    return false;
                }
            }
            active_structs.erase(definition);
            return true;
        };

        if (property == "is_integer") {
            out = type.kind == TypeKind::Int ||
                type.kind == TypeKind::Lint ||
                type.kind == TypeKind::Sint ||
                type.kind == TypeKind::Uint ||
                type.kind == TypeKind::Luint ||
                type.kind == TypeKind::Suint;
            return true;
        }

        if (property == "is_floating_point") {
            out = type.is_floating();
            return true;
        }
        if (property == "is_float") { return matches(TypeKind::Float); }
        if (property == "is_double") { return matches(TypeKind::Double); }
        if (property == "is_char") { return matches(TypeKind::Char); }
        if (property == "is_bool") { return matches(TypeKind::Bool); }
        if (property == "is_struct") { return matches(TypeKind::Struct); }
        if (property == "is_string") { return matches(TypeKind::String); }
        if (property == "is_pointer") {
            out = type.kind == TypeKind::Pointer ||
                type.is_function_pointer();
            return true;
        }
        if (property == "is_array") { return matches(TypeKind::Array); }
        if (property == "is_const") {
            out = type.is_const;
            return true;
        }
        if (property == "is_scalar") {
            out = type.is_scalar();
            return true;
        }
        if (property == "is_aggregate") {
            out = type.kind == TypeKind::Array ||
                type.kind == TypeKind::Struct;
            return true;
        }
        if (property == "is_constructed") {
            out = is_constructed(type);
            return true;
        }
        if (property == "is_special") {
            out = type.kind == TypeKind::String ||
                type.kind == TypeKind::File ||
                type.kind == TypeKind::Void ||
                type.is_plain_function();
            return true;
        }
        if (property == "is_trivially_construct") {
            out = is_trivially(type, TrivialOperation::Construct);
            return true;
        }
        if (property == "is_trivially_destruct") {
            out = is_trivially(type, TrivialOperation::Destruct);
            return true;
        }
        if (property == "is_trivially_copy") {
            out = is_trivially(type, TrivialOperation::Copy);
            return true;
        }
        if (property == "is_trivially_move") {
            out = is_trivially(type, TrivialOperation::Move);
            return true;
        }
        if (property == "is_trivially_assign") {
            out = is_trivially(type, TrivialOperation::Assign);
            return true;
        }
        if (property == "is_trivial") {
            out = is_trivially(type, TrivialOperation::Construct) &&
                is_trivially(type, TrivialOperation::Destruct) &&
                is_trivially(type, TrivialOperation::Copy) &&
                is_trivially(type, TrivialOperation::Move) &&
                is_trivially(type, TrivialOperation::Assign);
            return true;
        }
        return false;
    }

    bool GenericExpander::eval_integer_condition_value(const Expression* expr,
        const Substitution& sub, long long& out) {
        if (expr == nullptr) { return false; }

        if (auto* post = dynamic_cast<const PostfixExpression*>(expr)) {
            const std::size_t errors_before = diag_.error_count();
            std::unique_ptr<Expression> reflected =
                rewrite_reflection_property(post, sub);
            if (reflected != nullptr) {
                if (diag_.error_count() != errors_before) {
                    return false;
                }
                ConstantValue value;
                if (!evaluate_constant_with_members(
                    reflected.get(), sub, value) ||
                    value.is_float || value.is_string) {
                    return false;
                }
                out = value.int_value;
                return true;
            }

            std::string pack_name;

            if (post->op == PostfixExpression::Operator::Dot &&
                pack_identifier_name(post->base.get(), pack_name) &&
                is_pack_name(sub, pack_name)) {
                auto type_pack = sub.type_packs.find(pack_name);
                auto const_pack = sub.const_packs.find(pack_name);
                std::size_t length = 0;

                if (type_pack != sub.type_packs.end()) {
                    length = type_pack->second.size();
                } else if (const_pack != sub.const_packs.end()) {
                    length = const_pack->second.size();
                } else {
                    return false;
                }

                if (post->member_name == "length") {
                    out = static_cast<long long>(length);
                    return true;
                }
                if (post->member_name == "empty") {
                    out = length == 0 ? 1LL : 0LL;
                    return true;
                }
            }

            if (post->op == PostfixExpression::Operator::FunctionCall) {
                ConstexprValue interpreted;
                if (evaluate_constexpr_call(post, sub, interpreted) &&
                    !interpreted.type.is_floating()) {
                    out = interpreted.as_integer();
                    return true;
                }
            }

            return false;
        }

        ConstantValue value;

        if (!evaluate_constant_with_members(expr, sub, value)) { return false; }
        if (value.is_float || value.is_string) { return false; }
        out = value.int_value;
        return true;
    }

    bool GenericExpander::eval_compile_time_condition(const Expression* expr,
        const Substitution& sub, bool& out) {
        if (expr == nullptr) { return false; }
        if (auto* e = dynamic_cast<const UnaryExpression*>(expr)) {
            if (e->op == UnaryExpression::Operator::LogicalNot) {
                bool inner = false;
                if (!eval_compile_time_condition(e->operand.get(), sub, inner)) { return false; }
                out = !inner;
                return true;
            }
            return false;
        }

        if (auto* e = dynamic_cast<const LogicalAndExpression*>(expr)) {
            bool left = false;
            if (!eval_compile_time_condition(e->left.get(), sub, left)) { return false; }
            if (!left) {
                out = false;
                return true;
            }

            bool right = false;
            if (!eval_compile_time_condition(e->right.get(), sub, right)) {
                return false;
            }

            out = right;
            return true;
        }

        if (auto* e = dynamic_cast<const LogicalOrExpression*>(expr)) {
            bool left = false;
            if (!eval_compile_time_condition(e->left.get(), sub, left)) { return false; }
            if (left) {
                out = true;
                return true;
            }

            bool right = false;
            if (!eval_compile_time_condition(e->right.get(), sub, right)) {
                return false;
            }

            out = right;
            return true;
        }

        if (auto* e = dynamic_cast<const ConditionalExpression*>(expr)) {
            bool condition = false;

            if (!eval_compile_time_condition(e->condition.get(), sub, condition)) {
                return false;
            }

            return eval_compile_time_condition(
                condition ? e->then_expr.get() : e->else_expr.get(), sub, out);
        }

        if (auto* post = dynamic_cast<const PostfixExpression*>(expr)) {
            if (post->op == PostfixExpression::Operator::Dot &&
                post->member_name == "has_stable_name") {
                ReflectionEvaluation reflection;
                if (evaluate_reflection_state(expr, sub, reflection) &&
                    reflection.error == ReflectionPropertyError::None &&
                    reflection.has_value) {
                    out = reflection.value.integer_value != 0;
                    return true;
                }
            }
        }

        auto property_side = [&](const Expression* side, bool& value,
            bool& is_property) -> bool {
            is_property = false;
            if (auto* e = dynamic_cast<const PostfixExpression*>(side)) {
                if (e->op == PostfixExpression::Operator::Dot) {
                    is_property = true;
                    const std::size_t errors_before = diag_.error_count();
                    const bool evaluated = eval_bool_property(
                        e->base.get(), e->member_name, {}, sub, value);
                    if (!evaluated &&
                        diag_.error_count() == errors_before &&
                        (e->member_name.rfind("is_", 0) == 0 ||
                            e->member_name.rfind("has_", 0) == 0) &&
                        !is_bool_property_name(e->member_name)) {
                        report(e->location,
                            ErrorCode::UnknownCompileTimeProperty,
                            std::vector<std::string>{ e->member_name });
                    } else if (!evaluated &&
                        diag_.error_count() == errors_before &&
                        is_bool_property_name(e->member_name)) {
                        report(e->location,
                            ErrorCode::CompileTimePropertyNotApplicable,
                            std::vector<std::string>{
                                e->member_name,
                                AST::expression_text(e->base.get()) });
                    }
                    return evaluated;
                }
            }

            if (auto* e = dynamic_cast<const CompileTimePropertyExpression*>(side)) {
                is_property = true;
                std::vector<const Expression*> args;

                for (const auto& arg : e->arguments) { args.push_back(arg.get()); }

                const std::size_t errors_before = diag_.error_count();
                const bool evaluated = eval_bool_property(
                    e->receiver.get(), e->property, args, sub, value);
                if (!evaluated &&
                    diag_.error_count() == errors_before) {
                    auto* receiver = dynamic_cast<const PrimaryExpression*>(
                        e->receiver.get());
                    report(e->location,
                        is_bool_property_name(e->property)
                            ? ErrorCode::CompileTimePropertyNotApplicable
                            : ErrorCode::UnknownCompileTimeProperty,
                        is_bool_property_name(e->property)
                            ? std::vector<std::string>{ e->property,
                                receiver != nullptr
                                    ? receiver->identifier
                                    : std::string("<expr>") }
                            : std::vector<std::string>{ e->property });
                }
                return evaluated;
            }

            return false;
        };
        auto literal_side = [&](const Expression* side, bool& value) -> bool {
            auto* prim = dynamic_cast<const PrimaryExpression*>(side);
            if (prim == nullptr || prim->kind != PrimaryExpression::Kind::Literal) { return false; }
            if (prim->literal_token.type != TokenType::BoolLiteral) { return false; }
            value = (prim->literal_token.lexeme == "true");
            return true;
        };

        if (auto* e = dynamic_cast<const ComparisonExpression*>(expr)) {
            long long left_number = 0;
            long long right_number = 0;

            if (eval_integer_condition_value(e->left.get(), sub, left_number) &&
                eval_integer_condition_value(e->right.get(), sub, right_number)) {
                switch (e->op) {
                case ComparisonExpression::Operator::Greater:
                    out = left_number > right_number;
                    return true;
                case ComparisonExpression::Operator::Less:
                    out = left_number < right_number;
                    return true;
                case ComparisonExpression::Operator::Equal:
                    out = left_number == right_number;
                    return true;
                case ComparisonExpression::Operator::NotEqual:
                    out = left_number != right_number;
                    return true;
                case ComparisonExpression::Operator::GreaterEqual:
                    out = left_number >= right_number;
                    return true;
                case ComparisonExpression::Operator::LessEqual:
                    out = left_number <= right_number;
                    return true;
                }
            }

            auto string_operand = [&](const Expression* side, std::string& value) -> bool {
                return constexpr_string_value(side, sub, value);
            };
            std::string left_text;
            std::string right_text;

            auto typename_operand = [&](const Expression* side, std::string& value) -> bool {
                const Expression* receiver = nullptr;
                std::string property;
                if (auto* post = dynamic_cast<const PostfixExpression*>(side)) {
                    if (post->op == PostfixExpression::Operator::Dot) {
                        receiver = post->base.get();
                        property = post->member_name;
                    }
                } else if (auto* prop = dynamic_cast<const CompileTimePropertyExpression*>(side)) {
                    receiver = prop->receiver.get();
                    property = prop->property;
                }

                if (receiver == nullptr || property != "typename") { return false; }
                auto* prim = dynamic_cast<const PrimaryExpression*>(receiver);

                if (prim == nullptr || prim->kind != PrimaryExpression::Kind::Identifier) {
                    AST::Type receiver_type;
                    std::string receiver_name;
                    if (!property_receiver_type(receiver, sub,
                        receiver_type, receiver_name)) {
                        return false;
                    }
                    value = receiver_type.to_reflection_string();
                    return true;
                }

                if (sub.types.find(prim->identifier) == sub.types.end()) { return false; }
                value =
                    sub.types.at(prim->identifier).to_reflection_string();
                return true;
            };

            if (typename_operand(e->left.get(), left_text)) {
                if (!string_operand(e->right.get(), right_text)) { return false; }

                switch (e->op) {
                case ComparisonExpression::Operator::Equal:
                    out = (left_text == right_text);
                    return true;
                case ComparisonExpression::Operator::NotEqual:
                    out = (left_text != right_text);
                    return true;
                default:
                    return false;
                }
            }

            if (typename_operand(e->right.get(), right_text)) {
                if (!string_operand(e->left.get(), left_text)) { return false; }

                switch (e->op) {
                case ComparisonExpression::Operator::Equal:
                    out = (left_text == right_text);
                    return true;
                case ComparisonExpression::Operator::NotEqual:
                    out = (left_text != right_text);
                    return true;
                default:
                    return false;
                }
            }

            if (string_operand(e->left.get(), left_text) &&
                string_operand(e->right.get(), right_text)) {
                switch (e->op) {
                case ComparisonExpression::Operator::Equal:
                    out = (left_text == right_text);
                    return true;
                case ComparisonExpression::Operator::NotEqual:
                    out = (left_text != right_text);
                    return true;
                default:
                    return false;
                }
            }
            bool left_prop = false;
            bool left_value = false;
            bool left_is_property = false;
            bool right_value = false;
            bool right_is_property = false;
            bool left_ok = property_side(e->left.get(), left_value, left_is_property);
            bool right_ok = property_side(e->right.get(), right_value, right_is_property);

            if (!left_ok) {
                left_ok = literal_side(e->left.get(), left_value);
                left_is_property = false;
            }

            if (!right_ok) {
                right_ok = literal_side(e->right.get(), right_value);
                right_is_property = false;
            }

            if (!left_ok || !right_ok) { return false; }
            (void)left_prop;
            (void)left_is_property;
            (void)right_is_property;

            switch (e->op) {
            case ComparisonExpression::Operator::Equal:
                out = (left_value == right_value);
                return true;
            case ComparisonExpression::Operator::NotEqual:
                out = (left_value != right_value);
                return true;
            default:
                return false;
            }
        }

        bool value = false;
        bool is_property = false;

        if (property_side(expr, value, is_property) && is_property) {
            out = value;
            return true;
        }

        if (literal_side(expr, value)) {
            out = value;
            return true;
        }

        if (auto* post = dynamic_cast<const PostfixExpression*>(expr)) {
            if (post->op == PostfixExpression::Operator::FunctionCall) {
                ConstexprValue result;
                if (evaluate_constexpr_call(post, sub, result) &&
                    result.type.kind == TypeKind::Bool) {
                    out = result.as_bool();
                    return true;
                }
            }
        }

        if (auto* primary = dynamic_cast<const PrimaryExpression*>(expr)) {
            if (primary->kind == PrimaryExpression::Kind::Identifier) {
                auto declared = sub.constant_types.find(primary->identifier);
                auto constant = sub.constants.find(primary->identifier);
                if (declared != sub.constant_types.end() &&
                    constant != sub.constants.end() &&
                    declared->second.kind == TypeKind::Bool) {
                    out = constant->second.int_value != 0;
                    return true;
                }
                auto member =
                    constant_member_values_.find(primary->identifier);
                if (member != constant_member_values_.end() &&
                    member->second.type.kind == TypeKind::Bool) {
                    out = member->second.as_bool();
                    return true;
                }
            }
        }

        return false;
    }

}
