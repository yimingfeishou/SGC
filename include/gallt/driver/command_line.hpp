#ifndef GALLT_DRIVER_COMMAND_LINE_HPP
#define GALLT_DRIVER_COMMAND_LINE_HPP

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace gallt {

    inline constexpr const char* kCompilerVersion = "0.5.0-1223 Preview";

    inline constexpr const char* kCompilerBuildDate = "2026-12-23 (UTC + 0)";

    enum class CommandMode {
        Compile,
        Help,
        Version,
        License,
        Invalid,
    };

    enum class OutputKind {
        Executable,
        StaticLibrary,
        DynamicLibrary,
    };

    enum class LinkerMode {
        Dynamic,
        Static,
    };

    enum class RuntimeLinkMode {
        Static,
        Dynamic,
        None,
    };

    OutputKind classify_output_path(const std::string& path);

    struct CommandOptions {
        CommandMode mode = CommandMode::Compile;
        std::string input;
        std::string output;
        int optimization_level = 0;
        int debug_symbols_level = 0;
        bool debug_mode = false;
        bool release_mode = false;
        bool check_only = false;
        bool gallt_abi = false;
        bool quiet = false;
        std::optional<std::uint64_t> stack_size;
        std::optional<std::uint64_t> commit_size;
        std::optional<std::uint64_t> instantiation_depth;
        std::optional<std::uint64_t> constexpr_depth;
        std::optional<std::uint64_t> constexpr_max_steps;
        std::optional<std::uint64_t> constexpr_max_integer_exponent;
        std::optional<std::uint64_t> max_error_count;
        std::optional<std::string> export_list;
        std::optional<std::string> export_file;
        unsigned export_list_count = 0;
        unsigned export_file_count = 0;
        LinkerMode linker_mode = LinkerMode::Dynamic;
        RuntimeLinkMode runtime_link_mode = RuntimeLinkMode::Dynamic;
        bool optimization_level_explicit = false;
        bool debug_symbols_explicit = false;
        bool debug_mode_explicit = false;
        bool release_mode_explicit = false;
        std::vector<std::string> positional;
        std::string error_message;
    };

    bool parse_command_line(int argc, const wchar_t* const* argv, CommandOptions& out);

    std::string help_text();
    std::string version_text();
    std::string license_text();

}

#endif
