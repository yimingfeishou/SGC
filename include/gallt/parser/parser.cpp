#include "../parser/parser.hpp"
#include "ast_visitor.hpp"
#include "parser_detail.hpp"
#include "../semantic/constant_folding.hpp"
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <string>
#include <system_error>
#include <algorithm>

using namespace gallt::AST;

namespace gallt {
    using namespace parser_detail;

    namespace {

        class CandidateExpressionValidator final : public AST::AstVisitor {
        public:
            explicit CandidateExpressionValidator(
                std::function<bool(const AST::PrimaryExpression*)> predicate)
                : predicate_(std::move(predicate)) {
            }

            bool valid() const { return valid_; }

        protected:
            bool EnterPostfixExpression(
                const AST::PostfixExpression* node) override {
                if (node->op ==
                    AST::PostfixExpression::Operator::FunctionCall) {
                    if (const auto* primary =
                            dynamic_cast<const AST::PrimaryExpression*>(
                                node->base.get())) {
                        call_callees_.insert(primary);
                    }
                }
                return true;
            }

            bool EnterPrimaryExpression(
                const AST::PrimaryExpression* node) override {
                if (call_callees_.count(node) == 0 &&
                    !predicate_(node)) {
                    valid_ = false;
                }
                return true;
            }

        private:
            std::function<bool(const AST::PrimaryExpression*)> predicate_;
            std::unordered_set<const AST::PrimaryExpression*> call_callees_;
            bool valid_ = true;
        };

    }

    Parser::Parser(Lexer& lexer, DiagnosticEngine& diag,
        bool generated_emit_context)
        : lexer_(lexer), diag_(diag),
            generated_emit_context_(generated_emit_context) {
        push_declaration_scope();
        ensure_tokens(0);
        token_index_ = 0;
        current_ = tokens_[0];
    }

    void Parser::seed_generic_names(const std::unordered_set<std::string>& names) {
        seen_generic_names_.insert(names.begin(), names.end());
        for (const std::string& name : names) {
            const std::size_t separator = name.rfind("::");
            known_generic_leaf_names_.insert(separator == std::string::npos
                ? name : name.substr(separator + 2));
        }
    }

    void Parser::seed_generic_type_names(
        const std::unordered_set<std::string>& names) {
        if (generic_type_parameter_scopes_.empty()) {
            generic_type_parameter_scopes_.emplace_back();
        }
        generic_type_parameter_scopes_.back().insert(
            names.begin(), names.end());
    }

    void Parser::seed_generic_non_type_names(
        const std::unordered_set<std::string>& names) {
        if (generic_non_type_parameter_scopes_.empty()) {
            generic_non_type_parameter_scopes_.emplace_back();
        }
        generic_non_type_parameter_scopes_.back().insert(
            names.begin(), names.end());
    }

    void Parser::seed_declared_names(
        const std::unordered_set<std::string>& type_names,
        const std::unordered_set<std::string>& value_names) {
        declared_type_paths_.insert(type_names.begin(), type_names.end());
        declared_value_paths_.insert(value_names.begin(), value_names.end());
    }

    void Parser::set_guide_declaration_lookup(
        std::function<std::optional<DeclaredNames>(
            const std::string&)> lookup) {
        guide_declaration_lookup_ = std::move(lookup);
    }

    Parser::DeclaredNames Parser::declarations() const {
        DeclaredNames names;
        names.types = declared_type_paths_;
        names.values = declared_value_paths_;
        names.generics = seen_generic_names_;
        names.namespaces = declared_namespaces_;

        for (const DeclarationScope& scope : declaration_scopes_) {
            names.functions.insert(
                scope.function_names.begin(),
                scope.function_names.end());
        }

        return names;
    }

    Parser::DeclarationScopeGuard::DeclarationScopeGuard(Parser& parser)
        : parser_(parser) {
        parser_.push_declaration_scope();
    }

    Parser::DeclarationScopeGuard::~DeclarationScopeGuard() {
        parser_.pop_declaration_scope();
    }

    void Parser::push_declaration_scope() {
        declaration_scopes_.emplace_back();
    }

    void Parser::pop_declaration_scope() {
        if (declaration_scopes_.size() > 1) {
            declaration_scopes_.pop_back();
        }
    }

    std::string Parser::qualified_declaration_name(
        const std::vector<std::string>& path) const {
        std::string name;

        for (const std::string& part : path) {
            if (!name.empty()) {
                name += "::";
            }
            name += part;
        }

        return name;
    }

    Type Parser::make_generic_type(GenericRef ref) {
        Type type = Type::make_struct(ref.to_string());
        type.generic_ref = std::make_shared<GenericRef>(std::move(ref));
        return type;
    }

    Parser::DeclaredNameKind Parser::declared_name_kind(
        const std::vector<std::string>& path) const {
        if (path.empty()) {
            return DeclaredNameKind::Unknown;
        }

        auto classify_path = [&](const std::string& candidate) {
            const bool is_type =
                declared_type_paths_.count(candidate) != 0;
            const bool is_value =
                declared_value_paths_.count(candidate) != 0;

            if (is_type && is_value) {
                return DeclaredNameKind::Ambiguous;
            }
            if (is_type) {
                return DeclaredNameKind::Type;
            }
            if (is_value) {
                return DeclaredNameKind::Value;
            }
            return DeclaredNameKind::Unknown;
        };

        auto classify_names = [&](const DeclarationScope& scope,
            const std::string& name) {
            if (scope.function_names.count(name) != 0) {
                return DeclaredNameKind::Value;
            }

            const bool is_type =
                scope.type_names.count(name) != 0 ||
                scope.generic_names.count(name) != 0;
            const bool is_value =
                scope.value_names.count(name) != 0;

            if (is_type && is_value) {
                return DeclaredNameKind::Ambiguous;
            }
            if (is_type) {
                return DeclaredNameKind::Type;
            }
            if (is_value) {
                return DeclaredNameKind::Value;
            }

            auto imported = scope.imports.find(name);
            if (imported != scope.imports.end()) {
                return imported->second;
            }

            return DeclaredNameKind::Unknown;
        };

        if (path.size() == 1) {
            const std::string& name = path.front();

            for (auto scope = declaration_scopes_.rbegin();
                scope != declaration_scopes_.rend(); ++scope) {
                const DeclaredNameKind kind = classify_names(*scope, name);
                if (kind != DeclaredNameKind::Unknown) {
                    return kind;
                }
            }
            for (auto scope = generic_non_type_parameter_scopes_.rbegin();
                scope != generic_non_type_parameter_scopes_.rend(); ++scope) {
                if (scope->count(name) != 0) {
                    return DeclaredNameKind::Value;
                }
            }
            for (auto scope = generic_type_parameter_scopes_.rbegin();
                scope != generic_type_parameter_scopes_.rend(); ++scope) {
                if (scope->count(name) != 0) {
                    return DeclaredNameKind::Type;
                }
            }

            return DeclaredNameKind::Unknown;
        }

        std::vector<std::string> prefix(path.begin(), path.end() - 1);
        std::vector<std::string> candidates;
        if (auto resolved = resolve_namespace_reference(prefix)) {
            std::vector<std::string> full = { *resolved };
            full.push_back(path.back());
            candidates.push_back(qualified_declaration_name(full));
        }
        if (!namespace_path_.empty()) {
            std::vector<std::string> full = namespace_path_;
            full.insert(full.end(), path.begin(), path.end());
            candidates.push_back(qualified_declaration_name(full));
        }
        candidates.push_back(qualified_declaration_name(path));

        for (const std::string& candidate : candidates) {
            const DeclaredNameKind kind = classify_path(candidate);
            if (kind != DeclaredNameKind::Unknown) {
                return kind;
            }
        }

        return DeclaredNameKind::Unknown;
    }

    Parser::DeclaredNameKind Parser::declared_name_kind(
        std::string_view name) const {
        return declared_name_kind(
            std::vector<std::string>{ std::string(name) });
    }

    bool Parser::starts_known_type() const {
        if (is_type_start_keyword(current_.type)) {
            return true;
        }
        if (current_.type != TokenType::Identifier) {
            return false;
        }

        std::vector<std::string> path{
            std::string(current_.lexeme) };
        std::size_t index = 1;
        while (lookahead_type(index) == TokenType::ColonColon &&
            lookahead_type(index + 1) == TokenType::Identifier) {
            path.push_back(std::string(lookahead(index + 1).lexeme));
            index += 2;
        }
        return declared_name_kind(path) == DeclaredNameKind::Type;
    }

    bool Parser::type_name_can_stand(const std::string& name,
        bool allow_free_type_names) const {
        if (name.empty()) {
            return false;
        }
        if (AST::Type::is_builtin_name(name)) {
            return true;
        }

        std::vector<std::string> path;
        std::size_t start = 0;
        std::size_t separator = name.find("::");
        while (separator != std::string::npos) {
            path.push_back(name.substr(start, separator - start));
            start = separator + 2;
            separator = name.find("::", start);
        }
        path.push_back(name.substr(start));
        if (declared_name_kind(path) == DeclaredNameKind::Type) {
            return true;
        }
        return allow_free_type_names &&
            name.find("::") == std::string::npos;
    }

    bool Parser::type_candidate_can_stand(const AST::Type& type,
        bool allow_free_type_names) const {
        switch (type.kind) {
        case TypeKind::Int:
        case TypeKind::Lint:
        case TypeKind::Sint:
        case TypeKind::Uint:
        case TypeKind::Luint:
        case TypeKind::Suint:
        case TypeKind::Float:
        case TypeKind::Double:
        case TypeKind::Char:
        case TypeKind::Uchar:
        case TypeKind::Bool:
        case TypeKind::String:
        case TypeKind::Void:
        case TypeKind::Reflect:
            return true;
        case TypeKind::Pointer:
            return type.pointee_type != nullptr &&
                type_candidate_can_stand(
                    *type.pointee_type, allow_free_type_names);
        case TypeKind::Array:
            return type.element_type != nullptr &&
                type_candidate_can_stand(
                    *type.element_type, allow_free_type_names);
        case TypeKind::Struct:
        case TypeKind::Union:
            if (type.generic_ref != nullptr) {
                const auto arguments_can_stand = [&]() {
                    for (const AST::GenericArgument& argument :
                        type.generic_ref->arguments) {
                        if (argument.is_type &&
                            !type_candidate_can_stand(
                                argument.type,
                                allow_free_type_names)) {
                            return false;
                        }
                    }
                    return true;
                };
                if (!type.generic_ref->member.empty()) {
                    std::vector<std::string> generic_path =
                        type.generic_ref->namespace_path;
                    generic_path.push_back(
                        type.generic_ref->generic_name);
                    const std::string qualified_generic =
                        qualified_declaration_name(generic_path);
                    auto known_members =
                        generic_type_members_.find(qualified_generic);
                    if (known_members == generic_type_members_.end()) {
                        known_members = generic_type_members_.find(
                            type.generic_ref->generic_name);
                    }
                    const bool member_ok =
                        allow_free_type_names ||
                        (known_members != generic_type_members_.end()
                            ? known_members->second.count(
                                type.generic_ref->member) != 0
                            : known_generic_leaf_names_.count(
                                type.generic_ref->generic_name) != 0);
                    return member_ok && arguments_can_stand();
                }
                const std::string& name =
                    type.generic_ref->generic_name;
                if (known_generic_leaf_names_.count(name) != 0 ||
                    declared_name_kind(name) == DeclaredNameKind::Type ||
                    allow_free_type_names) {
                    return arguments_can_stand();
                }
                return false;
            }
            return type_name_can_stand(
                type.struct_name, allow_free_type_names);
        case TypeKind::Function:
            if (type.return_type == nullptr ||
                !type_candidate_can_stand(
                    *type.return_type, allow_free_type_names)) {
                return false;
            }
            for (const AST::Type& parameter : type.parameter_types) {
                if (parameter.kind == TypeKind::Void ||
                    parameter.is_plain_function() ||
                    !type_candidate_can_stand(
                        parameter, allow_free_type_names)) {
                    return false;
                }
            }
            return !type.is_variadic ||
                (type.variadic_element_type != nullptr &&
                    type.variadic_element_type->kind != TypeKind::Void &&
                    type_candidate_can_stand(
                        *type.variadic_element_type,
                        allow_free_type_names));
        case TypeKind::Error:
            return false;
        }
        return false;
    }

