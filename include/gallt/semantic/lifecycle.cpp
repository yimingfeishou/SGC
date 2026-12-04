#include "lifecycle.hpp"
#include "diagnosed_registry.hpp"
#include "lifecycle_detail.hpp"
#include <algorithm>
#include <cstdlib>
#include <cstdio>
#include <functional>

using namespace gallt::AST;

namespace gallt {
    using namespace lifecycle_detail;

    LifecycleLowering::LifecycleLowering(DiagnosticEngine& diag) : diag_(diag) {}

    LifecycleLowering::PoisonGuard::PoisonGuard(LifecycleLowering& pass,
        const AST::Node* node)
        : pass_(pass), node_(node), errors_(pass.diag_.error_count()) {}

    LifecycleLowering::PoisonGuard::~PoisonGuard() {
        if (node_ != nullptr && pass_.diag_.error_count() != errors_) {
            pass_.poison_node(node_);
        }
    }

    void LifecycleLowering::report_template(SourceLocation loc, ErrorCode code,
        const std::vector<std::string>& values) {
        if (!diagnosed_registry::reported_by_earlier_stage(diag_, loc,
            SemanticStage::Lifecycle)) {
            diag_.report_error_template(loc, code, values);
        }

        diagnosed_registry::record(diag_, loc, SemanticStage::Lifecycle);
        had_error_ = true;
    }

    void LifecycleLowering::report(SourceLocation loc, ErrorCode code,
        const std::string& message) {
        if (!diagnosed_registry::reported_by_earlier_stage(diag_, loc,
            SemanticStage::Lifecycle)) {
            diag_.report_error(loc, code, message);
        }

        diagnosed_registry::record(diag_, loc, SemanticStage::Lifecycle);
        had_error_ = true;
    }

    void LifecycleLowering::collect_structs() {
        struct_order_.clear();

        std::function<void(Statement*, AST::TopLevel*)> walk =
            [&](Statement* stmt, AST::TopLevel* anchor) {
            if (stmt == nullptr) { return; }
            if (auto* def = dynamic_cast<StructDefinition*>(stmt)) {
                register_struct_definition(def, anchor);
            }

            if (auto* block = dynamic_cast<Block*>(stmt)) {
                for (auto& inner : block->statements) { walk(inner.get(), anchor); }
            } else if (auto* ifs = dynamic_cast<IfStatement*>(stmt)) {
                walk(ifs->then_block.get(), anchor);
                if (ifs->else_block) { walk(ifs->else_block.get(), anchor); }
            } else if (auto* for_ = dynamic_cast<ForStatement*>(stmt)) {
                if (for_->init) { walk(for_->init.get(), anchor); }
                if (for_->body) { walk(for_->body.get(), anchor); }
            } else if (auto* while_ = dynamic_cast<WhileStatement*>(stmt)) {
                if (while_->body) { walk(while_->body.get(), anchor); }
            } else if (auto* switch_ = dynamic_cast<SwitchCaseStatement*>(stmt)) {
                for (auto& clause : switch_->clauses) {
                    for (auto& child : clause.statements) { walk(child.get(), anchor); }
                }
            }
        };

        for (auto& top : program_->top_levels) {
            if (auto* def = dynamic_cast<StructDefinition*>(top.get())) {
                register_struct_definition(def, top.get());
                for (auto& member : def->special_members) {
                    walk(member->body.get(), top.get());
                }
            } else if (auto* func = dynamic_cast<FunctionDefinition*>(top.get())) {
                if (func->body != nullptr) { walk(func->body.get(), top.get()); }
            }
        }

        bool changed = true;

        while (changed) {
            changed = false;

            auto propagate = [&](StructInfo& info) {
                if (info.def->needs_destruction) { return; }
                if (info.def->no_dtor) { return; }

                for (const auto& member : info.def->members) {
                    if (type_needs_destruction(member.type)) {
                        info.def->needs_destruction = true;
                        changed = true;
                        break;
                    }
                }
            };

            for (auto& pair : structs_) { propagate(pair.second); }
            for (auto& pair : local_structs_) { propagate(pair.second); }
        }
    }

