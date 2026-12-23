#include "codegen.hpp"
#include "codegen_detail.hpp"
#include "../semantic/constant_folding.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <sstream>
#include <stdexcept>
#include <system_error>

using namespace gallt::AST;

namespace gallt {
    using namespace codegen_detail;

    std::string CodeGenerator::builtin_function_reference(
        const std::string& name) {
        const builtin_catalog::BuiltinFunctionInfo* info =
            builtin_catalog::find_internal_function(name);
        if (info != nullptr) {
            const std::string builtin_name(info->name);
            return info->wrapper
                ? "@sgc_builtin_" + builtin_name
                : std::string(info->runtime_symbol);
        }

        if (name == "output") { return "@gallt_output_string"; }
        if (name == "erroutput") { return "@gallt_erroutput_string"; }
        if (name == "free") { return "@gallt_free_ptr"; }
        if (name == "input") { return "@sgc_builtin_input"; }
        return std::string();
    }

    std::string CodeGenerator::function_reference(const std::string& name) {
        if (name == "main") { return "@glt_main"; }

        for (const auto& top : program_->top_levels) {
            if (auto* f = dynamic_cast<AST::FunctionDefinition*>(top.get())) {
                if (f->name == name) { return source_function_symbol(name); }
            }
        }

        for (const auto& top : program_->top_levels) {
            if (auto* e = dynamic_cast<AST::ExternDeclaration*>(top.get())) {
                if (e->name == name) {
                    return llvm_identifier_operand('@', extern_ir_symbol(e));
                }
            }
        }

        auto lifecycle = lifecycle_catalog_.find(name);
        if (lifecycle != lifecycle_catalog_.end()) {
            require_lifecycle_functions(lifecycle->second.first);
            return llvm_mangled_operand('@', "glt_" + name);
        }

        return builtin_function_reference(name);
    }

    const AST::FunctionDefinition* CodeGenerator::function_for_reference(
        const std::string& reference) const {
        for (const auto& top : program_->top_levels) {
            auto* function = dynamic_cast<AST::FunctionDefinition*>(top.get());
            if (function != nullptr &&
                source_function_symbol(function->name) == reference) {
                return function;
            }
        }

        return nullptr;
    }

    void CodeGenerator::emit_builtin_function_wrappers() {
            auto emit_sret_wrapper = [&](const std::string& name,
                                     const std::string& callee,
                                     const std::vector<std::string>& params) {
            const std::string symbol_name = "sgc_builtin_" + name;
            std::string definition = "define " +
                function_linkage(symbol_name, true, false) +
                "void @sgc_builtin_" + name +
                "(ptr sret(%struct.gallt.string) align 8 %result";
            std::string call = "call void @" + callee + "(ptr %result";
            for (std::size_t i = 0; i < params.size(); ++i) {
                definition += ", " + params[i] + " %arg" + std::to_string(i);
                call += ", " + params[i] + " %arg" + std::to_string(i);
            }
            definition += ") nounwind {";
            call += ")";
            emit_line(definition);
            emit_line("entry:");
            emit_line(call);
            emit_line("ret void");
            emit_line("}");
        };

        if (referenced_builtins_.count("input") != 0) {
            emit_line("define " +
                function_linkage("sgc_builtin_input", true, false) +
                "i32 @sgc_builtin_input() nounwind {");
            emit_line("entry:");
            emit_line("%input_slot = alloca i32");
            emit_line("call void @gallt_input_i32(ptr %input_slot)");
            emit_line("%input_value = load i32, ptr %input_slot");
            emit_line("ret i32 %input_value");
            emit_line("}");
        }
        if (referenced_builtins_.count("strconcat") != 0) {
            emit_sret_wrapper("strconcat", "gallt_string_concat", { "ptr", "ptr" });
        }
        if (referenced_builtins_.count("strcopy") != 0) {
            emit_sret_wrapper("strcopy", "gallt_string_copy", { "ptr" });
        }
        if (referenced_builtins_.count("strmove") != 0) {
            emit_sret_wrapper("strmove", "gallt_string_move", { "ptr" });
        }
        if (referenced_builtins_.count("strsubstr") != 0) {
            emit_sret_wrapper("strsubstr", "gallt_string_substr",
                { "ptr", "i32", "i32" });
        }
        if (referenced_builtins_.count("strreplace") != 0) {
            emit_sret_wrapper("strreplace", "gallt_string_replace",
                { "ptr", "ptr", "ptr" });
        }
        if (referenced_builtins_.count("strupper") != 0) {
            emit_sret_wrapper("strupper", "gallt_string_upper", { "ptr" });
        }
        if (referenced_builtins_.count("strlower") != 0) {
            emit_sret_wrapper("strlower", "gallt_string_lower", { "ptr" });
        }
        if (referenced_builtins_.count("strtrim") != 0) {
            emit_sret_wrapper("strtrim", "gallt_string_trim", { "ptr" });
        }
        if (referenced_builtins_.count("strsplitget") != 0) {
            emit_sret_wrapper("strsplitget", "gallt_string_split_at",
                { "ptr", "ptr", "i32" });
        }
        if (referenced_builtins_.count("strread") != 0) {
            emit_sret_wrapper("strread", "gallt_string_read", {});
        }
    }

