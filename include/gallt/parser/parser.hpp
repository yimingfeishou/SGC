#ifndef GALLT_PARSER_PARSER_HPP
#define GALLT_PARSER_PARSER_HPP

#include "ast.hpp"
#include "../lexer/lexer.hpp"
#include "../common/diagnostics.hpp"
#include <vector>
#include <memory>
#include <optional>
#include <deque>
#include <functional>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace gallt {

    class Parser {
    public:
        struct DeclaredNames {
            std::unordered_set<std::string> types;
            std::unordered_set<std::string> values;
            std::unordered_set<std::string> functions;
            std::unordered_set<std::string> generics;
            std::unordered_set<std::string> namespaces;
        };

        Parser(Lexer& lexer, DiagnosticEngine& diag,
            bool generated_emit_context = false);
        ~Parser() = default;

        Parser(const Parser&) = delete;
        Parser& operator=(const Parser&) = delete;

        std::unique_ptr<AST::Program> parse();

        void seed_generic_names(const std::unordered_set<std::string>& names);
        void seed_generic_type_names(
            const std::unordered_set<std::string>& names);
        void seed_generic_non_type_names(
            const std::unordered_set<std::string>& names);
        void seed_declared_names(
            const std::unordered_set<std::string>& type_names,
            const std::unordered_set<std::string>& value_names);
        void set_guide_declaration_lookup(
            std::function<std::optional<DeclaredNames>(
                const std::string&)> lookup);
        DeclaredNames declarations() const;

        const std::unordered_set<std::string>& generic_names() const {
            return seen_generic_names_;
        }
        const std::unordered_set<std::string>& declared_type_paths() const {
            return declared_type_paths_;
        }
        const std::unordered_set<std::string>& declared_value_paths() const {
            return declared_value_paths_;
        }

    private:
        Lexer& lexer_;
        DiagnosticEngine& diag_;
        Token current_;
        bool has_error_ = false;

        mutable std::vector<Token> tokens_;
        std::size_t token_index_ = 0;
        mutable bool lexer_exhausted_ = false;

        void ensure_tokens(std::size_t n) const;
        Token lookahead(std::size_t n) const;
        TokenType lookahead_type(std::size_t n) const;
        std::size_t mark() const { return token_index_; }
        void reset_to(std::size_t m);

        struct ParseCheckpoint {
            std::size_t token_index = 0;
            bool has_error = false;
            bool in_error_recovery = false;
            bool dependent_error = false;
            int expression_depth = 0;
            std::size_t expression_tokens = 0;
            bool complexity_limit_hit = false;
            std::size_t suppressed_error_count = 0;
            bool silent_diagnostics = false;
            bool silent_failure = false;
            bool silent_parameter_committed = false;
            bool silent_declaration_error = false;
            int generic_argument_depth = 0;
            bool generic_argument_recovered = false;
            int recovery_attempts = 0;
            bool recovery_blocked = false;
            bool speculative_parse = false;
        };

        ParseCheckpoint save_parse_checkpoint() const;
        void restore_parse_checkpoint(const ParseCheckpoint& checkpoint);

        std::unordered_set<std::string> seen_generic_names_;
        std::unordered_set<std::string> known_generic_leaf_names_;
        std::vector<std::string> namespace_path_;

        std::unordered_set<std::string> declared_type_names_;
        std::unordered_set<std::string> declared_value_names_;
        std::unordered_set<std::string> generic_member_type_names_;
        std::unordered_map<std::string, std::unordered_set<std::string>>
            generic_type_members_;
        std::unordered_set<std::string> declared_type_paths_;
        std::unordered_set<std::string> declared_value_paths_;
        std::unordered_set<std::string> declared_namespaces_;
        std::vector<std::unordered_set<std::string>> generic_type_parameter_scopes_;
        std::vector<std::unordered_set<std::string>> generic_type_pack_scopes_;
        std::vector<std::unordered_set<std::string>>
            generic_non_type_parameter_scopes_;

        int loop_depth_ = 0;

        static constexpr int kMaxExpressionNesting = 1024;
        static constexpr std::size_t kMaxExpressionTokens = 10000;
        static constexpr int kMaxBlockNesting = 1024;
        static constexpr int kMaxInitializerNesting = 1024;

        int expression_depth_ = 0;
        std::size_t expression_tokens_ = 0;
        bool complexity_limit_hit_ = false;
        std::size_t suppressed_error_count_ = 0;
        bool dependent_error_ = false;
        int block_depth_ = 0;
        int initializer_depth_ = 0;

        static constexpr std::size_t kRecoveryWindow = 10;
        static constexpr int kMaxRecoveryAttempts = 3;

        enum class RecoveryContext {
            TopLevel,
            Block,
            Initializer,
            Expression,
            GenericArguments,
        };

        enum class RecoveryKind {
            Insert,
            Delete
        };

        struct RecoveryRecord {
            RecoveryKind kind = RecoveryKind::Insert;
            TokenType expected = TokenType::Unknown;
            TokenType found = TokenType::Unknown;
            std::string expected_text;
            std::string found_text;
            SourceLocation location;
        };

        std::deque<std::string> recovery_lexemes_;
        std::vector<RecoveryRecord> recovery_records_;
        int recovery_attempts_ = 0;
        bool recovery_blocked_ = false;

        std::string_view intern_recovery_lexeme(const std::string& text);
        bool recovery_window_ok(std::size_t offset) const;
        bool recovery_continues_parsing(bool closes_block) const;
        static bool recovery_is_punctuation(TokenType type);
        static bool recovery_starts_statement(TokenType type);
        static bool recovery_starts_expression(TokenType type);
        static bool recovery_is_noise(TokenType type);
        void record_recovery(RecoveryKind kind, TokenType expected, TokenType found,
            std::string expected_text, std::string found_text, SourceLocation loc);
        bool apply_recovery_insert(TokenType type, const char* context);
        bool apply_recovery_delete(const char* context);
        bool apply_recovery_skip_newline(TokenType expected, const char* context);
        bool try_recover_expected(TokenType expected, const char* context);
        bool try_recover_statement_end(const char* context);
        bool try_recover_primary_expression(const char* context);
        void reset_recovery_node();
        bool ensure_progress(std::size_t start);
        void recover_missing_block();
        bool recover_generic_argument_list();
        std::unique_ptr<AST::ErrorStatement> make_error_statement(
            SourceLocation loc);
        std::unique_ptr<AST::ErrorExpression> make_error_expression(
            SourceLocation loc);

        bool in_error_recovery_ = false;
        bool silent_diagnostics_ = false;
        bool silent_failure_ = false;
        bool silent_parameter_committed_ = false;
        bool silent_declaration_error_ = false;
        int generic_block_depth_ = 0;
        int emit_content_depth_ = 0;
        int generic_argument_depth_ = 0;
        bool generic_argument_recovered_ = false;
        int reflect_target_depth_ = 0;
        int function_body_depth_ = 0;
        bool generated_emit_context_ = false;
        bool parsing_type_alias_target_ = false;
        bool speculative_parse_ = false;

        void advance();
        bool expect(TokenType type, const std::string& err_msg);
        bool match(TokenType type);
        bool prepare_diagnostic_report();
        void report_error(ErrorCode code, const std::string& msg);
        void report_error_at(SourceLocation loc, ErrorCode code, const std::string& msg);
        void report_error_template(ErrorCode code, const std::vector<std::string>& values);
        void report_error_template_at(SourceLocation loc, ErrorCode code,
            const std::vector<std::string>& values);

        void skip_newlines();

        bool synchronize(RecoveryContext context = RecoveryContext::Block);

        void finalize_complexity_limit();

        std::unique_ptr<AST::TopLevel> parse_top_level();
        std::unique_ptr<AST::GuideStatement> parse_guide_statement();
        std::unique_ptr<AST::ClibStatement> parse_clib_statement();
        std::unique_ptr<AST::ExternDeclaration> parse_extern_declaration();
        std::unique_ptr<AST::TopLevel> parse_function_definition(
            bool exported = false, SourceLocation export_location = SourceLocation{});
        bool parse_function_parameter_clause(
            std::vector<AST::Type>& parameter_types,
            std::vector<std::string>& parameter_names,
            std::vector<std::unique_ptr<AST::Expression>>& parameter_defaults,
            bool& variadic, bool& c_variadic, bool& const_qualified,
            const std::string& function_kind);
        std::unique_ptr<AST::Block> parse_function_body(
            const std::string& function_kind, bool recover_missing,
            bool report_only_without_new_error, SourceLocation function_location);
        std::unique_ptr<AST::TopLevel> parse_export_definition();
        std::unique_ptr<AST::TopLevel> parse_export_member(const char* context);
        const char* export_kind_for_token(TokenType type) const;
        bool at_operator_definition();
        bool at_operator_symbol(TokenType type) const;
        bool compound_shift_assignment() const;
        bool shift_followed_by_assign() const;
        bool at_shift_or_assign_head() const;
        std::unique_ptr<AST::TopLevel> parse_operator_definition();
        bool looks_like_operator_definition();
        std::unique_ptr<AST::StructDefinition> parse_struct_definition();
        std::unique_ptr<AST::NamespaceDefinition> parse_namespace_definition();
        std::unique_ptr<AST::AccessNamespaceStatement> parse_access_namespace();
        std::unique_ptr<AST::TopLevel> parse_access_generic_top_level();
        std::unique_ptr<AST::Statement> parse_access_generic_statement();
        bool parse_access_generic_reference(AST::GenericRef& ref,
            SourceLocation& location);
        std::unique_ptr<AST::Expression> parse_access_generic_expression(
            AST::GenericRef ref, SourceLocation location);
        std::unique_ptr<AST::AdditionNamespaceStatement> parse_addition_namespace();
        std::optional<std::vector<std::string>> parse_qualified_identifier_path(
            const char* first_context);
        std::vector<std::unique_ptr<AST::TopLevel>> parse_namespace_members();
        std::unique_ptr<AST::EmitStatement> parse_emit_statement(bool inside_generic);
        bool at_const_if_statement() const;
        bool at_const_for_statement() const;
        bool at_const_break_statement() const;
        bool at_const_continue_statement() const;
        bool at_const_else_clause() const;
        bool compile_time_statement_allowed() const;
        std::unique_ptr<AST::TopLevel> parse_condition_statement();
        std::unique_ptr<AST::Statement> parse_condition_node(bool top_level);
        std::unique_ptr<AST::Statement> wrap_top_level_as_statement(
            std::unique_ptr<AST::TopLevel> item);
        std::unique_ptr<AST::ConditionalBlock> parse_conditional_block(
            bool top_level, bool consume_endif = true);
        std::unique_ptr<AST::Statement> parse_conditional_branch_top_level();
        std::unique_ptr<AST::Statement> parse_conditional_block_form_branch(
            bool top_level);
        bool at_conditional_branch_terminator() const;
        template<typename Item, typename ParseItem, typename AppendItem>
        void parse_conditional_branch_items(
            ParseItem parse_item, AppendItem append_item,
            RecoveryContext recovery);
        template<typename Item, typename ParseItem, typename AppendItem>
        void parse_braced_items(
            ParseItem parse_item, AppendItem append_item,
            RecoveryContext recovery, const char* failure_message) {
            while (current_.type != TokenType::RightBrace &&
                current_.type != TokenType::EndOfFile) {
                skip_newlines();

                if (current_.type == TokenType::RightBrace ||
                    current_.type == TokenType::EndOfFile) {
                    break;
                }

                if (in_error_recovery_) {
                    synchronize(recovery);
                    continue;
                }

                const std::size_t start = mark();
                const SourceLocation start_loc = current_location();
                std::unique_ptr<Item> item = parse_item();
                if (item != nullptr) {
                    append_item(std::move(item));
                    continue;
                }

                if (!in_error_recovery_) {
                    report_error(ErrorCode::ExpressionSyntaxError,
                        failure_message);
                }
                synchronize(recovery);
                ensure_progress(start);
                append_item(make_error_statement(start_loc));
            }
        }
        std::unique_ptr<AST::Expression> parse_condition_expression();
        std::unique_ptr<AST::Statement> parse_top_level_block();
        bool at_type_alias_declaration() const;
        std::unique_ptr<AST::TypeAliasDeclaration> parse_type_alias_declaration();
        std::unique_ptr<AST::Statement> parse_generic_compile_time_item();
        enum class PropertyArgumentMode {
            Type,
            CompileTimeExpression,
        };
        std::unique_ptr<AST::Expression> parse_property_argument(
            PropertyArgumentMode mode);
        bool check_identifier_name(std::string& out, const char* context);
        std::unique_ptr<AST::TopLevel> parse_generic_definition();
        bool parse_generic_arguments(AST::GenericDefinition* definition,
            bool parse_as_pattern);
        std::unique_ptr<AST::Block> parse_generic_member_block();
        std::unique_ptr<AST::Statement> parse_generic_member_item();
        void skip_generic_definition_tail();
        AST::Type make_generic_type(AST::GenericRef ref);
        std::vector<AST::GenericArgument> parse_generic_arguments();
        AST::GenericRef parse_generic_reference(std::string_view name,
            bool parse_member = true);
        AST::GenericConstraint parse_generic_constraint();
        std::unique_ptr<AST::TopLevel> parse_generic_member();
        std::unique_ptr<AST::Expression> parse_compile_time_expression();
        std::unique_ptr<AST::SpecialMemberFunction> parse_special_member_function();
        bool at_special_member_keyword() const;
        bool looks_like_generic_instantiation(
            bool allow_type_suffix_terminators = false);
        std::size_t scan_generic_instantiation_end();
        std::size_t scan_generic_instantiation_end_at(
            std::size_t index);
        bool at_struct_attribute() const;
        bool at_declaration_start();
        std::unique_ptr<AST::VariableDeclaration> parse_variable_declaration_with_type(
            AST::Type base_type, bool allow_empty_array = true);

        std::unique_ptr<AST::Statement> parse_statement();
        std::unique_ptr<AST::Statement> parse_declaration_or_statement();
        std::unique_ptr<AST::VariableDeclaration> parse_variable_declaration();
        std::unique_ptr<AST::IfStatement> parse_if_statement(bool compile_time = false,
            bool member_block = false, bool expect_const = true);
        std::unique_ptr<AST::ForStatement> parse_for_statement(bool compile_time = false,
            bool member_block = false, bool expect_const = true);
        std::unique_ptr<AST::WhileStatement> parse_while_statement();
        std::unique_ptr<AST::SwitchCaseStatement> parse_switch_statement();
        std::unique_ptr<AST::BreakStatement> parse_break_statement(
            bool compile_time = false);
        std::unique_ptr<AST::ContinueStatement> parse_continue_statement(
            bool compile_time = false);
        std::unique_ptr<AST::FallthroughStatement> parse_fallthrough_statement();
        std::unique_ptr<AST::ReturnStatement> parse_return_statement();
        std::unique_ptr<AST::Block> parse_control_body(
            bool require_block, const std::string& context,
            bool member_block = false);
        std::unique_ptr<AST::Block> parse_block();
        std::unique_ptr<AST::ExpressionStatement> parse_expression_statement();
        std::unique_ptr<AST::EmptyStatement> parse_empty_statement();

        AST::Type parse_type(bool allow_void = true,
            bool allow_function_suffix = true);
        AST::Type parse_type_specifier(bool allow_void = true);
        bool try_parse_size_align_type_argument(AST::Type& out);
        bool is_active_type_pack(const std::string& name) const;

        std::optional<AST::Type> parse_function_type_suffix(
            AST::Type base_type);

        struct ParsedVariableDeclarator {
            AST::Type type;
            std::optional<size_t> array_size;
            std::unique_ptr<AST::Expression> array_size_expr;
            std::optional<AST::Type> function_pointer_type;
        };

        struct TypeCandidate {
            AST::Type type;
            std::size_t end = 0;
        };

        struct ExpressionCandidate {
            std::unique_ptr<AST::Expression> expression;
            std::size_t end = 0;
        };

        struct StatementCandidate {
            bool has_type_candidate = false;
            bool prefer_type = false;
            AST::Type type_candidate;
            std::unique_ptr<AST::Expression> expression;
        };

        std::optional<TypeCandidate> try_parse_type_candidate(
            bool allow_void = true,
            bool allow_function_suffix = true,
            bool allow_free_type_names = false);
        std::optional<ExpressionCandidate> try_parse_expression_candidate(
            bool compile_time = false);
        bool type_candidate_can_stand(const AST::Type& type,
            bool allow_free_type_names = false) const;
        bool type_name_can_stand(const std::string& name,
            bool allow_free_type_names = false) const;
        bool expression_candidate_can_stand(
            const AST::Expression* expression) const;
        bool statement_is_single_logical_line(
            std::size_t start, std::size_t end) const;
        bool statement_candidate_is_call(
            const AST::Expression* expression) const;
        std::optional<StatementCandidate> try_parse_statement_candidate();

        std::optional<ParsedVariableDeclarator> finish_variable_declarator(
            SourceLocation loc, AST::Type type, bool allow_empty_array,
            bool reject_array_of_void, bool record_function_pointer_type,
            const std::string& void_message);

        std::unique_ptr<AST::Initializer> parse_optional_variable_initializer(
            const std::string& error_message);

        AST::Type finish_declarator_type(AST::Type base, bool allow_empty_array,
            std::optional<size_t>* out_array_size = nullptr,
            std::unique_ptr<AST::Expression>* out_size_expr = nullptr);

        std::pair<std::vector<AST::Type>, std::vector<std::string>> parse_parameter_list(
            std::vector<std::unique_ptr<AST::Expression>>* defaults = nullptr,
            bool* out_variadic = nullptr,
            bool* out_c_variadic = nullptr);

        std::unique_ptr<AST::Initializer> parse_initializer();

        std::unique_ptr<AST::Expression> parse_expression();
        std::unique_ptr<AST::Expression> parse_assignment_expression();
        std::unique_ptr<AST::Expression> parse_assignment_expression_tail(
            std::unique_ptr<AST::Expression> left);
        std::unique_ptr<AST::Expression> parse_conditional_expression();
        std::unique_ptr<AST::Expression> parse_logical_or_expression();
        std::unique_ptr<AST::Expression> parse_logical_and_expression();
        std::unique_ptr<AST::Expression> parse_bitwise_expression();
        std::unique_ptr<AST::Expression> parse_comparison_expression();
        std::unique_ptr<AST::Expression> parse_shift_expression();
        std::unique_ptr<AST::Expression> parse_additive_expression();
        std::unique_ptr<AST::Expression> parse_multiplicative_expression();
        std::unique_ptr<AST::Expression> parse_power_expression();
        std::unique_ptr<AST::Expression> parse_unary_expression();
        std::unique_ptr<AST::Expression> parse_postfix_expression();
        std::unique_ptr<AST::Expression> parse_primary_expression();
        std::unique_ptr<AST::Expression> parse_reflect_expression();

        bool parse_conversion_target_type(AST::Type& out, bool allow_void,
            const char* keyword);

        std::unique_ptr<AST::Expression> parse_postfix_operator(
            std::unique_ptr<AST::Expression> base);

        bool declaration_name_after_star_suffix(std::size_t index) const;
        bool declaration_name_after_pointer_suffix(std::size_t index) const;
        bool starts_known_type() const;
        std::size_t scan_parenthesized_parameter_list(
            std::size_t index) const;
        bool starts_generic_reference() const;
        bool try_parse_generic_reference(AST::GenericRef& out,
            bool parse_member = true);
        static bool starts_compile_time_operand(TokenType type);

        std::vector<std::unique_ptr<AST::Expression>> parse_argument_list();

        std::unique_ptr<AST::Expression> parse_optional_expression();

        bool is_stmt_end() const;
        bool expect_stmt_end(const std::string& context);

        std::optional<size_t> try_parse_integer_literal();

        SourceLocation current_location() const;

        enum class DeclaredNameKind {
            Unknown,
            Type,
            Value,
            Ambiguous,
        };

        struct DeclarationScope {
            std::unordered_set<std::string> type_names;
            std::unordered_set<std::string> value_names;
            std::unordered_set<std::string> function_names;
            std::unordered_set<std::string> generic_names;
            std::unordered_map<std::string, DeclaredNameKind> imports;
            std::unordered_map<std::string, std::string> namespace_aliases;
            std::vector<std::string> access_namespaces;
        };

        std::vector<DeclarationScope> declaration_scopes_;
        std::function<std::optional<DeclaredNames>(
            const std::string&)> guide_declaration_lookup_;

        class DeclarationScopeGuard {
        public:
            explicit DeclarationScopeGuard(Parser& parser);
            ~DeclarationScopeGuard();

            DeclarationScopeGuard(const DeclarationScopeGuard&) = delete;
            DeclarationScopeGuard& operator=(const DeclarationScopeGuard&) =
                delete;

        private:
            Parser& parser_;
        };

        void push_declaration_scope();
        void pop_declaration_scope();
        std::string qualified_declaration_name(
            const std::vector<std::string>& path) const;
        DeclaredNameKind declared_name_kind(
            const std::vector<std::string>& path) const;
        DeclaredNameKind declared_name_kind(std::string_view name) const;
        void declare_type_name(std::string_view name);
        void declare_value_name(std::string_view name);
        void declare_value_name_in_parent(std::string_view name);
        void declare_function_name(std::string_view name);
        void declare_generic_name(std::string_view name);
        void declare_namespace_name(std::string_view name);
        void apply_guide_declarations(const std::string& path);
        void import_access_namespace(const std::vector<std::string>& path);
        std::optional<std::string> resolve_namespace_reference(
            const std::vector<std::string>& path) const;
        void merge_declarations(const DeclaredNames& declarations);
    };

}

#endif
