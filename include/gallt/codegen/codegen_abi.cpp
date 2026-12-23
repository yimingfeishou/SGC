#include "codegen_abi.hpp"
#include "codegen_detail.hpp"
#include <algorithm>
#include <functional>

namespace gallt {
    using namespace AST;
    using namespace codegen_detail;

    std::string CodeGenerator::abi_physical_ir_type(
        const AbiPhysicalType& type) const {
        switch (type.kind) {
        case AbiPhysicalKind::Void:
            return "void";
        case AbiPhysicalKind::I8:
            return "i8";
        case AbiPhysicalKind::I16:
            return "i16";
        case AbiPhysicalKind::I32:
            return "i32";
        case AbiPhysicalKind::I64:
            return "i64";
        case AbiPhysicalKind::Float:
            return "float";
        case AbiPhysicalKind::Double:
            return "double";
        case AbiPhysicalKind::Pointer:
            return "ptr";
        case AbiPhysicalKind::StringObject:
            return "%struct.gallt.string";
        case AbiPhysicalKind::Record:
            return type.has_record_type
                ? llvm_type(type.record_type)
                : std::string("void");
        }
        return "void";
    }

    std::string CodeGenerator::abi_piece_ir_type(
        const AbiPiece& piece) const {
        return abi_physical_ir_type(piece.type);
    }

    std::string CodeGenerator::abi_attribute_text(
        AbiValueAttribute attribute) const {
        switch (attribute) {
        case AbiValueAttribute::None:
            return std::string();
        case AbiValueAttribute::SignExt:
            return "signext";
        case AbiValueAttribute::ZeroExt:
            return "zeroext";
        }
        return std::string();
    }

    std::string CodeGenerator::abi_sret_attribute(
        const AbiReturnPlan& plan) const {
        return "sret(" + abi_physical_ir_type(plan.type) + ") align " +
            std::to_string(plan.sret_align);
    }

    std::string CodeGenerator::abi_byval_type(
        const AbiParamPlan& plan) const {
        return abi_physical_ir_type(plan.type);
    }

    std::string CodeGenerator::abi_return_llvm_type(
        const AbiReturnPlan& plan) const {
        if (plan.kind == AbiReturnKind::Void ||
            plan.kind == AbiReturnKind::Sret) {
            return "void";
        }
        if (plan.kind == AbiReturnKind::AggregateCoerced) {
            std::string result = "{ ";
            for (std::size_t i = 0; i < plan.pieces.size(); ++i) {
                if (i != 0) {
                    result += ", ";
                }
                result += abi_piece_ir_type(plan.pieces[i]);
            }
            result += " }";
            return result;
        }
        return abi_physical_ir_type(plan.type);
    }

    std::string CodeGenerator::abi_parameter_signature(
        const AbiParamPlan& plan, const std::string& name) const {
        auto named = [&](const std::string& ir_type,
                         const std::string& suffix) -> std::string {
            std::string result = ir_type;
            if (!name.empty()) {
                result += " %" + llvm_mangle_identifier(name + suffix);
            }
            return result;
        };

        switch (plan.kind) {
        case AbiParamKind::Value: {
            std::string result = abi_physical_ir_type(plan.type);
            const std::string attribute =
                abi_attribute_text(plan.attribute);
            if (!attribute.empty()) {
                result += " " + attribute;
            }
            if (!name.empty()) {
                result += " %" + llvm_mangle_identifier(name);
            }
            return result;
        }
        case AbiParamKind::GalltPointer:
        case AbiParamKind::CIndirectPointer:
            return named("ptr align " + std::to_string(plan.align), "");
        case AbiParamKind::CStringPointer:
            return named("ptr", "");
        case AbiParamKind::CByVal:
            return named("ptr byval(" + abi_byval_type(plan) + ") align " +
                std::to_string(plan.align), "");
        case AbiParamKind::AggregateDirect:
            if (plan.pieces.empty()) {
                return std::string();
            }
            return named(abi_piece_ir_type(plan.pieces.front()), "");
        case AbiParamKind::AggregateSplit: {
            std::string result;
            for (std::size_t i = 0; i < plan.pieces.size(); ++i) {
                if (!result.empty()) {
                    result += ", ";
                }
                result += named(abi_piece_ir_type(plan.pieces[i]),
                    "$abi" + std::to_string(i));
            }
            return result;
        }
        }
        return std::string();
    }

    std::vector<std::string> CodeGenerator::abi_parameter_ir_types(
        const FunctionAbiPlan& plan) const {
        std::vector<std::string> result;
        for (const AbiParamPlan& parameter : plan.params) {
            switch (parameter.kind) {
            case AbiParamKind::Value:
                result.push_back(abi_physical_ir_type(parameter.type));
                break;
            case AbiParamKind::AggregateDirect:
                if (!parameter.pieces.empty()) {
                    result.push_back(
                        abi_piece_ir_type(parameter.pieces.front()));
                }
                break;
            case AbiParamKind::AggregateSplit:
                for (const AbiPiece& piece : parameter.pieces) {
                    result.push_back(abi_piece_ir_type(piece));
                }
                break;
            case AbiParamKind::GalltPointer:
            case AbiParamKind::CStringPointer:
            case AbiParamKind::CIndirectPointer:
            case AbiParamKind::CByVal:
                result.push_back("ptr");
                break;
            }
        }
        return result;
    }