    bool CodeGenerator::ast_function_exists(const std::string& name) const {
        if (name.empty()) { return false; }

        for (const auto& top : program_->top_levels) {
            if (auto* f = dynamic_cast<AST::FunctionDefinition*>(top.get())) {
                if (f->name == name) { return true; }
            }
        }

        return false;
    }

    std::string CodeGenerator::extern_ir_symbol(const AST::ExternDeclaration* ext) const {
        auto cached = extern_ir_symbols_.find(ext);
        if (cached != extern_ir_symbols_.end()) { return cached->second; }
        std::string candidate = ext->c_symbol_name;

        for (const auto& top : program_->top_levels) {
            auto* other = dynamic_cast<AST::ExternDeclaration*>(top.get());
            if (other == nullptr || other == ext) { continue; }
            if (other->c_symbol_name != ext->c_symbol_name) { continue; }
            if (!(other->parameters == ext->parameters &&
                other->return_type == ext->return_type)) {
                std::string type_text = ext->return_type.to_string();
                for (const AST::Type& p : ext->parameters) { type_text += "$" + p.to_string(); }
                std::string decorated;

                for (char c : type_text) {
                    if (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '$') {
                        decorated += c;
                    }
                }

                candidate = ext->c_symbol_name + "$" + decorated;
                break;
            }
        }

        extern_ir_symbols_[ext] = candidate;
        return candidate;
    }

    std::string CodeGenerator::function_reference_for(const AST::PrimaryExpression* callee) {
        if (callee == nullptr) { return std::string(); }
        auto fit = resolved_functions_.find(callee);
        if (fit != resolved_functions_.end() && fit->second != nullptr) {
            std::string reference = function_reference(fit->second->name);
            if (!reference.empty()) { return reference; }
        }

        auto eit = resolved_externs_.find(callee);
        if (eit != resolved_externs_.end() && eit->second != nullptr) {
            return llvm_identifier_operand('@',
                extern_ir_symbol(eit->second));
        }

        return std::string();
    }

