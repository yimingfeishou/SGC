#include "export_manifest.hpp"
#include "../common/unicode_identifier.hpp"
#include "../pal/platform.hpp"
#include <cstdint>
#include <sstream>
#include <vector>

namespace gallt {
namespace {

    struct SourceLine {
        std::string text;
        std::vector<std::size_t> columns;
    };

    bool is_trim_space(char c) {
        return c == ' ' || c == '\t' || c == '\r' || c == '\n' ||
            c == '\v' || c == '\f';
    }

    std::string_view trim_view(std::string_view text) {
        while (!text.empty() && is_trim_space(text.front())) {
            text.remove_prefix(1);
        }
        while (!text.empty() && is_trim_space(text.back())) {
            text.remove_suffix(1);
        }
        return text;
    }

    std::size_t advance_column(std::size_t column, char c) {
        if (c == '\t') {
            const std::size_t offset = (column - 1) % 4;
            return column + (4 - offset);
        }

        return column + 1;
    }

    bool contains_control(std::string_view text) {
        std::size_t offset = 0;
        while (offset < text.size()) {
            const unicode_identifier::Utf8Codepoint codepoint =
                unicode_identifier::decode_utf8(text, offset);
            if (codepoint.length == 0) {
                return true;
            }
            if (codepoint.value <= 0x1Fu ||
                (codepoint.value >= 0x7Fu && codepoint.value <= 0x9Fu)) {
                return true;
            }
            offset += codepoint.length;
        }

        return false;
    }

    bool is_symbol_name(std::string_view text) {
        if (text.empty() || contains_control(text)) {
            return false;
        }

        for (char c : text) {
            if (is_trim_space(c) || c == ',') {
                return false;
            }
        }

        return true;
    }

    SourceLocation location_after_offset(
        std::string_view text, std::size_t offset) {
        SourceLocation location;
        location.line = 1;
        location.column = 1;

        if (offset > text.size()) {
            offset = text.size();
        }

        for (std::size_t i = 0; i < offset; ++i) {
            if (text[i] == '\n') {
                ++location.line;
                location.column = 1;
            } else {
                location.column = advance_column(location.column, text[i]);
            }
        }

        return location;
    }

    bool append_entry(ExportPolicy& policy, const std::string& symbol,
        ExportVisibility visibility, const SourceLocation& location,
        bool has_location, bool file_form, ExportDiagnostic& diagnostic) {
        if (!is_symbol_name(symbol)) {
            diagnostic.file_form = file_form;
            diagnostic.has_location = has_location;
            diagnostic.location = location;
            diagnostic.message = file_form
                ? "illegal symbol name"
                : "illegal symbol name '" + symbol + "'";
            return false;
        }

        if (policy.index.find(symbol) != policy.index.end()) {
            diagnostic.file_form = file_form;
            diagnostic.has_location = has_location;
            diagnostic.location = location;
            diagnostic.message = file_form
                ? "symbol name redefinition"
                : "symbol name '" + symbol + "' is redefined";
            return false;
        }

        ExportEntry entry;
        entry.symbol = symbol;
        entry.visibility = visibility;
        entry.location = location;
        entry.has_location = has_location;
        entry.file_form = file_form;
        policy.index.emplace(symbol, policy.entries.size());
        policy.entries.push_back(std::move(entry));
        return true;
    }

    ExportParseResult failed(ExportDiagnostic diagnostic) {
        ExportParseResult result;
        result.diagnostic = std::move(diagnostic);
        return result;
    }

