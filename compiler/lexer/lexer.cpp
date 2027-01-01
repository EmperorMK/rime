#include "compiler/lexer/lexer.hpp"

#include <cctype>

namespace rime {

const char* token_kind_name(TokenKind k) {
    switch (k) {
        case TokenKind::Eof: return "EOF";
        case TokenKind::Invalid: return "INVALID";
        case TokenKind::Ident: return "IDENT";
        case TokenKind::IntLit: return "INT";
        case TokenKind::FloatLit: return "FLOAT";
        case TokenKind::StringLit: return "STRING";
        case TokenKind::CharLit: return "CHAR";
        case TokenKind::KwFn: return "fn";
        case TokenKind::KwLet: return "let";
        case TokenKind::KwVar: return "var";
        case TokenKind::KwConst: return "const";
        case TokenKind::KwStruct: return "struct";
        case TokenKind::KwEnum: return "enum";
        case TokenKind::KwPub: return "pub";
        case TokenKind::KwIf: return "if";
        case TokenKind::KwElse: return "else";
        case TokenKind::KwWhile: return "while";
        case TokenKind::KwFor: return "for";
        case TokenKind::KwIn: return "in";
        case TokenKind::KwLoop: return "loop";
        case TokenKind::KwBreak: return "break";
        case TokenKind::KwContinue: return "continue";
        case TokenKind::KwReturn: return "return";
        case TokenKind::KwTrue: return "true";
        case TokenKind::KwFalse: return "false";
        case TokenKind::KwRead: return "read";
        case TokenKind::KwInout: return "inout";
        case TokenKind::KwMove: return "move";
        case TokenKind::KwAs: return "as";
        case TokenKind::KwUnsafe: return "unsafe";
        case TokenKind::KwMatch: return "match";
        case TokenKind::KwTrait: return "trait";
        case TokenKind::KwImpl: return "impl";
        case TokenKind::KwSelf: return "self";
        case TokenKind::KwComptime: return "comptime";
        case TokenKind::KwRegion: return "region";
        case TokenKind::KwScope: return "scope";
        case TokenKind::KwExtern: return "extern";
        case TokenKind::KwAsync: return "async";
        case TokenKind::KwAwait: return "await";
        case TokenKind::KwUse: return "use";
        case TokenKind::LParen: return "(";
        case TokenKind::RParen: return ")";
        case TokenKind::LBrace: return "{";
        case TokenKind::RBrace: return "}";
        case TokenKind::LBracket: return "[";
        case TokenKind::RBracket: return "]";
        case TokenKind::Comma: return ",";
        case TokenKind::Colon: return ":";
        case TokenKind::Semicolon: return ";";
        case TokenKind::Dot: return ".";
        case TokenKind::Arrow: return "->";
        case TokenKind::FatArrow: return "=>";
        case TokenKind::Question: return "?";
        case TokenKind::At: return "@";
        case TokenKind::Plus: return "+";
        case TokenKind::Minus: return "-";
        case TokenKind::Star: return "*";
        case TokenKind::Slash: return "/";
        case TokenKind::Percent: return "%";
        case TokenKind::Eq: return "=";
        case TokenKind::EqEq: return "==";
        case TokenKind::BangEq: return "!=";
        case TokenKind::Lt: return "<";
        case TokenKind::LtEq: return "<=";
        case TokenKind::Gt: return ">";
        case TokenKind::GtEq: return ">=";
        case TokenKind::AmpAmp: return "&&";
        case TokenKind::PipePipe: return "||";
        case TokenKind::Bang: return "!";
        case TokenKind::PlusEq: return "+=";
        case TokenKind::MinusEq: return "-=";
        case TokenKind::StarEq: return "*=";
        case TokenKind::SlashEq: return "/=";
        case TokenKind::PercentEq: return "%=";
        case TokenKind::Amp: return "&";
        case TokenKind::Pipe: return "|";
        case TokenKind::Caret: return "^";
        case TokenKind::Tilde: return "~";
    }
    return "?";
}

namespace {

bool is_ident_start(char c) {
    return std::isalpha(static_cast<unsigned char>(c)) || c == '_';
}

bool is_ident_cont(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
}

TokenKind lookup_keyword(std::string_view s) {
    if (s == "fn") return TokenKind::KwFn;
    if (s == "let") return TokenKind::KwLet;
    if (s == "var") return TokenKind::KwVar;
    if (s == "const") return TokenKind::KwConst;
    if (s == "struct") return TokenKind::KwStruct;
    if (s == "enum") return TokenKind::KwEnum;
    if (s == "pub") return TokenKind::KwPub;
    if (s == "if") return TokenKind::KwIf;
    if (s == "else") return TokenKind::KwElse;
    if (s == "while") return TokenKind::KwWhile;
    if (s == "for") return TokenKind::KwFor;
    if (s == "in") return TokenKind::KwIn;
    if (s == "loop") return TokenKind::KwLoop;
    if (s == "break") return TokenKind::KwBreak;
    if (s == "continue") return TokenKind::KwContinue;
    if (s == "return") return TokenKind::KwReturn;
    if (s == "true") return TokenKind::KwTrue;
    if (s == "false") return TokenKind::KwFalse;
    if (s == "read") return TokenKind::KwRead;
    if (s == "inout") return TokenKind::KwInout;
    if (s == "move") return TokenKind::KwMove;
    if (s == "as") return TokenKind::KwAs;
    if (s == "unsafe") return TokenKind::KwUnsafe;
    if (s == "match") return TokenKind::KwMatch;
    if (s == "trait") return TokenKind::KwTrait;
    if (s == "impl") return TokenKind::KwImpl;
    if (s == "self") return TokenKind::KwSelf;
    if (s == "comptime") return TokenKind::KwComptime;
    if (s == "region") return TokenKind::KwRegion;
    if (s == "scope") return TokenKind::KwScope;
    if (s == "extern") return TokenKind::KwExtern;
    if (s == "async") return TokenKind::KwAsync;
    if (s == "await") return TokenKind::KwAwait;
    if (s == "use") return TokenKind::KwUse;
    return TokenKind::Ident;
}

} // namespace

Lexer::Lexer(const SourceFile& src, Diagnostics& diags)
    : src_(src), diags_(diags) {}

char Lexer::peek(uint32_t offset) const {
    size_t idx = static_cast<size_t>(pos_) + offset;
    return idx < src_.text.size() ? src_.text[idx] : '\0';
}

char Lexer::advance() {
    if (at_end()) return '\0';
    return src_.text[pos_++];
}

void Lexer::skip_trivia(bool& saw_newline) {
    saw_newline = false;
    while (!at_end()) {
        char c = peek();
        if (c == ' ' || c == '\t' || c == '\r') {
            advance();
        } else if (c == '\n') {
            saw_newline = true;
            advance();
        } else if (c == '/' && peek(1) == '/') {
            advance();
            advance();
            while (!at_end() && peek() != '\n') advance();
        } else if (c == '/' && peek(1) == '*') {
            uint32_t start = pos_;
            advance();
            advance();
            int depth = 1;
            while (!at_end() && depth > 0) {
                if (peek() == '\n') saw_newline = true;
                if (peek() == '/' && peek(1) == '*') {
                    advance();
                    advance();
                    ++depth;
                } else if (peek() == '*' && peek(1) == '/') {
                    advance();
                    advance();
                    --depth;
                } else {
                    advance();
                }
            }
            if (depth > 0) {
                diags_.error("E0001", "unterminated block comment", {start, pos_});
            }
        } else {
            break;
        }
    }
}

Token Lexer::lex_ident_or_kw(uint32_t start, bool nl) {
    while (!at_end() && is_ident_cont(peek())) advance();
    Span sp{start, pos_};
    TokenKind kind = lookup_keyword(src_.slice(sp));
    return {kind, nl, sp};
}

Token Lexer::lex_number(uint32_t start, bool nl) {
    bool is_float = false;
    if (src_.text[start] == '0' && (peek() == 'x' || peek() == 'X')) {
        advance();
        while (!at_end() && (std::isxdigit(static_cast<unsigned char>(peek())) || peek() == '_')) advance();
        return {TokenKind::IntLit, nl, {start, pos_}};
    }
    if (src_.text[start] == '0' && (peek() == 'b' || peek() == 'B')) {
        advance();
        while (!at_end() && (peek() == '0' || peek() == '1' || peek() == '_')) advance();
        return {TokenKind::IntLit, nl, {start, pos_}};
    }
    while (!at_end() && (std::isdigit(static_cast<unsigned char>(peek())) || peek() == '_')) advance();
    if (peek() == '.' && std::isdigit(static_cast<unsigned char>(peek(1)))) {
        is_float = true;
        advance();
        while (!at_end() && (std::isdigit(static_cast<unsigned char>(peek())) || peek() == '_')) advance();
    }
    if (peek() == 'e' || peek() == 'E') {
        is_float = true;
        advance();
        if (peek() == '+' || peek() == '-') advance();
        while (!at_end() && std::isdigit(static_cast<unsigned char>(peek()))) advance();
    }
    return {is_float ? TokenKind::FloatLit : TokenKind::IntLit, nl, {start, pos_}};
}

Token Lexer::lex_string(uint32_t start, bool nl) {
    while (!at_end()) {
        char c = advance();
        if (c == '"') {
            return {TokenKind::StringLit, nl, {start, pos_}};
        }
        if (c == '\\' && !at_end()) {
            advance();
        } else if (c == '\n') {
            diags_.error("E0002", "unterminated string literal", {start, pos_});
            return {TokenKind::Invalid, nl, {start, pos_}};
        }
    }
    diags_.error("E0002", "unterminated string literal", {start, pos_});
    return {TokenKind::Invalid, nl, {start, pos_}};
}

Token Lexer::lex_char(uint32_t start, bool nl) {
    if (at_end()) {
        diags_.error("E0003", "unterminated char literal", {start, pos_});
        return {TokenKind::Invalid, nl, {start, pos_}};
    }
    char c = advance();
    if (c == '\\' && !at_end()) advance();
    if (peek() == '\'') {
        advance();
        return {TokenKind::CharLit, nl, {start, pos_}};
    }
    diags_.error("E0003", "unterminated or multi-character literal", {start, pos_},
                 "Rime has no 'lifetime syntax; single quotes are for single characters.");
    return {TokenKind::Invalid, nl, {start, pos_}};
}

std::vector<Token> Lexer::tokenize() {
    std::vector<Token> out;
    out.reserve(src_.text.size() / 4 + 16);
    while (true) {
        bool nl = false;
        skip_trivia(nl);
        uint32_t start = pos_;
        if (at_end()) {
            out.push_back({TokenKind::Eof, nl, {start, start}});
            break;
        }
        char c = advance();
        if (is_ident_start(c)) {
            out.push_back(lex_ident_or_kw(start, nl));
            continue;
        }
        if (std::isdigit(static_cast<unsigned char>(c))) {
            out.push_back(lex_number(start, nl));
            continue;
        }
        TokenKind k = TokenKind::Invalid;
        switch (c) {
            case '"': out.push_back(lex_string(start, nl)); continue;
            case '\'': out.push_back(lex_char(start, nl)); continue;
            case '(': k = TokenKind::LParen; break;
            case ')': k = TokenKind::RParen; break;
            case '{': k = TokenKind::LBrace; break;
            case '}': k = TokenKind::RBrace; break;
            case '[': k = TokenKind::LBracket; break;
            case ']': k = TokenKind::RBracket; break;
            case ',': k = TokenKind::Comma; break;
            case ':': k = TokenKind::Colon; break;
            case ';': k = TokenKind::Semicolon; break;
            case '.': k = TokenKind::Dot; break;
            case '?': k = TokenKind::Question; break;
            case '@': k = TokenKind::At; break;
            case '~': k = TokenKind::Tilde; break;
            case '^': k = TokenKind::Caret; break;
            case '+':
                if (peek() == '=') { advance(); k = TokenKind::PlusEq; }
                else k = TokenKind::Plus;
                break;
            case '-':
                if (peek() == '>') { advance(); k = TokenKind::Arrow; }
                else if (peek() == '=') { advance(); k = TokenKind::MinusEq; }
                else k = TokenKind::Minus;
                break;
            case '*':
                if (peek() == '=') { advance(); k = TokenKind::StarEq; }
                else k = TokenKind::Star;
                break;
            case '/':
                if (peek() == '=') { advance(); k = TokenKind::SlashEq; }
                else k = TokenKind::Slash;
                break;
            case '%':
                if (peek() == '=') { advance(); k = TokenKind::PercentEq; }
                else k = TokenKind::Percent;
                break;
            case '=':
                if (peek() == '=') { advance(); k = TokenKind::EqEq; }
                else if (peek() == '>') { advance(); k = TokenKind::FatArrow; }
                else k = TokenKind::Eq;
                break;
            case '!':
                if (peek() == '=') { advance(); k = TokenKind::BangEq; }
                else k = TokenKind::Bang;
                break;
            case '<':
                if (peek() == '=') { advance(); k = TokenKind::LtEq; }
                else k = TokenKind::Lt;
                break;
            case '>':
                if (peek() == '=') { advance(); k = TokenKind::GtEq; }
                else k = TokenKind::Gt;
                break;
            case '&':
                if (peek() == '&') { advance(); k = TokenKind::AmpAmp; }
                else k = TokenKind::Amp;
                break;
            case '|':
                if (peek() == '|') { advance(); k = TokenKind::PipePipe; }
                else k = TokenKind::Pipe;
                break;
            default:
                diags_.error("E0004", std::string("unexpected character '") + c + "'", {start, pos_});
                k = TokenKind::Invalid;
                break;
        }
        out.push_back({k, nl, {start, pos_}});
    }
    return out;
}

} // namespace rime