    FunctionAbiPlan CodeGenerator::plan_function_abi(
        AbiConvention convention, AbiBoundaryKind boundary,
        const AST::Type& return_type,
        const std::vector<AST::Type>& parameters, bool c_variadic) const {
        FunctionAbiPlan plan;
        plan.convention = convention;
        plan.boundary = boundary;
        plan.target = target_abi_;
        plan.c_variadic = c_variadic;

        auto scalar_attribute =
            [&](const AST::Type& type) -> AbiValueAttribute {
            if (target_abi_ != TargetAbiKind::SysVAmd64) {
                return AbiValueAttribute::None;
            }
            switch (type.kind) {
            case TypeKind::Char:
            case TypeKind::Sint:
                return AbiValueAttribute::SignExt;
            case TypeKind::Uchar:
            case TypeKind::Suint:
            case TypeKind::Bool:
                return AbiValueAttribute::ZeroExt;
            default:
                return AbiValueAttribute::None;
            }
        };

        auto physical_type = [&](const AST::Type& type) -> AbiPhysicalType {
            AbiPhysicalType result;
            if (type.is_non_object_function_type()) {
                result.kind = AbiPhysicalKind::Void;
                return result;
            }
            switch (type.kind) {
            case TypeKind::Int:
            case TypeKind::Uint:
                result.kind = AbiPhysicalKind::I32;
                break;
            case TypeKind::Lint:
            case TypeKind::Luint:
                result.kind = AbiPhysicalKind::I64;
                break;
            case TypeKind::Sint:
            case TypeKind::Suint:
                result.kind = AbiPhysicalKind::I16;
                break;
            case TypeKind::Float:
                result.kind = AbiPhysicalKind::Float;
                break;
            case TypeKind::Double:
                result.kind = AbiPhysicalKind::Double;
                break;
            case TypeKind::Char:
            case TypeKind::Uchar:
            case TypeKind::Bool:
                result.kind = AbiPhysicalKind::I8;
                break;
            case TypeKind::String:
                result.kind = AbiPhysicalKind::StringObject;
                break;
            case TypeKind::Pointer:
            case TypeKind::Function:
                result.kind = AbiPhysicalKind::Pointer;
                break;
            case TypeKind::Struct:
            case TypeKind::Union:
            case TypeKind::Array:
                result.kind = AbiPhysicalKind::Record;
                result.record_type = type;
                result.has_record_type = true;
                break;
            case TypeKind::Void:
            case TypeKind::Reflect:
            case TypeKind::Error:
                result.kind = AbiPhysicalKind::Void;
                break;
            }
            return result;
        };

        auto integer_piece = [](std::size_t byte_size) {
            AbiPiece piece;
            piece.byte_size = byte_size;
            switch (byte_size) {
            case 1:
                piece.type.kind = AbiPhysicalKind::I8;
                break;
            case 2:
                piece.type.kind = AbiPhysicalKind::I16;
                break;
            case 4:
                piece.type.kind = AbiPhysicalKind::I32;
                break;
            default:
                piece.type.kind = AbiPhysicalKind::I64;
                break;
            }
            return piece;
        };

        auto aggregate_pieces = [&](const AST::Type& type,
                                    bool& memory) -> std::vector<AbiPiece> {
            memory = false;
            const std::size_t total_size = type_size(type);
            if (total_size > 16 || total_size == 0) {
                memory = total_size > 16;
                return {};
            }

            std::vector<int> classes((total_size + 7) / 8, 0);
            std::function<void(const AST::Type&, std::size_t, std::size_t)> visit =
                [&](const AST::Type& current, std::size_t base,
                    std::size_t depth) {
                if (memory || depth >= 64) {
                    memory = true;
                    return;
                }

                if (current.is_struct_or_union()) {
                    const AST::StructDefinition* definition =
                        lookup_struct_definition(current);
                    if (definition == nullptr) {
                        memory = true;
                        return;
                    }

                    const bool is_union = current.kind == TypeKind::Union ||
                        definition->is_union;
                    if (is_union) {
                        for (const AST::StructDefinition::Member& member :
                            definition->members) {
                            visit(member.effective_type(), base, depth + 1);
                            if (memory) { return; }
                        }
                        return;
                    }

                    std::size_t offset = 0;
                    for (const AST::StructDefinition::Member& member :
                        definition->members) {
                        AST::Type member_type = member.effective_type();
                        const std::size_t member_size = type_size(member_type);
                        const std::size_t member_align = type_align(member_type);
                        if (!type_layout::aligned_offset(
                            offset, member_align, offset)) {
                            memory = true;
                            return;
                        }
                        if (offset + member_size > total_size) {
                            memory = true;
                            return;
                        }
                        visit(member_type, base + offset, depth + 1);
                        if (memory) { return; }
                        offset += member_size;
                    }
                    return;
                }

                if (current.kind == TypeKind::Array) {
                    if (current.element_type == nullptr ||
                        !current.array_size.has_value()) {
                        memory = true;
                        return;
                    }
                    const std::size_t element_size =
                        type_size(*current.element_type);
                    for (std::size_t i = 0; i < *current.array_size; ++i) {
                        visit(*current.element_type,
                            base + i * element_size, depth + 1);
                        if (memory) { return; }
                    }
                    return;
                }

                if (current.kind == TypeKind::String ||
                    current.kind == TypeKind::Reflect ||
                    current.kind == TypeKind::Error ||
                    current.kind == TypeKind::Void) {
                    memory = true;
                    return;
                }

                const std::size_t current_size = type_size(current);
                if (current_size == 0 || base + current_size > total_size) {
                    memory = true;
                    return;
                }

                const int current_class =
                    (current.kind == TypeKind::Float ||
                        current.kind == TypeKind::Double) ? 1 : 2;
                const std::size_t first_chunk = base / 8;
                const std::size_t last_chunk = (base + current_size - 1) / 8;
                if (first_chunk >= classes.size() ||
                    last_chunk >= classes.size()) {
                    memory = true;
                    return;
                }
                for (std::size_t chunk = first_chunk;
                    chunk <= last_chunk; ++chunk) {
                    if (classes[chunk] == 0) {
                        classes[chunk] = current_class;
                    } else if (classes[chunk] == 3 ||
                        current_class == 3) {
                        classes[chunk] = 3;
                    } else if (classes[chunk] != current_class) {
                        classes[chunk] = 2;
                    }
                }
            };

            visit(type, 0, 0);
            if (memory) {
                return {};
            }

            std::vector<AbiPiece> pieces;
            for (std::size_t i = 0; i < classes.size(); ++i) {
                std::size_t chunk_class = classes[i];
                if (chunk_class == 0) {
                    chunk_class = 2;
                }
                if (chunk_class == 3) {
                    memory = true;
                    return {};
                }
                AbiPiece piece;
                piece.byte_offset = i * 8;
                piece.byte_size = std::min<std::size_t>(
                    8, total_size - piece.byte_offset);
                piece.type.kind = chunk_class == 1
                    ? AbiPhysicalKind::Double
                    : (piece.byte_size == 1
                        ? AbiPhysicalKind::I8
                        : (piece.byte_size == 2
                            ? AbiPhysicalKind::I16
                            : (piece.byte_size == 4
                                ? AbiPhysicalKind::I32
                                : AbiPhysicalKind::I64)));
                pieces.push_back(std::move(piece));
            }
            return pieces;
        };

        auto plan_return = [&](const AST::Type& type) -> AbiReturnPlan {
            AbiReturnPlan result;
            if (type.kind == TypeKind::Void ||
                type.kind == TypeKind::Reflect ||
                type.kind == TypeKind::Error) {
                result.kind = AbiReturnKind::Void;
                result.type.kind = AbiPhysicalKind::Void;
                return result;
            }

            if (convention == AbiConvention::GalltNative) {
                if (returns_via_sret(type)) {
                    result.kind = AbiReturnKind::Sret;
                    result.type = physical_type(type);
                    result.sret_align = type_align(type);
                    return result;
                }
                result.kind = AbiReturnKind::Value;
                result.type = physical_type(type);
                return result;
            }

            if (type.kind == TypeKind::String) {
                result.kind = AbiReturnKind::Value;
                if (boundary == AbiBoundaryKind::Internal) {
                    result.type.kind = AbiPhysicalKind::StringObject;
                } else {
                    result.type.kind = AbiPhysicalKind::Pointer;
                    result.transfer =
                        boundary == AbiBoundaryKind::ExternC
                            ? AbiTransferKind::Borrowed
                            : AbiTransferKind::Transfer;
                }
                return result;
            }

            if (type.is_struct_or_union() &&
                boundary == AbiBoundaryKind::Internal &&
                type_has_nontrivial_transfer(type)) {
                result.kind = AbiReturnKind::Sret;
                result.type = physical_type(type);
                result.sret_align = type_align(type);
                return result;
            }

            if (!type.is_struct_or_union()) {
                result.kind = AbiReturnKind::Value;
                result.type = physical_type(type);
                result.attribute = scalar_attribute(type);
                return result;
            }

            const std::size_t size = type_size(type);
            const std::size_t align = type_align(type);
            if (target_abi_ == TargetAbiKind::WindowsX64) {
                if (size == 1 || size == 2 || size == 4 || size == 8) {
                    AbiPiece piece = integer_piece(size);
                    result.kind = AbiReturnKind::AggregateDirect;
                    result.type = piece.type;
                    result.pieces.push_back(std::move(piece));
                    return result;
                }
                result.kind = AbiReturnKind::Sret;
                result.type = physical_type(type);
                result.sret_align = align;
                return result;
            }

            bool memory = false;
            std::vector<AbiPiece> pieces = aggregate_pieces(type, memory);
            if (memory || pieces.empty()) {
                result.kind = AbiReturnKind::Sret;
                result.type = physical_type(type);
                result.sret_align = align;
                return result;
            }
            if (pieces.size() == 1) {
                result.kind = AbiReturnKind::AggregateDirect;
                result.type = pieces.front().type;
                result.pieces = std::move(pieces);
                return result;
            }

            result.kind = AbiReturnKind::AggregateCoerced;
            result.type.kind = AbiPhysicalKind::Void;
            result.pieces = std::move(pieces);
            return result;
        };

        auto plan_parameter = [&](const AST::Type& type) -> AbiParamPlan {
            AbiParamPlan result;
            if (convention == AbiConvention::GalltNative) {
                if (aggregate_parameter_uses_pointer(type)) {
                    result.kind = AbiParamKind::GalltPointer;
                    result.type.kind = AbiPhysicalKind::Pointer;
                    result.align = type_align(type);
                    return result;
                }
                result.kind = AbiParamKind::Value;
                result.type = physical_type(type);
                return result;
            }

            if (type.kind == TypeKind::String) {
                if (boundary == AbiBoundaryKind::ExternC ||
                    boundary == AbiBoundaryKind::ExportC) {
                    result.kind = AbiParamKind::CStringPointer;
                    result.type.kind = AbiPhysicalKind::Pointer;
                    result.transfer = AbiTransferKind::Borrowed;
                    return result;
                }
                result.kind = AbiParamKind::GalltPointer;
                result.type.kind = AbiPhysicalKind::Pointer;
                result.align = type_align(type);
                return result;
            }

            if (type.is_struct_or_union() &&
                boundary == AbiBoundaryKind::Internal &&
                type_has_nontrivial_transfer(type)) {
                result.kind = AbiParamKind::GalltPointer;
                result.type.kind = AbiPhysicalKind::Pointer;
                result.align = type_align(type);
                return result;
            }

            if (!type.is_struct_or_union()) {
                result.kind = AbiParamKind::Value;
                result.type = physical_type(type);
                result.attribute = scalar_attribute(type);
                return result;
            }

            const std::size_t size = type_size(type);
            const std::size_t align = type_align(type);
            if (target_abi_ == TargetAbiKind::WindowsX64) {
                if (size == 1 || size == 2 || size == 4 || size == 8) {
                    AbiPiece piece = integer_piece(size);
                    result.kind = AbiParamKind::AggregateDirect;
                    result.type = piece.type;
                    result.pieces.push_back(std::move(piece));
                    return result;
                }
                result.kind = AbiParamKind::CIndirectPointer;
                result.type.kind = AbiPhysicalKind::Pointer;
                result.align = align;
                return result;
            }

            bool memory = false;
            std::vector<AbiPiece> pieces = aggregate_pieces(type, memory);
            if (memory || pieces.empty()) {
                result.kind = AbiParamKind::CByVal;
                result.type = physical_type(type);
                result.align = align;
                return result;
            }
            if (pieces.size() == 1) {
                result.kind = AbiParamKind::AggregateDirect;
                result.type = pieces.front().type;
                result.pieces = std::move(pieces);
                return result;
            }
            result.kind = AbiParamKind::AggregateSplit;
            result.type.kind = AbiPhysicalKind::Void;
            result.pieces = std::move(pieces);
            return result;
        };

        plan.return_plan = plan_return(return_type);
        for (const AST::Type& parameter : parameters) {
            plan.params.push_back(plan_parameter(parameter));
        }
        return plan;
    }

