#include "../lexer/lexer.hpp"
#include "../common/unicode_identifier.hpp"
#include <algorithm>
#include <cctype>
#include <unordered_map>
#include <optional>
#include <charconv>
#include <system_error>
#include <iostream>

namespace gallt {

    namespace {
        const std::unordered_map<std::string_view, TokenType> KEYWORD_MAP = {
            {"int", TokenType::Keyword_Int},
            {"lint", TokenType::Keyword_Lint},
            {"sint", TokenType::Keyword_Sint},
            {"uint", TokenType::Keyword_Uint},
            {"luint", TokenType::Keyword_Luint},
            {"suint", TokenType::Keyword_Suint},
            {"float", TokenType::Keyword_Float},
            {"double", TokenType::Keyword_Double},
            {"char", TokenType::Keyword_Char},
            {"uchar", TokenType::Keyword_Uchar},
            {"bool", TokenType::Keyword_Bool},
            {"string", TokenType::Keyword_String},
            {"file", TokenType::Keyword_File},
            {"void", TokenType::Keyword_Void},
            {"struct", TokenType::Keyword_Struct},
            {"if", TokenType::Keyword_If},
            {"else", TokenType::Keyword_Else},
            {"for", TokenType::Keyword_For},
            {"while", TokenType::Keyword_While},
            {"switch", TokenType::Keyword_Switch},
            {"case", TokenType::Keyword_Case},
            {"fallthrough", TokenType::Keyword_Fallthrough},
            {"break", TokenType::Keyword_Break},
            {"continue", TokenType::Keyword_Continue},
            {"return", TokenType::Keyword_Return},
            {"guide", TokenType::Keyword_Guide},
            {"clib", TokenType::Keyword_Clib},
            {"extern", TokenType::Keyword_Extern},
            {"from", TokenType::Keyword_From},
            {"null", TokenType::Keyword_Null},
            {"heap", TokenType::Keyword_Heap},
            {"generic", TokenType::Keyword_Generic},
            {"namespace", TokenType::Keyword_Namespace},
            {"access", TokenType::Keyword_Access},
            {"addition", TokenType::Keyword_Addition},
            {"emit", TokenType::Keyword_Emit},
{"export", TokenType::Keyword_Export},
{"const", TokenType::Keyword_Const},
{"cast", TokenType::Keyword_Cast},
 {"bitcopy", TokenType::Keyword_Bitcopy},
 {"typealias", TokenType::Keyword_Typealias},
 {"reflect", TokenType::Keyword_Reflect},
};

        bool is_whitespace(char c) noexcept {
            return c == ' ' || c == '\t' || c == '\n' || c == '\r';
        }

        bool is_digit(char c) noexcept {
            return std::isdigit(static_cast<unsigned char>(c));
        }

        bool is_hex_digit(char c) noexcept {
            return std::isxdigit(static_cast<unsigned char>(c));
        }

        bool is_octal_digit(char c) noexcept {
            return c >= '0' && c <= '7';
        }

        bool is_valid_integer_suffix(std::string_view suffix) noexcept {
            auto lower = [](char c) {
                return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            };
            if (suffix.size() == 1) {
                char c = lower(suffix[0]);
                return c == 'l' || c == 's' || c == 'u';
            }
            if (suffix.size() == 2) {
                char a = lower(suffix[0]);
                char b = lower(suffix[1]);
                return (a == 'l' && b == 'u') ||
                    (a == 's' && b == 'u');
            }
            return false;
        }

        bool is_valid_float_suffix(std::string_view suffix) noexcept {
            return suffix.size() == 1 &&
                (suffix[0] == 'f' || suffix[0] == 'F');
        }

        constexpr std::size_t kTabStopWidth = 8;

        std::size_t column_after_tab(std::size_t column) noexcept {
            const std::size_t offset = (column - 1) % kTabStopWidth;
            return column + (kTabStopWidth - offset);
        }
    }