    ExportParseResult parse_file_text(
        std::string_view path, std::string_view text) {
        ExportParseResult result;
        result.ok = false;

        if (text.size() >= 3 &&
            static_cast<unsigned char>(text[0]) == 0xEF &&
            static_cast<unsigned char>(text[1]) == 0xBB &&
            static_cast<unsigned char>(text[2]) == 0xBF) {
            text.remove_prefix(3);
        }

        const std::size_t invalid = unicode_identifier::invalid_utf8_offset(text);
        if (invalid != std::string_view::npos) {
            ExportDiagnostic diagnostic;
            diagnostic.message = "illegal symbol name";
            diagnostic.file_form = true;
            diagnostic.has_location = true;
            diagnostic.location = location_after_offset(text, invalid);
            diagnostic.location.filename = std::string(path);
            return failed(std::move(diagnostic));
        }

        const std::size_t lone_cr = text.find('\r');
        if (lone_cr != std::string_view::npos) {
            ExportDiagnostic diagnostic;
            diagnostic.message = "illegal symbol name";
            diagnostic.file_form = true;
            diagnostic.has_location = true;
            diagnostic.location = location_after_offset(text, lone_cr);
            diagnostic.location.filename = std::string(path);
            return failed(std::move(diagnostic));
        }

        bool in_block_comment = false;
        SourceLocation block_start;
        block_start.filename = std::string(path);
        block_start.line = 1;
        block_start.column = 1;

        bool exports_seen = false;
        bool visible_seen = false;
        bool hidden_seen = false;
        bool internal_seen = false;
        ExportVisibility current_visibility = ExportVisibility::Visible;

        std::size_t line_number = 1;
        std::size_t position = 0;

        while (position <= text.size()) {
            const std::size_t newline = text.find('\n', position);
            const std::size_t end = newline == std::string_view::npos
                ? text.size()
                : newline;
            const std::string_view raw_line = text.substr(position, end - position);
            SourceLine line;
            std::size_t column = 1;

            for (std::size_t i = 0; i < raw_line.size();) {
                if (in_block_comment) {
                    if (raw_line[i] == '*' && i + 1 < raw_line.size() &&
                        raw_line[i + 1] == '/') {
                        in_block_comment = false;
                        i += 2;
                        column = advance_column(column, '*');
                        column = advance_column(column, '/');
                        continue;
                    }

                    column = advance_column(column, raw_line[i]);
                    ++i;
                    continue;
                }

                if (raw_line[i] == '/' && i + 1 < raw_line.size()) {
                    if (raw_line[i + 1] == '/') {
                        break;
                    }
                    if (raw_line[i + 1] == '*') {
                        in_block_comment = true;
                        block_start.line = line_number;
                        block_start.column = column;
                        i += 2;
                        column = advance_column(column, '/');
                        column = advance_column(column, '*');
                        continue;
                    }
                }

                line.text.push_back(raw_line[i]);
                line.columns.push_back(column);
                column = advance_column(column, raw_line[i]);
                ++i;
            }

            const std::string_view trimmed = trim_view(line.text);
            if (!trimmed.empty()) {
                const std::size_t first = static_cast<std::size_t>(
                    trimmed.data() - line.text.data());
                SourceLocation location;
                location.filename = std::string(path);
                location.line = line_number;
                location.column = first < line.columns.size()
                    ? line.columns[first]
                    : 1;

                if (trimmed == "exports:") {
                    if (exports_seen) {
                        ExportDiagnostic diagnostic;
                        diagnostic.message = "section name redefinition";
                        diagnostic.file_form = true;
                        diagnostic.has_location = true;
                        diagnostic.location = location;
                        return failed(std::move(diagnostic));
                    }
                    exports_seen = true;
                } else if (trimmed == "visible:" || trimmed == "hidden:" ||
                    trimmed == "internal:") {
                    if (!exports_seen) {
                        ExportDiagnostic diagnostic;
                        diagnostic.message =
                            "exports file is missing the 'exports:' section";
                        diagnostic.file_form = true;
                        diagnostic.has_location = true;
                        diagnostic.location = location;
                        return failed(std::move(diagnostic));
                    }

                    if (trimmed == "visible:") {
                        if (visible_seen) {
                            ExportDiagnostic diagnostic;
                            diagnostic.message = "section name redefinition";
                            diagnostic.file_form = true;
                            diagnostic.has_location = true;
                            diagnostic.location = location;
                            return failed(std::move(diagnostic));
                        }
                        visible_seen = true;
                        current_visibility = ExportVisibility::Visible;
                    } else if (trimmed == "hidden:") {
                        if (hidden_seen) {
                            ExportDiagnostic diagnostic;
                            diagnostic.message = "section name redefinition";
                            diagnostic.file_form = true;
                            diagnostic.has_location = true;
                            diagnostic.location = location;
                            return failed(std::move(diagnostic));
                        }
                        hidden_seen = true;
                        current_visibility = ExportVisibility::Hidden;
                    } else {
                        if (internal_seen) {
                            ExportDiagnostic diagnostic;
                            diagnostic.message = "section name redefinition";
                            diagnostic.file_form = true;
                            diagnostic.has_location = true;
                            diagnostic.location = location;
                            return failed(std::move(diagnostic));
                        }
                        internal_seen = true;
                        current_visibility = ExportVisibility::Internal;
                    }
                } else if (!trimmed.empty() && trimmed.back() == ':') {
                    ExportDiagnostic diagnostic;
                    diagnostic.message = "illegal section name";
                    diagnostic.file_form = true;
                    diagnostic.has_location = true;
                    diagnostic.location = location;
                    return failed(std::move(diagnostic));
                } else {
                    if (!exports_seen) {
                        ExportDiagnostic diagnostic;
                        diagnostic.message =
                            "exports file is missing the 'exports:' section";
                        diagnostic.file_form = true;
                        diagnostic.has_location = true;
                        diagnostic.location = location;
                        return failed(std::move(diagnostic));
                    }

                    ExportDiagnostic diagnostic;
                    if (!append_entry(result.policy, std::string(trimmed),
                        current_visibility, location, true, true, diagnostic)) {
                        return failed(std::move(diagnostic));
                    }
                }
            }

            if (newline == std::string_view::npos) {
                break;
            }

            position = newline + 1;
            ++line_number;
        }

        if (in_block_comment) {
            ExportDiagnostic diagnostic;
            diagnostic.message = "illegal symbol name";
            diagnostic.file_form = true;
            diagnostic.has_location = true;
            diagnostic.location = block_start;
            return failed(std::move(diagnostic));
        }

        if (!exports_seen) {
            ExportDiagnostic diagnostic;
            diagnostic.message =
                "exports file is missing the 'exports:' section";
            diagnostic.file_form = true;
            diagnostic.has_location = true;
            diagnostic.location.filename = std::string(path);
            diagnostic.location.line = 1;
            diagnostic.location.column = 1;
            return failed(std::move(diagnostic));
        }

        result.ok = true;
        return result;
    }

}

