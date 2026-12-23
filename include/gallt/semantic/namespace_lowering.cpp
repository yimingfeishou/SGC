#include "namespace_lowering.hpp"
#include "generic_pattern.hpp"
#include "../parser/ast_visitor.hpp"
#include "builtin_catalog.hpp"
#include "diagnosed_registry.hpp"
#include <algorithm>
#include <cstddef>
#include <functional>
#include <utility>

using namespace gallt::AST;

namespace gallt {

    namespace {
        std::string declaration_name(TopLevel* node) {
            if (auto* sd = dynamic_cast<StructDefinition*>(node)) { return sd->name; }
            if (auto* fd = dynamic_cast<FunctionDefinition*>(node)) { return fd->name; }
            if (auto* vd = dynamic_cast<VariableDeclaration*>(node)) { return vd->name; }
            if (auto* gd = dynamic_cast<GenericDefinition*>(node)) { return gd->name; }
            if (auto* ed = dynamic_cast<ExternDeclaration*>(node)) { return ed->name; }
            if (auto* nd = dynamic_cast<NamespaceDefinition*>(node)) { return nd->name; }
            if (auto* ta = dynamic_cast<TypeAliasDeclaration*>(node)) {
                return ta->name;
            }
            return std::string();
        }

        std::string declaration_type_text(TopLevel* node) {
            if (auto* sd = dynamic_cast<StructDefinition*>(node)) { return sd->name; }
            if (auto* vd = dynamic_cast<VariableDeclaration*>(node)) { return vd->type.to_string(); }
            if (auto* fd = dynamic_cast<FunctionDefinition*>(node)) {
                return fd->return_type.to_string() + "(...)";
            }
            if (dynamic_cast<GenericDefinition*>(node) != nullptr) { return "generic"; }
            if (dynamic_cast<NamespaceDefinition*>(node) != nullptr) { return "namespace"; }
            if (dynamic_cast<ExternDeclaration*>(node) != nullptr) { return "extern function"; }
            if (auto* ta = dynamic_cast<TypeAliasDeclaration*>(node)) {
                return ta->type.to_string();
            }
            return "expression";
        }

        const char* declaration_kind(TopLevel* node) {
            if (dynamic_cast<GenericDefinition*>(node) != nullptr) { return "generic"; }
            if (dynamic_cast<StructDefinition*>(node) != nullptr) { return "struct"; }
            if (dynamic_cast<FunctionDefinition*>(node) != nullptr) { return "function"; }
            if (dynamic_cast<VariableDeclaration*>(node) != nullptr) { return "variable"; }
            if (dynamic_cast<ExternDeclaration*>(node) != nullptr) { return "extern"; }
            if (dynamic_cast<TypeAliasDeclaration*>(node) != nullptr) {
                return "typealias";
            }
            return "unknown";
        }

        std::string join_parts(const std::vector<std::string>& parts) {
            std::string out;

            for (std::size_t i = 0; i < parts.size(); ++i) {
                if (i != 0) { out += "::"; }
                out += parts[i];
            }

            return out;
        }

        std::vector<std::string> split_qualified(const std::string& name) {
            std::vector<std::string> parts;
            std::size_t start = 0;

            while (start <= name.size()) {
                std::size_t pos = name.find("::", start);

                if (pos == std::string::npos) {
                    parts.push_back(name.substr(start));
                    break;
                }

                parts.push_back(name.substr(start, pos - start));
                start = pos + 2;
            }

            return parts;
        }

        bool is_plain_qualified_identifier(const std::string& name) {
            if (name.find("::") == std::string::npos) { return false; }

            for (char c : name) {
                bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '_' || c == ':' || c == '$';

                if (!ok) { return false; }
            }

            return true;
        }

        bool is_plain_identifier(const std::string& name) {
            if (name.empty()) { return false; }
            if (name[0] >= '0' && name[0] <= '9') { return false; }

            for (char c : name) {
                bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9') || c == '_' || c == '$';

                if (!ok) { return false; }
            }

            return true;
        }

        bool same_function_signature(const TopLevel* first,
            const TopLevel* second) {
            const auto* first_function =
                dynamic_cast<const FunctionDefinition*>(first);
            const auto* second_function =
                dynamic_cast<const FunctionDefinition*>(second);
            if (first_function == nullptr || second_function == nullptr) {
                return false;
            }
            return first_function->parameters == second_function->parameters &&
                first_function->is_variadic == second_function->is_variadic;
        }
    }

    NamespaceLowering::NamespaceLowering(DiagnosticEngine& diag) : diag_(diag) {}

    NamespaceLowering::PoisonGuard::PoisonGuard(NamespaceLowering& pass,
        const AST::Node* node)
        : pass_(pass), node_(node), errors_(pass.diag_.error_count()) {}

    NamespaceLowering::PoisonGuard::~PoisonGuard() {
        if (node_ != nullptr && pass_.diag_.error_count() != errors_) {
            pass_.poison_node(node_);
        }
    }

    void NamespaceLowering::report(SourceLocation loc, ErrorCode code,
        const std::vector<std::string>& values) {
        if (!diagnosed_registry::reported_by_earlier_stage(diag_, loc,
            SemanticStage::Namespaces)) {
            diag_.report_error_template(loc, code, values);
        }

        diagnosed_registry::record(diag_, loc, SemanticStage::Namespaces);
        had_error_ = true;
    }

    void NamespaceLowering::report(SourceLocation loc, ErrorCode code,
        const std::string& message) {
        if (!diagnosed_registry::reported_by_earlier_stage(diag_, loc,
            SemanticStage::Namespaces)) {
            diag_.report_error(loc, code, message);
        }

        diagnosed_registry::record(diag_, loc, SemanticStage::Namespaces);
        had_error_ = true;
    }

    std::string NamespaceLowering::internal_name(const std::string& qualified) {
        std::string out = qualified;
        std::size_t pos = 0;
        while ((pos = out.find("::", pos)) != std::string::npos) {
            out.replace(pos, 2, "$");
            ++pos;
        }

        return out;
    }

    std::string NamespaceLowering::join_path(const std::string& prefix,
        const std::string& name) {
        return prefix.empty() ? name : prefix + "::" + name;
    }

    void NamespaceLowering::declare_namespace_member(const std::string& prefix,
        const std::string& name, const std::string& kind, const TopLevel* node,
        bool addition, SourceLocation loc) {
        NamespaceInfo& info = namespaces_[prefix];
        auto found = info.members.find(name);

        if (found != info.members.end()) {
            auto kind_it = info.member_kinds.find(name);
            const bool same_kind = kind_it != info.member_kinds.end() &&
                kind_it->second == kind;
            const bool overloadable = same_kind &&
                (kind == "function" || kind == "generic");

            if (addition && !overloadable) {
                report(loc, ErrorCode::AdditionNamespaceMemberConflict, std::vector<std::string>{ name });
            }
            if (overloadable) {
                info.member_declarations[name].push_back(node);
            }
            return;
        }

        info.members[name] = internal_name(join_path(prefix, name));
        source_names_[info.members[name]] = join_path(prefix, name);
        info.member_kinds[name] = kind;
        info.member_orders[name] = next_declaration_order_++;
        info.member_from_addition[name] = addition;
        info.member_declarations[name].push_back(node);
    }

