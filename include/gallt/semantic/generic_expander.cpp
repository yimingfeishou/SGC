#include "generic_expander.hpp"
#include "../parser/ast_visitor.hpp"
#include "diagnosed_registry.hpp"
#include "generic_expander_detail.hpp"
#include "constant_folding.hpp"
#include "../lexer/lexer.hpp"
#include "../pal/platform.hpp"
#include "../parser/parser.hpp"
#include <iostream>
#include <algorithm>
#include <cstdlib>
#include <cstdio>
#include <functional>
#include <map>
#include <set>

using namespace gallt::AST;

namespace gallt {
    using namespace generic_expander_detail;

    namespace {

        bool definition_is_after_use(const SourceLocation& definition,
            const SourceLocation& use) {
            if (!definition.is_valid() || !use.is_valid()) {
                return false;
            }

            if (definition.filename != use.filename) {
                return false;
            }

            return definition.line > use.line ||
                (definition.line == use.line && definition.column > use.column);
        }

        std::string instantiation_request_key(const GenericRef& ref) {
            return ref.mangle() + (ref.member_scope_access
                ? "$access" : "$qualified");
        }

    }

    class EmitGeneratedValidator : public AST::AstVisitor {
    public:
        void set_root(const Node* node) { root_ = node; }
        const Node* violation() const { return violation_; }
        ErrorCode error_code() const { return error_code_; }

    protected:
        bool EnterGuideStatement(const GuideStatement* node) override {
            return reject(node, ErrorCode::EmitBlockNotExpandable);
        }

        bool EnterClibStatement(const ClibStatement* node) override {
            return reject(node, ErrorCode::EmitBlockNotExpandable);
        }

        bool EnterInstantiationStatement(const InstantiationStatement* node) override {
            return true;
        }

        bool EnterConditionDefinition(const ConditionDefinition* node) override {
            return reject(node, ErrorCode::CompileTimeConditionOutsideGenericBlock);
        }

        bool EnterConditionRemoval(const ConditionRemoval* node) override {
            return reject(node, ErrorCode::CompileTimeConditionOutsideGenericBlock);
        }

        bool EnterConditionalBlock(const ConditionalBlock* node) override {
            return reject(node, ErrorCode::CompileTimeConditionOutsideGenericBlock);
        }

        bool EnterIfStatement(const IfStatement* node) override {
            if (node->is_compile_time) {
                return reject(node, ErrorCode::CompileTimeConditionOutsideGenericBlock);
            }

            return true;
        }

        bool EnterForStatement(const ForStatement* node) override {
            if (node->is_compile_time) {
                return reject(node, ErrorCode::CompileTimeConditionOutsideGenericBlock);
            }

            return true;
        }

        bool EnterBreakStatement(const BreakStatement* node) override {
            if (node->is_compile_time) {
                return reject(node, ErrorCode::CompileTimeConditionOutsideGenericBlock);
            }

            return true;
        }

        bool EnterContinueStatement(const ContinueStatement* node) override {
            if (node->is_compile_time) {
                return reject(node, ErrorCode::CompileTimeConditionOutsideGenericBlock);
            }

            return true;
        }

        bool EnterFunctionDefinition(const FunctionDefinition* node) override {
            if (node->name == "main") {
                return reject(node, ErrorCode::EmitBlockNotExpandable);
            }

            return true;
        }

        bool EnterPrimaryExpression(const PrimaryExpression* node) override {
            return true;
        }

        bool EnterType(const Type& type) override {
            return true;
        }

    private:
        bool reject(const Node* node, ErrorCode code) {
            if (violation_ == nullptr) {
                violation_ = node != nullptr ? node : root_;
                error_code_ = code;
            }

            stop();
            return false;
        }

        const Node* violation_ = nullptr;
        const Node* root_ = nullptr;
        ErrorCode error_code_ = ErrorCode::EmitBlockNotExpandable;
    };

    GenericExpander::GenericExpander(DiagnosticEngine& diag, NamespaceLowering& namespaces,
        std::optional<std::uint64_t> instantiation_depth,
        std::optional<std::uint64_t> constexpr_max_steps,
        std::optional<std::uint64_t> constexpr_max_integer_exponent)
        : diag_(diag)
        , namespaces_(namespaces) {
        if (instantiation_depth.has_value() && *instantiation_depth > 0) {
            instantiation_depth_limit_ =
                static_cast<std::size_t>(*instantiation_depth);
        }

        if (constexpr_max_steps.has_value() && *constexpr_max_steps > 0) {
            constexpr_max_steps_ =
                static_cast<std::size_t>(*constexpr_max_steps);
        }

        if (constexpr_max_integer_exponent.has_value() &&
            *constexpr_max_integer_exponent > 0) {
            constexpr_max_integer_exponent_ =
                *constexpr_max_integer_exponent;
        }
    }

    GenericExpander::InstantiationDepthGuard::InstantiationDepthGuard(
        GenericExpander& pass, SourceLocation loc)
        : pass_(pass), ok_(pass.enter_instantiation(loc)) {}

    GenericExpander::InstantiationDepthGuard::~InstantiationDepthGuard() {
        pass_.leave_instantiation();
    }

    bool GenericExpander::enter_instantiation(SourceLocation loc) {
        ++instantiation_depth_;

        if (stack_probe_triggered_) { return false; }

        if (instantiation_depth_ > instantiation_depth_limit_) {
            if (!instantiation_depth_reported_) {
                instantiation_depth_reported_ = true;
                report(loc, ErrorCode::InstantiationDepthTooDeep,
                    std::vector<std::string>{
                        std::to_string(instantiation_depth_limit_),
                        std::to_string(instantiation_depth_) });
            }

            return false;
        }

        if (!pal::stack_headroom_available(instantiation_stack_reserve())) {
            stack_probe_triggered_ = true;
            std::cerr
                << "sgc: generic instantiation depth is too deep, total recursion depth '"
                << instantiation_depth_ << "'\n";
            return false;
        }

        return true;
    }

    std::size_t GenericExpander::instantiation_stack_reserve() const {
        const std::size_t total = pal::stack_total_bytes();

        if (total == pal::kStackHeadroomUnknown) {
            return kInstantiationStackDefaultReserve;
        }

        const std::size_t scaled = total / kInstantiationStackReserveDivisor;

        return scaled < kInstantiationStackMinimumReserve
            ? kInstantiationStackMinimumReserve : scaled;
    }

    void GenericExpander::leave_instantiation() {
        if (instantiation_depth_ > 0) { --instantiation_depth_; }
    }

    GenericExpander::PoisonGuard::PoisonGuard(GenericExpander& pass,
        const AST::Node* node)
        : pass_(pass), node_(node), errors_(pass.diag_.error_count()) {}

    GenericExpander::PoisonGuard::~PoisonGuard() {
        if (node_ != nullptr && pass_.diag_.error_count() != errors_) {
            pass_.poison_node(node_);
        }
    }

    void GenericExpander::report(SourceLocation loc, ErrorCode code,
        const std::vector<std::string>& values) {
        if (!diagnosed_registry::reported_by_earlier_stage(diag_, loc,
            SemanticStage::GenericExpansion)) {
            diag_.report_error_template(loc, code, values);
        }

        diagnosed_registry::record(diag_, loc, SemanticStage::GenericExpansion);
        had_error_ = true;
    }

    void GenericExpander::report(SourceLocation loc, ErrorCode code, const std::string& message) {
        if (!diagnosed_registry::reported_by_earlier_stage(diag_, loc,
            SemanticStage::GenericExpansion)) {
            diag_.report_error(loc, code, message);
        }

        diagnosed_registry::record(diag_, loc, SemanticStage::GenericExpansion);
        had_error_ = true;
    }

    void GenericExpander::push_scope() {
        declared_scopes_.emplace_back();
        short_scopes_.emplace_back();
        instance_scopes_.emplace_back();
    }

    void GenericExpander::pop_scope() {
        declared_scopes_.pop_back();
        short_scopes_.pop_back();
        instance_scopes_.pop_back();
    }

    void GenericExpander::declare_name(const std::string& name) {
        if (!declared_scopes_.empty()) {
            declared_scopes_.back().insert(name);
        }
    }

    bool GenericExpander::name_declared_in_current_scope(const std::string& name) const {
        if (declared_scopes_.empty()) { return false; }
        return declared_scopes_.back().count(name) != 0;
    }

    const GenericExpander::ShortBinding*
        GenericExpander::lookup_short_binding(const std::string& name) const {
        const std::size_t depth_count =
            std::min(short_scopes_.size(), declared_scopes_.size());

        for (std::size_t depth = depth_count; depth > 0; --depth) {
            const auto& shorts = short_scopes_[depth - 1];
            auto found = shorts.find(name);

            if (found != shorts.end()) {
                return &found->second;
            }

            if (declared_scopes_[depth - 1].count(name) != 0) {
                break;
            }
        }

        return nullptr;
    }

    bool GenericExpander::resolve_short_constant_argument(
        AST::GenericArgument& arg, SourceLocation loc) {
        if (!arg.is_ambiguous_name) { return false; }

        const std::string name = arg.type.is_struct_or_union()
            ? arg.type.struct_name : arg.text;
        const ShortBinding* binding = lookup_short_binding(name);

        if (binding == nullptr || binding->is_type) { return false; }

        if (binding->ambiguous) {
            report(loc,
                ErrorCode::GenericShortNameAmbiguous,
                std::vector<std::string>{ name });
        }

        auto found = constant_member_values_.find(binding->target);
        if (found == constant_member_values_.end()) { return false; }

        ConstantValue value = constant_from_constexpr(found->second);
        arg.is_type = false;
        arg.is_ambiguous_name = false;
        arg.expression.reset();
        arg.expression_constant = false;
        arg.constant_actual_type = value.type;
        arg.normalized_constant = value.canonical();
        arg.is_string_constant = value.is_string;
        arg.string_constant = value.string_value;
        arg.float_constant = value.is_float;
        arg.float_value = value.float_value;
        arg.int_value = value.int_value;
        arg.text = arg.normalize();
        return true;
    }