    std::string splice_line_continuations(std::string_view source,
        std::vector<LineSplice>& splices) {
        splices.clear();

        std::string spliced;
        spliced.reserve(source.size());

        std::size_t logical_line = 1;
        std::size_t logical_column = 1;
        std::size_t original_line = 1;
        std::size_t original_column = 1;

        for (std::size_t i = 0; i < source.size(); ++i) {
            const char c = source[i];

            if (c == '\\' && i + 1 < source.size() && source[i + 1] == '\n') {
                LineSplice splice;
                splice.offset = spliced.size();
                splice.logical_line = logical_line;
                splice.logical_column = logical_column;
                splice.original_line = original_line + 1;
                splice.original_column = 1;
                splices.push_back(splice);

                ++i;
                ++original_line;
                original_column = 1;
                continue;
            }

            spliced.push_back(c);

            if (c == '\n') {
                ++logical_line;
                logical_column = 1;
                ++original_line;
                original_column = 1;
            } else if (c == '\t') {
                logical_column = column_after_tab(logical_column);
                original_column = column_after_tab(original_column);
            } else {
                ++logical_column;
                ++original_column;
            }
        }

        return spliced;
    }

    std::string normalize_line_endings(std::string_view source, bool warn) {
        std::size_t crlf_count = 0;
        std::size_t cr_count = 0;
        std::size_t lf_count = 0;

        for (std::size_t i = 0; i < source.size(); ++i) {
            if (source[i] == '\r') {
                if (i + 1 < source.size() && source[i + 1] == '\n') {
                    ++crlf_count;
                    ++i;
                } else {
                    ++cr_count;
                }
            } else if (source[i] == '\n') {
                ++lf_count;
            }
        }

        if (warn) {
            if (cr_count != 0 && crlf_count == 0 && lf_count == 0) {
                std::cerr << "sgc: detected a standalone CR line break, "
                    "it is recommended to normalize line endings to LF or CRLF "
                    "line breaks\n";
            } else if ((lf_count != 0 ? 1 : 0) + (crlf_count != 0 ? 1 : 0) +
                (cr_count != 0 ? 1 : 0) > 1) {
                std::cerr << "sgc: detected mixed line breaks, "
                    "it is recommended to normalize line endings to LF or CRLF "
                    "line breaks\n";
            }
        }

        if (cr_count == 0 && crlf_count == 0) {
            return std::string(source);
        }

        std::string normalized;
        normalized.reserve(source.size());

        for (std::size_t i = 0; i < source.size(); ++i) {
            if (source[i] != '\r') {
                normalized.push_back(source[i]);
                continue;
            }

            if (i + 1 < source.size() && source[i + 1] == '\n') {
                ++i;
            }

            normalized.push_back('\n');
        }

        return normalized;
    }

    Lexer::Lexer(std::string_view source, std::string_view filename,
        DiagnosticEngine& diag, const std::vector<LineSplice>* splices)
        : source_(source)
        , filename_(filename)
        , diag_(diag)
        , splices_(splices) {
        if (source_.size() >= 3 &&
            static_cast<unsigned char>(source_[0]) == 0xEF &&
            static_cast<unsigned char>(source_[1]) == 0xBB &&
            static_cast<unsigned char>(source_[2]) == 0xBF) {
            position_ = 3;
        }

        validate_file();
    }

    Token Lexer::next_token() {
        if (peeked_token_.has_value()) {
            Token result = peeked_token_.value();
            peeked_token_.reset();
            return result;
        }

        if (fatal_error_) {
            return Token{ TokenType::EndOfFile, current_location(), "" };
        }

        return scan_token();
    }

    Token Lexer::peek_token() {
        if (!peeked_token_.has_value()) {
            if (fatal_error_) {
                peeked_token_ = Token{ TokenType::EndOfFile, current_location(), "" };
            } else {
                peeked_token_ = scan_token();
            }
        }

        return peeked_token_.value();
    }

    SourceLocation Lexer::current_location() const {
        if (splices_ == nullptr || splices_->empty()) {
            return SourceLocation{ filename_, line_, column_ };
        }

        auto it = std::upper_bound(splices_->begin(), splices_->end(), position_,
            [](std::size_t cursor, const LineSplice& splice) {
                return cursor < splice.offset;
            });

        if (it == splices_->begin()) {
            return SourceLocation{ filename_, line_, column_ };
        }

        --it;

        const std::size_t physical_line =
            it->original_line + (line_ - it->logical_line);

        const std::size_t physical_column = line_ == it->logical_line
            ? it->original_column + (column_ - it->logical_column)
            : column_;

        return SourceLocation{ filename_, physical_line, physical_column };
    }

