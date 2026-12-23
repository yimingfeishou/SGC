#include <iostream>
#include "command_line.hpp"
#include "../pal/platform.hpp"

namespace gallt {
namespace {
    std::string narrow_utf8(const std::wstring& w) {
        return pal::to_utf8(w);
    }

    std::optional<std::uint64_t> parse_positive_size(const std::string& text) {
        if (text.empty()) { return std::nullopt; }

        std::uint64_t value = 0;

        for (char c : text) {
            if (c < '0' || c > '9') { return std::nullopt; }

            const std::uint64_t digit = static_cast<std::uint64_t>(c - '0');

            if (value > (UINT64_MAX - digit) / 10) { return std::nullopt; }

            value = value * 10 + digit;
        }

        if (value == 0) { return std::nullopt; }
        return value;
    }

    std::optional<std::uint64_t> parse_nonnegative_size(const std::string& text) {
        if (text.empty()) { return std::nullopt; }

        std::uint64_t value = 0;

        for (char c : text) {
            if (c < '0' || c > '9') { return std::nullopt; }

            const std::uint64_t digit = static_cast<std::uint64_t>(c - '0');

            if (value > (UINT64_MAX - digit) / 10) { return std::nullopt; }

            value = value * 10 + digit;
        }

        return value;
    }
}

    OutputKind classify_output_path(const std::string& path) {
        std::string extension = pal::extension(path);

        for (char& c : extension) {
            if (c >= 'A' && c <= 'Z') { c = static_cast<char>(c - 'A' + 'a'); }
        }

        if (extension == pal::static_library_extension()) {
            return OutputKind::StaticLibrary;
        }

        if (extension == pal::preferred_library_extension()) {
            return OutputKind::DynamicLibrary;
        }

        return OutputKind::Executable;
    }

