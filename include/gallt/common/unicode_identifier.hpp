#ifndef GALLT_COMMON_UNICODE_IDENTIFIER_HPP
#define GALLT_COMMON_UNICODE_IDENTIFIER_HPP

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace gallt {

    namespace unicode_identifier {

        struct Utf8Codepoint {
            std::uint32_t value = 0;
            std::size_t length = 0;
        };

        Utf8Codepoint decode_utf8(std::string_view text,
            std::size_t offset) noexcept;

        std::size_t invalid_utf8_offset(std::string_view text) noexcept;

        bool is_xid_start(std::uint32_t codepoint) noexcept;

        bool is_xid_continue(std::uint32_t codepoint) noexcept;

        bool is_identifier_start(std::uint32_t codepoint) noexcept;

        bool is_identifier_continue(std::uint32_t codepoint) noexcept;

        bool is_identifier(std::string_view text) noexcept;
    }

}

#endif