    std::string_view Lexer::remaining_source() const {
        if (position_ >= source_.size()) {
            return "";
        }

        return source_.substr(position_);
    }

    bool Lexer::at_end() const noexcept {
        return position_ >= source_.size();
    }

    void Lexer::validate_file() {
        const bool encoding_ok = validate_utf8();

        if (encoding_ok) {
            return;
        }

        diag_.report_error_template(current_location(), ErrorCode::InvalidInputFile,
            { std::string("invalid utf-8") });
        has_error_ = true;
        fatal_error_ = true;
    }

    bool Lexer::validate_utf8() {
        std::size_t pos = 0;

        while (pos < source_.size()) {
            unsigned char c = static_cast<unsigned char>(source_[pos]);

            if (c <= 0x7F) {
                pos++;
                continue;
            }

            int expected_bytes = 0;
            unsigned int codepoint = 0;
            unsigned int minimum = 0;

            if ((c & 0xE0) == 0xC0) {
                expected_bytes = 2;
                codepoint = c & 0x1Fu;
                minimum = 0x80u;
            } else if ((c & 0xF0) == 0xE0) {
                expected_bytes = 3;
                codepoint = c & 0x0Fu;
                minimum = 0x800u;
            } else if ((c & 0xF8) == 0xF0) {
                expected_bytes = 4;
                codepoint = c & 0x07u;
                minimum = 0x10000u;
            } else {
                return false;
            }

            for (int i = 1; i < expected_bytes; i++) {
                if (pos + i >= source_.size()) {
                    return false;
                }
                unsigned char cont = static_cast<unsigned char>(source_[pos + i]);

                if ((cont & 0xC0) != 0x80) {
                    return false;
                }

                codepoint = (codepoint << 6) | (cont & 0x3Fu);
            }

            if (codepoint < minimum) { return false; }
            if (codepoint > 0x10FFFFu) { return false; }
            if (codepoint >= 0xD800u && codepoint <= 0xDFFFu) { return false; }

            pos += expected_bytes;
        }

        return true;
    }

    void Lexer::skip_whitespace() {
        while (!is_at_end()) {
            char c = peek();
            if (c == ' ' || c == '\t') {
                advance();
            } else {
                break;
            }
        }
    }

    Token Lexer::scan_token() {
        skip_whitespace();

        if (is_at_end()) {
            return Token{ TokenType::EndOfFile, current_location(), "" };
        }

        char c = peek();

        if (c == '\n') {
            SourceLocation loc = current_location();
            advance();
            return Token{ TokenType::Newline, loc, "\n" };
        }

        if (c == '\r') {
            SourceLocation loc = current_location();
            advance();
            if (!is_at_end() && peek() == '\n') {
                advance();
            }
            return Token{ TokenType::Newline, loc, "\r\n" };
        }

        const unicode_identifier::Utf8Codepoint codepoint =
            unicode_identifier::decode_utf8(source_, position_);

        if (unicode_identifier::is_identifier_start(codepoint.value)) {
            if (at_literal_string_prefix()) {
                return read_literal_string();
            }

            return read_identifier();
        }

        if (is_digit(c) || (c == '.' && is_digit(peek_next()))) {
            return read_number();
        }

        if (c == '\'') {
            return read_char_literal();
        }

        if (c == '"') {
            return read_string_literal();
        }

        if (c == '/') {
            char next = peek_next();
            if (next == '/' || next == '*') {
                return read_comment();
            }
        }

        return read_operator_or_delimiter();
    }

    Token Lexer::read_identifier() {
        SourceLocation start_loc = current_location();
        std::size_t start_pos = position_;

        advance_codepoint();

        while (!is_at_end()) {
            const unicode_identifier::Utf8Codepoint next =
                unicode_identifier::decode_utf8(source_, position_);

            if (!unicode_identifier::is_identifier_continue(next.value)) {
                break;
            }

            advance_codepoint();
        }

        std::string_view lexeme = source_.substr(start_pos, position_ - start_pos);

        if (lexeme == "true" || lexeme == "false") {
            return Token{ TokenType::BoolLiteral, start_loc, lexeme };
        }

        auto it = KEYWORD_MAP.find(lexeme);
        if (it != KEYWORD_MAP.end()) {
            return Token{ it->second, start_loc, lexeme };
        }

        return Token{ TokenType::Identifier, start_loc, lexeme };
    }