    bool Parser::expression_candidate_can_stand(
        const AST::Expression* expression) const {
        if (expression == nullptr) {
            return false;
        }
        CandidateExpressionValidator validator(
            [this](const AST::PrimaryExpression* primary) {
                if (primary == nullptr) {
                    return true;
                }
                if (primary->kind ==
                    AST::PrimaryExpression::Kind::Identifier) {
                    if (primary->is_layout_type) {
                        return true;
                    }
                    return !AST::Type::is_builtin_name(
                        primary->identifier) &&
                        declared_name_kind(primary->identifier) !=
                            DeclaredNameKind::Type;
                }
                if (primary->kind ==
                    AST::PrimaryExpression::Kind::QualifiedName) {
                    return primary->generic_ref == nullptr ||
                        !primary->generic_ref->member.empty() ||
                        (known_generic_leaf_names_.count(
                            primary->generic_ref->generic_name) == 0 &&
                            declared_name_kind(
                                primary->generic_ref->generic_name) !=
                                DeclaredNameKind::Type);
                }
                if (primary->kind ==
                    AST::PrimaryExpression::Kind::NamespaceQualified) {
                    return declared_name_kind(
                        primary->qualified_path) !=
                        DeclaredNameKind::Type;
                }
                return true;
            });
        validator.visit_expression(expression);
        return validator.valid();
    }

    std::optional<Parser::TypeCandidate> Parser::try_parse_type_candidate(
        bool allow_void, bool allow_function_suffix,
        bool allow_free_type_names) {
        const ParseCheckpoint checkpoint = save_parse_checkpoint();
        silent_diagnostics_ = true;
        silent_failure_ = false;
        speculative_parse_ = true;
        AST::Type parsed = parse_type(
            allow_void, allow_function_suffix);
        const bool parsed_ok =
            !silent_failure_ && !complexity_limit_hit_ &&
            !parsed.is_error() &&
            type_candidate_can_stand(
                parsed, allow_free_type_names);
        const std::size_t end = mark();
        restore_parse_checkpoint(checkpoint);
        if (!parsed_ok) {
            return std::nullopt;
        }
        return TypeCandidate{ std::move(parsed), end };
    }

    std::optional<Parser::ExpressionCandidate>
        Parser::try_parse_expression_candidate(bool compile_time) {
        const ParseCheckpoint checkpoint = save_parse_checkpoint();
        silent_diagnostics_ = true;
        silent_failure_ = false;
        speculative_parse_ = true;
        std::unique_ptr<AST::Expression> parsed = compile_time
            ? parse_compile_time_expression()
            : parse_expression();
        const bool parsed_ok =
            !silent_failure_ && !complexity_limit_hit_ &&
            parsed != nullptr &&
            dynamic_cast<AST::ErrorExpression*>(parsed.get()) == nullptr &&
            expression_candidate_can_stand(parsed.get());
        const std::size_t end = mark();
        restore_parse_checkpoint(checkpoint);
        if (!parsed_ok) {
            return std::nullopt;
        }
        return ExpressionCandidate{ std::move(parsed), end };
    }

    bool Parser::statement_is_single_logical_line(
        std::size_t start, std::size_t end) const {
        ensure_tokens(end + 1);
        std::size_t line_start = start;
        while (line_start > 0 &&
            tokens_[line_start - 1].type != TokenType::Newline) {
            --line_start;
        }
        for (std::size_t i = line_start; i < start; ++i) {
            if (tokens_[i].type != TokenType::LeftBrace) {
                return false;
            }
        }
        std::size_t after = end;
        if (after < tokens_.size() &&
            tokens_[after].type == TokenType::Semicolon) {
            ++after;
        }
        ensure_tokens(after);
        if (after >= tokens_.size()) {
            return true;
        }
        const TokenType trailing = tokens_[after].type;
        return trailing == TokenType::Newline ||
            trailing == TokenType::EndOfFile ||
            trailing == TokenType::RightBrace;
    }

    bool Parser::statement_candidate_is_call(
        const AST::Expression* expression) const {
        const auto* postfix =
            dynamic_cast<const AST::PostfixExpression*>(expression);
        return postfix != nullptr &&
            postfix->op ==
                AST::PostfixExpression::Operator::FunctionCall;
    }

    std::optional<Parser::StatementCandidate>
        Parser::try_parse_statement_candidate() {
        if (!is_type_start_keyword(current_.type) &&
            current_.type != TokenType::Identifier) {
            return std::nullopt;
        }

        const std::size_t start = mark();
        auto type_candidate =
            try_parse_type_candidate(true, true);
        const bool type_ok =
            type_candidate.has_value() &&
            type_candidate->type.is_plain_function() &&
            (lookahead_type(type_candidate->end - start) ==
                    TokenType::Semicolon ||
                lookahead_type(type_candidate->end - start) ==
                    TokenType::Newline ||
                lookahead_type(type_candidate->end - start) ==
                    TokenType::EndOfFile ||
                lookahead_type(type_candidate->end - start) ==
                    TokenType::RightBrace);

        auto expression_candidate =
            try_parse_expression_candidate(false);
        const bool expression_ok =
            expression_candidate.has_value() &&
            statement_candidate_is_call(
                expression_candidate->expression.get()) &&
            (lookahead_type(expression_candidate->end - start) ==
                    TokenType::Semicolon ||
                lookahead_type(expression_candidate->end - start) ==
                    TokenType::Newline ||
                lookahead_type(expression_candidate->end - start) ==
                    TokenType::EndOfFile ||
                lookahead_type(expression_candidate->end - start) ==
                    TokenType::RightBrace);
        if (!type_ok && !expression_ok) {
            return std::nullopt;
        }

        bool choose_type = type_ok && !expression_ok;
        if (type_ok && expression_ok) {
            const std::size_t end = std::max(
                type_candidate->end, expression_candidate->end);
            choose_type = statement_is_single_logical_line(start, end);
        }

        StatementCandidate result;
        result.has_type_candidate = type_ok;
        result.prefer_type = choose_type;
        if (type_ok) {
            result.type_candidate =
                std::move(type_candidate->type);
        }
        if (expression_ok) {
            result.expression =
                std::move(expression_candidate->expression);
        }
        if (choose_type) {
            reset_to(std::max(type_candidate->end,
                expression_ok ? expression_candidate->end
                              : type_candidate->end));
        } else {
            reset_to(expression_candidate->end);
        }
        return result;
    }

    void Parser::declare_type_name(std::string_view name) {
        if (speculative_parse_) {
            return;
        }
        declared_type_names_.insert(std::string(name));
        declaration_scopes_.back().type_names.insert(std::string(name));

        if (function_body_depth_ == 0 && block_depth_ == 0 &&
            generic_block_depth_ == 0) {
            std::vector<std::string> path = namespace_path_;
            path.push_back(std::string(name));
            declared_type_paths_.insert(
                qualified_declaration_name(path));
        }
    }

    void Parser::declare_value_name(std::string_view name) {
        if (speculative_parse_) {
            return;
        }
        declared_value_names_.insert(std::string(name));
        declaration_scopes_.back().value_names.insert(std::string(name));

        if (function_body_depth_ == 0 && block_depth_ == 0 &&
            generic_block_depth_ == 0) {
            std::vector<std::string> path = namespace_path_;
            path.push_back(std::string(name));
            declared_value_paths_.insert(
                qualified_declaration_name(path));
        }
    }

    void Parser::declare_value_name_in_parent(std::string_view name) {
        if (speculative_parse_) {
            return;
        }
        if (declaration_scopes_.size() < 2) {
            declare_value_name(name);
            return;
        }

        declared_value_names_.insert(std::string(name));
        declaration_scopes_[declaration_scopes_.size() - 2].
            value_names.insert(std::string(name));

        if (function_body_depth_ == 0 && block_depth_ == 0 &&
            generic_block_depth_ == 0) {
            std::vector<std::string> path = namespace_path_;
            path.push_back(std::string(name));
            declared_value_paths_.insert(
                qualified_declaration_name(path));
        }
    }

    void Parser::declare_function_name(std::string_view name) {
        if (speculative_parse_) {
            return;
        }
        declared_value_names_.insert(std::string(name));
        declaration_scopes_.back().function_names.insert(std::string(name));

        if (function_body_depth_ == 0 && block_depth_ == 0 &&
            generic_block_depth_ == 0) {
            std::vector<std::string> path = namespace_path_;
            path.push_back(std::string(name));
            declared_value_paths_.insert(
                qualified_declaration_name(path));
        }
    }

    void Parser::declare_generic_name(std::string_view name) {
        if (speculative_parse_) {
            return;
        }
        const std::string text(name);
        std::vector<std::string> path = namespace_path_;
        path.push_back(text);
        const std::string full = qualified_declaration_name(path);
        seen_generic_names_.insert(full);
        known_generic_leaf_names_.insert(text);
        declaration_scopes_.back().generic_names.insert(text);

        if (function_body_depth_ == 0 && block_depth_ == 0 &&
            generic_block_depth_ == 0) {
            declared_type_paths_.insert(full);
        }
    }

    void Parser::declare_namespace_name(std::string_view name) {
        if (speculative_parse_) {
            return;
        }
        std::vector<std::string> path = namespace_path_;
        path.push_back(std::string(name));
        const std::string full = qualified_declaration_name(path);
        declared_namespaces_.insert(full);
        declaration_scopes_.back().namespace_aliases[std::string(name)] =
            full;
    }

    std::optional<std::string> Parser::resolve_namespace_reference(
        const std::vector<std::string>& path) const {
        if (path.empty()) {
            return std::nullopt;
        }

        for (auto scope = declaration_scopes_.rbegin();
            scope != declaration_scopes_.rend(); ++scope) {
            auto alias = scope->namespace_aliases.find(path.front());
            if (alias == scope->namespace_aliases.end()) {
                continue;
            }

            std::vector<std::string> full;
            std::size_t start = 0;
            std::size_t separator = alias->second.find("::");
            while (separator != std::string::npos) {
                full.push_back(alias->second.substr(start,
                    separator - start));
                start = separator + 2;
                separator = alias->second.find("::", start);
            }
            full.push_back(alias->second.substr(start));
            full.insert(full.end(), path.begin() + 1, path.end());
            const std::string candidate =
                qualified_declaration_name(full);
            if (declared_namespaces_.count(candidate) != 0) {
                return candidate;
            }
        }

        if (!namespace_path_.empty()) {
            std::vector<std::string> full = namespace_path_;
            full.insert(full.end(), path.begin(), path.end());
            const std::string candidate =
                qualified_declaration_name(full);
            if (declared_namespaces_.count(candidate) != 0) {
                return candidate;
            }
        }

        const std::string absolute = qualified_declaration_name(path);
        if (declared_namespaces_.count(absolute) != 0) {
            return absolute;
        }

        return std::nullopt;
    }

