#ifndef GALLT_COMMON_TOKEN_HPP
#define GALLT_COMMON_TOKEN_HPP

#include "source_location.hpp"
#include <string_view>
#include <cstdint>

namespace gallt {

    enum class TokenType : std::uint16_t {
        Keyword_Int,
        Keyword_Lint,
        Keyword_Sint,
        Keyword_Uint,
        Keyword_Luint,
        Keyword_Suint,
        Keyword_Float,
        Keyword_Double,
        Keyword_Char,
        Keyword_Uchar,
        Keyword_Bool,
        Keyword_String,
        Keyword_Void,
        Keyword_Struct,
        Keyword_Union,
        Keyword_If,
        Keyword_Else,
        Keyword_For,
        Keyword_While,
        Keyword_Switch,
        Keyword_Case,
        Keyword_Fallthrough,
        Keyword_Break,
        Keyword_Continue,
        Keyword_Return,
        Keyword_Guide,
        Keyword_Clib,
        Keyword_Extern,
        Keyword_Null,
        Keyword_Heap,
        Keyword_Generic,
        Keyword_Namespace,
        Keyword_Access,
        Keyword_Addition,
        Keyword_Emit,
        Keyword_Export,
        Keyword_Const,
        Keyword_Cast,
        Keyword_Bitcopy,
        Keyword_Typealias,
        Keyword_Reflect,
        Identifier,
        IntegerLiteral,
        FloatLiteral,
        CharLiteral,
        StringLiteral,
        BoolLiteral,
        Assign,
        PlusAssign,
        MinusAssign,
        StarAssign,
        SlashAssign,
        PercentAssign,
        AndAssign,
        OrAssign,
        XorAssign,
        Equal,
        NotEqual,
        Greater,
        Less,
        GreaterEqual,
        LessEqual,
        Plus,
        Minus,
        Star,
        Slash,
        Percent,
        Pipe,
        Caret,
        Tilde,
        Power,
        Increment,
        Decrement,
        AddressOf,
        LogicalAnd,
        LogicalOr,
        LogicalNot,
        Dot,
        Arrow,
        Question,
        ColonColon,
        LeftParen,
        RightParen,
        LeftBrace,
        RightBrace,
        LeftBracket,
        RightBracket,
        Comma,
        Semicolon,
        Colon,
        Newline,
        EndOfFile,
        At,
        Ellipsis,
        Unknown,
    };

    struct Token {
        TokenType type;
        SourceLocation location;
        std::string_view lexeme;

        Token() = default;

        Token(TokenType t, SourceLocation loc, std::string_view lex)
            : type(t), location(loc), lexeme(lex) {
        }

        bool is(TokenType t) const noexcept { return type == t; }

        bool is_keyword() const noexcept {
            return type >= TokenType::Keyword_Int && type <= TokenType::Keyword_Reflect;
        }

        bool is_literal() const noexcept {
            return type >= TokenType::IntegerLiteral && type <= TokenType::BoolLiteral;
        }

        bool is_operator() const noexcept {
            return type >= TokenType::Assign && type <= TokenType::ColonColon;
        }

        bool is_delimiter() const noexcept {
            return type >= TokenType::LeftParen && type <= TokenType::Semicolon;
        }
    };

    const char* token_type_to_string(TokenType type) noexcept;

    bool is_bool_literal(std::string_view lexeme) noexcept;

    bool is_keyword_string(std::string_view lexeme) noexcept;

    TokenType keyword_to_token_type(std::string_view lexeme) noexcept;

    inline constexpr std::string_view literal_string_prefix = "literal\"";

    inline bool is_quoted_string_lexeme(std::string_view lexeme) noexcept {
        return lexeme.size() >= 2 &&
            lexeme.front() == '"' &&
            lexeme.back() == '"';
    }

    inline bool is_literal_string_lexeme(std::string_view lexeme) noexcept {
        return lexeme.size() > literal_string_prefix.size() &&
            lexeme.compare(0, literal_string_prefix.size(),
                literal_string_prefix) == 0 &&
            lexeme.back() == '"';
    }

    inline std::string_view literal_string_content(std::string_view lexeme) noexcept {
        if (!is_literal_string_lexeme(lexeme)) {
            return std::string_view();
        }

        return lexeme.substr(literal_string_prefix.size(),
            lexeme.size() - literal_string_prefix.size() - 1);
    }

}

#endif