    Token Lexer::read_number() {
        SourceLocation start_loc = current_location();
        std::size_t start_pos = position_;
        bool is_float = false;

        auto finish_number = [&](bool as_float) {
            std::size_t suffix_start = position_;

            while (!is_at_end() &&
                (std::isalnum(static_cast<unsigned char>(peek())) || peek() == '_')) {
                advance();
            }

            std::string_view suffix = source_.substr(suffix_start, position_ - suffix_start);

            if (!suffix.empty()) {
                const bool valid = as_float ? is_valid_float_suffix(suffix)
                                            : is_valid_integer_suffix(suffix);

                if (!valid) {
                    report_error(ErrorCode::InvalidNumericSuffix,
                        "invalid numeric literal suffix: only 'f', 'l', 's', 'u', 'lu' and 'su' "
                        "are allowed, got '" + std::string(suffix) + "'");
                }
            }

            std::string_view lexeme = source_.substr(start_pos, position_ - start_pos);
            return Token{ as_float ? TokenType::FloatLiteral : TokenType::IntegerLiteral,
                start_loc, lexeme };
        };

        if (peek() == '0' && (peek_next() == 'x' || peek_next() == 'X')) {
            advance();
            advance();

            if (!is_hex_digit(peek())) {
                report_error(ErrorCode::ExpressionSyntaxError,
                    "hexadecimal literal requires at least one hexadecimal digit");
                return Token{ TokenType::IntegerLiteral, start_loc,
                    source_.substr(start_pos, position_ - start_pos) };
            }

            while (!is_at_end() && is_hex_digit(peek())) {
                advance();
            }

            return finish_number(false);
        }

        if (peek() == '0' && is_octal_digit(peek_next())) {
            advance();

            while (!is_at_end() && is_octal_digit(peek())) {
                advance();
            }

            return finish_number(false);
        }

        if (peek() == '0' && is_digit(peek_next())) {
            std::size_t lookahead = position_;

            while (lookahead < source_.size() && is_digit(source_[lookahead])) {
                ++lookahead;
            }

            const char after_digits = lookahead < source_.size() ? source_[lookahead] : '\0';

            if (after_digits != '.' && after_digits != 'e' && after_digits != 'E') {
                advance();

                while (!is_at_end() && is_digit(peek())) {
                    advance();
                }

                report_error(ErrorCode::ExpressionSyntaxError,
                    "invalid digit in octal literal: only digits 0-7 are allowed "
                    "after a leading zero");
                return finish_number(false);
            }
        }

        while (!is_at_end() && is_digit(peek())) {
            advance();
        }

        if (!is_at_end() && peek() == '.') {
            char next = peek_next();

            if (is_digit(next)) {
                is_float = true;
                advance();

                while (!is_at_end() && is_digit(peek())) {
                    advance();
                }
            }
        }

        if (!is_at_end() && (peek() == 'e' || peek() == 'E')) {
            is_float = true;
            advance();

            if (!is_at_end() && (peek() == '+' || peek() == '-')) {
                advance();
            }

            if (!is_at_end() && is_digit(peek())) {
                while (!is_at_end() && is_digit(peek())) {
                    advance();
                }
            } else {
                report_error(ErrorCode::ExpressionSyntaxError,
                    "exponent requires at least one decimal digit after 'e' or 'E'");
            }
        }

        return finish_number(is_float);
    }

    Token Lexer::read_char_literal() {
        SourceLocation start_loc = current_location();
        std::size_t start_pos = position_;

        advance();

        if (is_at_end() || peek() == '\'') {
            report_error(ErrorCode::InvalidCharLiteral, "empty character literal");
            if (!is_at_end()) { advance(); }
            return Token{ TokenType::CharLiteral, start_loc, source_.substr(start_pos, position_ - start_pos) };
        }

        char ch = 0;
        if (peek() == '\\') {
            ch = parse_escape_sequence();
        } else {
            ch = advance();
        }

        if (is_at_end() || peek() != '\'') {
            report_error(ErrorCode::InvalidCharLiteral, "unclosed character literal or invalid escape sequence");

            while (!is_at_end() && peek() != '\'' && peek() != '\n') {
                advance();
            }

            if (!is_at_end() && peek() == '\'') {
                advance();
            }
        } else {
            advance();
        }

        std::string_view lexeme = source_.substr(start_pos, position_ - start_pos);
        return Token{ TokenType::CharLiteral, start_loc, lexeme };
    }