    void Parser::import_access_namespace(
        const std::vector<std::string>& path) {
        if (path.empty()) {
            return;
        }

        DeclarationScope& scope = declaration_scopes_.back();
        auto add_import = [&](const std::string& name,
            DeclaredNameKind kind) {
            auto existing = scope.imports.find(name);
            if (existing == scope.imports.end()) {
                scope.imports[name] = kind;
            } else if (existing->second != kind) {
                existing->second = DeclaredNameKind::Ambiguous;
            }
        };

        if (auto target = resolve_namespace_reference(path)) {
            if (std::find(scope.access_namespaces.begin(),
                scope.access_namespaces.end(), *target) ==
                scope.access_namespaces.end()) {
                scope.access_namespaces.push_back(*target);
            }

            const std::string prefix = *target + "::";
            auto import_paths = [&](const std::unordered_set<std::string>& paths,
                DeclaredNameKind kind) {
                for (const std::string& candidate : paths) {
                    if (candidate.rfind(prefix, 0) != 0) {
                        continue;
                    }
                    const std::string leaf = candidate.substr(prefix.size());
                    if (leaf.find("::") != std::string::npos) {
                        continue;
                    }
                    add_import(leaf, kind);
                }
            };
            import_paths(declared_type_paths_, DeclaredNameKind::Type);
            import_paths(declared_value_paths_, DeclaredNameKind::Value);

            for (const std::string& generic : seen_generic_names_) {
                if (generic.rfind(prefix, 0) != 0) {
                    continue;
                }
                const std::string leaf = generic.substr(prefix.size());
                if (leaf.find("::") == std::string::npos) {
                    add_import(leaf, DeclaredNameKind::Type);
                }
            }
            for (const std::string& child : declared_namespaces_) {
                if (child.rfind(prefix, 0) != 0) {
                    continue;
                }
                const std::string leaf = child.substr(prefix.size());
                if (leaf.find("::") == std::string::npos) {
                    add_import(leaf, DeclaredNameKind::Unknown);
                    scope.namespace_aliases.insert({ leaf, child });
                }
            }
            return;
        }

        if (path.size() < 2) {
            return;
        }
        std::vector<std::string> namespace_path(path.begin(), path.end() - 1);
        auto target = resolve_namespace_reference(namespace_path);
        if (!target.has_value()) {
            return;
        }
        const std::string full = *target + "::" + path.back();
        if (declared_type_paths_.count(full) != 0) {
            add_import(path.back(), DeclaredNameKind::Type);
        }
        if (declared_value_paths_.count(full) != 0) {
            add_import(path.back(), DeclaredNameKind::Value);
        }
    }

    void Parser::merge_declarations(const DeclaredNames& names) {
        declared_type_paths_.insert(names.types.begin(), names.types.end());
        declared_value_paths_.insert(names.values.begin(), names.values.end());
        declared_namespaces_.insert(
            names.namespaces.begin(), names.namespaces.end());
        seen_generic_names_.insert(
            names.generics.begin(), names.generics.end());
        known_generic_leaf_names_.insert(
            names.generics.begin(), names.generics.end());

        DeclarationScope& scope = declaration_scopes_.back();
        for (const std::string& name : names.types) {
            if (name.find("::") == std::string::npos) {
                scope.type_names.insert(name);
            }
        }
        for (const std::string& name : names.values) {
            if (name.find("::") == std::string::npos) {
                scope.value_names.insert(name);
            }
        }
        for (const std::string& name : names.functions) {
            if (name.find("::") == std::string::npos) {
                scope.function_names.insert(name);
            }
        }
        for (const std::string& name : names.generics) {
            if (name.find("::") == std::string::npos) {
                scope.generic_names.insert(name);
            }
        }
        for (const std::string& name : names.namespaces) {
            if (name.find("::") == std::string::npos) {
                scope.namespace_aliases.insert({ name, name });
            }
        }

        const std::vector<std::string> accessed = scope.access_namespaces;
        for (const std::string& target : accessed) {
            std::vector<std::string> path;
            std::size_t start = 0;
            std::size_t separator = target.find("::");
            while (separator != std::string::npos) {
                path.push_back(target.substr(start, separator - start));
                start = separator + 2;
                separator = target.find("::", start);
            }
            path.push_back(target.substr(start));
            import_access_namespace(path);
        }
    }

    void Parser::apply_guide_declarations(const std::string& path) {
        if (!guide_declaration_lookup_) {
            return;
        }
        auto declarations = guide_declaration_lookup_(path);
        if (declarations.has_value()) {
            merge_declarations(*declarations);
        }
    }

    void Parser::ensure_tokens(std::size_t n) const {
        while (tokens_.size() <= n && !lexer_exhausted_) {
            Token t = lexer_.next_token();

            if (t.type == TokenType::EndOfFile) {
                lexer_exhausted_ = true;
            }

            tokens_.push_back(std::move(t));
        }
    }

    Token Parser::lookahead(std::size_t n) const {
        ensure_tokens(token_index_ + n);
        std::size_t idx = token_index_ + n;

        if (idx >= tokens_.size()) {
            idx = tokens_.empty() ? 0 : tokens_.size() - 1;
        }

        return tokens_[idx];
    }

    TokenType Parser::lookahead_type(std::size_t n) const {
        return lookahead(n).type;
    }

    void Parser::reset_to(std::size_t m) {
        token_index_ = m;
        ensure_tokens(m);

        if (token_index_ < tokens_.size()) {
            current_ = tokens_[token_index_];
        }
    }

    Parser::ParseCheckpoint Parser::save_parse_checkpoint() const {
        ParseCheckpoint checkpoint;
        checkpoint.token_index = token_index_;
        checkpoint.has_error = has_error_;
        checkpoint.in_error_recovery = in_error_recovery_;
        checkpoint.dependent_error = dependent_error_;
        checkpoint.expression_depth = expression_depth_;
        checkpoint.expression_tokens = expression_tokens_;
        checkpoint.complexity_limit_hit = complexity_limit_hit_;
        checkpoint.suppressed_error_count = suppressed_error_count_;
        checkpoint.silent_diagnostics = silent_diagnostics_;
        checkpoint.silent_failure = silent_failure_;
        checkpoint.silent_parameter_committed =
            silent_parameter_committed_;
        checkpoint.silent_declaration_error =
            silent_declaration_error_;
        checkpoint.generic_argument_depth = generic_argument_depth_;
        checkpoint.generic_argument_recovered =
            generic_argument_recovered_;
        checkpoint.recovery_attempts = recovery_attempts_;
        checkpoint.recovery_blocked = recovery_blocked_;
        checkpoint.speculative_parse = speculative_parse_;
        return checkpoint;
    }

    void Parser::restore_parse_checkpoint(
        const ParseCheckpoint& checkpoint) {
        reset_to(checkpoint.token_index);
        has_error_ = checkpoint.has_error;
        in_error_recovery_ = checkpoint.in_error_recovery;
        dependent_error_ = checkpoint.dependent_error;
        expression_depth_ = checkpoint.expression_depth;
        expression_tokens_ = checkpoint.expression_tokens;
        complexity_limit_hit_ = checkpoint.complexity_limit_hit;
        suppressed_error_count_ = checkpoint.suppressed_error_count;
        silent_diagnostics_ = checkpoint.silent_diagnostics;
        silent_failure_ = checkpoint.silent_failure;
        silent_parameter_committed_ =
            checkpoint.silent_parameter_committed;
        silent_declaration_error_ =
            checkpoint.silent_declaration_error;
        generic_argument_depth_ =
            checkpoint.generic_argument_depth;
        generic_argument_recovered_ =
            checkpoint.generic_argument_recovered;
        recovery_attempts_ = checkpoint.recovery_attempts;
        recovery_blocked_ = checkpoint.recovery_blocked;
        speculative_parse_ = checkpoint.speculative_parse;
    }

    void Parser::advance() {
        ensure_tokens(token_index_ + 1);

        if (token_index_ + 1 < tokens_.size()) {
            ++token_index_;
        }

        current_ = tokens_[token_index_];

        if (expression_depth_ > 0 && !complexity_limit_hit_) {
            ++expression_tokens_;

            if (expression_tokens_ > kMaxExpressionTokens) {
                report_error(ErrorCode::ExpressionSyntaxError,
                    "expression is too complex (more than " +
                    std::to_string(kMaxExpressionTokens) + " tokens)");
                complexity_limit_hit_ = true;
            }
        }
    }

    bool Parser::match(TokenType type) {
        if (current_.type == type) {
            advance();
            return true;
        }

        return false;
    }

    bool Parser::expect(TokenType type, const std::string& err_msg) {
        if (current_.type == type) {
            advance();
            return true;
        }

        report_error_template(ErrorCode::ExpectedToken,
            { token_type_to_string(type) });
        if (silent_diagnostics_) {
            return false;
        }
        if (try_recover_expected(type, err_msg.c_str())) {
            if (current_.type == type) { advance(); }
            return true;
        }
        return false;
    }

    bool Parser::prepare_diagnostic_report() {
        if (silent_diagnostics_) {
            silent_failure_ = true;
            if (silent_parameter_committed_) {
                silent_declaration_error_ = true;
            }
            return false;
        }

        if (complexity_limit_hit_) {
            ++suppressed_error_count_;
            return false;
        }

        if (!in_error_recovery_) { reset_recovery_node(); }
        dependent_error_ = false;
        return true;
    }

    void Parser::report_error(ErrorCode code, const std::string& msg) {
        report_error_at(current_.location, code, msg);
    }

    void Parser::report_error_at(SourceLocation loc, ErrorCode code, const std::string& msg) {
        if (!prepare_diagnostic_report()) { return; }
        diag_.report_error(loc, code, msg);
        has_error_ = true;
        in_error_recovery_ = true;
    }

    void Parser::report_error_template(ErrorCode code,
        const std::vector<std::string>& values) {
        report_error_template_at(current_.location, code, values);
    }

    void Parser::report_error_template_at(SourceLocation loc, ErrorCode code,
        const std::vector<std::string>& values) {
        if (!prepare_diagnostic_report()) { return; }
        diag_.report_error_template(loc, code, values);
        has_error_ = true;
        in_error_recovery_ = true;
    }

    void Parser::finalize_complexity_limit() {
        if (!complexity_limit_hit_) {
            return;
        }

        complexity_limit_hit_ = false;

        if (suppressed_error_count_ == 0) {
            return;
        }

        std::string summary = "expression is too complex; " +
            std::to_string(suppressed_error_count_) +
            " further diagnostic(s) inside it were suppressed to avoid cascade errors";
        suppressed_error_count_ = 0;

        diag_.report_error(current_.location, ErrorCode::ExpressionSyntaxError, summary);
        has_error_ = true;
    }

    void Parser::skip_newlines() {
        while (current_.type == TokenType::Newline) {
            advance();
        }
    }

    bool Parser::synchronize(RecoveryContext context) {
        if (silent_diagnostics_) {
            return false;
        }

        std::vector<TokenType> closers;
        bool consumed_noise = false;
        bool stopped_at_right_brace = false;

        while (current_.type != TokenType::EndOfFile) {
            const TokenType type = current_.type;

            if (closers.empty()) {
                if (context == RecoveryContext::TopLevel) {
                    if (type == TokenType::RightBrace) {
                        advance();
                        break;
                    }
                    if (type == TokenType::Newline || type == TokenType::Semicolon) {
                        advance();
                        break;
                    }
                    if (consumed_noise && recovery_starts_statement(type)) {
                        break;
                    }
                } else if (context == RecoveryContext::Block) {
                    if (type == TokenType::RightBrace) {
                        stopped_at_right_brace = true;
                        break;
                    }
                    if (type == TokenType::Newline || type == TokenType::Semicolon) {
                        advance();
                        break;
                    }
                    if (consumed_noise && recovery_starts_statement(type)) {
                        break;
                    }
                } else if (context == RecoveryContext::Initializer) {
                    if (type == TokenType::Comma || type == TokenType::RightBrace) {
                        break;
                    }
                } else if (context == RecoveryContext::Expression) {
                    if (type == TokenType::Comma ||
                        type == TokenType::Semicolon ||
                        type == TokenType::Newline ||
                        type == TokenType::RightParen ||
                        type == TokenType::RightBracket ||
                        type == TokenType::RightBrace) {
                        break;
                    }
                    if (consumed_noise && recovery_starts_statement(type)) {
                        break;
                    }
                } else if (context == RecoveryContext::GenericArguments) {
                    if (type == TokenType::Comma ||
                        type == TokenType::Greater ||
                        type == TokenType::LeftBrace ||
                        type == TokenType::Semicolon ||
                        type == TokenType::Newline) {
                        break;
                    }
                }
            }

            if (type == TokenType::LeftParen) {
                closers.push_back(TokenType::RightParen);
            } else if (type == TokenType::LeftBracket) {
                closers.push_back(TokenType::RightBracket);
            } else if (type == TokenType::LeftBrace) {
                closers.push_back(TokenType::RightBrace);
            } else if (!closers.empty() && type == closers.back()) {
                closers.pop_back();
            }

            advance();
            consumed_noise = true;
        }

        in_error_recovery_ = false;
        reset_recovery_node();
        return stopped_at_right_brace;
    }

