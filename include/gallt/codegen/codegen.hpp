#ifndef GALLT_CODEGEN_CODEGEN_HPP
#define GALLT_CODEGEN_CODEGEN_HPP
#include "codegen_abi.hpp"
#include "export_policy.hpp"
#include "../common/diagnostics.hpp"
#include "../parser/ast.hpp"
#include "../parser/type_layout.hpp"
#include <string>
#include <deque>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace gallt {

    class CodeGenerator {
    public:
        CodeGenerator(AST::Program* program,
            const std::unordered_map<const AST::Expression*, AST::Type>& expression_types,
            const std::unordered_map<const AST::PrimaryExpression*,
                const AST::FunctionDefinition*>& resolved_functions = {},
            const std::unordered_map<const AST::PrimaryExpression*,
                const AST::ExternDeclaration*>& resolved_externs = {},
            const std::unordered_map<const AST::Expression*,
                AST::FunctionDefinition*>& resolved_operators = {},
            const std::unordered_set<std::string>& referenced_builtins = {},
            DiagnosticEngine* diagnostics = nullptr,
            int debug_symbols_level = 0,
            bool emit_entry_point = true,
            bool runtime_none = false,
            bool gallt_abi = false,
            const std::unordered_map<const AST::PostfixExpression*,
                const AST::Initializer*>* constexpr_initializers = nullptr,
            const ExportPolicy* export_policy = nullptr);

        bool generate();

        const std::string& ir() const { return ir_; }

        const std::vector<std::string>& link_libraries() const { return link_libraries_; }

        const std::vector<std::string>& visible_export_symbols() const {
            return visible_export_symbols_;
        }

        const std::vector<ExportValidationError>& export_validation_errors() const {
            return export_validation_errors_;
        }

    private:
        AST::Program* program_;
        std::unordered_map<const AST::Expression*, AST::Type> expression_types_;
        std::unordered_map<const AST::PrimaryExpression*, const AST::FunctionDefinition*>
            resolved_functions_;
        const std::unordered_map<const AST::PrimaryExpression*, const AST::ExternDeclaration*>&
            resolved_externs_;
        const std::unordered_map<const AST::Expression*, AST::FunctionDefinition*>&
            resolved_operators_;
        const std::unordered_set<std::string>& referenced_builtins_;
        DiagnosticEngine* diagnostics_ = nullptr;
        int debug_level_ = 0;
        bool emit_entry_point_ = true;
        bool runtime_none_ = false;
        bool gallt_abi_ = false;
        const ExportPolicy* export_policy_ = nullptr;
        TargetAbiKind target_abi_ = TargetAbiKind::WindowsX64;
        FunctionAbiPlan current_function_plan_;
        std::vector<AbiThunkRequest> abi_thunks_;
        std::unordered_map<std::string, std::string> abi_thunk_symbols_;
        unsigned abi_thunk_counter_ = 0;
        const std::unordered_map<const AST::PostfixExpression*,
            const AST::Initializer*>* constexpr_initializers_ = nullptr;
        bool debug_location_valid_ = false;
        SourceLocation debug_location_;
        unsigned debug_next_id_ = 5;
        unsigned debug_subprogram_id_ = 0;
        unsigned debug_shared_subroutine_id_ = 0;
        unsigned debug_expression_id_ = 0;
        std::string debug_source_file_;
        std::string debug_source_dir_;
        std::vector<std::string> debug_metadata_;
        std::unordered_map<std::string, unsigned> debug_type_ids_;
        std::unordered_map<std::string, unsigned> debug_location_ids_;
        std::unordered_map<std::string, unsigned> debug_subroutine_ids_;
        std::vector<unsigned> debug_global_expression_ids_;
        std::string ir_;
        std::vector<std::string> link_libraries_;
        std::vector<AST::StructDefinition*> struct_defs_;
        std::unordered_map<std::string, AST::StructDefinition*> struct_by_name_;
        std::vector<std::unordered_map<std::string, AST::StructDefinition*>>
            struct_scopes_;
        std::vector<std::unordered_map<std::string, AST::StructDefinition*>>
            struct_name_scopes_;
        std::unordered_map<const AST::StructDefinition*, std::string>
            struct_ir_names_;
        unsigned local_struct_counter_ = 0;
        struct LocalInfo {
            AST::Type type;
            std::string address;
            bool is_constant = false;
            std::string constant_text;
            const AST::Expression* constant_expr = nullptr;
        };
        struct ConstantNumeric {
            long long int_value = 0;
            double float_value = 0.0;
            bool is_float = false;
        };
        struct CleanupRecord {
            AST::Type type;
            std::string address;
        };
        std::vector<AST::VariableDeclaration*> global_vars_;
        std::vector<AST::VariableDeclaration*> const_globals_;
        std::vector<AST::VariableDeclaration*> runtime_globals_;
        std::vector<std::string> constant_aggregate_globals_;
        unsigned constant_aggregate_counter_ = 0;
        std::unordered_map<std::string, ConstantNumeric> constant_values_;
        std::vector<std::unordered_map<std::string, ConstantNumeric>>
            constant_scopes_;
        enum class LifecycleKind {
            Constructor,
            Destructor,
            CopyConstructor,
            MoveConstructor,
            CopyAssignment,
            MoveAssignment
        };
        bool emitting_lifecycle_body_ = false;
        const AST::StructDefinition* lifecycle_owner_ = nullptr;
        std::unordered_map<std::string, std::pair<AST::StructDefinition*, LifecycleKind>>
            lifecycle_catalog_;
        std::unordered_set<const AST::StructDefinition*> instantiated_structs_;
        std::unordered_set<std::string> emitted_lifecycle_bodies_;
        std::vector<CleanupRecord> statement_temporaries_;
        std::unordered_map<std::string, LocalInfo> global_symbols_;
        std::unordered_map<std::string, AST::FunctionDefinition*> function_by_name_;
        std::unordered_map<std::string, AST::ExternDeclaration*> extern_by_name_;
        std::vector<std::string> exported_functions_;
        std::vector<std::string> visible_export_symbols_;
        std::vector<ExportValidationError> export_validation_errors_;
        struct DefinedFunctionInfo {
            bool externalizable = true;
            bool required = false;
        };
        std::unordered_map<std::string, DefinedFunctionInfo> defined_functions_;
        struct StringLiteralConstant {
            std::string bytes;
            std::string llvm_name;
        };
        std::vector<StringLiteralConstant> string_literals_;
        std::unordered_map<std::string, std::string> string_literal_ids_;
        std::vector<std::unique_ptr<AST::Expression>> operator_extra_nodes_;
        std::deque<std::string> lexeme_pool_;

        std::vector<std::string> lines_;
        unsigned temp_counter_ = 0;
        unsigned label_counter_ = 0;
        std::string current_label_;
        std::unordered_set<std::string> emitted_labels_;
        bool current_block_terminated_ = true;

        bool struct_requires_indirect_abi(const AST::Type& type) const;
        bool returns_via_sret(const AST::Type& type) const;
        std::string current_sret_pointer_;
        std::vector<std::string> pending_sret_destinations_;

        std::vector<std::string> hoisted_allocas_;
        std::size_t hoist_insert_index_ = 0;

        std::string new_temp(const char* hint);
        std::string new_label(const char* hint);
        std::string emit_alloca(const std::string& type_text, const char* hint);
        void flush_hoisted_allocas();
        void emit_line(const std::string& line);
        void start_block(const std::string& label);
        std::string llvm_type(const AST::Type& type) const;
        std::string struct_type_name(const std::string& name) const;
        std::string struct_type_name(const AST::StructDefinition* def) const;
        const AST::StructDefinition* lookup_struct_definition(
            const std::string& name) const;
        const AST::StructDefinition* lookup_struct_definition(
            const AST::Type& type) const;

        void collect_structs();
        void collect_structs_in_statement(AST::Statement* stmt);

        class StructCollectRewriter;
        class StatementEmitter;
        bool type_contains_string(const AST::Type& type);

        void emit_preamble();
        void collect_debug_source_file();
        unsigned next_debug_id();
        unsigned debug_type_id(const AST::Type& type);
        unsigned debug_subroutine_id(const AST::Type& return_type,
            const std::vector<AST::Type>& parameters);
        unsigned debug_location_id(const SourceLocation& location);
        void begin_debug_function(AST::FunctionDefinition* func, std::string& suffix);
        void emit_debug_local_variable(const std::string& name, const AST::Type& type,
            const std::string& address, const SourceLocation& location);
        void emit_debug_metadata();
        void emit_struct_types();
        void emit_string_constants();
        void emit_runtime_declarations();
        void emit_function_declarations();
        void emit_functions();
        void emit_lifecycle_functions();
        void register_lifecycle_symbols();
        void require_lifecycle_functions(const AST::Type& type);
        void require_lifecycle_functions(const AST::StructDefinition* def);
        void emit_lifecycle_body(AST::StructDefinition* def, LifecycleKind kind,
            const std::string& name);
        std::string lifecycle_symbol(const AST::StructDefinition* def,
            LifecycleKind kind) const;
        bool ast_function_exists(const std::string& name) const;
        void collect_global_variables();
        void collect_function_signatures();
        void emit_global_variables();
        void emit_global_initializer();
        void emit_global_deinit_function();
        void emit_main_wrapper();
        void emit_initializer_to_address(AST::VariableDeclaration* decl,
            const std::string& address);
        std::string function_llvm_name_for_source(std::string_view name) const;
        std::string source_function_symbol_name(std::string_view name) const;
        std::string source_function_symbol(const std::string& name) const;
        std::string export_bridge_symbol_name(std::string_view name) const;
        std::string export_callback_symbol_name(std::string_view name,
            const AST::Type& return_type,
            const std::vector<AST::Type>& parameters) const;
        bool export_wrapper_is_external(std::string_view name) const;
        std::string export_function_address_symbol(
            const AST::FunctionDefinition* function) const;
        bool is_exported_function(const std::string& name) const;
        std::string function_linkage(const std::string& symbol,
            bool externalizable, bool required);
        void validate_export_policy();
        AbiConvention function_pointer_convention() const {
            return gallt_abi_ ? AbiConvention::GalltNative
                              : AbiConvention::PlatformC;
        }
        AbiBoundaryKind function_pointer_boundary() const {
            return AbiBoundaryKind::Internal;
        }
        AbiConvention function_definition_convention() const {
            return function_pointer_convention();
        }
        AbiBoundaryKind function_definition_boundary(
            const AST::FunctionDefinition*) const {
            return AbiBoundaryKind::Internal;
        }
        AbiConvention extern_call_convention(
            const AST::ExternDeclaration* external) const {
            return gallt_abi_ && !external->c_variadic
                ? AbiConvention::GalltNative
                : AbiConvention::PlatformC;
        }
        AbiBoundaryKind extern_call_boundary() const {
            return AbiBoundaryKind::ExternC;
        }
        bool function_has_pack_parameter(
            const AST::FunctionDefinition* function) const {
            return function != nullptr && function->is_variadic &&
                !function->parameters.empty() &&
                function->param_names.size() == function->parameters.size() &&
                !function->param_names.back().empty();
        }
        std::string module_local_prefix() const {
            return runtime_none_ ? std::string("internal ") : std::string();
        }
        std::string function_reference(const std::string& name);
        std::string function_reference_for(const AST::PrimaryExpression* callee);
        std::string function_address_reference_for(
            const AST::PrimaryExpression* callee);
        std::string function_address_reference(const std::string& name);
        void declare_weak_export_callback(const std::string& symbol);
        std::string select_export_callback_address(
            const AST::ExternDeclaration* external,
            const std::string& fallback);
        void emit_extern_string_return_cleanup(
            const AST::ExternDeclaration* external,
            const std::string& returned_pointer,
            AbiTransferKind transfer);
        const AST::FunctionDefinition* function_for_reference(
            const std::string& reference) const;
        std::string extern_ir_symbol(const AST::ExternDeclaration* ext) const;
        mutable std::unordered_map<const AST::ExternDeclaration*, std::string> extern_ir_symbols_;
        mutable std::unordered_set<std::string> declared_extern_symbols_;
        std::unordered_set<std::string> declared_weak_export_callbacks_;
        std::string string_cstr_pointer(const std::string& value);
        std::string owned_c_string_pointer(const std::string& value);
        std::string c_string_to_gallt_string(
            const std::string& value, const char* hint);

        void emit_function(AST::FunctionDefinition* func);
        AST::FunctionDefinition* current_function_ = nullptr;
        std::vector<std::string> break_labels_;
        std::vector<std::size_t> break_cleanup_depths_;
        std::vector<std::string> continue_labels_;
        std::vector<std::size_t> continue_cleanup_depths_;
        std::vector<bool> continue_reachability_;
        struct SwitchContext {
            std::string end_label;
            std::vector<std::string> clause_labels;
            std::size_t current_clause = 0;
            std::size_t clause_cleanup_depth = 0;
        };
        std::vector<SwitchContext> switch_stack_;
        void emit_statement(AST::Statement* stmt);
        void destroy_statement_temporaries();
        void destroy_statement_temporaries(std::size_t first);
        void emit_block(AST::Block* block, bool new_scope);
        void emit_variable_declaration(AST::VariableDeclaration* decl);
        bool fold_constant_declaration(AST::VariableDeclaration* decl, LocalInfo& info);
        bool build_static_global_initializer(AST::VariableDeclaration* decl,
            std::string& initializer);
        bool fold_constant_aggregate(AST::VariableDeclaration* decl, LocalInfo& info);
        bool build_constant_initializer(const AST::Initializer* init,
            const AST::Type& type, std::string& out, bool include_type = true);
        bool build_constant_scalar(const AST::Expression* expr,
            const AST::Type& type, std::string& out);
        bool evaluate_scalar_constant(const AST::Expression* expr,
            const AST::Type& type, ConstantNumeric& out,
            bool resolve_layout);
        bool emit_constant_storage_initializer(const AST::Initializer* init,
            const AST::Type& type, const std::string& address,
            bool zero_initialize_unprovided = true);
        const AST::Initializer* struct_member_initializer(
            const AST::ArrayInitializer* init,
            const AST::StructDefinition* definition,
            std::size_t index) const;
        std::size_t initializer_element_count(const AST::Type& type,
            const AST::ArrayInitializer* init) const;
        void emit_constant_aggregate_globals();
        void emit_expression_statement(AST::ExpressionStatement* stmt);

        std::vector<std::unordered_map<std::string, LocalInfo>> scopes_;
        std::vector<std::vector<CleanupRecord>> cleanup_scopes_;
        LocalInfo* lookup_local(const std::string& name);
        const ConstantNumeric* lookup_constant_numeric(
            const std::string& name) const;
        void push_scope();
        void pop_scope();
        void register_string_cleanup(const std::string& address, const AST::Type& type);
        void emit_destroy_string_at(const AST::Type& type, const std::string& address);
        void destroy_active_cleanup_scopes(std::size_t until_depth);
        void discard_current_cleanup_scope();

        enum class ResourceOwnership {
            None,
            NonOwning,
            Owning
        };

        struct ExprValue {
            AST::Type type;
            std::string value;
            std::string address;
            bool is_lvalue = false;
            std::string owned_string;
            ResourceOwnership ownership = ResourceOwnership::None;
            bool value_is_pointer_value = false;
        };
        struct UnionInitialization {
            bool valid = false;
            const AST::StructDefinition::Member* member = nullptr;
            const AST::Initializer* initializer = nullptr;
            bool zero_initialize = false;
        };

        bool materialize_constexpr_aggregate(const AST::Initializer* init,
            const AST::Type& type, ExprValue& out);
        ExprValue gen_expr(AST::Expression* expr);
        struct VariadicPackLocal {
            std::string name;
            AST::Type element;
            std::string data_slot;
            std::string length_slot;
        };
        std::vector<VariadicPackLocal> variadic_locals_;
        const VariadicPackLocal* find_variadic_local(const std::string& name) const;
        static bool pack_identifier_base(const AST::Expression* expr,
            std::string& out);
        static std::string zero_initializer_text(const AST::Type& type);
        std::string pack_data_value(const VariadicPackLocal& pack);
        std::string pack_length_value(const VariadicPackLocal& pack);
        std::string pack_element_address(const VariadicPackLocal& pack,
            const std::string& index);
        ExprValue pack_guarded_element(const VariadicPackLocal& pack,
            const std::string& index);
        ExprValue gen_pack_property(AST::PostfixExpression* expr,
            const VariadicPackLocal& pack);
        ExprValue gen_pack_subscript(AST::PostfixExpression* expr,
            const VariadicPackLocal& pack);
        bool gen_variadic_call_arguments(std::vector<AST::Expression*>& all_args,
            const AST::Type& element, std::size_t fixed,
            std::vector<std::string>& ir_args,
            std::vector<std::string>& ir_arg_types, std::vector<std::string>& owned_args,
            std::string& heap_storage);
        void store_pack_element(const AST::Type& element, const std::string& slot,
            AST::Expression* expr, std::vector<std::string>& owned_args);
        bool emit_output_pack_expansion(AST::Expression* expr, bool use_stderr);
        void emit_output_value(const AST::Type& type, const std::string& address,
            const std::string& value, bool use_stderr);
        bool gen_operator_call(AST::Expression* expr, ExprValue& out);
        ExprValue emit_operator_invocation(AST::FunctionDefinition* callee,
            std::vector<AST::Expression*>& final_arguments, bool postfix_dummy,
            SourceLocation loc);
        ExprValue gen_primary(AST::PrimaryExpression* expr);
        ExprValue gen_unary(AST::UnaryExpression* expr);
        ExprValue gen_postfix(AST::PostfixExpression* expr);
        ExprValue gen_binary_string_plus(AST::Expression* left, AST::Expression* right);
        std::string string_value_or_converted(const ExprValue& v, bool* owned_temp = nullptr);
        void destroy_owned_string(ExprValue& value);
        std::string gen_address(AST::Expression* expr);
        std::string gen_pointer_value(AST::Expression* expr);

        void emit_string_assign(const std::string& dest_address, const ExprValue& source);
        void emit_struct_brace_initialization(const std::string& address,
            const AST::Type& struct_type, AST::ArrayInitializer* init);
        UnionInitialization union_initialization(
            const AST::StructDefinition* definition,
            const AST::ArrayInitializer* init, bool zero_if_empty) const;
        bool struct_member_needs_default_initialization(
            const AST::StructDefinition::Member& member);
        bool emit_struct_member_initialization(
            const AST::StructDefinition::Member& member,
            const std::string& field_address,
            bool fallback_after_declared_initializer);
        void emit_constructor_member_defaults(const std::string& address,
            const AST::StructDefinition* def);
        void emit_initialize_string_members(const AST::Type& type,
            const std::string& address);
        void emit_array_brace_initialization(const std::string& address,
            const AST::Type& array_type, AST::ArrayInitializer* init);
        std::string emit_aggregate_assign(const std::string& dest_address,
            const AST::Type& dest_type, ExprValue& source, bool is_assignment = false,
            bool prefer_move = false);
        bool aggregate_parameter_uses_pointer(const AST::Type& type) const;
        std::string abi_physical_ir_type(
            const AbiPhysicalType& type) const;
        std::string abi_piece_ir_type(const AbiPiece& piece) const;
        std::string abi_attribute_text(AbiValueAttribute attribute) const;
        std::string abi_sret_attribute(const AbiReturnPlan& plan) const;
        std::string abi_byval_type(const AbiParamPlan& plan) const;
        FunctionAbiPlan plan_function_abi(AbiConvention convention,
            AbiBoundaryKind boundary,
            const AST::Type& return_type,
            const std::vector<AST::Type>& parameters,
            bool c_variadic = false) const;
        FunctionAbiPlan function_definition_plan(
            const AST::FunctionDefinition* function) const;
        bool abi_plans_compatible(const FunctionAbiPlan& left,
            const FunctionAbiPlan& right) const;
        std::string abi_return_llvm_type(const AbiReturnPlan& plan) const;
        std::string abi_parameter_signature(const AbiParamPlan& plan,
            const std::string& name) const;
        std::vector<std::string> abi_parameter_ir_types(
            const FunctionAbiPlan& plan) const;
        std::string abi_source_address(const AST::Type& type,
            ExprValue& value, const char* hint);
        std::string pack_abi_piece(const std::string& source_address,
            const AbiPiece& piece);
        void unpack_abi_piece(const std::string& destination_address,
            const AbiPiece& piece, const std::string& incoming);
        void zero_abi_storage(const std::string& address, std::size_t size);
        std::string abi_unpack_return_object(
            const AST::Type& type, const AbiReturnPlan& plan,
            const std::string& incoming, const char* hint);
        std::string abi_pack_aggregate_return(
            const AbiReturnPlan& plan, const std::string& object_address,
            const char* hint);
        std::string ensure_abi_thunk(const std::string& target,
            const AST::Type& return_type,
            const std::vector<AST::Type>& parameters,
            AbiConvention outer_convention,
            AbiBoundaryKind outer_boundary,
            AbiConvention target_convention,
            AbiBoundaryKind target_boundary,
            bool variadic = false, bool c_variadic = false);
        void emit_abi_adaptor(const FunctionAbiPlan& outer_plan,
            const FunctionAbiPlan& target_plan,
            const std::string& outer_symbol,
            const std::string& symbol_name,
            const std::string& target_symbol,
            bool externalizable,
            bool force_external,
            const AST::Type& return_type,
            const std::vector<AST::Type>& parameters,
            bool variadic);
        void emit_abi_thunks();
        std::string aggregate_argument_pointer(const AST::Type& type, ExprValue& value);
        void emit_memberwise_copy(const AST::Type& type, const std::string& dst,
            const std::string& src, bool is_assignment);
        void emit_memberwise_move(const AST::Type& type, const std::string& dst,
            const std::string& src, bool is_assignment);
        void emit_deep_copy(const AST::Type& type, const std::string& dst,
            const std::string& src, bool root = true);
        void emit_shallow_copy(const AST::Type& type, const std::string& dst,
            const std::string& src);
        bool type_is_copyable(const AST::Type& type) const;
        bool type_is_movable(const AST::Type& type) const;
        bool type_is_copy_assignable(const AST::Type& type) const;
        bool type_is_move_assignable(const AST::Type& type) const;
        bool type_is_trivial(const AST::Type& type) const;
        bool type_has_observable_transfer(const AST::Type& type) const;
        bool type_has_nontrivial_transfer(const AST::Type& type) const;
        bool type_contains_pointer(const AST::Type& type) const;
        std::string operand_address(AST::Expression* expr, AST::Type* out_type = nullptr);
        bool materialize_value_view(ExprValue& value, const char* hint);
        std::string aggregate_value(ExprValue& value);
        ExprValue gen_aggregate_argument_source(
            AST::Expression* expr, const AST::Type& want);
        bool type_needs_cleanup(const AST::Type& type);
        std::string transfer_parameter_object(const AST::Type& type,
            ExprValue& value, bool move);
        static bool expression_is_lvalue(const AST::Expression* expr);
        static AST::Expression* unwrap_copy_move_argument(AST::Expression* argument,
            bool& explicit_move, bool& explicit_copy);
        std::string aggregate_call_argument(const AST::Type& want, ExprValue& value,
            bool move);
        bool append_call_argument(const AbiParamPlan& parameter,
            const AST::Type& want, AST::Expression* argument,
            bool direct_c_extern,
            std::vector<std::string>& rendered_args,
            std::vector<std::string>& owned_args);
        void collect_constructor_defaults(const std::string& ctor_name,
            std::vector<AST::Expression*>& args);
        int default_constructor_index(const AST::StructDefinition* def);
        bool emit_struct_default_constructor(const std::string& address,
            const AST::StructDefinition* def, SourceLocation loc);
        void emit_explicit_constructor_call(const std::string& address,
            const std::string& ctor_name,
            std::vector<AST::Expression*>& arguments, SourceLocation loc);
        bool emit_constructor_call(const std::string& address,
            const std::string& ctor_name,
            const AST::FunctionDefinition* ctor_def,
            std::vector<AST::Expression*> arguments);
        AST::FunctionDefinition* constructor_function_for(
            const AST::StructDefinition* def,
            const std::vector<AST::Type>& user_parameters) const;
        void emit_struct_return(AST::Expression* expr, const AST::Type& type,
            const std::string& sret);
        bool is_sret_returning_call(AST::Expression* expr) const;
        bool deep_copyable_pointee(const AST::Type& pointer_type) const;
        bool type_is_implementation_trivial(const AST::Type& type) const;

        std::string convert_value(const std::string& value, const AST::Type& from, const AST::Type& to);
        std::string truth_condition(const std::string& value, const AST::Type& type);
        std::string equality_predicate(const ExprValue& left, const ExprValue& right);
        std::string to_i64_value(const std::string& value, const AST::Type& type);
        AST::Type resolved_type(const AST::Expression* expr) const;

        void emit_output_call(AST::PostfixExpression* call, bool use_stderr);
        void emit_input_call(AST::PostfixExpression* call, ExprValue& result);
        void emit_free_call(AST::PostfixExpression* call);
        ExprValue emit_size_align_call(AST::PostfixExpression* call, bool is_size);
        std::vector<ExprValue> generate_builtin_arguments(
            AST::PostfixExpression* call, const std::string& name);
        void destroy_builtin_temporaries(const std::vector<ExprValue>& arguments);
        ExprValue emit_string_builtin_call(AST::PostfixExpression* call,
            const std::string& name);
        std::string builtin_function_reference(const std::string& name);
        void emit_builtin_function_wrappers();

        std::size_t type_size(const AST::Type& type) const;
        std::size_t type_align(const AST::Type& type) const;
        type_layout::StructDefinitionLookup struct_definition_lookup() const;
        bool storage_layout_of(const AST::Type& type,
            std::size_t& size, std::size_t& align) const;
        bool union_storage_layout(
            const AST::StructDefinition* definition,
            type_layout::UnionStorageLayout& layout) const;
    };

}

#endif
