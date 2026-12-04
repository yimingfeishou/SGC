#ifndef GALLT_SEMANTIC_LIFECYCLE_HPP
#define GALLT_SEMANTIC_LIFECYCLE_HPP

#include "../common/diagnostics.hpp"
#include "../parser/ast.hpp"
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace gallt {

    class LifecycleLowering {
    public:
        explicit LifecycleLowering(DiagnosticEngine& diag);

        bool run(AST::Program* program);

    private:
        struct StructInfo {
            AST::StructDefinition* def = nullptr;
            AST::TopLevel* anchor = nullptr;
            std::vector<AST::SpecialMemberFunction*> constructors;
            AST::SpecialMemberFunction* destructor = nullptr;
            AST::SpecialMemberFunction* copy_constructor = nullptr;
            AST::SpecialMemberFunction* move_constructor = nullptr;
            AST::SpecialMemberFunction* copy_assignment = nullptr;
            AST::SpecialMemberFunction* move_assignment = nullptr;
            std::string dtor_name;
            std::string copy_ctor_name;
            std::string move_ctor_name;
            std::string copy_assign_name;
            std::string move_assign_name;
            std::vector<std::string> ctor_names;
            std::vector<std::vector<bool>> ctor_defaults;
            bool no_copy = false;
            bool no_move = false;
        };

        DiagnosticEngine& diag_;
        AST::Program* program_ = nullptr;
        std::unordered_map<std::string, StructInfo> structs_;
        std::unordered_map<std::string, AST::StructDefinition*> struct_defs_;
        std::vector<AST::StructDefinition*> struct_order_;
        std::unordered_map<const AST::StructDefinition*, StructInfo> local_structs_;
        std::unordered_map<std::string, unsigned> duplicate_struct_counts_;
        std::vector<std::unordered_map<std::string, StructInfo*>>
            struct_lookup_scopes_;
        bool had_error_ = false;
        std::unordered_map<std::string, AST::Type> local_types_;
        std::unordered_set<std::string> constructed_pointers_;
        std::unordered_set<std::string> destructed_pointers_;
        std::unordered_set<std::string> non_construct_pointers_;
        std::unordered_set<std::string> null_pointers_;
        std::unordered_map<std::string, int> alias_group_;
        std::unordered_set<int> destructed_groups_;
        std::string current_function_name_;
        std::unordered_map<std::string, bool> function_returns_construct_;
        std::vector<std::string> current_function_parameters_;
        std::unordered_map<std::string, int> function_forwards_parameter_;
        int next_alias_group_ = 0;
        std::unordered_set<const AST::Node*> poisoned_;
        struct TrackingSnapshot {
            std::unordered_map<std::string, AST::Type> local_types;
            std::unordered_set<std::string> constructed_pointers;
            std::unordered_set<std::string> destructed_pointers;
            std::unordered_set<std::string> non_construct_pointers;
            std::unordered_set<std::string> null_pointers;
            std::unordered_map<std::string, int> alias_group;
        };
        std::vector<TrackingSnapshot> tracking_scopes_;

        bool poisoned_node(const AST::Node* node) const {
            return node != nullptr && poisoned_.count(node) != 0;
        }

        void poison_node(const AST::Node* node) {
            if (node != nullptr) { poisoned_.insert(node); }
        }

        class PoisonGuard {
        public:
            PoisonGuard(LifecycleLowering& pass, const AST::Node* node);
            ~PoisonGuard();

            PoisonGuard(const PoisonGuard&) = delete;
            PoisonGuard& operator=(const PoisonGuard&) = delete;

        private:
            LifecycleLowering& pass_;
            const AST::Node* node_;
            std::size_t errors_;
        };

        bool resolve_pointer_origin(const AST::Expression* expr, int& group);
        void push_tracking_scope();
        void pop_tracking_scope();
        void clear_tracking_state();

        class ExpressionRewriter;
        class StatementRewriter;

        void collect_structs();
        void register_struct_definition(AST::StructDefinition* def, AST::TopLevel* anchor);
        StructInfo* find_struct_info(const std::string& name);
        bool constructor_accepts_argument_count(const StructInfo& info,
            std::size_t index, std::size_t argument_count) const;
        int default_constructor_index(const StructInfo& info) const;
        void register_visible_struct(AST::StructDefinition* def);
        void push_struct_lookup_scope();
        void pop_struct_lookup_scope();
        void validate_special_members();
        void check_copy_constructor_source(const StructInfo& info);
        void collect_declarations();

        void lower_special_members();
        std::unique_ptr<AST::FunctionDefinition> lower_special_member(
            AST::StructDefinition* def, AST::SpecialMemberFunction* member,
            const std::string& name);

        void rewrite_top_level(AST::TopLevel* node);
        void rewrite_statement(AST::Statement* stmt);
        void track_pointer_source(const std::string& name, const AST::Expression* expr);
        void rewrite_declaration(AST::VariableDeclaration* decl,
            std::vector<std::unique_ptr<AST::Statement>>& insert_after);
        void rewrite_initializer(AST::Initializer* init);
        void rewrite_expression(AST::Expression* expr);

        void rewrite_member_references(AST::Statement* stmt,
            const std::unordered_set<std::string>& members,
            const std::unordered_set<std::string>& locals);
        AST::SpecialMemberFunction* select_constructor(const StructInfo& info,
            const std::vector<AST::Expression*>& args, bool* ambiguous);
        void report_constructor_mismatch(const StructInfo& info,
            std::size_t argument_count, SourceLocation loc);
        int argument_rank(const AST::Type& param, const AST::Expression* arg) const;
        bool type_matches_argument(const AST::Type& param, const AST::Expression* arg) const;
        AST::Type infer_literal_type(const AST::Expression* expr) const;

        bool has_destructor(const std::string& struct_name) const;
        bool type_needs_destruction(const AST::Type& type) const;
        void mark_needs_destruction(const std::string& name);
        bool is_copyable(const AST::Type& type) const;
        bool is_movable(const AST::Type& type) const;

        void report_template(SourceLocation loc, ErrorCode code,
            const std::vector<std::string>& values);
        void report(SourceLocation loc, ErrorCode code, const std::string& message);
    };

}

#endif