    SourceLocation Parser::current_location() const {
        return current_.location;
    }

    std::string_view Parser::intern_recovery_lexeme(const std::string& text) {
        recovery_lexemes_.push_back(text);
        return recovery_lexemes_.back();
    }

    bool Parser::recovery_window_ok(std::size_t offset) const {
        return offset <= kRecoveryWindow;
    }

    bool Parser::recovery_is_punctuation(TokenType type) {
        const Token probe(type, SourceLocation{}, std::string_view());
        return probe.is_operator() || probe.is_delimiter();
    }

    bool Parser::recovery_starts_statement(TokenType type) {
        if (is_builtin_or_void_type_keyword(type)) {
            return true;
        }

        switch (type) {
        case TokenType::Identifier:
        case TokenType::Keyword_Const:
        case TokenType::Keyword_Typealias:
        case TokenType::Keyword_Struct:
        case TokenType::Keyword_Union:
        case TokenType::Keyword_Namespace:
        case TokenType::Keyword_Addition:
        case TokenType::Keyword_Access:
        case TokenType::Keyword_Emit:
        case TokenType::Keyword_If:
        case TokenType::Keyword_For:
        case TokenType::Keyword_While:
        case TokenType::Keyword_Switch:
        case TokenType::Keyword_Break:
        case TokenType::Keyword_Continue:
        case TokenType::Keyword_Fallthrough:
        case TokenType::Keyword_Return:
            return true;
        default:
            return false;
        }
    }

    bool Parser::recovery_starts_expression(TokenType type) {
        switch (type) {
        case TokenType::Identifier:
        case TokenType::IntegerLiteral:
        case TokenType::FloatLiteral:
        case TokenType::CharLiteral:
        case TokenType::StringLiteral:
        case TokenType::BoolLiteral:
        case TokenType::Keyword_Null:
        case TokenType::Keyword_Heap:
        case TokenType::Keyword_Cast:
        case TokenType::Keyword_Bitcopy:
        case TokenType::Keyword_Reflect:
        case TokenType::Keyword_Typealias:
        case TokenType::Keyword_Const:
        case TokenType::Keyword_Generic:
        case TokenType::LeftParen:
        case TokenType::LeftBracket:
        case TokenType::LeftBrace:
        case TokenType::Plus:
        case TokenType::Minus:
        case TokenType::Star:
        case TokenType::Tilde:
        case TokenType::LogicalNot:
        case TokenType::AddressOf:
        case TokenType::Increment:
        case TokenType::Decrement:
            return true;
        default:
            return false;
        }
    }

    bool Parser::recovery_is_noise(TokenType type) {
        return type == TokenType::Semicolon || type == TokenType::Comma;
    }

    bool Parser::recovery_continues_parsing(bool closes_block) const {
        if (!recovery_window_ok(3)) { return false; }

        bool reached_end = false;

        for (std::size_t k = 1; k <= 3; ++k) {
            const Token token = lookahead(k);
            if (token.type == TokenType::Unknown) { return false; }
            if (token.type == TokenType::EndOfFile) {
                if (!closes_block) { return false; }
                reached_end = true;
                break;
            }
            if (reached_end) { return false; }
        }

        return true;
    }

    void Parser::record_recovery(RecoveryKind kind, TokenType expected,
        TokenType found, std::string expected_text, std::string found_text,
        SourceLocation loc) {
        RecoveryRecord record;
        record.kind = kind;
        record.expected = expected;
        record.found = found;
        record.expected_text = std::move(expected_text);
        record.found_text = std::move(found_text);
        record.location = loc;
        recovery_records_.push_back(record);
    }

    bool Parser::apply_recovery_insert(TokenType type, const char* context) {
        (void)context;
        if (!recovery_is_punctuation(type)) { return false; }
        const SourceLocation loc = current_.location;
        const std::string text(token_type_to_string(type));
        const Token inserted(type, loc, intern_recovery_lexeme(text));

        tokens_.insert(tokens_.begin() + static_cast<std::ptrdiff_t>(token_index_),
            inserted);
        current_ = tokens_[token_index_];
        in_error_recovery_ = false;
        record_recovery(RecoveryKind::Insert, type, type, text, std::string(), loc);
        return true;
    }

    bool Parser::apply_recovery_delete(const char* context) {
        (void)context;
        if (token_index_ >= tokens_.size() || tokens_.size() <= 1) { return false; }
        const Token removed = tokens_[token_index_];
        if (!recovery_is_punctuation(removed.type)) { return false; }
        const std::string text(removed.lexeme);

        tokens_.erase(tokens_.begin() + static_cast<std::ptrdiff_t>(token_index_));
        reset_to(token_index_);
        in_error_recovery_ = false;
        record_recovery(RecoveryKind::Delete, TokenType::Unknown, removed.type,
            std::string(), text, removed.location);
        return true;
    }

    bool Parser::apply_recovery_skip_newline(TokenType expected,
        const char* context) {
        (void)context;
        if (current_.type != TokenType::Newline) { return false; }
        if (lookahead_type(1) != expected) { return false; }
        const SourceLocation loc = current_.location;
        advance();
        in_error_recovery_ = false;
        record_recovery(RecoveryKind::Delete, expected, TokenType::Newline,
            std::string(token_type_to_string(expected)),
            std::string(token_type_to_string(TokenType::Newline)), loc);
        return true;
    }

    bool Parser::try_recover_expected(TokenType expected, const char* context) {
        if (recovery_blocked_ || complexity_limit_hit_) { return false; }
        if (expected == TokenType::Unknown || expected == TokenType::Newline ||
            expected == TokenType::EndOfFile) {
            recovery_blocked_ = true;
            return false;
        }
        if (!recovery_window_ok(0) || !recovery_window_ok(3)) {
            recovery_blocked_ = true;
            return false;
        }

        const bool closes_block = expected == TokenType::RightBrace ||
            expected == TokenType::RightParen || expected == TokenType::RightBracket;

        if (expected == TokenType::LeftBrace &&
            apply_recovery_skip_newline(expected, context)) {
            return true;
        }

        if (recovery_attempts_ < kMaxRecoveryAttempts) {
            ++recovery_attempts_;
            const bool follower_is_safe = recovery_starts_statement(current_.type) ||
                current_.type == TokenType::Newline ||
                current_.type == TokenType::Semicolon ||
                current_.type == TokenType::RightBrace ||
                current_.type == TokenType::EndOfFile;
            const bool insert_allowed = recovery_is_punctuation(expected) &&
                ((expected == TokenType::Semicolon &&
                    recovery_starts_statement(current_.type)) ||
                    (closes_block && follower_is_safe));

            if (insert_allowed && recovery_continues_parsing(closes_block)) {
                return apply_recovery_insert(expected, context);
            }
        }

        if (recovery_attempts_ < kMaxRecoveryAttempts) {
            ++recovery_attempts_;
            const Token next = lookahead(1);
            const bool delete_allowed = recovery_is_punctuation(current_.type) &&
                (next.type == expected || recovery_is_noise(current_.type));

            if (delete_allowed && recovery_continues_parsing(closes_block) &&
                apply_recovery_delete(context)) {
                return true;
            }
        }

        recovery_blocked_ = true;
        return false;
    }

    bool Parser::try_recover_statement_end(const char* context) {
        if (recovery_blocked_ || complexity_limit_hit_) { return false; }
        if (recovery_attempts_ >= kMaxRecoveryAttempts) {
            recovery_blocked_ = true;
            return false;
        }
        if (!recovery_window_ok(0) || !recovery_window_ok(3)) {
            recovery_blocked_ = true;
            return false;
        }
        if (current_.type == TokenType::RightParen ||
            current_.type == TokenType::RightBracket) {
            ++recovery_attempts_;
            return apply_recovery_delete(context);
        }
        if (!recovery_starts_statement(current_.type)) {
            recovery_blocked_ = true;
            return false;
        }

        ++recovery_attempts_;

        if (!recovery_continues_parsing(false)) {
            recovery_blocked_ = true;
            return false;
        }

        return apply_recovery_insert(TokenType::Semicolon, context);
    }

    bool Parser::try_recover_primary_expression(const char* context) {
        if (recovery_blocked_ || complexity_limit_hit_) { return false; }
        if (current_.type == TokenType::Unknown ||
            current_.type == TokenType::EndOfFile ||
            current_.type == TokenType::Newline) {
            return false;
        }
        if (recovery_starts_expression(current_.type)) { return false; }
        if (!recovery_starts_expression(lookahead(1).type)) { return false; }
        if (!recovery_is_punctuation(current_.type)) { return false; }
        if (!recovery_window_ok(0) || !recovery_window_ok(3)) {
            recovery_blocked_ = true;
            return false;
        }
        if (recovery_attempts_ >= kMaxRecoveryAttempts) {
            recovery_blocked_ = true;
            return false;
        }
        ++recovery_attempts_;

        if (!recovery_continues_parsing(false)) {
            recovery_blocked_ = true;
            return false;
        }

        report_error(ErrorCode::ExpressionSyntaxError, context);
        return apply_recovery_delete(context);
    }

    void Parser::reset_recovery_node() {
        recovery_attempts_ = 0;
        recovery_blocked_ = false;
    }

    bool Parser::ensure_progress(std::size_t start) {
        if (mark() != start) { return true; }
        if (current_.type == TokenType::EndOfFile) { return false; }
        advance();
        return true;
    }

    void Parser::recover_missing_block() {
        int depth = 0;

        while (current_.type != TokenType::EndOfFile) {
            if (current_.type == TokenType::LeftBrace) {
                ++depth;
            } else if (current_.type == TokenType::RightBrace) {
                if (depth == 0) {
                    advance();
                    break;
                }
                --depth;
            }
            advance();
        }

        in_error_recovery_ = false;
        reset_recovery_node();
    }

    bool Parser::recover_generic_argument_list() {
        int angle_depth = 1;
        int paren_depth = 0;
        int bracket_depth = 0;
        int brace_depth = 0;

        while (current_.type != TokenType::EndOfFile) {
            if (paren_depth == 0 && bracket_depth == 0 && brace_depth == 0) {
                if (current_.type == TokenType::Less) {
                    ++angle_depth;
                } else if (current_.type == TokenType::Greater) {
                    --angle_depth;
                    advance();
                    if (angle_depth == 0) { return true; }
                    continue;
                }
            }

            if (current_.type == TokenType::LeftParen) {
                ++paren_depth;
            } else if (current_.type == TokenType::RightParen &&
                paren_depth > 0) {
                --paren_depth;
            } else if (current_.type == TokenType::LeftBracket) {
                ++bracket_depth;
            } else if (current_.type == TokenType::RightBracket &&
                bracket_depth > 0) {
                --bracket_depth;
            } else if (current_.type == TokenType::LeftBrace) {
                ++brace_depth;
            } else if (current_.type == TokenType::RightBrace &&
                brace_depth > 0) {
                --brace_depth;
            }

            advance();
        }

        in_error_recovery_ = false;
        reset_recovery_node();
        return false;
    }