    void CodeGenerator::emit_output_call(AST::PostfixExpression* call, bool use_stderr) {
        const std::string prefix = use_stderr ? "@gallt_erroutput_" : "@gallt_output_";
        for (std::size_t arg_index = 0; arg_index < call->arguments.size();
            ++arg_index) {
            auto& arg_expr = call->arguments[arg_index];
            if (emit_output_pack_expansion(arg_expr.get(), use_stderr)) {
                continue;
            }

            ExprValue arg;
            AST::Type argument_type = resolved_type(arg_expr.get());
            if (argument_type.kind == TypeKind::String &&
                expression_is_lvalue(arg_expr.get())) {
                arg.type = argument_type;
                arg.address = gen_address(arg_expr.get());
                arg.is_lvalue = !arg.address.empty();
            }
            if (arg.address.empty()) {
                arg = gen_expr(arg_expr.get());
            }
            if (arg.value.empty() && arg.address.empty()) {
                if (diagnostics_ != nullptr) {
                    diagnostics_->report_error(arg_expr->location,
                        ErrorCode::ExpressionSyntaxError,
                        "output argument cannot be materialized");
                }
                continue;
            }
            std::string owned = arg.owned_string;

            switch (arg.type.kind) {
            case TypeKind::Int:
                emit_line("call void " + prefix + "i32(i32 " + arg.value + ")");
                break;
            case TypeKind::Uint:
                emit_line("call void " + prefix + "u32(i32 " + arg.value + ")");
                break;
            case TypeKind::Sint: {
                std::string extended = new_temp("output_sint");
                emit_line(extended + " = sext i16 " + arg.value + " to i32");
                emit_line("call void " + prefix + "i32(i32 " + extended + ")");
                break;
            }
            case TypeKind::Suint: {
                std::string extended = new_temp("output_suint");
                emit_line(extended + " = zext i16 " + arg.value + " to i32");
                emit_line("call void " + prefix + "u32(i32 " + extended + ")");
                break;
            }
            case TypeKind::Lint:
                emit_line("call void " + prefix + "i64(i64 " + arg.value + ")");
                break;
            case TypeKind::Luint:
                emit_line("call void " + prefix + "u64(i64 " + arg.value + ")");
                break;
            case TypeKind::Uchar:
                emit_line("call void " + prefix + "char(i8 " + arg.value + ")");
                break;
            case TypeKind::Float:
                emit_line("call void " + prefix + "f32(float " + arg.value + ")");
                break;
            case TypeKind::Double:
                emit_line("call void " + prefix + "f64(double " + arg.value + ")");
                break;
            case TypeKind::Char:
                emit_line("call void " + prefix + "char(i8 " + arg.value + ")");
                break;
            case TypeKind::Bool:
                emit_line("call void " + prefix + "bool(i8 " + arg.value + ")");
                break;
            case TypeKind::String: {
                std::string addr = !arg.address.empty() ? arg.address : arg.value;
                emit_line("call void " + prefix + "string(ptr " + addr + ")");
                break;
            }
            case TypeKind::Pointer:
            case TypeKind::Array:
            case TypeKind::Function:
                emit_line("call void " + prefix + "ptr(ptr " + arg.value + ")");
                break;
            case TypeKind::Void:
            case TypeKind::Struct:
            case TypeKind::Union:
            default:
                if (diagnostics_ != nullptr) {
                    diagnostics_->report_error_template(call->location,
                        ErrorCode::FunctionArgTypeMismatch,
                        { std::to_string(arg_index + 1), "printable value",
                          arg.type.to_string() });
                }
                break;
            }

            if (!owned.empty()) {
                emit_line("call void @gallt_string_destroy(ptr " + owned + ")");
            }
        }
    }