    void NamespaceLowering::collect_members(
        const std::vector<std::unique_ptr<TopLevel>>& nodes, const std::string& prefix,
        bool addition, SourceLocation loc) {
        (void)loc;

        for (const auto& node : nodes) {
            if (auto* sd = dynamic_cast<StructDefinition*>(node.get())) {
                known_struct_names_.insert(sd->name);
                if (!prefix.empty()) {
                    known_struct_names_.insert(join_path(prefix, sd->name));
                }
            }

            if (auto* nd = dynamic_cast<NamespaceDefinition*>(node.get())) {
                std::string full = join_path(prefix, nd->name);
                if (namespaces_.count(full) != 0) {
                    report(nd->location, ErrorCode::NamespaceRedefined, std::vector<std::string>{ full });
                    continue;
                }

                namespaces_[full].location = nd->location;
                source_names_[internal_name(full)] = full;
                if (!prefix.empty()) {
                    namespaces_[prefix].child_namespaces.insert(nd->name);
                    namespaces_[prefix].child_orders[nd->name] =
                        next_declaration_order_++;
                    namespaces_[prefix].child_from_addition[nd->name] = addition;
                }

                collect_members(nd->members, full, false, nd->location);
                continue;
            }

            if (auto* ad = dynamic_cast<AdditionNamespaceStatement*>(node.get())) {
                auto full = resolve_namespace_target(prefix, ad->path);
                if (!full.has_value()) {
                    report(ad->location, ErrorCode::AdditionNamespaceTargetMissing,
                        std::vector<std::string>{ join_parts(ad->path) });
                    continue;
                }

                collect_members(ad->members, *full, true, ad->location);
                continue;
            }

            if (auto* access =
                    dynamic_cast<AccessNamespaceStatement*>(node.get())) {
                access_orders_[access] = next_declaration_order_++;
                continue;
            }

            if (prefix.empty()) { continue; }
            std::string name = declaration_name(node.get());
            if (name.empty()) { continue; }
            declare_namespace_member(prefix, name, declaration_kind(node.get()),
                node.get(), addition, node->location);
        }
    }

    void NamespaceLowering::register_builtin_namespace() {
        const std::string prefix(builtin_catalog::kNamespaceName);
        NamespaceInfo& info = namespaces_[prefix];

        for (const builtin_catalog::BuiltinFunctionInfo& function :
            builtin_catalog::kBuiltinFunctions) {
            const std::string name(function.name);
            const std::string source_name = join_path(prefix, name);
            const std::string internal = internal_name(source_name);
            info.members[name] = internal;
            info.member_kinds[name] = "function";
            info.member_orders[name] = next_declaration_order_++;
            info.member_from_addition[name] = false;
            source_names_[internal] = source_name;
        }
    }

    void NamespaceLowering::push_scope() { scopes_.emplace_back(); }

    void NamespaceLowering::pop_scope() {
        if (!scopes_.empty()) { scopes_.pop_back(); }
    }

    void NamespaceLowering::declare_type_alias(
        TypeAliasDeclaration* declaration) {
        if (declaration == nullptr) { return; }
        if (scopes_.empty()) { push_scope(); }

        Scope& scope = scopes_.back();
        auto existing_kind = scope.declared_kinds.find(declaration->name);
        auto existing_alias = scope.type_aliases.find(declaration->name);

        if ((existing_kind != scope.declared_kinds.end() &&
                existing_kind->second != "typealias") ||
            (existing_alias != scope.type_aliases.end() &&
                existing_alias->second != declaration)) {
            report(declaration->location, ErrorCode::RedefinedIdentifier,
                std::vector<std::string>{ declaration->name });
            return;
        }

        scope.type_aliases[declaration->name] = declaration;
        scope.declared[declaration->name] = declaration->type.to_string();
        scope.declared_kinds[declaration->name] = "typealias";
        scope.declared_declarations[declaration->name].push_back(declaration);

        if (!namespace_prefix_.empty()) {
            const std::string source_name =
                join_path(namespace_prefix_, declaration->name);
            const std::string internal =
                internal_name(source_name);
            internal_type_aliases_[internal] = declaration;
            source_names_[internal] = source_name;
        }
    }

    void NamespaceLowering::register_type_aliases(
        const std::vector<std::unique_ptr<TopLevel>>& nodes) {
        std::vector<TypeAliasDeclaration*> aliases;
        std::unordered_set<std::string> declaration_names;

        for (const auto& node : nodes) {
            if (dynamic_cast<TypeAliasDeclaration*>(node.get()) != nullptr) {
                continue;
            }

            std::string name = declaration_name(node.get());
            if (!name.empty()) {
                declaration_names.insert(std::move(name));
            }
        }

        for (const auto& node : nodes) {
            if (auto* alias =
                dynamic_cast<TypeAliasDeclaration*>(node.get())) {
                if (declaration_names.count(alias->name) != 0) {
                    report(alias->location, ErrorCode::RedefinedIdentifier,
                        std::vector<std::string>{ alias->name });
                    continue;
                }

                declare_type_alias(alias);
                aliases.push_back(alias);
            }
        }

        for (TypeAliasDeclaration* alias : aliases) {
            rewrite_type(alias->type);
        }
    }

    void NamespaceLowering::register_statement_aliases(
        const std::vector<std::unique_ptr<Statement>>& statements) {
        std::vector<TypeAliasDeclaration*> aliases;
        std::unordered_set<std::string> declaration_names;

        for (const auto& statement : statements) {
            auto* top_level = dynamic_cast<TopLevel*>(statement.get());
            if (top_level == nullptr ||
                dynamic_cast<TypeAliasDeclaration*>(statement.get()) != nullptr) {
                continue;
            }

            std::string name = declaration_name(top_level);
            if (!name.empty()) {
                declaration_names.insert(std::move(name));
            }
        }

        for (const auto& statement : statements) {
            auto* alias =
                dynamic_cast<TypeAliasDeclaration*>(statement.get());
            if (alias == nullptr) {
                continue;
            }

            if (declaration_names.count(alias->name) != 0) {
                report(alias->location, ErrorCode::RedefinedIdentifier,
                    std::vector<std::string>{ alias->name });
                continue;
            }

            declare_type_alias(alias);
            aliases.push_back(alias);
        }

        for (TypeAliasDeclaration* alias : aliases) {
            rewrite_type(alias->type);
        }
    }

    TypeAliasDeclaration* NamespaceLowering::lookup_type_alias(
        const std::string& name) const {
        for (auto it = scopes_.rbegin(); it != scopes_.rend(); ++it) {
            auto found = it->type_aliases.find(name);
            if (found != it->type_aliases.end()) {
                return found->second;
            }

            if (it->declared.count(name) != 0) {
                return nullptr;
            }
        }

        return nullptr;
    }

    std::optional<Type> NamespaceLowering::resolve_type_alias(
        const std::string& name) {
        TypeAliasDeclaration* declaration = lookup_type_alias(name);

        if (declaration == nullptr && !scopes_.empty()) {
            if (auto target = lookup_alias(name)) {
                auto found = internal_type_aliases_.find(*target);
                if (found != internal_type_aliases_.end()) {
                    declaration = found->second;
                }
            }
        }

        if (declaration == nullptr) {
            auto found = internal_type_aliases_.find(name);
            if (found != internal_type_aliases_.end()) {
                declaration = found->second;
            }
        }

        if (declaration == nullptr && name.find("::") != std::string::npos) {
            auto target = resolve_qualified(
                split_qualified(name), type_location_hint_, true);
            if (target.has_value()) {
                auto found = internal_type_aliases_.find(*target);
                if (found != internal_type_aliases_.end()) {
                    declaration = found->second;
                }
            }
        }

        if (declaration == nullptr) {
            return std::nullopt;
        }

        if (!type_aliases_in_progress_.insert(declaration).second) {
            report(declaration->location, ErrorCode::RedefinedIdentifier,
                std::vector<std::string>{ declaration->name });
            return std::nullopt;
        }

        Type target = declaration->type;
        rewrite_type(target);
        type_aliases_in_progress_.erase(declaration);
        return target;
    }

    void NamespaceLowering::declare_name(const std::string& name,
        const std::string& type_text, const std::string& kind,
        const TopLevel* node) {
        if (scopes_.empty()) { push_scope(); }
        scopes_.back().declared[name] = type_text;
        scopes_.back().declared_kinds[name] = kind;
        if (node != nullptr) {
            scopes_.back().declared_declarations[name].push_back(node);
        }
    }

    bool NamespaceLowering::declared_in_current_scope(const std::string& name) const {
        if (scopes_.empty()) { return false; }
        return scopes_.back().declared.count(name) != 0 ||
            scopes_.back().aliases.count(name) != 0;
    }

    std::vector<std::string> NamespaceLowering::access_names(
        const AST::AccessNamespaceStatement* node) const {
        std::vector<std::string> names;
        if (node == nullptr || node->resolved_namespace.empty()) {
            return names;
        }

        auto found = namespaces_.find(node->resolved_namespace);
        if (found == namespaces_.end()) {
            return names;
        }

        for (const auto& member : found->second.members) {
            if (member.first.rfind("__glt_op_", 0) != 0) {
                names.push_back(member.first);
            }
        }
        names.insert(names.end(),
            found->second.child_namespaces.begin(),
            found->second.child_namespaces.end());
        return names;
    }