    void LifecycleLowering::register_struct_definition(StructDefinition* def,
        AST::TopLevel* anchor) {
        if (def == nullptr) { return; }
        auto existing = structs_.find(def->name);
        if ((existing != structs_.end() && existing->second.def == def) ||
            local_structs_.count(def) != 0) {
            return;
        }

        std::string lifecycle_name = def->name;
        const bool duplicate = existing != structs_.end();
        if (duplicate) {
            lifecycle_name += "$" + std::to_string(++duplicate_struct_counts_[def->name]);
        }

        auto prepare = [&](StructInfo& info) {
            info.def = def;
            info.anchor = anchor;
            info.no_copy = def->no_copy;
            info.no_move = def->no_move;

            for (const auto& member : def->special_members) {
                if (member->kind == SpecialMemberFunction::Kind::Destructor) {
                    def->needs_destruction = true;
                }
            }

            for (auto& member : def->special_members) {
                switch (member->kind) {
                case SpecialMemberFunction::Kind::Constructor:
                    info.constructors.push_back(member.get());
                    {
                        std::vector<bool> defaults;
                        defaults.reserve(member->parameter_defaults.size());
                        for (const std::unique_ptr<Expression>& value :
                            member->parameter_defaults) {
                            defaults.push_back(value != nullptr);
                        }
                        info.ctor_defaults.push_back(std::move(defaults));
                    }
                    break;
                case SpecialMemberFunction::Kind::Destructor:
                    if (info.destructor != nullptr) {
                        report_template(member->location, ErrorCode::SpecialMemberRedefined,
                            { "destructor" });
                    } else {
                        info.destructor = member.get();
                    }
                    break;
                case SpecialMemberFunction::Kind::CopyConstructor:
                    if (info.copy_constructor != nullptr) {
                        report_template(member->location, ErrorCode::SpecialMemberRedefined,
                            { "copy_constructor" });
                    } else {
                        info.copy_constructor = member.get();
                    }
                    break;
                case SpecialMemberFunction::Kind::MoveConstructor:
                    if (info.move_constructor != nullptr) {
                        report_template(member->location, ErrorCode::SpecialMemberRedefined,
                            { "move_constructor" });
                    } else {
                        info.move_constructor = member.get();
                    }
                    break;
                case SpecialMemberFunction::Kind::CopyAssignment:
                    if (info.copy_assignment != nullptr) {
                        report_template(member->location, ErrorCode::SpecialMemberRedefined,
                            { "copy_assignment" });
                    } else {
                        info.copy_assignment = member.get();
                    }
                    break;
                case SpecialMemberFunction::Kind::MoveAssignment:
                    if (info.move_assignment != nullptr) {
                        report_template(member->location, ErrorCode::SpecialMemberRedefined,
                            { "move_assignment" });
                    } else {
                        info.move_assignment = member.get();
                    }
                    break;
                }
            }

            std::string ctor_overload = "__sgc_ctor$" + lifecycle_name;
            for (std::size_t i = 0; i < info.constructors.size(); ++i) {
                info.ctor_names.push_back(ctor_overload);
            }

            info.dtor_name = "__sgc_dtor$" + lifecycle_name;
            info.copy_ctor_name = "__sgc_copyctor$" + lifecycle_name;
            info.move_ctor_name = "__sgc_movector$" + lifecycle_name;
            info.copy_assign_name = "__sgc_copyassign$" + lifecycle_name;
            info.move_assign_name = "__sgc_moveassign$" + lifecycle_name;
        };

        StructInfo info;
        prepare(info);
        if (duplicate) {
            local_structs_.emplace(def, std::move(info));
        } else {
            struct_defs_[def->name] = def;
            structs_.emplace(def->name, std::move(info));
        }
        struct_order_.push_back(def);
    }