    void CodeGenerator::emit_input_call(AST::PostfixExpression* call, ExprValue& result) {
        if (call->arguments.empty()) {
            std::string ptr = emit_alloca("i32", "input_slot");
            emit_line("call void @gallt_input_i32(ptr " + ptr + ")");
            std::string val = new_temp("inputval");
            emit_line(val + " = load i32, ptr " + ptr);
            result.value = val;
            result.type = Type::make_int();
            return;
        }

        result.type = Type::make_void();
        for (auto& argument : call->arguments) {
            ExprValue destination = gen_expr(argument.get());
            if (destination.type.kind != TypeKind::Pointer ||
                !destination.type.pointee_type ||
                destination.value.empty()) {
                continue;
            }

            const Type& target = *destination.type.pointee_type;
            const std::string& address = destination.value;

            switch (target.kind) {
            case TypeKind::Int:
                emit_line("call void @gallt_input_i32(ptr " + address + ")");
                break;
            case TypeKind::Uint:
                emit_line("call void @gallt_input_u32(ptr " + address + ")");
                break;
            case TypeKind::Sint: {
                std::string storage = emit_alloca("i32", "input_sint");
                emit_line("call void @gallt_input_i32(ptr " + storage + ")");
                std::string loaded = new_temp("input_sint_value");
                emit_line(loaded + " = load i32, ptr " + storage);
                std::string narrowed = new_temp("input_sint_narrow");
                emit_line(narrowed + " = trunc i32 " + loaded + " to i16");
                emit_line("store i16 " + narrowed + ", ptr " + address);
                break;
            }
            case TypeKind::Suint: {
                std::string storage = emit_alloca("i32", "input_suint");
                emit_line("call void @gallt_input_u32(ptr " + storage + ")");
                std::string loaded = new_temp("input_suint_value");
                emit_line(loaded + " = load i32, ptr " + storage);
                std::string narrowed = new_temp("input_suint_narrow");
                emit_line(narrowed + " = trunc i32 " + loaded + " to i16");
                emit_line("store i16 " + narrowed + ", ptr " + address);
                break;
            }
            case TypeKind::Lint:
                emit_line("call void @gallt_input_i64(ptr " + address + ")");
                break;
            case TypeKind::Luint:
                emit_line("call void @gallt_input_u64(ptr " + address + ")");
                break;
            case TypeKind::Uchar:
                emit_line("call void @gallt_input_uchar(ptr " + address + ")");
                break;
            case TypeKind::Float:
                emit_line("call void @gallt_input_f32(ptr " + address + ")");
                break;
            case TypeKind::Double:
                emit_line("call void @gallt_input_f64(ptr " + address + ")");
                break;
            case TypeKind::Char:
                emit_line("call void @gallt_input_char(ptr " + address + ")");
                break;
            case TypeKind::Bool:
                emit_line("call void @gallt_input_bool(ptr " + address + ")");
                break;
            case TypeKind::String:
                emit_line("call void @gallt_input_string(ptr " + address + ")");
                break;
            default:
                break;
            }
        }
    }

    void CodeGenerator::emit_free_call(AST::PostfixExpression* call) {
        if (call->arguments.size() != 1) { return; }
        ExprValue arg = gen_expr(call->arguments[0].get());
        emit_line("call void @gallt_free_ptr(ptr " + arg.value + ")");
    }

    std::vector<CodeGenerator::ExprValue>
    CodeGenerator::generate_builtin_arguments(
        AST::PostfixExpression* call, const std::string& name) {
        const builtin_catalog::BuiltinFunctionInfo* info =
            builtin_catalog::find_function(name);
        std::vector<ExprValue> arguments;
        arguments.reserve(call->arguments.size());
        for (std::size_t i = 0; i < call->arguments.size(); ++i) {
            AST::Expression* argument = call->arguments[i].get();
            AST::Type expected = resolved_type(argument);
            if (info != nullptr && i < info->parameters.size()) {
                expected =
                    builtin_catalog::parameter_type(info->parameters[i]);
            }
            arguments.push_back(
                gen_aggregate_argument_source(argument, expected));
        }
        return arguments;
    }

    void CodeGenerator::destroy_builtin_temporaries(
        const std::vector<ExprValue>& arguments) {
        for (const ExprValue& value : arguments) {
            if (!value.owned_string.empty()) {
                emit_line("call void @gallt_string_destroy(ptr " +
                    value.owned_string + ")");
            }
        }
    }