    bool parse_command_line(int argc, const wchar_t* const* argv, CommandOptions& out) {
        out = CommandOptions{};

        if (argv == nullptr || argc <= 0) {
            out.mode = CommandMode::Invalid;
            out.error_message = "no arguments were provided";
            return false;
        }

        for (int i = 1; i < argc; ++i) {
            std::wstring arg = argv[i];

            if (arg == L"--help" || arg == L"-h" || arg == L"/?") {
                out.mode = CommandMode::Help;
                continue;
            }

            if (arg == L"--version" || arg == L"-V") {
                out.mode = CommandMode::Version;
                continue;
            }

            if (arg == L"--license") {
                out.mode = CommandMode::License;
                continue;
            }

            if (arg == L"--quiet" || arg == L"-q") {
                out.quiet = true;
                continue;
            }

            if (arg == L"--compile" || arg == L"-c") {
                out.mode = CommandMode::Compile;
                continue;
            }

            if (arg == L"--debug" || arg == L"-d") {
                out.debug_mode = true;
                out.debug_mode_explicit = true;
                continue;
            }

            if (arg == L"--release" || arg == L"-r") {
                out.release_mode = true;
                out.release_mode_explicit = true;
                continue;
            }

            auto require_value = [&](const wchar_t* name) -> std::string* {
                if (i + 1 >= argc) {
                    out.error_message = "missing value after " + narrow_utf8(arg);
                    out.mode = CommandMode::Invalid;
                    return nullptr;
                }

                ++i;
                static std::string value;
                value = narrow_utf8(argv[i]);
                return &value;
            };

            if (arg == L"--input" || arg == L"-i") {
                std::string* v = require_value(L"--input");
                if (!v) { return false; }
                out.input = *v;
            } else if (arg == L"--output" || arg == L"-o") {
                std::string* v = require_value(L"--output");
                if (!v) { return false; }
                out.output = *v;
            } else if (arg == L"--optimization-level" || arg == L"-O") {
                std::string* v = require_value(L"--optimization-level");
                if (!v) { return false; }

                if (v->size() != 1 || (*v)[0] < '0' || (*v)[0] > '4') {
                    out.mode = CommandMode::Invalid;
                    out.error_message = "invalid optimization level: " + *v +
                        " (expected 0-4)";
                    return false;
                }

                out.optimization_level = static_cast<int>((*v)[0] - '0');
                out.optimization_level_explicit = true;
            } else if (arg == L"--debug-symbols" || arg == L"-g") {
                std::string* v = require_value(L"--debug-symbols");
                if (!v) { return false; }

                if (v->size() != 1 || (*v)[0] < '0' || (*v)[0] > '2') {
                    out.mode = CommandMode::Invalid;
                    out.error_message = "invalid debug information level: " + *v +
                        " (expected 0-2)";
                    return false;
                }

                out.debug_symbols_level = static_cast<int>((*v)[0] - '0');
                out.debug_symbols_explicit = true;
            } else if (arg == L"--runtime-link" || arg == L"-l") {
                std::string* v = require_value(L"--runtime-link");
                if (!v) { return false; }

                if (*v == "static") {
                    out.runtime_link_mode = RuntimeLinkMode::Static;
                } else if (*v == "dynamic") {
                    out.runtime_link_mode = RuntimeLinkMode::Dynamic;
                } else if (*v == "none") {
                    out.runtime_link_mode = RuntimeLinkMode::None;
                } else {
                    out.mode = CommandMode::Invalid;
                    out.error_message = "invalid runtime link mode: " + *v +
                        " (expected static, dynamic or none)";
                    return false;
                }
            } else if (arg == L"--check-only") {
                out.check_only = true;
            } else if (arg == L"--gallt-abi" || arg == L"-G") {
                out.gallt_abi = true;
            } else if (arg == L"--stack") {
                std::string* v = require_value(L"--stack");
                if (!v) { return false; }

                std::optional<std::uint64_t> parsed = parse_positive_size(*v);

                if (parsed.has_value()) {
                    out.stack_size = parsed;
                } else {
                    std::cerr << "--stack: invalid value, will revert to the system default value\n";
                }
            } else if (arg == L"--commit") {
                std::string* v = require_value(L"--commit");
                if (!v) { return false; }

                std::optional<std::uint64_t> parsed = parse_positive_size(*v);

                if (parsed.has_value()) {
                    out.commit_size = parsed;
                } else {
                    std::cerr << "--commit: invalid value, will revert to the system default value\n";
                }
            } else if (arg == L"--instantiation-depth") {
                std::string* v = require_value(L"--instantiation-depth");
                if (!v) { return false; }

                std::optional<std::uint64_t> parsed = parse_positive_size(*v);

                if (parsed.has_value()) {
                    out.instantiation_depth = parsed;
                } else {
                    std::cerr << "--instantiation-depth: invalid value, will revert to the default value\n";
                }
            } else if (arg == L"--constexpr-depth") {
                std::string* v = require_value(L"--constexpr-depth");
                if (!v) { return false; }

                std::optional<std::uint64_t> parsed = parse_positive_size(*v);

                if (parsed.has_value()) {
                    out.constexpr_depth = parsed;
                } else {
                    std::cerr << "--constexpr-depth: invalid value, will revert to the default value\n";
                }
            } else if (arg == L"--constexpr-max-steps") {
                std::string* v = require_value(L"--constexpr-max-steps");
                if (!v) { return false; }

                std::optional<std::uint64_t> parsed = parse_positive_size(*v);

                if (parsed.has_value()) {
                    out.constexpr_max_steps = parsed;
                } else {
                    std::cerr << "--constexpr-max-steps: invalid value, will revert to the default value\n";
                }
            } else if (arg == L"--constexpr-max-integer-exponent") {
                std::string* v = require_value(
                    L"--constexpr-max-integer-exponent");
                if (!v) { return false; }

                std::optional<std::uint64_t> parsed = parse_positive_size(*v);

                if (parsed.has_value()) {
                    out.constexpr_max_integer_exponent = parsed;
                } else {
                    std::cerr << "--constexpr-max-integer-exponent: invalid value, will revert to the default value\n";
                }
            } else if (arg == L"--max-error-count" || arg == L"-m") {
                std::string* v = require_value(L"--max-error-count");
                if (!v) { return false; }

                std::optional<std::uint64_t> parsed = parse_nonnegative_size(*v);

                if (!parsed.has_value()) {
                    out.mode = CommandMode::Invalid;
                    out.error_message = "invalid maximum error count: " + *v +
                        " (expected a non-negative integer)";
                    return false;
                }

                out.max_error_count = parsed;
            } else if (arg == L"--export-list") {
                std::string* v = require_value(L"--export-list");
                if (!v) { return false; }

                ++out.export_list_count;
                if (!out.export_list.has_value()) {
                    out.export_list = *v;
                }
            } else if (arg == L"--export-file") {
                std::string* v = require_value(L"--export-file");
                if (!v) { return false; }

                ++out.export_file_count;
                if (!out.export_file.has_value()) {
                    out.export_file = *v;
                }
            } else if (arg == L"--linker") {
                std::string* v = require_value(L"--linker");
                if (!v) { return false; }

                if (*v == "dynamic") {
                    out.linker_mode = LinkerMode::Dynamic;
                } else if (*v == "static") {
                    out.linker_mode = LinkerMode::Static;
                } else {
                    out.mode = CommandMode::Invalid;
                    out.error_message = "invalid linker mode: " + *v +
                        " (expected dynamic or static)";
                    return false;
                }
            } else if (!arg.empty() && arg[0] == L'-') {
                out.mode = CommandMode::Invalid;
                out.error_message = "unknown option: " + narrow_utf8(arg);
                return false;
            } else {
                out.positional.push_back(narrow_utf8(arg));
            }
        }

        if (out.mode == CommandMode::Invalid) {
            return false;
        }

        if (out.debug_mode_explicit && out.release_mode_explicit) {
            out.mode = CommandMode::Invalid;
            out.error_message = "--debug and --release are mutually exclusive";
            return false;
        }

        if (out.optimization_level_explicit && out.debug_symbols_explicit) {
            out.mode = CommandMode::Invalid;
            out.error_message =
                "--optimization-level and --debug-symbols are mutually exclusive";
            return false;
        }

        if (out.debug_mode && out.optimization_level_explicit) {
            out.mode = CommandMode::Invalid;
            out.error_message =
                "--debug mode does not allow --optimization-level";
            return false;
        }

        if (out.release_mode && out.debug_symbols_explicit) {
            out.mode = CommandMode::Invalid;
            out.error_message =
                "--release mode does not allow --debug-symbols";
            return false;
        }

        if (out.debug_mode) {
            if (!out.optimization_level_explicit) { out.optimization_level = 0; }
            if (!out.debug_symbols_explicit) { out.debug_symbols_level = 2; }
        } else if (out.release_mode) {
            if (!out.optimization_level_explicit) { out.optimization_level = 3; }
            if (!out.debug_symbols_explicit) { out.debug_symbols_level = 0; }
        }

        return true;
    }

