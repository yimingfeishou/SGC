#ifndef GALLT_DRIVER_EXPORT_MANIFEST_HPP
#define GALLT_DRIVER_EXPORT_MANIFEST_HPP

#include "../codegen/export_policy.hpp"
#include "../common/source_location.hpp"
#include <string>
#include <string_view>

namespace gallt {

    struct ExportDiagnostic {
        std::string message;
        SourceLocation location;
        bool has_location = false;
        bool file_form = false;
    };

    struct ExportParseResult {
        bool ok = false;
        ExportPolicy policy;
        ExportDiagnostic diagnostic;
    };

    ExportParseResult parse_export_list(std::string_view text);
    ExportParseResult parse_export_file(const std::string& path);
    ExportDiagnostic make_export_validation_diagnostic(
        const ExportEntry& entry, ExportValidationErrorKind kind);
    std::string format_export_diagnostic(const ExportDiagnostic& diagnostic);

}

#endif
