#include "generic_expander_detail.hpp"

using namespace gallt::AST;

namespace gallt {
    using namespace generic_expander_detail;

    void GenericExpander::collect_generic_definitions() {
        generic_definitions_.clear();
        std::map<std::string, std::vector<GenericDefinition*>> by_name;
        std::set<std::string> non_generic_names;

        for (auto& top : program_->top_levels) {
            if (auto* g = dynamic_cast<GenericDefinition*>(top.get())) {
                by_name[g->name].push_back(g);
            } else if (auto* sd = dynamic_cast<StructDefinition*>(top.get())) {
                non_generic_names.insert(sd->name);
            } else if (auto* fd = dynamic_cast<FunctionDefinition*>(top.get())) {
                non_generic_names.insert(fd->name);
            } else if (auto* ed = dynamic_cast<ExternDeclaration*>(top.get())) {
                non_generic_names.insert(ed->name);
            } else if (auto* vd = dynamic_cast<VariableDeclaration*>(top.get())) {
                non_generic_names.insert(vd->name);
            }
        }
        for (const auto& generic : generated_generic_definitions_) {
            by_name[generic->name].push_back(generic.get());
        }
        if (output_ != nullptr) {
            for (const auto& top : *output_) {
                if (auto* sd = dynamic_cast<StructDefinition*>(top.get())) {
                    non_generic_names.insert(sd->name);
                } else if (auto* fd = dynamic_cast<FunctionDefinition*>(top.get())) {
                    non_generic_names.insert(fd->name);
                } else if (auto* ed = dynamic_cast<ExternDeclaration*>(top.get())) {
                    non_generic_names.insert(ed->name);
                } else if (auto* vd = dynamic_cast<VariableDeclaration*>(top.get())) {
                    non_generic_names.insert(vd->name);
                }
            }
        }

        std::function<bool(const Expression*)> known_declared_constant =
            [&](const Expression* expression) -> bool {
            if (expression == nullptr) { return false; }

            if (auto* primary =
                    dynamic_cast<const PrimaryExpression*>(expression)) {
                if (primary->kind == PrimaryExpression::Kind::Parens) {
                    return known_declared_constant(
                        primary->paren_expr.get());
                }

                std::string name;
                if (primary->kind == PrimaryExpression::Kind::Identifier) {
                    name = primary->identifier;
                } else if (primary->kind ==
                    PrimaryExpression::Kind::NamespaceQualified) {
                    for (const std::string& part :
                        primary->qualified_path) {
                        if (!name.empty()) { name += "::"; }
                        name += part;
                    }
                }

                auto found = variable_defs_.find(name);
                if (found == variable_defs_.end() ||
                    found->second == nullptr) {
                    return false;
                }

                const VariableDeclaration* variable = found->second;
                return variable->type.is_const ||
                    (variable->type.kind == TypeKind::Array &&
                        variable->type.element_type &&
                        variable->type.element_type->is_const);
            }

            return false;
        };

        for (auto& pair : by_name) {
            const std::string& name = pair.first;
            std::vector<GenericDefinition*>& defs = pair.second;
            if (non_generic_names.count(name) != 0) {
                report(defs.front()->location, ErrorCode::RedefinedIdentifier,
                    std::vector<std::string>{ name });
            }
            GenericEntry entry;
            std::vector<GenericDefinition*> before_primary;
            bool has_parameter_shaped = false;

            for (GenericDefinition* def : defs) {
                if (def->parameter_shaped) { has_parameter_shaped = true; }
            }

            for (GenericDefinition* def : defs) {
                for (GenericPatternArg& pattern : def->patterns) {
                    if (!pattern.is_constant || pattern.free_constant ||
                        !pattern.expression) {
                        continue;
                    }

                    GenericArgument argument;
                    argument.is_type = false;
                    argument.expression = pattern.expression;
                    argument.text = AST::expression_text(
                        pattern.expression.get());
                    argument.source_text = argument.text;
                    ConstantValue value;
                    const AST::Type* target =
                        pattern.constant_type.kind == TypeKind::Void
                        ? nullptr : &pattern.constant_type;
                    if (!resolve_constant_argument(argument, nullptr,
                        target, value)) {
                        if (known_declared_constant(
                                pattern.expression.get())) {
                            deferred_constant_patterns_.insert(&pattern);
                            continue;
                        }
                        report(def->location,
                            ErrorCode::GenericConstantPatternNotConstant,
                            std::vector<std::string>{ argument.text });
                        continue;
                    }
                    if (target != nullptr &&
                        !convert_constant(value, *target)) {
                        report(def->location,
                            ErrorCode::GenericConstantPatternNotConstant,
                            std::vector<std::string>{ argument.text });
                        continue;
                    }

                    pattern.constant_type = value.type;
                    pattern.normalized_constant = value.canonical();
                    pattern.string_constant = value.is_string;
                    pattern.string_value = value.string_value;
                    pattern.float_constant = value.is_float;
                    pattern.float_value = value.float_value;
                    pattern.int_value = value.int_value;
                }

                std::set<std::string> seen_params;

                for (const GenericParameter& p : def->parameters) {
                    if (!seen_params.insert(p.name).second) {
                        report(def->location, ErrorCode::GenericParameterRedefined, std::vector<std::string>{ p.name });
                    }
                }

                for (const GenericParameter& p : def->parameters) {
                    if (!p.is_type && !p.constant_type_is_parameter &&
                        !non_type_parameter_type_allowed(p.constant_type)) {
                        report(def->location,
                            ErrorCode::GenericConstraintInvalid,
                            std::vector<std::string>{
                                p.constant_type.to_string() });
                    }

                    if (p.is_type && p.constraint.kind == GenericConstraint::Kind::Types) {

                        for (const Type& t : p.constraint.types) {
                            if (!t.is_struct_or_union()) { continue; }
                            if (t.generic_ref) { continue; }
                            if (!Type::is_builtin_name(t.struct_name) &&
                                struct_defs_.find(t.struct_name) == struct_defs_.end()) {
                                report(def->location, ErrorCode::GenericConstraintInvalid, std::vector<std::string>{ p.constraint.to_string() });
                            }
                        }
                    }
                }

                if (!def->parameter_shaped) {
                    std::map<std::string, std::string> structure;
                    std::function<std::string(const Type&)> structure_of =
                        [&](const Type& t) -> std::string {
                        switch (t.kind) {
                        case TypeKind::Struct:
                        case TypeKind::Union:
                            if (!Type::is_builtin_name(t.struct_name) &&
                                struct_defs_.find(t.struct_name) == struct_defs_.end()) {
                                return "T";
                            }
                            return "S:" + t.struct_name;
                        case TypeKind::Pointer:
                            return "P(" + (t.pointee_type ? structure_of(*t.pointee_type)
                                                          : std::string("?")) + ")";
                        case TypeKind::Array:
                            return "A(" + (t.element_type ? structure_of(*t.element_type)
                                                          : std::string("?")) + ")";
                        default:
                            return t.to_string();
                        }
                    };
                    std::function<void(const Type&)> scan = [&](const Type& t) {
                        switch (t.kind) {
                        case TypeKind::Struct:
                        case TypeKind::Union:
                            if (t.generic_ref) {
                                for (const GenericArgument& argument :
                                    t.generic_ref->arguments) {
                                    if (argument.is_type) {
                                        scan(argument.type);
                                    }
                                }
                                return;
                            }
                            if (!Type::is_builtin_name(t.struct_name) &&
                                struct_defs_.find(t.struct_name) == struct_defs_.end()) {
                                auto found = structure.find(t.struct_name);
                                if (found == structure.end()) {
                                    structure[t.struct_name] = "T";
                                }
                            }
                            return;
                        case TypeKind::Pointer:
                            if (t.pointee_type) { scan(*t.pointee_type); }
                            return;
                        case TypeKind::Array:
                            if (t.element_type) { scan(*t.element_type); }
                            return;
                        default:
                            return;
                        }
                    };

                    for (const GenericPatternArg& pattern : def->patterns) {
                        if (!pattern.is_constant) { scan(pattern.type); }
                    }
                    std::map<std::string, std::string> full_structure;
                    std::function<void(const Type&)> verify = [&](const Type& t) {
                        if (t.is_struct_or_union() && t.generic_ref) {
                            for (const GenericArgument& argument :
                                t.generic_ref->arguments) {
                                if (argument.is_type) {
                                    verify(argument.type);
                                }
                            }
                            return;
                        }
                        if (t.is_struct_or_union() &&
                            !t.generic_ref &&
                            !Type::is_builtin_name(t.struct_name) &&
                            struct_defs_.find(t.struct_name) == struct_defs_.end()) {
                            std::string shape = structure_of(t);
                            auto found = full_structure.find(t.struct_name);
                            if (found == full_structure.end()) {
                                full_structure[t.struct_name] = shape;
                            } else if (found->second != shape) {
                                report(def->location,
                                    ErrorCode::GenericFreeIdentifierConflict, std::vector<std::string>{ t.struct_name });
                            }
                            return;
                        }
                        if (t.kind == TypeKind::Pointer && t.pointee_type) {
                            if (t.pointee_type->is_struct_or_union() &&
                                !t.pointee_type->generic_ref &&
                                !Type::is_builtin_name(t.pointee_type->struct_name) &&
                                struct_defs_.find(t.pointee_type->struct_name) == struct_defs_.end()) {
                                const std::string& n = t.pointee_type->struct_name;
                                auto found = full_structure.find(n);
                                if (found == full_structure.end()) {
                                    full_structure[n] = "P(T)";
                                } else if (found->second != "P(T)") {
                                    report(def->location,
                                        ErrorCode::GenericFreeIdentifierConflict, std::vector<std::string>{ n });
                                }
                                return;
                            }
                            verify(*t.pointee_type);
                            return;
                        }
                        if (t.kind == TypeKind::Array && t.element_type) {
                            if (t.element_type->is_struct_or_union() &&
                                !t.element_type->generic_ref &&
                                !Type::is_builtin_name(t.element_type->struct_name) &&
                                struct_defs_.find(t.element_type->struct_name) == struct_defs_.end()) {
                                const std::string& n = t.element_type->struct_name;
                                auto found = full_structure.find(n);
                                if (found == full_structure.end()) {
                                    full_structure[n] = "A(T)";
                                } else if (found->second != "A(T)") {
                                    report(def->location,
                                        ErrorCode::GenericFreeIdentifierConflict, std::vector<std::string>{ n });
                                }
                                return;
                            }
                            verify(*t.element_type);
                            return;
                        }
                    };

                    for (const GenericPatternArg& pattern : def->patterns) {
                        if (!pattern.is_constant) { verify(pattern.type); }
                    }
                }

                std::set<std::string> struct_member_names;
                std::set<std::string> function_member_names;
                std::set<std::string> value_member_names;
                std::set<std::string> function_signatures;

                for (auto& member : def->members) {
                    std::string member_name;

                    if (auto* sd = dynamic_cast<StructDefinition*>(member.get())) {
                        member_name = sd->name;
                        if (!struct_member_names.insert(member_name).second ||
                            function_member_names.count(member_name) != 0) {
                            report(def->location, ErrorCode::RedefinedFunction,
                                std::vector<std::string>{ member_name });
                        } else if (value_member_names.count(member_name) != 0) {
                            report(def->location, ErrorCode::RedefinedIdentifier,
                                std::vector<std::string>{ member_name });
                        }
                    } else if (auto* fd = dynamic_cast<FunctionDefinition*>(member.get())) {
                        member_name = fd->name;
                        std::string signature = member_name + "(";
                        for (const Type& p : fd->parameters) {
                            signature += p.to_string();
                            signature += ",";
                        }
                        signature += ")";
                        function_member_names.insert(member_name);
                        if (struct_member_names.count(member_name) != 0 ||
                            !function_signatures.insert(signature).second) {
                            report(def->location, ErrorCode::RedefinedFunction,
                                std::vector<std::string>{ member_name });
                        } else if (value_member_names.count(member_name) != 0) {
                            report(def->location, ErrorCode::RedefinedIdentifier,
                                std::vector<std::string>{ member_name });
                        }
                    } else if (auto* vd = dynamic_cast<VariableDeclaration*>(member.get())) {
                        member_name = vd->name;
                        if (struct_member_names.count(member_name) != 0 ||
                            function_member_names.count(member_name) != 0 ||
                            !value_member_names.insert(member_name).second) {
                            report(def->location, ErrorCode::RedefinedIdentifier,
                                std::vector<std::string>{ member_name });
                        }
                    }

                    if (member_name.empty()) { continue; }

                    for (const GenericParameter& p : def->parameters) {
                        if (p.name == member_name) {
                            report(def->location, ErrorCode::GenericMemberNameConflictsParameter, std::vector<std::string>{ member_name, p.name });
                        }
                    }
                }

                if (def->parameter_shaped && entry.primary == nullptr) {
                    entry.primary = def;
                } else if (def->parameter_shaped) {
                    bool same_shape = false;
                    if (entry.primary != nullptr) {
                        auto known_type = [&](std::string_view candidate) {
                            return struct_defs_.find(
                                std::string(candidate)) !=
                                struct_defs_.end();
                        };
                        std::vector<GenericPatternArg> primary_patterns =
                            entry.primary->patterns.empty()
                            ? generic_pattern::parameters_as_free_patterns(
                                *entry.primary)
                            : entry.primary->patterns;
                        std::vector<GenericPatternArg> def_patterns = def->patterns;
                        if (def_patterns.empty() && !def->parameters.empty()) {
                            def_patterns =
                                generic_pattern::parameters_as_free_patterns(
                                    *def);
                        }
                        if (!primary_patterns.empty() &&
                            primary_patterns.size() == def_patterns.size()) {
                            same_shape = true;
                            for (std::size_t i = 0; i < def_patterns.size(); ++i) {
                                if (generic_pattern::declaration_shape_signature(
                                        primary_patterns[i], known_type) !=
                                    generic_pattern::declaration_shape_signature(
                                        def_patterns[i], known_type)) {
                                    same_shape = false;
                                    break;
                                }
                            }
                        }
                    }
                    if (same_shape) {
                        report(def->location, ErrorCode::GenericPrimaryRedefined,
                            std::vector<std::string>{ name });
                        continue;
                    }
                    if (def->patterns.empty()) {
                        def->patterns =
                            generic_pattern::parameters_as_free_patterns(
                                *def);
                    }
                    if (duplicate_pattern_signature(entry, def)) {
                        report(def->location, ErrorCode::GenericPrimaryRedefined, std::vector<std::string>{ name });
                    } else {
                        entry.specializations.push_back(def);
                    }
                } else if (entry.primary == nullptr) {
                    before_primary.push_back(def);
                } else {
                    if (duplicate_pattern_signature(entry, def)) {
                        report(def->location, ErrorCode::GenericPrimaryRedefined, std::vector<std::string>{ name });
                    } else {
                        entry.specializations.push_back(def);
                    }
                }
            }
            if (entry.primary == nullptr) {
                if (!before_primary.empty()) {
                    if (has_parameter_shaped) {
                        for (GenericDefinition* def : before_primary) {
                            report(def->location, ErrorCode::GenericSpecializationBeforePrimary, std::vector<std::string>{ def->name, name });
                        }
                    } else {
                        report(before_primary.front()->location,
                            ErrorCode::GenericSpecializationWithoutPrimary, std::vector<std::string>{ name });
                    }
                }
            } else {
                for (GenericDefinition* def : before_primary) {
                    report(def->location, ErrorCode::GenericSpecializationBeforePrimary, std::vector<std::string>{ def->name, name });
                }
            }
            generic_definitions_[name] = std::move(entry);
        }
    }