    FunctionAbiPlan CodeGenerator::function_definition_plan(
        const AST::FunctionDefinition* function) const {
        std::vector<AST::Type> parameters = function->parameters;
        if (function_has_pack_parameter(function)) {
            parameters.pop_back();
        }
        return plan_function_abi(function_definition_convention(),
            function_definition_boundary(function),
            function->return_type, parameters, false);
    }

    bool CodeGenerator::abi_plans_compatible(const FunctionAbiPlan& left,
        const FunctionAbiPlan& right) const {
        auto physical_equal = [](const AbiPhysicalType& lhs,
                                 const AbiPhysicalType& rhs) {
            if (lhs.kind != rhs.kind ||
                lhs.has_record_type != rhs.has_record_type) {
                return false;
            }
            return !lhs.has_record_type ||
                lhs.record_type == rhs.record_type;
        };
        auto pieces_equal = [&](const std::vector<AbiPiece>& lhs,
                                const std::vector<AbiPiece>& rhs) {
            if (lhs.size() != rhs.size()) {
                return false;
            }
            for (std::size_t i = 0; i < lhs.size(); ++i) {
                if (!physical_equal(lhs[i].type, rhs[i].type) ||
                    lhs[i].byte_offset != rhs[i].byte_offset ||
                    lhs[i].byte_size != rhs[i].byte_size) {
                    return false;
                }
            }
            return true;
        };
        const AbiReturnPlan& left_return = left.return_plan;
        const AbiReturnPlan& right_return = right.return_plan;
        if (left_return.kind != right_return.kind ||
            !physical_equal(left_return.type, right_return.type) ||
            left_return.attribute != right_return.attribute ||
            left_return.sret_align != right_return.sret_align ||
            left_return.transfer != right_return.transfer ||
            !pieces_equal(left_return.pieces, right_return.pieces)) {
            return false;
        }
        if (left.c_variadic != right.c_variadic) {
            return false;
        }
        if (left.params.size() != right.params.size()) {
            return false;
        }
        for (std::size_t i = 0; i < left.params.size(); ++i) {
            const AbiParamPlan& lhs = left.params[i];
            const AbiParamPlan& rhs = right.params[i];
            if (lhs.kind != rhs.kind ||
                !physical_equal(lhs.type, rhs.type) ||
                lhs.attribute != rhs.attribute ||
                lhs.align != rhs.align ||
                lhs.transfer != rhs.transfer ||
                !pieces_equal(lhs.pieces, rhs.pieces)) {
                return false;
            }
        }
        return true;
    }