    std::unique_ptr<ErrorStatement> Parser::make_error_statement(
        SourceLocation loc) {
        return std::make_unique<ErrorStatement>(loc);
    }

    std::unique_ptr<ErrorExpression> Parser::make_error_expression(
        SourceLocation loc) {
        dependent_error_ = true;
        return std::make_unique<ErrorExpression>(loc);
    }

    std::unique_ptr<Program> Parser::parse() {
        SourceLocation start_loc = current_location();
        std::vector<std::unique_ptr<TopLevel>> top_levels;

        while (current_.type != TokenType::EndOfFile) {
            skip_newlines();

            if (current_.type == TokenType::EndOfFile) {
                break;
            }

            if (current_.type == TokenType::RightBrace) {
                report_error(ErrorCode::ExpressionSyntaxError,
                    "unexpected '}' at top level");
                in_error_recovery_ = false;
                advance();
                continue;
            }

            if (in_error_recovery_) {
                synchronize(RecoveryContext::TopLevel);
                continue;
            }

            const std::size_t start = mark();
            const SourceLocation start_loc = current_location();
            auto tl = parse_top_level();

            if (tl != nullptr) {
                top_levels.push_back(std::move(tl));
            } else {
                if (!in_error_recovery_) {
                    report_error(ErrorCode::ExpressionSyntaxError, "failed to parse top-level declaration");
                }
                synchronize(RecoveryContext::TopLevel);
                ensure_progress(start);
                top_levels.push_back(make_error_statement(start_loc));
            }
        }

        return std::make_unique<Program>(start_loc, std::move(top_levels));
    }

    std::unique_ptr<TopLevel> Parser::parse_top_level() {
        finalize_complexity_limit();

        switch (current_.type) {
        case TokenType::Keyword_Guide:
            return parse_guide_statement();
        case TokenType::Keyword_Clib:
            return parse_clib_statement();
        case TokenType::Keyword_Extern:
            return parse_extern_declaration();
        case TokenType::Keyword_Generic:
            return parse_generic_definition();
        case TokenType::Keyword_Namespace:
            return parse_namespace_definition();
        case TokenType::Keyword_Access:
            if (lookahead_type(1) == TokenType::Keyword_Namespace) {
                return parse_access_namespace();
            }
            return parse_access_generic_top_level();
        case TokenType::Keyword_Addition:
            return parse_addition_namespace();
        case TokenType::At:
            return parse_condition_statement();
        case TokenType::Keyword_Emit: {
            if (generated_emit_context_) {
                auto statement = parse_emit_statement(true);
                auto wrapper = std::make_unique<TopLevelStatement>(
                    statement != nullptr ? statement->location : current_location(),
                    std::move(statement));
                return wrapper;
            }
            report_error_template(ErrorCode::EmitOutsideGenericBlock, {});
            while (current_.type != TokenType::Newline &&
                current_.type != TokenType::Semicolon &&
                current_.type != TokenType::EndOfFile) {
                advance();
            }
            advance();
            return nullptr;
        }
        case TokenType::Keyword_Export:
            return parse_export_definition();
        case TokenType::Keyword_Typealias:
            return parse_type_alias_declaration();
        case TokenType::Keyword_Struct:
        case TokenType::Keyword_Union:
            return parse_struct_definition();
        case TokenType::Keyword_Else:
            report_error(ErrorCode::ElseWithoutIf, "else statement without matching if");
            advance();
            return nullptr;
        case TokenType::Keyword_Return:
            report_error_template(ErrorCode::ReturnOutsideFunction, {});
            while (current_.type != TokenType::Newline &&
                current_.type != TokenType::Semicolon &&
                current_.type != TokenType::EndOfFile) {
                advance();
            }
            advance();
            return nullptr;
        case TokenType::Keyword_If:
        case TokenType::Keyword_For:
        case TokenType::Keyword_While:
        case TokenType::Keyword_Switch:
        case TokenType::Keyword_Case:
        case TokenType::Keyword_Break:
        case TokenType::Keyword_Continue:
        case TokenType::Keyword_Fallthrough: {
            report_error_template(ErrorCode::StatementInGlobalScope, {});
            while (current_.type != TokenType::Newline &&
                current_.type != TokenType::EndOfFile) {
                advance();
            }
            skip_newlines();
            return nullptr;
        }
        default: {
            TokenType tt = current_.type;
            if (tt == TokenType::Keyword_Const) {
                if (at_const_else_clause()) {
                    report_error(ErrorCode::ElseWithoutIf,
                        "const else statement without matching const if");
                    advance();
                    advance();
                    return nullptr;
                }

                if (at_const_if_statement()) {
                    auto statement = parse_if_statement(true);
                    (void)statement;
                    return nullptr;
                }

                if (at_const_for_statement()) {
                    auto statement = parse_for_statement(true);
                    (void)statement;
                    return nullptr;
                }

                if (at_const_break_statement()) {
                    report_error_template(ErrorCode::StatementInGlobalScope, {});
                    auto statement = parse_break_statement(true);
                    (void)statement;
                    return nullptr;
                }

                if (at_const_continue_statement()) {
                    report_error_template(ErrorCode::StatementInGlobalScope, {});
                    auto statement = parse_continue_statement(true);
                    (void)statement;
                    return nullptr;
                }
            }

            if (at_struct_attribute()) {
                return parse_struct_definition();
            }

            if (at_type_alias_declaration()) {
                return parse_type_alias_declaration();
            }

            const SourceLocation statement_loc = current_location();
            if (auto candidate = try_parse_statement_candidate();
                candidate.has_value()) {
                if (candidate->has_type_candidate &&
                    candidate->prefer_type) {
                    expect_stmt_end("function type statement");
                    auto statement = std::make_unique<
                        ExpressionStatement>(statement_loc, nullptr);
                    statement->type_candidate =
                        std::move(candidate->type_candidate);
                    statement->has_type_candidate = true;
                    statement->prefer_type = true;
                    return std::make_unique<TopLevelStatement>(
                        statement_loc, std::move(statement));
                }
                report_error_template_at(statement_loc,
                    ErrorCode::StatementInGlobalScope, {});
                expect_stmt_end("top-level function call");
                return nullptr;
            }

            if (is_type_start_keyword(tt) || tt == TokenType::Identifier) {
                if (looks_like_operator_definition()) {
                    return parse_operator_definition();
                }
                if (tt == TokenType::Identifier && looks_like_generic_instantiation()) {
                    const std::size_t start = mark();
                    SourceLocation ref_loc = current_location();
                    GenericRef ref = parse_generic_reference(current_.lexeme);
                    bool declaration_follows = (current_.type == TokenType::Identifier ||
                        current_.type == TokenType::Star || current_.type == TokenType::LeftBracket);
                    if (!declaration_follows) {
                        expect_stmt_end("generic instantiation");
                        return std::make_unique<InstantiationStatement>(ref_loc, std::move(ref));
                    }
                    if (current_.type == TokenType::Identifier &&
                        lookahead_type(1) == TokenType::LeftParen) {
                        reset_to(start);
                        return parse_function_definition();
                    }
                    return parse_variable_declaration_with_type(
                        make_generic_type(std::move(ref)));
                }
                if (tt == TokenType::Identifier) {
                    if (!at_declaration_start()) {
                        report_error_template(ErrorCode::StatementInGlobalScope, {});
                        while (current_.type != TokenType::Newline &&
                            current_.type != TokenType::Semicolon &&
                            current_.type != TokenType::EndOfFile) {
                            advance();
                        }
                        skip_newlines();
                        return nullptr;
                    }
                }
                return parse_function_definition();
            }
            switch (tt) {
            case TokenType::IntegerLiteral:
            case TokenType::FloatLiteral:
            case TokenType::CharLiteral:
            case TokenType::StringLiteral:
            case TokenType::BoolLiteral:
            case TokenType::LeftParen:
            case TokenType::LogicalNot:
            case TokenType::Keyword_Null:
            case TokenType::Keyword_Heap:
                report_error_template(ErrorCode::StatementInGlobalScope, {});
                while (current_.type != TokenType::Newline &&
                    current_.type != TokenType::EndOfFile) {
                    advance();
                }
                skip_newlines();
                return nullptr;
            default:
                break;
            }
            report_error(ErrorCode::ExpressionSyntaxError, "unexpected token at top level");
            return nullptr;
        }
        }
    }

    std::unique_ptr<GuideStatement> Parser::parse_guide_statement() {
        SourceLocation loc = current_location();
        expect(TokenType::Keyword_Guide, "expected 'guide'");
        if (current_.type != TokenType::StringLiteral) {
            report_error(ErrorCode::ExpressionSyntaxError, "expected string literal after 'guide'");
            return nullptr;
        }
        if (!is_quoted_string_lexeme(current_.lexeme)) {
            advance();
            return nullptr;
        }
        std::string path = unquote_string(current_.lexeme);
        advance();
        expect_stmt_end("guide statement");
        apply_guide_declarations(path);
        return std::make_unique<GuideStatement>(loc, path);
    }

    std::unique_ptr<ClibStatement> Parser::parse_clib_statement() {
        SourceLocation loc = current_location();
        expect(TokenType::Keyword_Clib, "expected 'clib'");
        if (!expect(TokenType::LeftParen, "expected '(' after 'clib'")) {
            return nullptr;
        }
        if (current_.type != TokenType::StringLiteral) {
            report_error(ErrorCode::ExpressionSyntaxError, "expected string literal inside clib()");
            return nullptr;
        }
        std::string lib = unquote_string(current_.lexeme);
        advance();
        if (!expect(TokenType::RightParen, "expected ')' after clib string literal")) {
            return nullptr;
        }
        expect_stmt_end("clib statement");
        return std::make_unique<ClibStatement>(loc, lib);
    }

    std::unique_ptr<ExternDeclaration> Parser::parse_extern_declaration() {
        SourceLocation loc = current_location();
        expect(TokenType::Keyword_Extern, "expected 'extern'");

        Type ret_type = parse_type(true);

        if (current_.type != TokenType::Identifier) {
            report_error(ErrorCode::ExpressionSyntaxError,
                "expected function name after return type in extern declaration");
            return nullptr;
        }

        std::string func_name(current_.lexeme);
        advance();
        declare_function_name(func_name);

        if (current_.type != TokenType::Identifier ||
            current_.lexeme != "from") {
            report_error_template(ErrorCode::ExpectedToken, { "from" });
            return nullptr;
        }
        advance();

        if (current_.type != TokenType::Identifier) {
            report_error(ErrorCode::ExpressionSyntaxError,
                "expected library name after 'from'");
            return nullptr;
        }

        std::string lib_name(current_.lexeme);
        advance();

        if (!expect(TokenType::LeftParen, "expected '(' for parameter list")) {
            return nullptr;
        }
        DeclarationScopeGuard declaration_scope(*this);

        bool c_variadic = false;
        bool variadic = false;
        auto [param_types, param_names] = parse_parameter_list(nullptr, &variadic,
            &c_variadic);

        if (variadic) {
            report_error(ErrorCode::ExpressionSyntaxError,
                "an extern declaration may only use an unnamed '...' for variadic parameters");
        }

        if (!expect(TokenType::RightParen, "expected ')' after parameter list")) {
            return nullptr;
        }

        expect_stmt_end("extern declaration");
        auto decl = std::make_unique<ExternDeclaration>(
            loc, std::move(ret_type), func_name, lib_name,
            std::move(param_types), std::move(param_names));
        decl->c_symbol_name = func_name;
        decl->c_variadic = c_variadic;
        return decl;
    }