    std::optional<std::string> NamespaceLowering::declared_type_of(
        const std::string& name) const {
        for (auto it = scopes_.rbegin(); it != scopes_.rend(); ++it) {
            auto found = it->declared.find(name);

            if (found != it->declared.end()) { return found->second; }
        }

        return std::nullopt;
    }

    bool NamespaceLowering::access_name_can_merge(const std::string& name,
        const std::string& member_kind,
        const std::vector<const AST::TopLevel*>& member_declarations) const {
        if (scopes_.empty()) { return false; }
        const Scope& scope = scopes_.back();
        auto kind = scope.declared_kinds.find(name);
        auto declarations = scope.declared_declarations.find(name);
        if (kind == scope.declared_kinds.end() ||
            declarations == scope.declared_declarations.end() ||
            declarations->second.empty() || member_declarations.empty()) {
            return false;
        }
        if (kind->second != member_kind) { return false; }

        if (member_kind == "function") {
            for (const TopLevel* current : declarations->second) {
                if (dynamic_cast<const FunctionDefinition*>(current) == nullptr) {
                    return false;
                }
                for (const TopLevel* member : member_declarations) {
                    if (dynamic_cast<const FunctionDefinition*>(member) == nullptr ||
                        same_function_signature(current, member)) {
                        return false;
                    }
                }
            }
            return true;
        }

        if (member_kind != "generic") { return false; }
        for (const TopLevel* current : declarations->second) {
            const auto* current_generic =
                dynamic_cast<const GenericDefinition*>(current);
            if (current_generic == nullptr) { return false; }
            auto known_type = [&](std::string_view candidate) {
                return known_struct_names_.count(
                    std::string(candidate)) != 0;
            };
            const std::vector<GenericPatternArg> current_patterns =
                generic_pattern::parameters_as_free_patterns(
                    *current_generic);
            for (const TopLevel* member : member_declarations) {
                const auto* member_generic =
                    dynamic_cast<const GenericDefinition*>(member);
                if (member_generic == nullptr) { return false; }
                const std::vector<GenericPatternArg> member_patterns =
                    generic_pattern::parameters_as_free_patterns(
                        *member_generic);
                if (current_patterns.size() != member_patterns.size()) {
                    return false;
                }
                const bool first_at_least =
                    generic_pattern::at_least_as_specialized(
                        current_patterns, member_patterns, known_type);
                const bool second_at_least =
                    generic_pattern::at_least_as_specialized(
                        member_patterns, current_patterns, known_type);
                if (!first_at_least && !second_at_least) { return false; }
                bool strictly_more_specialized = first_at_least != second_at_least;
                if (!strictly_more_specialized) {
                    for (std::size_t i = 0; i < current_patterns.size(); ++i) {
                        if (generic_pattern::compare_pattern(
                                current_patterns[i],
                                member_patterns[i], known_type) !=
                            generic_pattern::PatternOrder::Equal) {
                            strictly_more_specialized = true;
                            break;
                        }
                    }
                }
                if (!strictly_more_specialized) { return false; }
            }
        }
        return true;
    }

    std::optional<std::string> NamespaceLowering::lookup_alias(
        const std::string& name) const {
        for (auto it = scopes_.rbegin(); it != scopes_.rend(); ++it) {
            if (it->declared.count(name) != 0) {
                if (it->merged_generic_names.count(name) == 0) {
                    return std::nullopt;
                }
                auto merged = it->aliases.find(name);
                return merged == it->aliases.end()
                    ? std::nullopt : std::optional<std::string>(merged->second);
            }
            auto found = it->aliases.find(name);

            if (found != it->aliases.end()) { return found->second; }
        }

        return std::nullopt;
    }

    void NamespaceLowering::merge_access_generic(const std::string& name,
        const std::string& target) {
        if (scopes_.empty()) { return; }
        Scope& scope = scopes_.back();
        scope.merged_generic_names.insert(name);
        scope.aliases[name] = target;
        auto declarations = scope.declared_declarations.find(name);
        if (declarations == scope.declared_declarations.end()) { return; }
        for (const TopLevel* declaration : declarations->second) {
            auto* generic = const_cast<GenericDefinition*>(
                dynamic_cast<const GenericDefinition*>(declaration));
            if (generic != nullptr) {
                generic->name = target;
            }
        }
    }

    std::optional<std::string> NamespaceLowering::rewrite_identifier(
        const std::string& name) const {
        return lookup_alias(name);
    }

    std::optional<std::string> NamespaceLowering::source_name_for_internal(
        const std::string& internal) const {
        auto found = source_names_.find(internal);
        if (found == source_names_.end()) {
            return std::nullopt;
        }
        return found->second;
    }

    std::optional<std::string> NamespaceLowering::source_name_for_reference(
        const std::string& reference) const {
        if (auto target = lookup_alias(reference)) {
            if (auto source = source_name_for_internal(*target)) {
                return source;
            }
        }
        return source_name_for_internal(internal_name(reference));
    }

    void NamespaceLowering::enter_namespace_scope(const std::string& full_name) {
        auto found = namespaces_.find(full_name);
        if (found == namespaces_.end()) { return; }
        if (scopes_.empty()) { push_scope(); }
        Scope& scope = scopes_.back();

        for (const auto& kv : found->second.members) {
            scope.aliases[kv.first] = kv.second;
        }

        for (const auto& child : found->second.child_namespaces) {
            scope.aliases[child] = join_path(full_name, child);
        }
    }

    std::optional<std::string> NamespaceLowering::resolve_qualified(
        const std::vector<std::string>& path, SourceLocation loc, bool type_context) {
        (void)type_context;
        if (path.size() < 2) { return std::nullopt; }

        std::vector<std::vector<std::string>> candidates;
        if (!namespace_prefix_.empty()) {
            std::vector<std::string> with_prefix = split_qualified(namespace_prefix_);
            with_prefix.insert(with_prefix.end(), path.begin(), path.end());
            candidates.push_back(std::move(with_prefix));
        }

        {
            std::vector<std::string> expanded = path;
            if (auto target = lookup_alias(path[0])) {

                if (namespaces_.count(*target) != 0) {
                    expanded = split_qualified(*target);
                    expanded.insert(expanded.end(), path.begin() + 1, path.end());
                }
            }
            candidates.push_back(std::move(expanded));
        }

        candidates.push_back(path);

        ErrorCode pending_code = ErrorCode::ExpressionSyntaxError;
        std::vector<std::string> pending_values;
        bool has_pending = false;

        for (const std::vector<std::string>& candidate : candidates) {
            if (candidate.size() < 2) { continue; }

            for (std::size_t cut = candidate.size() - 1; cut >= 1; --cut) {
                std::vector<std::string> ns_parts(candidate.begin(),
                    candidate.begin() + static_cast<std::ptrdiff_t>(cut));
                std::string ns_name;

                for (std::size_t i = 0; i < ns_parts.size(); ++i) {
                    if (i != 0) { ns_name += "::"; }
                    ns_name += ns_parts[i];
                }

                auto ns = namespaces_.find(ns_name);
                if (ns == namespaces_.end()) { continue; }

                if (candidate.size() - cut == 1) {
                    const std::string& member = candidate[cut];
                    auto found = ns->second.members.find(member);

                    if (found != ns->second.members.end()) {
                        return found->second;
                    }

                    pending_code = ErrorCode::NamespaceMemberNotFound;
                    pending_values = std::vector<std::string>{ member, ns_name };
                    has_pending = true;
                    break;
                }

                pending_code = ErrorCode::ScopeOperatorOperandInvalid;
                pending_values = std::vector<std::string>{ candidate[cut] };
                has_pending = true;
                break;
            }
        }

        if (has_pending) {
            if (!defer_unresolved_) {
                report(loc, pending_code, pending_values);
            }
            return std::nullopt;
        }

        if (auto type_text = declared_type_of(path[0])) {
            if (!defer_unresolved_) {
                report(loc, ErrorCode::ScopeOperatorOperandInvalid,
                    std::vector<std::string>{ *type_text });
            }
            return std::nullopt;
        }

        if (!defer_unresolved_) {
            report(loc, ErrorCode::NamespaceUndefined,
                std::vector<std::string>{ path[0] });
        }
        return std::nullopt;
    }

