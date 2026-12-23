#ifndef GALLT_SEMANTIC_LIFECYCLE_TRANSFER_HPP
#define GALLT_SEMANTIC_LIFECYCLE_TRANSFER_HPP

#include "../parser/ast.hpp"
#include <functional>
#include <unordered_set>

namespace gallt {

    namespace lifecycle_transfer {

        enum class TrivialOperation {
            Construct,
            Destruct,
            Copy,
            Move,
            Assign
        };

        enum class LifecycleOperation {
            Construct,
            Destruct,
            CopyConstruct,
            MoveConstruct,
            CopyAssign,
            MoveAssign
        };

        struct OperationState {
            bool available = true;
            bool trivial = true;
        };

        inline OperationState lifecycle_operation(
            const AST::Type& candidate, LifecycleOperation operation,
            const std::function<const AST::StructDefinition*(const AST::Type&)>&
                struct_definition) {
            std::unordered_set<const AST::StructDefinition*> active_structs;
            std::function<OperationState(const AST::Type&)> inspect =
                [&](const AST::Type& type) -> OperationState {
                if (type.is_scalar()) {
                    return { true, true };
                }
                if (type.kind == AST::TypeKind::String) {
                    return { true, false };
                }
                if (type.kind == AST::TypeKind::Function ||
                    type.kind == AST::TypeKind::Void ||
                    type.kind == AST::TypeKind::Reflect ||
                    type.kind == AST::TypeKind::Error) {
                    return { false, false };
                }
                if (type.kind == AST::TypeKind::Array) {
                    if (!type.element_type) { return { false, false }; }
                    return inspect(*type.element_type);
                }
                if (!type.is_struct_or_union()) {
                    return { false, false };
                }

                const AST::StructDefinition* definition =
                    struct_definition(type);
                if (definition == nullptr) {
                    return { false, false };
                }
                if (!active_structs.insert(definition).second) {
                    return { false, false };
                }

                auto result = [&]() -> OperationState {
                    OperationState state;
                    bool custom_operation = false;

                    switch (operation) {
                    case LifecycleOperation::Construct:
                        state.available = !definition->no_ctor;
                        if (!definition->constructor_names.empty()) {
                            state.trivial = false;
                        }
                        break;
                    case LifecycleOperation::Destruct:
                        state.available = !definition->no_dtor;
                        break;
                    case LifecycleOperation::CopyConstruct:
                        state.available = !definition->no_copy &&
                            !definition->no_copy_ctor;
                        break;
                    case LifecycleOperation::MoveConstruct:
                        state.available = !definition->no_move &&
                            !definition->no_move_ctor;
                        break;
                    case LifecycleOperation::CopyAssign:
                        state.available = !definition->no_copy &&
                            !definition->no_copy_assign;
                        break;
                    case LifecycleOperation::MoveAssign:
                        state.available = !definition->no_move &&
                            !definition->no_move_assign;
                        break;
                    }

                    auto has_special_member = [&](AST::SpecialMemberFunction::Kind kind) {
                        for (const auto& member : definition->special_members) {
                            if (member != nullptr && member->kind == kind) {
                                return true;
                            }
                        }
                        return false;
                    };

                    switch (operation) {
                    case LifecycleOperation::Construct:
                        if (has_special_member(
                            AST::SpecialMemberFunction::Kind::Constructor)) {
                            state.trivial = false;
                            custom_operation = true;
                        }
                        if (!definition->is_union) {
                            for (const auto& member : definition->members) {
                                if (member.initializer != nullptr) {
                                    state.trivial = false;
                                    break;
                                }
                            }
                        }
                        break;
                    case LifecycleOperation::Destruct:
                        if (has_special_member(
                            AST::SpecialMemberFunction::Kind::Destructor)) {
                            state.trivial = false;
                            custom_operation = true;
                        }
                        break;
                    case LifecycleOperation::CopyConstruct:
                        if (has_special_member(
                            AST::SpecialMemberFunction::Kind::CopyConstructor)) {
                            state.trivial = false;
                            custom_operation = true;
                        }
                        break;
                    case LifecycleOperation::MoveConstruct:
                        if (has_special_member(
                            AST::SpecialMemberFunction::Kind::MoveConstructor)) {
                            state.trivial = false;
                            custom_operation = true;
                        }
                        break;
                    case LifecycleOperation::CopyAssign:
                        if (has_special_member(
                            AST::SpecialMemberFunction::Kind::CopyAssignment)) {
                            state.trivial = false;
                            custom_operation = true;
                        }
                        break;
                    case LifecycleOperation::MoveAssign:
                        if (has_special_member(
                            AST::SpecialMemberFunction::Kind::MoveAssignment)) {
                            state.trivial = false;
                            custom_operation = true;
                        }
                        break;
                    }

                    if (!definition->is_union && !custom_operation) {
                        for (const auto& member : definition->members) {
                            const OperationState nested =
                                inspect(member.effective_type());
                            state.available = state.available &&
                                nested.available;
                            state.trivial = state.trivial &&
                                nested.trivial;
                        }
                    }
                    return state;
                }();

                active_structs.erase(definition);
                return result;
            };

            return inspect(candidate);
        }