    const char* Parser::export_kind_for_token(TokenType type) const {
        switch (type) {
        case TokenType::Keyword_Struct: return "struct definition";
        case TokenType::Keyword_Union: return "union definition";
        case TokenType::Keyword_Namespace: return "namespace definition";
        case TokenType::Keyword_Addition: return "addition namespace statement";
        case TokenType::Keyword_Access: return "access namespace statement";
        case TokenType::Keyword_Generic: return "generic definition";
        case TokenType::Keyword_Extern: return "extern declaration";
        case TokenType::Keyword_Guide: return "guide import";
        case TokenType::Keyword_Clib: return "clib import";
        case TokenType::Keyword_Emit: return "emit statement";
        case TokenType::At: return "conditional directive";
        case TokenType::Keyword_Return:
        case TokenType::Keyword_If:
        case TokenType::Keyword_For:
        case TokenType::Keyword_While:
        case TokenType::Keyword_Break:
            return "statement";
        default:
            return "statement";
        }
    }

    std::unique_ptr<TopLevel> Parser::parse_export_member(const char* context) {
        report_error_template(ErrorCode::ExportNotAllowedInContext,
            { std::string(context) });
        advance();

        if (current_.type == TokenType::Keyword_Export) {
            advance();
        }

        return parse_top_level();
    }

    std::unique_ptr<TopLevel> Parser::parse_export_definition() {
        SourceLocation export_loc = current_location();
        advance();

        if (current_.type == TokenType::Keyword_Export) {
            report_error_template_at(export_loc, ErrorCode::ExportNotAllowedInContext,
                { std::string("another export declaration") });
            advance();
        }

        const TokenType kind_token = current_.type;

        switch (kind_token) {
        case TokenType::Keyword_Struct:
        case TokenType::Keyword_Union:
        case TokenType::Keyword_Namespace:
        case TokenType::Keyword_Addition:
        case TokenType::Keyword_Access:
        case TokenType::Keyword_Generic:
        case TokenType::Keyword_Extern:
        case TokenType::Keyword_Guide:
        case TokenType::Keyword_Clib:
        case TokenType::Keyword_Emit:
        case TokenType::At:
            report_error_template_at(export_loc, ErrorCode::ExportRequiresFunctionDefinition,
                { std::string(export_kind_for_token(kind_token)) });
            return parse_top_level();
        default:
            break;
        }

        if (is_type_start_keyword(kind_token) || kind_token == TokenType::Identifier) {
            return parse_function_definition(true, export_loc);
        }

        report_error_template_at(export_loc, ErrorCode::ExportRequiresFunctionDefinition,
            { std::string(export_kind_for_token(kind_token)) });

        while (current_.type != TokenType::Newline &&
            current_.type != TokenType::Semicolon &&
            current_.type != TokenType::EndOfFile) {
            advance();
        }
        return nullptr;
    }

    std::vector<std::unique_ptr<TopLevel>> Parser::parse_namespace_members() {
        std::vector<std::unique_ptr<TopLevel>> members;
        skip_newlines();

        while (current_.type != TokenType::RightBrace &&
            current_.type != TokenType::EndOfFile) {
            skip_newlines();
            if (current_.type == TokenType::RightBrace) { break; }

            if (in_error_recovery_) {
                synchronize(RecoveryContext::TopLevel);
                continue;
            }

            const std::size_t start = mark();
            const SourceLocation start_loc = current_location();
            std::unique_ptr<TopLevel> member;

            switch (current_.type) {
            case TokenType::Keyword_Export:
                member = parse_export_member("a namespace definition");
                break;
            case TokenType::Keyword_Namespace:
                member = parse_namespace_definition();
                break;
            case TokenType::Keyword_Access:
                if (lookahead_type(1) == TokenType::Keyword_Namespace) {
                    member = parse_access_namespace();
                } else {
                    member = parse_access_generic_top_level();
                }
                break;
            case TokenType::Keyword_Addition:
                member = parse_addition_namespace();
                break;
            case TokenType::Keyword_Struct:
            case TokenType::Keyword_Union:
                member = parse_struct_definition();
                break;
            case TokenType::Keyword_Generic:
                member = parse_generic_definition();
                break;
            case TokenType::Keyword_Extern:
                member = parse_extern_declaration();
                break;
            case TokenType::At:
                member = parse_condition_statement();
                break;
            case TokenType::Keyword_Emit:
                report_error_template(ErrorCode::EmitOutsideGenericBlock, {});
                advance();
                while (current_.type != TokenType::Newline &&
                    current_.type != TokenType::Semicolon &&
                    current_.type != TokenType::RightBrace &&
                    current_.type != TokenType::EndOfFile) {
                    advance();
                }
                continue;
            case TokenType::Keyword_Guide:
            case TokenType::Keyword_Clib:
                report_error(ErrorCode::ExpressionSyntaxError,
                    "guide/clib statements are not allowed inside a namespace");
                advance();
                continue;
            default:
                break;
            }

            if (member == nullptr && !in_error_recovery_) {
                if (at_struct_attribute()) {
                    member = parse_struct_definition();
                } else if (at_type_alias_declaration()) {
                    member = parse_type_alias_declaration();
                } else if ((current_.type == TokenType::Identifier ||
                    is_type_start_keyword(current_.type)) &&
                    looks_like_operator_definition()) {
                    member = parse_operator_definition();
                } else if (current_.type == TokenType::Identifier &&
                    looks_like_generic_instantiation() && !at_declaration_start()) {
                    SourceLocation iloc = current_location();
                    GenericRef ref = parse_generic_reference(current_.lexeme);
                    bool ends_statement = (current_.type == TokenType::Semicolon ||
                        current_.type == TokenType::Newline ||
                        current_.type == TokenType::EndOfFile ||
                        current_.type == TokenType::RightBrace);
                    if (ends_statement) {
                        expect_stmt_end("generic instantiation");
                        member = std::make_unique<InstantiationStatement>(iloc,
                            std::move(ref));
                    } else {
                        member = parse_variable_declaration_with_type(
                            make_generic_type(std::move(ref)));
                    }
                } else if (at_declaration_start() ||
                    is_type_start_keyword(current_.type)) {
                    member = parse_function_definition();
                }
            }

            if (member != nullptr) {
                members.push_back(std::move(member));
                continue;
            }

            if (!in_error_recovery_) {
                report_error_template(ErrorCode::StatementInGlobalScope, {});
                auto discard = parse_statement();
                (void)discard;
            }

            synchronize(RecoveryContext::TopLevel);
            ensure_progress(start);
            members.push_back(make_error_statement(start_loc));
        }

        return members;
    }

    std::unique_ptr<NamespaceDefinition> Parser::parse_namespace_definition() {
        SourceLocation loc = current_location();
        expect(TokenType::Keyword_Namespace, "expected 'namespace'");
        std::string name;

        if (!check_identifier_name(name, "namespace name")) {
            return nullptr;
        }
        declare_namespace_name(name);

        if (!expect(TokenType::LeftBrace, "expected '{' after namespace name")) {
            recover_missing_block();
            auto def = std::make_unique<NamespaceDefinition>(loc, name);
            def->members.push_back(make_error_statement(loc));
            return def;
        }

        auto def = std::make_unique<NamespaceDefinition>(loc, name);
        DeclarationScopeGuard declaration_scope(*this);
        namespace_path_.push_back(name);
        def->members = parse_namespace_members();
        namespace_path_.pop_back();

        if (!expect(TokenType::RightBrace, "expected '}' to close namespace definition")) {
            return nullptr;
        }

        expect_stmt_end("namespace definition");
        return def;
    }

    std::optional<std::vector<std::string>>
        Parser::parse_qualified_identifier_path(const char* first_context) {
        std::vector<std::string> path;
        std::string first;
        if (!check_identifier_name(first, first_context)) {
            return std::nullopt;
        }
        path.push_back(std::move(first));

        while (current_.type == TokenType::ColonColon) {
            advance();
            std::string part;
            if (!check_identifier_name(part, "identifier after '::'")) {
                return std::nullopt;
            }
            path.push_back(std::move(part));
        }

        return path;
    }

    std::unique_ptr<AccessNamespaceStatement> Parser::parse_access_namespace() {
        SourceLocation loc = current_location();
        expect(TokenType::Keyword_Access, "expected 'access'");
        expect(TokenType::Keyword_Namespace, "expected 'namespace' after 'access'");
        auto path = parse_qualified_identifier_path(
            "namespace name after 'access namespace'");
        if (!path.has_value()) {
            return nullptr;
        }

        expect_stmt_end("access namespace statement");
        import_access_namespace(*path);
        return std::make_unique<AccessNamespaceStatement>(
            loc, std::move(*path));
    }

    bool Parser::parse_access_generic_reference(GenericRef& ref,
        SourceLocation& location) {
        location = current_location();
        advance();

        if (current_.type != TokenType::Identifier ||
            !looks_like_generic_instantiation()) {
            report_error_template(ErrorCode::ExpectedToken,
                { "generic instantiation" });
            return false;
        }

        ref = parse_generic_reference(current_.lexeme);
        ref.member_scope_access = true;
        return true;
    }

    std::unique_ptr<TopLevel> Parser::parse_access_generic_top_level() {
        SourceLocation loc;
        GenericRef ref;
        if (!parse_access_generic_reference(ref, loc)) {
            return nullptr;
        }

        if (!ref.member.empty() && current_.type == TokenType::Identifier) {
            return parse_variable_declaration_with_type(
                make_generic_type(std::move(ref)));
        }

        expect_stmt_end("generic instantiation");
        return std::make_unique<InstantiationStatement>(loc, std::move(ref));
    }

    std::unique_ptr<Expression> Parser::parse_access_generic_expression(
        GenericRef ref, SourceLocation location) {
        std::unique_ptr<Expression> expression = std::make_unique<PrimaryExpression>(
            location, std::move(ref));
        expression = parse_postfix_operator(std::move(expression));
        if (expression == nullptr) {
            return nullptr;
        }
        return parse_assignment_expression_tail(std::move(expression));
    }

    std::unique_ptr<Statement> Parser::parse_access_generic_statement() {
        SourceLocation loc;
        GenericRef ref;
        if (!parse_access_generic_reference(ref, loc)) {
            return nullptr;
        }

        if (!ref.member.empty() && current_.type == TokenType::Identifier) {
            return parse_variable_declaration_with_type(
                make_generic_type(std::move(ref)));
        }

        if (ref.member.empty() || is_stmt_end()) {
            expect_stmt_end("generic instantiation");
            return std::make_unique<InstantiationStatement>(loc, std::move(ref));
        }

        auto expression = parse_access_generic_expression(std::move(ref), loc);
        if (expression == nullptr) {
            return nullptr;
        }

        expect_stmt_end("generic access expression");
        return std::make_unique<ExpressionStatement>(loc, std::move(expression));
    }

    std::unique_ptr<AdditionNamespaceStatement> Parser::parse_addition_namespace() {
        SourceLocation loc = current_location();
        expect(TokenType::Keyword_Addition, "expected 'addition'");
        expect(TokenType::Keyword_Namespace, "expected 'namespace' after 'addition'");
        auto path = parse_qualified_identifier_path(
            "namespace name after 'addition namespace'");
        if (!path.has_value()) {
            return nullptr;
        }

        if (!expect(TokenType::LeftBrace, "expected '{' after namespace name")) {
            recover_missing_block();
            auto def = std::make_unique<AdditionNamespaceStatement>(
                loc, std::move(*path));
            def->members.push_back(make_error_statement(loc));
            return def;
        }

        auto def = std::make_unique<AdditionNamespaceStatement>(
            loc, std::move(*path));
        DeclarationScopeGuard declaration_scope(*this);
        for (const std::string& part : def->path) {
            namespace_path_.push_back(part);
        }
        def->members = parse_namespace_members();
        namespace_path_.resize(namespace_path_.size() - def->path.size());

        if (!expect(TokenType::RightBrace, "expected '}' to close addition namespace")) {
            return nullptr;
        }

        expect_stmt_end("addition namespace statement");
        return def;
    }