    CodeGenerator::ExprValue CodeGenerator::emit_string_builtin_call(
        AST::PostfixExpression* call, const std::string& name) {
        ExprValue out;
        out.type = resolved_type(call);
        std::vector<ExprValue> args =
            generate_builtin_arguments(call, name);

        auto string_operand = [](const ExprValue& v) -> std::string {
            if (v.type.kind == TypeKind::String) {
                return !v.address.empty() ? v.address : v.value;
            }
            return v.value;
        };
        auto int_operand = [&](std::size_t i) -> std::string {
            return convert_value(args[i].value, args[i].type, Type::make_int());
        };
        auto char_operand = [&](std::size_t i) -> std::string {
            return convert_value(args[i].value, args[i].type, Type::make_char());
        };
        auto pointer_operand = [&](std::size_t i) -> std::string {
            if (!args[i].value.empty()) { return args[i].value; }
            return args[i].address;
        };
        auto destroy_temporaries = [&]() {
            destroy_builtin_temporaries(args);
        };
        auto emit_string_result = [&](const std::string& callee,
                                      const std::vector<std::string>& operands) {
            std::string slot = emit_alloca(llvm_type(Type::make_string()), "strresult");
            std::string text = "call void @" + callee + "(ptr " + slot;
            for (const std::string& operand : operands) {
                text += ", ptr " + operand;
            }
            text += ")";
            emit_line(text);
            destroy_temporaries();
            out.value = slot;
            out.address = slot;
            out.owned_string = slot;
            return out;
        };

        const std::size_t argc = args.size();
        if (name == "strlen") {
            if (argc != 1) { destroy_temporaries(); return out; }
            out.value = new_temp("strlen");
            emit_line(out.value + " = call i32 @gallt_string_length(ptr " +
                string_operand(args[0]) + ")");
            destroy_temporaries();
            return out;
        }

        if (name == "strconcat") {
            if (argc != 2) { destroy_temporaries(); return out; }
            return emit_string_result("gallt_string_concat",
                { string_operand(args[0]), string_operand(args[1]) });
        }
        if (name == "strcopy") {
            if (argc != 1) { destroy_temporaries(); return out; }
            return emit_string_result("gallt_string_copy",
                { string_operand(args[0]) });
        }

        if (name == "strmove") {
            if (argc != 1) { destroy_temporaries(); return out; }
            return emit_string_result("gallt_string_move",
                { string_operand(args[0]) });
        }
        if (name == "strcompare") {
            if (argc != 2) { destroy_temporaries(); return out; }
            out.value = new_temp("strcompare");
            emit_line(out.value + " = call i32 @gallt_string_compare(ptr " +
                string_operand(args[0]) + ", ptr " + string_operand(args[1]) + ")");
            destroy_temporaries();
            return out;
        }

        if (name == "strcontains") {
            if (argc != 2) { destroy_temporaries(); return out; }
            out.value = new_temp("strcontains");
            emit_line(out.value + " = call i8 @gallt_string_contains(ptr " +
                string_operand(args[0]) + ", ptr " + string_operand(args[1]) + ")");
            destroy_temporaries();
            return out;
        }

        if (name == "strsubstr") {
            if (argc != 3) { destroy_temporaries(); return out; }
            std::string slot = emit_alloca(llvm_type(Type::make_string()), "strresult");
            emit_line("call void @gallt_string_substr(ptr " + slot + ", ptr " +
                string_operand(args[0]) + ", i32 " + int_operand(1) + ", i32 " +
                int_operand(2) + ")");
            destroy_temporaries();
            out.value = slot;
            out.address = slot;
            out.owned_string = slot;
            return out;
        }

        if (name == "strfind") {
            if (argc != 2) { destroy_temporaries(); return out; }
            out.value = new_temp("strfind");
            emit_line(out.value + " = call i32 @gallt_string_find(ptr " +
                string_operand(args[0]) + ", ptr " + string_operand(args[1]) + ")");
            destroy_temporaries();
            return out;
        }

        if (name == "strreplace") {
            if (argc != 3) { destroy_temporaries(); return out; }
            return emit_string_result("gallt_string_replace",
                { string_operand(args[0]), string_operand(args[1]),
                  string_operand(args[2]) });
        }
        if (name == "strupper") {
            if (argc != 1) { destroy_temporaries(); return out; }
            return emit_string_result("gallt_string_upper",
                { string_operand(args[0]) });
        }

        if (name == "strlower") {
            if (argc != 1) { destroy_temporaries(); return out; }
            return emit_string_result("gallt_string_lower",
                { string_operand(args[0]) });
        }
        if (name == "strtrim") {
            if (argc != 1) { destroy_temporaries(); return out; }
            return emit_string_result("gallt_string_trim",
                { string_operand(args[0]) });
        }
        if (name == "strcharat") {
            if (argc != 2) { destroy_temporaries(); return out; }
            out.value = new_temp("strcharat");
            emit_line(out.value + " = call i8 @gallt_string_char_at(ptr " +
                string_operand(args[0]) + ", i32 " + int_operand(1) + ")");
            destroy_temporaries();
            return out;
        }

        if (name == "strsetchar") {
            if (argc != 3) { destroy_temporaries(); return out; }
            out.value = new_temp("strsetchar");
            emit_line(out.value + " = call i8 @gallt_string_set_char(ptr " +
                string_operand(args[0]) + ", i32 " + int_operand(1) + ", i8 " +
                char_operand(2) + ")");
            destroy_temporaries();
            return out;
        }

        if (name == "strsplitcount") {
            if (argc != 2) { destroy_temporaries(); return out; }
            out.value = new_temp("strsplitcount");
            emit_line(out.value + " = call i32 @gallt_string_split_count(ptr " +
                string_operand(args[0]) + ", ptr " + string_operand(args[1]) + ")");
            destroy_temporaries();
            return out;
        }

        if (name == "strsplitget") {
            if (argc != 3) { destroy_temporaries(); return out; }
            std::string slot = emit_alloca(llvm_type(Type::make_string()), "strresult");
            emit_line("call void @gallt_string_split_at(ptr " + slot + ", ptr " +
                string_operand(args[0]) + ", ptr " + string_operand(args[1]) +
                ", i32 " + int_operand(2) + ")");
            destroy_temporaries();
            out.value = slot;
            out.address = slot;
            out.owned_string = slot;
            return out;
        }

        if (name == "strread") {
            if (argc != 0) { destroy_temporaries(); return out; }
            std::string slot = emit_alloca(llvm_type(Type::make_string()), "strresult");
            emit_line("call void @llvm.memset.p0.i64(ptr align 8 " + slot +
                ", i8 0, i64 32, i1 false)");
            emit_line("call void @gallt_string_read(ptr " + slot + ")");
            out.value = slot;
            out.address = slot;
            out.owned_string = slot;
            return out;
        }

        if (name == "strwrite") {
            if (argc != 1) { destroy_temporaries(); return out; }
            emit_line("call void @gallt_string_write(ptr " +
                string_operand(args[0]) + ")");
            destroy_temporaries();
            return out;
        }

        destroy_temporaries();
        return out;
    }

