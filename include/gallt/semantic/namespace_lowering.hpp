#ifndef GALLT_SEMANTIC_NAMESPACE_LOWERING_HPP
#define GALLT_SEMANTIC_NAMESPACE_LOWERING_HPP

#include "../common/diagnostics.hpp"
#include "../parser/ast.hpp"
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace gallt {

    class NamespaceLowering {
    public:
        explicit NamespaceLowering(DiagnosticEngine& diag);

        bool run(AST::Program* program);
        bool retry_unresolved(AST::Program* program);

        bool lower_new_top_levels(std::vector<std::unique_ptr<AST::TopLevel>>& nodes);
        bool lower_new_top_levels(
            std::vector<std::unique_ptr<AST::TopLevel>>& nodes,
            const std::string& namespace_context,
            bool register_namespace_members = false);
        bool rewrite_new_generated_top_level(AST::TopLevel* node);
        bool rewrite_new_generated_top_level(
            AST::TopLevel* node, const std::string& namespace_context);
        bool rewrite_new_generated_statement(AST::Statement* node);
        std::string namespace_context_for_generic(
            const std::string& internal_generic_name) const;

        std::vector<std::string> access_names(
            const AST::AccessNamespaceStatement* node) const;

    private:
        struct NamespaceInfo {
            std::unordered_map<std::string, std::string> members;
            std::unordered_map<std::string, std::string> member_kinds;
            std::unordered_map<std::string, std::vector<const AST::TopLevel*>>
                member_declarations;
            std::unordered_map<std::string, std::size_t> member_orders;
            std::unordered_map<std::string, bool> member_from_addition;
            std::unordered_set<std::string> child_namespaces;
            std::unordered_map<std::string, std::size_t> child_orders;
            std::unordered_map<std::string, bool> child_from_addition;
            SourceLocation location;
        };

        struct Scope {
            std::unordered_map<std::string, std::string> declared;
            std::unordered_map<std::string, std::string> declared_kinds;
            std::unordered_map<std::string, std::vector<const AST::TopLevel*>>
                declared_declarations;
            std::unordered_map<std::string, std::string> aliases;
            std::unordered_map<std::string, AST::TypeAliasDeclaration*>
                type_aliases;
            std::unordered_set<std::string> merged_generic_names;
        };

        DiagnosticEngine& diag_;
        AST::Program* program_ = nullptr;

        std::map<std::string, NamespaceInfo> namespaces_;
        std::unordered_map<std::string, std::string> source_names_;
        std::unordered_set<std::string> known_struct_names_;
        std::unordered_map<std::string, AST::TypeAliasDeclaration*>
            internal_type_aliases_;
        std::unordered_set<const AST::TypeAliasDeclaration*>
            type_aliases_in_progress_;
        std::vector<Scope> scopes_;
        std::string namespace_prefix_;
        std::size_t next_declaration_order_ = 0;
        std::unordered_map<const AST::AccessNamespaceStatement*, std::size_t>
            access_orders_;
        bool had_error_ = false;
        bool defer_unresolved_ = false;
        SourceLocation type_location_hint_;
        std::unordered_set<const AST::Node*> poisoned_;

        bool poisoned_node(const AST::Node* node) const {
            return node != nullptr && poisoned_.count(node) != 0;
        }

        void poison_node(const AST::Node* node) {
            if (node != nullptr) { poisoned_.insert(node); }
        }

        class PoisonGuard {
        public:
            PoisonGuard(NamespaceLowering& pass, const AST::Node* node);
            ~PoisonGuard();

            PoisonGuard(const PoisonGuard&) = delete;
            PoisonGuard& operator=(const PoisonGuard&) = delete;

        private:
            NamespaceLowering& pass_;
            const AST::Node* node_;
            std::size_t errors_;
        };

        void rewrite_top_level_impl(AST::TopLevel* node);
        void rewrite_statement_impl(AST::Statement* stmt);
        void rewrite_expression_impl(std::unique_ptr<AST::Expression>& expr);
        void rewrite_shared_expression_impl(std::shared_ptr<AST::Expression>& expr);
        void rewrite_initializer_impl(AST::Initializer* init);

        void collect_members(const std::vector<std::unique_ptr<AST::TopLevel>>& nodes,
            const std::string& prefix, bool addition, SourceLocation loc);
        void register_builtin_namespace();
        void declare_namespace_member(const std::string& prefix, const std::string& name,
            const std::string& kind, const AST::TopLevel* node, bool addition,
            SourceLocation loc);
        void rename_namespace_member(AST::TopLevel* node);

        void lower_top_levels(std::vector<std::unique_ptr<AST::TopLevel>>& nodes,
            std::vector<std::unique_ptr<AST::TopLevel>>& out, bool in_namespace_body);
        void register_type_aliases(
            const std::vector<std::unique_ptr<AST::TopLevel>>& nodes);
        void register_statement_aliases(
            const std::vector<std::unique_ptr<AST::Statement>>& statements);
        void declare_type_alias(AST::TypeAliasDeclaration* declaration);
        AST::TypeAliasDeclaration* lookup_type_alias(
            const std::string& name) const;
        std::optional<AST::Type> resolve_type_alias(const std::string& name);
        void lower_namespace_body(AST::NamespaceDefinition* def,
            std::vector<std::unique_ptr<AST::TopLevel>>& out);
        void lower_addition_body(AST::AdditionNamespaceStatement* def,
            std::vector<std::unique_ptr<AST::TopLevel>>& out);
        void handle_access_namespace(AST::AccessNamespaceStatement* node);

        void push_scope();
        void pop_scope();
        std::optional<std::string> lookup_alias(const std::string& name) const;
        bool declared_in_current_scope(const std::string& name) const;
        std::optional<std::string> declared_type_of(const std::string& name) const;
        void declare_name(const std::string& name, const std::string& type_text,
            const std::string& kind = "unknown",
            const AST::TopLevel* node = nullptr);
        bool access_name_can_merge(const std::string& name,
            const std::string& member_kind,
            const std::vector<const AST::TopLevel*>& member_declarations) const;
        void merge_access_generic(const std::string& name,
            const std::string& target);
        void enter_namespace_scope(const std::string& full_name);

        std::optional<std::string> resolve_qualified(const std::vector<std::string>& path,
            SourceLocation loc, bool type_context);

        void rewrite_generic_ref(AST::GenericRef& ref);
        std::optional<std::string> resolve_namespace_path(
            const std::vector<std::string>& parts, SourceLocation loc);
        std::optional<std::string> resolve_namespace_target(
            const std::string& prefix,
            const std::vector<std::string>& parts) const;
        void rewrite_type(AST::Type& type);
        void rewrite_expression(std::unique_ptr<AST::Expression>& expr);
        void rewrite_shared_expression(std::shared_ptr<AST::Expression>& expr);

        class ExpressionRewriter;
        class InitializerRewriter;
        class StatementRewriter;

        void rewrite_expression_nested(AST::Expression* expr);
        std::optional<std::string> expression_replacement(AST::Expression* expr,
            SourceLocation& loc);
        void rewrite_initializer(AST::Initializer* init);
        void rewrite_statement(AST::Statement* stmt);
        void rewrite_top_level(AST::TopLevel* node);
        std::optional<std::string> rewrite_identifier(const std::string& name) const;
        std::optional<std::string> source_name_for_internal(
            const std::string& internal) const;
        std::optional<std::string> source_name_for_reference(
            const std::string& reference) const;

        void report(SourceLocation loc, ErrorCode code, const std::vector<std::string>& values);
        void report(SourceLocation loc, ErrorCode code, const std::string& message);
        static std::string internal_name(const std::string& qualified);
        static std::string join_path(const std::string& prefix, const std::string& name);
    };

}

#endif