    std::string help_text() {
        return
            "Standard Gallt Compiler (sgc)\n"
            "Usage:\n"
            "  sgc -c -i \"file.glt\" -o \"program.exe\"\n"
            "  sgc -c -i \"file.glt\" -o \"program.exe\" "
            "-O <0-4>\n"
            "  sgc -c -i \"file.glt\" -o \"program.exe\" "
            "-g <0-2>\n"
            "  sgc -c -i \"file.glt\" -o \"program.exe\" -d\n"
            "  sgc -c -i \"file.glt\" -o \"program.exe\" -r\n"
            "  sgc -c -i \"file.glt\" -o \"library.lib\" -l none\n"
            "  sgc -c -i \"file.glt\" -o \"program.exe\" -G\n"
            "  sgc -c -i \"file.glt\" -o \"program.exe\" "
            "--stack <bytes> --commit <bytes>\n"
            "  sgc -c -i \"file.glt\" -o \"program.exe\" "
            "--linker dynamic\n"
            "  sgc -c -i \"file.glt\" -o \"program.exe\" "
            "--linker static\n"
            "  sgc -c -i \"file.glt\" -o \"program.exe\" "
            "--instantiation-depth <n>\n"
            "  sgc -c -i \"file.glt\" -o \"library.dll\" "
            "--export-list \"sym1, sym2\"\n"
            "  sgc -c -i \"file.glt\" -o \"library.lib\" "
            "--export-file \"exports.txt\"\n"
            "  sgc -c -i \"file.glt\" -o \"program.exe\" "
            "--constexpr-depth <n>\n"
            "  sgc -c -i \"file.glt\" -o \"program.exe\" "
            "--constexpr-max-steps <n>\n"
            "  sgc -c -i \"file.glt\" -o \"program.exe\" "
            "--constexpr-max-integer-exponent <n>\n"
            "  sgc -c -i \"file.glt\" -o \"program.exe\" "
            "-m <n>\n"
            "  sgc --check-only -i \"file.glt\"\n"
            "  sgc --check-only -i \"file.glt\" -m <n>\n"
            "  sgc -h\n"
            "  sgc -V\n"
            "Options:\n"
            "  --help, -h                    display help text\n"
            "  --version, -V                 display version text\n"
            "  --license                     display license text\n"
            "  --quiet, -q                   suppress the banner and compiling,\n"
            "                                checking and linking progress;\n"
            "                                keep success and error messages\n"
            "  --compile, -c                 compile a Gallt source file\n"
            "  --input, -i <path>            input Gallt source file\n"
            "  --output, -o <path>           output file\n"
            "  --optimization-level, -O <n>  optimization level:\n"
            "                                0 no optimization (default)\n"
            "                                1 basic\n"
            "                                2 medium\n"
            "                                3 aggressive\n"
            "                                4 size-oriented\n"
            "  --debug-symbols, -g <n>       debug information level:\n"
            "                                0 no debug information (default)\n"
            "                                1 line number tables only\n"
            "                                2 type information, symbol information "
            "and line number tables\n"
            "  --debug, -d                   enable debug mode\n"
            "  --release, -r                 enable release mode\n"
            "  --runtime-link, -l <mode>     Gallt runtime linking mode:\n"
            "                                static, dynamic (default) or none\n"
            "  --check-only                  run frontend, semantic checks and code\n"
            "                                generation without writing files or\n"
            "                                invoking Clang\n"
            "  --gallt-abi, -G               use the native Gallt ABI for functions and\n"
            "                                non-variadic extern declarations (C\n"
            "                                libraries need the\n"
            "                                default platform C ABI)\n"
            "  --export-list <symbols>       comma-separated final symbols to export;\n"
            "                                all listed symbols are visible;\n"
            "                                cannot be combined with --export-file\n"
            "  --export-file <path>          read final symbols and visible/hidden/internal\n"
            "                                sections from a file; cannot be combined\n"
            "                                with --export-list\n"
            "  --stack <bytes>               main-thread stack reserve size in bytes\n"
            "                                (non-zero positive integer; zero or\n"
            "                                negative values are silently ignored)\n"
            "  --commit <bytes>              main-thread stack commit size in bytes\n"
            "                                (non-zero positive integer; zero or\n"
            "                                negative values are silently ignored)\n"
            "  --linker <dynamic|static>     system C library linking mode:\n"
            "                                dynamic (default) or static\n"
            "  --instantiation-depth <n>     generic instantiation recursion depth limit\n"
            "                                (non-zero positive integer; default 2048;\n"
            "                                values above 2048 are allowed but\n"
            "                                compile time is not guaranteed and\n"
            "                                compilation may terminate)\n"
            "  --constexpr-depth <n>         compile-time function recursion depth\n"
            "                                limit (non-zero positive integer;\n"
            "                                default 2048; values above 2048 are\n"
            "                                allowed but compilation may terminate)\n"
            "  --constexpr-max-steps <n>     maximum compile-time evaluator steps\n"
            "                                (non-zero positive integer; default\n"
            "                                200000)\n"
            "  --constexpr-max-integer-exponent <n>\n"
            "                                maximum exponent for compile-time\n"
            "                                integer exponentiation (non-zero\n"
            "                                positive integer; default 64)\n"
            "  --max-error-count, -m <n>     limit errors reported by --compile and\n"
            "                                --check-only (non-negative integer;\n"
            "                                zero suppresses diagnostic errors and\n"
            "                                disables the interactive full-diagnostics\n"
            "                                prompt)\n"
            "Conflicts:\n"
            "  --optimization-level and --debug-symbols cannot be combined\n"
            "  --debug and --release cannot be combined\n"
            "  --debug does not allow --optimization-level\n"
            "  --release does not allow --debug-symbols\n"
            "Notes:\n"
            "  --stack, --commit and --linker only affect executable output;\n"
            "  they are silently ignored for library output\n"
            "  --runtime-link controls the Gallt runtime; --linker controls the\n"
            "  system C runtime\n";
    }