    LifecycleLowering::StructInfo* LifecycleLowering::find_struct_info(
        const std::string& name) {
        for (auto scope = struct_lookup_scopes_.rbegin();
            scope != struct_lookup_scopes_.rend(); ++scope) {
            auto found = scope->find(name);
            if (found != scope->end()) { return found->second; }
        }
        auto found = structs_.find(name);
        return found == structs_.end() ? nullptr : &found->second;
    }

    bool LifecycleLowering::constructor_accepts_argument_count(
        const StructInfo& info, std::size_t index,
        std::size_t argument_count) const {
        if (index >= info.constructors.size() ||
            index >= info.ctor_defaults.size()) {
            return false;
        }

        const std::size_t parameter_count =
            info.constructors[index]->parameters.size();
        if (argument_count > parameter_count) {
            return false;
        }

        const std::vector<bool>& defaults = info.ctor_defaults[index];
        for (std::size_t i = argument_count; i < parameter_count; ++i) {
            if (i >= defaults.size() || !defaults[i]) {
                return false;
            }
        }

        return true;
    }

    int LifecycleLowering::default_constructor_index(
        const StructInfo& info) const {
        int result = -1;

        for (std::size_t i = 0; i < info.constructors.size(); ++i) {
            if (constructor_accepts_argument_count(info, i, 0)) {
                if (result >= 0) {
                    return -1;
                }
                result = static_cast<int>(i);
            }
        }

        return result;
    }

    void LifecycleLowering::register_visible_struct(AST::StructDefinition* def) {
        if (def == nullptr || struct_lookup_scopes_.empty()) { return; }
        auto local = local_structs_.find(def);
        if (local != local_structs_.end()) {
            struct_lookup_scopes_.back()[def->name] = &local->second;
            return;
        }
        auto global = structs_.find(def->name);
        if (global != structs_.end() && global->second.def == def) {
            struct_lookup_scopes_.back()[def->name] = &global->second;
        }
    }

    void LifecycleLowering::push_struct_lookup_scope() {
        struct_lookup_scopes_.emplace_back();
    }

    void LifecycleLowering::pop_struct_lookup_scope() {
        if (!struct_lookup_scopes_.empty()) {
            struct_lookup_scopes_.pop_back();
        }
    }

    void LifecycleLowering::mark_needs_destruction(const std::string& name) {
        auto it = structs_.find(name);
        if (it == structs_.end()) { return; }
        it->second.def->needs_destruction = true;
    }

    bool LifecycleLowering::has_destructor(const std::string& struct_name) const {
        auto it = structs_.find(struct_name);
        if (it == structs_.end()) { return false; }
        return it->second.def->needs_destruction;
    }

    bool LifecycleLowering::type_needs_destruction(const AST::Type& type) const {
        switch (type.kind) {
        case TypeKind::String:
            return false;
        case TypeKind::Struct:
            if (auto it = structs_.find(type.struct_name);
                it != structs_.end() && it->second.def->no_dtor) {
                return false;
            }
            return has_destructor(type.struct_name);
        case TypeKind::Array:
            return type.element_type && type_needs_destruction(*type.element_type);
        case TypeKind::Pointer:
            return false;
        default:
            return false;
        }
    }

    bool LifecycleLowering::is_copyable(const AST::Type& type) const {
        switch (type.kind) {
        case TypeKind::Array:
            return type.element_type ? is_copyable(*type.element_type) : true;
        case TypeKind::Struct: {
            auto it = structs_.find(type.struct_name);
            if (it == structs_.end()) { return true; }
            if (it->second.no_copy) { return false; }

            for (const auto& member : it->second.def->members) {
                if (!is_copyable(member.type)) { return false; }
            }

            return true;
        }
        default:
            return true;
        }
    }

