#include "compiler.hpp"
#include "export_manifest.hpp"
#include "../common/diagnostics.hpp"
#include "../common/token.hpp"
#include "../codegen/codegen.hpp"
#include "../lexer/lexer.hpp"
#include "../pal/platform.hpp"
#include "../parser/ast.hpp"
#include "../parser/parser.hpp"
#include "../semantic/generic_expander.hpp"
#include "../semantic/condition_compiler.hpp"
#include "../semantic/lifecycle.hpp"
#include "../semantic/namespace_lowering.hpp"
#include "../semantic/type_checker.hpp"
#include <algorithm>
#include <filesystem>
#include <functional>
#include <fstream>
#include <iostream>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace fs = std::filesystem;

namespace gallt {
namespace {

    std::optional<std::string> read_entire_file(const fs::path& path) {
        std::string content;
        if (!pal::read_file(pal::to_utf8(path.wstring()), content)) {
            return std::nullopt;
        }
        return content;
    }

    bool write_utf8_file(const fs::path& path, const std::string& content) {
        return pal::write_file(pal::to_utf8(path.wstring()), content);
    }

    bool contains_error_type(
        const std::unordered_map<const AST::Expression*, AST::Type>& types) {
        for (const auto& entry : types) {
            if (entry.second.is_error()) { return true; }
        }

        return false;
    }

    struct LoadedSource {
        std::shared_ptr<std::string> source;
        std::shared_ptr<std::string> name;
        std::unique_ptr<AST::Program> program;
        Parser::DeclaredNames declarations;
        fs::path canonical_path;
    };

    bool load_one_file(const fs::path& path, DiagnosticEngine& diag, LoadedSource& out,
        std::function<std::optional<Parser::DeclaredNames>(
            const std::string&)> guide_lookup) {
        auto bytes = read_entire_file(path);
        if (!bytes.has_value()) {
            diag.report_error(SourceLocation{}, ErrorCode::LibraryNotFound,
                "cannot open source file");
            return false;
        }

        *bytes = normalize_line_endings(*bytes, true);
        auto source = std::make_shared<std::string>(std::move(*bytes));
        auto name = std::make_shared<std::string>(pal::to_utf8(path.wstring()));

        std::vector<LineSplice> splices;
        auto spliced = std::make_shared<std::string>(
            splice_line_continuations(*source, splices));

        std::string_view source_view(*spliced);
        std::string_view name_view(*name);
        Lexer lexer(source_view, name_view, diag,
            splices.empty() ? nullptr : &splices);
        Parser parser(lexer, diag);

        if (guide_lookup) {
            parser.set_guide_declaration_lookup(std::move(guide_lookup));
        }
        out.source = spliced;
        out.name = name;
        out.program = parser.parse();

        if (out.program != nullptr) {
            out.declarations = parser.declarations();
        }

        return out.program != nullptr;
    }

    std::string normalize_library_reference(const std::string& library) {
        return pal::normalize_path(library);
    }

    struct RuntimeInput {
        RuntimeLinkMode mode = RuntimeLinkMode::None;
        std::string library;
    };

    std::optional<RuntimeInput> select_runtime_input(
        const CommandOptions& options) {
        RuntimeInput selected;
        selected.mode = options.runtime_link_mode;

        if (selected.mode == RuntimeLinkMode::None) {
            return selected;
        }

        std::string runtime_root;

        if (pal::environment_variable_defined("SGC_RUNTIME")) {
            runtime_root = pal::environment_variable("SGC_RUNTIME");
        } else {
            const std::string module_path = pal::executable_path();
            if (!module_path.empty()) {
                runtime_root = pal::join_path(pal::parent_path(module_path),
                    "runtime");
            }
        }

        if (!pal::directory_exists(runtime_root)) {
            return std::nullopt;
        }

        const bool static_crt = options.linker_mode == LinkerMode::Static;

        if (pal::is_windows()) {
            if (selected.mode == RuntimeLinkMode::Dynamic) {
                selected.library = pal::join_path(runtime_root,
                    "gallt_runtime_import_windows_x64.lib");
            } else if (static_crt) {
                selected.library = pal::join_path(runtime_root,
                    "gallt_runtime_windows_x64_static_crt.lib");
            } else {
                selected.library = pal::join_path(runtime_root,
                    "gallt_runtime_windows_x64.lib");
            }
        } else if (pal::is_linux()) {
            if (selected.mode == RuntimeLinkMode::Dynamic) {
                selected.library = pal::join_path(runtime_root,
                    "libgallt_runtime_linux_x64.so");
            } else {
                selected.library = pal::join_path(runtime_root,
                    "libgallt_runtime_linux_x64.a");
            }
        } else {
            return std::nullopt;
        }

        if (!pal::file_exists(selected.library)) {
            return std::nullopt;
        }

        return selected;
    }