    std::optional<std::string> NamespaceLowering::resolve_namespace_target(
        const std::string& prefix,
        const std::vector<std::string>& parts) const {
        std::vector<std::vector<std::string>> candidates;

        if (!prefix.empty()) {
            std::vector<std::string> with_prefix = split_qualified(prefix);
            with_prefix.insert(with_prefix.end(), parts.begin(), parts.end());
            candidates.push_back(std::move(with_prefix));
        }

        {
            std::vector<std::string> expanded = parts;

            if (!parts.empty()) {
                if (auto target = lookup_alias(parts[0])) {
                    if (namespaces_.count(*target) != 0) {
                        expanded = split_qualified(*target);
                        expanded.insert(expanded.end(), parts.begin() + 1, parts.end());
                    }
                }
            }

            candidates.push_back(std::move(expanded));
        }

        candidates.push_back(parts);

        for (const std::vector<std::string>& candidate : candidates) {
            if (candidate.empty()) { continue; }
            std::string joined = join_parts(candidate);

            if (namespaces_.count(joined) != 0) { return joined; }
        }

        return std::nullopt;
    }

    std::optional<std::string> NamespaceLowering::resolve_namespace_path(
        const std::vector<std::string>& parts, SourceLocation loc) {
        std::vector<std::vector<std::string>> candidates;
        if (!namespace_prefix_.empty()) {
            std::vector<std::string> with_prefix = split_qualified(namespace_prefix_);
            with_prefix.insert(with_prefix.end(), parts.begin(), parts.end());
            candidates.push_back(std::move(with_prefix));
        }

        {
            std::vector<std::string> expanded = parts;
            if (!parts.empty()) {
                if (auto target = lookup_alias(parts[0])) {

                    if (namespaces_.count(*target) != 0) {
                        expanded = split_qualified(*target);
                        expanded.insert(expanded.end(), parts.begin() + 1, parts.end());
                    }
                }
            }
            candidates.push_back(std::move(expanded));
        }

        candidates.push_back(parts);

        for (const std::vector<std::string>& candidate : candidates) {
            std::string joined = join_parts(candidate);

            if (namespaces_.count(joined) != 0) { return joined; }
        }

        std::string source_path = join_parts(parts);

        if (!parts.empty()) {
            if (auto type_text = declared_type_of(parts[0])) {
                report(loc, ErrorCode::ScopeOperatorOperandInvalid,
                    std::vector<std::string>{ *type_text });
                return std::nullopt;
            }
        }

        report(loc, ErrorCode::NamespaceUndefined,
            std::vector<std::string>{ source_path });
        return std::nullopt;
    }

    void NamespaceLowering::rewrite_generic_ref(GenericRef& ref) {
        if (!ref.namespace_path.empty()) {
            std::string source_generic = join_parts(ref.namespace_path) + "::" +
                ref.generic_name;
            auto ns = resolve_namespace_path(ref.namespace_path, ref.location);
            if (!ns.has_value()) { return; }
            auto info = namespaces_.find(*ns);

            if (info == namespaces_.end()) {
                report(ref.location, ErrorCode::NamespaceUndefined,
                    std::vector<std::string>{ *ns });
                return;
            }

            auto member = info->second.members.find(ref.generic_name);

            if (member == info->second.members.end()) {
                report(ref.location, ErrorCode::NamespaceMemberNotFound,
                    std::vector<std::string>{ ref.generic_name, *ns });
                return;
            }

            auto kind = info->second.member_kinds.find(ref.generic_name);

            if (kind == info->second.member_kinds.end() || kind->second != "generic") {
                report(ref.location, ErrorCode::GenericUndefined,
                    std::vector<std::string>{ source_generic });
                return;
            }

            auto source = source_name_for_internal(member->second);
            ref.display_name = source.has_value()
                ? *source : source_generic;
            ref.generic_name = member->second;
            ref.namespace_path.clear();
        } else if (ref.generic_name.find('$') == std::string::npos) {
            bool resolved = false;
            if (!namespace_prefix_.empty()) {
                auto namespaced = namespaces_.find(namespace_prefix_);
                if (namespaced != namespaces_.end()) {
                    auto member =
                        namespaced->second.members.find(ref.generic_name);
                    if (member != namespaced->second.members.end()) {
                        auto kind =
                            namespaced->second.member_kinds.find(
                                ref.generic_name);
                        if (kind == namespaced->second.member_kinds.end() ||
                            kind->second != "generic") {
                            report(ref.location, ErrorCode::GenericUndefined,
                                std::vector<std::string>{
                                    join_path(namespace_prefix_,
                                        ref.generic_name) });
                            return;
                        }
                        if (auto source =
                            source_name_for_internal(member->second)) {
                            ref.display_name = *source;
                        }
                        ref.generic_name = member->second;
                        ref.namespace_path.clear();
                        resolved = true;
                    }
                }
            }

            if (!resolved) {
                if (auto target = lookup_alias(ref.generic_name)) {
                    if (namespaces_.count(*target) == 0) {
                        if (auto source =
                            source_name_for_internal(*target)) {
                            ref.display_name = *source;
                        }
                        ref.generic_name = *target;
                    }
                }
            }
        }

        for (GenericArgument& arg : ref.arguments) {
            rewrite_type(arg.type);
            rewrite_shared_expression(arg.expression);
        }
    }

    void NamespaceLowering::rewrite_type(AST::Type& type) {
        if (type.is_struct_or_union() && !type.generic_ref &&
            !type.struct_name.empty()) {
            if (auto alias = resolve_type_alias(type.struct_name)) {
                const std::string alias_name =
                    source_name_for_reference(type.struct_name)
                    .value_or(type.struct_name);
                const bool is_const = type.is_const;
                type = *alias;
                type.alias_name =
                    (is_const ? "const " : "") + alias_name;
                type.alias_target = std::make_shared<Type>(*alias);
                type.is_const = type.is_const || is_const;
                return;
            }
        }

        if (type.generic_ref) {
            rewrite_generic_ref(*type.generic_ref);
        } else if (type.is_struct_or_union() && !type.struct_name.empty()) {
            if (is_plain_qualified_identifier(type.struct_name)) {
                std::vector<std::string> path = split_qualified(type.struct_name);
                if (auto resolved = resolve_qualified(path, type_location_hint_, false)) {
                    if (auto source = source_name_for_internal(*resolved)) {
                        type.source_name = *source;
                    }
                    type.struct_name = *resolved;
                }
            } else if (is_plain_identifier(type.struct_name)) {
                if (auto target = lookup_alias(type.struct_name)) {
                    if (namespaces_.count(*target) == 0) {
                        if (auto source = source_name_for_internal(*target)) {
                            type.source_name = *source;
                        }
                        type.struct_name = *target;
                    }
                }
            }
        }
        if (type.element_type) { rewrite_type(*type.element_type); }
        if (type.pointee_type) {
            rewrite_type(*type.pointee_type);
            if (type.kind == TypeKind::Pointer &&
                type.pointee_type->is_plain_function()) {
                const bool pointer_is_const = type.is_const;
                Type pointer = Type::make_pointer(type.pointee_type);
                if (pointer_is_const) {
                    pointer.is_const = true;
                    if (!pointer.alias_name.empty()) {
                        pointer.alias_name += " const";
                    }
                }
                type = std::move(pointer);
                return;
            }
        }
        if (type.return_type) { rewrite_type(*type.return_type); }

        for (Type& param : type.parameter_types) { rewrite_type(param); }
    }

    std::optional<std::string> NamespaceLowering::expression_replacement(
        Expression* expr, SourceLocation& loc) {
        auto* primary = dynamic_cast<PrimaryExpression*>(expr);
        if (primary == nullptr) { return std::nullopt; }
        loc = primary->location;

        if (primary->is_layout_type) {
            return std::nullopt;
        }

        if (primary->kind == PrimaryExpression::Kind::NamespaceQualified) {
            const std::size_t errors_before = diag_.error_count();
            auto resolved = resolve_qualified(primary->qualified_path,
                primary->location, false);

            if (!resolved.has_value()) {
                if (defer_unresolved_) {
                    return std::nullopt;
                }

                if (diag_.error_count() == errors_before) {
                    report(primary->location, ErrorCode::NamespaceUndefined,
                        join_parts(primary->qualified_path));
                }

                poison_node(primary);
            }
            return resolved;
        }

        if (primary->kind == PrimaryExpression::Kind::Identifier) {
            return rewrite_identifier(primary->identifier);
        }

        return std::nullopt;
    }

