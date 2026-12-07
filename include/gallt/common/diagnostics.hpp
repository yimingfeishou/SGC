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
        FileArgCountMismatch = 50,
        FileArgTypeMismatch = 51,
        FileHandleRequired = 52,
        FileBufferNotPointer = 53,
        FileSizeNotInt = 54,
        FilePathOrModeNotString = 55,
        GenericStatementNotAllowed = 56,
        GenericUndefined = 57,
        GenericPrimaryRedefined = 58,
        GenericParameterRedefined = 59,
        GenericArgCountMismatch = 60,
        GenericConstraintViolated = 61,
        GenericNoMatch = 62,
        GenericAmbiguousSpecialization = 63,
        GenericConstantPatternNotConstant = 64,
        GenericNonTypeArgNotConstant = 65,
        GenericNonTypeArgTypeMismatch = 66,
        GenericFreeIdentifierConflict = 67,
        GenericShortNameAmbiguous = 68,
        GenericShortNameConflict = 69,
        GenericSpecializationMissingMember = 70,
        GenericSpecializationWithoutPrimary = 71,
        GenericConstraintInvalid = 72,
        GenericConstantParameterRuntimeUse = 73,
        ExpectedToken = 74,
        GenericMemberNotInInstantiation = 75,
        GenericSpecializationBeforePrimary = 76,
        GenericPatternDeductionMismatch = 77,
        GenericMemberNameConflictsParameter = 78,
        OverloadAmbiguous = 79,
        SpecialMemberRedefined = 80,
        SpecialMemberParamMismatch = 81,
        DestructorWithParameters = 82,
        ConstructorWithReturnType = 83,
        SpecialMemberReturnValue = 84,
        NoCopyViolation = 85,
        NoMoveViolation = 86,
        SpecialMemberDirectCall = 87,
        SpecialMemberAmbiguous = 88,
        SpecialMemberOnNonStruct = 89,
        SpecialMemberNameConflict = 90,
        KeywordAsIdentifier = 91,
        NamespaceUndefined = 92,
        NamespaceRedefined = 93,
        NamespaceMemberNotFound = 94,
        AccessNamespaceTargetInvalid = 95,
        AdditionNamespaceTargetMissing = 96,
        ScopeOperatorOperandInvalid = 97,
        EmitOutsideGenericBlock = 98,
        EmitStringNotConstant = 99,
        EmitBlockNotExpandable = 100,
        CompileTimePropertyNotApplicable = 101,
        CompileTimePropertyArgCountMismatch = 102,
        CompileTimePropertyArgNotString = 103,
        CompileTimeConditionNotBoolean = 104,
        AccessNamespaceNameConflict = 105,
        AdditionNamespaceMemberConflict = 106,
        ConstModification = 107,
        ConstCannotStoreVariable = 108,
        ConditionUsedAsValue = 109,
        OperatorCannotBeOverloaded = 110,
        OperatorOverloadOperandCountMismatch = 111,
        OperatorOverloadRequiresCustomType = 112,
        ModifyingOperatorFirstParameterNotPointer = 113,
        SubscriptOperatorMustReturnPointer = 114,
        ArrowOperatorMustReturnPointer = 115,
        OperatorOverloadDefaultArgumentNotAllowed = 116,
        OperatorOverloadInsideStruct = 117,
        ConversionOperatorTargetInvalid = 118,
        OperatorOverloadAmbiguous = 119,
        OperatorOverloadParameterMismatch = 120,
        OperatorOverloadRedefined = 121,
        ExportNotAllowedInContext = 122,
        ExportRequiresFunctionDefinition = 123,
        ExportMainNotAllowed = 124,
        ExportFunctionVariadic = 125,
        ExportFunctionCannotBeOverloaded = 126,
        ExportFunctionDeclarationConflict = 127,
        VariadicParameterNotLast = 128,
        VariadicElementTypeIsVoid = 129,
        VariadicParameterDefaultArgument = 130,
        ParameterPackUsedAsValue = 131,
        VariadicArgumentTypeMismatch = 132,
        PackExpansionTargetNotPack = 133,
        PackExpansionNotAllowedHere = 134,
        PackSubscriptNotInteger = 135,
        ParameterPackPropertyNotApplicable = 136,
        SpecialMemberVariadicNotAllowed = 137,
        OperatorOverloadVariadicNotAllowed = 138,
        ParameterPackInConstantExpression = 139,
        VariadicFunctionPointerSignatureMismatch = 140,
        VariadicDefaultArgumentAmbiguous = 141,
        CompileTimeConditionOutsideGenericBlock = 142,
        ConstexprArgumentNotConstant = 143,
        ConstexprDisallowedOperation = 144,
        ConstexprNonCompilableType = 145,
        ConstexprStructMemberNotCompilable = 146,
        ConstexprSideEffectStatement = 147,
        InstantiationDepthTooDeep = 148,
        FallthroughOutsideSwitch = 149,
        ConstexprRecursionTooDeep = 150,
        ConstantInitializerSideEffect = 151,
        NoConstructorViolation = 152,
        NoDestructorViolation = 153,
        NoCopyConstructorViolation = 154,
        NoMoveConstructorViolation = 155,
        NoCopyAssignmentViolation = 156,
        NoMoveAssignmentViolation = 157,
        UnknownCompileTimeProperty = 158,
        ReflectionQueryNotApplicable = 159,
        ReflectionOperandNotReflect = 160,
        ReflectionStructureQueryIncomplete = 161,
        UnknownReflectionStructureQuery = 162,
        ReflectionSubscriptNotConstant = 163,
        ReflectionSubscriptOutOfRange = 164,
        ReflectionFieldNotFound = 165,
        ReflectRuntimeContext = 166,
        ReflectFunctionNotCompileTime = 167,
        ReflectCreationFromValue = 168,
        ReflectionParameterNameUnstable = 169,
        StaticAssertionFailed = 170,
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
