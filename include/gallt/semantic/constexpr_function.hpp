#ifndef GALLT_SEMANTIC_CONSTEXPR_FUNCTION_HPP
#define GALLT_SEMANTIC_CONSTEXPR_FUNCTION_HPP

#include "../parser/ast.hpp"
#include "reflection.hpp"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace gallt {

    struct ConstexprValue {
        AST::Type type;
        long long int_value = 0;
        double float_value = 0.0;
        std::string string_value;
        std::vector<ConstexprValue> elements;
        std::shared_ptr<AST::Type> reflected_type;
        std::string address_value;
        bool is_address = false;
        bool address_is_function = false;

        bool valid() const { return type.kind != AST::TypeKind::Error; }

        static ConstexprValue invalid();
        static ConstexprValue make_void();
        static ConstexprValue make_integer(long long value, const AST::Type& type);
        static ConstexprValue make_floating(double value, const AST::Type& type);
        static ConstexprValue make_bool(bool value);
        static ConstexprValue make_string(std::string value);
        static ConstexprValue make_struct(std::string name,
            std::vector<ConstexprValue> members);
        static ConstexprValue make_array(const AST::Type& element_type,
            std::vector<ConstexprValue> elements);
        static ConstexprValue make_reflect(
            const AST::ReflectExpression* target);
        static ConstexprValue make_reflect(
            const AST::Type& type);
        static ConstexprValue make_address(std::string address,
            bool is_function);

        bool is_arithmetic_value() const {
            return type.is_arithmetic();
        }

        bool as_bool() const;
        long long as_integer() const;
        double as_floating() const;
    };

    enum class ConstexprFailure {
        None,
        Unsupported,
        LimitExceeded,
    };

    enum class ConstexprFailureReason {
        None,
        InvalidOperation,
        InvalidEvaluationState,
        MissingValue,
        ConversionFailure,
    };

    std::string_view constexpr_failure_reason_text(
        ConstexprFailureReason reason);

    class ConstexprInterpreter {
    public:
        static constexpr std::size_t kDefaultCallDepth = 2048;
        static constexpr std::size_t kDefaultMaxSteps = 200000;
        static constexpr std::uint64_t kDefaultMaxIntegerExponent = 64;

        static long long wrap_integer(long long value, AST::TypeKind kind);

        struct Host {
            std::function<bool(const std::string& name, ConstexprValue& out)>
                lookup_constant;
            std::function<const AST::FunctionDefinition*(const std::string& name,
                const std::vector<ConstexprValue>& arguments)> resolve_function;
            std::function<const AST::FunctionDefinition*(
                const AST::Expression* expression)> resolve_operator;
            std::function<const AST::FunctionDefinition*(
                const AST::Expression* expression,
                const std::vector<ConstexprValue>& arguments)>
                resolve_operator_overload;
            std::function<bool(
                const AST::Expression* expression,
                const std::vector<ConstexprValue>& arguments)>
                operator_may_match_prefix;
            std::function<bool(const AST::Type& type, std::size_t& size,
                std::size_t& align)> layout_of_type;
            std::function<bool(const std::string& name, std::size_t& size,
                std::size_t& align)> layout_of_name;
            std::function<const AST::StructDefinition*(const std::string& name)>
                lookup_struct;
            std::function<bool(const AST::ReflectExpression* expression,
                AST::Type& type)> resolve_reflect_type;
            std::function<bool(const AST::Expression* expression,
                std::string& address, bool& is_function)> lookup_address;
            std::function<bool(const AST::Type& reflected_type,
                std::string_view property, ConstexprValue& out)>
                reflection_property;
            std::function<void(
                const ReflectionEvaluation& result,
                SourceLocation location)> reflection_error;
            std::function<void(
                SourceLocation location,
                const std::string& message)> static_assertion_failed;
        };

        ConstexprInterpreter() = default;
        explicit ConstexprInterpreter(Host host);

        void set_host(Host host) { host_ = std::move(host); }
        const Host& host() const { return host_; }

        bool call(const AST::FunctionDefinition* function,
            const std::vector<ConstexprValue>& arguments, ConstexprValue& out);
        bool call_builtin(std::string_view name,
            const std::vector<ConstexprValue>& arguments, ConstexprValue& out);

        bool evaluate(const AST::Expression* expr, ConstexprValue& out);

        bool evaluate_initializer(const AST::Initializer* init,
            const AST::Type& type, ConstexprValue& out);

        ConstexprFailure failure() const { return failure_; }
        ConstexprFailureReason failure_reason() const { return failure_reason_; }
        bool resource_budget_exhausted() const {
            return resource_budget_exhausted_;
        }

        void reset_failure() {
            failure_ = ConstexprFailure::None;
            failure_reason_ = ConstexprFailureReason::None;
            resource_budget_exhausted_ = false;
        }

        void set_call_depth_limit(std::size_t limit) { call_depth_limit_ = limit; }
        void set_max_steps(std::size_t limit) { max_steps_ = limit; }
        void set_max_integer_exponent(std::uint64_t limit) {
            max_integer_exponent_ = limit;
        }

        static bool coerce(const ConstexprValue& value, const AST::Type& target,
            ConstexprValue& out);

        bool default_value(const AST::Type& type, ConstexprValue& out);

        static bool is_compilable_type(const AST::Type& type,
            const std::function<const AST::StructDefinition*(const std::string&)>& lookup);

    private:
        enum class ArithmeticOp { Add, Subtract, Multiply, Divide, Remainder, Power };
        enum class CompareOp { Greater, Less, Equal, NotEqual, GreaterEqual, LessEqual };
        enum class BitwiseOp { And, Xor, Or };
        enum class ShiftOp { Left, Right };
        enum class AssignOp {
            Assign, Add, Subtract, And, Or, Xor, ShiftLeft, ShiftRight
        };

        struct Control {
            enum class Kind {
                Normal, Break, Continue, Fallthrough, Return, TailCall
            } kind = Kind::Normal;
            ConstexprValue value;
            const AST::FunctionDefinition* tail_function = nullptr;
            std::vector<ConstexprValue> tail_arguments;
        };

        Host host_;
        std::vector<std::unordered_map<std::string, ConstexprValue>> scopes_;
        ConstexprFailure failure_ = ConstexprFailure::None;
        ConstexprFailureReason failure_reason_ =
            ConstexprFailureReason::None;
        bool resource_budget_exhausted_ = false;
        std::size_t call_depth_ = 0;
        std::size_t call_depth_limit_ = kDefaultCallDepth;
        std::size_t steps_ = 0;
        std::size_t max_steps_ = kDefaultMaxSteps;
        std::uint64_t max_integer_exponent_ = kDefaultMaxIntegerExponent;

        bool fail(ConstexprFailure failure);
        bool fail(ConstexprFailureReason reason);
        bool fail(ConstexprFailure failure, ConstexprFailureReason reason);
        bool report_resource_budget_exhausted();

        bool eval(const AST::Expression* expr, ConstexprValue& out);
        bool eval_reflection_state(
            const AST::Expression* expression,
            ReflectionEvaluation& out, bool& recognized);
        bool eval_operator(const AST::Expression* expr,
            const AST::FunctionDefinition* function, ConstexprValue& out);
        bool try_eval_operator(const AST::Expression* expr,
            const std::vector<ConstexprValue>& arguments,
            ConstexprValue& out, bool& handled);
        bool eval_primary(const AST::PrimaryExpression* expr, ConstexprValue& out);
        bool eval_postfix(const AST::PostfixExpression* expr, ConstexprValue& out);
        bool eval_call(const AST::PostfixExpression* expr, ConstexprValue& out);
        bool eval_named_call(const std::string& name,
            const AST::PostfixExpression* call, ConstexprValue& out);
        bool prepare_tail_call(const AST::PostfixExpression* call,
            const AST::FunctionDefinition*& function,
            std::vector<ConstexprValue>& arguments);
        bool eval_string_builtin(const std::string& name,
            const std::vector<ConstexprValue>& arguments, ConstexprValue& out);
        bool apply_arithmetic(ArithmeticOp op, const ConstexprValue& left,
            const ConstexprValue& right, ConstexprValue& out);
        bool apply_comparison(CompareOp op, const ConstexprValue& left,
            const ConstexprValue& right, ConstexprValue& out);
        bool apply_bitwise(BitwiseOp op, const ConstexprValue& left,
            const ConstexprValue& right, ConstexprValue& out);
        bool apply_shift(ShiftOp op, const ConstexprValue& left,
            const ConstexprValue& right, ConstexprValue& out);
        bool apply_unary(int op, const ConstexprValue& operand, ConstexprValue& out);

        Control exec_statement(const AST::Statement* stmt);
        Control exec_block(const AST::Block* block);
        Control exec_variable_declaration(const AST::VariableDeclaration* decl);
        Control exec_if(const AST::IfStatement* stmt);
        Control exec_for(const AST::ForStatement* stmt);
        Control exec_while(const AST::WhileStatement* stmt);
        Control exec_switch(const AST::SwitchCaseStatement* stmt);
        Control exec_assignment(const AST::AssignmentExpression* expr);

        bool eval_initializer(const AST::Initializer* init, const AST::Type& type,
            ConstexprValue& out);
        bool eval_array_initializer(const AST::ArrayInitializer* init,
            const AST::Type& type, ConstexprValue& out);

        ConstexprValue* lookup_local(const std::string& name);
        ConstexprValue* lvalue(const AST::Expression* expr);

        bool step();
        bool evaluate_condition(const AST::Expression* expr, bool& out);

        static AST::Type arithmetic_result_type(const ConstexprValue& left,
            const ConstexprValue& right);
        static ConstexprValue wrap_numeric(const ConstexprValue& value);
        ConstexprValue* struct_member(ConstexprValue& container,
            const std::string& member);
    };

}

#endif