    void NamespaceLowering::rewrite_expression(std::unique_ptr<Expression>& holder) {
        if (holder == nullptr) { return; }
        if (poisoned_node(holder.get())) { return; }
        const std::size_t errors_before = diag_.error_count();
        Expression* original = holder.get();
        rewrite_expression_impl(holder);

        if (holder.get() == original && diag_.error_count() != errors_before) {
            poison_node(original);
        }
    }

    void NamespaceLowering::rewrite_expression_impl(std::unique_ptr<Expression>& holder) {
        SourceLocation loc;
        if (auto replacement = expression_replacement(holder.get(), loc)) {
            auto source = source_name_for_internal(*replacement);
            auto replaced = std::make_unique<PrimaryExpression>(loc, *replacement);
            if (source.has_value()) {
                replaced->source_identifier = *source;
            }
            holder = std::move(replaced);
            return;
        }

        if (poisoned_node(holder.get())) { return; }
        rewrite_expression_nested(holder.get());
    }

    void NamespaceLowering::rewrite_shared_expression(std::shared_ptr<Expression>& holder) {
        if (holder == nullptr) { return; }
        if (poisoned_node(holder.get())) { return; }
        const std::size_t errors_before = diag_.error_count();
        Expression* original = holder.get();
        rewrite_shared_expression_impl(holder);

        if (holder.get() == original && diag_.error_count() != errors_before) {
            poison_node(original);
        }
    }

    void NamespaceLowering::rewrite_shared_expression_impl(std::shared_ptr<Expression>& holder) {
        SourceLocation loc;
        if (auto replacement = expression_replacement(holder.get(), loc)) {
            auto source = source_name_for_internal(*replacement);
            auto replaced = std::make_shared<PrimaryExpression>(loc, *replacement);
            if (source.has_value()) {
                replaced->source_identifier = *source;
            }
            holder = std::move(replaced);
            return;
        }

        if (poisoned_node(holder.get())) { return; }
        rewrite_expression_nested(holder.get());
    }

    class NamespaceLowering::ExpressionRewriter : public AST::AstRewriter {
    public:
        explicit ExpressionRewriter(NamespaceLowering& owner) : owner_(owner) {
        }

    protected:
        bool EnterPrimaryExpression(PrimaryExpression* node) override {
            if (node->is_layout_type) {
                owner_.rewrite_type(node->layout_type);
                return false;
            }

            switch (node->kind) {
            case PrimaryExpression::Kind::QualifiedName:
                if (node->generic_ref) {
                    owner_.rewrite_generic_ref(*node->generic_ref);
                }
                return false;
            case PrimaryExpression::Kind::Parens:
                owner_.rewrite_expression(node->paren_expr);
                return false;
            case PrimaryExpression::Kind::Heap:
                owner_.rewrite_type(node->heap_type);
                owner_.rewrite_expression(node->heap_size);
                return false;
            case PrimaryExpression::Kind::Construct:
            case PrimaryExpression::Kind::PlacementConstruct:
                owner_.rewrite_type(node->construct_type);
                for (std::unique_ptr<Expression>& arg : node->construct_args) {
                    owner_.rewrite_expression(arg);
                }
                owner_.rewrite_expression(node->placement_target);
                return false;
            case PrimaryExpression::Kind::CopyMove:
                owner_.rewrite_expression(node->paren_expr);
                return false;
            default:
                return false;
            }
        }

        bool EnterCompileTimePropertyExpression(
            CompileTimePropertyExpression* node) override {
            owner_.rewrite_expression(node->receiver);

            for (std::unique_ptr<Expression>& arg : node->arguments) {
                owner_.rewrite_expression(arg);
            }

            return false;
        }

        bool EnterReflectExpression(ReflectExpression* node) override {
            if (node->has_type_target) {
                owner_.rewrite_type(node->target_type);
            }
            if (node->target_expression != nullptr) {
                owner_.rewrite_expression(node->target_expression);
            }
            return false;
        }

        bool EnterAssignmentExpression(AssignmentExpression* node) override {
            owner_.rewrite_expression(node->left);
            owner_.rewrite_expression(node->right);
            return false;
        }

        bool EnterLogicalOrExpression(LogicalOrExpression* node) override {
            owner_.rewrite_expression(node->left);
            owner_.rewrite_expression(node->right);
            return false;
        }

        bool EnterLogicalAndExpression(LogicalAndExpression* node) override {
            owner_.rewrite_expression(node->left);
            owner_.rewrite_expression(node->right);
            return false;
        }

        bool EnterComparisonExpression(ComparisonExpression* node) override {
            owner_.rewrite_expression(node->left);
            owner_.rewrite_expression(node->right);
            return false;
        }

        bool EnterAdditiveExpression(AdditiveExpression* node) override {
            owner_.rewrite_expression(node->left);
            owner_.rewrite_expression(node->right);
            return false;
        }

        bool EnterMultiplicativeExpression(MultiplicativeExpression* node) override {
            owner_.rewrite_expression(node->left);
            owner_.rewrite_expression(node->right);
            return false;
        }

        bool EnterPowerExpression(PowerExpression* node) override {
            owner_.rewrite_expression(node->left);
            owner_.rewrite_expression(node->right);
            return false;
        }

        bool EnterBitwiseExpression(BitwiseExpression* node) override {
            owner_.rewrite_expression(node->left);
            owner_.rewrite_expression(node->right);
            return false;
        }

        bool EnterShiftExpression(ShiftExpression* node) override {
            owner_.rewrite_expression(node->left);
            owner_.rewrite_expression(node->right);
            return false;
        }

        bool EnterConditionalExpression(ConditionalExpression* node) override {
            owner_.rewrite_expression(node->condition);
            owner_.rewrite_expression(node->then_expr);
            owner_.rewrite_expression(node->else_expr);
            return false;
        }

        bool EnterUnaryExpression(UnaryExpression* node) override {
            owner_.rewrite_expression(node->operand);
            return false;
        }

        bool EnterPostfixExpression(PostfixExpression* node) override {
            owner_.rewrite_expression(node->base);
            owner_.rewrite_expression(node->subscript_expr);

            for (std::unique_ptr<Expression>& arg : node->arguments) {
                owner_.rewrite_expression(arg);
            }

            owner_.rewrite_type(node->cast_type);
            return false;
        }

    private:
        NamespaceLowering& owner_;
    };

    void NamespaceLowering::rewrite_expression_nested(Expression* expr) {
        if (expr == nullptr) { return; }
        if (poisoned_node(expr)) { return; }
        type_location_hint_ = expr->location;

        std::unique_ptr<Expression> holder(expr);
        ExpressionRewriter rewriter(*this);
        rewriter.rewrite_expression(holder);
        holder.release();
    }

    class NamespaceLowering::StatementRewriter : public AST::AstRewriter {
    public:
        explicit StatementRewriter(NamespaceLowering& owner) : owner_(owner) {
        }

    protected:
        bool EnterTopLevel(std::unique_ptr<TopLevel>&) override {
            ++top_level_entry_;
            return true;
        }

        void LeaveTopLevel(std::unique_ptr<TopLevel>&) override {
            --top_level_entry_;
        }

        bool EnterBlock(Block* node) override {
            owner_.push_scope();
            owner_.register_statement_aliases(node->statements);

            for (std::unique_ptr<Statement>& child : node->statements) {
                if (auto* vd = dynamic_cast<VariableDeclaration*>(child.get())) {
                    owner_.declare_name(vd->name, vd->type.to_string());
                } else if (auto* sd = dynamic_cast<StructDefinition*>(child.get())) {
                    owner_.declare_name(sd->name, sd->name);
                } else if (auto* fd = dynamic_cast<FunctionDefinition*>(child.get())) {
                    owner_.declare_name(fd->name,
                        fd->return_type.to_string() + "(...)");
                }
            }

            for (std::unique_ptr<Statement>& child : node->statements) {
                if (dynamic_cast<TypeAliasDeclaration*>(child.get()) == nullptr) {
                    owner_.rewrite_statement(child.get());
                }
            }

            owner_.pop_scope();
            return false;
        }

