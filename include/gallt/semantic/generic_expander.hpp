#ifndef GALLT_SEMANTIC_GENERIC_EXPANDER_HPP
#define GALLT_SEMANTIC_GENERIC_EXPANDER_HPP

#include "../common/diagnostics.hpp"
#include "../parser/ast.hpp"
#include "generic_expander_internal.hpp"
#include "namespace_lowering.hpp"
#include "constexpr_function.hpp"
#include <cstdint>
#include <optional>
#include <deque>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace gallt {

    class GenericExpander {
    public:
        static constexpr std::size_t kDefaultInstantiationDepth = 2048;

        GenericExpander(DiagnosticEngine& diag, NamespaceLowering& namespaces,
            std::optional<std::uint64_t> instantiation_depth = std::nullopt,
            std::optional<std::uint64_t> constexpr_max_steps = std::nullopt,
            std::optional<std::uint64_t> constexpr_max_integer_exponent =
                std::nullopt);

        bool expand(AST::Program* program);
        bool resource_budget_exhausted() const {
            return constexpr_resource_budget_exhausted_;
        }

        bool stack_probe_triggered() const { return stack_probe_triggered_; }

        const std::unordered_map<std::string, AST::StructDefinition*>& instantiated_structs() const {
            return instantiated_structs_;
        }

    private:
        using GenericEntry = generic_expander_internal::GenericEntry;
        using ConstantValue = generic_expander_internal::ConstantValue;
        using Substitution = generic_expander_internal::Substitution;
        using BoolPropertyCall =
            generic_expander_internal::BoolPropertyCall;
        using ShortBinding = generic_expander_internal::ShortBinding;
        using DeferredInstantiation =
            generic_expander_internal::DeferredInstantiation;
        using DeferredInstantiationFrame =
            generic_expander_internal::DeferredInstantiationFrame;
        using CompileTimeFlow =
            generic_expander_internal::CompileTimeFlow;

        DiagnosticEngine& diag_;
        NamespaceLowering& namespaces_;
        AST::Program* program_ = nullptr;

        std::unordered_map<std::string, GenericEntry> generic_definitions_;
        std::vector<std::unique_ptr<AST::GenericDefinition>>
            generated_generic_definitions_;
        std::unordered_map<std::string, AST::StructDefinition*> struct_defs_;
        std::unordered_map<std::string, AST::VariableDeclaration*>
            variable_defs_;
        std::unordered_map<std::string, std::vector<AST::FunctionDefinition*>>
            func_defs_;
        std::unordered_map<std::string, std::vector<AST::FunctionDefinition*>>
            operator_defs_;
        std::unordered_map<std::string, AST::ExternDeclaration*> extern_defs_;
        std::unordered_map<std::string, AST::StructDefinition*> instantiated_structs_;
        std::size_t instantiation_depth_limit_ = kDefaultInstantiationDepth;
        std::size_t instantiation_depth_ = 0;
        std::size_t materialized_constant_counter_ = 0;
        std::size_t constexpr_max_steps_ =
            ConstexprInterpreter::kDefaultMaxSteps;
        std::uint64_t constexpr_max_integer_exponent_ =
            ConstexprInterpreter::kDefaultMaxIntegerExponent;
        bool instantiation_depth_reported_ = false;
        bool stack_probe_triggered_ = false;
        const AST::FunctionDefinition* current_function_ = nullptr;
        std::unordered_set<std::string> instantiated_members_;
        std::unordered_set<std::string> processed_compile_time_instances_;
        std::unordered_map<std::string, std::vector<std::unique_ptr<AST::TopLevel>>>
            instance_emit_members_;
        std::unordered_map<std::string, std::vector<AST::TopLevel*>>
            instance_emit_member_ptrs_;
        std::vector<std::unique_ptr<AST::TopLevel>> emit_parse_transients_;
        std::vector<std::vector<std::unique_ptr<AST::Statement>>>
            emit_statement_transients_;
        std::unordered_map<std::string, std::vector<std::string>> instance_struct_members_;
        std::unordered_map<std::string, std::vector<std::string>> instance_value_members_;
        std::unordered_map<std::string, std::size_t> instance_member_counts_;
        std::unordered_map<std::string, AST::VariableDeclaration*> instance_variables_;
        std::unordered_map<std::string, Substitution> instance_substitutions_;
        std::unordered_map<std::string, std::unordered_set<std::string>> missing_members_;
        std::vector<std::unordered_set<std::string>> instance_scopes_;

        std::vector<std::unordered_set<std::string>> declared_scopes_;
        std::vector<std::unordered_map<std::string, ShortBinding>> short_scopes_;

        std::vector<std::unique_ptr<AST::TopLevel>>* output_ = nullptr;
        std::deque<std::string> lexeme_pool_;
        std::deque<std::string> emit_source_pool_;
        std::unordered_map<std::string, std::string> materialized_constants_;
        std::unordered_map<std::string, ConstexprValue> constant_member_values_;
        std::unordered_set<const AST::GenericPatternArg*>
            deferred_constant_patterns_;
        std::vector<DeferredInstantiation> deferred_instantiations_;
        std::vector<DeferredInstantiationFrame> deferred_instantiation_frames_;
        std::unordered_set<std::string> queued_deferred_instantiations_;
        std::vector<std::string> instantiation_parent_targets_;
        bool draining_deferred_instantiations_ = false;
        bool had_error_ = false;
        bool constexpr_resource_budget_exhausted_ = false;

        std::unordered_set<const AST::Node*> poisoned_;

        bool poisoned_node(const AST::Node* node) const {
            return node != nullptr && poisoned_.count(node) != 0;
        }

        void poison_node(const AST::Node* node) {
            if (node != nullptr) { poisoned_.insert(node); }
        }

        class PoisonGuard {
        public:
            PoisonGuard(GenericExpander& pass, const AST::Node* node);
            ~PoisonGuard();

            PoisonGuard(const PoisonGuard&) = delete;
            PoisonGuard& operator=(const PoisonGuard&) = delete;

        private:
            GenericExpander& pass_;
            const AST::Node* node_;
            std::size_t errors_;
        };

        class InstantiationDepthGuard {
        public:
            InstantiationDepthGuard(GenericExpander& pass, SourceLocation loc);
            ~InstantiationDepthGuard();

            InstantiationDepthGuard(const InstantiationDepthGuard&) = delete;
            InstantiationDepthGuard& operator=(const InstantiationDepthGuard&) = delete;

            bool ok() const { return ok_; }

        private:
            GenericExpander& pass_;
            bool ok_;
        };

        static constexpr std::size_t kInstantiationStackReserveDivisor = 8;
        static constexpr std::size_t kInstantiationStackMinimumReserve =
            64 * 1024;
        static constexpr std::size_t kInstantiationStackDefaultReserve =
            1024 * 1024;

        bool enter_instantiation(SourceLocation loc);
        std::size_t instantiation_stack_reserve() const;
        void leave_instantiation();

        void expand_expression_impl(std::unique_ptr<AST::Expression>& expr);

        class ExpressionExpander;
        class ExpansionRewriter;

        void collect_generic_definitions();
        bool register_generated_generic_definition(
            std::unique_ptr<AST::GenericDefinition> definition);
        bool register_generated_generic_definition_in_context(
            std::unique_ptr<AST::GenericDefinition> definition,
            const Substitution& sub, SourceLocation loc);
        void collect_declarations();
        void expand_top_level(AST::TopLevel* node);
        void expand_statement(AST::Statement* stmt);
        void expand_expression(std::unique_ptr<AST::Expression>& expr);
        void expand_initializer(AST::Initializer* init);
        void resolve_type_candidate(
            AST::ExpressionStatement* statement);

        std::optional<std::string> ensure_instantiation(const AST::GenericRef& ref,
            bool whole_block, AST::GenericRef* resolved_ref = nullptr);
        std::string instance_identity(const AST::GenericRef& ref,
            const AST::GenericDefinition* definition) const;
        bool defer_instantiation_dependency(const AST::GenericRef& ref);
        void drain_deferred_instantiations(bool force = false);
        void resolve_type(AST::Type& type, SourceLocation loc = SourceLocation{});
        bool substitute_type(const AST::Type& in, const Substitution& sub, AST::Type& out);

        std::unique_ptr<AST::Statement> clone_statement(const AST::Statement* stmt,
            const Substitution& sub);
        std::unique_ptr<AST::Statement> clone_statement_impl(const AST::Statement* stmt,
            const Substitution& sub);
        std::unique_ptr<AST::Statement> clone_substatement(const AST::Statement* stmt,
            const Substitution& sub);
        std::unique_ptr<AST::Expression> clone_expression(const AST::Expression* expr,
            const Substitution& sub);
        std::unique_ptr<AST::Expression> make_constant_literal(SourceLocation loc,
            const ConstantValue& value);
        std::unique_ptr<AST::Initializer> clone_initializer(const AST::Initializer* init,
            const Substitution& sub);
        std::unique_ptr<AST::FunctionDefinition> clone_function(
            const AST::FunctionDefinition* func, const Substitution& sub,
            const std::string& name);
        AST::StructDefinition::Member clone_member(const AST::StructDefinition::Member& member,
            const Substitution& sub);
        AST::StructDefinition::Member clone_member_impl(
            const AST::StructDefinition::Member& member, const Substitution& sub);
        std::unique_ptr<AST::SpecialMemberFunction> clone_special_member(
            const AST::SpecialMemberFunction* member, const Substitution& sub);
        std::unique_ptr<AST::StructDefinition> clone_struct_definition(
            const AST::StructDefinition* def, const Substitution& sub);
        void register_local_struct_names(const AST::Statement* stmt,
            Substitution& sub) const;
        bool expand_statement_emit_run(
            const std::vector<const AST::EmitStatement*>& emits,
            const Substitution& sub,
            std::vector<std::unique_ptr<AST::Statement>>& out);

        bool duplicate_pattern_signature(const GenericEntry& entry,
            AST::GenericDefinition* def) const;
        struct MatchResult {
            bool matched = false;
            Substitution substitution;
        };
        MatchResult match_specialization(AST::GenericDefinition* def,
            const AST::GenericDefinition* primary,
            const AST::GenericRef& ref);
        bool constraint_satisfied(const AST::GenericConstraint& constraint,
            const AST::Type& arg);
        bool non_type_parameter_type_allowed(const AST::Type& type) const;

        bool resolve_constant_argument(const AST::GenericArgument& arg,
            const Substitution* sub, const AST::Type* target,
            ConstantValue& out);
        bool name_is_known_type(const std::string& name, const Substitution& sub) const;
        const ShortBinding* lookup_short_binding(const std::string& name) const;
        bool resolve_short_constant_argument(AST::GenericArgument& arg,
            SourceLocation loc);
        bool resolve_pattern_constant(
            const AST::GenericParameter& parameter,
            AST::GenericPatternArg& pattern);
        void record_constant_variable(AST::VariableDeclaration* variable,
            const std::string& name, const Substitution& sub);
        void finalize_deferred_constant_patterns();
        bool prepare_generic_reference(AST::GenericRef& reference,
            const Substitution& sub, SourceLocation loc);
        bool substitute_generic_argument(AST::GenericArgument& arg,
            const Substitution& sub);
        bool is_pack_name(const Substitution& sub, const std::string& name) const;
        static bool pack_identifier_name(const AST::Expression* expr,
            std::string& out);
        ConstantValue pack_element_zero(const AST::Type& type);
        std::unique_ptr<AST::Expression> make_bool_literal(SourceLocation loc,
            bool value);
        std::unique_ptr<AST::Expression> rewrite_pack_expression(
            const AST::PostfixExpression* expr, const Substitution& sub);
        bool pack_type_projection(const AST::PostfixExpression* access,
            const Substitution& sub, std::string& out);
        bool resolve_type_pack_projection(const Substitution& sub,
            const std::string& pack_name,
            AST::PackProjectionKind projection,
            const AST::Expression* index_expression,
            std::optional<std::size_t> literal_index,
            SourceLocation location,
            std::string_view index_text,
            bool report_missing,
            AST::Type& out);
        void expand_pack_arguments(std::vector<AST::GenericArgument>& arguments,
            const Substitution& sub, SourceLocation loc);
        bool evaluate_with_substitution(const AST::Expression* expr, const Substitution& sub,
            ConstantValue& out);
        bool evaluate_constant_with_members(const AST::Expression* expr,
            const Substitution& sub, ConstantValue& out);
        bool record_compile_time_local_constant(
            const AST::VariableDeclaration* declaration,
            Substitution& sub);
        bool initialize_compile_time_loop(
            const AST::Statement* init, Substitution& sub);
        bool apply_compile_time_loop_step(
            const AST::Expression* step, Substitution& sub);
        std::unique_ptr<AST::Statement> clone_compile_time_for(
            const AST::ForStatement* statement, const Substitution& sub);
        bool resolve_type_layout(const std::string& type_name, std::size_t& size,
            std::size_t& align, const Substitution& sub) const;
        bool layout_of_composite_type(const AST::Type& type, std::size_t& size,
            std::size_t& align, const Substitution& sub) const;
        std::unique_ptr<AST::Expression> make_typed_constant_literal(SourceLocation loc,
            const ConstantValue& value, const AST::Type& type);
        std::unique_ptr<AST::Expression> make_constant_expression(SourceLocation loc,
            const ConstantValue& value);
        std::unique_ptr<AST::Initializer> make_constant_initializer(SourceLocation loc,
            const ConstantValue& value, const AST::Type& type);
        std::string materialize_constant(SourceLocation loc,
            const ConstantValue& value);
        bool convert_constant(ConstantValue& value, const AST::Type& target);
        static ConstantValue constant_from_constexpr(
            const ConstexprValue& value);
        static ConstexprValue constant_to_constexpr(
            const ConstantValue& value);
        ConstantValue zero_constant(const AST::Type& type);

        void push_scope();
        void pop_scope();
        void declare_name(const std::string& name);
        bool name_declared_in_current_scope(const std::string& name) const;
        void register_short_name(const std::string& name, const ShortBinding& binding,
            SourceLocation loc);

        void report(SourceLocation loc, ErrorCode code, const std::vector<std::string>& values);
        void report(SourceLocation loc, ErrorCode code, const std::string& message);

        bool process_compile_time_items(
            const std::vector<std::unique_ptr<AST::Statement>>& items,
            const Substitution& sub, std::string& text, SourceLocation& text_loc,
            std::vector<AST::TopLevel*>& member_ptrs,
            std::vector<std::unique_ptr<AST::TopLevel>>& owner,
            bool generated = false);
        bool validate_emit_generated_node(const AST::Node* node);
        bool flush_emit_string(const std::string& text, SourceLocation loc,
            const Substitution& sub,
            std::vector<AST::TopLevel*>& member_ptrs,
            std::vector<std::unique_ptr<AST::TopLevel>>& owner);
        std::string generated_namespace_context(
            const Substitution& sub) const;
        bool adopt_emit_top_levels(std::vector<std::unique_ptr<AST::TopLevel>>& nodes,
            const Substitution& sub,
            std::vector<AST::TopLevel*>& member_ptrs,
            std::vector<std::unique_ptr<AST::TopLevel>>& owner);
        bool materialize_emit_extern(const AST::ExternDeclaration* external,
            const Substitution& sub);
        bool emit_text_is_complete(const std::string& text) const;
        bool eval_emit_piece(const AST::Expression* expr, const Substitution& sub,
            std::string& out);
        bool emit_constant_expression_text(const AST::Expression* expr,
            const Substitution& sub, std::string& out);
        bool emit_constant_value_text(SourceLocation loc,
            const ConstantValue& value, std::string& out);
        bool emit_pack_element_text(const AST::PostfixExpression* expr,
            const Substitution& sub, std::string& out);
        bool resolve_constant_subvalue(const AST::Expression* expr,
            const Substitution& sub, ConstantValue& out);
        bool eval_constexpr_call(const AST::PostfixExpression* call,
            const Substitution& sub, std::string& out);
        bool evaluate_constexpr_call(const AST::PostfixExpression* call,
            const Substitution& sub, ConstexprValue& out);
        bool evaluate_constexpr_with_substitution(const AST::Expression* expr,
            const Substitution& sub, ConstexprValue& out);
        bool constexpr_argument_value(const AST::Expression* expr,
            const Substitution& sub, const AST::Type& parameter_type,
            ConstexprValue& out);
        bool constexpr_reflect_value(const AST::Expression* expr,
            const Substitution& sub, ConstexprValue& out);
        bool constexpr_string_value(const AST::Expression* expr,
            const Substitution& sub, std::string& out);
        bool constexpr_numeric_value(const AST::Expression* expr,
            const Substitution& sub, ConstantValue& out);
        const AST::FunctionDefinition* find_constexpr_function(
            const std::string& name,
            const std::vector<ConstexprValue>& arguments) const;
        void register_function_definition(AST::FunctionDefinition* function);
        void register_operator_definition(AST::FunctionDefinition* function);
        const AST::FunctionDefinition* resolve_compile_time_operator(
            const AST::Expression* expression,
            const std::vector<ConstexprValue>& arguments) const;
        bool compile_time_operator_may_match_prefix(
            const AST::Expression* expression,
            const std::vector<ConstexprValue>& arguments) const;
        ConstexprInterpreter make_constexpr_interpreter(
            const Substitution& sub) const;
        bool eval_compile_time_condition(const AST::Expression* expr, const Substitution& sub,
            bool& out);
        bool eval_integer_condition_value(const AST::Expression* expr,
            const Substitution& sub, long long& out);
        bool eval_bool_property(const AST::Expression* receiver, const std::string& property,
            const std::vector<const AST::Expression*>& args, const Substitution& sub,
            bool& out);
        bool prepare_bool_property(const AST::Expression* receiver,
            const std::string& property,
            const std::vector<const AST::Expression*>& args,
            const Substitution& sub, BoolPropertyCall& out);
        bool evaluate_bool_property(const BoolPropertyCall& call,
            bool& out) const;
        bool is_bool_property_name(const std::string& property) const;
        bool property_receiver_type(const AST::Expression* receiver,
            const Substitution& sub, AST::Type& out, std::string& name);
        const AST::StructDefinition* lookup_struct_definition(
            const AST::Type& type) const;
        bool eval_size_align_property(const std::string& parameter, const std::string& property,
            const Substitution& sub, long long& out);
        bool param_type_of(const std::string& name, const Substitution& sub, AST::Type& out) const;
        bool property_argument_type(const AST::Expression* expression,
            const Substitution& sub, AST::Type& out,
            bool report_errors = true);
        std::unique_ptr<AST::Expression> rewrite_property_expression(
            const AST::PostfixExpression* expr, const Substitution& sub);
        std::unique_ptr<AST::Expression> rewrite_reflection_property(
            const AST::PostfixExpression* expr, const Substitution& sub);
        bool evaluate_reflection_state(
            const AST::Expression* expression, const Substitution& sub,
            ReflectionEvaluation& out);
        AST::ReflectTargetKind reflect_target_kind(
            const AST::ReflectExpression& reflection,
            const Substitution& sub) const;

        void add_top_level(std::unique_ptr<AST::TopLevel> node);

    };

}

#endif
