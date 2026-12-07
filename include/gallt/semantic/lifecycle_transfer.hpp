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

        inline bool is_trivial_operation(const AST::Type& candidate,
            TrivialOperation operation,
            const std::function<const AST::StructDefinition*(const AST::Type&)>&
                struct_definition) {
            std::unordered_set<const AST::StructDefinition*> active_structs;
            std::function<bool(const AST::Type&)> is_trivial =
                [&](const AST::Type& type) -> bool {
                if (type.is_scalar()) {
                    return true;
                }
                if (type.kind == AST::TypeKind::Function) { return false; }
                if (type.kind == AST::TypeKind::File) { return true; }
                if (type.kind == AST::TypeKind::Array) {
                    return type.element_type &&
                        is_trivial(*type.element_type);
                }
                if (type.kind != AST::TypeKind::Struct) { return false; }
                const AST::StructDefinition* definition =
                    struct_definition(type);
                if (definition == nullptr) { return false; }

                auto has_special_member = [&](AST::SpecialMemberFunction::Kind kind) {
                    for (const auto& member : definition->special_members) {
                        if (member != nullptr && member->kind == kind) {
                            return true;
                        }
                    }
                    return false;
                };

                switch (operation) {
                case TrivialOperation::Construct:
                    if (definition->no_ctor ||
                        !definition->constructor_names.empty() ||
                        has_special_member(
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
                        has_special_member(
                            AST::SpecialMemberFunction::Kind::Destructor)) {
                        return false;
                    }
                    break;
                case TrivialOperation::Copy:
                    if (definition->no_copy || definition->no_copy_ctor ||
                        has_special_member(
                            AST::SpecialMemberFunction::Kind::CopyConstructor)) {
                        return false;
                    }
                    break;
                case TrivialOperation::Move:
                    if (definition->no_move || definition->no_move_ctor ||
                        has_special_member(
                            AST::SpecialMemberFunction::Kind::MoveConstructor)) {
                        return false;
                    }
                    break;
                case TrivialOperation::Assign:
                    if (definition->no_copy || definition->no_copy_assign ||
                        definition->no_move || definition->no_move_assign ||
                        has_special_member(
                            AST::SpecialMemberFunction::Kind::CopyAssignment) ||
                        has_special_member(
                            AST::SpecialMemberFunction::Kind::MoveAssignment)) {
                        return false;
                    }
                    break;
                }

                if (!active_structs.insert(definition).second) {
                    return false;
                }

                for (const auto& member : definition->members) {
                    if (!is_trivial(member.type)) {
                        active_structs.erase(definition);
                        return false;
                    }
                }

                active_structs.erase(definition);
                return true;
            };

            return is_trivial(candidate);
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
