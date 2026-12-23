#ifndef GALLT_COMMON_DIAGNOSTICS_HPP
#define GALLT_COMMON_DIAGNOSTICS_HPP

#include "source_location.hpp"
#include <string>
#include <string_view>
#include <vector>
#include <ostream>
#include <optional>
#include <cstdint>
#include <map>
#include <tuple>

namespace gallt {

    enum class DiagnosticSeverity {
        Error,
        Warning,
        Note,
    };

    enum class ErrorCode : std::uint16_t {
        UndefinedIdentifier = 1,
        RedefinedIdentifier = 2,
        AssignmentTypeMismatch = 3,
        BinaryOperatorTypeMismatch = 4,
        UnaryOperatorTypeMismatch = 5,
        FunctionReturnTypeMismatch = 6,
        MissingReturnStatement = 7,
        VoidFunctionReturnsValue = 8,
        UndefinedFunction = 9,
        RedefinedFunction = 10,
        FunctionArgCountMismatch = 11,
        FunctionArgTypeMismatch = 12,
        SubscriptNotInteger = 13,
        EmptyArrayInitializer = 14,
        ArrayLengthMismatch = 15,
        IdentifierNotInScope = 16,
        MissingBraces = 17,
        BreakOutsideLoop = 18,
        ExpressionSyntaxError = 19,
        MainSignatureError = 20,
        MainReturnTypeError = 21,
        InvalidCharLiteral = 22,
        UnclosedStringLiteral = 23,
        InvalidNumericSuffix = 24,
        ElseWithoutIf = 25,
        ReturnOutsideFunction = 26,
        StatementInGlobalScope = 27,
        ConditionNotBoolean = 28,
        ArrayOperatorNotSupported = 29,
        ArraySizeNotConstant = 30,
        VoidParameter = 31,
        InvalidTypeCast = 32,
        InvalidInputFile = 33,
        PointerTypeMismatch = 34,
        DerefNonPointer = 35,
        AddressOfNonLValue = 36,
        PointerArithmeticInvalid = 37,
        FreeNonPointer = 38,
        HeapFirstArgNotType = 39,
        HeapSecondArgNotInteger = 40,
        FuncPtrTypeMismatch = 41,
        StructMemberNotFound = 42,
        StructInitLengthMismatch = 43,
        StructMemberTypeMismatch = 44,
        StructMethodNotAllowed = 45,
        ArrowOnNonStructPtr = 46,
        DotOnNonStruct = 47,
        StructSelfRefNonPtr = 48,
        LibraryNotFound = 49,
        GenericStatementNotAllowed = 50,
        GenericUndefined = 51,
        GenericPrimaryRedefined = 52,
        GenericParameterRedefined = 53,
        GenericArgCountMismatch = 54,
        GenericConstraintViolated = 55,
        GenericNoMatch = 56,
        GenericAmbiguousSpecialization = 57,
        GenericConstantPatternNotConstant = 58,
        GenericNonTypeArgNotConstant = 59,
        GenericNonTypeArgTypeMismatch = 60,
        GenericFreeIdentifierConflict = 61,
        GenericShortNameAmbiguous = 62,
        GenericShortNameConflict = 63,
        GenericSpecializationMissingMember = 64,
        GenericSpecializationWithoutPrimary = 65,
        GenericConstraintInvalid = 66,
        GenericConstantParameterRuntimeUse = 67,
        ExpectedToken = 68,
        GenericMemberNotInInstantiation = 69,
        GenericSpecializationBeforePrimary = 70,
        GenericPatternDeductionMismatch = 71,
        GenericMemberNameConflictsParameter = 72,
        OverloadAmbiguous = 73,
        SpecialMemberRedefined = 74,
        SpecialMemberParamMismatch = 75,
        DestructorWithParameters = 76,
        ConstructorWithReturnType = 77,
        SpecialMemberReturnValue = 78,
        NoCopyViolation = 79,
        NoMoveViolation = 80,
        SpecialMemberDirectCall = 81,
        SpecialMemberAmbiguous = 82,
        SpecialMemberOnNonStruct = 83,
        SpecialMemberNameConflict = 84,
        KeywordAsIdentifier = 85,
        NamespaceUndefined = 86,
        NamespaceRedefined = 87,
        NamespaceMemberNotFound = 88,
        AccessNamespaceTargetInvalid = 89,
        AdditionNamespaceTargetMissing = 90,
        ScopeOperatorOperandInvalid = 91,
        EmitOutsideGenericBlock = 92,
        EmitStringNotConstant = 93,
        EmitBlockNotExpandable = 94,
        CompileTimePropertyNotApplicable = 95,
        CompileTimePropertyArgCountMismatch = 96,
        CompileTimePropertyArgNotString = 97,
        CompileTimeConditionNotBoolean = 98,
        AccessNamespaceNameConflict = 99,
        AdditionNamespaceMemberConflict = 100,
        ConstModification = 101,
        ConstCannotStoreVariable = 102,
        ConditionUsedAsValue = 103,
        OperatorCannotBeOverloaded = 104,
        OperatorOverloadOperandCountMismatch = 105,
        OperatorOverloadRequiresCustomType = 106,
        ModifyingOperatorFirstParameterNotPointer = 107,
        SubscriptOperatorMustReturnPointer = 108,
        ArrowOperatorMustReturnPointer = 109,
        OperatorOverloadDefaultArgumentNotAllowed = 110,
        OperatorOverloadInsideStruct = 111,
        ConversionOperatorTargetInvalid = 112,
        OperatorOverloadAmbiguous = 113,
        OperatorOverloadParameterMismatch = 114,
        OperatorOverloadRedefined = 115,
        ExportNotAllowedInContext = 116,
        ExportRequiresFunctionDefinition = 117,
        ExportMainNotAllowed = 118,
        ExportFunctionVariadic = 119,
        ExportFunctionCannotBeOverloaded = 120,
        ExportFunctionDeclarationConflict = 121,
        VariadicParameterNotLast = 122,
        VariadicElementTypeIsVoid = 123,
        VariadicParameterDefaultArgument = 124,
        ParameterPackUsedAsValue = 125,
        VariadicArgumentTypeMismatch = 126,
        PackExpansionTargetNotPack = 127,
        PackExpansionNotAllowedHere = 128,
        PackSubscriptNotInteger = 129,
        ParameterPackPropertyNotApplicable = 130,
        SpecialMemberVariadicNotAllowed = 131,
        OperatorOverloadVariadicNotAllowed = 132,
        ParameterPackInConstantExpression = 133,
        VariadicFunctionPointerSignatureMismatch = 134,
        VariadicDefaultArgumentAmbiguous = 135,
        CompileTimeConditionOutsideGenericBlock = 136,
        ConstexprArgumentNotConstant = 137,
        ConstexprDisallowedOperation = 138,
        ConstexprNonCompilableType = 139,
        ConstexprStructMemberNotCompilable = 140,
        ConstexprSideEffectStatement = 141,
        InstantiationDepthTooDeep = 142,
        FallthroughOutsideSwitch = 143,
        ConstexprRecursionTooDeep = 144,
        ConstantInitializerSideEffect = 145,
        NoConstructorViolation = 146,
        NoDestructorViolation = 147,
        NoCopyConstructorViolation = 148,
        NoMoveConstructorViolation = 149,
        NoCopyAssignmentViolation = 150,
        NoMoveAssignmentViolation = 151,
        UnknownCompileTimeProperty = 152,
        ReflectionQueryNotApplicable = 153,
        ReflectionOperandNotReflect = 154,
        ReflectionStructureQueryIncomplete = 155,
        UnknownReflectionStructureQuery = 156,
        ReflectionSubscriptNotConstant = 157,
        ReflectionSubscriptOutOfRange = 158,
        ReflectionFieldNotFound = 159,
        ReflectRuntimeContext = 160,
        ReflectFunctionNotCompileTime = 161,
        ReflectCreationFromValue = 162,
        ReflectionParameterNameUnstable = 163,
        StaticAssertionFailed = 164,
        CompileTimeEvaluationFailed = 165,
        UnionNonTrivialMember = 166,
        UnionInitializerTooManyMembers = 167,
    };