        bool EnterVariableDeclaration(VariableDeclaration* node) override {
            owner_.rewrite_type(node->type);

            if (node->array_size_expr) {
                owner_.rewrite_expression(node->array_size_expr);
            }

            if (node->function_pointer_type) {
                owner_.rewrite_type(*node->function_pointer_type);
            }

            owner_.rewrite_initializer(node->initializer.get());
            return false;
        }

        bool EnterStructDefinition(StructDefinition* node) override {
            for (StructDefinition::Member& member : node->members) {
                owner_.rewrite_type(member.type);

                if (member.array_size_expr) {
                    owner_.rewrite_expression(member.array_size_expr);
                }

                if (member.function_pointer_type) {
                    owner_.rewrite_type(*member.function_pointer_type);
                }

                owner_.rewrite_initializer(member.initializer.get());
            }

            for (std::unique_ptr<SpecialMemberFunction>& smf : node->special_members) {
                for (Type& parameter : smf->parameters) {
                    owner_.rewrite_type(parameter);
                }

                owner_.rewrite_type(smf->parameter_type);

                for (std::unique_ptr<Expression>& value : smf->parameter_defaults) {
                    owner_.rewrite_expression(value);
                }

                owner_.push_scope();

                if (!smf->parameter_name.empty()) {
                    owner_.declare_name(smf->parameter_name, "object*");
                }

                for (const std::string& name : smf->parameter_names) {
                    if (!name.empty()) {
                        owner_.declare_name(name, "object");
                    }
                }

                owner_.rewrite_statement(smf->body.get());
                owner_.pop_scope();
            }

            return false;
        }

        bool EnterFunctionDefinition(FunctionDefinition* node) override {
            owner_.rewrite_type(node->return_type);

            for (Type& parameter : node->parameters) {
                owner_.rewrite_type(parameter);
            }

            owner_.rewrite_type(node->conversion_target_type);

            for (std::unique_ptr<Expression>& value : node->param_defaults) {
                owner_.rewrite_expression(value);
            }

            owner_.push_scope();

            for (std::size_t i = 0; i < node->param_names.size(); ++i) {
                if (node->param_names[i].empty()) { continue; }

                std::string type_text = i < node->parameters.size()
                    ? node->parameters[i].to_string() : std::string("object");
                owner_.declare_name(node->param_names[i], type_text);
            }

            owner_.rewrite_statement(node->body.get());
            owner_.pop_scope();
            return false;
        }

        bool EnterIfStatement(IfStatement* node) override {
            owner_.rewrite_expression(node->condition);
            owner_.rewrite_statement(node->then_block.get());
            owner_.rewrite_statement(node->else_block.get());
            return false;
        }

        bool EnterForStatement(ForStatement* node) override {
            owner_.push_scope();

            if (node->init) {
                if (auto* vd = dynamic_cast<VariableDeclaration*>(node->init.get())) {
                    owner_.declare_name(vd->name, vd->type.to_string());
                }

                owner_.rewrite_statement(node->init.get());
            }

            owner_.rewrite_expression(node->condition);
            owner_.rewrite_expression(node->step);
            owner_.rewrite_statement(node->body.get());
            owner_.pop_scope();
            return false;
        }

        bool EnterWhileStatement(WhileStatement* node) override {
            owner_.rewrite_expression(node->condition);
            owner_.rewrite_statement(node->body.get());
            return false;
        }

        bool EnterSwitchCaseStatement(SwitchCaseStatement* node) override {
            owner_.rewrite_expression(node->condition);

            for (SwitchCaseStatement::Clause& clause : node->clauses) {
                owner_.rewrite_expression(clause.condition);
                owner_.push_scope();
                owner_.register_statement_aliases(clause.statements);

                for (std::unique_ptr<Statement>& child : clause.statements) {
                    if (auto* vd = dynamic_cast<VariableDeclaration*>(child.get())) {
                        owner_.declare_name(vd->name, vd->type.to_string());
                    } else if (auto* sd = dynamic_cast<StructDefinition*>(child.get())) {
                        owner_.declare_name(sd->name, sd->name);
                    } else if (auto* fd = dynamic_cast<FunctionDefinition*>(child.get())) {
                        owner_.declare_name(fd->name,
                            fd->return_type.to_string() + "(...)");
                    }
                }

                for (std::unique_ptr<Statement>& child : clause.statements) {
                    if (dynamic_cast<TypeAliasDeclaration*>(child.get()) == nullptr) {
                        owner_.rewrite_statement(child.get());
                    }
                }

                owner_.pop_scope();
            }

            return false;
        }

        bool EnterReturnStatement(ReturnStatement* node) override {
            owner_.rewrite_expression(node->value);
            return false;
        }

        bool EnterExpressionStatement(ExpressionStatement* node) override {
            if (node->expr != nullptr) {
                owner_.rewrite_expression(node->expr);
            }
            if (node->has_type_candidate) {
                owner_.rewrite_type(node->type_candidate);
            }
            return false;
        }

        bool EnterDestructStatement(DestructStatement* node) override {
            owner_.rewrite_expression(node->target);
            return false;
        }

        bool EnterAccessNamespaceStatement(AccessNamespaceStatement* node) override {
            if (top_level_entry_ == 0) {
                owner_.handle_access_namespace(node);
            }

            return false;
        }

        bool EnterInstantiationStatement(InstantiationStatement* node) override {
            owner_.rewrite_generic_ref(node->reference);
            return false;
        }

        bool EnterGenericDefinition(GenericDefinition* node) override {
            if (top_level_entry_ == 0) {
                return false;
            }

            owner_.push_scope();

            for (const GenericParameter& param : node->parameters) {
                owner_.declare_name(param.name, "generic parameter");
            }

            for (GenericParameter& param : node->parameters) {
                owner_.rewrite_shared_expression(param.default_value);
            }

            for (std::unique_ptr<TopLevel>& member : node->members) {
                if (member == nullptr) { continue; }

                if (std::string(declaration_kind(member.get())) == "unknown") {
                    continue;
                }

                std::string member_name = declaration_name(member.get());

                if (member_name.empty()) { continue; }

                owner_.declare_name(member_name,
                    declaration_type_text(member.get()));
            }

            for (std::unique_ptr<TopLevel>& member : node->members) {
                owner_.rewrite_top_level(member.get());
            }

            for (std::unique_ptr<Statement>& item : node->compile_time_items) {
                owner_.rewrite_statement(item.get());
            }

            owner_.pop_scope();
            return false;
        }

        bool EnterExternDeclaration(ExternDeclaration* node) override {
            owner_.rewrite_type(node->return_type);

            for (Type& parameter : node->parameters) {
                owner_.rewrite_type(parameter);
            }

            return false;
        }

        bool EnterEmitStatement(EmitStatement* node) override {
            for (std::unique_ptr<Expression>& piece : node->pieces) {
                owner_.rewrite_expression(piece);
            }

            return false;
        }

        bool EnterNamespaceDefinition(NamespaceDefinition*) override {
            return false;
        }

        bool EnterAdditionNamespaceStatement(AdditionNamespaceStatement*) override {
            return false;
        }

        bool EnterConditionDefinition(ConditionDefinition*) override { return false; }

        bool EnterConditionRemoval(ConditionRemoval*) override { return false; }

        bool EnterConditionalBlock(ConditionalBlock*) override { return false; }

        bool EnterTopLevelBlock(TopLevelBlock*) override { return false; }

    private:
        NamespaceLowering& owner_;
        int top_level_entry_ = 0;
    };

    class NamespaceLowering::InitializerRewriter : public AST::AstRewriter {
    public:
        explicit InitializerRewriter(NamespaceLowering& owner) : owner_(owner) {
        }

    protected:
        bool EnterExpressionInitializer(ExpressionInitializer* node) override {
            owner_.rewrite_expression(node->expr);
            return false;
        }

        bool EnterArrayInitializer(ArrayInitializer* node) override {
            for (std::unique_ptr<Initializer>& element : node->elements) {
                owner_.rewrite_initializer(element.get());
            }

            return false;
        }