    std::string CodeGenerator::abi_source_address(const AST::Type& type,
        ExprValue& value, const char* hint) {
        if (!value.address.empty()) {
            return value.address;
        }
        if (value.value.empty()) {
            return std::string();
        }
        if (type.is_struct_or_union() || type.kind == TypeKind::Array) {
            std::string storage = emit_alloca(llvm_type(type), hint);
            emit_line("store " + llvm_type(type) + " " + value.value +
                ", ptr " + storage);
            return storage;
        }
        return value.value;
    }

    std::string CodeGenerator::pack_abi_piece(
        const std::string& source_address, const AbiPiece& piece) {
        const std::string piece_type = abi_piece_ir_type(piece);
        std::string slot = emit_alloca(piece_type, "abi_piece");
        if (piece.type.kind == AbiPhysicalKind::Double) {
            emit_line("store double 0.0, ptr " + slot + ", align 8");
        } else {
            emit_line("store " + piece_type + " 0, ptr " + slot +
                ", align 8");
        }

        std::string source = source_address;
        if (piece.byte_offset != 0) {
            source = new_temp("abi_piece_ptr");
            emit_line(source + " = getelementptr inbounds i8, ptr " +
                source_address + ", i64 " + std::to_string(piece.byte_offset));
        }
        emit_line("call void @llvm.memcpy.p0.p0.i64(ptr align 8 " + slot +
            ", ptr align 1 " + source + ", i64 " +
            std::to_string(piece.byte_size) + ", i1 false)");
        std::string value = new_temp("abi_piece_value");
        emit_line(value + " = load " + piece_type + ", ptr " + slot +
            ", align 8");
        return value;
    }

    void CodeGenerator::unpack_abi_piece(
        const std::string& destination_address, const AbiPiece& piece,
        const std::string& incoming) {
        const std::string piece_type = abi_piece_ir_type(piece);
        std::string slot = emit_alloca(piece_type, "abi_piece");
        emit_line("store " + piece_type + " " + incoming + ", ptr " + slot +
            ", align 8");
        std::string destination = destination_address;
        if (piece.byte_offset != 0) {
            destination = new_temp("abi_piece_ptr");
            emit_line(destination + " = getelementptr inbounds i8, ptr " +
                destination_address + ", i64 " +
                std::to_string(piece.byte_offset));
        }
        emit_line("call void @llvm.memcpy.p0.p0.i64(ptr align 1 " +
            destination + ", ptr align 8 " + slot + ", i64 " +
            std::to_string(piece.byte_size) + ", i1 false)");
    }

    void CodeGenerator::zero_abi_storage(const std::string& address,
        std::size_t size) {
        if (size == 0) {
            return;
        }
        emit_line("call void @llvm.memset.p0.i64(ptr align 1 " + address +
            ", i8 0, i64 " + std::to_string(size) + ", i1 false)");
    }

    std::string CodeGenerator::abi_unpack_return_object(
        const AST::Type& type, const AbiReturnPlan& plan,
        const std::string& incoming, const char* hint) {
        if (!type.is_struct_or_union()) {
            return incoming;
        }
        const std::string storage = emit_alloca(llvm_type(type), hint);
        if (plan.kind == AbiReturnKind::Value) {
            emit_line("store " + llvm_type(type) + " " + incoming +
                ", ptr " + storage);
            return storage;
        }
        zero_abi_storage(storage, type_size(type));
        if (plan.kind == AbiReturnKind::AggregateDirect) {
            if (!plan.pieces.empty()) {
                unpack_abi_piece(storage, plan.pieces.front(), incoming);
            }
            return storage;
        }
        if (plan.kind == AbiReturnKind::AggregateCoerced) {
            const std::string ir_type = abi_return_llvm_type(plan);
            for (std::size_t i = 0; i < plan.pieces.size(); ++i) {
                std::string piece = new_temp("abi_return_piece");
                emit_line(piece + " = extractvalue " + ir_type + " " +
                    incoming + ", " + std::to_string(i));
                unpack_abi_piece(storage, plan.pieces[i], piece);
            }
        }
        return storage;
    }