    Token Lexer::read_string_literal() {
        SourceLocation start_loc = current_location();
        std::size_t start_pos = position_;

        advance();

        bool is_closed = false;

        while (!is_at_end()) {
            char c = peek();
            if (c == '"') {
                advance();
                is_closed = true;
                break;
            }

            if (c == '\\') {
                parse_escape_sequence();
            } else {
                advance();
            }
        }

        if (!is_closed) {
            report_error(ErrorCode::UnclosedStringLiteral, "unclosed string literal");
        }

        std::string_view lexeme = source_.substr(start_pos, position_ - start_pos);
        return Token{ TokenType::StringLiteral, start_loc, lexeme };
    }

    Token Lexer::read_literal_string() {
        SourceLocation start_loc = current_location();
        std::size_t start_pos = position_;

        for (std::size_t i = 0; i < literal_string_prefix.size(); ++i) {
            advance();
        }

        bool is_closed = false;

        while (!is_at_end()) {
            if (peek() == '"') {
                advance();
                is_closed = true;
                break;
            }

            advance();
        }

        if (!is_closed) {
            report_error(ErrorCode::UnclosedStringLiteral, "unclosed string literal");
        }

        std::string_view lexeme = source_.substr(start_pos, position_ - start_pos);
        return Token{ TokenType::StringLiteral, start_loc, lexeme };
    }

    Token Lexer::read_comment() {
        SourceLocation start_loc = current_location();
        std::size_t start_pos = position_;

        advance();

        if (peek() == '/') {
            advance();

            while (!is_at_end() && peek() != '\n') {
                advance();
            }

            return scan_token();
        } else if (peek() == '*') {
            advance();

            bool is_closed = false;

            while (!is_at_end()) {
                if (peek() == '*' && peek_next() == '/') {
                    advance();
                    advance();
                    is_closed = true;
                    break;
                }

                advance();
            }

            if (!is_closed) {
                report_error(ErrorCode::ExpressionSyntaxError, "unclosed multi-line comment");
            }

            return scan_token();
        }

        return Token{ TokenType::Slash, start_loc, "/" };
    }

