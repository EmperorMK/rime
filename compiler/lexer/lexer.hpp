#pragma once

#include "compiler/diagnostics/diagnostics.hpp"

#include <cstdint>
#include <string_view>
#include <vector>

namespace rime {

enum class TokenKind : uint8_t {
    Eof = 0,
    Invalid,

    // Identifiers & Literals
    Ident,
    IntLit,
    FloatLit,
    StringLit,
    CharLit,

    // Keywords
    KwFn,
    KwLet,
    KwVar,
    KwConst,
    KwStruct,
    KwEnum,
    KwPub,
    KwIf,
    KwElse,
    KwWhile,
    KwFor,
    KwIn,
    KwLoop,
    KwBreak,
    KwContinue,
    KwReturn,
    KwTrue,
    KwFalse,
    KwRead,
    KwInout,
    KwMove,
    KwAs,
    KwUnsafe,
    KwMatch,
    KwTrait,
    KwImpl,
    KwSelf,
    KwComptime,
    KwRegion,
    KwScope,
    KwExtern,
    KwAsync,
    KwAwait,
    KwUse,

    // Punctuation
    LParen,
    RParen,
    LBrace,
    RBrace,
    LBracket,
    RBracket,
    Comma,
    Colon,
    Semicolon,
    Dot,
    Arrow,      // ->
    FatArrow,   // =>
    Question,   // ?
    At,         // @

    // Operators
    Plus,
    Minus,
    Star,
    Slash,
    Percent,
    Eq,         // =
    EqEq,       // ==
    BangEq,     // !=
    Lt,         // <
    LtEq,       // <=
    Gt,         // >
    GtEq,       // >=
    AmpAmp,     // &&
    PipePipe,   // ||
    Bang,       // !
    PlusEq,     // +=
    MinusEq,    // -=
    StarEq,     // *=
    SlashEq,    // /=
    PercentEq,  // %=
    Amp,        // &
    Pipe,       // |
    Caret,      // ^
    Tilde,      // ~
};

struct Token {
    TokenKind kind = TokenKind::Eof;
    bool newline_before = false;
    Span span;
};

const char* token_kind_name(TokenKind k);

class Lexer {
public:
    Lexer(const SourceFile& src, Diagnostics& diags);
    std::vector<Token> tokenize();

private:
    const SourceFile& src_;
    Diagnostics& diags_;
    uint32_t pos_ = 0;

    bool at_end() const { return pos_ >= src_.text.size(); }
    char peek(uint32_t offset = 0) const;
    char advance();
    void skip_trivia(bool& saw_newline);
    Token lex_ident_or_kw(uint32_t start, bool nl);
    Token lex_number(uint32_t start, bool nl);
    Token lex_string(uint32_t start, bool nl);
    Token lex_char(uint32_t start, bool nl);
};

} // namespace rime
