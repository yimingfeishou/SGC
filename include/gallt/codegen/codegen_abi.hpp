#ifndef GALLT_CODEGEN_CODEGEN_ABI_HPP
#define GALLT_CODEGEN_CODEGEN_ABI_HPP

#include "../parser/ast.hpp"
#include <cstddef>
#include <string>
#include <vector>

namespace gallt {

    enum class AbiConvention {
        GalltNative,
        PlatformC
    };

    enum class AbiBoundaryKind {
        Internal,
        ExternC,
        ExportC
    };

    enum class TargetAbiKind {
        WindowsX64,
        SysVAmd64
    };

    enum class AbiPhysicalKind {
        Void,
        I8,
        I16,
        I32,
        I64,
        Float,
        Double,
        Pointer,
        StringObject,
        Record
    };

    enum class AbiValueAttribute {
        None,
        SignExt,
        ZeroExt
    };

    enum class AbiTransferKind {
        Value,
        Borrowed,
        Transfer
    };

    struct AbiPhysicalType {
        AbiPhysicalKind kind = AbiPhysicalKind::Void;
        AST::Type record_type = AST::Type::make_void();
        bool has_record_type = false;
    };

    enum class AbiParamKind {
        Value,
        AggregateDirect,
        AggregateSplit,
        GalltPointer,
        CStringPointer,
        CIndirectPointer,
        CByVal
    };

    enum class AbiReturnKind {
        Void,
        Value,
        AggregateDirect,
        AggregateCoerced,
        Sret
    };

    struct AbiPiece {
        AbiPhysicalType type;
        std::size_t byte_offset = 0;
        std::size_t byte_size = 0;
    };

    struct AbiParamPlan {
        AbiParamKind kind = AbiParamKind::Value;
        AbiPhysicalType type;
        AbiValueAttribute attribute = AbiValueAttribute::None;
        std::size_t align = 1;
        AbiTransferKind transfer = AbiTransferKind::Value;
        std::vector<AbiPiece> pieces;
    };

    struct AbiReturnPlan {
        AbiReturnKind kind = AbiReturnKind::Void;
        AbiPhysicalType type;
        AbiValueAttribute attribute = AbiValueAttribute::None;
        std::size_t sret_align = 1;
        AbiTransferKind transfer = AbiTransferKind::Value;
        std::vector<AbiPiece> pieces;
    };

    struct FunctionAbiPlan {
        AbiConvention convention = AbiConvention::GalltNative;
        AbiBoundaryKind boundary = AbiBoundaryKind::Internal;
        TargetAbiKind target = TargetAbiKind::WindowsX64;
        AbiReturnPlan return_plan;
        std::vector<AbiParamPlan> params;
        bool c_variadic = false;
    };

    struct AbiThunkRequest {
        std::string name;
        std::string target;
        AST::Type return_type;
        std::vector<AST::Type> parameters;
        AbiConvention outer_convention = AbiConvention::GalltNative;
        AbiBoundaryKind outer_boundary = AbiBoundaryKind::Internal;
        AbiConvention target_convention = AbiConvention::GalltNative;
        AbiBoundaryKind target_boundary = AbiBoundaryKind::Internal;
        bool variadic = false;
        std::string linkage_name;
        bool externalizable = false;
        bool force_external = false;
    };

}

#endif