    bool LifecycleLowering::is_movable(const AST::Type& type) const {
        switch (type.kind) {
        case TypeKind::Array:
            return type.element_type ? is_movable(*type.element_type) : true;
        case TypeKind::Struct: {
            auto it = structs_.find(type.struct_name);
            if (it == structs_.end()) { return true; }
            if (it->second.no_move) { return false; }

            for (const auto& member : it->second.def->members) {
                if (!is_movable(member.type)) { return false; }
            }

            return true;
        }
        default:
            return true;
        }
    }

    void LifecycleLowering::validate_special_members() {
        std::vector<StructInfo*> infos;
        for (auto& pair : structs_) { infos.push_back(&pair.second); }
        for (auto& pair : local_structs_) { infos.push_back(&pair.second); }

        for (StructInfo* info_ptr : infos) {
            StructInfo& info = *info_ptr;
            const std::string& name = info.def->name;

            auto check_pointer_param = [&](SpecialMemberFunction* member, const char* what) {
                if (member == nullptr) { return; }
                const AST::Type& param = member->parameter_type;
                bool ok = param.kind == TypeKind::Pointer && param.pointee_type &&
                    param.pointee_type->kind == TypeKind::Struct &&
                    param.pointee_type->struct_name == name;

                if (!ok) {
                    report_template(member->location, ErrorCode::SpecialMemberParamMismatch,
                        { what, name + "*", param.to_string() });
                }
            };

            check_pointer_param(info.copy_constructor, "copy_constructor");
            check_pointer_param(info.move_constructor, "move_constructor");
            check_pointer_param(info.copy_assignment, "copy_assignment");
            check_pointer_param(info.move_assignment, "move_assignment");

            for (std::size_t i = 0; i < info.constructors.size(); ++i) {
                for (std::size_t j = i + 1; j < info.constructors.size(); ++j) {
                    const auto& a = info.constructors[i]->parameters;
                    const auto& b = info.constructors[j]->parameters;
                    if (a.size() != b.size()) { continue; }
                    bool same = true;

                    for (std::size_t k = 0; k < a.size(); ++k) {
                        if (!(a[k] == b[k])) { same = false; break; }
                    }

                    if (same) {
                        report_template(info.constructors[j]->location,
                            ErrorCode::SpecialMemberRedefined, { "constructor" });
                    }
                }
            }

            if (info.def->no_ctor && !info.constructors.empty()) {
                report_template(info.constructors.front()->location,
                    ErrorCode::NoConstructorViolation, { name });
            }

            if (info.def->no_dtor && info.destructor != nullptr) {
                report_template(info.destructor->location,
                    ErrorCode::NoDestructorViolation, { name });
            }

            if (info.def->no_copy) {
                if (info.copy_constructor != nullptr || info.copy_assignment != nullptr) {
                    report_template(info.def->location, ErrorCode::NoCopyViolation,
                        { name });
                }
            } else {
                if (info.def->no_copy_ctor && info.copy_constructor != nullptr) {
                    report_template(info.copy_constructor->location,
                        ErrorCode::NoCopyConstructorViolation, { name });
                }
                if (info.def->no_copy_assign && info.copy_assignment != nullptr) {
                    report_template(info.copy_assignment->location,
                        ErrorCode::NoCopyAssignmentViolation, { name });
                }
            }

            if (info.def->no_move) {
                if (info.move_constructor != nullptr || info.move_assignment != nullptr) {
                    report_template(info.def->location, ErrorCode::NoMoveViolation,
                        { name });
                }
            } else {
                if (info.def->no_move_ctor && info.move_constructor != nullptr) {
                    report_template(info.move_constructor->location,
                        ErrorCode::NoMoveConstructorViolation, { name });
                }
                if (info.def->no_move_assign && info.move_assignment != nullptr) {
                    report_template(info.move_assignment->location,
                        ErrorCode::NoMoveAssignmentViolation, { name });
                }
            }

            std::function<void(const Statement*)> scan_return = [&](const Statement* stmt) {
                if (stmt == nullptr) { return; }
                if (auto* ret = dynamic_cast<const ReturnStatement*>(stmt)) {
                    if (ret->value != nullptr) {
                    report_template(ret->location, ErrorCode::SpecialMemberReturnValue,
                        { "special_member" });
                    }
                    return;
                }

                if (auto* block = dynamic_cast<const Block*>(stmt)) {
                    for (const auto& child : block->statements) { scan_return(child.get()); }
                } else if (auto* ifs = dynamic_cast<const IfStatement*>(stmt)) {
                    scan_return(ifs->then_block.get());
                    scan_return(ifs->else_block.get());
                } else if (auto* fors = dynamic_cast<const ForStatement*>(stmt)) {
                    scan_return(fors->body.get());
                } else if (auto* whiles = dynamic_cast<const WhileStatement*>(stmt)) {
                    scan_return(whiles->body.get());
                } else if (auto* switches = dynamic_cast<const SwitchCaseStatement*>(stmt)) {
                    for (const auto& clause : switches->clauses) {
                        for (const auto& child : clause.statements) {
                            scan_return(child.get());
                        }
                    }
                }
            };

            for (auto* ctor : info.constructors) { scan_return(ctor->body.get()); }
            if (info.destructor) { scan_return(info.destructor->body.get()); }
            if (info.copy_constructor) { scan_return(info.copy_constructor->body.get()); }
            if (info.move_constructor) { scan_return(info.move_constructor->body.get()); }
            if (info.copy_assignment) { scan_return(info.copy_assignment->body.get()); }
            if (info.move_assignment) { scan_return(info.move_assignment->body.get()); }

            check_copy_constructor_source(info);
        }
    }