    std::unique_ptr<Statement> Parser::parse_statement() {
        finalize_complexity_limit();
        skip_newlines();
        dependent_error_ = false;
        const SourceLocation statement_loc = current_location();

        if (in_error_recovery_) {
            if (synchronize(RecoveryContext::Block)) { return nullptr; }
        }

        switch (current_.type) {
        case TokenType::Keyword_Typealias:
            return parse_type_alias_declaration();
        case TokenType::Keyword_If:
            return parse_if_statement();
        case TokenType::Keyword_For:
            return parse_for_statement();
        case TokenType::Keyword_While:
            return parse_while_statement();
        case TokenType::Keyword_Switch:
            return parse_switch_statement();
        case TokenType::Keyword_Break:
            return parse_break_statement();
        case TokenType::Keyword_Continue:
            return parse_continue_statement();
        case TokenType::Keyword_Fallthrough:
            return parse_fallthrough_statement();
        case TokenType::Keyword_Case:
            report_error_template(ErrorCode::ExpressionSyntaxError,
                { std::string("case") });
            {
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

                if (current_.type != TokenType::RightBrace) {
                    advance();
                }
            }
            return nullptr;
        case TokenType::Keyword_Return:
            return parse_return_statement();
        case TokenType::LeftBrace:
            return parse_block();
        case TokenType::Semicolon:
            return parse_empty_statement();
        case TokenType::Keyword_Struct:
        case TokenType::Keyword_Union:
            return parse_struct_definition();
        case TokenType::Keyword_Else:
            report_error(ErrorCode::ElseWithoutIf, "else statement without matching if");
            advance();
            return nullptr;
        default: {
            TokenType tt = current_.type;
            if (tt == TokenType::At) {
                return parse_condition_node(false);
            }

            if (tt == TokenType::Keyword_Export) {
                report_error_template(ErrorCode::ExportNotAllowedInContext,
                    { std::string("a local scope") });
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

                return nullptr;
            }

            if (tt == TokenType::Keyword_Const) {
                if (at_const_else_clause()) {
                    report_error(ErrorCode::ElseWithoutIf,
                        "const else statement without matching const if");
                    advance();
                    advance();
                    return nullptr;
                }

                if (at_const_if_statement()) {
                    return parse_if_statement(true);
                }

                if (at_const_for_statement()) {
                    return parse_for_statement(true);
                }

                if (at_const_break_statement()) {
                    return parse_break_statement(true);
                }

                if (at_const_continue_statement()) {
                    return parse_continue_statement(true);
                }
            }

            if (at_struct_attribute()) {
                return parse_struct_definition();
            }

            if (at_type_alias_declaration()) {
                return parse_type_alias_declaration();
            }

            if ((tt == TokenType::Identifier && at_operator_definition()) ||
                (is_type_start_keyword(tt) && lookahead(1).lexeme == "operator" &&
                    lookahead_type(1) == TokenType::Identifier)) {
                report_error_template(ErrorCode::OperatorOverloadInsideStruct,
                    { std::string(lookahead(1).lexeme) });
                if (tt != TokenType::Identifier) {
                    advance();
                }
                auto skipped = parse_operator_definition();
                (void)skipped;
                return nullptr;
            }

            if (tt == TokenType::Keyword_Emit) {
                return parse_emit_statement(generic_block_depth_ > 0 ||
                    generated_emit_context_);
            }

            if (tt == TokenType::Keyword_Access) {
                if (lookahead_type(1) == TokenType::Keyword_Namespace) {
                    return parse_access_namespace();
                }
                return parse_access_generic_statement();
            }

            if (tt == TokenType::Keyword_Namespace || tt == TokenType::Keyword_Addition) {
                report_error(ErrorCode::ExpressionSyntaxError,
                    "namespace definitions are only allowed at global or namespace scope");
                advance();
                return nullptr;
            }

            if (tt == TokenType::Identifier && current_.lexeme == "destruct" &&
                lookahead_type(1) != TokenType::LeftParen) {
                SourceLocation dloc = current_location();
                advance();
                auto target = parse_expression();

                if (target == nullptr) {
                    report_error(ErrorCode::ExpressionSyntaxError,
                        "expected expression after 'destruct'");
                    return nullptr;
                }

                expect_stmt_end("destruct statement");
                return std::make_unique<DestructStatement>(dloc, std::move(target));
            }

            if (auto candidate = try_parse_statement_candidate();
                candidate.has_value()) {
                expect_stmt_end("expression statement");
                auto statement = std::make_unique<ExpressionStatement>(
                    statement_loc, std::move(candidate->expression));
                statement->type_candidate =
                    std::move(candidate->type_candidate);
                statement->has_type_candidate =
                    candidate->has_type_candidate;
                statement->prefer_type = candidate->prefer_type;
                return statement;
            }

            if (tt == TokenType::Identifier && looks_like_generic_instantiation() &&
               !at_declaration_start()) {
                std::size_t start = mark();
                SourceLocation iloc = current_location();
                GenericRef ref = parse_generic_reference(current_.lexeme);
                bool ends_statement = (current_.type == TokenType::Semicolon ||
                    current_.type == TokenType::Newline ||
                    current_.type == TokenType::EndOfFile ||
                    current_.type == TokenType::RightBrace);

                if (ends_statement) {
                    expect_stmt_end("generic instantiation");
                    return std::make_unique<InstantiationStatement>(iloc, std::move(ref));
                }

                reset_to(start);
            }

            if (is_type_start_keyword(tt) || at_declaration_start()) {
                const std::size_t errors_before = diag_.error_count();
                auto var_decl = parse_variable_declaration();

                if (var_decl != nullptr) {
                    return var_decl;
                }

                if (diag_.error_count() > errors_before) {
                    return make_error_statement(statement_loc);
                }
            }

            return parse_expression_statement();
        }
        }
    }

    std::unique_ptr<Statement> Parser::parse_declaration_or_statement() {
        TokenType tt = current_.type;
        if (at_struct_attribute()) {
            return parse_struct_definition();
        }

        if (tt == TokenType::Keyword_Generic) {
            report_error(ErrorCode::GenericStatementNotAllowed,
                "generic definitions are only allowed at the top level");
            advance();
            return nullptr;
        }

        const SourceLocation statement_loc = current_location();
        if (auto candidate = try_parse_statement_candidate();
            candidate.has_value()) {
            auto statement = std::make_unique<ExpressionStatement>(
                statement_loc, std::move(candidate->expression));
            statement->type_candidate =
                std::move(candidate->type_candidate);
            statement->has_type_candidate =
                candidate->has_type_candidate;
            statement->prefer_type = candidate->prefer_type;
            return statement;
        }

        if (is_type_start_keyword(tt) || at_declaration_start()) {
            auto var_decl = parse_variable_declaration();

            if (var_decl != nullptr) {
                return var_decl;
            }
        }

        if (tt == TokenType::Identifier && looks_like_generic_instantiation()) {
            SourceLocation iloc = current_location();
            GenericRef ref = parse_generic_reference(current_.lexeme);

            if (ref.member.empty() && current_.type != TokenType::Identifier) {
                expect_stmt_end("generic instantiation");
                return std::make_unique<InstantiationStatement>(iloc, std::move(ref));
            }

            return parse_variable_declaration_with_type(
                make_generic_type(std::move(ref)));
        }

        auto expr = parse_expression();

        if (expr != nullptr) {
            return std::make_unique<ExpressionStatement>(current_location(), std::move(expr));
        }

        return nullptr;
    }

    std::unique_ptr<IfStatement> Parser::parse_if_statement(bool compile_time,
        bool member_block, bool expect_const) {
        SourceLocation loc = current_location();

        if (compile_time && expect_const) {
            expect(TokenType::Keyword_Const, "expected 'const'");
        }

        expect(TokenType::Keyword_If, "expected 'if'");

        if (!expect(TokenType::LeftParen, "expected '(' after 'if'")) {
            return nullptr;
        }
        auto cond = parse_expression();

        if (cond == nullptr) {
            report_error(ErrorCode::ExpressionSyntaxError, "expected condition expression");
            return nullptr;
        }

        if (!expect(TokenType::RightParen, "expected ')' after condition")) {
            return nullptr;
        }

        auto parse_branch = [&](const std::string& context)
            -> std::unique_ptr<Block> {
            return parse_control_body(false, context, member_block);
        };

        auto then_block = parse_branch("if statement");

        if (then_block == nullptr) {
            return nullptr;
        }

        std::unique_ptr<Statement> else_block = nullptr;
        skip_newlines();

        bool const_else = false;

        if (current_.type == TokenType::Keyword_Const &&
            lookahead_type(1) == TokenType::Keyword_Else) {
            const_else = true;
            advance();
        }

        if (match(TokenType::Keyword_Else)) {
            if (current_.type == TokenType::Keyword_If) {
                std::unique_ptr<IfStatement> nested =
                    parse_if_statement(compile_time, member_block, false);
                if (nested == nullptr) {
                    return nullptr;
                }
                SourceLocation else_loc = nested->location;
                std::vector<std::unique_ptr<Statement>> statements;
                statements.push_back(std::move(nested));
                else_block = std::make_unique<Block>(
                    else_loc, std::move(statements));
            } else {
                else_block = parse_branch("else statement");
            }

            if (else_block == nullptr) {
                return nullptr;
            }

            if (const_else && !compile_time) {
                report_error_at(loc, ErrorCode::ElseWithoutIf,
                    "const else statement without matching const if");
            }
        }

        auto statement = std::make_unique<IfStatement>(
            loc, std::move(cond), std::move(then_block), std::move(else_block));
        statement->is_compile_time = compile_time;

        if (compile_time && !compile_time_statement_allowed()) {
            report_error_template_at(loc,
                ErrorCode::CompileTimeConditionOutsideGenericBlock, {});
        }

        return statement;
    }

    std::unique_ptr<ForStatement> Parser::parse_for_statement(
        bool compile_time, bool member_block, bool expect_const) {
        SourceLocation loc = current_location();

        if (compile_time && expect_const) {
            expect(TokenType::Keyword_Const, "expected 'const'");
        }

        expect(TokenType::Keyword_For, "expected 'for'");

        if (!expect(TokenType::LeftParen, "expected '(' after 'for'")) {
            return nullptr;
        }
        DeclarationScopeGuard declaration_scope(*this);

        std::unique_ptr<Statement> init_stmt = nullptr;
        if (current_.type != TokenType::Semicolon) {
            init_stmt = parse_declaration_or_statement();

            if (init_stmt == nullptr) {
                report_error(ErrorCode::ExpressionSyntaxError, "invalid for initializer");
            }
        }

        if (init_stmt == nullptr) {
            if (!expect(TokenType::Semicolon, "expected ';' after for initializer")) {
            }
        } else {
            if (current_.type == TokenType::Semicolon) {
                advance();
            }
        }

        std::unique_ptr<Expression> cond_expr = nullptr;
        if (current_.type != TokenType::Semicolon) {
            cond_expr = parse_expression();

            if (cond_expr == nullptr) {
                report_error(ErrorCode::ExpressionSyntaxError, "invalid for condition");
            }
        }

        if (!expect(TokenType::Semicolon, "expected ';' after for condition")) {
        }

        std::unique_ptr<Expression> step_expr = nullptr;
        if (current_.type != TokenType::RightParen) {
            step_expr = parse_expression();

            if (step_expr == nullptr) {
                report_error(ErrorCode::ExpressionSyntaxError, "invalid for step expression");
            }
        }

        if (!expect(TokenType::RightParen, "expected ')' after for step")) {
            return nullptr;
        }

        std::unique_ptr<Block> body =
            parse_control_body(false, "for loop", member_block);

        if (body == nullptr) {
            return nullptr;
        }

        loop_depth_++;
        loop_depth_--;

        auto statement = std::make_unique<ForStatement>(
            loc, std::move(init_stmt), std::move(cond_expr), std::move(step_expr), std::move(body));
        statement->is_compile_time = compile_time;

        if (compile_time && !compile_time_statement_allowed()) {
            report_error_template_at(loc,
                ErrorCode::CompileTimeConditionOutsideGenericBlock, {});
        }

        return statement;
    }

