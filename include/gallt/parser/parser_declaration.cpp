#include "../parser/parser.hpp"
#include "parser_detail.hpp"
#include "../semantic/constant_folding.hpp"
#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <string>
#include <system_error>

using namespace gallt::AST;

namespace gallt {
    using namespace parser_detail;

    namespace {

        enum class StructAttributeKind {
            NoCtor,
            NoDtor,
            NoCopy,
            NoMove,
            NoCopyCtor,
            NoCopyAssign,
            NoMoveCtor,
            NoMoveAssign,
        };

        struct StructAttributeEntry {
            std::string_view name;
            StructAttributeKind kind;
        };

        constexpr std::array<StructAttributeEntry, 8> kStructAttributes = {
            StructAttributeEntry{ "noctor", StructAttributeKind::NoCtor },
            StructAttributeEntry{ "nodtor", StructAttributeKind::NoDtor },
            StructAttributeEntry{ "nocopy", StructAttributeKind::NoCopy },
            StructAttributeEntry{ "nomove", StructAttributeKind::NoMove },
            StructAttributeEntry{ "nocopyctor", StructAttributeKind::NoCopyCtor },
            StructAttributeEntry{ "nocopyassign", StructAttributeKind::NoCopyAssign },
            StructAttributeEntry{ "nomovector", StructAttributeKind::NoMoveCtor },
            StructAttributeEntry{ "nomoveassign", StructAttributeKind::NoMoveAssign },
        };

        std::optional<StructAttributeKind> struct_attribute_kind(
            std::string_view name) {
            const auto match = std::ranges::find(
                kStructAttributes, name, &StructAttributeEntry::name);
            if (match == kStructAttributes.end()) {
                return std::nullopt;
            }
            return match->kind;
        }

    }

    bool Parser::at_type_alias_declaration() const {
        return current_.type == TokenType::Keyword_Typealias;
    }

    std::unique_ptr<TypeAliasDeclaration> Parser::parse_type_alias_declaration() {
        SourceLocation loc = current_location();
        advance();

        std::string alias_name;
        if (!check_identifier_name(alias_name, "type alias name")) {
            return nullptr;
        }

        if (!expect(TokenType::Assign,
            "expected '=' after type alias name")) {
            return nullptr;
        }

        const bool previous_type_alias_target = parsing_type_alias_target_;
        parsing_type_alias_target_ = true;
        Type target = parse_type(true, true);
        parsing_type_alias_target_ = previous_type_alias_target;

        declare_type_name(alias_name);
        expect_stmt_end("type alias declaration");
        return std::make_unique<TypeAliasDeclaration>(
            loc, std::move(target), alias_name);
    }

    bool Parser::parse_function_parameter_clause(
        std::vector<Type>& parameter_types,
        std::vector<std::string>& parameter_names,
        std::vector<std::unique_ptr<Expression>>& parameter_defaults,
        bool& variadic, bool& c_variadic, bool& const_qualified,
        const std::string& function_kind) {
        auto parameters = parse_parameter_list(
            &parameter_defaults, &variadic, &c_variadic);
        parameter_types = std::move(parameters.first);
        parameter_names = std::move(parameters.second);
        if (!expect(TokenType::RightParen,
            "expected ')' after parameter list")) {
            return false;
        }
        const_qualified = match(TokenType::Keyword_Const);
        if (const_qualified &&
            (current_.type == TokenType::Star ||
                current_.type == TokenType::Power)) {
            report_error_at(current_location(),
                ErrorCode::ExpressionSyntaxError,
                "unexpected '" + std::string(current_.lexeme) +
                    "' after const-qualified " + function_kind +
                    " parameter list");
            return false;
        }
        return true;
    }

    std::unique_ptr<Block> Parser::parse_function_body(
        const std::string& function_kind, bool recover_missing,
        bool report_only_without_new_error, SourceLocation function_location) {
        const std::size_t body_errors_before = diag_.error_count();
        ++function_body_depth_;
        auto body = parse_block();
        --function_body_depth_;
        if (body != nullptr) { return body; }

        if (!report_only_without_new_error ||
            diag_.error_count() == body_errors_before) {
            report_error(ErrorCode::ExpressionSyntaxError,
                "expected " + function_kind + " body");
        }
        if (!recover_missing) { return nullptr; }

        recover_missing_block();
        std::vector<std::unique_ptr<Statement>> items;
        items.push_back(make_error_statement(function_location));
        return std::make_unique<Block>(
            function_location, std::move(items));
    }

    std::unique_ptr<TopLevel> Parser::parse_function_definition(
        bool exported, SourceLocation export_location) {
        SourceLocation loc = current_location();
        Type ret_type = parse_type(true);

        std::string func_name;
        if (!check_identifier_name(func_name, "function name")) {
            return nullptr;
        }

        if (current_.type != TokenType::LeftParen) {
            if (exported) {
                report_error_template_at(export_location,
                    ErrorCode::ExportRequiresFunctionDefinition,
                    { std::string("variable declaration") });
            }
            if (ret_type.kind == TypeKind::Array &&
                ret_type.pack_projection == PackProjectionKind::None &&
                ret_type.array_suffix_from_type_specifier) {
                report_error_at(loc, ErrorCode::ExpressionSyntaxError,
                    "array size must follow the global variable name");
                return nullptr;
            }

            auto declarator = finish_variable_declarator(
                loc, std::move(ret_type), true, true, false,
                "global variable cannot have void type");
            if (!declarator.has_value()) {
                return nullptr;
            }

            std::unique_ptr<Initializer> init =
                parse_optional_variable_initializer(
                    "invalid global variable initializer");

            expect_stmt_end("global variable declaration");
            declare_value_name(func_name);
            auto decl = std::make_unique<VariableDeclaration>(
                loc, std::move(declarator->type), func_name,
                declarator->array_size, std::nullopt, std::move(init));
            decl->array_size_expr =
                std::move(declarator->array_size_expr);
            return decl;
        }
        advance();
        declare_function_name(func_name);
        DeclarationScopeGuard declaration_scope(*this);

        std::vector<std::unique_ptr<Expression>> param_defaults;
        bool variadic = false;
        bool c_variadic = false;
        bool const_qualified = false;
        std::vector<Type> param_types;
        std::vector<std::string> param_names;
        if (!parse_function_parameter_clause(param_types, param_names,
            param_defaults, variadic, c_variadic, const_qualified, "function")) {
            return nullptr;
        }

        if (c_variadic) {
            report_error(ErrorCode::ExpressionSyntaxError,
                "an unnamed '...' parameter is only allowed in extern declarations or function pointers");
        }

        auto body = parse_function_body("function", true, true, loc);

        ret_type.is_const = false;

        auto func = std::make_unique<FunctionDefinition>(
            loc, std::move(ret_type), func_name,
            std::move(param_types), std::move(param_names),
            std::move(body));
        func->param_defaults = std::move(param_defaults);
        func->is_export = exported;
        func->is_variadic = variadic;
        func->is_constexpr_function = const_qualified;
        return func;
    }