    ExportParseResult parse_export_list(std::string_view text) {
        ExportParseResult result;
        result.ok = true;
        text = trim_view(text);

        if (text.empty()) {
            return result;
        }

        std::size_t start = 0;
        for (;;) {
            const std::size_t comma = text.find(',', start);
            const std::string_view segment = trim_view(
                comma == std::string_view::npos
                    ? text.substr(start)
                    : text.substr(start, comma - start));

            ExportDiagnostic diagnostic;
            if (!append_entry(result.policy, std::string(segment),
                ExportVisibility::Visible, SourceLocation{}, false, false,
                diagnostic)) {
                return failed(std::move(diagnostic));
            }

            if (comma == std::string_view::npos) {
                break;
            }
            start = comma + 1;
        }

        return result;
    }

    ExportParseResult parse_export_file(const std::string& path) {
        std::string content;
        if (!pal::read_file(path, content)) {
            ExportDiagnostic diagnostic;
            diagnostic.message = "cannot open exports file";
            diagnostic.file_form = true;
            return failed(std::move(diagnostic));
        }

        std::string normalized;
        normalized.reserve(content.size());
        for (std::size_t i = 0; i < content.size(); ++i) {
            if (content[i] == '\r' && i + 1 < content.size() &&
                content[i + 1] == '\n') {
                ++i;
                normalized.push_back('\n');
            } else {
                normalized.push_back(content[i]);
            }
        }

        return parse_file_text(path, normalized);
    }

    ExportDiagnostic make_export_validation_diagnostic(
        const ExportEntry& entry, ExportValidationErrorKind kind) {
        ExportDiagnostic diagnostic;
        diagnostic.file_form = entry.file_form;
        diagnostic.has_location = entry.has_location;
        diagnostic.location = entry.location;

        if (kind == ExportValidationErrorKind::UndefinedSymbol) {
            diagnostic.message = entry.file_form
                ? "symbol not defined in current compilation unit"
                : "symbol '" + entry.symbol +
                    "' is not defined in current compilation unit";
        } else {
            diagnostic.message = entry.file_form
                ? "symbol cannot have requested linkage attribute"
                : "symbol '" + entry.symbol +
                    "' cannot have requested linkage attribute";
        }

        return diagnostic;
    }

    std::string format_export_diagnostic(const ExportDiagnostic& diagnostic) {
        std::ostringstream out;
        if (diagnostic.has_location) {
            out << diagnostic.location.filename << ':'
                << diagnostic.location.line << ':'
                << diagnostic.location.column << ": error: ";
        } else if (diagnostic.file_form) {
            out << "<input>: error: ";
        } else {
            out << "sgc: ";
        }

        out << diagnostic.message;
        return out.str();
    }

}