    std::vector<std::pair<std::string, SourceLocation>> scan_guide_references(
        const fs::path& path, std::vector<std::shared_ptr<std::string>>& name_pool) {
        std::vector<std::pair<std::string, SourceLocation>> references;
        auto bytes = read_entire_file(path);
        if (!bytes.has_value()) { return references; }
        name_pool.push_back(std::make_shared<std::string>(
            pal::to_utf8(path.wstring())));
        DiagnosticEngine scratch;
        std::vector<LineSplice> splices;
        std::string normalized = normalize_line_endings(*bytes, false);
        std::string spliced = splice_line_continuations(normalized, splices);
        Lexer lexer(spliced, *name_pool.back(), scratch,
            splices.empty() ? nullptr : &splices);
        int emit_block_depth = 0;
        bool awaiting_emit_block = false;

        for (;;) {
            Token token = lexer.next_token();
            if (token.type == TokenType::EndOfFile) { break; }
            if (emit_block_depth > 0) {
                if (token.type == TokenType::LeftBrace) {
                    ++emit_block_depth;
                } else if (token.type == TokenType::RightBrace) {
                    --emit_block_depth;
                }
                continue;
            }
            if (awaiting_emit_block) {
                awaiting_emit_block = false;
                if (token.type == TokenType::LeftBrace) {
                    emit_block_depth = 1;
                    continue;
                }
            }
            if (token.type == TokenType::Keyword_Emit) {
                awaiting_emit_block = true;
                continue;
            }
            if (token.type != TokenType::Keyword_Guide) { continue; }
            Token literal = lexer.next_token();
            if (literal.type != TokenType::StringLiteral) {
                continue;
            }
            if (!is_quoted_string_lexeme(literal.lexeme)) { break; }
            std::string text(
                literal.lexeme.substr(1, literal.lexeme.size() - 2));

            references.emplace_back(std::move(text), token.location);
        }

        return references;
    }

    const std::vector<fs::path>& standard_library_dirs() {
        static const std::vector<fs::path> dirs = [] {
            std::vector<fs::path> out;

            for (const char* env : { "SGC_STDLIB", "SGC_SL" }) {
                std::string value = pal::environment_variable(env);
                if (!value.empty()) {
                    out.emplace_back(pal::to_wide(value));
                }
            }

            const std::string module_path = pal::executable_path();

            if (!module_path.empty()) {
                fs::path exe_dir(pal::to_wide(pal::parent_path(module_path)));
                out.push_back(exe_dir.parent_path() / L"sl");
                out.push_back(exe_dir / L"sl");
                out.push_back(exe_dir.parent_path() / L"SGC" / L"sl");
            }

            out.push_back(fs::path(L".") / L"sl");
            return out;
        }();

        return dirs;
    }

    std::optional<fs::path> resolve_guide_path(const std::string& guide,
        const fs::path& current_dir) {
        std::string normalized = normalize_library_reference(guide);
        fs::path referenced(pal::to_wide(normalized));

        if (referenced.is_absolute()) {
            if (pal::file_exists(normalized)) {
                return fs::path(pal::to_wide(pal::canonical_path(normalized)));
            }
            return std::nullopt;
        }

        fs::path local = current_dir / referenced;
        if (pal::file_exists(pal::to_utf8(local.wstring()))) {
            return fs::path(pal::to_wide(
                pal::canonical_path(pal::to_utf8(local.wstring()))));
        }

        for (const fs::path& dir : standard_library_dirs()) {
            fs::path candidate = dir / referenced;
            if (pal::file_exists(pal::to_utf8(candidate.wstring()))) {
                return fs::path(pal::to_wide(pal::canonical_path(
                    pal::to_utf8(candidate.wstring()))));
            }

            if (!referenced.has_parent_path()) {
                fs::path by_name = dir / referenced.filename();
                if (pal::file_exists(pal::to_utf8(by_name.wstring()))) {
                    return fs::path(pal::to_wide(pal::canonical_path(
                        pal::to_utf8(by_name.wstring()))));
                }
            }
        }

        return std::nullopt;
    }

}