        inline bool is_operation_available(
            const AST::Type& candidate, LifecycleOperation operation,
            const std::function<const AST::StructDefinition*(const AST::Type&)>&
                struct_definition) {
            return lifecycle_operation(candidate, operation,
                struct_definition).available;
        }

        inline bool is_implementation_trivial(
            const AST::Type& candidate, LifecycleOperation operation,
            const std::function<const AST::StructDefinition*(const AST::Type&)>&
                struct_definition) {
            return lifecycle_operation(candidate, operation,
                struct_definition).trivial;
        }

        inline bool is_trivial_operation(const AST::Type& candidate,
            TrivialOperation operation,
            const std::function<const AST::StructDefinition*(const AST::Type&)>&
                struct_definition) {
            auto state = [&](LifecycleOperation nested) {
                return lifecycle_operation(candidate, nested,
                    struct_definition);
            };

            switch (operation) {
            case TrivialOperation::Construct: {
                const OperationState result = state(
                    LifecycleOperation::Construct);
                return result.available && result.trivial;
            }
            case TrivialOperation::Destruct: {
                const OperationState result = state(
                    LifecycleOperation::Destruct);
                return result.available && result.trivial;
            }
            case TrivialOperation::Copy: {
                const OperationState result = state(
                    LifecycleOperation::CopyConstruct);
                return result.available && result.trivial;
            }
            case TrivialOperation::Move: {
                const OperationState result = state(
                    LifecycleOperation::MoveConstruct);
                return result.available && result.trivial;
            }
            case TrivialOperation::Assign: {
                const OperationState copy = state(
                    LifecycleOperation::CopyAssign);
                const OperationState move = state(
                    LifecycleOperation::MoveAssign);
                return copy.available && copy.trivial &&
                    move.available && move.trivial;
            }
            }
            return false;
        }

        inline bool is_move_source(const AST::Expression* expr) {
            if (expr == nullptr) {
                return false;
            }

            if (auto* prim = dynamic_cast<const AST::PrimaryExpression*>(expr)) {
                if (prim->kind == AST::PrimaryExpression::Kind::CopyMove) {
                    return prim->copy_move_kind == AST::PrimaryExpression::CopyMoveKind::Move;
                }

                if (prim->kind == AST::PrimaryExpression::Kind::Parens &&
                    prim->paren_expr != nullptr) {
                    return is_move_source(prim->paren_expr.get());
                }
            }

            if (dynamic_cast<const AST::ConditionalExpression*>(expr) != nullptr) {
                return false;
            }

            return !expr->is_lvalue();
        }

        inline bool is_explicit_move(const AST::Expression* expr) {
            if (auto* prim = dynamic_cast<const AST::PrimaryExpression*>(expr)) {
                if (prim->kind == AST::PrimaryExpression::Kind::CopyMove) {
                    return prim->copy_move_kind == AST::PrimaryExpression::CopyMoveKind::Move;
                }

                if (prim->kind == AST::PrimaryExpression::Kind::Parens &&
                    prim->paren_expr != nullptr) {
                    return is_explicit_move(prim->paren_expr.get());
                }
            }

            return false;
        }

        inline bool is_temporary_source(const AST::Expression* expr) {
            return is_move_source(expr) && !is_explicit_move(expr);
        }

    }

}

#endif