    std::string CodeGenerator::abi_pack_aggregate_return(
        const AbiReturnPlan& plan, const std::string& object_address,
        const char* hint) {
        if (plan.kind == AbiReturnKind::AggregateDirect) {
            return plan.pieces.empty()
                ? std::string()
                : pack_abi_piece(object_address, plan.pieces.front());
        }
        if (plan.kind != AbiReturnKind::AggregateCoerced) {
            return std::string();
        }
        const std::string ir_type = abi_return_llvm_type(plan);
        std::string aggregate = "poison";
        for (std::size_t i = 0; i < plan.pieces.size(); ++i) {
            const std::string packed =
                pack_abi_piece(object_address, plan.pieces[i]);
            const std::string next = new_temp(hint);
            emit_line(next + " = insertvalue " + ir_type + " " +
                aggregate + ", " + abi_piece_ir_type(plan.pieces[i]) +
                " " + packed + ", " + std::to_string(i));
            aggregate = next;
        }
        return aggregate;
    }

    std::string CodeGenerator::ensure_abi_thunk(const std::string& target,
        const AST::Type& return_type,
        const std::vector<AST::Type>& parameters,
        AbiConvention outer_convention,
        AbiBoundaryKind outer_boundary,
        AbiConvention target_convention,
        AbiBoundaryKind target_boundary,
        bool variadic, bool c_variadic) {
        if (c_variadic) {
            return target;
        }
        FunctionAbiPlan outer_plan = plan_function_abi(
            outer_convention, outer_boundary, return_type, parameters,
            c_variadic);
        FunctionAbiPlan target_plan = plan_function_abi(
            target_convention, target_boundary, return_type, parameters,
            c_variadic);
        if (abi_plans_compatible(outer_plan, target_plan)) {
            return target;
        }

        const std::string cache_key = target + "|" +
            std::to_string(static_cast<int>(outer_convention)) + "|" +
            std::to_string(static_cast<int>(outer_boundary)) + "|" +
            std::to_string(static_cast<int>(target_convention)) + "|" +
            std::to_string(static_cast<int>(target_boundary)) + "|" +
            (variadic ? "1" : "0");
        auto found = abi_thunk_symbols_.find(cache_key);
        if (found != abi_thunk_symbols_.end()) {
            return found->second;
        }

        const std::string raw_name =
            "__sgc_abi_thunk_" + std::to_string(abi_thunk_counter_++);
        const std::string reference = llvm_mangle_identifier(raw_name);
        const std::string operand = "@" + reference;
        abi_thunk_symbols_[cache_key] = operand;
        abi_thunks_.push_back(
            AbiThunkRequest{ operand, target, return_type, parameters,
                outer_convention, outer_boundary, target_convention,
                target_boundary, variadic });
        return operand;
    }

    std::string CodeGenerator::function_address_reference_for(
        const AST::PrimaryExpression* callee) {
        if (callee == nullptr) {
            return std::string();
        }
        auto fit = resolved_functions_.find(callee);
        if (fit != resolved_functions_.end() && fit->second != nullptr) {
            const AST::FunctionDefinition* function = fit->second;
            const std::string shared =
                export_function_address_symbol(function);
            if (!shared.empty()) {
                return shared;
            }
            const std::string target = function->is_export
                ? llvm_identifier_operand('@', function->name)
                : source_function_symbol(function->name);
            std::vector<AST::Type> parameters = function->parameters;
            const bool variadic = function_has_pack_parameter(function);
            if (variadic) { parameters.pop_back(); }
            return ensure_abi_thunk(target, function->return_type,
                parameters, function_pointer_convention(),
                function_pointer_boundary(),
                function_definition_convention(),
                function->is_export
                    ? AbiBoundaryKind::ExportC
                    : function_definition_boundary(function),
                variadic, false);
        }

        auto eit = resolved_externs_.find(callee);
        if (eit != resolved_externs_.end() && eit->second != nullptr) {
            const AST::ExternDeclaration* external = eit->second;
            std::string target = llvm_identifier_operand(
                '@', extern_ir_symbol(external));
            const AbiConvention outer_convention = external->c_variadic
                ? AbiConvention::PlatformC : function_pointer_convention();
            const AbiBoundaryKind outer_boundary = external->c_variadic
                ? AbiBoundaryKind::ExternC
                : function_pointer_boundary();
            const std::string fallback = ensure_abi_thunk(target,
                external->return_type,
                external->parameters, outer_convention, outer_boundary,
                extern_call_convention(external), extern_call_boundary(),
                false,
                external->c_variadic);
            return select_export_callback_address(external, fallback);
        }
        return std::string();
    }

    std::string CodeGenerator::function_address_reference(
        const std::string& name) {
        auto fit = function_by_name_.find(name);
        if (fit != function_by_name_.end() && fit->second != nullptr) {
            AST::FunctionDefinition* function = fit->second;
            const std::string shared =
                export_function_address_symbol(function);
            if (!shared.empty()) {
                return shared;
            }
            const std::string target = function->is_export
                ? llvm_identifier_operand('@', function->name)
                : source_function_symbol(function->name);
            std::vector<AST::Type> parameters = function->parameters;
            const bool variadic = function_has_pack_parameter(function);
            if (variadic) { parameters.pop_back(); }
            return ensure_abi_thunk(target, function->return_type,
                parameters, function_pointer_convention(),
                function_pointer_boundary(),
                function_definition_convention(),
                function->is_export
                    ? AbiBoundaryKind::ExportC
                    : function_definition_boundary(function),
                variadic, false);
        }
        auto eit = extern_by_name_.find(name);
        if (eit != extern_by_name_.end() && eit->second != nullptr) {
            AST::ExternDeclaration* external = eit->second;
            std::string target = llvm_identifier_operand(
                '@', extern_ir_symbol(external));
            const AbiConvention outer_convention = external->c_variadic
                ? AbiConvention::PlatformC : function_pointer_convention();
            const AbiBoundaryKind outer_boundary = external->c_variadic
                ? AbiBoundaryKind::ExternC
                : function_pointer_boundary();
            const std::string fallback = ensure_abi_thunk(target,
                external->return_type,
                external->parameters, outer_convention, outer_boundary,
                extern_call_convention(external), extern_call_boundary(),
                false,
                external->c_variadic);
            return select_export_callback_address(external, fallback);
        }
        return function_reference(name);
    }