    Token Lexer::read_operator_or_delimiter() {
        SourceLocation start_loc = current_location();
        const unicode_identifier::Utf8Codepoint codepoint =
            unicode_identifier::decode_utf8(source_, position_);

        if (codepoint.length > 1) {
            std::string msg = "unexpected character '";
            msg.append(source_.substr(position_, codepoint.length));
            msg.push_back('\'');
            report_error(ErrorCode::ExpressionSyntaxError, msg);

            std::string_view lexeme =
                source_.substr(position_, codepoint.length);
            for (std::size_t i = 0; i < codepoint.length; ++i) {
                advance();
            }
            return Token{ TokenType::Unknown, start_loc, lexeme };
        }

        char c = advance();

        switch (c) {
        case '=':
            if (!is_at_end() && peek() == '=') {
                advance();
                return Token{ TokenType::Equal, start_loc, "==" };
            }

            return Token{ TokenType::Assign, start_loc, "=" };

        case '+':
            if (!is_at_end() && peek() == '+') {
                advance();
                return Token{ TokenType::Increment, start_loc, "++" };
            }

            if (!is_at_end() && peek() == '=') {
                advance();
                return Token{ TokenType::PlusAssign, start_loc, "+=" };
            }

            return Token{ TokenType::Plus, start_loc, "+" };

        case '-':
            if (!is_at_end() && peek() == '-') {
                advance();
                return Token{ TokenType::Decrement, start_loc, "--" };
            }

            if (!is_at_end() && peek() == '=') {
                advance();
                return Token{ TokenType::MinusAssign, start_loc, "-=" };
            }

            if (!is_at_end() && peek() == '>') {
                advance();
                return Token{ TokenType::Arrow, start_loc, "->" };
            }

            return Token{ TokenType::Minus, start_loc, "-" };

        case '*':
            if (!is_at_end() && peek() == '*') {
                advance();
                return Token{ TokenType::Power, start_loc, "**" };
            }

            if (!is_at_end() && peek() == '=') {
                advance();
                return Token{ TokenType::StarAssign, start_loc, "*=" };
            }

            return Token{ TokenType::Star, start_loc, "*" };

        case '/':
            if (!is_at_end() && peek() == '=') {
                advance();
                return Token{ TokenType::SlashAssign, start_loc, "/=" };
            }

            return Token{ TokenType::Slash, start_loc, "/" };

        case '%':
            if (!is_at_end() && peek() == '=') {
                advance();
                return Token{ TokenType::PercentAssign, start_loc, "%=" };
            }

            return Token{ TokenType::Percent, start_loc, "%" };

        case '^':
            if (!is_at_end() && peek() == '=') {
                advance();
                return Token{ TokenType::XorAssign, start_loc, "^=" };
            }

            return Token{ TokenType::Caret, start_loc, "^" };

        case '~':
            return Token{ TokenType::Tilde, start_loc, "~" };

        case '?':
            return Token{ TokenType::Question, start_loc, "?" };

        case '>':
            if (!is_at_end() && peek() == '=') {
                advance();
                return Token{ TokenType::GreaterEqual, start_loc, ">=" };
            }

            return Token{ TokenType::Greater, start_loc, ">" };

        case '<':
            if (!is_at_end() && peek() == '=') {
                advance();
                return Token{ TokenType::LessEqual, start_loc, "<=" };
            }

            return Token{ TokenType::Less, start_loc, "<" };

        case '!':
            if (!is_at_end() && peek() == '=') {
                advance();
                return Token{ TokenType::NotEqual, start_loc, "!=" };
            }

            return Token{ TokenType::LogicalNot, start_loc, "!" };

        case '&':
            if (!is_at_end() && peek() == '&') {
                advance();
                return Token{ TokenType::LogicalAnd, start_loc, "&&" };
            }

            if (!is_at_end() && peek() == '=') {
                advance();
                return Token{ TokenType::AndAssign, start_loc, "&=" };
            }

            return Token{ TokenType::AddressOf, start_loc, "&" };

        case '|':
            if (!is_at_end() && peek() == '|') {
                advance();
                return Token{ TokenType::LogicalOr, start_loc, "||" };
            }

            if (!is_at_end() && peek() == '=') {
                advance();
                return Token{ TokenType::OrAssign, start_loc, "|=" };
            }

            return Token{ TokenType::Pipe, start_loc, "|" };

        case '(':
            return Token{ TokenType::LeftParen, start_loc, "(" };
        case ')':
            return Token{ TokenType::RightParen, start_loc, ")" };
        case '{':
            return Token{ TokenType::LeftBrace, start_loc, "{" };
        case '}':
            return Token{ TokenType::RightBrace, start_loc, "}" };
        case '[':
            return Token{ TokenType::LeftBracket, start_loc, "[" };
        case ']':
            return Token{ TokenType::RightBracket, start_loc, "]" };
        case ',':
            return Token{ TokenType::Comma, start_loc, "," };
        case ';':
            return Token{ TokenType::Semicolon, start_loc, ";" };
        case ':':
            if (!is_at_end() && peek() == ':') {
                advance();
                return Token{ TokenType::ColonColon, start_loc, "::" };
            }

            return Token{ TokenType::Colon, start_loc, ":" };
        case '.':
            if (!is_at_end() && peek() == '.' && peek_next() == '.') {
                advance();
                advance();
                return Token{ TokenType::Ellipsis, start_loc, "..." };
            }

            return Token{ TokenType::Dot, start_loc, "." };
        case '@':
            return Token{ TokenType::At, start_loc, "@" };

        case '\\':
            diag_.report_error_template(start_loc, ErrorCode::ExpressionSyntaxError,
                { std::string(source_.substr(position_ - 1, 1)) });
            has_error_ = true;
            return Token{ TokenType::Identifier, start_loc,
                source_.substr(position_ - 1, 1) };

        default: {
            std::string msg = "unexpected character '";
            msg.push_back(c);
            msg.push_back('\'');
            report_error(ErrorCode::ExpressionSyntaxError, msg);
            return Token{ TokenType::Unknown, start_loc,
                source_.substr(position_ - 1, 1) };
        }
        }
    }