    void LifecycleLowering::check_copy_constructor_source(const StructInfo& info) {
        const SpecialMemberFunction* copy_constructor = info.copy_constructor;
        if (copy_constructor == nullptr || copy_constructor->body == nullptr) { return; }
        const std::string source = copy_constructor->parameter_name;
        if (source.empty()) { return; }

        std::unordered_set<std::string> shadowed;

        std::function<bool(const Expression*)> targets_source =
            [&](const Expression* expr) -> bool {
            if (expr == nullptr) { return false; }
            if (auto* prim = dynamic_cast<const PrimaryExpression*>(expr)) {
                if (prim->kind == PrimaryExpression::Kind::Parens) {
                    return targets_source(prim->paren_expr.get());
                }
                return prim->kind == PrimaryExpression::Kind::Identifier &&
                    prim->identifier == source && shadowed.count(source) == 0;
            }

            if (auto* post = dynamic_cast<const PostfixExpression*>(expr)) {
                switch (post->op) {
                case PostfixExpression::Operator::Dot:
                case PostfixExpression::Operator::Arrow:
                case PostfixExpression::Operator::Subscript:
                case PostfixExpression::Operator::Increment:
                case PostfixExpression::Operator::Decrement:
                    return targets_source(post->base.get());
                default:
                    return false;
                }
            }

            if (auto* un = dynamic_cast<const UnaryExpression*>(expr)) {
                if (un->op == UnaryExpression::Operator::Dereference) {
                    return targets_source(un->operand.get());
                }

                return false;
            }

            return false;
        };

        auto report_source_write = [&](SourceLocation loc) {
            report(loc, ErrorCode::ConstModification,
                "copy constructor must not modify its source object '" + source + "'");
        };

        std::function<void(const Expression*)> scan_expression =
            [&](const Expression* expr) {
            if (expr == nullptr) { return; }

            if (auto* assign = dynamic_cast<const AssignmentExpression*>(expr)) {
                if (targets_source(assign->left.get())) { report_source_write(assign->location); }
            }

            if (auto* prim = dynamic_cast<const PrimaryExpression*>(expr)) {
                scan_expression(prim->paren_expr.get());
                scan_expression(prim->heap_size.get());
                scan_expression(prim->placement_target.get());
                for (const auto& arg : prim->construct_args) { scan_expression(arg.get()); }
                return;
            }

            if (auto* post = dynamic_cast<const PostfixExpression*>(expr)) {
                if ((post->op == PostfixExpression::Operator::Increment ||
                    post->op == PostfixExpression::Operator::Decrement) &&
                    targets_source(post->base.get())) {
                    report_source_write(post->location);
                }

                scan_expression(post->base.get());
                scan_expression(post->subscript_expr.get());
                for (const auto& arg : post->arguments) { scan_expression(arg.get()); }
                return;
            }

            if (auto* un = dynamic_cast<const UnaryExpression*>(expr)) {
                if ((un->op == UnaryExpression::Operator::Increment ||
                    un->op == UnaryExpression::Operator::Decrement) &&
                    targets_source(un->operand.get())) {
                    report_source_write(un->location);
                }

                scan_expression(un->operand.get());
                return;
            }

            if (auto* e = dynamic_cast<const LogicalOrExpression*>(expr)) {
                scan_expression(e->left.get());
                scan_expression(e->right.get());
                return;
            }

            if (auto* e = dynamic_cast<const LogicalAndExpression*>(expr)) {
                scan_expression(e->left.get());
                scan_expression(e->right.get());
                return;
            }

            if (auto* e = dynamic_cast<const ComparisonExpression*>(expr)) {
                scan_expression(e->left.get());
                scan_expression(e->right.get());
                return;
            }

            if (auto* e = dynamic_cast<const AdditiveExpression*>(expr)) {
                scan_expression(e->left.get());
                scan_expression(e->right.get());
                return;
            }

            if (auto* e = dynamic_cast<const MultiplicativeExpression*>(expr)) {
                scan_expression(e->left.get());
                scan_expression(e->right.get());
                return;
            }

            if (auto* e = dynamic_cast<const PowerExpression*>(expr)) {
                scan_expression(e->left.get());
                scan_expression(e->right.get());
                return;
            }

            if (auto* e = dynamic_cast<const BitwiseExpression*>(expr)) {
                scan_expression(e->left.get());
                scan_expression(e->right.get());
                return;
            }

            if (auto* e = dynamic_cast<const ShiftExpression*>(expr)) {
                scan_expression(e->left.get());
                scan_expression(e->right.get());
                return;
            }

            if (auto* e = dynamic_cast<const ConditionalExpression*>(expr)) {
                scan_expression(e->condition.get());
                scan_expression(e->then_expr.get());
                scan_expression(e->else_expr.get());
                return;
            }

            if (auto* e = dynamic_cast<const CompileTimePropertyExpression*>(expr)) {
                scan_expression(e->receiver.get());
                for (const auto& arg : e->arguments) { scan_expression(arg.get()); }
                return;
            }
        };

        std::function<void(const Initializer*)> scan_initializer =
            [&](const Initializer* init) {
            if (init == nullptr) { return; }
            if (auto* expr_init = dynamic_cast<const ExpressionInitializer*>(init)) {
                scan_expression(expr_init->expr.get());
                return;
            }

            if (auto* arr_init = dynamic_cast<const ArrayInitializer*>(init)) {
                for (const auto& element : arr_init->elements) {
                    scan_initializer(element.get());
                }
            }
        };

        std::function<void(const Statement*)> scan_statement =
            [&](const Statement* stmt) {
            if (stmt == nullptr) { return; }
            if (auto* block = dynamic_cast<const Block*>(stmt)) {
                std::vector<std::string> introduced;

                for (const auto& child : block->statements) {
                    if (auto* decl = dynamic_cast<const VariableDeclaration*>(child.get())) {
                        if (shadowed.insert(decl->name).second) {
                            introduced.push_back(decl->name);
                        }
                    }

                    scan_statement(child.get());
                }

                for (const std::string& name : introduced) { shadowed.erase(name); }
                return;
            }

            if (auto* decl = dynamic_cast<const VariableDeclaration*>(stmt)) {
                scan_initializer(decl->initializer.get());
                scan_expression(decl->array_size_expr.get());
                return;
            }

            if (auto* expr_stmt = dynamic_cast<const ExpressionStatement*>(stmt)) {
                scan_expression(expr_stmt->expr.get());
                return;
            }

            if (auto* if_stmt = dynamic_cast<const IfStatement*>(stmt)) {
                scan_expression(if_stmt->condition.get());
                scan_statement(if_stmt->then_block.get());
                scan_statement(if_stmt->else_block.get());
                return;
            }

            if (auto* for_stmt = dynamic_cast<const ForStatement*>(stmt)) {
                std::vector<std::string> introduced;

                if (for_stmt->init != nullptr) {
                    if (auto* init_decl =
                        dynamic_cast<const VariableDeclaration*>(for_stmt->init.get())) {
                        if (shadowed.insert(init_decl->name).second) {
                            introduced.push_back(init_decl->name);
                        }
                    }
                    scan_statement(for_stmt->init.get());
                }

                scan_expression(for_stmt->condition.get());
                scan_expression(for_stmt->step.get());
                scan_statement(for_stmt->body.get());
                for (const std::string& name : introduced) { shadowed.erase(name); }
                return;
            }

            if (auto* while_stmt = dynamic_cast<const WhileStatement*>(stmt)) {
                scan_expression(while_stmt->condition.get());
                scan_statement(while_stmt->body.get());
                return;
            }

            if (auto* switch_stmt = dynamic_cast<const SwitchCaseStatement*>(stmt)) {
                scan_expression(switch_stmt->condition.get());

                for (const auto& clause : switch_stmt->clauses) {
                    scan_expression(clause.condition.get());
                    std::vector<std::string> introduced;

                    for (const auto& child : clause.statements) {
                        if (auto* decl = dynamic_cast<const VariableDeclaration*>(
                            child.get())) {
                            if (shadowed.insert(decl->name).second) {
                                introduced.push_back(decl->name);
                            }
                        }

                        scan_statement(child.get());
                    }

                    for (const std::string& name : introduced) { shadowed.erase(name); }
                }
                return;
            }

            if (auto* return_stmt = dynamic_cast<const ReturnStatement*>(stmt)) {
                scan_expression(return_stmt->value.get());
                return;
            }

            if (auto* destruct_stmt = dynamic_cast<const DestructStatement*>(stmt)) {
                scan_expression(destruct_stmt->target.get());
                return;
            }

            if (auto* emit_stmt = dynamic_cast<const EmitStatement*>(stmt)) {
                for (const auto& piece : emit_stmt->pieces) { scan_expression(piece.get()); }
                return;
            }
        };

        scan_statement(copy_constructor->body.get());
    }

    void LifecycleLowering::collect_declarations() {
        static const char* kNames[] = {
            "constructor", "destructor", "copy_constructor",
            "move_constructor", "copy_assignment", "move_assignment",
        };

        for (auto& top : program_->top_levels) {
            auto* func = dynamic_cast<FunctionDefinition*>(top.get());
            if (func == nullptr) { continue; }

            for (const char* special : kNames) {
                if (func->name == special) {
                    report_template(func->location, ErrorCode::SpecialMemberNameConflict,
                        { func->name });
                }
            }
        }
    }

    bool LifecycleLowering::run(AST::Program* program) {
        if (program == nullptr) { return false; }
        program_ = program;
        had_error_ = false;
        poisoned_.clear();
        collect_structs();
        collect_declarations();
        validate_special_members();
        lower_special_members();

        push_struct_lookup_scope();
        for (auto& top : program_->top_levels) {
            if (dynamic_cast<FunctionDefinition*>(top.get()) != nullptr) {
                auto* func = static_cast<FunctionDefinition*>(top.get());
                if (func->name.rfind("__sgc_", 0) == 0) { continue; }
            }
            rewrite_top_level(top.get());
        }
        pop_struct_lookup_scope();

        return !had_error_;
    }

}