    void CodeGenerator::declare_weak_export_callback(
        const std::string& symbol) {
        if (!declared_weak_export_callbacks_.insert(symbol).second) {
            return;
        }
        emit_line("declare extern_weak void " +
            llvm_identifier_operand('@', symbol) + "() nounwind");
    }

    std::string CodeGenerator::select_export_callback_address(
        const AST::ExternDeclaration* external,
        const std::string& fallback) {
        if (external == nullptr || external->c_variadic ||
            fallback.empty() || gallt_abi_ ||
            extern_ir_symbol(external) != external->c_symbol_name) {
            return fallback;
        }
        const FunctionAbiPlan outer_plan = plan_function_abi(
            function_pointer_convention(), function_pointer_boundary(),
            external->return_type, external->parameters, false);
        const FunctionAbiPlan target_plan = plan_function_abi(
            function_definition_convention(),
            AbiBoundaryKind::ExportC, external->return_type,
            external->parameters, false);
        if (abi_plans_compatible(outer_plan, target_plan)) {
            return fallback;
        }
        const std::string callback = export_callback_symbol_name(
            external->c_symbol_name, external->return_type,
            external->parameters);
        declare_weak_export_callback(callback);
        const std::string operand =
            llvm_identifier_operand('@', callback);
        const std::string present = new_temp("export_callback_present");
        emit_line(present + " = icmp ne ptr " + operand + ", null");
        const std::string selected = new_temp("export_callback");
        emit_line(selected + " = select i1 " + present + ", ptr " +
            operand + ", ptr " + fallback);
        return selected;
    }

    void CodeGenerator::emit_extern_string_return_cleanup(
        const AST::ExternDeclaration* external,
        const std::string& returned_pointer,
        AbiTransferKind transfer) {
        if (returned_pointer.empty()) {
            return;
        }
        if (transfer == AbiTransferKind::Transfer) {
            emit_line("call void @gallt_free_ptr(ptr " +
                returned_pointer + ")");
            return;
        }
        if (external == nullptr || external->c_variadic ||
            gallt_abi_ ||
            extern_ir_symbol(external) != external->c_symbol_name) {
            return;
        }
        const FunctionAbiPlan outer_plan = plan_function_abi(
            function_pointer_convention(), function_pointer_boundary(),
            external->return_type, external->parameters, false);
        const FunctionAbiPlan target_plan = plan_function_abi(
            function_definition_convention(),
            AbiBoundaryKind::ExportC, external->return_type,
            external->parameters, false);
        if (abi_plans_compatible(outer_plan, target_plan)) {
            return;
        }
        const std::string callback = export_callback_symbol_name(
            external->c_symbol_name, external->return_type,
            external->parameters);
        declare_weak_export_callback(callback);
        const std::string operand =
            llvm_identifier_operand('@', callback);
        const std::string present = new_temp("export_return_owned");
        const std::string release_label = new_label("release_export_string");
        const std::string done_label = new_label("release_export_done");
        emit_line(present + " = icmp ne ptr " + operand + ", null");
        emit_line("br i1 " + present + ", label %" + release_label +
            ", label %" + done_label);
        start_block(release_label);
        emit_line("call void @gallt_free_ptr(ptr " +
            returned_pointer + ")");
        emit_line("br label %" + done_label);
        start_block(done_label);
    }