    int run_compiler(const CommandOptions& options) {
        if (!options.positional.empty()) {
            std::cerr << "sgc: unexpected positional argument '" <<
                options.positional.front() <<
                "'; use --input <file> and --output <file>\n";
            return 2;
        }

        if (options.export_list_count > 1) {
            std::cerr << "sgc: --export-list may only be specified once\n";
            return 2;
        }

        if (options.export_file_count > 1) {
            std::cerr << "sgc: --export-file may only be specified once\n";
            return 2;
        }

        if (options.export_list.has_value() &&
            options.export_file.has_value()) {
            std::cerr
                << "sgc: --export-list and --export-file cannot be combined\n";
            return 2;
        }

        ExportPolicy export_policy;

        if (options.export_list.has_value()) {
            ExportParseResult parsed =
                parse_export_list(*options.export_list);
            if (!parsed.ok) {
                std::cerr << format_export_diagnostic(parsed.diagnostic)
                          << '\n';
                return 2;
            }
            export_policy = std::move(parsed.policy);
        } else if (options.export_file.has_value()) {
            ExportParseResult parsed =
                parse_export_file(*options.export_file);
            if (!parsed.ok) {
                std::cerr << format_export_diagnostic(parsed.diagnostic)
                          << '\n';
                return 2;
            }
            export_policy = std::move(parsed.policy);
        }

        if (options.input.empty()) {
            std::cerr << "sgc: no input file; use --input <file>\n";
            return pal::exit_failure_code();
        }

        std::string output_path = options.output.empty()
            ? pal::replace_extension(options.input,
                pal::default_executable_extension())
            : options.output;

        if (pal::extension(output_path).empty() &&
            pal::default_executable_extension()[0] != '\0') {
            output_path += pal::default_executable_extension();
        }

        const OutputKind output_kind = classify_output_path(output_path);
        const bool emit_entry_point = output_kind == OutputKind::Executable;
        fs::path main_path(pal::to_wide(options.input));
        fs::path canonical_main(pal::to_wide(pal::canonical_path(options.input)));

        DiagnosticEngine diag(options.max_error_count);
        auto error_count_text = [&diag]() {
            const std::size_t count = diag.error_count();
            return std::to_string(count) + (count == 1 ? " error" : " errors");
        };
        std::vector<LoadedSource> sources;
        std::vector<fs::path> visited;
        std::map<fs::path, Parser::DeclaredNames> declarations_by_path;
        std::vector<std::shared_ptr<std::string>> guide_name_pool;
        std::size_t main_index = 0;
        bool main_registered = false;

        std::function<bool(const fs::path&)> load_with_guides =
            [&](const fs::path& path) -> bool {
            fs::path canonical(pal::to_wide(
                pal::canonical_path(pal::to_utf8(path.wstring()))));
            if (std::find(visited.begin(), visited.end(), canonical) != visited.end()) {
                return true;
            }

            visited.push_back(canonical);

            for (const auto& reference : scan_guide_references(canonical,
                guide_name_pool)) {
                std::string gpath = normalize_library_reference(reference.first);
                std::optional<fs::path> resolved =
                    resolve_guide_path(gpath, canonical.parent_path());
                if (!resolved.has_value()) {
                    diag.report_error(reference.second, ErrorCode::LibraryNotFound,
                        "guide file not found: " + gpath);
                    return false;
                }
                if (!load_with_guides(*resolved)) {
                    return false;
                }
            }

            LoadedSource ls;
            ls.canonical_path = canonical;

            if (!options.quiet) {
                std::cout << (options.check_only ? "checking " : "compiling ")
                          << pal::to_utf8(canonical.wstring()) << "\n";
            }

            auto guide_lookup = [&](const std::string& reference)
                -> std::optional<Parser::DeclaredNames> {
                std::string gpath = normalize_library_reference(reference);
                auto resolved = resolve_guide_path(
                    gpath, canonical.parent_path());
                if (!resolved.has_value()) {
                    return std::nullopt;
                }
                fs::path guide_path(pal::to_wide(pal::canonical_path(
                    pal::to_utf8(resolved->wstring()))));
                auto found = declarations_by_path.find(guide_path);
                if (found == declarations_by_path.end()) {
                    return std::nullopt;
                }
                return found->second;
            };

            if (!load_one_file(canonical, diag, ls, guide_lookup)) {
                return false;
            }
            declarations_by_path[canonical] = ls.declarations;

            sources.push_back(std::move(ls));

            if (!main_registered && canonical == canonical_main) {
                main_index = sources.size() - 1;
                main_registered = true;
            }
            return true;
        };

        if (!load_with_guides(canonical_main)) {
            diag.print_all(std::cerr);
            return pal::exit_failure_code();
        }

        if (diag.has_errors()) {
            diag.report_note(SourceLocation{},
                "lexical and syntactic phases failed with " +
                error_count_text() +
                ", semantic passes and type checking skipped");
            diag.print_all(std::cerr);
            return pal::exit_failure_code();
        }

        std::vector<std::unique_ptr<AST::TopLevel>> all_nodes;
        std::unordered_map<fs::path, LoadedSource*> by_path;

        for (LoadedSource& ls : sources) {
            by_path[ls.canonical_path] = &ls;
        }

        std::unordered_set<fs::path> expanded;

        std::function<void(std::unique_ptr<AST::Statement>&, const fs::path&)>
            append_branch;
        std::function<void(std::vector<std::unique_ptr<AST::TopLevel>>&,
            const fs::path&)> append_list;

        append_branch = [&](std::unique_ptr<AST::Statement>& stmt,
            const fs::path& dir) {
            if (stmt == nullptr) { return; }

            if (auto* block = dynamic_cast<AST::TopLevelBlock*>(stmt.get())) {
                append_list(block->items, dir);
                return;
            }

            if (auto* conditional = dynamic_cast<AST::ConditionalBlock*>(stmt.get())) {
                append_branch(conditional->then_block, dir);
                append_branch(conditional->else_block, dir);
            }
        };

        append_list = [&](std::vector<std::unique_ptr<AST::TopLevel>>& nodes,
            const fs::path& dir) {
            std::vector<std::unique_ptr<AST::TopLevel>> kept;
            kept.reserve(nodes.size());

            for (std::unique_ptr<AST::TopLevel>& node : nodes) {
                if (node == nullptr) { continue; }

                if (auto* guide = dynamic_cast<AST::GuideStatement*>(node.get())) {
                    std::string gpath = normalize_library_reference(guide->path);
                    std::optional<fs::path> resolved = resolve_guide_path(gpath, dir);

                    if (resolved.has_value()) {
                        auto found = by_path.find(*resolved);

                        if (found != by_path.end() &&
                            expanded.insert(found->second->canonical_path).second) {
                            LoadedSource* guided = found->second;
                            append_list(guided->program->top_levels,
                                guided->canonical_path.parent_path());

                            for (std::unique_ptr<AST::TopLevel>& inner :
                                guided->program->top_levels) {
                                if (inner != nullptr) {
                                    kept.push_back(std::move(inner));
                                }
                            }
                        }
                    }

                    continue;
                }

                if (auto* member_block = dynamic_cast<AST::TopLevelBlock*>(node.get())) {
                    append_list(member_block->items, dir);
                    kept.push_back(std::move(node));
                    continue;
                }

                if (auto* conditional = dynamic_cast<AST::ConditionalBlock*>(node.get())) {
                    append_branch(conditional->then_block, dir);
                    append_branch(conditional->else_block, dir);
                    kept.push_back(std::move(node));
                    continue;
                }

                kept.push_back(std::move(node));
            }

            nodes = std::move(kept);
        };

        if (!sources.empty()) {
            LoadedSource* entry = &sources[main_index];

            if (expanded.insert(entry->canonical_path).second) {
                append_list(entry->program->top_levels,
                    entry->canonical_path.parent_path());

                for (std::unique_ptr<AST::TopLevel>& node : entry->program->top_levels) {
                    if (node != nullptr) { all_nodes.push_back(std::move(node)); }
                }
            }
        }

        SourceLocation fake_start;
        AST::Program combined(fake_start, std::move(all_nodes));

        ConditionCompiler conditions(diag);
        NamespaceLowering namespaces(diag);
        GenericExpander expander(diag, namespaces,
            options.instantiation_depth, options.constexpr_max_steps,
            options.constexpr_max_integer_exponent);
        LifecycleLowering lifecycle(diag);

        conditions.run(&combined);
        namespaces.run(&combined);
        expander.expand(&combined);
        namespaces.retry_unresolved(&combined);
        conditions.run(&combined);

        if (expander.resource_budget_exhausted()) {
            if (diag.has_errors()) {
                diag.report_note(SourceLocation{},
                    "semantic expansion failed with " +
                        error_count_text() +
                        ", type checking and code generation skipped");
            }
            diag.print_all(std::cerr);
            return pal::exit_failure_code();
        }

        if (expander.stack_probe_triggered()) {
            return pal::exit_failure_code();
        }

        lifecycle.run(&combined);

        TypeChecker checker(diag, emit_entry_point,
            options.constexpr_depth,
            options.constexpr_max_steps,
            options.constexpr_max_integer_exponent);

        checker.check_program(&combined);

        checker.apply_constexpr_folding(combined);

        if (diag.has_errors() || checker.has_errors()) {
            if (diag.has_errors()) {
                diag.report_note(SourceLocation{},
                    "semantic passes and type checking failed with " +
                    error_count_text() +
                    ", code generation skipped");
                diag.print_all(std::cerr);
            }
            return pal::exit_failure_code();
        }

        if (contains_error_type(checker.expression_types())) {
            diag.report_note(SourceLocation{},
                "type checking failed with an unresolved error type without a "
                "matching diagnostic, code generation skipped");
            diag.print_all(std::cerr);
            return pal::exit_failure_code();
        }

        CodeGenerator generator(&combined, checker.expression_types(),
            checker.resolved_functions(), checker.resolved_externs(),
            checker.resolved_operators(), checker.referenced_builtins(),
            &diag, options.debug_symbols_level,
            emit_entry_point,
            options.runtime_link_mode == RuntimeLinkMode::None,
            options.gallt_abi,
            &checker.constexpr_aggregate_initializers(),
            &export_policy);
        generator.generate();

        if (diag.has_errors()) {
            diag.report_note(SourceLocation{},
                "code generation failed with " +
                error_count_text() +
                ", artifact emission and linking skipped");
            diag.print_all(std::cerr);
            return pal::exit_failure_code();
        }

        if (!generator.export_validation_errors().empty()) {
            for (const ExportValidationError& error :
                generator.export_validation_errors()) {
                const ExportEntry* entry =
                    export_policy.find(error.symbol);
                if (entry != nullptr) {
                    std::cerr << format_export_diagnostic(
                        make_export_validation_diagnostic(*entry, error.kind))
                              << '\n';
                }
            }
            return 2;
        }

        if (output_kind == OutputKind::Executable &&
            !generator.visible_export_symbols().empty() &&
            !pal::executable_supports_dynamic_exports(
                options.linker_mode == LinkerMode::Static)) {
            const ExportEntry* entry = export_policy.find(
                generator.visible_export_symbols().front());
            if (entry != nullptr) {
                std::cerr << format_export_diagnostic(
                    make_export_validation_diagnostic(*entry,
                        ExportValidationErrorKind::InvalidLinkageAttribute))
                          << '\n';
            }
            return 2;
        }

        if (options.check_only) {
            std::cout << "check successful\n";
            return pal::exit_success_code();
        }

        const std::string temp_dir = pal::temporary_directory();
        const std::string unique = "sgc_" + pal::process_id_text();
        fs::path ir_path(pal::to_wide(
            pal::join_path(temp_dir, unique + ".ll")));
        std::optional<RuntimeInput> runtime_input =
            select_runtime_input(options);

        if (!runtime_input.has_value()) {
            std::cerr
                << "sgc: directory does not exist or library does not exist\n";
            return pal::exit_failure_code();
        }

        if (!write_utf8_file(ir_path, generator.ir())) {
            std::cerr << "sgc: cannot create temporary backend files ("
                << pal::file_error_text(pal::last_file_error()) << ")\n";
            return pal::exit_failure_code();
        }

        const std::string clang_path = pal::find_llvm_clang();

        std::string optimization_flag;

        switch (options.optimization_level) {
        case 0: optimization_flag = "-O0"; break;
        case 1: optimization_flag = "-O1"; break;
        case 3: optimization_flag = "-O3"; break;
        case 4: optimization_flag = "-Os"; break;
        case 2: optimization_flag = "-O2"; break;
        default: optimization_flag = "-O0"; break;
        }

        std::vector<std::string> runtime_arguments;

        if (runtime_input->mode != RuntimeLinkMode::None) {
            runtime_arguments = { "-x", "none", runtime_input->library };
        }

        std::vector<std::string> tool_args = {
            std::string("--target=") + pal::target_triple(),
            optimization_flag,
            "-Wno-override-module",
            "-Wno-deprecated-declarations",
            "-x", "ir",
            pal::to_utf8(ir_path.wstring()),
        };
        const std::vector<std::string> linker_arguments =
            pal::linker_selection_arguments();
        tool_args.insert(tool_args.begin() + 1, linker_arguments.begin(),
            linker_arguments.end());
        tool_args.insert(tool_args.end(), runtime_arguments.begin(),
            runtime_arguments.end());
        tool_args.push_back("-o");
        tool_args.push_back(output_path);

        if (output_kind == OutputKind::Executable) {
            const std::vector<std::string> stack_arguments =
                pal::stack_arguments(options.stack_size, options.commit_size);
            tool_args.insert(tool_args.end(), stack_arguments.begin(),
                stack_arguments.end());
            const std::vector<std::string> linker_mode_arguments =
                pal::linker_mode_arguments(
                    options.linker_mode == LinkerMode::Static);
            tool_args.insert(tool_args.end(), linker_mode_arguments.begin(),
                linker_mode_arguments.end());
        }

        if (runtime_input->mode == RuntimeLinkMode::Dynamic &&
            output_kind != OutputKind::StaticLibrary &&
            pal::is_linux()) {
            tool_args.push_back("-Wl,--enable-new-dtags,-rpath,$ORIGIN");
        }

        if (output_kind != OutputKind::StaticLibrary) {
            if (output_kind == OutputKind::DynamicLibrary) {
                tool_args.insert(tool_args.begin() + 2, "-shared");
            }

            std::vector<std::string> export_arguments;
            bool export_arguments_ok = true;
            if (output_kind == OutputKind::DynamicLibrary) {
                export_arguments_ok = pal::dynamic_library_export_arguments(
                    generator.visible_export_symbols(), export_arguments);
            } else {
                export_arguments_ok = pal::executable_dynamic_export_arguments(
                    generator.visible_export_symbols(),
                    options.linker_mode == LinkerMode::Static,
                    export_arguments);
            }
            if (!export_arguments_ok) {
                std::cerr << "sgc: cannot create temporary export configuration\n";
                return pal::exit_failure_code();
            }
            tool_args.insert(tool_args.end(), export_arguments.begin(),
                export_arguments.end());
        }

        const std::vector<std::string> compile_debug_arguments =
            pal::compile_debug_arguments(options.debug_symbols_level);
        tool_args.insert(tool_args.end(), compile_debug_arguments.begin(),
            compile_debug_arguments.end());
        const std::vector<std::string> link_debug_arguments =
            pal::link_debug_arguments(options.debug_symbols_level);
        tool_args.insert(tool_args.end(), link_debug_arguments.begin(),
            link_debug_arguments.end());

        bool reset_language = false;
        bool link_library_missing = false;
        std::vector<std::string> resolved_libraries;

        for (const std::string& lib : generator.link_libraries()) {
            std::string ref = normalize_library_reference(lib);
            std::string lib_path = ref;
            std::vector<std::string> bases;

            if (pal::is_absolute_path(lib_path)) {
                bases.push_back(std::string());
            } else {
                bases.push_back(pal::to_utf8(canonical_main.parent_path().wstring()));
                bases.push_back(pal::current_working_directory());

                for (const fs::path& dir : standard_library_dirs()) {
                    bases.push_back(pal::to_utf8(dir.wstring()));
                }

                const std::string module_path = pal::executable_path();

                if (!module_path.empty()) {
                    bases.push_back(pal::parent_path(module_path));
                }
            }

            std::vector<std::string> probes;

            if (pal::extension(lib_path).empty()) {
                probes.push_back(lib_path);
                probes.push_back(lib_path + pal::static_library_extension());
            } else {
                probes.push_back(lib_path);
                std::string extension = pal::extension(lib_path);
                for (char& c : extension) {
                    if (c >= 'A' && c <= 'Z') {
                        c = static_cast<char>(c - 'A' + 'a');
                    }
                }

                if (extension == ".lib" || extension == ".a") {
                    probes.push_back(pal::replace_extension(lib_path,
                        pal::static_library_extension()));
                } else if (extension == ".dll" || extension == ".so") {
                    probes.push_back(pal::replace_extension(lib_path,
                        pal::preferred_library_extension()));
                }
            }

            bool resolved = false;

            for (const std::string& base : bases) {
                for (const std::string& probe : probes) {
                    std::string candidate = base.empty()
                        ? probe
                        : pal::join_path(base, probe);
                    if (pal::file_exists(candidate)) {
                        resolved_libraries.push_back(candidate);
                        resolved = true;
                        break;
                    }
                }

                if (resolved) { break; }
            }

            if (!resolved) {
                link_library_missing = true;
                diag.report_error(SourceLocation{}, ErrorCode::LibraryNotFound,
                    "clib library not found: " + lib);
            }
        }

        if (link_library_missing) {
            diag.print_all(std::cerr);
            return pal::exit_failure_code();
        }

        std::string tool_output;
        int link_result = 0;
        std::vector<fs::path> object_paths;

        if (output_kind == OutputKind::StaticLibrary) {
            const std::string librarian = pal::find_llvm_librarian();
            if (!pal::file_exists(librarian)) {
                std::cerr << "sgc: LLVM librarian not found: " << librarian
                    << "\n";
                return pal::exit_failure_code();
            }
            object_paths.push_back(fs::path(pal::to_wide(
                pal::join_path(temp_dir,
                    unique + "_gallt" + pal::object_file_extension()))));
            const std::string gallt_object = pal::to_utf8(
                object_paths[0].wstring());

            std::vector<std::string> compile_common = {
                std::string("--target=") + pal::target_triple(),
                optimization_flag,
                "-Wno-override-module",
                "-Wno-deprecated-declarations",
                "-c",
            };
            std::vector<std::string> ir_compile = compile_common;
            ir_compile.push_back("-x");
            ir_compile.push_back("ir");
            ir_compile.push_back(pal::to_utf8(ir_path.wstring()));
            ir_compile.push_back("-o");
            ir_compile.push_back(gallt_object);
            const std::vector<std::string> ir_debug_arguments =
                pal::compile_debug_arguments(options.debug_symbols_level);
            ir_compile.insert(ir_compile.end(), ir_debug_arguments.begin(),
                ir_debug_arguments.end());
            link_result = pal::run_process(clang_path, ir_compile, &tool_output);

            if (link_result != 0) {
                if (!tool_output.empty()) { std::cerr << tool_output; }
                std::cerr << "sgc: LLVM backend failed with exit code "
                    << link_result << '\n';
                return link_result;
            }

            std::vector<std::string> archive_members;
            archive_members.push_back(gallt_object);

            if (runtime_input->mode == RuntimeLinkMode::Static) {
                archive_members.push_back(runtime_input->library);
            }

            const std::vector<std::string> archive_args =
                pal::llvm_librarian_arguments(output_path, archive_members);

            link_result = pal::run_process(librarian, archive_args, &tool_output);
        } else {
            if (!resolved_libraries.empty()) {
                tool_args.push_back("-x");
                tool_args.push_back("none");

                for (const std::string& library : resolved_libraries) {
                    if (!options.quiet) {
                        std::cout << "linking "
                                  << pal::canonical_path(library) << "\n";
                    }
                    tool_args.push_back(library);
                }
            }

            if (pal::is_linux()) {
                tool_args.push_back("-lm");
            }

            link_result = pal::run_process(clang_path, tool_args, &tool_output);
        }

        if (!tool_output.empty()) {
            std::cerr << tool_output;
        }
        if (link_result != 0) {
            std::cerr << "sgc: LLVM backend failed with exit code "
                << link_result << '\n';
        } else {
            std::cout << "compilation successful\n";
        }

        if (!pal::environment_variable_defined("SGC_KEEP_TEMP")) {
            pal::remove_file(pal::to_utf8(ir_path.wstring()));

            for (const fs::path& object : object_paths) {
                pal::remove_file(pal::to_utf8(object.wstring()));
            }
        } else {
            std::cerr << "sgc: backend files retained: "
                << pal::to_utf8(ir_path.wstring()) << "\n";

            for (const fs::path& object : object_paths) {
                std::cerr << "sgc: backend files retained: "
                    << pal::to_utf8(object.wstring()) << "\n";
            }
        }
        return link_result;
    }

}