    bool Parser::at_operator_definition() {
        if (current_.type != TokenType::Identifier || current_.lexeme != "operator") {
            return false;
        }
        return looks_like_operator_definition();
    }

    bool Parser::looks_like_operator_definition() {
        std::size_t offset = 0;
        if (current_.type == TokenType::Identifier && current_.lexeme == "operator") {
            offset = 0;
        } else if (current_.type == TokenType::Identifier) {
            std::size_t after = scan_generic_instantiation_end();

            if (after != std::string::npos) {
                offset = after;
                if (lookahead_type(offset) == TokenType::Dot ||
                    lookahead_type(offset) == TokenType::ColonColon) {
                    offset += 2;
                }
            } else {
                offset = 1;
                while (lookahead_type(offset) == TokenType::ColonColon &&
                    lookahead_type(offset + 1) == TokenType::Identifier) {
                    offset += 2;
                }
            }

            while (lookahead_type(offset) == TokenType::Star ||
                lookahead_type(offset) == TokenType::Power) {
                ++offset;
            }
        } else if (is_type_start_keyword(current_.type)) {
            offset = 1;
            while (lookahead_type(offset) == TokenType::ColonColon &&
                lookahead_type(offset + 1) == TokenType::Identifier) {
                offset += 2;
            }
            while (lookahead_type(offset) == TokenType::Star ||
                lookahead_type(offset) == TokenType::Power) {
                ++offset;
            }
        } else {
            return false;
        }

        if (lookahead_type(offset) != TokenType::Identifier ||
            lookahead(offset).lexeme != "operator") {
            return false;
        }
        if (at_operator_symbol(lookahead_type(offset + 1)) ||
            lookahead_type(offset + 1) == TokenType::RightBracket) {
            return true;
        }
        std::size_t target = offset + 1;

        for (;;) {
            TokenType t = lookahead_type(target);
            if (t == TokenType::EndOfFile || t == TokenType::Newline ||
                t == TokenType::Semicolon || t == TokenType::LeftBrace ||
                t == TokenType::RightBrace || t == TokenType::Comma ||
                t == TokenType::RightParen) {
                return false;
            }
            if (t == TokenType::LeftParen) {
                return true;
            }
            const std::size_t generic_end =
                scan_generic_instantiation_end_at(
                    token_index_ + target);
            if (generic_end != std::string::npos) {
                target = generic_end - token_index_;
                continue;
            }
            ++target;
        }
    }

    bool Parser::at_operator_symbol(TokenType type) const {
        switch (type) {
        case TokenType::Plus:
        case TokenType::Minus:
        case TokenType::Star:
        case TokenType::Slash:
        case TokenType::Percent:
        case TokenType::Power:
        case TokenType::Pipe:
        case TokenType::Caret:
        case TokenType::Tilde:
        case TokenType::Equal:
        case TokenType::NotEqual:
        case TokenType::Greater:
        case TokenType::Less:
        case TokenType::GreaterEqual:
        case TokenType::LessEqual:
        case TokenType::LogicalAnd:
        case TokenType::LogicalOr:
        case TokenType::LogicalNot:
        case TokenType::AddressOf:
        case TokenType::Increment:
        case TokenType::Decrement:
        case TokenType::PlusAssign:
        case TokenType::MinusAssign:
        case TokenType::StarAssign:
        case TokenType::SlashAssign:
        case TokenType::PercentAssign:
        case TokenType::AndAssign:
        case TokenType::OrAssign:
        case TokenType::XorAssign:
        case TokenType::Question:
        case TokenType::LeftBracket:
        case TokenType::Arrow:
        case TokenType::Dot:
        case TokenType::Assign:
            return true;
        default:
            return false;
        }
    }

    std::unique_ptr<TopLevel> Parser::parse_operator_definition() {
        SourceLocation loc = current_location();
        Type return_type = Type::make_void();
        if (current_.type != TokenType::Identifier || current_.lexeme != "operator") {
            return_type = parse_type(true, false);
            if (current_.type != TokenType::Identifier ||
                current_.lexeme != "operator") {
                report_error_at(loc, ErrorCode::ExpressionSyntaxError,
                    "expected 'operator' in operator overload declaration");
                return nullptr;
            }
        }

        advance();
        std::string op_text;
        bool conversion = false;

        if (at_operator_symbol(current_.type)) {
            op_text = std::string(current_.lexeme);
            const bool shift_head = op_text == "<" || op_text == ">";
            const TokenType repeat_type = current_.type;
            advance();

            if (shift_head && current_.type == repeat_type) {
                op_text += op_text;
                advance();
                if (current_.type == TokenType::Assign) {
                    op_text += "=";
                    advance();
                }
            } else if (shift_head && current_.type == TokenType::LessEqual &&
                repeat_type == TokenType::Less) {
                op_text = "<<=";
                advance();
            } else if (shift_head && current_.type == TokenType::GreaterEqual &&
                repeat_type == TokenType::Greater) {
                op_text = ">>=";
                advance();
            }

            if (op_text == "?") {
                if (current_.type == TokenType::Colon) {
                    advance();
                }
                op_text = "?:";
            }

            if (op_text == "[") {
                if (!expect(TokenType::RightBracket, "expected ']' in operator[]")) {
                    return nullptr;
                }
                op_text = "[]";
            }
        } else {
            conversion = true;
        }

        Type conversion_target;
        if (conversion) {
            conversion_target = parse_type(true, false);
            if (conversion_target.kind == TypeKind::Void) {
                report_error_at(loc, ErrorCode::ConversionOperatorTargetInvalid,
                    "invalid conversion operator target type");
                return nullptr;
            }
            return_type = conversion_target;
        }

        if (!expect(TokenType::LeftParen, "expected '(' after operator name")) {
            return nullptr;
        }

        std::vector<std::unique_ptr<Expression>> param_defaults;
        bool variadic = false;
        bool c_variadic = false;
        bool const_qualified = false;
        std::vector<Type> param_types;
        std::vector<std::string> param_names;
        if (!parse_function_parameter_clause(param_types, param_names,
            param_defaults, variadic, c_variadic, const_qualified, "operator")) {
            return nullptr;
        }

        if (c_variadic) {
            report_error(ErrorCode::ExpressionSyntaxError,
                "an operator overload may not declare unnamed '...' parameters");
        }

        if (variadic) {
            report_error_template_at(loc,
                ErrorCode::OperatorOverloadVariadicNotAllowed,
                { op_text.empty() ? conversion_target.to_string() : op_text });
        }

        auto body = parse_function_body("operator", false, false, loc);
        if (body == nullptr) { return nullptr; }

        std::string raw_name;
        if (conversion) {
            raw_name = std::string("conv_") + conversion_target.to_string();
        } else if (op_text == "[]") {
            raw_name = "index";
        } else if (op_text == "->") {
            raw_name = "arrow";
        } else if (op_text == "++") {
            raw_name = param_types.size() == 2 ? "post_inc" : "pre_inc";
        } else if (op_text == "--") {
            raw_name = param_types.size() == 2 ? "post_dec" : "pre_dec";
        } else {
            raw_name = op_text;
        }

        std::string sanitized;
        sanitized.reserve(raw_name.size());

        for (char c : raw_name) {
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                (c >= '0' && c <= '9') || c == '_') {
                sanitized.push_back(c);
            } else {
                sanitized.push_back('_');
                static const char kHexDigits[] = "0123456789abcdef";
                const unsigned char code = static_cast<unsigned char>(c);
                sanitized.push_back(kHexDigits[(code >> 4) & 0xF]);
                sanitized.push_back(kHexDigits[code & 0xF]);
            }
        }