    void CodeGenerator::emit_abi_adaptor(
        const FunctionAbiPlan& outer_plan,
        const FunctionAbiPlan& target_plan,
        const std::string& outer_symbol,
        const std::string& symbol_name,
        const std::string& target_symbol,
        bool externalizable,
        bool force_external,
        const AST::Type& return_type,
        const std::vector<AST::Type>& parameters,
        bool variadic) {
        const AbiThunkRequest request{
            outer_symbol, target_symbol, return_type, parameters };
        const FunctionAbiPlan& c_plan = outer_plan;
        const FunctionAbiPlan& gallt_plan = target_plan;

            current_function_ = nullptr;
            current_sret_pointer_.clear();
            pending_sret_destinations_.clear();
            statement_temporaries_.clear();
            cleanup_scopes_.clear();
            scopes_.clear();
            emitted_labels_.clear();
            current_label_.clear();
            hoisted_allocas_.clear();
            debug_location_valid_ = false;
            debug_subprogram_id_ = 0;

            std::string header = "define ";
            if (!force_external) {
                header += function_linkage(
                    symbol_name, externalizable, false);
            }
            const std::string return_attribute =
                abi_attribute_text(c_plan.return_plan.attribute);
            if (!return_attribute.empty()) {
                header += return_attribute + " ";
            }
            header += abi_return_llvm_type(c_plan.return_plan) + " " +
                request.name + "(";

            bool has_parameter = false;
            if (c_plan.return_plan.kind == AbiReturnKind::Sret) {
                header += "ptr " + abi_sret_attribute(
                    c_plan.return_plan) +
                    " %__abi_sret";
                has_parameter = true;
            }

            std::vector<std::vector<std::string>> incoming_names;
            incoming_names.reserve(request.parameters.size());
            for (std::size_t i = 0; i < c_plan.params.size(); ++i) {
                const AbiParamPlan& parameter = c_plan.params[i];
                const std::string base = "__abi_arg_" + std::to_string(i);
                if (has_parameter) {
                    header += ", ";
                }
                header += abi_parameter_signature(parameter, base);
                has_parameter = true;

                std::vector<std::string> names;
                if (parameter.kind == AbiParamKind::AggregateSplit) {
                    for (std::size_t piece_index = 0;
                        piece_index < parameter.pieces.size(); ++piece_index) {
                        names.push_back("%" + llvm_mangle_identifier(
                            base + "$abi" + std::to_string(piece_index)));
                    }
                } else {
                    names.push_back("%" + llvm_mangle_identifier(base));
                }
                incoming_names.push_back(std::move(names));
            }
            if (variadic) {
                if (has_parameter) { header += ", "; }
                header += "ptr %__abi_pack_data, i32 %__abi_pack_len";
                has_parameter = true;
            }
            header += ") nounwind {";
            emit_line(header);
            start_block(new_label("abi_thunk_entry"));
            hoist_insert_index_ = lines_.size();

            std::vector<std::string> target_arguments;
            std::vector<CleanupRecord> owned_parameters;
            std::string target_sret_storage;
            if (gallt_plan.return_plan.kind == AbiReturnKind::Sret) {
                target_sret_storage =
                    c_plan.return_plan.kind == AbiReturnKind::Sret
                    ? "%__abi_sret"
                    : emit_alloca(llvm_type(request.return_type),
                        "abi_target_sret");
                target_arguments.push_back("ptr " +
                    abi_sret_attribute(gallt_plan.return_plan) + " " +
                    target_sret_storage);
            }

            for (std::size_t i = 0; i < request.parameters.size(); ++i) {
                const AST::Type& parameter_type = request.parameters[i];
                const AbiParamPlan& outer_parameter = c_plan.params[i];
                const AbiParamPlan& target_parameter = gallt_plan.params[i];
                const bool is_object =
                    parameter_type.is_struct_or_union() ||
                    parameter_type.kind == TypeKind::Array ||
                    parameter_type.kind == TypeKind::String;

                std::string object_address;
                if (is_object) {
                    if (outer_parameter.kind ==
                            AbiParamKind::GalltPointer ||
                        outer_parameter.kind ==
                            AbiParamKind::CIndirectPointer ||
                        outer_parameter.kind == AbiParamKind::CByVal) {
                        object_address = incoming_names[i].front();
                    } else if (outer_parameter.kind ==
                        AbiParamKind::Value) {
                        if (!parameter_type.is_struct_or_union() &&
                            parameter_type.kind != TypeKind::Array) {
                            object_address = incoming_names[i].front();
                        } else {
                            object_address = emit_alloca(
                                llvm_type(parameter_type), "abi_param");
                            emit_line("store " +
                                llvm_type(parameter_type) + " " +
                                incoming_names[i].front() + ", ptr " +
                                object_address);
                        }
                    } else if (outer_parameter.kind ==
                        AbiParamKind::CStringPointer) {
                        if (target_parameter.kind ==
                            AbiParamKind::CStringPointer) {
                            object_address = incoming_names[i].front();
                        } else {
                            object_address = c_string_to_gallt_string(
                                incoming_names[i].front(), "abi_param");
                        }
                    } else {
                        object_address = emit_alloca(
                            llvm_type(parameter_type), "abi_param");
                        zero_abi_storage(object_address,
                            type_size(parameter_type));
                        for (std::size_t piece_index = 0;
                            piece_index < outer_parameter.pieces.size();
                            ++piece_index) {
                            unpack_abi_piece(object_address,
                                outer_parameter.pieces[piece_index],
                                incoming_names[i][piece_index]);
                        }
                    }
                }

                if (target_parameter.kind == AbiParamKind::GalltPointer &&
                    (outer_parameter.kind ==
                         AbiParamKind::CIndirectPointer ||
                     outer_parameter.kind == AbiParamKind::CByVal) &&
                    parameter_type.is_struct_or_union() &&
                    !object_address.empty()) {
                    const std::string owned_object = emit_alloca(
                        llvm_type(parameter_type), "abi_param_copy");
                    emit_memberwise_copy(parameter_type, owned_object,
                        object_address, false);
                    object_address = owned_object;
                }

                if (outer_plan.boundary == AbiBoundaryKind::Internal &&
                    target_plan.boundary != AbiBoundaryKind::Internal &&
                    parameter_type.kind == TypeKind::String &&
                    type_needs_cleanup(parameter_type) &&
                    !object_address.empty()) {
                    owned_parameters.push_back(
                        CleanupRecord{ parameter_type, object_address });
                }

                switch (target_parameter.kind) {
                case AbiParamKind::GalltPointer:
                case AbiParamKind::CIndirectPointer:
                    target_arguments.push_back("ptr align " +
                        std::to_string(target_parameter.align) + " " +
                        object_address);
                    break;
                case AbiParamKind::CStringPointer:
                    if (outer_parameter.kind ==
                        AbiParamKind::CStringPointer) {
                        target_arguments.push_back("ptr " +
                            incoming_names[i].front());
                    } else {
                        target_arguments.push_back("ptr " +
                            string_cstr_pointer(object_address));
                    }
                    break;
                case AbiParamKind::CByVal:
                    target_arguments.push_back("ptr byval(" +
                        abi_byval_type(target_parameter) + ") align " +
                        std::to_string(target_parameter.align) + " " +
                        object_address);
                    break;
                case AbiParamKind::AggregateDirect: {
                    if (target_parameter.pieces.empty()) {
                        break;
                    }
                    const AbiPiece& piece =
                        target_parameter.pieces.front();
                    std::string value =
                        pack_abi_piece(object_address, piece);
                    target_arguments.push_back(
                        abi_piece_ir_type(piece) + " " + value);
                    break;
                }
                case AbiParamKind::AggregateSplit:
                    for (const AbiPiece& piece :
                        target_parameter.pieces) {
                        std::string value =
                            pack_abi_piece(object_address, piece);
                        target_arguments.push_back(
                            abi_piece_ir_type(piece) + " " + value);
                    }
                    break;
                case AbiParamKind::Value: {
                    std::string value;
                    if (parameter_type.is_struct_or_union() ||
                        parameter_type.kind == TypeKind::Array) {
                        value = new_temp("abi_param_value");
                        emit_line(value + " = load " +
                            llvm_type(parameter_type) + ", ptr " +
                            object_address);
                    } else {
                        value = incoming_names[i].front();
                    }
                    std::string argument =
                        abi_physical_ir_type(target_parameter.type);
                    const std::string attribute =
                        abi_attribute_text(target_parameter.attribute);
                    if (!attribute.empty()) {
                        argument += " " + attribute;
                    }
                    argument += " " + value;
                    target_arguments.push_back(std::move(argument));
                    break;
                }
                }
            }

            if (variadic) {
                target_arguments.push_back("ptr %__abi_pack_data");
                target_arguments.push_back("i32 %__abi_pack_len");
            }

            std::string call_text = "call ";
            const std::string target_return_attribute =
                abi_attribute_text(gallt_plan.return_plan.attribute);
            if (!target_return_attribute.empty()) {
                call_text += target_return_attribute + " ";
            }
            call_text += abi_return_llvm_type(gallt_plan.return_plan) + " ";
            call_text += request.target + "(";
            for (std::size_t i = 0; i < target_arguments.size(); ++i) {
                if (i != 0) {
                    call_text += ", ";
                }
                call_text += target_arguments[i];
            }
            call_text += ")";

            std::string target_result;
            if (gallt_plan.return_plan.kind == AbiReturnKind::Void ||
                gallt_plan.return_plan.kind == AbiReturnKind::Sret) {
                emit_line(call_text);
            } else {
                target_result = new_temp("abi_thunk_result");
                emit_line(target_result + " = " + call_text);
            }

            std::string converted_string_storage;
            std::string converted_string_pointer;
            if (request.return_type.kind == TypeKind::String &&
                c_plan.return_plan.type.kind ==
                    AbiPhysicalKind::StringObject &&
                gallt_plan.return_plan.type.kind ==
                    AbiPhysicalKind::Pointer) {
                converted_string_storage = c_string_to_gallt_string(
                    target_result, "abi_return_string");
                if (gallt_plan.return_plan.transfer ==
                    AbiTransferKind::Transfer) {
                    emit_line("call void @gallt_free_ptr(ptr " +
                        target_result + ")");
                }
            } else if (request.return_type.kind == TypeKind::String &&
                c_plan.return_plan.type.kind ==
                    AbiPhysicalKind::Pointer &&
                gallt_plan.return_plan.type.kind ==
                    AbiPhysicalKind::StringObject) {
                std::string target_string_storage =
                    gallt_plan.return_plan.kind == AbiReturnKind::Sret
                    ? target_sret_storage
                    : emit_alloca("%struct.gallt.string",
                        "abi_target_string");
                if (gallt_plan.return_plan.kind !=
                    AbiReturnKind::Sret) {
                    emit_line("store %struct.gallt.string " +
                        target_result + ", ptr " + target_string_storage);
                }
                converted_string_pointer = owned_c_string_pointer(
                    target_string_storage);
                emit_destroy_string_at(request.return_type,
                    target_string_storage);
            }

            for (auto it = owned_parameters.rbegin();
                it != owned_parameters.rend(); ++it) {
                emit_destroy_string_at(it->type, it->address);
            }

            auto target_result_object = [&]() -> std::string {
                if (!request.return_type.is_struct_or_union()) {
                    return std::string();
                }
                if (gallt_plan.return_plan.kind ==
                    AbiReturnKind::Sret) {
                    return target_sret_storage;
                }
                return abi_unpack_return_object(request.return_type,
                    gallt_plan.return_plan, target_result,
                    "abi_target_result");
            };

            if (c_plan.return_plan.kind == AbiReturnKind::Sret) {
                if (gallt_plan.return_plan.kind !=
                    AbiReturnKind::Sret) {
                    if (request.return_type.is_struct_or_union()) {
                        const std::string object_address =
                            target_result_object();
                        emit_line(
                            "call void @llvm.memcpy.p0.p0.i64(ptr align " +
                            std::to_string(
                                type_align(request.return_type)) + " " +
                            "%__abi_sret, ptr align " +
                            std::to_string(
                                type_align(request.return_type)) + " " +
                            object_address + ", i64 " +
                            std::to_string(
                                type_size(request.return_type)) +
                            ", i1 false)");
                    } else {
                        emit_line("store " +
                            llvm_type(request.return_type) + " " +
                            target_result + ", ptr %__abi_sret");
                    }
                }
                emit_line("ret void");
            } else if (c_plan.return_plan.kind ==
                AbiReturnKind::Void) {
                emit_line("ret void");
            } else if (c_plan.return_plan.kind ==
                    AbiReturnKind::AggregateDirect ||
                c_plan.return_plan.kind ==
                    AbiReturnKind::AggregateCoerced) {
                const std::string object_address =
                    target_result_object();
                std::string value =
                    abi_pack_aggregate_return(c_plan.return_plan,
                        object_address, "abi_ret_agg");
                emit_line("ret " +
                    abi_return_llvm_type(c_plan.return_plan) + " " +
                    value);
            } else if (request.return_type.kind == TypeKind::String &&
                c_plan.return_plan.type.kind ==
                    AbiPhysicalKind::StringObject &&
                gallt_plan.return_plan.type.kind ==
                    AbiPhysicalKind::Pointer) {
                std::string result = new_temp("abi_return_string");
                emit_line(result + " = load %struct.gallt.string, ptr " +
                    converted_string_storage);
                emit_line("ret %struct.gallt.string " + result);
            } else if (request.return_type.kind == TypeKind::String &&
                c_plan.return_plan.type.kind ==
                    AbiPhysicalKind::Pointer &&
                gallt_plan.return_plan.type.kind ==
                    AbiPhysicalKind::StringObject) {
                emit_line("ret " +
                    abi_return_llvm_type(c_plan.return_plan) + " " +
                    converted_string_pointer);
            } else {
                std::string result = target_result;
                if (request.return_type.is_struct_or_union()) {
                    const std::string object_address =
                        target_result_object();
                    result = new_temp("abi_return_object");
                    emit_line(result + " = load " +
                        abi_return_llvm_type(c_plan.return_plan) +
                        ", ptr " + object_address);
                }
                emit_line("ret " +
                    abi_return_llvm_type(c_plan.return_plan) + " " +
                    result);
            }

            flush_hoisted_allocas();
            emit_line("}");
    }

    void CodeGenerator::emit_abi_thunks() {
        for (const AbiThunkRequest& request : abi_thunks_) {
            const FunctionAbiPlan outer_plan = plan_function_abi(
                request.outer_convention, request.outer_boundary,
                request.return_type, request.parameters, false);
            const FunctionAbiPlan target_plan = plan_function_abi(
                request.target_convention, request.target_boundary,
                request.return_type, request.parameters, false);
            std::string symbol_name = request.linkage_name;
            if (symbol_name.empty()) {
                symbol_name = request.name;
                if (!symbol_name.empty() && symbol_name.front() == '@') {
                    symbol_name.erase(0, 1);
                }
            }
            emit_abi_adaptor(outer_plan, target_plan, request.name,
                symbol_name, request.target, request.externalizable,
                request.force_external,
                request.return_type, request.parameters, request.variadic);
        }
    }

}