    #if defined(_WIN32)

        std::string version_text() {
            return std::string("Standard Gallt Compiler ") + kCompilerVersion +
                " (LLVM backend, x86-64 Windows)\nBuild date: " +
                kCompilerBuildDate + "\nThis version is experimental";
        }

    #elif defined(__linux__)

        std::string version_text() {
            return std::string("Standard Gallt Compiler ") + kCompilerVersion +
                " (LLVM backend, x86-64 Linux)\nBuild date: " +
                kCompilerBuildDate + "\nThis version is experimental";
        }

    #else

        std::string version_text() {
            return std::string("Standard Gallt Compiler ") + kCompilerVersion +
                " (LLVM backend, x86-64 Unknown)\nBuild date: " +
                kCompilerBuildDate + "\nThis version is experimental";
        }

    #endif

    std::string license_text() {
        return
        "MIT License\n\n"
        "Copyright (c) 2026 yimingfeishou\n\n"
        "Permission is hereby granted, free of charge, to any person obtaining a copy\n"
        "of this software and associated documentation files (the \"Software\"), to deal\n"
        "in the Software without restriction, including without limitation the rights\n"
        "to use, copy, modify, merge, publish, distribute, sublicense, and/or sell\n"
        "copies of the Software, and to permit persons to whom the Software is\n"
        "furnished to do so, subject to the following conditions:\n\n"
        "The above copyright notice and this permission notice shall be included in all\n"
        "copies or substantial portions of the Software.\n\n"
        "THE SOFTWARE IS PROVIDED \"AS IS\", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR\n"
        "IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,\n"
        "FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE\n"
        "AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER\n"
        "LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,\n"
        "OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE\n"
        "SOFTWARE.";
    }

}