    std::unique_ptr<WhileStatement> Parser::parse_while_statement() {
        SourceLocation loc = current_location();
        expect(TokenType::Keyword_While, "expected 'while'");

        if (!expect(TokenType::LeftParen, "expected '(' after 'while'")) {
            return nullptr;
        }
        auto cond = parse_expression();

        if (cond == nullptr) {
            report_error(ErrorCode::ExpressionSyntaxError, "expected condition expression");
            return nullptr;
        }

        if (!expect(TokenType::RightParen, "expected ')' after condition")) {
            return nullptr;
        }

        auto body = parse_control_body(false, "while loop");

        if (body == nullptr) {
            return nullptr;
        }

        loop_depth_++;
        loop_depth_--;

        return std::make_unique<WhileStatement>(loc, std::move(cond), std::move(body));
    }

    std::unique_ptr<SwitchCaseStatement> Parser::parse_switch_statement() {
        SourceLocation loc = current_location();
        expect(TokenType::Keyword_Switch, "expected 'switch'");

        if (!expect(TokenType::LeftParen, "expected '(' after 'switch'")) {
            return nullptr;
        }
        auto cond = parse_expression();

        if (cond == nullptr) {
            report_error(ErrorCode::ExpressionSyntaxError,
                "expected switch condition expression");
            return nullptr;
        }

        if (!expect(TokenType::RightParen, "expected ')' after switch condition")) {
            return nullptr;
        }

        if (current_.type != TokenType::LeftBrace) {
            report_error(ErrorCode::MissingBraces,
                "switch statement must be followed by a block");
            return nullptr;
        }

        advance();
        auto node = std::make_unique<SwitchCaseStatement>(loc, std::move(cond));
        SwitchCaseStatement::Clause* pending_default = nullptr;

        while (current_.type != TokenType::RightBrace &&
            current_.type != TokenType::EndOfFile) {
            skip_newlines();

            if (current_.type == TokenType::RightBrace ||
                current_.type == TokenType::EndOfFile) {
                break;
            }

            if (in_error_recovery_) {
                synchronize(RecoveryContext::Block);
                continue;
            }

            const std::size_t start = mark();
            const SourceLocation start_loc = current_location();

            if (current_.type == TokenType::Keyword_Case) {
                SourceLocation clause_loc = current_location();
                advance();

                if (!expect(TokenType::LeftParen, "expected '(' after 'case'")) {
                    return nullptr;
                }

                auto case_cond = parse_expression();

                if (case_cond == nullptr) {
                    report_error(ErrorCode::ExpressionSyntaxError,
                        "expected case condition expression");
                    return nullptr;
                }

                if (!expect(TokenType::RightParen, "expected ')' after case condition")) {
                    return nullptr;
                }

                auto body = parse_control_body(false, "case branch");

                if (body == nullptr) {
                    return nullptr;
                }

                SwitchCaseStatement::Clause clause;
                clause.is_default = false;
                clause.condition = std::move(case_cond);
                clause.statements = std::move(body->statements);
                clause.location = clause_loc;
                node->clauses.push_back(std::move(clause));
                pending_default = nullptr;
                continue;
            }

            auto stmt = parse_statement();

            if (stmt == nullptr) {
                if (!in_error_recovery_) {
                    report_error(ErrorCode::ExpressionSyntaxError,
                        "failed to parse statement in switch-case block");
                }
                synchronize(RecoveryContext::Block);
                ensure_progress(start);
                if (pending_default == nullptr) {
                    SwitchCaseStatement::Clause clause;
                    clause.is_default = true;
                    clause.location = start_loc;
                    node->clauses.push_back(std::move(clause));
                    pending_default = &node->clauses.back();
                }
                pending_default->statements.push_back(make_error_statement(start_loc));
                continue;
            }

            if (pending_default == nullptr) {
                SwitchCaseStatement::Clause clause;
                clause.is_default = true;
                clause.location = stmt->location;
                node->clauses.push_back(std::move(clause));
                pending_default = &node->clauses.back();
            }

            pending_default->statements.push_back(std::move(stmt));
        }

        if (!expect(TokenType::RightBrace, "expected '}' to close switch-case")) {
            return nullptr;
        }

        skip_newlines();
        return node;
    }

    std::unique_ptr<BreakStatement> Parser::parse_break_statement(
        bool compile_time) {
        SourceLocation loc = current_location();

        if (compile_time) {
            expect(TokenType::Keyword_Const, "expected 'const'");
        }

        expect(TokenType::Keyword_Break, "expected 'break'");
        expect_stmt_end("break statement");
        return std::make_unique<BreakStatement>(loc, compile_time);
    }

    std::unique_ptr<ContinueStatement> Parser::parse_continue_statement(
        bool compile_time) {
        SourceLocation loc = current_location();

        if (compile_time) {
            expect(TokenType::Keyword_Const, "expected 'const'");
        }

        expect(TokenType::Keyword_Continue, "expected 'continue'");
        expect_stmt_end("continue statement");
        return std::make_unique<ContinueStatement>(loc, compile_time);
    }

    std::unique_ptr<FallthroughStatement> Parser::parse_fallthrough_statement() {
        SourceLocation loc = current_location();
        expect(TokenType::Keyword_Fallthrough, "expected 'fallthrough'");
        expect_stmt_end("fallthrough statement");
        return std::make_unique<FallthroughStatement>(loc);
    }

    std::unique_ptr<ReturnStatement> Parser::parse_return_statement() {
        SourceLocation loc = current_location();
        expect(TokenType::Keyword_Return, "expected 'return'");

        std::unique_ptr<Expression> value = nullptr;
        if (current_.type != TokenType::Semicolon && current_.type != TokenType::Newline &&
            current_.type != TokenType::EndOfFile &&
            current_.type != TokenType::RightBrace) {
            value = parse_expression();

            if (value == nullptr) {
                report_error(ErrorCode::ExpressionSyntaxError, "invalid return value expression");
            }
        }

        expect_stmt_end("return statement");
        return std::make_unique<ReturnStatement>(loc, std::move(value));
    }

    std::unique_ptr<Block> Parser::parse_control_body(
        bool require_block, const std::string& context,
        bool member_block) {
        if (current_.type == TokenType::LeftBrace) {
            return member_block
                ? parse_generic_member_block() : parse_block();
        }

        if (require_block || current_.type == TokenType::Newline ||
            current_.type == TokenType::EndOfFile ||
            current_.type == TokenType::RightBrace) {
            report_error(ErrorCode::MissingBraces,
                context + " must be followed by a block");
            return nullptr;
        }

        SourceLocation loc = current_location();
        const std::size_t first_token = mark();
        std::unique_ptr<Statement> statement;
        if (member_block) {
            statement = parse_generic_member_item();
        } else {
            DeclarationScopeGuard declaration_scope(*this);
            statement = parse_statement();
        }
        if (statement == nullptr) {
            return nullptr;
        }

        const std::size_t end_token = mark();
        for (std::size_t i = first_token; i < end_token; ++i) {
            if (tokens_[i].location.line != loc.line) {
                report_error(ErrorCode::MissingBraces,
                    context + " block form must occupy one logical line");
                return nullptr;
            }
        }

        std::vector<std::unique_ptr<Statement>> statements;
        statements.push_back(std::move(statement));
        return std::make_unique<Block>(loc, std::move(statements));
    }

    std::unique_ptr<Block> Parser::parse_block() {
        SourceLocation loc = current_location();
        if (!expect(TokenType::LeftBrace, "expected '{' to start block")) {
            return nullptr;
        }
        DeclarationScopeGuard declaration_scope(*this);

        struct BlockGuard {
            int& depth;
            explicit BlockGuard(int& d) : depth(d) { ++depth; }

            ~BlockGuard() { --depth; }
        } guard(block_depth_);

        if (block_depth_ > kMaxBlockNesting) {
            report_error(ErrorCode::ExpressionSyntaxError,
                "block nesting is too deep (more than " +
                std::to_string(kMaxBlockNesting) + " levels)");
            complexity_limit_hit_ = true;
            return nullptr;
        }

        std::vector<std::unique_ptr<Statement>> stmts;
        parse_braced_items<Statement>(
            [this]() { return parse_statement(); },
            [&stmts](std::unique_ptr<Statement> item) {
                stmts.push_back(std::move(item));
            },
            RecoveryContext::Block,
            "failed to parse statement in block");

        if (!expect(TokenType::RightBrace, "expected '}' to close block")) {
            return nullptr;
        }

        return std::make_unique<Block>(loc, std::move(stmts));
    }

    std::unique_ptr<ExpressionStatement> Parser::parse_expression_statement() {
        SourceLocation loc = current_location();
        auto expr = parse_expression();

        if (expr == nullptr) {
            if (!in_error_recovery_) {
                report_error(ErrorCode::ExpressionSyntaxError, "expected expression");
            }
            synchronize(RecoveryContext::Expression);
            expr = make_error_expression(loc);
        }

        expect_stmt_end("expression statement");
        return std::make_unique<ExpressionStatement>(loc, std::move(expr));
    }

    std::unique_ptr<EmptyStatement> Parser::parse_empty_statement() {
        SourceLocation loc = current_location();
        expect(TokenType::Semicolon, "expected ';'");
        return std::make_unique<EmptyStatement>(loc);
    }

    bool Parser::is_stmt_end() const {
        return current_.type == TokenType::Semicolon ||
            current_.type == TokenType::Newline ||
            current_.type == TokenType::EndOfFile;
    }

    bool Parser::expect_stmt_end(const std::string& context) {
        if (current_.type == TokenType::Semicolon) {
            advance();
            return true;
        }

        if (current_.type == TokenType::Newline) {
            advance();
            return true;
        }

        if (current_.type == TokenType::EndOfFile) {
            return true;
        }

        if (current_.type == TokenType::RightBrace) {
            return true;
        }

        if (in_error_recovery_ || dependent_error_) {
            dependent_error_ = false;
            if (!try_recover_statement_end(context.c_str())) {
                synchronize(RecoveryContext::Block);
            }
            return true;
        }

        report_error_template(ErrorCode::ExpectedToken,
            { "semicolon or newline" });
        if (try_recover_statement_end(context.c_str())) { return true; }
        return false;
    }

    std::optional<size_t> Parser::try_parse_integer_literal() {
        if (current_.type != TokenType::IntegerLiteral) {
            return std::nullopt;
        }

        std::string_view lexeme = current_.lexeme;
        int base = 10;

        if (lexeme.size() > 2 && lexeme[0] == '0' && (lexeme[1] == 'x' || lexeme[1] == 'X')) {
            base = 16;
            lexeme = lexeme.substr(2);
        } else if (lexeme.size() > 1 && lexeme[0] == '0') {
            base = 8;
            lexeme = lexeme.substr(1);
        }

        lexeme = Type::strip_integer_suffix(lexeme);

        size_t value = 0;
        auto [ptr, ec] = std::from_chars(lexeme.data(), lexeme.data() + lexeme.size(), value, base);

        if (ec != std::errc()) {
            return std::nullopt;
        }

        return value;
    }

}