    bool GenericExpander::register_generated_generic_definition(
        std::unique_ptr<GenericDefinition> definition) {
        if (definition == nullptr) { return true; }

        const std::size_t errors_before = diag_.error_count();
        const std::string name = definition->name;
        generated_generic_definitions_.push_back(std::move(definition));
        declare_name(name);
        collect_generic_definitions();
        return diag_.error_count() == errors_before;
    }

    void GenericExpander::finalize_deferred_constant_patterns() {
        for (auto& entry_pair : generic_definitions_) {
            GenericEntry& entry = entry_pair.second;
            if (entry.primary == nullptr) { continue; }

            auto resolve_definition =
                [&](GenericDefinition* definition) {
                for (std::size_t i = 0;
                    i < definition->patterns.size() &&
                    i < entry.primary->parameters.size(); ++i) {
                    GenericPatternArg& pattern = definition->patterns[i];
                    if (deferred_constant_patterns_.count(&pattern) == 0) {
                        continue;
                    }

                    deferred_constant_patterns_.erase(&pattern);
                    if (resolve_pattern_constant(
                            entry.primary->parameters[i], pattern)) {
                        continue;
                    }

                    const std::string text = pattern.expression
                        ? AST::expression_text(pattern.expression.get())
                        : pattern.text;
                    report(definition->location,
                        ErrorCode::GenericConstantPatternNotConstant,
                        std::vector<std::string>{ text });
                }
            };

            resolve_definition(entry.primary);
            for (GenericDefinition* specialization :
                entry.specializations) {
                resolve_definition(specialization);
            }
        }
    }