    private:
        NamespaceLowering& owner_;
    };

    void NamespaceLowering::rewrite_initializer(Initializer* init) {
        if (init == nullptr) { return; }
        if (poisoned_node(init)) { return; }
        PoisonGuard guard(*this, init);

        std::unique_ptr<Initializer> holder(init);
        InitializerRewriter rewriter(*this);
        rewriter.rewrite_initializer(holder);
        holder.release();
    }

    void NamespaceLowering::rewrite_statement(Statement* stmt) {
        if (stmt == nullptr) { return; }
        if (poisoned_node(stmt)) { return; }
        PoisonGuard guard(*this, stmt);
        type_location_hint_ = stmt->location;

        std::unique_ptr<Statement> holder(stmt);
        StatementRewriter rewriter(*this);
        rewriter.rewrite_statement(holder);
        holder.release();
    }

    void NamespaceLowering::rewrite_top_level(TopLevel* node) {
        if (node == nullptr) { return; }
        if (poisoned_node(node)) { return; }
        PoisonGuard guard(*this, node);
        type_location_hint_ = node->location;

        std::unique_ptr<TopLevel> holder(node);
        StatementRewriter rewriter(*this);
        rewriter.rewrite_top_level(holder);
        holder.release();
    }

    void NamespaceLowering::handle_access_namespace(AccessNamespaceStatement* node) {
        const std::vector<std::string>& path = node->path;
        if (path.empty()) { return; }
        if (poisoned_node(node)) { return; }
        PoisonGuard guard(*this, node);
        node->resolved_namespace.clear();
        if (scopes_.empty()) { push_scope(); }
        auto access_order = access_orders_.find(node);
        const std::size_t visible_through = access_order != access_orders_.end()
            ? access_order->second : next_declaration_order_;

        auto import_namespace = [&](const std::string& full) {
            auto found = namespaces_.find(full);
            if (found == namespaces_.end()) { return; }
            const NamespaceInfo& info = found->second;

            for (const auto& kv : info.members) {
                auto member_order = info.member_orders.find(kv.first);
                auto member_addition = info.member_from_addition.find(kv.first);
                auto member_declarations =
                    info.member_declarations.find(kv.first);
                bool guided_addition = false;
                if (member_declarations != info.member_declarations.end()) {
                    for (const TopLevel* declaration :
                        member_declarations->second) {
                        if (declaration != nullptr &&
                            declaration->location.filename !=
                                node->location.filename) {
                            guided_addition = true;
                            break;
                        }
                    }
                }
                if (member_order != info.member_orders.end() &&
                    member_addition != info.member_from_addition.end() &&
                    member_addition->second &&
                    member_order->second > visible_through &&
                    !guided_addition) {
                    continue;
                }

                if (kv.first.rfind("__glt_op_", 0) == 0) {
                    continue;
                }

                if (scopes_.back().declared.count(kv.first) != 0) {
                    auto kind = info.member_kinds.find(kv.first);
                    auto declarations = info.member_declarations.find(kv.first);
                    const bool can_merge = kind != info.member_kinds.end() &&
                        declarations != info.member_declarations.end() &&
                        access_name_can_merge(kv.first, kind->second,
                            declarations->second);
                    if (!can_merge) {
                        report(node->location, ErrorCode::AccessNamespaceNameConflict,
                            std::vector<std::string>{ kv.first });
                    } else if (kind->second == "generic") {
                        auto existing_alias = scopes_.back().aliases.find(kv.first);
                        if (existing_alias != scopes_.back().aliases.end() &&
                            existing_alias->second != kv.second) {
                            report(node->location,
                                ErrorCode::AccessNamespaceNameConflict,
                                std::vector<std::string>{ kv.first });
                        } else {
                            merge_access_generic(kv.first, kv.second);
                        }
                    }
                    continue;
                }

                auto existing_alias = scopes_.back().aliases.find(kv.first);
                if (existing_alias != scopes_.back().aliases.end()) {
                    if (existing_alias->second == kv.second) {
                        continue;
                    }

                    report(node->location, ErrorCode::AccessNamespaceNameConflict,
                        std::vector<std::string>{ kv.first });
                    continue;
                }

                scopes_.back().aliases[kv.first] = kv.second;
            }

            for (const std::string& child : info.child_namespaces) {
                auto child_order = info.child_orders.find(child);
                auto child_addition = info.child_from_addition.find(child);
                if (child_order != info.child_orders.end() &&
                    child_addition != info.child_from_addition.end() &&
                    child_addition->second &&
                    child_order->second > visible_through) {
                    continue;
                }

                if (scopes_.back().declared.count(child) != 0) {
                    report(node->location, ErrorCode::AccessNamespaceNameConflict,
                        std::vector<std::string>{ child });
                    continue;
                }

                const std::string alias = join_path(full, child);
                auto existing_alias = scopes_.back().aliases.find(child);
                if (existing_alias != scopes_.back().aliases.end()) {
                    if (existing_alias->second == alias) {
                        continue;
                    }

                    report(node->location, ErrorCode::AccessNamespaceNameConflict,
                        std::vector<std::string>{ child });
                    continue;
                }

                scopes_.back().aliases[child] = alias;
            }
        };

        auto namespace_target = resolve_namespace_target(namespace_prefix_, path);
        if (namespace_target.has_value()) {
            node->resolved_namespace = internal_name(*namespace_target);
            import_namespace(*namespace_target);
            return;
        }

        if (path.size() >= 2) {
            std::vector<std::string> namespace_parts(path.begin(), path.end() - 1);
            auto namespace_name = resolve_namespace_target(namespace_prefix_,
                namespace_parts);

            if (namespace_name.has_value()) {
                auto info = namespaces_.find(*namespace_name);
                if (info != namespaces_.end()) {
                    auto member = info->second.members.find(path.back());
                    if (member != info->second.members.end()) {
                        auto member_order =
                            info->second.member_orders.find(path.back());
                        auto member_addition =
                            info->second.member_from_addition.find(path.back());
                        auto member_declarations =
                            info->second.member_declarations.find(path.back());
                        bool guided_addition = false;
                        if (member_declarations !=
                            info->second.member_declarations.end()) {
                            for (const TopLevel* declaration :
                                member_declarations->second) {
                                if (declaration != nullptr &&
                                    declaration->location.filename !=
                                        node->location.filename) {
                                    guided_addition = true;
                                    break;
                                }
                            }
                        }
                        if (member_order != info->second.member_orders.end() &&
                            member_addition != info->second.member_from_addition.end() &&
                            member_addition->second &&
                            member_order->second > visible_through &&
                            !guided_addition) {
                            report(node->location,
                                ErrorCode::AccessNamespaceTargetInvalid,
                                std::vector<std::string>{ join_parts(path) });
                            return;
                        }

                        if (scopes_.back().declared.count(path.back()) != 0) {
                            auto kind = info->second.member_kinds.find(path.back());
                            auto declarations =
                                info->second.member_declarations.find(path.back());
                            const bool can_merge =
                                kind != info->second.member_kinds.end() &&
                                declarations != info->second.member_declarations.end() &&
                                access_name_can_merge(path.back(), kind->second,
                                    declarations->second);
                            if (!can_merge) {
                                report(node->location,
                                    ErrorCode::AccessNamespaceNameConflict,
                                    std::vector<std::string>{ path.back() });
                            } else if (kind->second == "generic") {
                                auto existing_alias =
                                    scopes_.back().aliases.find(path.back());
                                if (existing_alias != scopes_.back().aliases.end() &&
                                    existing_alias->second != member->second) {
                                    report(node->location,
                                        ErrorCode::AccessNamespaceNameConflict,
                                        std::vector<std::string>{ path.back() });
                                } else {
                                    merge_access_generic(path.back(), member->second);
                                }
                            }
                            return;
                        }

                        auto existing_alias =
                            scopes_.back().aliases.find(path.back());
                        if (existing_alias != scopes_.back().aliases.end()) {
                            if (existing_alias->second == member->second) {
                                return;
                            }

                            report(node->location,
                                ErrorCode::AccessNamespaceNameConflict,
                                std::vector<std::string>{ path.back() });
                            return;
                        }

                        scopes_.back().aliases[path.back()] = member->second;
                        return;
                    }
                }
            }
        }

        report(node->location, ErrorCode::AccessNamespaceTargetInvalid,
            std::vector<std::string>{ join_parts(path) });
    }