    void GenericExpander::register_short_name(const std::string& name,
        const ShortBinding& binding, SourceLocation loc) {
        if (short_scopes_.empty()) { return; }
        auto& shorts = short_scopes_.back();
        auto it = shorts.find(name);

        if (it != shorts.end()) {
            if (it->second.instance == binding.instance) {
                return;
            }

            if (it->second.target != binding.target ||
                it->second.is_type != binding.is_type) {
                it->second.ambiguous = true;
            }
            return;
        }

        if (name_declared_in_current_scope(name)) {
            report(loc, ErrorCode::GenericShortNameConflict, std::vector<std::string>{ name });
            return;
        }
        shorts[name] = binding;
        declare_name(name);
    }

    void GenericExpander::add_top_level(std::unique_ptr<TopLevel> node) {
        if (output_ != nullptr) {
            output_->push_back(std::move(node));
        } else {
            program_->top_levels.push_back(std::move(node));
        }
    }

    std::string GenericExpander::instance_identity(const GenericRef& ref,
        const GenericDefinition* definition) const {
        GenericRef key_ref = ref;
        key_ref.member.clear();
        std::string out = key_ref.mangle();
        auto entry = generic_definitions_.find(key_ref.generic_name);
        const GenericDefinition* primary = entry == generic_definitions_.end()
            ? nullptr : entry->second.primary;
        if (definition == nullptr || definition == primary) {
            return out;
        }
        out += "_S";

        auto known_type = [&](std::string_view candidate) {
            const std::string name(candidate);
            const ShortBinding* binding = lookup_short_binding(name);
            return struct_defs_.find(name) != struct_defs_.end() ||
                (binding != nullptr && binding->is_type);
        };

        std::vector<GenericPatternArg> patterns = definition->patterns;
        if (patterns.empty()) {
            patterns = generic_pattern::parameters_as_free_patterns(
                *definition);
        }

        for (const GenericPatternArg& pattern : patterns) {
            const std::string signature =
                generic_pattern::pattern_signature(pattern, known_type);
            out += "$";
            for (unsigned char c : signature) {
                if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                    (c >= '0' && c <= '9')) {
                    out += static_cast<char>(c);
                } else {
                    char buffer[8];
                    std::snprintf(buffer, sizeof(buffer), "_%02X",
                        static_cast<unsigned>(c));
                    out += buffer;
                }
            }
        }
        return out;
    }

    std::optional<std::string> GenericExpander::ensure_instantiation(const GenericRef& source_ref,
        bool whole_block, GenericRef* resolved_ref) {
        InstantiationDepthGuard depth_guard(*this, source_ref.location);

        if (!depth_guard.ok()) { return std::nullopt; }

        GenericRef ref = source_ref;
        auto entry_it = generic_definitions_.find(ref.generic_name);
        if (entry_it == generic_definitions_.end()) {
            report(ref.location, ErrorCode::GenericUndefined, std::vector<std::string>{ ref.generic_name });
            return std::nullopt;
        }

        GenericEntry entry = entry_it->second;
        if (entry.primary == nullptr) {
            report(ref.location, ErrorCode::GenericNoMatch, std::vector<std::string>{ ref.generic_name, arguments_text(ref) });
            return std::nullopt;
        }

        const std::size_t parameter_count = entry.primary->parameters.size();
        const bool trailer_is_pack = parameter_count > 0 &&
            entry.primary->parameters.back().is_pack;
        const std::size_t fixed_parameter_count = trailer_is_pack
            ? parameter_count - 1 : parameter_count;
        if (!trailer_is_pack &&
            ref.arguments.size() > parameter_count) {
            report(ref.location, ErrorCode::GenericArgCountMismatch,
                std::vector<std::string>{ ref.generic_name,
                    arguments_text(ref), std::to_string(parameter_count),
                    std::to_string(ref.arguments.size()) });
            return std::nullopt;
        }

        for (std::size_t i = ref.arguments.size();
            i < fixed_parameter_count; ++i) {
            const GenericParameter& parameter = entry.primary->parameters[i];

            if (parameter.is_type && !parameter.has_default_type) {
                report(ref.location, ErrorCode::GenericArgCountMismatch,
                    std::vector<std::string>{ ref.generic_name,
                        arguments_text(ref), std::to_string(fixed_parameter_count),
                        std::to_string(ref.arguments.size()) });
                return std::nullopt;
            }

            if (!parameter.is_type && !parameter.default_value) {
                report(ref.location, ErrorCode::GenericArgCountMismatch,
                    std::vector<std::string>{ ref.generic_name,
                        arguments_text(ref), std::to_string(fixed_parameter_count),
                        std::to_string(ref.arguments.size()) });
                return std::nullopt;
            }

            GenericArgument argument;
            argument.is_defaulted = true;
            if (parameter.is_type) {
                argument.is_type = true;
                argument.type = parameter.default_type;
                argument.text = argument.type.to_string();
                argument.source_text = argument.type.to_source_string();
            } else {
                argument.is_type = false;
                argument.expression = parameter.default_value;
                argument.text = AST::expression_text(parameter.default_value.get());
                argument.source_text = argument.text;
            }
            ref.arguments.push_back(std::move(argument));
        }

        std::size_t expected = fixed_parameter_count;
        if ((!trailer_is_pack && ref.arguments.size() != expected) ||
            (trailer_is_pack && ref.arguments.size() < expected)) {
            report(ref.location, ErrorCode::GenericArgCountMismatch, std::vector<std::string>{ ref.generic_name, arguments_text(ref),
                  std::to_string(expected), std::to_string(ref.arguments.size()) });
            return std::nullopt;
        }

        Substitution primary_sub;
        auto parameter_value_type = [&](const GenericParameter& parameter,
            Type& declared, Type& value_type) -> bool {
            if (parameter.array_size_expr) {
                ConstantValue length;
                if (!evaluate_constant_with_members(
                    parameter.array_size_expr.get(), primary_sub, length) ||
                    length.is_float || length.is_string ||
                    length.int_value < 0) {
                    report(ref.location,
                        ErrorCode::GenericNonTypeArgTypeMismatch,
                        std::vector<std::string>{ declared.to_string(),
                            std::string("<non-constant array size>") });
                    return false;
                }
                declared.array_size =
                    static_cast<std::size_t>(length.int_value);
            }

            if (declared.kind == TypeKind::Array) {
                if (!declared.element_type ||
                    !declared.array_size.has_value()) {
                    report(ref.location,
                        ErrorCode::GenericNonTypeArgTypeMismatch,
                        std::vector<std::string>{ declared.to_string(),
                            std::string("<incomplete array>") });
                    return false;
                }
                value_type = Type::make_pointer(
                    std::make_shared<Type>(*declared.element_type));
            } else {
                value_type = declared;
            }

            if (!non_type_parameter_type_allowed(value_type)) {
                report(ref.location, ErrorCode::GenericConstraintInvalid,
                    std::vector<std::string>{ value_type.to_string() });
                return false;
            }
            return true;
        };
        auto resolve_parameter_type = [&](const GenericParameter& parameter,
            Type& target) -> bool {
            target = parameter.constant_type;
            if (!parameter.constant_type_is_parameter) {
                return true;
            }

            Type substituted = Type::make_void();
            if (!substitute_type(parameter.constant_type, primary_sub,
                substituted)) {
                report(ref.location,
                    ErrorCode::GenericNonTypeArgTypeMismatch,
                    std::vector<std::string>{
                        parameter.constant_type_parameter,
                        parameter.constant_type.to_string() });
                return false;
            }
            target = std::move(substituted);
            return true;
        };

        for (std::size_t i = 0; i < expected; ++i) {
            const GenericParameter& param = entry.primary->parameters[i];
            GenericArgument& arg = ref.arguments[i];

            resolve_short_constant_argument(arg, ref.location);

            if (param.is_type) {
                if (!arg.is_type) {
                    report(ref.location, ErrorCode::GenericNonTypeArgTypeMismatch, std::vector<std::string>{ param.name, arg.normalize() });
                    return std::nullopt;
                }

                Type resolved_arg = arg.type;
                if (arg.is_defaulted) {
                    Type substituted = Type::make_void();
                    if (!substitute_type(arg.type, primary_sub, substituted)) {
                        return std::nullopt;
                    }
                    resolved_arg = std::move(substituted);
                }
                resolve_type(resolved_arg, ref.location);

                if (!constraint_satisfied(param.constraint, resolved_arg)) {
                    report(ref.location, ErrorCode::GenericConstraintViolated, std::vector<std::string>{ ref.generic_name, arguments_text(ref),
                          std::to_string(i + 1), param.constraint.to_string(),
                          resolved_arg.to_string() });
                    return std::nullopt;
                }

                arg.type = resolved_arg;
                arg.text = arg.type.to_string();
                primary_sub.types[param.name] = std::move(resolved_arg);
            } else {
                if (arg.is_type) {
                    if (arg.expression != nullptr) {
                        ConstantValue value;
                        Type target;
                        if (!resolve_parameter_type(param, target)) {
                            return std::nullopt;
                        }
                        Type value_type;
                        if (!parameter_value_type(param, target,
                            value_type)) {
                            return std::nullopt;
                        }
                        if (resolve_constant_argument(arg, &primary_sub,
                            &target, value)) {
                            const AST::Type actual_type = value.type;
                            const std::string normalized =
                                value.canonical();
                            if (!convert_constant(value, value_type)) {
                                report(ref.location,
                                    ErrorCode::GenericNonTypeArgTypeMismatch,
                                    std::vector<std::string>{
                                        value_type.to_string(),
                                        value.type.to_string() });
                                return std::nullopt;
                            }
                            ref.arguments[i].constant_actual_type =
                                actual_type;
                            ref.arguments[i].normalized_constant =
                                normalized;
                            primary_sub.constants[param.name] = value;
                            primary_sub.constant_types[param.name] =
                                value_type;
                            continue;
                        }
                    }

                    const std::string type_text = arg.type.to_string();
                    bool parameter_name = false;
                    if (entry.primary != nullptr) {
                        for (const GenericParameter& candidate : entry.primary->parameters) {
                            if (candidate.name == type_text) {
                                parameter_name = true;
                                break;
                            }
                        }
                    }
                    const bool known_type = Type::is_builtin_name(type_text) ||
                        struct_defs_.find(type_text) != struct_defs_.end() ||
                        parameter_name;
                    if (!known_type) {
                        report(ref.location, ErrorCode::GenericNonTypeArgNotConstant,
                            std::vector<std::string>{ arg.text.empty()
                                ? arg.normalize() : arg.text });
                    } else {
                        report(ref.location, ErrorCode::GenericNonTypeArgTypeMismatch,
                            std::vector<std::string>{ param.constant_type_is_parameter ? param.constant_type_parameter
                                                       : param.constant_type.to_string(),
                              arg.type.to_string() });
                    }
                    return std::nullopt;
                }

                Type target;
                if (!resolve_parameter_type(param, target)) {
                    return std::nullopt;
                }

                ConstantValue value;
                Type value_type;
                if (!parameter_value_type(param, target, value_type)) {
                    return std::nullopt;
                }
                if (!resolve_constant_argument(arg, &primary_sub, &target,
                    value)) {
                    report(ref.location, ErrorCode::GenericNonTypeArgNotConstant,
                      std::vector<std::string>{ arg.text.empty() ? arg.normalize()
                                                                 : arg.text });
                    return std::nullopt;
                }

                const AST::Type actual_type = value.type;
                const std::string normalized = value.canonical();
                if (!convert_constant(value, value_type)) {
                    report(ref.location,
                        ErrorCode::GenericNonTypeArgTypeMismatch,
                        std::vector<std::string>{ target.to_string(),
                            actual_type.to_string() });
                    return std::nullopt;
                }

                ref.arguments[i].constant_actual_type = actual_type;
                ref.arguments[i].normalized_constant = normalized;
                primary_sub.constants[param.name] = value;
                primary_sub.constant_types[param.name] = value_type;
            }
        }

        if (trailer_is_pack) {
            const GenericParameter& pack_param = entry.primary->parameters.back();
            if (pack_param.is_type) {
                std::vector<AST::Type> elements;
                for (std::size_t i = expected; i < ref.arguments.size(); ++i) {
                    const GenericArgument& arg = ref.arguments[i];
                    if (!arg.is_type) {
                        report(ref.location, ErrorCode::GenericNonTypeArgTypeMismatch,
                            std::vector<std::string>{ pack_param.name,
                                arg.normalize() });
                        return std::nullopt;
                    }
                    AST::Type resolved = arg.type;
                    if (resolved.generic_ref) {
                        resolve_type(resolved, ref.location);
                    }
                    if (!constraint_satisfied(pack_param.constraint, resolved)) {
                        report(ref.location, ErrorCode::GenericConstraintViolated,
                            std::vector<std::string>{ ref.generic_name,
                                arguments_text(ref), std::to_string(i + 1),
                                pack_param.constraint.to_string(),
                                arg.type.to_string() });
                        return std::nullopt;
                    }
                    elements.push_back(std::move(resolved));
                }
                primary_sub.type_packs[pack_param.name] = std::move(elements);
            } else {
                AST::Type element;
                if (!resolve_parameter_type(pack_param, element)) {
                    return std::nullopt;
                }
                Type value_element;
                if (!parameter_value_type(pack_param, element,
                    value_element)) {
                    return std::nullopt;
                }
                std::vector<ConstantValue> values;
                for (std::size_t i = expected; i < ref.arguments.size(); ++i) {
                    const GenericArgument& arg = ref.arguments[i];
                    if (arg.is_type) {
                        report(ref.location, ErrorCode::GenericNonTypeArgTypeMismatch,
                            std::vector<std::string>{ element.to_string(),
                                arg.type.to_string() });
                        return std::nullopt;
                    }
                    ConstantValue value;
                    if (!resolve_constant_argument(arg, &primary_sub,
                        &element, value)) {
                        report(ref.location, ErrorCode::GenericNonTypeArgNotConstant,
                            std::vector<std::string>{ arg.text.empty()
                                ? arg.normalize() : arg.text });
                        return std::nullopt;
                    }

                    const AST::Type actual_type = value.type;
                    const std::string normalized = value.canonical();
                    if (!convert_constant(value, value_element)) {
                        report(ref.location,
                            ErrorCode::GenericNonTypeArgTypeMismatch,
                            std::vector<std::string>{ element.to_string(),
                                actual_type.to_string() });
                        return std::nullopt;
                    }

                    ref.arguments[i].constant_actual_type = actual_type;
                    ref.arguments[i].normalized_constant = normalized;
                    values.push_back(std::move(value));
                }
                primary_sub.const_pack_element[pack_param.name] =
                    value_element;
                primary_sub.const_packs[pack_param.name] = std::move(values);
            }
        }

        if (resolved_ref != nullptr) {
            *resolved_ref = ref;
        }

        std::vector<GenericDefinition*> candidates;
        std::vector<Substitution> candidate_subs;
        for (GenericDefinition* spec : entry.specializations) {
            MatchResult mr = match_specialization(
                spec, entry.primary, ref);
            if (!mr.matched) { continue; }
            candidates.push_back(spec);
            candidate_subs.push_back(mr.substitution);
        }
        GenericDefinition* block = entry.primary;
        Substitution sub = primary_sub;
        if (!candidates.empty()) {
            int best = -1;
            bool ambiguous = false;
            for (std::size_t i = 0; i < candidates.size(); ++i) {
                bool is_best = true;
                for (std::size_t j = 0; j < candidates.size(); ++j) {
                    if (i == j) { continue; }
                    auto known_type = [&](std::string_view candidate) {
                        const std::string name(candidate);
                        const ShortBinding* binding =
                            lookup_short_binding(name);
                        return struct_defs_.find(name) !=
                                struct_defs_.end() ||
                            (binding != nullptr && binding->is_type);
                    };
                    const bool candidate_better =
                        generic_pattern::at_least_as_specialized(
                            candidates[i]->patterns,
                            candidates[j]->patterns, known_type) &&
                        !generic_pattern::at_least_as_specialized(
                            candidates[j]->patterns,
                            candidates[i]->patterns, known_type);
                    if (!candidate_better) {
                        is_best = false;
                        break;
                    }
                }
                if (is_best) {
                    if (best != -1) {
                        ambiguous = true;
                    } else {
                        best = static_cast<int>(i);
                    }
                }
            }
            if (ambiguous || best < 0) {
                report(ref.location, ErrorCode::GenericAmbiguousSpecialization, std::vector<std::string>{ ref.generic_name, arguments_text(ref) });
                return std::nullopt;
            }
            if (best >= 0) {
                block = candidates[static_cast<std::size_t>(best)];
                sub = candidate_subs[static_cast<std::size_t>(best)];
            }
        }

        GenericRef key_ref = ref;
        key_ref.member.clear();
        std::string instance_key = instance_identity(key_ref, block);

        sub.instance = key_ref;
        sub.instantiated_definition = block;
        instance_substitutions_[instance_key] = sub;
        std::vector<TopLevel*> block_member_ptrs;
        std::vector<std::unique_ptr<TopLevel>>& parsed_emit_members =
            instance_emit_members_[instance_key];

        for (auto& member : block->members) {
            block_member_ptrs.push_back(member.get());
        }

        for (TopLevel* member : instance_emit_member_ptrs_[instance_key]) {
            if (std::find(block_member_ptrs.begin(), block_member_ptrs.end(),
                member) == block_member_ptrs.end()) {
                block_member_ptrs.push_back(member);
            }
        }

        for (const auto& member : parsed_emit_members) {
            block_member_ptrs.push_back(member.get());
        }

        auto instantiated_name = [&](const std::string& name) {
            if (name.find('$') != std::string::npos) { return name; }
            return instance_key + "$" + name;
        };

        for (TopLevel* member : block_member_ptrs) {
            if (auto* sd = dynamic_cast<StructDefinition*>(member)) {
                sub.members[sd->name] = instantiated_name(sd->name);
            } else if (auto* fd = dynamic_cast<FunctionDefinition*>(member)) {
                sub.members[fd->name] = fd->is_export
                    ? fd->name : instantiated_name(fd->name);
            } else if (auto* vd = dynamic_cast<VariableDeclaration*>(member)) {
                sub.members[vd->name] = instantiated_name(vd->name);
            }
        }

        if (!block->compile_time_items.empty() &&
            processed_compile_time_instances_.insert(instance_key).second) {
            std::string emit_text;
            SourceLocation emit_loc = ref.location;

            if (!process_compile_time_items(block->compile_time_items, sub, emit_text,
                emit_loc, block_member_ptrs, parsed_emit_members)) {
                return std::nullopt;
            }

            if (!flush_emit_string(emit_text, emit_loc, sub, block_member_ptrs,
                parsed_emit_members)) {
                return std::nullopt;
            }
        }

        for (TopLevel* member : block_member_ptrs) {
            bool from_block = false;
            for (const auto& source_member : block->members) {
                if (source_member.get() == member) {
                    from_block = true;
                    break;
                }
            }
            if (from_block) { continue; }

            std::vector<TopLevel*>& cached =
                instance_emit_member_ptrs_[instance_key];
            if (std::find(cached.begin(), cached.end(), member) ==
                cached.end()) {
                cached.push_back(member);
            }
        }

        if (!instance_scopes_.empty()) {
            instance_scopes_.back().insert(instance_key);
        }

        if (block != entry.primary) {
            std::unordered_set<std::string> block_members;

            for (auto& member : block->members) {
                if (auto* sd = dynamic_cast<StructDefinition*>(member.get())) {
                    block_members.insert(sd->name);
                } else if (auto* fd = dynamic_cast<FunctionDefinition*>(member.get())) {
                    block_members.insert(fd->name);
                } else if (auto* vd = dynamic_cast<VariableDeclaration*>(member.get())) {
                    block_members.insert(vd->name);
                }
            }

            for (auto& member : entry.primary->members) {
                std::string member_name;

                if (auto* sd = dynamic_cast<StructDefinition*>(member.get())) {
                    member_name = sd->name;
                } else if (auto* fd = dynamic_cast<FunctionDefinition*>(member.get())) {
                    member_name = fd->name;
                } else if (auto* vd = dynamic_cast<VariableDeclaration*>(member.get())) {
                    member_name = vd->name;
                }

                if (member_name.empty() || block_members.count(member_name) != 0) { continue; }
                missing_members_[instance_key].insert(member_name);
            }
        }

        {
            std::vector<std::string>& members = instance_struct_members_[instance_key];
            members.clear();

            for (TopLevel* member : block_member_ptrs) {
                if (auto* sd = dynamic_cast<StructDefinition*>(member)) {
                    members.push_back(sd->name);
                }
            }
        }

        {
            std::vector<std::string>& members = instance_value_members_[instance_key];
            members.clear();

            for (TopLevel* member : block_member_ptrs) {
                if (auto* vd = dynamic_cast<VariableDeclaration*>(member)) {
                    members.push_back(vd->name);
                }
            }

            instance_member_counts_[instance_key] = block_member_ptrs.size();
        }

        for (TopLevel* member : block_member_ptrs) {
            if (auto* sd = dynamic_cast<StructDefinition*>(member)) {
                std::string mangled = instantiated_name(sd->name);
                sub.types[sd->name] = sd->is_union
                    ? Type::make_union(mangled)
                    : Type::make_struct(mangled);
                sub.members[sd->name] = mangled;
            } else if (auto* fd = dynamic_cast<FunctionDefinition*>(member)) {
                sub.members[fd->name] = fd->is_export
                    ? fd->name : instantiated_name(fd->name);
            } else if (auto* vd = dynamic_cast<VariableDeclaration*>(member)) {
                sub.members[vd->name] = instantiated_name(vd->name);
            }
        }

        bool used_before_function_definition = false;

        auto materialize = [&](const std::string& member_name) -> std::string {
            std::string first_target;

            for (TopLevel* member : block_member_ptrs) {
                if (auto* sd = dynamic_cast<StructDefinition*>(member)) {
                    if (!member_name.empty() && sd->name != member_name) { continue; }

                    std::string mangled = instantiated_name(sd->name);

                    if (instantiated_members_.insert(mangled).second) {
                        auto clone = std::make_unique<StructDefinition>(sd->location, mangled,
                            std::vector<StructDefinition::Member>{});
                        clone->is_union = sd->is_union;
                        clone->no_ctor = sd->no_ctor;
                        clone->no_dtor = sd->no_dtor;
                        clone->no_copy = sd->no_copy;
                        clone->no_move = sd->no_move;
                        clone->no_copy_ctor = sd->no_copy_ctor;
                        clone->no_copy_assign = sd->no_copy_assign;
                        clone->no_move_ctor = sd->no_move_ctor;
                        clone->no_move_assign = sd->no_move_assign;
                        clone->annotations = sd->annotations;

                        instantiation_parent_targets_.push_back(mangled);

                        for (const auto& m : sd->members) {
                            clone->members.push_back(clone_member(m, sub));
                        }

                        for (const auto& special : sd->special_members) {
                            clone->special_members.push_back(clone_special_member(special.get(),
                                sub));
                        }

                        instantiation_parent_targets_.pop_back();
                        drain_deferred_instantiations();

                        StructDefinition* raw = clone.get();
                        struct_defs_[mangled] = raw;
                        instantiated_structs_[mangled] = raw;
                        add_top_level(std::move(clone));
                    }

                    if (!member_name.empty() && first_target.empty()) {
                        first_target = mangled;
                    }
                } else if (auto* fd = dynamic_cast<FunctionDefinition*>(member)) {
                    if (!member_name.empty() && fd->name != member_name) { continue; }

                    if (!member_name.empty() && !whole_block &&
                        definition_is_after_use(fd->location, ref.location)) {
                        used_before_function_definition = true;
                        continue;
                    }

                    std::string mangled = fd->is_export
                        ? fd->name : instantiated_name(fd->name);
                    std::string member_key = mangled + "(";

                    for (const Type& p : fd->parameters) {
                        member_key += p.to_string();
                        member_key += ",";
                    }
                    member_key += ")";

                    if (instantiated_members_.insert(member_key).second) {
                        instantiation_parent_targets_.push_back(mangled);
                        auto clone = clone_function(fd, sub, mangled);
                        instantiation_parent_targets_.pop_back();
                        drain_deferred_instantiations();
                        register_function_definition(clone.get());
                        add_top_level(std::move(clone));
                    }

                    if (!member_name.empty() && first_target.empty()) {
                        first_target = mangled;
                    }
                } else if (auto* vd = dynamic_cast<VariableDeclaration*>(member)) {
                    if (!member_name.empty() && vd->name != member_name) { continue; }
                    std::string mangled = instantiated_name(vd->name);

                    if (instantiated_members_.insert(mangled).second) {
                        instantiation_parent_targets_.push_back(mangled);
                        std::unique_ptr<Statement> cloned_statement =
                            clone_statement(vd, sub);
                        instantiation_parent_targets_.pop_back();
                        drain_deferred_instantiations(true);
                        auto* cloned_variable = dynamic_cast<VariableDeclaration*>(
                            cloned_statement.get());
                        auto* cloned_top_level = dynamic_cast<TopLevel*>(
                            cloned_statement.get());

                        if (cloned_variable == nullptr ||
                            cloned_top_level == nullptr) {
                            continue;
                        }

                        cloned_variable->name = mangled;
                        cloned_variable->type.is_const = vd->type.is_const;

                        const bool is_const = cloned_variable->type.is_const ||
                            (cloned_variable->type.kind == TypeKind::Array &&
                                cloned_variable->type.element_type &&
                                cloned_variable->type.element_type->is_const);
                        if (is_const && cloned_variable->initializer) {
                            ConstexprValue value;
                            ConstexprInterpreter interpreter =
                                make_constexpr_interpreter(sub);
                            if (interpreter.evaluate_initializer(
                                cloned_variable->initializer.get(),
                                cloned_variable->type, value)) {
                                constant_member_values_[mangled] = std::move(value);
                            } else if (interpreter.resource_budget_exhausted()) {
                                constexpr_resource_budget_exhausted_ = true;
                                had_error_ = true;
                            }
                        }

                        instance_variables_[mangled] = cloned_variable;
                        cloned_statement.release();
                        add_top_level(std::unique_ptr<TopLevel>(cloned_top_level));
                    }

                    if (!member_name.empty() && first_target.empty()) {
                        first_target = mangled;
                    }
                }
            }
            return first_target;
        };

        auto introduce_short_names = [&](const std::string& member_name) {
            for (TopLevel* member : block_member_ptrs) {
                ShortBinding binding;
                std::string name;
                bool is_export = false;
                SourceLocation location;

                if (auto* sd = dynamic_cast<StructDefinition*>(member)) {
                    if (!member_name.empty() && sd->name != member_name) { continue; }
                    name = sd->name;
                    binding.is_type = true;
                    location = sd->location;
                } else if (auto* fd = dynamic_cast<FunctionDefinition*>(member)) {
                    if (!member_name.empty() && fd->name != member_name) { continue; }
                    if (fd->is_operator) { continue; }
                    name = fd->name;
                    binding.is_type = false;
                    is_export = fd->is_export;
                    location = fd->location;
                } else if (auto* vd = dynamic_cast<VariableDeclaration*>(member)) {
                    if (!member_name.empty() && vd->name != member_name) { continue; }
                    name = vd->name;
                    binding.is_type = false;
                    location = vd->location;
                } else {
                    continue;
                }

                binding.target = is_export
                    ? name : instantiated_name(name);
                binding.instance = instance_key;
                register_short_name(name, binding, location);
            }
        };

        if (whole_block) {
            materialize(std::string());
            introduce_short_names(std::string());

            return instance_key;
        }

        if (ref.member.empty()) {
            return instance_key;
        }

        std::string target = materialize(ref.member);

        if (target.empty()) {
            if (used_before_function_definition) {
                report(ref.location, ErrorCode::UndefinedFunction,
                    "function '" + ref.member +
                        "' is used before its definition");
                return std::nullopt;
            }

            bool in_primary = false;

            if (entry.primary != block) {
                for (auto& member : entry.primary->members) {
                    std::string member_name;

                    if (auto* sd = dynamic_cast<StructDefinition*>(member.get())) {
                        member_name = sd->name;
                    } else if (auto* fd = dynamic_cast<FunctionDefinition*>(member.get())) {
                        member_name = fd->name;
                    } else if (auto* vd = dynamic_cast<VariableDeclaration*>(member.get())) {
                        member_name = vd->name;
                    }

                    if (member_name == ref.member) { in_primary = true; break; }
                }
            }

            if (in_primary) {
                report(ref.location, ErrorCode::GenericSpecializationMissingMember, std::vector<std::string>{ instance_key, ref.member });
            } else {
                report(ref.location, ErrorCode::GenericMemberNotInInstantiation, std::vector<std::string>{ ref.member, instance_key });
            }

            return std::nullopt;
        }

        if (ref.member_scope_access) {
            introduce_short_names(ref.member);
        }

        return target;
    }

    bool GenericExpander::defer_instantiation_dependency(
        const GenericRef& ref) {
        if (instantiation_depth_ == 0 || ref.member.empty()) {
            return false;
        }

        const std::size_t depth = instantiation_depth_ + 1;

        if (depth > instantiation_depth_limit_) {
            if (!instantiation_depth_reported_) {
                instantiation_depth_reported_ = true;
                report(ref.location, ErrorCode::InstantiationDepthTooDeep,
                    std::vector<std::string>{
                        std::to_string(instantiation_depth_limit_),
                        std::to_string(depth) });
            }

            return true;
        }

        const std::string key = instantiation_request_key(ref);

        if (queued_deferred_instantiations_.insert(key).second) {
            deferred_instantiations_.push_back(
                DeferredInstantiation{
                    ref,
                    instantiation_parent_targets_.empty()
                        ? std::string()
                        : instantiation_parent_targets_.back(),
                    depth });
        }

        return true;
    }

    void GenericExpander::drain_deferred_instantiations(bool force) {
        if (draining_deferred_instantiations_ && !force) { return; }

        const bool was_draining = draining_deferred_instantiations_;
        draining_deferred_instantiations_ = true;
        const std::size_t base_frame_count =
            deferred_instantiation_frames_.size();

        if (!deferred_instantiations_.empty()) {
            deferred_instantiation_frames_.push_back(
                DeferredInstantiationFrame{
                    std::move(deferred_instantiations_), 0 });
            deferred_instantiations_.clear();
        }

        while (deferred_instantiation_frames_.size() >
            base_frame_count) {
            DeferredInstantiationFrame& frame =
                deferred_instantiation_frames_.back();

            if (frame.next >= frame.tasks.size()) {
                deferred_instantiation_frames_.pop_back();
                continue;
            }

            DeferredInstantiation pending =
                std::move(frame.tasks[frame.next++]);
            queued_deferred_instantiations_.erase(
                instantiation_request_key(pending.reference));

            const std::size_t previous_depth = instantiation_depth_;
            instantiation_depth_ = pending.depth - 1;
            const std::size_t output_begin =
                output_ != nullptr ? output_->size() : 0;
            ensure_instantiation(pending.reference, false);
            instantiation_depth_ = previous_depth;

            if (output_ != nullptr && output_begin < output_->size() &&
                !pending.parent_target.empty()) {
                std::size_t parent_index = output_->size();

                for (std::size_t i = output_begin; i > 0; --i) {
                    TopLevel* node = (*output_)[i - 1].get();
                    std::string name;

                    if (auto* sd = dynamic_cast<StructDefinition*>(node)) {
                        name = sd->name;
                    } else if (auto* fd = dynamic_cast<FunctionDefinition*>(node)) {
                        name = fd->name;
                    } else if (auto* vd = dynamic_cast<VariableDeclaration*>(node)) {
                        name = vd->name;
                    }

                    if (name == pending.parent_target) {
                        parent_index = i - 1;
                        break;
                    }
                }

                if (parent_index < output_begin) {
                    std::rotate(output_->begin() + parent_index,
                        output_->begin() + output_begin, output_->end());
                }
            }

            if (!deferred_instantiations_.empty()) {
                deferred_instantiation_frames_.push_back(
                    DeferredInstantiationFrame{
                        std::move(deferred_instantiations_), 0 });
                deferred_instantiations_.clear();
            }

            if (stack_probe_triggered_) {
                deferred_instantiation_frames_.resize(base_frame_count);
                deferred_instantiations_.clear();
                break;
            }
        }

        draining_deferred_instantiations_ = was_draining;
    }

    bool GenericExpander::process_compile_time_items(
        const std::vector<std::unique_ptr<AST::Statement>>& items,
        const Substitution& sub, std::string& text, SourceLocation& text_loc,
        std::vector<AST::TopLevel*>& member_ptrs,
        std::vector<std::unique_ptr<AST::TopLevel>>& owner,
        bool generated) {
        Substitution local_sub = sub;
        CompileTimeFlow* active_loop_flow = nullptr;
        auto remember_member = [&](TopLevel* member) {
            const std::string instance_key = instance_identity(
                local_sub.instance, local_sub.instantiated_definition);

            if (auto* sd = dynamic_cast<StructDefinition*>(member)) {
                const std::string target = instance_key + "$" + sd->name;
                local_sub.types[sd->name] = sd->is_union
                    ? Type::make_union(target)
                    : Type::make_struct(target);
                local_sub.members[sd->name] = target;
            } else if (auto* fd = dynamic_cast<FunctionDefinition*>(member)) {
                local_sub.members[fd->name] =
                    instance_key + "$" + fd->name;
            } else if (auto* vd = dynamic_cast<VariableDeclaration*>(member)) {
                local_sub.members[vd->name] =
                    instance_key + "$" + vd->name;
            }
        };
        auto remember_members = [&]() {
            for (TopLevel* member : member_ptrs) {
                remember_member(member);
            }
        };
        auto remember_generated_member = [&](TopLevel* member) {
            remember_member(member);
            const std::string member_instance_key = instance_identity(
                local_sub.instance, local_sub.instantiated_definition);
            std::vector<TopLevel*>& members =
                instance_emit_member_ptrs_[member_instance_key];

            if (std::find(members.begin(), members.end(), member) ==
                members.end()) {
                members.push_back(member);
            }
        };
        std::function<bool(Node*, bool)> process_item;
        process_item = [&](Node* node, bool generated_item) -> bool {
            if (node == nullptr) { return true; }

            if (generated_item && !validate_emit_generated_node(node)) {
                return false;
            }

            if (active_loop_flow != nullptr) {
                if (auto* break_statement =
                    dynamic_cast<const BreakStatement*>(node)) {
                    if (!break_statement->is_compile_time) {
                        report(node->location,
                            ErrorCode::GenericStatementNotAllowed,
                            std::vector<std::string>());
                        return false;
                    }

                    *active_loop_flow = CompileTimeFlow::Break;
                    return true;
                }

                if (auto* continue_statement =
                    dynamic_cast<const ContinueStatement*>(node)) {
                    if (!continue_statement->is_compile_time) {
                        report(node->location,
                            ErrorCode::GenericStatementNotAllowed,
                            std::vector<std::string>());
                        return false;
                    }

                    *active_loop_flow = CompileTimeFlow::Continue;
                    return true;
                }
            }

            if (auto* emit = dynamic_cast<EmitStatement*>(node)) {
                if (emit->is_block) {
                    if (!flush_emit_string(
                        text, text_loc, local_sub, member_ptrs, owner)) {
                        return false;
                    }
                    text.clear();

                    std::vector<std::unique_ptr<TopLevel>> lowered;
                    std::vector<Node*> deferred;

                    auto flush_batch = [&]() -> bool {
                        if (!adopt_emit_top_levels(
                                lowered, local_sub, member_ptrs, owner)) {
                            return false;
                        }
                        remember_members();

                        for (Node* deferred_item : deferred) {
                            if (!process_item(deferred_item, true)) {
                                return false;
                            }
                        }

                        deferred.clear();
                        return true;
                    };

                    for (auto& block_item : emit->block_items) {
                        if (!validate_emit_generated_node(block_item.get())) {
                            return false;
                        }

                        if (auto* generic =
                                dynamic_cast<GenericDefinition*>(block_item.get())) {
                            if (!flush_batch()) {
                                return false;
                            }
                            block_item.release();
                            std::unique_ptr<GenericDefinition> owned(generic);
                            const SourceLocation generated_loc =
                                generic->location;
                            if (!register_generated_generic_definition_in_context(
                                std::move(owned), local_sub,
                                generated_loc)) {
                                return false;
                            }
                            continue;
                        }

                        if (auto* namespace_def =
                                dynamic_cast<NamespaceDefinition*>(block_item.get())) {
                            auto lowered_namespace =
                                std::make_unique<NamespaceDefinition>(
                                    namespace_def->location, namespace_def->name);
                            lowered_namespace->members =
                                std::move(namespace_def->members);
                            lowered.push_back(std::move(lowered_namespace));
                            continue;
                        }

                        if (auto* addition =
                                dynamic_cast<AdditionNamespaceStatement*>(
                                    block_item.get())) {
                            auto lowered_addition =
                                std::make_unique<AdditionNamespaceStatement>(
                                    addition->location, addition->path);
                            lowered_addition->members =
                                std::move(addition->members);
                            lowered.push_back(std::move(lowered_addition));
                            continue;
                        }

                        if (auto* access =
                                dynamic_cast<AccessNamespaceStatement*>(
                                    block_item.get())) {
                            lowered.push_back(
                                std::make_unique<AccessNamespaceStatement>(
                                    access->location, access->path));
                            continue;
                        }

                        if (auto* external =
                                dynamic_cast<ExternDeclaration*>(block_item.get())) {
                            auto generated = std::make_unique<ExternDeclaration>(
                                external->location, external->return_type,
                                external->name, external->library,
                                external->parameters, external->param_names);
                            generated->c_symbol_name = external->c_symbol_name;
                            generated->c_variadic = external->c_variadic;
                            lowered.push_back(std::move(generated));
                            continue;
                        }

                        if (dynamic_cast<TopLevelStatement*>(block_item.get()) !=
                                nullptr ||
                            (dynamic_cast<Statement*>(block_item.get()) != nullptr &&
                                dynamic_cast<TopLevel*>(block_item.get()) == nullptr)) {
                            if (!flush_batch()) {
                                return false;
                            }
                            if (!process_item(block_item.get(), true)) {
                                return false;
                            }
                            continue;
                        }

                        deferred.push_back(block_item.get());
                    }

                    if (!flush_batch()) {
                        return false;
                    }
                } else {
                    if (text.empty()) { text_loc = emit->location; }

                    for (const auto& piece : emit->pieces) {
                        std::string piece_text;
                        const std::size_t piece_errors_before =
                            diag_.error_count();

                        if (!eval_emit_piece(
                            piece.get(), local_sub, piece_text)) {
                            if (!constexpr_resource_budget_exhausted_ &&
                                diag_.error_count() == piece_errors_before) {
                                report(piece->location,
                                    ErrorCode::EmitStringNotConstant,
                                    std::vector<std::string>{
                                        AST::expression_text(piece.get()) });
                            }
                            return false;
                        }

                        text += piece_text;
                    }
                }
                return true;
            }

            if (!text.empty() &&
                dynamic_cast<const ForStatement*>(node) == nullptr &&
                emit_text_is_complete(text)) {
                if (!flush_emit_string(
                    text, text_loc, local_sub, member_ptrs, owner)) {
                    return false;
                }
                text.clear();
                remember_members();
            }

            if (auto* loop = dynamic_cast<const ForStatement*>(node)) {
                if (!loop->is_compile_time) {
                    report(loop->location, ErrorCode::GenericStatementNotAllowed,
                        std::vector<std::string>());
                    return false;
                }

                const Substitution saved_sub = local_sub;
                CompileTimeFlow* saved_loop_flow = active_loop_flow;

                if (!initialize_compile_time_loop(
                    loop->init.get(), local_sub)) {
                    report(loop->location,
                        ErrorCode::CompileTimeConditionNotBoolean,
                        std::vector<std::string>{
                            loop->init != nullptr
                                ? AST::expression_text(
                                    dynamic_cast<const Expression*>(
                                        loop->init.get()))
                                : std::string() });
                    return false;
                }

                for (;;) {
                    bool condition = true;
                    const std::size_t condition_errors_before =
                        diag_.error_count();

                    if (loop->condition != nullptr &&
                        !eval_compile_time_condition(
                            loop->condition.get(),
                            local_sub, condition)) {
                        if (!constexpr_resource_budget_exhausted_ &&
                            diag_.error_count() ==
                                condition_errors_before) {
                            report(loop->location,
                                ErrorCode::CompileTimeConditionNotBoolean,
                                std::vector<std::string>{
                                    AST::expression_text(
                                        loop->condition.get()) });
                        }
                        return false;
                    }

                    if (!condition) {
                        break;
                    }

                    bool stop = false;
                    bool restart = false;
                    CompileTimeFlow body_flow = CompileTimeFlow::Normal;
                    active_loop_flow = &body_flow;
                    auto* body =
                        dynamic_cast<const Block*>(loop->body.get());

                    if (body == nullptr) {
                        active_loop_flow = saved_loop_flow;
                        report(loop->body != nullptr
                                ? loop->body->location
                                : loop->location,
                            ErrorCode::EmitBlockNotExpandable,
                            std::vector<std::string>());
                        return false;
                    }

                    for (const auto& child : body->statements) {
                        if (auto* declaration =
                            dynamic_cast<const VariableDeclaration*>(
                                child.get())) {
                            if (declaration->type.is_const &&
                                !record_compile_time_local_constant(
                                    declaration, local_sub)) {
                                report(declaration->location,
                                    ErrorCode::CompileTimeConditionNotBoolean,
                                    std::vector<std::string>{
                                        declaration->name });
                                active_loop_flow = saved_loop_flow;
                                return false;
                            }
                        }

                        if (!process_item(
                            child.get(), generated_item)) {
                            active_loop_flow = saved_loop_flow;
                            return false;
                        }

                        if (body_flow != CompileTimeFlow::Normal) {
                            break;
                        }
                    }

                    active_loop_flow = saved_loop_flow;
                    stop = body_flow == CompileTimeFlow::Break;
                    restart = body_flow == CompileTimeFlow::Continue;

                    if (stop) {
                        break;
                    }

                    if (!apply_compile_time_loop_step(
                        loop->step.get(), local_sub)) {
                        report(loop->location,
                            ErrorCode::CompileTimeConditionNotBoolean,
                            std::vector<std::string>{
                                AST::expression_text(
                                    loop->step.get()) });
                        return false;
                    }

                    if (restart) {
                        continue;
                    }
                }

                local_sub = saved_sub;
                return true;
            }

            if (auto* ifs = dynamic_cast<const IfStatement*>(node)) {
                if (!ifs->is_compile_time) {
                    report(ifs->location, ErrorCode::GenericStatementNotAllowed,
                        std::vector<std::string>());
                    return false;
                }

                bool condition = false;

                const std::size_t condition_errors_before = diag_.error_count();

                if (!eval_compile_time_condition(
                    ifs->condition.get(), local_sub, condition)) {
                    if (!constexpr_resource_budget_exhausted_ &&
                        diag_.error_count() == condition_errors_before) {
                        report(ifs->location, ErrorCode::CompileTimeConditionNotBoolean, std::vector<std::string>{ AST::expression_text(ifs->condition.get()) });
                    }
                    return false;
                }

                const Statement* branch = condition ? ifs->then_block.get()
                                                    : ifs->else_block.get();

                if (branch == nullptr) { return true; }

                if (auto* block = dynamic_cast<const Block*>(branch)) {
                    for (const auto& child : block->statements) {
                        if (!process_item(child.get(), generated_item)) { return false; }
                    }
                } else {
                    report(branch->location, ErrorCode::EmitBlockNotExpandable, std::vector<std::string>());
                    return false;
                }
                return true;
            }

            if (auto* instantiation =
                    dynamic_cast<InstantiationStatement*>(node)) {
                auto instance = ensure_instantiation(
                    instantiation->reference,
                    instantiation->reference.member.empty());
                if (!instance.has_value()) { return false; }
                drain_deferred_instantiations();
                return true;
            }

            if (auto* function = dynamic_cast<const FunctionDefinition*>(node)) {
                FunctionDefinition* generated_function =
                    const_cast<FunctionDefinition*>(function);
                if (generated_item &&
                    !namespaces_.rewrite_new_generated_top_level(
                        generated_function,
                        generated_namespace_context(local_sub))) {
                    return false;
                }
                member_ptrs.push_back(generated_function);
                if (generated_item) {
                    remember_generated_member(generated_function);
                }
                return true;
            }

            if (auto* struct_def = dynamic_cast<const StructDefinition*>(node)) {
                StructDefinition* generated_struct =
                    const_cast<StructDefinition*>(struct_def);
                if (generated_item &&
                    !namespaces_.rewrite_new_generated_top_level(
                        generated_struct,
                        generated_namespace_context(local_sub))) {
                    return false;
                }
                member_ptrs.push_back(generated_struct);
                if (generated_item) {
                    remember_generated_member(generated_struct);
                }
                return true;
            }

            if (auto* variable = dynamic_cast<const VariableDeclaration*>(node)) {
                if (variable->type.is_const &&
                    !record_compile_time_local_constant(
                        variable, local_sub)) {
                    report(variable->location,
                        ErrorCode::CompileTimeConditionNotBoolean,
                        std::vector<std::string>{ variable->name });
                    return false;
                }

                VariableDeclaration* generated_variable =
                    const_cast<VariableDeclaration*>(variable);
                if (generated_item &&
                    !namespaces_.rewrite_new_generated_top_level(
                        generated_variable,
                        generated_namespace_context(local_sub))) {
                    return false;
                }
                member_ptrs.push_back(generated_variable);
                if (generated_item) {
                    remember_generated_member(generated_variable);
                }
                return true;
            }

            if (auto* statement = dynamic_cast<const TopLevelStatement*>(node)) {
                return process_item(statement->statement.get(), generated_item);
            }

            if (auto* member_block = dynamic_cast<const TopLevelBlock*>(node)) {
                for (const auto& member : member_block->items) {
                    if (!process_item(member.get(), generated_item)) {
                        return false;
                    }
                }
                return true;
            }

            if (auto* namespace_def = dynamic_cast<NamespaceDefinition*>(node)) {
                auto lowered_namespace = std::make_unique<NamespaceDefinition>(
                    namespace_def->location, namespace_def->name);
                lowered_namespace->members = std::move(namespace_def->members);
                std::vector<std::unique_ptr<TopLevel>> lowered;
                lowered.push_back(std::move(lowered_namespace));

                return adopt_emit_top_levels(
                    lowered, local_sub, member_ptrs, owner);
            }

            if (auto* addition = dynamic_cast<AdditionNamespaceStatement*>(node)) {
                auto lowered_addition = std::make_unique<AdditionNamespaceStatement>(
                    addition->location, addition->path);
                lowered_addition->members = std::move(addition->members);
                std::vector<std::unique_ptr<TopLevel>> lowered;
                lowered.push_back(std::move(lowered_addition));

                return adopt_emit_top_levels(
                    lowered, local_sub, member_ptrs, owner);
            }

            if (auto* access = dynamic_cast<AccessNamespaceStatement*>(node)) {
                std::vector<std::unique_ptr<TopLevel>> lowered;
                lowered.push_back(std::make_unique<AccessNamespaceStatement>(
                    access->location, access->path));

                return namespaces_.lower_new_top_levels(
                    lowered, generated_namespace_context(local_sub));
            }

            if (auto* external = dynamic_cast<ExternDeclaration*>(node)) {
                if (!generated_item) {
                    report(external->location, ErrorCode::EmitBlockNotExpandable,
                        std::vector<std::string>());
                    return false;
                }

                return materialize_emit_extern(external, local_sub);
            }

            report(node->location, ErrorCode::EmitBlockNotExpandable,
                std::vector<std::string>());
            return false;
        };

        for (const auto& item : items) {
            if (!process_item(item.get(), generated)) { return false; }
        }

        return true;
    }

    bool GenericExpander::materialize_emit_extern(
        const ExternDeclaration* external, const Substitution& sub) {
        if (external == nullptr) { return true; }

        auto generated = std::make_unique<ExternDeclaration>(
            external->location, Type::make_void(), external->name,
            external->library, std::vector<Type>{}, external->param_names);

        if (!substitute_type(external->return_type, sub, generated->return_type)) {
            return false;
        }

        for (const Type& parameter : external->parameters) {
            Type substituted = Type::make_void();
            if (!substitute_type(parameter, sub, substituted)) {
                return false;
            }
            generated->parameters.push_back(std::move(substituted));
        }

        generated->c_symbol_name = external->c_symbol_name;
        generated->c_variadic = external->c_variadic;
        add_top_level(std::move(generated));
        return true;
    }

    bool GenericExpander::validate_emit_generated_node(const Node* node) {
        if (node == nullptr) { return true; }

        EmitGeneratedValidator validator;
        validator.set_root(node);

        if (const TopLevel* top_level = dynamic_cast<const TopLevel*>(node)) {
            if (const TopLevelStatement* wrapper =
                    dynamic_cast<const TopLevelStatement*>(top_level)) {
                validator.visit_statement(wrapper->statement.get());
            } else {
                validator.visit_top_level(top_level);
            }
        } else if (const Statement* statement = dynamic_cast<const Statement*>(node)) {
            validator.visit_statement(statement);
        }

        if (validator.violation() == nullptr) { return true; }

        report(validator.violation()->location, validator.error_code(),
            std::vector<std::string>());
        return false;
    }

    class GenericExpander::ExpansionRewriter : public AST::AstRewriter {
    public:
        explicit ExpansionRewriter(GenericExpander& owner) : owner_(owner) {
        }

    protected:
        bool EnterTopLevel(std::unique_ptr<TopLevel>&) override {
            ++top_level_entry_;
            return true;
        }

        void LeaveTopLevel(std::unique_ptr<TopLevel>&) override {
            --top_level_entry_;
        }

        bool EnterExpressionInitializer(ExpressionInitializer* node) override {
            owner_.expand_expression(node->expr);
            return false;
        }

        bool EnterArrayInitializer(ArrayInitializer* node) override {
            for (std::unique_ptr<Initializer>& element : node->elements) {
                owner_.expand_initializer(element.get());
            }

            return false;
        }

        bool EnterBlock(Block* node) override {
            owner_.push_scope();

            for (std::unique_ptr<Statement>& child : node->statements) {
                auto* variable = dynamic_cast<VariableDeclaration*>(child.get());

                if (variable == nullptr || !variable->type.generic_ref ||
                    !variable->type.generic_ref->member.empty()) {
                    continue;
                }

                GenericRef reference = *variable->type.generic_ref;
                auto instance = owner_.ensure_instantiation(reference, true);

                if (!instance.has_value()) { continue; }

                auto member_count = owner_.instance_member_counts_.find(*instance);
                auto value_members = owner_.instance_value_members_.find(*instance);
                auto struct_members = owner_.instance_struct_members_.find(*instance);

                if (member_count == owner_.instance_member_counts_.end() ||
                    member_count->second != 1 ||
                    value_members == owner_.instance_value_members_.end() ||
                    value_members->second.size() != 1 ||
                    (struct_members != owner_.instance_struct_members_.end() &&
                        !struct_members->second.empty())) {
                    continue;
                }

                GenericRef member_reference = reference;
                member_reference.member = value_members->second.front();
                member_reference.member_scope_access = true;

                std::string target_name = *instance + "$" +
                    value_members->second.front();
                auto target = owner_.instance_variables_.find(target_name);
                const bool target_is_const =
                    target != owner_.instance_variables_.end() &&
                    target->second != nullptr &&
                    (target->second->type.is_const ||
                        (target->second->type.kind == TypeKind::Array &&
                            target->second->type.element_type &&
                            target->second->type.element_type->is_const));

                auto apply_target_initializer = [&]() {
                    if (target == owner_.instance_variables_.end() ||
                        target->second == nullptr ||
                        variable->initializer == nullptr) {
                        return;
                    }

                    target->second->initializer =
                        std::move(variable->initializer);

                    auto substitution =
                        owner_.instance_substitutions_.find(*instance);
                    if (target_is_const && substitution !=
                        owner_.instance_substitutions_.end()) {
                        ConstexprValue value;
                        ConstexprInterpreter interpreter =
                            owner_.make_constexpr_interpreter(
                                substitution->second);
                        if (interpreter.evaluate_initializer(
                            target->second->initializer.get(),
                            target->second->type, value)) {
                            owner_.constant_member_values_[target_name] =
                                std::move(value);
                        } else {
                            owner_.constant_member_values_.erase(target_name);
                            if (interpreter.resource_budget_exhausted()) {
                                owner_.constexpr_resource_budget_exhausted_ = true;
                                owner_.had_error_ = true;
                            }
                        }
                    }
                };

                auto* expression_initializer = dynamic_cast<ExpressionInitializer*>(
                    variable->initializer.get());

                if (expression_initializer != nullptr) {
                    if (target_is_const) {
                        apply_target_initializer();
                        child = std::make_unique<InstantiationStatement>(
                            variable->location, std::move(reference));
                        continue;
                    }

                    auto assignment = std::make_unique<AssignmentExpression>(
                        variable->location,
                        std::make_unique<PrimaryExpression>(
                            variable->location, std::move(member_reference)),
                        AssignmentExpression::Operator::Assign,
                        std::move(expression_initializer->expr));
                    auto statement = std::make_unique<ExpressionStatement>(
                        variable->location, std::move(assignment));
                    std::vector<std::unique_ptr<Statement>> replacement;
                    replacement.push_back(std::move(statement));
                    child = std::make_unique<Block>(variable->location,
                        std::move(replacement));
                    continue;
                }

                apply_target_initializer();

                child = std::make_unique<InstantiationStatement>(
                    variable->location, std::move(reference));
            }

            for (std::unique_ptr<Statement>& child : node->statements) {
                if (auto* vd = dynamic_cast<VariableDeclaration*>(child.get())) {
                    if (owner_.short_scopes_.back().count(vd->name) != 0) {
                        owner_.report(vd->location,
                            ErrorCode::GenericShortNameConflict,
                            std::vector<std::string>{ vd->name });
                    }
                    owner_.declare_name(vd->name);
                } else if (auto* sd = dynamic_cast<StructDefinition*>(child.get())) {
                    if (owner_.short_scopes_.back().count(sd->name) != 0) {
                        owner_.report(sd->location,
                            ErrorCode::GenericShortNameConflict,
                            std::vector<std::string>{ sd->name });
                    }
                    owner_.declare_name(sd->name);
                } else if (auto* def = dynamic_cast<FunctionDefinition*>(child.get())) {
                    if (owner_.short_scopes_.back().count(def->name) != 0) {
                        owner_.report(def->location,
                            ErrorCode::GenericShortNameConflict,
                            std::vector<std::string>{ def->name });
                    }
                    owner_.declare_name(def->name);
                } else if (auto* alias = dynamic_cast<TypeAliasDeclaration*>(child.get())) {
                    if (owner_.short_scopes_.back().count(alias->name) != 0) {
                        owner_.report(alias->location,
                            ErrorCode::GenericShortNameConflict,
                            std::vector<std::string>{ alias->name });
                    }
                    owner_.declare_name(alias->name);
                }
            }

            for (std::unique_ptr<Statement>& child : node->statements) {
                owner_.expand_statement(child.get());
            }

            std::vector<std::unique_ptr<Statement>> kept;
            kept.reserve(node->statements.size());

            for (std::unique_ptr<Statement>& child : node->statements) {
                if (dynamic_cast<InstantiationStatement*>(child.get()) != nullptr) {
                    continue;
                }

                kept.push_back(std::move(child));
            }

            node->statements = std::move(kept);
            owner_.pop_scope();
            return false;
        }

        bool EnterVariableDeclaration(VariableDeclaration* node) override {
            owner_.resolve_type(node->type, node->location);

            if (top_level_entry_ > 0 && node->array_size_expr) {
                owner_.expand_expression(node->array_size_expr);
            }

            owner_.expand_initializer(node->initializer.get());
            return false;
        }

        bool EnterStructDefinition(StructDefinition* node) override {
            owner_.struct_defs_[node->name] = node;

            for (StructDefinition::Member& member : node->members) {
                owner_.resolve_type(member.type, node->location);

                if (member.array_size_expr) {
                    owner_.expand_expression(member.array_size_expr);
                }

                if (member.function_pointer_type.has_value()) {
                    owner_.resolve_type(*member.function_pointer_type, node->location);
                }

                owner_.expand_initializer(member.initializer.get());
            }

            for (std::unique_ptr<SpecialMemberFunction>& smf : node->special_members) {
                for (Type& parameter : smf->parameters) {
                    owner_.resolve_type(parameter, smf->location);
                }

                owner_.resolve_type(smf->parameter_type, smf->location);

                if (top_level_entry_ > 0) {
                    for (std::unique_ptr<Expression>& value : smf->parameter_defaults) {
                        owner_.expand_expression(value);
                    }

                    owner_.push_scope();

                    if (!smf->parameter_name.empty()) {
                        owner_.declare_name(smf->parameter_name);
                    }

                    for (const std::string& name : smf->parameter_names) {
                        owner_.declare_name(name);
                    }
                }

                owner_.expand_statement(smf->body.get());

                if (top_level_entry_ > 0) {
                    owner_.pop_scope();
                }
            }

            return false;
        }

        bool EnterFunctionDefinition(FunctionDefinition* node) override {
            if (top_level_entry_ == 0) {
                return false;
            }

            owner_.register_function_definition(node);
            owner_.resolve_type(node->return_type, node->location);

            for (Type& parameter : node->parameters) {
                owner_.resolve_type(parameter, node->location);
            }

            for (std::unique_ptr<Expression>& value : node->param_defaults) {
                owner_.expand_expression(value);
            }

            owner_.push_scope();

            for (const std::string& name : node->param_names) {
                if (!name.empty()) {
                    owner_.declare_name(name);
                }
            }

            owner_.expand_statement(node->body.get());
            owner_.pop_scope();
            return false;
        }

        bool EnterIfStatement(IfStatement* node) override {
            owner_.expand_expression(node->condition);
            owner_.expand_statement(node->then_block.get());
            owner_.expand_statement(node->else_block.get());
            return false;
        }

        bool EnterForStatement(ForStatement* node) override {
            owner_.push_scope();

            if (node->init) {
                if (auto* vd = dynamic_cast<VariableDeclaration*>(node->init.get())) {
                    owner_.declare_name(vd->name);
                }

                owner_.expand_statement(node->init.get());
            }

            owner_.expand_expression(node->condition);
            owner_.expand_expression(node->step);
            owner_.expand_statement(node->body.get());
            owner_.pop_scope();
            return false;
        }

        bool EnterWhileStatement(WhileStatement* node) override {
            owner_.expand_expression(node->condition);
            owner_.expand_statement(node->body.get());
            return false;
        }

        bool EnterSwitchCaseStatement(SwitchCaseStatement* node) override {
            owner_.expand_expression(node->condition);

            for (SwitchCaseStatement::Clause& clause : node->clauses) {
                owner_.expand_expression(clause.condition);
                owner_.push_scope();

                for (std::unique_ptr<Statement>& child : clause.statements) {
                    if (auto* vd = dynamic_cast<VariableDeclaration*>(child.get())) {
                        owner_.declare_name(vd->name);
                    } else if (auto* sd = dynamic_cast<StructDefinition*>(child.get())) {
                        owner_.declare_name(sd->name);
                    } else if (auto* def = dynamic_cast<FunctionDefinition*>(child.get())) {
                        owner_.declare_name(def->name);
                    } else if (auto* alias = dynamic_cast<TypeAliasDeclaration*>(child.get())) {
                        owner_.declare_name(alias->name);
                    }
                }

                for (std::unique_ptr<Statement>& child : clause.statements) {
                    owner_.expand_statement(child.get());
                }

                std::vector<std::unique_ptr<Statement>> kept;
                kept.reserve(clause.statements.size());

                for (std::unique_ptr<Statement>& child : clause.statements) {
                    if (dynamic_cast<InstantiationStatement*>(child.get()) != nullptr) {
                        continue;
                    }

                    kept.push_back(std::move(child));
                }

                clause.statements = std::move(kept);
                owner_.pop_scope();
            }

            return false;
        }

        bool EnterReturnStatement(ReturnStatement* node) override {
            owner_.expand_expression(node->value);
            return false;
        }

        bool EnterExpressionStatement(ExpressionStatement* node) override {
            owner_.resolve_type_candidate(node);
            owner_.expand_expression(node->expr);
            return false;
        }

        bool EnterDestructStatement(DestructStatement* node) override {
            owner_.expand_expression(node->target);
            return false;
        }

        bool EnterInstantiationStatement(InstantiationStatement* node) override {
            owner_.ensure_instantiation(node->reference,
                node->reference.member.empty());
            return false;
        }

        bool EnterExternDeclaration(ExternDeclaration* node) override {
            owner_.resolve_type(node->return_type, node->location);

            for (Type& parameter : node->parameters) {
                owner_.resolve_type(parameter, node->location);
            }

            return false;
        }

        bool EnterAccessNamespaceStatement(AccessNamespaceStatement* node) override {
            for (const std::string& name :
                owner_.namespaces_.access_names(node)) {
                if (owner_.short_scopes_.back().count(name) != 0) {
                    owner_.report(node->location,
                        ErrorCode::AccessNamespaceNameConflict,
                        std::vector<std::string>{ name });
                }
                owner_.declare_name(name);
            }
            return false;
        }

        bool EnterGenericDefinition(GenericDefinition*) override { return false; }

        bool EnterNamespaceDefinition(NamespaceDefinition*) override {
            return false;
        }

        bool EnterAdditionNamespaceStatement(AdditionNamespaceStatement*) override {
            return false;
        }

        bool EnterConditionDefinition(ConditionDefinition*) override { return false; }

        bool EnterConditionalBlock(ConditionalBlock*) override { return false; }

        bool EnterTopLevelBlock(TopLevelBlock*) override { return false; }

        bool EnterEmitStatement(EmitStatement*) override { return false; }

    private:
        GenericExpander& owner_;
        int top_level_entry_ = 0;
    };

    void GenericExpander::expand_initializer(Initializer* init) {
        if (init == nullptr) { return; }
        if (poisoned_node(init)) { return; }
        PoisonGuard guard(*this, init);

        std::unique_ptr<Initializer> holder(init);
        ExpansionRewriter rewriter(*this);
        rewriter.rewrite_initializer(holder);
        holder.release();
    }

    void GenericExpander::expand_statement(Statement* stmt) {
        if (stmt == nullptr) { return; }
        if (poisoned_node(stmt)) { return; }
        PoisonGuard guard(*this, stmt);

        std::unique_ptr<Statement> holder(stmt);
        ExpansionRewriter rewriter(*this);
        rewriter.rewrite_statement(holder);
        holder.release();
    }

    void GenericExpander::expand_top_level(TopLevel* node) {
        if (node == nullptr) { return; }
        if (poisoned_node(node)) { return; }
        PoisonGuard guard(*this, node);

        std::unique_ptr<TopLevel> holder(node);
        ExpansionRewriter rewriter(*this);
        rewriter.rewrite_top_level(holder);
        holder.release();
    }

    void GenericExpander::record_constant_variable(
        VariableDeclaration* variable, const std::string& name,
        const Substitution& sub) {
        if (variable == nullptr || variable->initializer == nullptr) {
            return;
        }

        const bool is_const = variable->type.is_const ||
            (variable->type.kind == TypeKind::Array &&
                variable->type.element_type &&
                variable->type.element_type->is_const);
        if (!is_const) { return; }

        ConstexprInterpreter interpreter =
            make_constexpr_interpreter(sub);
        ConstexprValue value;
        bool evaluated = interpreter.evaluate_initializer(
            variable->initializer.get(), variable->type, value);
        if (!evaluated && variable->type.kind == TypeKind::Reflect) {
            auto* expression =
                dynamic_cast<ExpressionInitializer*>(
                    variable->initializer.get());
            if (expression != nullptr) {
                evaluated = evaluate_constexpr_with_substitution(
                    expression->expr.get(), sub, value);
            }
        }

        if (evaluated) {
            constant_member_values_[name] = std::move(value);
        } else if (interpreter.resource_budget_exhausted()) {
            constexpr_resource_budget_exhausted_ = true;
            had_error_ = true;
        }
    }

    bool GenericExpander::expand(AST::Program* program) {
        if (program == nullptr) { return false; }
        program_ = program;
        had_error_ = false;
        constexpr_resource_budget_exhausted_ = false;
        poisoned_.clear();
        deferred_instantiations_.clear();
        deferred_instantiation_frames_.clear();
        queued_deferred_instantiations_.clear();
        instantiation_parent_targets_.clear();
        deferred_constant_patterns_.clear();
        draining_deferred_instantiations_ = false;
        push_scope();
        collect_declarations();
        Substitution empty_substitution;
        std::function<void(
            const std::vector<std::unique_ptr<TopLevel>>&,
            const std::string&)> collect_constants;
        collect_constants = [&](
            const std::vector<std::unique_ptr<TopLevel>>& nodes,
            const std::string& prefix) {
            for (const auto& top : nodes) {
                if (auto* variable =
                    dynamic_cast<VariableDeclaration*>(top.get())) {
                    record_constant_variable(variable,
                        prefix + variable->name, empty_substitution);
                } else if (auto* ns =
                    dynamic_cast<NamespaceDefinition*>(top.get())) {
                    collect_constants(ns->members,
                        prefix + ns->name + "::");
                } else if (auto* addition =
                    dynamic_cast<AdditionNamespaceStatement*>(top.get())) {
                    std::string path;
                    for (const std::string& part : addition->path) {
                        path += part + "::";
                    }
                    collect_constants(addition->members, prefix + path);
                }
            }
        };
        collect_constants(program_->top_levels, std::string());
        collect_generic_definitions();
        std::vector<std::unique_ptr<TopLevel>> output;
        output.reserve(program_->top_levels.size());
        output_ = &output;
        for (auto& top : program_->top_levels) {
            if (dynamic_cast<GenericDefinition*>(top.get()) != nullptr) {
                continue;
            }
            if (auto* inst = dynamic_cast<InstantiationStatement*>(top.get())) {
                ensure_instantiation(inst->reference, inst->reference.member.empty());
                drain_deferred_instantiations();
                continue;
            }
            expand_top_level(top.get());
            drain_deferred_instantiations();
            if (auto* variable =
                    dynamic_cast<VariableDeclaration*>(top.get())) {
                record_constant_variable(variable,
                    variable->name, empty_substitution);
            }
            output.push_back(std::move(top));
        }
        finalize_deferred_constant_patterns();
        output_ = nullptr;
        pop_scope();
        program_->top_levels = std::move(output);
        return !had_error_;
    }

}