    void GenericExpander::collect_declarations() {
        std::function<void(
            const std::vector<std::unique_ptr<TopLevel>>&,
            const std::string&)> scan_top;
        scan_top = [&](const std::vector<std::unique_ptr<TopLevel>>& nodes,
            const std::string& prefix) {
            for (const auto& top : nodes) {
                if (auto* sd = dynamic_cast<StructDefinition*>(top.get())) {
                    struct_defs_[prefix + sd->name] = sd;
                    if (prefix.empty()) {
                        declare_name(sd->name);
                    }
                } else if (auto* fd =
                    dynamic_cast<FunctionDefinition*>(top.get())) {
                    func_defs_[prefix + fd->name].push_back(fd);
                    register_operator_definition(fd);
                    if (prefix.empty()) {
                        declare_name(fd->name);
                    }
                } else if (auto* ed =
                    dynamic_cast<ExternDeclaration*>(top.get())) {
                    extern_defs_[prefix + ed->name] = ed;
                    if (prefix.empty()) {
                        declare_name(ed->name);
                    }
                } else if (auto* vd =
                    dynamic_cast<VariableDeclaration*>(top.get())) {
                    variable_defs_[prefix + vd->name] = vd;
                    if (prefix.empty()) {
                        declare_name(vd->name);
                    }
                } else if (auto* g =
                    dynamic_cast<GenericDefinition*>(top.get())) {
                    if (prefix.empty()) {
                        declare_name(g->name);
                    }
                } else if (auto* ta =
                    dynamic_cast<TypeAliasDeclaration*>(top.get())) {
                    if (prefix.empty()) {
                        declare_name(ta->name);
                    }
                } else if (auto* ns =
                    dynamic_cast<NamespaceDefinition*>(top.get())) {
                    scan_top(ns->members, prefix + ns->name + "::");
                } else if (auto* addition =
                    dynamic_cast<AdditionNamespaceStatement*>(top.get())) {
                    std::string path;
                    for (const std::string& part : addition->path) {
                        path += part + "::";
                    }
                    scan_top(addition->members, prefix + path);
                }
            }
        };
        scan_top(program_->top_levels, std::string());
    }

    void GenericExpander::register_function_definition(
        FunctionDefinition* function) {
        if (function == nullptr) { return; }

        std::vector<FunctionDefinition*>& candidates =
            func_defs_[function->name];
        if (std::find(candidates.begin(), candidates.end(), function) ==
            candidates.end()) {
            candidates.push_back(function);
        }

        register_operator_definition(function);
    }

}
