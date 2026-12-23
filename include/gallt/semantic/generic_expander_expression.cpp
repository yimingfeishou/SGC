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

    void GenericExpander::expand_expression(std::unique_ptr<Expression>& expr_holder) {
        if (expr_holder == nullptr) { return; }
        if (poisoned_node(expr_holder.get())) { return; }
        const std::size_t errors_before = diag_.error_count();
        Expression* original = expr_holder.get();
        expand_expression_impl(expr_holder);

        if (expr_holder.get() == original && diag_.error_count() != errors_before) {
            poison_node(original);
        }
    }

    void GenericExpander::resolve_type_candidate(
        ExpressionStatement* statement) {
        if (statement == nullptr ||
            !statement->has_type_candidate) {
            return;
        }
        if (statement->resolved_as_type) {
            statement->expr.reset();
            return;
        }
        if (!statement->prefer_type) {
            if (statement->expr != nullptr) {
                statement->has_type_candidate = false;
                statement->type_candidate = Type::make_void();
            }
            return;
        }

        const std::size_t errors_before = diag_.error_count();
        Type resolved = statement->type_candidate;
        resolve_type(resolved, statement->location);
        statement->type_candidate = std::move(resolved);
        if (diag_.error_count() != errors_before) {
            statement->expr.reset();
            statement->has_type_candidate = false;
            statement->prefer_type = false;
            statement->resolved_as_type = true;
            return;
        }

        const type_checker_detail::StructDefinitionLookup lookup =
            [this](const Type& candidate)
                -> const StructDefinition* {
            return lookup_struct_definition(candidate);
        };
        const bool valid = type_checker_detail::
            function_type_candidate_issue(
            statement->type_candidate, lookup) ==
            type_checker_detail::FunctionTypeCandidateIssue::None;
        if (valid) {
            statement->expr.reset();
            statement->has_type_candidate = false;
            statement->prefer_type = false;
            statement->resolved_as_type = true;
        } else if (statement->expr != nullptr) {
            statement->has_type_candidate = false;
            statement->prefer_type = false;
            statement->type_candidate = Type::make_void();
        }
    }

    class GenericExpander::ExpressionExpander : public AST::AstRewriter {
    public:
        explicit ExpressionExpander(GenericExpander& owner) : owner_(owner) {
        }

    protected:
        bool EnterExpression(std::unique_ptr<Expression>& node) override {
            auto* prim = dynamic_cast<PrimaryExpression*>(node.get());

            if (prim == nullptr) {
                return true;
            }

            switch (prim->kind) {
            case PrimaryExpression::Kind::Parens:
                owner_.expand_expression(prim->paren_expr);
                return false;
            case PrimaryExpression::Kind::Heap:
                owner_.resolve_type(prim->heap_type, prim->location);
                owner_.expand_expression(prim->heap_size);
                return false;
            case PrimaryExpression::Kind::QualifiedName: {
                auto mangled = owner_.ensure_instantiation(*prim->generic_ref, false);
                std::string name = mangled.has_value() ? *mangled
                    : prim->generic_ref->to_string();
                node = std::make_unique<PrimaryExpression>(prim->location, name);
                return false;
            }
            case PrimaryExpression::Kind::Construct:
            case PrimaryExpression::Kind::PlacementConstruct:
                owner_.resolve_type(prim->construct_type, prim->location);

                for (std::unique_ptr<Expression>& arg : prim->construct_args) {
                    owner_.expand_expression(arg);
                }

                owner_.expand_expression(prim->placement_target);
                return false;
            case PrimaryExpression::Kind::CopyMove:
                owner_.expand_expression(prim->paren_expr);
                return false;
            case PrimaryExpression::Kind::Identifier: {
                std::string name = prim->identifier;
                bool resolved_short_name = false;

                if (const auto* found =
                        owner_.lookup_short_binding(name)) {
                    if (found->ambiguous) {
                        owner_.report(prim->location,
                            ErrorCode::GenericShortNameAmbiguous,
                            std::vector<std::string>{ name });
                    }
                    node = std::make_unique<PrimaryExpression>(
                        prim->location, found->target);
                    resolved_short_name = true;
                }

                if (!resolved_short_name) {
                    for (std::size_t depth = owner_.instance_scopes_.size(); depth > 0;
                        --depth) {
                        for (const std::string& instance :
                            owner_.instance_scopes_[depth - 1]) {
                            auto missing = owner_.missing_members_.find(instance);

                            if (missing != owner_.missing_members_.end() &&
                                missing->second.count(name) != 0) {
                                owner_.report(prim->location,
                                    ErrorCode::GenericSpecializationMissingMember,
                                    std::vector<std::string>{ instance, name });
                                return false;
                            }
                        }
                    }
                }

                return false;
            }
            default:
                return false;
            }
        }

        bool EnterAssignmentExpression(AssignmentExpression* node) override {
            owner_.expand_expression(node->left);
            owner_.expand_expression(node->right);
            return false;
        }

        bool EnterLogicalOrExpression(LogicalOrExpression* node) override {
            owner_.expand_expression(node->left);
            owner_.expand_expression(node->right);
            return false;
        }

        bool EnterLogicalAndExpression(LogicalAndExpression* node) override {
            owner_.expand_expression(node->left);
            owner_.expand_expression(node->right);
            return false;
        }

        bool EnterComparisonExpression(ComparisonExpression* node) override {
            owner_.expand_expression(node->left);
            owner_.expand_expression(node->right);
            return false;
        }

        bool EnterAdditiveExpression(AdditiveExpression* node) override {
            owner_.expand_expression(node->left);
            owner_.expand_expression(node->right);
            return false;
        }

        bool EnterMultiplicativeExpression(MultiplicativeExpression* node) override {
            owner_.expand_expression(node->left);
            owner_.expand_expression(node->right);
            return false;
        }

        bool EnterPowerExpression(PowerExpression* node) override {
            owner_.expand_expression(node->left);
            owner_.expand_expression(node->right);
            return false;
        }

        bool EnterBitwiseExpression(BitwiseExpression* node) override {
            owner_.expand_expression(node->left);
            owner_.expand_expression(node->right);
            return false;
        }

        bool EnterShiftExpression(ShiftExpression* node) override {
            owner_.expand_expression(node->left);
            owner_.expand_expression(node->right);
            return false;
        }

        bool EnterConditionalExpression(ConditionalExpression* node) override {
            owner_.expand_expression(node->condition);
            owner_.expand_expression(node->then_expr);
            owner_.expand_expression(node->else_expr);
            return false;
        }

        bool EnterUnaryExpression(UnaryExpression* node) override {
            owner_.expand_expression(node->operand);
            return false;
        }

        bool EnterPostfixExpression(PostfixExpression* node) override {
            owner_.expand_expression(node->base);
            owner_.expand_expression(node->subscript_expr);

            for (std::unique_ptr<Expression>& arg : node->arguments) {
                owner_.expand_expression(arg);
            }

            owner_.resolve_type(node->cast_type, node->location);
            return false;
        }

        bool EnterReflectExpression(ReflectExpression* node) override {
            if (node->target_kind == ReflectTargetKind::Expression) {
                owner_.expand_expression(node->target_expression);
                return false;
            }
            if (node->has_type_target) {
                owner_.resolve_type(node->target_type, node->location);
            }
            if (node->target_expression != nullptr) {
                owner_.expand_expression(node->target_expression);
            }
            return false;
        }

        bool EnterCompileTimePropertyExpression(
            CompileTimePropertyExpression*) override {
            return false;
        }

    private:
        GenericExpander& owner_;
    };

    void GenericExpander::expand_expression_impl(
        std::unique_ptr<Expression>& expr_holder) {
        if (expr_holder == nullptr) { return; }

        ExpressionExpander rewriter(*this);
        rewriter.rewrite_expression(expr_holder);
    }

}