    CodeGenerator::ExprValue CodeGenerator::emit_size_align_call(
        AST::PostfixExpression* call, bool is_size) {
        ExprValue out;
        out.type = Type::make_int();
        if (call->arguments.size() != 1) {
            out.value = "0";
            return out;
        }

        AST::Expression* arg = call->arguments[0].get();
        AST::Type target;
        bool resolved = false;

        if (auto* prim = dynamic_cast<AST::PrimaryExpression*>(arg)) {
            if (prim->is_layout_type) {
                target = prim->layout_type;
                resolved = true;
            } else if (prim->kind == AST::PrimaryExpression::Kind::Identifier) {
                std::string id = prim->identifier;
                LocalInfo* local = lookup_local(id);
                if (local != nullptr) {
                    target = local->type;
                    resolved = true;
                } else {
                    const std::optional<AST::Type> builtin =
                        AST::Type::from_builtin_name(id);
                    if (builtin.has_value()) {
                        target = *builtin;
                        resolved = true;
                    } else {
                        auto found = struct_by_name_.find(id);
                        if (found != struct_by_name_.end() && found->second != nullptr) {
                            target = Type::make_struct(id);
                            target.resolved_struct = found->second;
                            resolved = true;
                        }
                    }
                }
            }
        }

        if (!resolved) {
            ExprValue v = gen_expr(arg);
            target = v.type;
            destroy_owned_string(v);
        }
        if (target.is_plain_function()) {
            target.function_pointer = true;
        }

        if (target.kind == TypeKind::Void) {
            if (diagnostics_ != nullptr) {
                diagnostics_->report_error(arg->location, ErrorCode::InvalidTypeCast,
                    "cannot determine the type of the size/align argument");
            }
            out.value = "0";
            return out;
        }

        std::size_t n = is_size ? type_size(target) : type_align(target);
        out.value = std::to_string(n);
        return out;
    }

}