    struct Diagnostic {
        DiagnosticSeverity severity;
        SourceLocation location;
        ErrorCode code;
        std::string message;

        static std::string error_code_string(ErrorCode code);

        static std::string error_template(ErrorCode code);
        static std::string substitute_placeholders(std::string_view tmpl,
            const std::vector<std::string>& values);
    };

    class DiagnosticEngine {
    public:
        static constexpr std::size_t kDefaultErrorDisplayLimit = 100;

        explicit DiagnosticEngine(
            std::optional<std::uint64_t> max_error_count = std::nullopt)
            : max_error_count_(max_error_count) {
        }

        std::map<std::tuple<std::string, std::size_t, std::size_t>, int>
            diagnosed_stages;

        void report_error(SourceLocation loc, ErrorCode code, std::string_view message);
        void report_error_template(SourceLocation loc, ErrorCode code,
            const std::vector<std::string>& values);
        void report_warning(SourceLocation loc, ErrorCode code, std::string_view message);
        void report_note(SourceLocation loc, std::string_view message);

        bool has_errors() const noexcept {
            return error_count_ > 0 || error_limit_reached_;
        }

        std::size_t error_count() const noexcept { return error_count_; }

        std::size_t warning_count() const noexcept { return warning_count_; }

        bool error_limit_reached() const noexcept {
            return error_limit_reached_;
        }

        void clear();

        void print_all(std::ostream& os) const;

        void print_all(std::ostream& os, DiagnosticSeverity min_severity) const;

        void print_all(std::ostream& os, DiagnosticSeverity min_severity,
            std::size_t error_display_limit, bool prompt_when_truncated) const;

    private:
        std::vector<Diagnostic> diagnostics_;
        std::size_t error_count_ = 0;
        std::size_t reported_error_count_ = 0;
        std::size_t warning_count_ = 0;
        std::optional<std::uint64_t> max_error_count_;
        bool error_limit_reached_ = false;

        bool error_reporting_limited() const noexcept;
        void report(DiagnosticSeverity sev, SourceLocation loc, ErrorCode code, std::string_view msg);
        void report(DiagnosticSeverity sev, SourceLocation loc, std::string_view msg);

        static std::string format_message(ErrorCode code, std::string_view user_msg);
        static std::string severity_prefix(DiagnosticSeverity sev);
        static std::string fallback_message(DiagnosticSeverity sev, ErrorCode code);
        static void print_diagnostic(std::ostream& os, const Diagnostic& diagnostic);
    };

}

#endif