    void NamespaceLowering::rename_namespace_member(TopLevel* node) {
        if (node == nullptr || namespace_prefix_.empty()) { return; }
        std::string name = declaration_name(node);
        if (name.empty()) { return; }
        auto info = namespaces_.find(namespace_prefix_);
        if (info == namespaces_.end()) { return; }
        auto found = info->second.members.find(name);
        if (found == info->second.members.end()) { return; }
        const std::string internal = found->second;

        if (auto* sd = dynamic_cast<StructDefinition*>(node)) { sd->name = internal; return; }
        if (auto* fd = dynamic_cast<FunctionDefinition*>(node)) { fd->name = internal; return; }
        if (auto* vd = dynamic_cast<VariableDeclaration*>(node)) { vd->name = internal; return; }
        if (auto* gd = dynamic_cast<GenericDefinition*>(node)) { gd->name = internal; return; }
        if (auto* ed = dynamic_cast<ExternDeclaration*>(node)) { ed->name = internal; return; }
    }

    void NamespaceLowering::lower_top_levels(
        std::vector<std::unique_ptr<TopLevel>>& nodes,
        std::vector<std::unique_ptr<TopLevel>>& out, bool in_namespace_body) {
        (void)in_namespace_body;

        if (in_namespace_body) {
            register_type_aliases(nodes);
        }

        for (auto& node : nodes) {
            if (dynamic_cast<TypeAliasDeclaration*>(node.get()) != nullptr) {
                out.push_back(std::move(node));
                continue;
            }

            if (auto* nd = dynamic_cast<NamespaceDefinition*>(node.get())) {
                lower_namespace_body(nd, out);
                continue;
            }

            if (auto* ad = dynamic_cast<AdditionNamespaceStatement*>(node.get())) {
                lower_addition_body(ad, out);
                continue;
            }

            if (auto* ac = dynamic_cast<AccessNamespaceStatement*>(node.get())) {
                handle_access_namespace(ac);
                out.push_back(std::move(node));
                continue;
            }

            if (!in_namespace_body) {
                auto* generic = dynamic_cast<GenericDefinition*>(node.get());
                if (generic != nullptr && !scopes_.empty()) {
                    auto merged = scopes_.back().aliases.find(generic->name);
                    if (merged != scopes_.back().aliases.end() &&
                        scopes_.back().merged_generic_names.count(generic->name) != 0) {
                        generic->name = merged->second;
                    }
                }
            }

            if (in_namespace_body && !namespace_prefix_.empty()) {
                rename_namespace_member(node.get());
            }

            rewrite_top_level(node.get());
            out.push_back(std::move(node));
        }
    }

    void NamespaceLowering::lower_namespace_body(NamespaceDefinition* def,
        std::vector<std::unique_ptr<TopLevel>>& out) {
        std::string full = join_path(namespace_prefix_, def->name);
        std::string saved = namespace_prefix_;
        namespace_prefix_ = full;
        push_scope();
        enter_namespace_scope(full);
        lower_top_levels(def->members, out, true);
        pop_scope();
        namespace_prefix_ = saved;
    }

    void NamespaceLowering::lower_addition_body(AdditionNamespaceStatement* def,
        std::vector<std::unique_ptr<TopLevel>>& out) {
        auto resolved = resolve_namespace_target(namespace_prefix_, def->path);
        if (!resolved.has_value()) { return; }
        std::string full = *resolved;
        std::string saved = namespace_prefix_;
        namespace_prefix_ = full;
        push_scope();
        enter_namespace_scope(full);
        lower_top_levels(def->members, out, true);
        pop_scope();
        namespace_prefix_ = saved;
    }

    bool NamespaceLowering::run(AST::Program* program) {
        if (program == nullptr) { return false; }
        program_ = program;
        had_error_ = false;
        poisoned_.clear();
        defer_unresolved_ = true;
        namespaces_.clear();
        source_names_.clear();
        known_struct_names_.clear();
        scopes_.clear();
        namespace_prefix_.clear();
        next_declaration_order_ = 0;
        access_orders_.clear();

        register_builtin_namespace();
        collect_members(program->top_levels, "", false, SourceLocation{});

        push_scope();

        for (auto& node : program->top_levels) {
            if (dynamic_cast<TypeAliasDeclaration*>(node.get()) != nullptr) {
                continue;
            }

            std::string name = declaration_name(node.get());
            if (name.empty()) { continue; }
            declare_name(name, declaration_type_text(node.get()),
                declaration_kind(node.get()), node.get());
        }

        register_type_aliases(program->top_levels);

        std::vector<std::unique_ptr<TopLevel>> out;
        out.reserve(program->top_levels.size());
        lower_top_levels(program->top_levels, out, false);
        program->top_levels = std::move(out);
        return !had_error_;
    }

    bool NamespaceLowering::retry_unresolved(AST::Program* program) {
        if (program == nullptr) { return false; }

        program_ = program;
        defer_unresolved_ = false;

        for (auto& top : program->top_levels) {
            rewrite_top_level(top.get());
        }

        for (auto& statement : program->global_initializers) {
            rewrite_statement(statement.get());
        }

        return !had_error_;
    }

    bool NamespaceLowering::lower_new_top_levels(
        std::vector<std::unique_ptr<AST::TopLevel>>& nodes) {
        return lower_new_top_levels(nodes, std::string());
    }

    bool NamespaceLowering::lower_new_top_levels(
        std::vector<std::unique_ptr<AST::TopLevel>>& nodes,
        const std::string& namespace_context,
        bool register_namespace_members) {
        if (nodes.empty()) { return true; }

        const std::string saved_namespace = namespace_prefix_;
        const bool contextual = !namespace_context.empty();
        if (contextual) {
            namespace_prefix_ = namespace_context;
            push_scope();
            enter_namespace_scope(namespace_context);
        }

        if (scopes_.empty()) { push_scope(); }

        const std::size_t errors_before = diag_.error_count();
        collect_members(nodes,
            register_namespace_members ? namespace_prefix_ : std::string(),
            register_namespace_members, nodes.front()->location);

        for (auto& node : nodes) {
            std::string name = declaration_name(node.get());

            if (name.empty()) { continue; }

            declare_name(name, declaration_type_text(node.get()),
                declaration_kind(node.get()), node.get());
        }

        std::vector<std::unique_ptr<TopLevel>> out;
        out.reserve(nodes.size());
        lower_top_levels(nodes, out, register_namespace_members);
        nodes = std::move(out);

        if (contextual) {
            pop_scope();
            namespace_prefix_ = saved_namespace;
        }

        return diag_.error_count() == errors_before;
    }

    std::string NamespaceLowering::namespace_context_for_generic(
        const std::string& internal_generic_name) const {
        auto source = source_name_for_internal(internal_generic_name);
        if (!source.has_value()) { return std::string(); }
        const std::size_t separator = source->rfind("::");
        if (separator == std::string::npos) { return std::string(); }
        return source->substr(0, separator);
    }

    bool NamespaceLowering::rewrite_new_generated_top_level(AST::TopLevel* node) {
        return rewrite_new_generated_top_level(node, std::string());
    }

    bool NamespaceLowering::rewrite_new_generated_top_level(
        AST::TopLevel* node, const std::string& namespace_context) {
        if (node == nullptr) { return true; }

        const std::string saved_namespace = namespace_prefix_;
        const bool contextual = !namespace_context.empty();
        if (contextual) {
            namespace_prefix_ = namespace_context;
            push_scope();
            enter_namespace_scope(namespace_context);
        }

        const std::size_t errors_before = diag_.error_count();
        rewrite_top_level(node);

        if (contextual) {
            pop_scope();
            namespace_prefix_ = saved_namespace;
        }

        return diag_.error_count() == errors_before;
    }

    bool NamespaceLowering::rewrite_new_generated_statement(AST::Statement* node) {
        if (node == nullptr) { return true; }

        const std::size_t errors_before = diag_.error_count();
        rewrite_statement(node);
        return diag_.error_count() == errors_before;
    }

}
