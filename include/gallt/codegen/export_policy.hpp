#ifndef GALLT_CODEGEN_EXPORT_POLICY_HPP
#define GALLT_CODEGEN_EXPORT_POLICY_HPP

#include "../common/source_location.hpp"
#include <cstddef>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace gallt {

    enum class ExportVisibility {
        Visible,
        Hidden,
        Internal,
    };

    struct ExportEntry {
        std::string symbol;
        ExportVisibility visibility = ExportVisibility::Internal;
        SourceLocation location;
        bool has_location = false;
        bool file_form = false;
    };

    struct ExportPolicy {
        std::vector<ExportEntry> entries;
        std::unordered_map<std::string, std::size_t> index;

        const ExportEntry* find(std::string_view symbol) const;
    };

    enum class ExportValidationErrorKind {
        UndefinedSymbol,
        InvalidLinkageAttribute,
    };

    struct ExportValidationError {
        std::string symbol;
        ExportVisibility requested = ExportVisibility::Internal;
        ExportValidationErrorKind kind = ExportValidationErrorKind::UndefinedSymbol;
    };

    inline const ExportEntry* ExportPolicy::find(std::string_view symbol) const {
        auto found = index.find(std::string(symbol));
        if (found == index.end() || found->second >= entries.size()) {
            return nullptr;
        }

        return &entries[found->second];
    }

}

#endif