        if (sanitized.empty()) {
            sanitized = "op";
        }

        std::string name = std::string("__glt_op_") + sanitized;
        auto func = std::make_unique<FunctionDefinition>(
            loc, std::move(return_type), name,
            std::move(param_types), std::move(param_names),
            std::move(body));
        func->is_operator = true;
        func->overloaded_operator = op_text;
        func->is_conversion_operator = conversion;
        func->conversion_target_type = conversion_target;
        func->param_defaults = std::move(param_defaults);
        func->is_constexpr_function = const_qualified;
        return func;
    }

    std::unique_ptr<StructDefinition> Parser::parse_struct_definition() {
        SourceLocation loc = current_location();
        bool no_ctor = false;
        bool no_dtor = false;
        bool no_copy = false;
        bool no_move = false;
        bool no_copy_ctor = false;
        bool no_copy_assign = false;
        bool no_move_ctor = false;
        bool no_move_assign = false;
        std::vector<std::string> annotations;

        while (at_struct_attribute()) {
            advance();
            std::string attr(current_.lexeme);
            const std::string annotation = "[" + attr + "]";
            if (std::ranges::find(annotations, annotation) ==
                annotations.end()) {
                annotations.push_back(annotation);
            }
            if (const auto kind = struct_attribute_kind(attr);
                kind.has_value()) {
                switch (*kind) {
                case StructAttributeKind::NoCtor:
                    no_ctor = true;
                    break;
                case StructAttributeKind::NoDtor:
                    no_dtor = true;
                    break;
                case StructAttributeKind::NoCopy:
                    no_copy = true;
                    break;
                case StructAttributeKind::NoMove:
                    no_move = true;
                    break;
                case StructAttributeKind::NoCopyCtor:
                    no_copy_ctor = true;
                    break;
                case StructAttributeKind::NoCopyAssign:
                    no_copy_assign = true;
                    break;
                case StructAttributeKind::NoMoveCtor:
                    no_move_ctor = true;
                    break;
                case StructAttributeKind::NoMoveAssign:
                    no_move_assign = true;
                    break;
                }
            }
            advance();
            expect(TokenType::RightBracket, "expected ']' after struct attribute");
            skip_newlines();
        }

        if (current_.type != TokenType::Keyword_Struct &&
            current_.type != TokenType::Keyword_Union) {
            report_error(ErrorCode::ExpressionSyntaxError,
                "expected 'struct' or 'union'");
            return nullptr;
        }
        const bool is_union = current_.type == TokenType::Keyword_Union;
        advance();

        std::string struct_name;
        if (!check_identifier_name(struct_name,
            is_union ? "union name" : "struct name")) {
            return nullptr;
        }

        declare_type_name(struct_name);

        if (!expect(TokenType::LeftBrace, is_union
            ? "expected '{' after union name"
            : "expected '{' after struct name")) {
            recover_missing_block();
            std::vector<StructDefinition::Member> members;
            auto def = std::make_unique<StructDefinition>(
                loc, struct_name, std::move(members));
            def->is_union = is_union;
            def->annotations = annotations;
            def->no_ctor = no_ctor;
            def->no_dtor = no_dtor;
            def->no_copy = no_copy;
            def->no_move = no_move;
            def->no_copy_ctor = no_copy_ctor;
            def->no_copy_assign = no_copy_assign;
            def->no_move_ctor = no_move_ctor;
            def->no_move_assign = no_move_assign;
            return def;
        }

        std::vector<StructDefinition::Member> members;
        std::vector<std::unique_ptr<SpecialMemberFunction>> special_members;
        skip_newlines();

        while (current_.type != TokenType::RightBrace && current_.type != TokenType::EndOfFile) {
            skip_newlines();

            if (current_.type == TokenType::RightBrace) {
                break;
            }

            SourceLocation member_loc = current_location();

            if (current_.type == TokenType::Keyword_Export) {
                report_error_template(ErrorCode::ExportNotAllowedInContext,
                    { std::string(is_union
                        ? "a union definition"
                        : "a struct definition") });
                advance();
                int nested_braces = 0;
                while (current_.type != TokenType::EndOfFile) {
                    if (current_.type == TokenType::LeftBrace) {
                        ++nested_braces;
                    } else if (current_.type == TokenType::RightBrace) {
                        if (nested_braces == 0) { break; }
                        --nested_braces;
                    } else if (nested_braces == 0 &&
                        (current_.type == TokenType::Newline ||
                            current_.type == TokenType::Semicolon)) {
                        break;
                    }
                    advance();
                }
                skip_newlines();
                continue;
            }

            if (at_special_member_keyword()) {
                auto smf = parse_special_member_function();
                if (smf != nullptr) {
                    if (is_union) {
                        report_error_template_at(smf->location,
                            ErrorCode::SpecialMemberOnNonStruct,
                            { struct_name });
                    } else {
                        special_members.push_back(std::move(smf));
                    }
                    skip_newlines();
                    continue;
                }
                break;
            }

            if (at_operator_definition()) {
                SourceLocation op_loc = current_location();
                report_error_template_at(op_loc, ErrorCode::OperatorOverloadInsideStruct,
                    { std::string(lookahead(1).lexeme) });
                auto skipped = parse_operator_definition();
                (void)skipped;
                skip_newlines();
                continue;
            }

            if (looks_like_operator_definition()) {
                SourceLocation op_loc = current_location();
                std::string op_text = lookahead(1).lexeme == "operator"
                    ? std::string(lookahead(2).lexeme)
                    : std::string(lookahead(1).lexeme);
                report_error_template_at(op_loc, ErrorCode::OperatorOverloadInsideStruct,
                    { op_text });
                auto skipped = parse_operator_definition();
                (void)skipped;
                skip_newlines();
                continue;
            }

            bool type_start_token = (current_.type == TokenType::Identifier ||
                is_type_start_keyword(current_.type));

            if (type_start_token &&
                lookahead_type(1) == TokenType::Identifier &&
                lookahead_type(2) == TokenType::LeftParen) {
                Token next = lookahead(1);

                if (special_member_kind(next.lexeme).has_value()) {
                    report_error(ErrorCode::ConstructorWithReturnType,
                        "special member functions must not declare a return type");
                    advance();
                    auto smf = parse_special_member_function();
                    if (smf != nullptr) {
                        special_members.push_back(std::move(smf));
                        skip_newlines();
                        continue;
                    }
                    break;
                }

                std::size_t scan = 2;
                int paren_depth = 0;

                while (true) {
                    TokenType token = lookahead_type(scan);
                    if (token == TokenType::EndOfFile) { break; }
                    if (token == TokenType::LeftParen) {
                        paren_depth++;
                    } else if (token == TokenType::RightParen) {
                        paren_depth--;
                        if (paren_depth == 0) { break; }
                    }
                    scan++;
                }

                TokenType after_params = lookahead_type(scan + 1);
                if (after_params != TokenType::Star &&
                    after_params != TokenType::Power) {
                    report_error_template(ErrorCode::StructMethodNotAllowed,
                        { std::string(next.lexeme) });
                    int brace_depth = 0;
                    while (current_.type != TokenType::EndOfFile) {
                        if (current_.type == TokenType::LeftBrace) {
                            brace_depth++;
                        } else if (current_.type == TokenType::RightBrace) {
                            if (brace_depth == 0) { break; }
                            brace_depth--;
                        }
                        advance();
                    }
                    skip_newlines();
                    continue;
                }
            }

            Type member_type = parse_type(true);
            if (member_type.kind == TypeKind::Array &&
                member_type.pack_projection == PackProjectionKind::None &&
                member_type.array_suffix_from_type_specifier) {
                report_error(ErrorCode::ExpressionSyntaxError,
                    "array size must follow the struct member name");
                return nullptr;
            }

            std::string member_name;
            if (!check_identifier_name(member_name, "member name")) {
                break;
            }

            std::optional<size_t> array_size = std::nullopt;
            std::unique_ptr<Expression> member_size_expr;
            member_type = finish_declarator_type(std::move(member_type), true, &array_size,
                &member_size_expr);

            if (member_type.kind == TypeKind::Void ||
                (member_type.kind == TypeKind::Array &&
                    member_type.element_type && member_type.element_type->kind == TypeKind::Void)) {
                    report_error_at(member_loc, ErrorCode::ExpressionSyntaxError,
                    is_union ? "union member cannot have void type"
                             : "struct member cannot have void type");
                break;
            }

            std::optional<Type> function_pointer_type = std::nullopt;
            if (member_type.kind == TypeKind::Function) {
                function_pointer_type = member_type;
            }

            std::unique_ptr<Initializer> init = nullptr;
            if (match(TokenType::Assign)) {
                init = parse_initializer();
                if (init == nullptr) {
                    report_error(ErrorCode::ExpressionSyntaxError, "invalid initializer");
                }
                if (is_union) {
                    report_error_at(member_loc, ErrorCode::ExpressionSyntaxError,
                        "union member cannot have a default initializer");
                }
            }
            const std::string initializer_text =
                compile_time_initializer_text(init.get());

            if (!expect_stmt_end(is_union ? "union member" : "struct member")) {
                break;
            }

            members.emplace_back(member_loc, std::move(member_type), member_name,
                array_size, std::move(function_pointer_type), std::move(init));
            members.back().initializer_text = initializer_text;
            members.back().array_size_expr = std::move(member_size_expr);
        }

        if (!expect(TokenType::RightBrace, is_union
            ? "expected '}' to close union definition"
            : "expected '}' to close struct definition")) {
            return nullptr;
        }

        auto def = std::make_unique<StructDefinition>(loc, struct_name, std::move(members));
        def->is_union = is_union;
        def->annotations = std::move(annotations);
        def->no_ctor = no_ctor;
        def->no_dtor = no_dtor;
        def->no_copy = no_copy;
        def->no_move = no_move;
        def->no_copy_ctor = no_copy_ctor;
        def->no_copy_assign = no_copy_assign;
        def->no_move_ctor = no_move_ctor;
        def->no_move_assign = no_move_assign;
        def->special_members = std::move(special_members);
        return def;
    }

    bool Parser::check_identifier_name(std::string& out, const char* context) {
        if (current_.type == TokenType::Identifier) {
            out = std::string(current_.lexeme);
            advance();
            return true;
        }

        if (in_error_recovery_ || dependent_error_) {
            return false;
        }

        if (current_.is_keyword()) {
            report_error_template(ErrorCode::KeywordAsIdentifier,
                { std::string(current_.lexeme) });
            out = std::string(current_.lexeme);
            advance();
            return false;
        }

        report_error(ErrorCode::ExpressionSyntaxError,
            std::string("expected ") + context);
        return false;
    }

    std::optional<Parser::ParsedVariableDeclarator>
        Parser::finish_variable_declarator(
            SourceLocation loc, Type type, bool allow_empty_array,
            bool reject_array_of_void, bool record_function_pointer_type,
            const std::string& void_message) {
        ParsedVariableDeclarator declarator;
        declarator.type = finish_declarator_type(
            std::move(type), allow_empty_array,
            &declarator.array_size, &declarator.array_size_expr);

        if (declarator.type.kind == TypeKind::Void ||
            (reject_array_of_void &&
                declarator.type.kind == TypeKind::Array &&
                declarator.type.element_type &&
                declarator.type.element_type->kind == TypeKind::Void)) {
            report_error_at(loc, ErrorCode::ExpressionSyntaxError,
                void_message);
            return std::nullopt;
        }

        if (record_function_pointer_type &&
            declarator.type.kind == TypeKind::Function) {
            declarator.function_pointer_type = declarator.type;
        }

        return declarator;
    }

    std::unique_ptr<Initializer> Parser::parse_optional_variable_initializer(
        const std::string& error_message) {
        if (!match(TokenType::Assign)) {
            return nullptr;
        }

        auto init = parse_initializer();
        if (init == nullptr) {
            report_error(ErrorCode::ExpressionSyntaxError, error_message);
        }
        return init;
    }

    std::unique_ptr<VariableDeclaration> Parser::parse_variable_declaration() {
        SourceLocation loc = current_location();
        Type var_type = parse_type(true);
        if (var_type.kind == TypeKind::Array &&
            var_type.pack_projection == PackProjectionKind::None &&
            var_type.array_suffix_from_type_specifier) {
            report_error_at(loc, ErrorCode::ExpressionSyntaxError,
                "array size must follow the variable name");
            return nullptr;
        }

        std::string var_name;
        if (!check_identifier_name(var_name, "variable name")) {
            return nullptr;
        }

        declare_value_name(var_name);

        auto declarator = finish_variable_declarator(
            loc, std::move(var_type), true, true, true,
            "variable cannot have void type");
        if (!declarator.has_value()) {
            return nullptr;
        }

        std::unique_ptr<Initializer> init =
            parse_optional_variable_initializer("invalid initializer");

        expect_stmt_end("variable declaration");

        auto decl = std::make_unique<VariableDeclaration>(
            loc, std::move(declarator->type), var_name,
            declarator->array_size, declarator->function_pointer_type,
            std::move(init));
        decl->array_size_expr =
            std::move(declarator->array_size_expr);
        return decl;
    }

    Type Parser::parse_type(bool allow_void, bool allow_function_suffix) {
        Type base_type = parse_type_specifier(allow_void);
        if (base_type.kind == TypeKind::Void && !allow_void) {
            report_error(ErrorCode::ExpressionSyntaxError, "void type not allowed here");
        }

        while (true) {
            if (allow_function_suffix && current_.type == TokenType::LeftParen) {
                auto suffix = parse_function_type_suffix(
                    std::move(base_type));
                if (!suffix.has_value()) {
                    break;
                }
                base_type = std::move(*suffix);
            } else if (current_.type == TokenType::Star) {
                advance();
                base_type = Type::make_pointer(std::make_shared<Type>(base_type));
            } else if (current_.type == TokenType::Power) {
                advance();
                base_type = Type::make_pointer(std::make_shared<Type>(
                    Type::make_pointer(std::make_shared<Type>(base_type))));
            } else if (current_.type == TokenType::Keyword_Const) {
                advance();
                base_type.is_const = true;
            } else {
                break;
            }
        }
        return base_type;
    }

    bool Parser::try_parse_size_align_type_argument(Type& out) {
        const std::size_t start = mark();
        auto candidate = try_parse_type_candidate(true, true);
        if (!candidate.has_value() ||
            lookahead_type(candidate->end - start) !=
                TokenType::RightParen) {
            return false;
        }
        reset_to(candidate->end);
        Type parsed = finish_declarator_type(
            std::move(candidate->type), true);
        out = std::move(parsed);
        return true;
    }

    Type Parser::finish_declarator_type(Type base, bool allow_empty_array,
        std::optional<size_t>* out_array_size,
        std::unique_ptr<Expression>* out_size_expr) {
        if (current_.type == TokenType::LeftBracket) {
            std::vector<std::optional<size_t>> dimensions;
            std::vector<std::unique_ptr<Expression>> dimension_exprs;

            while (current_.type == TokenType::LeftBracket) {
                SourceLocation loc = current_.location;
                advance();
                const bool is_first_dimension = dimensions.empty();
                std::optional<size_t> size;
                std::unique_ptr<Expression> size_expr;

                if (current_.type == TokenType::IntegerLiteral &&
                    lookahead_type(1) == TokenType::RightBracket) {
                    size = try_parse_integer_literal();
                    if (!size.has_value()) {
                        report_error_at(loc, ErrorCode::ArraySizeNotConstant,
                            "array size must be a constant integer expression");
                    }
                    advance();
                } else if (current_.type == TokenType::RightBracket) {
                    if (!is_first_dimension || !allow_empty_array) {
                        report_error_at(loc, ErrorCode::ArraySizeNotConstant,
                            "array size must be specified here");
                    }
                } else {
                    auto expr = parse_compile_time_expression();

                    if (expr != nullptr) {
                        long long iv = 0;
                        double dv = 0.0;
                        bool is_flt = false;

                        if (fold_constant_expression(expr.get(), iv, dv, is_flt) && !is_flt && iv >= 0) {
                            size = static_cast<size_t>(iv);
                        } else if (is_first_dimension && out_size_expr != nullptr) {
                            *out_size_expr = std::move(expr);
                        } else {
                            report_error_at(loc, ErrorCode::ArraySizeNotConstant,
                                "array size must be a constant integer expression");
                        }
                    }
                }

                if (!expect(TokenType::RightBracket, "expected ']' after array size")) {
                    break;
                }
                dimensions.push_back(size);
                dimension_exprs.push_back(std::move(size_expr));
            }

            if (!dimensions.empty()) {
                if (out_array_size != nullptr) {
                    *out_array_size = dimensions.front();
                }

                for (std::size_t i = dimensions.size(); i > 0; --i) {
                    base = Type::make_array(std::make_shared<Type>(std::move(base)),
                        dimensions[i - 1]);
                }
            }
        }

        return base;
    }

    std::optional<Type> Parser::parse_function_type_suffix(
        Type base_type) {
        if (current_.type != TokenType::LeftParen) {
            return std::nullopt;
        }

        advance();
        std::vector<Type> params;
        std::vector<std::string> names;
        bool variadic = false;
        bool c_variadic = false;

        if (current_.type != TokenType::RightParen) {
            auto parsed = parse_parameter_list(
                nullptr, &variadic, &c_variadic);
            auto types = std::move(parsed.first);
            names = std::move(parsed.second);
            params = std::move(types);
        }

        if (!expect(TokenType::RightParen, "expected ')' after function type parameter list")) {
            return std::nullopt;
        }

        const bool function_pointer = match(TokenType::Star);
        std::shared_ptr<Type> element;
        if (variadic && !params.empty()) {
            element = std::make_shared<Type>(params.back());
            params.pop_back();
        }

        Type function = Type::make_function(
            std::make_shared<Type>(std::move(base_type)),
            std::move(params), variadic, std::move(element),
            function_pointer,
            c_variadic);
        function.parameter_names = std::move(names);
        return function;
    }

    bool Parser::is_active_type_pack(const std::string& name) const {
        for (auto it = generic_type_pack_scopes_.rbegin();
            it != generic_type_pack_scopes_.rend(); ++it) {
            if (it->count(name) != 0) {
                return true;
            }
        }

        return false;
    }

    Type Parser::parse_type_specifier(bool allow_void) {
        if (current_.type == TokenType::Keyword_Const) {
            advance();
            Type qualified = parse_type_specifier(allow_void);
            qualified.is_const = true;
            return qualified;
        }

        Type base_type = Type::make_void();
        if (const auto builtin = builtin_type_from_token(current_.type);
            builtin.has_value()) {
            if (current_.type == TokenType::Keyword_Void &&
                !allow_void) {
                report_error(ErrorCode::ExpressionSyntaxError, "void type not allowed here");
            }
            advance();
            base_type = *builtin;
        } else if (current_.type == TokenType::Identifier) {
            std::string name(current_.lexeme);
            if (looks_like_generic_instantiation(
                parsing_type_alias_target_)) {
                GenericRef ref = parse_generic_reference(name);
                base_type = make_generic_type(std::move(ref));
            } else if (lookahead_type(1) == TokenType::ColonColon) {
                std::string path = name;
                advance();

                while (current_.type == TokenType::ColonColon) {
                    advance();
                    if (current_.type != TokenType::Identifier) {
                        report_error(ErrorCode::ExpressionSyntaxError,
                            "expected identifier after '::' in type name");
                        return Type::make_void();
                    }
                    path += "::";
                    path += std::string(current_.lexeme);
                    advance();
                }
                base_type = Type::make_struct(path);
            } else {
                advance();
                base_type = Type::make_struct(name);
            }
        } else {
            report_error(ErrorCode::ExpressionSyntaxError, "expected type specifier");
            return Type::make_void();
        }

        for (;;) {
            if (current_.type == TokenType::LeftBracket) {
                SourceLocation bracket_loc = current_.location;
                advance();
                std::optional<size_t> size = std::nullopt;
                std::shared_ptr<Expression> index_expr;
                std::string index_text;

                if (current_.type != TokenType::RightBracket) {
                    if (current_.type == TokenType::IntegerLiteral &&
                        lookahead_type(1) == TokenType::RightBracket) {
                        index_text = std::string(current_.lexeme);
                        size = try_parse_integer_literal();
                        if (!size.has_value()) {
                            report_error_at(bracket_loc, ErrorCode::ArraySizeNotConstant,
                                "array size must be a constant integer expression");
                        } else {
                            advance();
                        }
                    } else {
                        auto expr = parse_compile_time_expression();
                        if (expr == nullptr) {
                            report_error_at(bracket_loc, ErrorCode::ArraySizeNotConstant,
                                "array size must be a constant integer expression");
                        } else {
                            index_text = AST::expression_text(expr.get());
                            long long int_value = 0;
                            double float_value = 0.0;
                            bool is_float = false;
                            if (fold_constant_expression(expr.get(), int_value, float_value, is_float)
                                && !is_float && int_value >= 0) {
                                size = static_cast<size_t>(int_value);
                            } else {
                                index_expr = std::shared_ptr<Expression>(expr.release());
                            }
                        }
                    }
                }

                if (!expect(TokenType::RightBracket, "expected ']' after array type")) {
                    break;
                }

                const bool projection = base_type.kind == TypeKind::Struct &&
                    base_type.generic_ref == nullptr &&
                    is_active_type_pack(base_type.struct_name) &&
                    (size.has_value() || index_expr != nullptr);
                if (projection) {
                    base_type = Type::make_pack_projection(
                        std::make_shared<Type>(std::move(base_type)),
                        PackProjectionKind::Index, size, std::move(index_expr),
                        std::move(index_text), bracket_loc);
                } else {
                    Type array = Type::make_array(
                        std::make_shared<Type>(std::move(base_type)), size);
                    array.array_suffix_from_type_specifier = true;
                    base_type = std::move(array);
                }
                continue;
            }

            if (current_.type == TokenType::Dot &&
                base_type.kind == TypeKind::Struct &&
                base_type.generic_ref == nullptr &&
                is_active_type_pack(base_type.struct_name) &&
                lookahead_type(1) == TokenType::Identifier) {
                const std::string_view property = lookahead(1).lexeme;
                if (property != "first" && property != "last") {
                    break;
                }

                SourceLocation projection_loc = current_.location;
                advance();
                advance();
                const PackProjectionKind kind = property == "first"
                    ? PackProjectionKind::First
                    : PackProjectionKind::Last;
                base_type = Type::make_pack_projection(
                    std::make_shared<Type>(std::move(base_type)), kind,
                    std::nullopt, nullptr, std::string(), projection_loc);
                continue;
            }

            break;
        }

        return base_type;
    }

    std::pair<std::vector<Type>, std::vector<std::string>> Parser::parse_parameter_list(
        std::vector<std::unique_ptr<Expression>>* defaults, bool* out_variadic,
        bool* out_c_variadic) {
        std::vector<Type> param_types;
        std::vector<std::string> param_names;
        bool variadic = false;
        bool c_variadic = false;
        SourceLocation variadic_loc;

        if (current_.type == TokenType::RightParen) {
            if (out_variadic != nullptr) { *out_variadic = false; }
            if (out_c_variadic != nullptr) { *out_c_variadic = false; }
            return { std::move(param_types), std::move(param_names) };
        }

        do {
            if (current_.type == TokenType::Ellipsis) {
                if (out_c_variadic == nullptr) {
                    report_error(ErrorCode::ExpressionSyntaxError,
                        "an unnamed '...' parameter is only allowed in an extern declaration");
                } else {
                    c_variadic = true;
                }
                advance();
                break;
            }

            SourceLocation parameter_loc = current_location();
            Type param_type = parse_type(true);

            bool parameter_is_variadic = false;
            if (current_.type == TokenType::Ellipsis) {
                parameter_is_variadic = true;
                variadic_loc = current_.location;
                advance();
            }

            std::string param_name;
            if (current_.type == TokenType::Identifier) {
                param_name = current_.lexeme;
                advance();
                declare_value_name(param_name);
            }

            if (parameter_is_variadic) {
                if (variadic) {
                    report_error(ErrorCode::VariadicParameterNotLast,
                        "a variadic parameter must be the last parameter in the parameter list");
                }
                variadic = true;
                if (param_type.kind == TypeKind::Void) {
                    report_error_at(variadic_loc, ErrorCode::VariadicElementTypeIsVoid,
                        "the element type of a variadic parameter cannot be void");
                }
            }

            const bool type_specifier_array =
                param_type.kind == TypeKind::Array &&
                param_type.array_suffix_from_type_specifier;
            const bool type_pack_projection =
                param_type.pack_projection != PackProjectionKind::None;
            if (type_specifier_array && !type_pack_projection && !param_name.empty()) {
                report_error_at(parameter_loc, ErrorCode::ExpressionSyntaxError,
                    "array parameter size must follow the parameter name");
            }

            if (current_.type == TokenType::LeftBracket) {
                if (param_name.empty()) {
                    report_error_at(current_.location, ErrorCode::ExpressionSyntaxError,
                        "array parameter size requires a parameter name");
                }

                std::vector<std::optional<size_t>> dimensions;

                while (current_.type == TokenType::LeftBracket) {
                    SourceLocation bracket_loc = current_.location;
                    advance();
                    std::optional<size_t> size;

                    if (current_.type == TokenType::IntegerLiteral) {
                        size = try_parse_integer_literal();
                        if (!size.has_value()) {
                            report_error_at(bracket_loc, ErrorCode::ArraySizeNotConstant,
                                "array size must be a constant integer expression");
                        }
                        advance();
                    } else if (current_.type != TokenType::RightBracket) {
                        report_error_at(bracket_loc, ErrorCode::ArraySizeNotConstant,
                            "array size must be a constant integer expression");
                    }

                    if (!expect(TokenType::RightBracket, "expected ']' after parameter array dimension")) {
                        break;
                    }
                    dimensions.push_back(size);
                }

                for (std::size_t i = dimensions.size(); i > 1; --i) {
                    param_type = Type::make_array(std::make_shared<Type>(std::move(param_type)),
                        dimensions[i - 1]);
                }
                param_type = Type::make_pointer(std::make_shared<Type>(std::move(param_type)));
            }

            if (param_type.kind == TypeKind::Void ||
                (param_type.kind == TypeKind::Array &&
                    param_type.element_type && param_type.element_type->kind == TypeKind::Void)) {
                report_error(ErrorCode::VoidParameter, "parameter cannot have void type");
            }

            std::unique_ptr<Expression> default_value = nullptr;
            if (current_.type == TokenType::Assign) {
                advance();
                if (parameter_is_variadic) {
                    report_error_at(variadic_loc,
                        ErrorCode::VariadicParameterDefaultArgument,
                        "a variadic parameter may not declare a default argument");
                }
                default_value = parse_expression();
                if (default_value == nullptr) {
                    report_error(ErrorCode::ExpressionSyntaxError,
                        "expected expression for default argument");
                }
                if (defaults == nullptr) {
                    report_error(ErrorCode::ExpressionSyntaxError,
                        "default arguments are not allowed in this declaration");
                } else if (param_name.empty()) {
                    report_error(ErrorCode::ExpressionSyntaxError,
                        "parameter with a default argument must have a name");
                }
            }

            param_types.push_back(std::move(param_type));
            param_names.push_back(std::move(param_name));
            if (defaults != nullptr) {
                defaults->push_back(std::move(default_value));
            }

            if (current_.type != TokenType::Comma) {
                break;
            }
            advance();
            if (variadic) {
                report_error(ErrorCode::VariadicParameterNotLast,
                    "a variadic parameter must be the last parameter in the parameter list");
            }
        } while (true);

        if (out_variadic != nullptr) { *out_variadic = variadic; }
        if (out_c_variadic != nullptr) { *out_c_variadic = c_variadic; }
        return { std::move(param_types), std::move(param_names) };
    }

    std::unique_ptr<Initializer> Parser::parse_initializer() {
        struct InitializerGuard {
            int& depth;
            explicit InitializerGuard(int& d) : depth(d) { ++depth; }

            ~InitializerGuard() { --depth; }
        } guard(initializer_depth_);

        if (initializer_depth_ > kMaxInitializerNesting) {
            report_error(ErrorCode::ExpressionSyntaxError,
                "initializer nesting is too deep (more than " +
                std::to_string(kMaxInitializerNesting) + " levels)");
            complexity_limit_hit_ = true;
            return nullptr;
        }

        if (current_.type == TokenType::LeftBrace) {
            SourceLocation loc = current_location();
            advance();
            std::vector<std::unique_ptr<Initializer>> elements;

            if (current_.type == TokenType::Newline) {
                const SourceLocation boundary_loc = current_location();
                report_error(ErrorCode::ExpressionSyntaxError,
                    "initializer boundary must not start with a newline");
                skip_newlines();
                elements.push_back(std::make_unique<ExpressionInitializer>(
                    boundary_loc, make_error_expression(boundary_loc)));
            }

            if (current_.type != TokenType::RightBrace) {
                do {
                    auto init = parse_initializer();
                    if (init == nullptr) {
                        if (!in_error_recovery_) {
                            report_error(ErrorCode::ExpressionSyntaxError,
                                "invalid initializer element");
                        }
                        const SourceLocation error_loc = current_location();
                        synchronize(RecoveryContext::Initializer);
                        init = std::make_unique<ExpressionInitializer>(
                            error_loc, make_error_expression(error_loc));
                    }
                    elements.push_back(std::move(init));
                    if (current_.type != TokenType::Comma) {
                        break;
                    }
                    advance();
                } while (true);
            }

            if (current_.type == TokenType::Newline) {
                if (!in_error_recovery_) {
                    report_error(ErrorCode::ExpressionSyntaxError,
                        "initializer boundary must not end with a newline");
                }
                skip_newlines();
            }

            if (!expect(TokenType::RightBrace, "expected '}' to close initializer")) {
                synchronize(RecoveryContext::Initializer);
            }
            return std::make_unique<ArrayInitializer>(loc, std::move(elements));
        } else {
            SourceLocation loc = current_location();
            auto expr = parse_expression();
            if (expr == nullptr) {
                if (!in_error_recovery_) {
                    report_error(ErrorCode::ExpressionSyntaxError,
                        "expected expression in initializer");
                }
                synchronize(RecoveryContext::Initializer);
                expr = make_error_expression(loc);
            }
            return std::make_unique<ExpressionInitializer>(loc, std::move(expr));
        }
    }

    bool Parser::at_struct_attribute() const {
        if (current_.type != TokenType::LeftBracket) { return false; }
        Token name = lookahead(1);
        if (name.type != TokenType::Identifier) { return false; }
        if (!struct_attribute_kind(name.lexeme).has_value()) {
            return false;
        }
        return lookahead_type(2) == TokenType::RightBracket;
    }

    bool Parser::at_declaration_start() {
        TokenType tt = current_.type;
        if (is_type_start_keyword(tt)) {
            return true;
        }

        if (tt == TokenType::Identifier) {
            static const std::unordered_set<std::string> kBuiltins = {
                "construct", "destruct", "copy", "move", "deep_copy", "shallow_copy",
            };
            const std::string name(current_.lexeme);
            if (kBuiltins.count(name) != 0) {
                return false;
            }

            const DeclaredNameKind kind = declared_name_kind(name);
            if (kind == DeclaredNameKind::Value ||
                kind == DeclaredNameKind::Ambiguous) {
                return lookahead_type(1) == TokenType::Identifier &&
                    generic_member_type_names_.count(name) != 0;
            }

            if (lookahead_type(1) == TokenType::Identifier ||
               declaration_name_after_star_suffix(1)) {
                return true;
            }

            if (lookahead_type(1) == TokenType::LeftBracket &&
                (declared_type_names_.find(name) != declared_type_names_.end() ||
                    is_active_type_pack(name))) {
                std::size_t i = 1;
                while (lookahead_type(i) == TokenType::LeftBracket) {
                    int bracket_depth = 0;
                    while (lookahead_type(i) != TokenType::EndOfFile) {
                        if (lookahead_type(i) == TokenType::LeftBracket) {
                            ++bracket_depth;
                        } else if (lookahead_type(i) == TokenType::RightBracket) {
                            --bracket_depth;
                            if (bracket_depth == 0) {
                                ++i;
                                break;
                            }
                        }
                        ++i;
                    }
                }
                if (lookahead_type(i) == TokenType::Dot &&
                    lookahead_type(i + 1) == TokenType::Identifier) {
                    i += 2;
                }
                return lookahead_type(i) == TokenType::Identifier;
            }

            if ((declared_type_names_.find(name) != declared_type_names_.end() ||
                    kind == DeclaredNameKind::Type) &&
                declaration_name_after_pointer_suffix(1)) {
                return true;
            }

            if (looks_like_generic_instantiation()) {
                std::size_t i = scan_generic_instantiation_end();
                if (i == std::string::npos) { return false; }
                TokenType after = lookahead_type(i);
                if (after == TokenType::Dot || after == TokenType::ColonColon) {
                    i += 2;
                    after = lookahead_type(i);
                }
                return after == TokenType::Identifier || after == TokenType::Star ||
                    after == TokenType::LeftBracket ||
                    declaration_name_after_pointer_suffix(i);
            }

            if (lookahead_type(1) == TokenType::ColonColon) {
                std::size_t i = 1;
                while (lookahead_type(i) == TokenType::ColonColon &&
                    lookahead_type(i + 1) == TokenType::Identifier) {
                    i += 2;
                }
                TokenType after = lookahead_type(i);
                return after == TokenType::Identifier || after == TokenType::Star ||
                    after == TokenType::LeftBracket ||
                    declaration_name_after_pointer_suffix(i);
            }
        }
        return false;
    }

    bool Parser::at_special_member_keyword() const {
        if (current_.type != TokenType::Identifier) { return false; }
        if (!special_member_kind(current_.lexeme).has_value()) {
            return false;
        }
        return lookahead_type(1) == TokenType::LeftParen;
    }

    bool Parser::declaration_name_after_pointer_suffix(std::size_t index) const {
        bool saw_pointer = false;

        while (true) {
            const TokenType type = lookahead_type(index);
            if (type == TokenType::LeftParen) {
                index = scan_parenthesized_parameter_list(index);
                if (index == std::string::npos) {
                    return false;
                }
                continue;
            }
            if (type == TokenType::Star || type == TokenType::Power) {
                saw_pointer = true;
                ++index;
                continue;
            }
            if (type == TokenType::Keyword_Const) {
                ++index;
                continue;
            }
            break;
        }
        return saw_pointer && lookahead_type(index) == TokenType::Identifier;
    }

    std::size_t Parser::scan_parenthesized_parameter_list(
        std::size_t index) const {
        if (lookahead_type(index) != TokenType::LeftParen) {
            return std::string::npos;
        }

        int depth = 0;
        while (lookahead_type(index) != TokenType::EndOfFile) {
            const TokenType token = lookahead_type(index);
            if (token == TokenType::LeftParen) {
                ++depth;
            } else if (token == TokenType::RightParen) {
                --depth;
                if (depth == 0) {
                    ++index;
                    return index;
                }
            }
            ++index;
        }
        return std::string::npos;
    }

    bool Parser::declaration_name_after_star_suffix(std::size_t index) const {
        bool saw_star = false;

        while (true) {
            const TokenType type = lookahead_type(index);
            if (type == TokenType::Star) {
                saw_star = true;
                ++index;
                continue;
            }
            if (type == TokenType::Keyword_Const) {
                ++index;
                continue;
            }
            break;
        }
        return saw_star && lookahead_type(index) == TokenType::Identifier;
    }

    std::unique_ptr<SpecialMemberFunction> Parser::parse_special_member_function() {
        SourceLocation loc = current_location();
        std::string_view lexeme = current_.lexeme;
        const auto parsed_kind = special_member_kind(lexeme);
        if (!parsed_kind.has_value()) {
            report_error(ErrorCode::ExpressionSyntaxError, "unknown special member function");
            return nullptr;
        }
        SpecialMemberFunction::Kind kind = *parsed_kind;

        advance();

        auto member = std::make_unique<SpecialMemberFunction>(loc, kind);
        if (!expect(TokenType::LeftParen, "expected '(' in special member function")) {
            return nullptr;
        }
        DeclarationScopeGuard declaration_scope(*this);

        if (kind == SpecialMemberFunction::Kind::Constructor) {
            bool variadic = false;
            auto [types, names] = parse_parameter_list(&member->parameter_defaults,
                &variadic);
            member->parameters = std::move(types);
            member->parameter_names = std::move(names);

            if (variadic) {
                report_error_template_at(loc,
                    ErrorCode::SpecialMemberVariadicNotAllowed,
                    { std::string(member->kind_name()) });
            }
        } else if (kind == SpecialMemberFunction::Kind::Destructor) {
            if (current_.type != TokenType::RightParen) {
                report_error(ErrorCode::DestructorWithParameters,
                    "destructor must not have parameters");
            }
        } else {
            Type pointer_type = parse_type(true, false);

            if (current_.type == TokenType::Star) {
                advance();
                pointer_type = Type::make_pointer(std::make_shared<Type>(std::move(pointer_type)));
            }

            member->parameter_type = std::move(pointer_type);
            if (current_.type == TokenType::Identifier) {
                member->parameter_name = std::string(current_.lexeme);
                advance();
                declare_value_name(member->parameter_name);
            }
        }

        if (!expect(TokenType::RightParen, "expected ')' in special member function")) {
            return nullptr;
        }

        ++function_body_depth_;
        member->body = parse_block();
        --function_body_depth_;
        return member;
    }

    std::unique_ptr<VariableDeclaration> Parser::parse_variable_declaration_with_type(
        Type base_type, bool allow_empty_array) {
        SourceLocation loc = current_location();
        if (base_type.kind == TypeKind::Array &&
            base_type.pack_projection == PackProjectionKind::None &&
            base_type.array_suffix_from_type_specifier) {
            report_error_at(loc, ErrorCode::ExpressionSyntaxError,
                "array size must follow the variable name");
            return nullptr;
        }
        std::string var_name;
        if (!check_identifier_name(var_name, "variable name")) {
            return nullptr;
        }

        auto declarator = finish_variable_declarator(
            loc, std::move(base_type), allow_empty_array, false, true,
            "variable cannot have void type");
        if (!declarator.has_value()) {
            return nullptr;
        }

        std::unique_ptr<Initializer> init =
            parse_optional_variable_initializer("invalid initializer");

        expect_stmt_end("variable declaration");

        auto decl = std::make_unique<VariableDeclaration>(
            loc, std::move(declarator->type), var_name,
            declarator->array_size, declarator->function_pointer_type,
            std::move(init));
        decl->array_size_expr =
            std::move(declarator->array_size_expr);
        return decl;
    }

}