    char Lexer::parse_escape_sequence() {
        if (is_at_end() || peek() != '\\') {
            return '\\';
        }

        advance();

        if (is_at_end()) {
            report_error(ErrorCode::InvalidCharLiteral, "unexpected end after escape sequence");
            return '\\';
        }

        char c = advance();

        switch (c) {
        case 'n':  return '\n';
        case 't':  return '\t';
        case 'r':  return '\r';
        case 'b':  return '\b';
        case 'a':  return '\a';
        case 'f':  return '\f';
        case 'v':  return '\v';
        case '\\': return '\\';
        case '"':  return '"';
        case '\'': return '\'';

        case 'x': {
            if (is_at_end()) {
                report_error(ErrorCode::InvalidCharLiteral, "incomplete hex escape sequence");
                return 'x';
            }

            char hex_digits[3] = { 0, 0, 0 };
            int count = 0;

            while (count < 2 && !is_at_end() && is_hex_digit(peek())) {
                hex_digits[count] = advance();
                count++;
            }

            if (count == 0) {
                report_error(ErrorCode::InvalidCharLiteral, "hex escape sequence requires at least one hex digit");
                return 'x';
            }

            std::string_view hex_str(hex_digits, count);
            int value = 0;
            auto [ptr, ec] = std::from_chars(hex_str.data(), hex_str.data() + hex_str.size(), value, 16);

            if (ec != std::errc()) {
                report_error(ErrorCode::InvalidCharLiteral, "invalid hex escape sequence");
                return 'x';
            }

            return static_cast<char>(value);
        }

        default: {
            if (is_octal_digit(c)) {
                char oct_digits[4] = { c, 0, 0, 0 };
                int count = 1;

                while (count < 3 && !is_at_end() && is_octal_digit(peek())) {
                    oct_digits[count] = advance();
                    count++;
                }

                std::string_view oct_str(oct_digits, count);
                int value = 0;
                auto [ptr, ec] = std::from_chars(oct_str.data(), oct_str.data() + oct_str.size(), value, 8);

                if (ec != std::errc()) {
                    report_error(ErrorCode::InvalidCharLiteral, "invalid octal escape sequence");
                    return c;
                }

                if (value > 255) {
                    report_error(ErrorCode::InvalidCharLiteral, "octal escape sequence value out of range (max 377)");
                    return c;
                }

                return static_cast<char>(value);
            }

            std::string msg = "unknown escape sequence '\\";
            msg.push_back(c);
            msg.push_back('\'');
            report_error(ErrorCode::InvalidCharLiteral, msg);
            return c;
        }
        }
    }

    char Lexer::advance() {
        if (is_at_end()) {
            return '\0';
        }

        char c = source_[position_];
        position_++;

        if (c == '\n') {
            line_++;
            column_ = 1;
        } else if (c == '\t') {
            column_ = column_after_tab(column_);
        } else {
            column_++;
        }

        return c;
    }

    std::size_t Lexer::advance_codepoint() {
        const unicode_identifier::Utf8Codepoint codepoint =
            unicode_identifier::decode_utf8(source_, position_);

        if (codepoint.length == 0) {
            return 0;
        }

        for (std::size_t i = 0; i < codepoint.length; ++i) {
            advance();
        }

        return codepoint.length;
    }

    char Lexer::peek() const {
        if (is_at_end()) {
            return '\0';
        }

        return source_[position_];
    }

    char Lexer::peek_next() const {
        if (position_ + 1 >= source_.size()) {
            return '\0';
        }

        return source_[position_ + 1];
    }

    bool Lexer::is_at_end() const {
        return position_ >= source_.size();
    }

    bool Lexer::at_literal_string_prefix() const noexcept {
        return position_ + literal_string_prefix.size() <= source_.size() &&
            source_.compare(position_, literal_string_prefix.size(),
                literal_string_prefix) == 0;
    }

    bool Lexer::match(char expected) {
        if (is_at_end() || peek() != expected) {
            return false;
        }

        advance();
        return true;
    }

    void Lexer::skip() {
        if (!is_at_end()) {
            advance();
        }
    }

    void Lexer::report_error(ErrorCode code, std::string_view message) {
        diag_.report_error(current_location(), code, message);
        has_error_ = true;
    }

    void Lexer::report_error_at(SourceLocation loc, ErrorCode code, std::string_view message) {
        diag_.report_error(loc, code, message);
        has_error_ = true;
    }

}
