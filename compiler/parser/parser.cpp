#include "compiler/parser/parser.hpp"

#include <string>
#include <utility>

namespace rime {
namespace {

struct InfixBp {
    int left = -1;
    int right = -1;
    BinOp op = BinOp::Add;
};

InfixBp infix_bp(TokenKind k) {
    switch (k) {
        case TokenKind::Eq: return {2, 1, BinOp::Assign};
        case TokenKind::PlusEq: return {2, 1, BinOp::AddAssign};
        case TokenKind::MinusEq: return {2, 1, BinOp::SubAssign};
        case TokenKind::StarEq: return {2, 1, BinOp::MulAssign};
        case TokenKind::SlashEq: return {2, 1, BinOp::DivAssign};
        case TokenKind::PercentEq: return {2, 1, BinOp::ModAssign};
        case TokenKind::PipePipe: return {4, 5, BinOp::Or};
        case TokenKind::AmpAmp: return {6, 7, BinOp::And};
        case TokenKind::Pipe: return {8, 9, BinOp::BitOr};
        case TokenKind::Caret: return {10, 11, BinOp::BitXor};
        case TokenKind::Amp: return {12, 13, BinOp::BitAnd};
        case TokenKind::EqEq: return {14, 15, BinOp::Eq};
        case TokenKind::BangEq: return {14, 15, BinOp::Ne};
        case TokenKind::Lt: return {16, 17, BinOp::Lt};
        case TokenKind::LtEq: return {16, 17, BinOp::Le};
        case TokenKind::Gt: return {16, 17, BinOp::Gt};
        case TokenKind::GtEq: return {16, 17, BinOp::Ge};
        case TokenKind::Plus: return {18, 19, BinOp::Add};
        case TokenKind::Minus: return {18, 19, BinOp::Sub};
        case TokenKind::Star: return {20, 21, BinOp::Mul};
        case TokenKind::Slash: return {20, 21, BinOp::Div};
        case TokenKind::Percent: return {20, 21, BinOp::Mod};
        default: return {-1, -1, BinOp::Add};
    }
}

Span join(Span a, Span b) {
    return {a.start, b.end >= a.start ? b.end : a.end};
}

} // namespace

Parser::Parser(const SourceFile& src, const std::vector<Token>& tokens, Diagnostics& diags)
    : src_(src), tokens_(tokens), diags_(diags), ast_(&owned_) {
    ast_->nodes.reserve(tokens.size() / 2 + 16);
}

Parser::Parser(const SourceFile& src, const std::vector<Token>& tokens, Diagnostics& diags,
               AstArena& arena)
    : src_(src), tokens_(tokens), diags_(diags), ast_(&arena) {}

const Token& Parser::peek(size_t offset) const {
    size_t idx = pos_ + offset;
    if (idx >= tokens_.size()) return tokens_.back();
    return tokens_[idx];
}

const Token& Parser::advance() {
    const Token& t = peek();
    if (pos_ + 1 < tokens_.size()) ++pos_;
    return t;
}

bool Parser::match(TokenKind k) {
    if (check(k)) {
        advance();
        return true;
    }
    return false;
}

bool Parser::expect(TokenKind k, const char* what) {
    if (check(k)) {
        advance();
        return true;
    }
    diags_.error("E0100",
                 std::string("expected ") + what + ", found '" + token_kind_name(peek().kind) + "'",
                 peek().span);
    return false;
}

void Parser::consume_stmt_sep() {
    while (match(TokenKind::Semicolon)) {}
}

void Parser::synchronize_top() {
    while (!check(TokenKind::Eof)) {
        switch (peek().kind) {
            case TokenKind::KwPub:
            case TokenKind::KwFn:
            case TokenKind::KwComptime:
            case TokenKind::KwUnsafe:
            case TokenKind::KwAsync:
            case TokenKind::KwAwait:
            case TokenKind::At:
            case TokenKind::KwStruct:
            case TokenKind::KwEnum:
            case TokenKind::KwConst:
            case TokenKind::KwTrait:
            case TokenKind::KwImpl:
            case TokenKind::KwUse:
            case TokenKind::KwExtern:
                return;
            default:
                advance();
                break;
        }
    }
}

void Parser::synchronize_stmt() {
    while (!check(TokenKind::Eof) && !check(TokenKind::RBrace)) {
        if (match(TokenKind::Semicolon)) return;
        if (peek().newline_before) return;
        switch (peek().kind) {
            case TokenKind::KwLet:
            case TokenKind::KwVar:
            case TokenKind::KwIf:
            case TokenKind::KwWhile:
            case TokenKind::KwFor:
            case TokenKind::KwLoop:
            case TokenKind::KwReturn:
            case TokenKind::KwBreak:
            case TokenKind::KwContinue:
            case TokenKind::KwMatch:
                return;
            default:
                advance();
                break;
        }
    }
}

std::pair<uint32_t, uint32_t> Parser::parse_generic_params() {
    if (!match(TokenKind::Lt)) return {0, 0};
    std::vector<GenericParam> gs;
    while (!check(TokenKind::Gt) && !check(TokenKind::Eof)) {
        if (!check(TokenKind::Ident)) {
            diags_.error("E0120", "expected generic type parameter name", peek().span);
            break;
        }
        Token name = advance();
        Span bound{};
        Span end = name.span;
        if (match(TokenKind::Colon)) {
            if (!check(TokenKind::Ident)) {
                diags_.error("E0121", "expected trait bound name after ':'", peek().span);
            } else {
                Token b = advance();
                bound = b.span;
                end = b.span;
            }
        }
        gs.push_back({name.span, bound, join(name.span, end)});
        if (!match(TokenKind::Comma)) break;
    }
    expect(TokenKind::Gt, "'>'");
    return {ast_->push_gen_params(gs), static_cast<uint32_t>(gs.size())};
}

// Conservative lookahead so `a < b` stays a comparison while `foo<i32>(x)` / `Box<i32> { ... }` parse as generics.
bool Parser::looks_like_generic_args() const {
    if (!check(TokenKind::Lt)) return false;
    int depth = 0;
    size_t i = pos_;
    while (i < tokens_.size()) {
        TokenKind k = tokens_[i].kind;
        if (k == TokenKind::Lt) ++depth;
        else if (k == TokenKind::Gt) {
            --depth;
            if (depth == 0) {
                TokenKind after = (i + 1 < tokens_.size()) ? tokens_[i + 1].kind : TokenKind::Eof;
                return after == TokenKind::LParen || after == TokenKind::LBrace;
            }
        } else if (k == TokenKind::Ident || k == TokenKind::Comma ||
                   k == TokenKind::Question || k == TokenKind::LParen || k == TokenKind::RParen) {
            // valid inside type arg list
        } else {
            return false;
        }
        ++i;
    }
    return false;
}

std::vector<TypeRefId> Parser::parse_generic_args() {
    std::vector<TypeRefId> args;
    expect(TokenKind::Lt, "'<'");
    while (!check(TokenKind::Gt) && !check(TokenKind::Eof)) {
        TypeRefId t = parse_type_ref();
        if (t == kInvalidId) break;
        args.push_back(t);
        if (!match(TokenKind::Comma)) break;
    }
    expect(TokenKind::Gt, "'>'");
    return args;
}

TypeRefId Parser::parse_type_ref() {
    TypeRefId base = kInvalidId;
    if (check(TokenKind::LBracket)) {
        Token l = advance();
        TypeRefId elem = parse_type_ref();
        if (elem == kInvalidId) return kInvalidId;
        if (!expect(TokenKind::Semicolon, "';'")) return kInvalidId;
        Token len_tok = peek();
        if (len_tok.kind != TokenKind::IntLit) {
            diags_.error("E0101", "expected integer literal array length", len_tok.span);
            return kInvalidId;
        }
        advance();
        uint64_t len = 0;
        for (char c : src_.slice(len_tok.span)) {
            if (c == '_') continue;
            if (c < '0' || c > '9') {
                diags_.error("E0101", "array length must be a decimal integer literal", len_tok.span);
                return kInvalidId;
            }
            len = len * 10 + static_cast<uint64_t>(c - '0');
            if (len > 1000000) {
                diags_.error("E0101", "array length is too large", len_tok.span);
                return kInvalidId;
            }
        }
        Token r = peek();
        expect(TokenKind::RBracket, "']'");
        TypeRef tr;
        tr.kind = TypeRefKind::Array;
        tr.name = len_tok.span;
        tr.span = join(l.span, r.span);
        tr.args_start = ast_->push_type_ids({elem});
        tr.args_len = 1;
        tr.array_len = static_cast<uint32_t>(len);
        base = ast_->add_type(tr);
    } else if (check(TokenKind::KwFn)) {
        Token f = advance();
        if (!expect(TokenKind::LParen, "'('")) return kInvalidId;
        std::vector<TypeRefId> args;
        while (!check(TokenKind::RParen) && !check(TokenKind::Eof)) {
            // Optional parameter label: `fn(x: i32)` and `fn(i32)` are both accepted.
            if (check(TokenKind::Ident) && peek(1).kind == TokenKind::Colon) {
                advance();
                advance();
            }
            TypeRefId pt = parse_type_ref();
            if (pt == kInvalidId) break;
            args.push_back(pt);
            if (!match(TokenKind::Comma)) break;
        }
        expect(TokenKind::RParen, "')'");
        TypeRefId ret = kInvalidId;
        if (match(TokenKind::Arrow)) {
            ret = parse_type_ref();
        } else {
            ret = ast_->add_type({TypeRefKind::Unit, f.span, f.span, 0, 0});
        }
        if (ret != kInvalidId) args.push_back(ret);
        TypeRef tr;
        tr.kind = TypeRefKind::Function;
        tr.span = join(f.span, peek().span);
        tr.args_start = ast_->push_type_ids(args);
        tr.args_len = static_cast<uint32_t>(args.size());
        base = ast_->add_type(tr);
    } else if (check(TokenKind::LParen)) {
        Token l = advance();
        if (check(TokenKind::RParen)) {
            Token r = advance();
            base = ast_->add_type({TypeRefKind::Unit, join(l.span, r.span), join(l.span, r.span), 0, 0});
        } else {
            diags_.error("E0101", "tuple types are not yet supported", l.span);
            return kInvalidId;
        }
    } else if (check(TokenKind::Ident)) {
        Token t = advance();
        if (check(TokenKind::Lt)) {
            auto args = parse_generic_args();
            Span end = peek().span;
            TypeRef tr;
            tr.kind = TypeRefKind::Generic;
            tr.name = t.span;
            tr.span = join(t.span, end);
            tr.args_start = ast_->push_type_ids(args);
            tr.args_len = static_cast<uint32_t>(args.size());
            base = ast_->add_type(tr);
        } else {
            base = ast_->add_type({TypeRefKind::Named, t.span, t.span, 0, 0});
        }
    } else {
        diags_.error("E0102", std::string("expected type name, found '") + token_kind_name(peek().kind) + "'", peek().span);
        return kInvalidId;
    }

    while (check(TokenKind::Question)) {
        Token q = advance();
        Span bspan = ast_->types[base].span;
        uint32_t start = ast_->push_type_ids({base});
        TypeRef opt;
        opt.kind = TypeRefKind::Option;
        opt.name = bspan;
        opt.span = join(bspan, q.span);
        opt.args_start = start;
        opt.args_len = 1;
        base = ast_->add_type(opt);
    }
    return base;
}

AstArena Parser::parse() {
    NodeId root = parse_program();
    owned_.root = root;
    return std::move(owned_);
}

NodeId Parser::parse_program() {
    std::vector<NodeId> items;
    while (!check(TokenKind::Eof)) {
        consume_stmt_sep();
        if (check(TokenKind::Eof)) break;
        size_t before = pos_;
        NodeId item = parse_top_decl();
        if (item != kInvalidId) {
            items.push_back(item);
        } else {
            synchronize_top();
            // Guarantee forward progress: synchronize_top stops at declaration
            // keywords, which would otherwise loop forever on an unparsed token.
            if (pos_ == before && !check(TokenKind::Eof)) advance();
        }
    }
    Node prog;
    prog.kind = NodeKind::Program;
    prog.list_start = ast_->push_node_ids(items);
    prog.list_len = static_cast<uint32_t>(items.size());
    prog.span = {0, static_cast<uint32_t>(src_.text.size())};
    ast_->root = ast_->add_node(prog);
    return ast_->root;
}

NodeId Parser::parse_top_decl() {
    uint8_t contracts = CONTRACT_NONE;
    Span c_name_span;
    bool has_c_name = false;
    Span start = peek().span;
    while (match(TokenKind::At)) {
        if (!check(TokenKind::Ident)) {
            diags_.error("E0131", "expected attribute name after '@'", peek().span);
            break;
        }
        Token attr = advance();
        std::string_view av = src_.slice(attr.span);
        if (av == "c_include") {
            bool paren = match(TokenKind::LParen);
            if (!check(TokenKind::StringLit)) {
                diags_.error("E0133", "expected string literal after '@c_include'", peek().span);
                return kInvalidId;
            }
            Token lit = advance();
            if (paren) expect(TokenKind::RParen, "')'");
            consume_stmt_sep();
            Node n;
            n.kind = NodeKind::CIncludeDecl;
            n.name = lit.span;
            n.span = join(start, lit.span);
            return ast_->add_node(n);
        }
        if (av == "c_name") {
            if (has_c_name) {
                diags_.error("E0134", "duplicate '@c_name' attribute", attr.span);
            }
            bool paren = match(TokenKind::LParen);
            if (!check(TokenKind::StringLit)) {
                diags_.error("E0134", "expected string literal after '@c_name'", peek().span);
                has_c_name = false;
                continue;
            }
            Token lit = advance();
            if (paren) expect(TokenKind::RParen, "')'");
            c_name_span = lit.span;
            has_c_name = true;
            continue;
        }
        if (av == "pure") contracts |= CONTRACT_PURE;
        else if (av == "noalloc") contracts |= CONTRACT_NOALLOC;
        else if (av == "noio") contracts |= CONTRACT_NOIO;
        else diags_.error("E0132", "unknown attribute '@" + std::string(av) + "'", attr.span);
    }

    Visibility vis = Visibility::Private;
    bool is_comptime = false;
    bool is_unsafe = false;
    bool is_async = false;
    if (match(TokenKind::KwPub)) {
        vis = Visibility::Public;
        // `pub(pkg)` restricts the export to modules of the same package.
        if (match(TokenKind::LParen)) {
            if (check(TokenKind::Ident)) {
                Span name = peek().span;
                std::string what = std::string(src_.slice(name));
                advance();
                if (what == "pkg") {
                    vis = Visibility::Package;
                } else {
                    diags_.error("E0122", "unknown visibility '" + what +
                                              "' (only 'pub(pkg)' is supported)", name);
                }
            } else {
                diags_.error("E0100", "expected 'pkg' in 'pub(pkg)'", peek().span);
            }
            expect(TokenKind::RParen, "')'");
        }
    }
    if (match(TokenKind::KwComptime)) is_comptime = true;
    if (match(TokenKind::KwUnsafe)) is_unsafe = true;
    if (match(TokenKind::KwAsync)) is_async = true;

    if (check(TokenKind::KwUse)) {
        if (vis != Visibility::Private || is_comptime || is_unsafe || is_async ||
            contracts != CONTRACT_NONE || has_c_name) {
            diags_.error("E0122", "'use' cannot take modifiers or attributes", peek().span);
            return kInvalidId;
        }
        return parse_use_decl(start);
    }
    if (has_c_name && !check(TokenKind::KwStruct)) {
        diags_.error("E0135", "'@c_name' can only be applied to a struct declaration", start);
    }
    if (check(TokenKind::KwExtern)) {
        if (is_comptime || is_unsafe || is_async) {
            diags_.error("E0122", "extern functions cannot be 'comptime', 'unsafe', or 'async'",
                         peek().span);
            return kInvalidId;
        }
        return parse_extern_fn(vis, is_comptime, is_unsafe, contracts, start);
    }
    if (check(TokenKind::KwFn))
        return parse_fn_decl(vis, is_comptime, is_unsafe, is_async, contracts, false, start);
    if (is_comptime || is_unsafe || is_async || contracts != CONTRACT_NONE) {
        diags_.error("E0122", "expected 'fn' after modifier/attribute", peek().span);
        return kInvalidId;
    }
    if (check(TokenKind::KwStruct)) {
        NodeId sid = parse_struct_decl(vis, start);
        if (sid != kInvalidId && has_c_name) ast_->nodes[sid].c_name = c_name_span;
        return sid;
    }
    if (check(TokenKind::KwEnum)) return parse_enum_decl(vis, start);
    if (check(TokenKind::KwConst)) return parse_const_decl(vis, start);
    if (check(TokenKind::KwTrait)) return parse_trait_decl(vis, start);
    if (check(TokenKind::KwImpl)) return parse_impl_block(start);

    diags_.error("E0103",
                 std::string("expected top-level declaration ('fn', 'struct', 'enum', 'const', 'trait', 'impl', 'use', 'extern'), found '") +
                     token_kind_name(peek().kind) + "'",
                 peek().span);
    return kInvalidId;
}

NodeId Parser::parse_use_decl(Span start_span) {
    advance(); // use
    if (!check(TokenKind::Ident)) {
        diags_.error("E0140", "expected module path after 'use'", peek().span);
        return kInvalidId;
    }
    Token seg = advance();
    uint32_t path_start = seg.span.start;
    uint32_t path_end = seg.span.end;
    std::vector<Span> names;
    while (match(TokenKind::Dot)) {
        if (check(TokenKind::LBrace)) {
            advance();
            while (!check(TokenKind::RBrace) && !check(TokenKind::Eof)) {
                if (!check(TokenKind::Ident)) {
                    diags_.error("E0141", "expected imported name in 'use' list", peek().span);
                    break;
                }
                Token nm = advance();
                names.push_back(nm.span);
                if (!match(TokenKind::Comma)) break;
            }
            expect(TokenKind::RBrace, "'}'");
            break;
        }
        if (!check(TokenKind::Ident)) {
            diags_.error("E0141", "expected identifier after '.' in module path", peek().span);
            return kInvalidId;
        }
        Token nxt = advance();
        path_end = nxt.span.end;
    }
    consume_stmt_sep();
    Node n;
    n.kind = NodeKind::UseDecl;
    n.name = Span{path_start, path_end};
    n.span = join(start_span, Span{path_start, path_end});
    n.list_start = ast_->push_use_names(names);
    n.list_len = static_cast<uint32_t>(names.size());
    return ast_->add_node(n);
}

NodeId Parser::parse_extern_fn(Visibility vis, bool is_comptime, bool is_unsafe, uint8_t contracts,
                                Span start_span) {
    advance(); // extern
    if (!check(TokenKind::StringLit)) {
        diags_.error("E0142", "expected ABI string after 'extern' (only \"C\" is supported)", peek().span);
        return kInvalidId;
    }
    Token abi = advance();
    std::string_view abi_text = src_.slice(abi.span);
    if (abi_text.size() >= 2 && abi_text.front() == '"' && abi_text.back() == '"') {
        abi_text = abi_text.substr(1, abi_text.size() - 2);
    }
    if (abi_text != "C") {
        diags_.error("E0143", "unsupported extern ABI '" + std::string(abi_text) +
                                  "' (only \"C\" is supported)", abi.span);
        return kInvalidId;
    }
    if (!check(TokenKind::KwFn)) {
        diags_.error("E0142", "expected 'fn' after extern \"C\"", peek().span);
        return kInvalidId;
    }
    NodeId id = parse_fn_decl(vis, is_comptime, is_unsafe, false, contracts, true, start_span);
    if (id == kInvalidId) return kInvalidId;
    const auto& n = ast_->nodes[id];
    if (n.b != kInvalidId) {
        diags_.error("E0144", "extern \"C\" function '" + std::string(src_.slice(n.name)) +
                                  "' cannot have a body", n.name);
        return kInvalidId;
    }
    ast_->nodes[id].is_extern = true;
    return id;
}

NodeId Parser::parse_fn_decl(Visibility vis, bool is_comptime, bool is_unsafe, bool is_async,
                              uint8_t contracts, bool allow_no_body, Span start_span) {
    advance(); // fn
    if (!check(TokenKind::Ident)) {
        diags_.error("E0104", "expected function name", peek().span);
        return kInvalidId;
    }
    Token name_tok = advance();
    auto [gen_start, gen_len] = parse_generic_params();
    if (!expect(TokenKind::LParen, "'('")) return kInvalidId;

    std::vector<Param> params;
    while (!check(TokenKind::RParen) && !check(TokenKind::Eof)) {
        Span pstart = peek().span;
        ParamMode mode = ParamMode::Default;
        if (match(TokenKind::KwRead)) mode = ParamMode::Read;
        else if (match(TokenKind::KwInout)) mode = ParamMode::Inout;
        else if (match(TokenKind::KwMove)) mode = ParamMode::Move;

        if (check(TokenKind::KwSelf)) {
            Token self_tok = advance();
            params.push_back({mode, self_tok.span, kInvalidId, true, join(pstart, self_tok.span)});
            if (!match(TokenKind::Comma)) break;
            continue;
        }
        if (!check(TokenKind::Ident)) {
            diags_.error("E0105", "expected parameter name", peek().span);
            break;
        }
        Token pname = advance();
        if (!expect(TokenKind::Colon, "':'")) break;
        TypeRefId ptype = parse_type_ref();
        Span pend = (ptype != kInvalidId) ? ast_->types[ptype].span : pname.span;
        params.push_back({mode, pname.span, ptype, false, join(pstart, pend)});
        if (!match(TokenKind::Comma)) break;
    }
    expect(TokenKind::RParen, "')'");

    TypeRefId ret_type = kInvalidId;
    if (match(TokenKind::Arrow)) {
        ret_type = parse_type_ref();
    } else {
        ret_type = ast_->add_type({TypeRefKind::Unit, name_tok.span, name_tok.span, 0, 0});
    }

    NodeId body = kInvalidId;
    Span end_span = peek().span;
    if (allow_no_body && !check(TokenKind::LBrace)) {
        consume_stmt_sep();
        end_span = (ret_type != kInvalidId) ? ast_->types[ret_type].span : name_tok.span;
    } else {
        body = parse_block();
        end_span = (body != kInvalidId) ? ast_->nodes[body].span : peek().span;
    }

    Node n;
    n.kind = NodeKind::FnDecl;
    n.visibility = vis;
    n.is_comptime = is_comptime;
    n.is_unsafe = is_unsafe;
    n.is_async = is_async;
    n.contracts = contracts;
    n.name = name_tok.span;
    n.type_ref = ret_type;
    n.b = body;
    n.aux_start = ast_->push_params(params);
    n.aux_len = static_cast<uint32_t>(params.size());
    n.gen_start = gen_start;
    n.gen_len = gen_len;
    n.span = join(start_span, end_span);
    return ast_->add_node(n);
}

NodeId Parser::parse_struct_decl(Visibility vis, Span start_span) {
    advance(); // struct
    if (!check(TokenKind::Ident)) {
        diags_.error("E0106", "expected struct name", peek().span);
        return kInvalidId;
    }
    Token name_tok = advance();
    auto [gen_start, gen_len] = parse_generic_params();
    if (!expect(TokenKind::LBrace, "'{'")) return kInvalidId;

    std::vector<FieldDecl> fields;
    while (!check(TokenKind::RBrace) && !check(TokenKind::Eof)) {
        consume_stmt_sep();
        if (check(TokenKind::RBrace)) break;
        Span fstart = peek().span;
        bool fpub = match(TokenKind::KwPub);
        if (!check(TokenKind::Ident)) {
            diags_.error("E0107", "expected field name", peek().span);
            advance();
            continue;
        }
        Token fname = advance();
        if (!expect(TokenKind::Colon, "':'")) continue;
        TypeRefId ftype = parse_type_ref();
        Span fend = (ftype != kInvalidId) ? ast_->types[ftype].span : fname.span;
        fields.push_back({fpub, fname.span, ftype, join(fstart, fend)});
        match(TokenKind::Comma);
        consume_stmt_sep();
    }
    Token rbrace = peek();
    expect(TokenKind::RBrace, "'}'");

    Node n;
    n.kind = NodeKind::StructDecl;
    n.visibility = vis;
    n.name = name_tok.span;
    n.aux_start = ast_->push_fields(fields);
    n.aux_len = static_cast<uint32_t>(fields.size());
    n.gen_start = gen_start;
    n.gen_len = gen_len;
    n.span = join(start_span, rbrace.span);
    return ast_->add_node(n);
}

NodeId Parser::parse_enum_decl(Visibility vis, Span start_span) {
    advance(); // enum
    if (!check(TokenKind::Ident)) {
        diags_.error("E0108", "expected enum name", peek().span);
        return kInvalidId;
    }
    Token name_tok = advance();
    if (!expect(TokenKind::LBrace, "'{'")) return kInvalidId;

    std::vector<EnumVariant> variants;
    while (!check(TokenKind::RBrace) && !check(TokenKind::Eof)) {
        consume_stmt_sep();
        if (check(TokenKind::RBrace)) break;
        if (!check(TokenKind::Ident)) {
            diags_.error("E0109", "expected variant name", peek().span);
            advance();
            continue;
        }
        Token vname = advance();
        TypeRefId payload = kInvalidId;
        Span vend = vname.span;
        if (match(TokenKind::LParen)) {
            payload = parse_type_ref();
            vend = peek().span;
            expect(TokenKind::RParen, "')'");
        }
        variants.push_back({vname.span, payload, join(vname.span, vend)});
        match(TokenKind::Comma);
        consume_stmt_sep();
    }
    Token rbrace = peek();
    expect(TokenKind::RBrace, "'}'");

    Node n;
    n.kind = NodeKind::EnumDecl;
    n.visibility = vis;
    n.name = name_tok.span;
    n.aux_start = ast_->push_variants(variants);
    n.aux_len = static_cast<uint32_t>(variants.size());
    n.span = join(start_span, rbrace.span);
    return ast_->add_node(n);
}

NodeId Parser::parse_trait_decl(Visibility vis, Span start_span) {
    advance(); // trait
    if (!check(TokenKind::Ident)) {
        diags_.error("E0123", "expected trait name", peek().span);
        return kInvalidId;
    }
    Token name_tok = advance();
    if (!expect(TokenKind::LBrace, "'{'")) return kInvalidId;

    std::vector<NodeId> methods;
    while (!check(TokenKind::RBrace) && !check(TokenKind::Eof)) {
        consume_stmt_sep();
        if (check(TokenKind::RBrace)) break;
        Span mstart = peek().span;
        bool mpub = match(TokenKind::KwPub);
        if (!check(TokenKind::KwFn)) {
            diags_.error("E0124", "expected 'fn' method signature in trait", peek().span);
            advance();
            continue;
        }
        NodeId m = parse_fn_decl(mpub ? Visibility::Public : Visibility::Private, false, false, false, CONTRACT_NONE, true, mstart);
        if (m != kInvalidId) methods.push_back(m);
        consume_stmt_sep();
    }
    Token rbrace = peek();
    expect(TokenKind::RBrace, "'}'");

    Node n;
    n.kind = NodeKind::TraitDecl;
    n.visibility = vis;
    n.name = name_tok.span;
    n.list_start = ast_->push_node_ids(methods);
    n.list_len = static_cast<uint32_t>(methods.size());
    n.span = join(start_span, rbrace.span);
    return ast_->add_node(n);
}

NodeId Parser::parse_impl_block(Span start_span) {
    advance(); // impl
    if (!check(TokenKind::Ident)) {
        diags_.error("E0125", "expected trait name after 'impl'", peek().span);
        return kInvalidId;
    }
    Token trait_tok = advance();
    if (!check(TokenKind::KwFor)) {
        diags_.error("E0126", "expected 'for' in impl block ('impl Trait for Type')", peek().span);
        return kInvalidId;
    }
    advance(); // contextual keyword `for`
    if (!check(TokenKind::Ident)) {
        diags_.error("E0127", "expected target type name after 'for'", peek().span);
        return kInvalidId;
    }
    Token target_tok = advance();
    if (!expect(TokenKind::LBrace, "'{'")) return kInvalidId;

    std::vector<NodeId> methods;
    while (!check(TokenKind::RBrace) && !check(TokenKind::Eof)) {
        consume_stmt_sep();
        if (check(TokenKind::RBrace)) break;
        Span mstart = peek().span;
        bool mpub = match(TokenKind::KwPub);
        if (!check(TokenKind::KwFn)) {
            diags_.error("E0128", "expected 'fn' method definition in impl block", peek().span);
            advance();
            continue;
        }
        NodeId m = parse_fn_decl(mpub ? Visibility::Public : Visibility::Private, false, false, false, CONTRACT_NONE, false, mstart);
        if (m != kInvalidId) methods.push_back(m);
        consume_stmt_sep();
    }
    Token rbrace = peek();
    expect(TokenKind::RBrace, "'}'");

    Node n;
    n.kind = NodeKind::ImplBlock;
    n.extra_name = trait_tok.span;
    n.name = target_tok.span;
    n.list_start = ast_->push_node_ids(methods);
    n.list_len = static_cast<uint32_t>(methods.size());
    n.span = join(start_span, rbrace.span);
    return ast_->add_node(n);
}

NodeId Parser::parse_const_decl(Visibility vis, Span start_span) {
    advance(); // const
    if (!check(TokenKind::Ident)) {
        diags_.error("E0110", "expected const name", peek().span);
        return kInvalidId;
    }
    Token name_tok = advance();
    TypeRefId tid = kInvalidId;
    if (match(TokenKind::Colon)) {
        tid = parse_type_ref();
    }
    if (!expect(TokenKind::Eq, "'='")) return kInvalidId;
    NodeId val = parse_expr();
    consume_stmt_sep();
    Span end_span = (val != kInvalidId) ? ast_->nodes[val].span : name_tok.span;

    Node n;
    n.kind = NodeKind::ConstDecl;
    n.visibility = vis;
    n.name = name_tok.span;
    n.type_ref = tid;
    n.a = val;
    n.span = join(start_span, end_span);
    return ast_->add_node(n);
}

NodeId Parser::parse_block() {
    if (nesting_ >= kMaxNesting) {
        if (!nesting_reported_) {
            nesting_reported_ = true;
            diags_.error("E0150", "nesting too deep (limit 512)", peek().span);
        }
        advance();
        return kInvalidId;
    }
    NestGuard nest_guard(nesting_);
    Span start = peek().span;
    if (!expect(TokenKind::LBrace, "'{'")) return kInvalidId;

    std::vector<NodeId> stmts;
    while (!check(TokenKind::RBrace) && !check(TokenKind::Eof)) {
        consume_stmt_sep();
        if (check(TokenKind::RBrace) || check(TokenKind::Eof)) break;
        size_t before = pos_;
        NodeId s = parse_stmt();
        if (s != kInvalidId) {
            stmts.push_back(s);
        } else {
            synchronize_stmt();
            // synchronize_stmt returns at newline_before without consuming, so
            // force progress to avoid looping on an unparsable token forever.
            if (pos_ == before && !check(TokenKind::RBrace) && !check(TokenKind::Eof)) advance();
        }
        consume_stmt_sep();
    }
    Span end = peek().span;
    expect(TokenKind::RBrace, "'}'");

    Node b;
    b.kind = NodeKind::Block;
    b.list_start = ast_->push_node_ids(stmts);
    b.list_len = static_cast<uint32_t>(stmts.size());
    b.span = join(start, end);
    return ast_->add_node(b);
}

NodeId Parser::parse_stmt() {
    if (check(TokenKind::KwLet)) return parse_let_or_var(false);
    if (check(TokenKind::KwFor)) return parse_for();
    if (check(TokenKind::KwVar)) return parse_let_or_var(true);
    if (check(TokenKind::KwReturn)) return parse_return();
    if (check(TokenKind::KwIf)) return parse_if();
    if (check(TokenKind::KwWhile)) return parse_while();
    if (check(TokenKind::KwLoop)) return parse_loop();
    if (check(TokenKind::KwBreak)) {
        Token t = advance();
        Node n; n.kind = NodeKind::BreakStmt; n.span = t.span;
        return ast_->add_node(n);
    }
    if (check(TokenKind::KwContinue)) {
        Token t = advance();
        Node n; n.kind = NodeKind::ContinueStmt; n.span = t.span;
        return ast_->add_node(n);
    }
    if (check(TokenKind::KwRegion)) return parse_region();
    if (check(TokenKind::KwScope)) return parse_scope();
    if (check(TokenKind::KwUnsafe)) return parse_unsafe();
    if (check(TokenKind::LBrace)) return parse_block();

    NodeId expr = parse_expr();
    if (expr == kInvalidId) return kInvalidId;
    Node n;
    n.kind = NodeKind::ExprStmt;
    n.a = expr;
    n.span = ast_->nodes[expr].span;
    return ast_->add_node(n);
}

NodeId Parser::parse_let_or_var(bool is_var) {
    Token kw = advance();
    if (!check(TokenKind::Ident)) {
        diags_.error("E0111", "expected variable name", peek().span);
        return kInvalidId;
    }
    Token name_tok = advance();
    TypeRefId tid = kInvalidId;
    if (match(TokenKind::Colon)) {
        tid = parse_type_ref();
    }
    if (!expect(TokenKind::Eq, "'='")) return kInvalidId;
    NodeId init = parse_expr();
    Span end = (init != kInvalidId) ? ast_->nodes[init].span : name_tok.span;

    Node n;
    n.kind = is_var ? NodeKind::VarStmt : NodeKind::LetStmt;
    n.name = name_tok.span;
    n.type_ref = tid;
    n.a = init;
    n.span = join(kw.span, end);
    return ast_->add_node(n);
}

NodeId Parser::parse_return() {
    Token kw = advance();
    NodeId val = kInvalidId;
    if (!check(TokenKind::RBrace) && !check(TokenKind::Semicolon) &&
        !check(TokenKind::Eof) && !peek().newline_before) {
        val = parse_expr();
    }
    Span end = (val != kInvalidId) ? ast_->nodes[val].span : kw.span;
    Node n;
    n.kind = NodeKind::ReturnStmt;
    n.a = val;
    n.span = join(kw.span, end);
    return ast_->add_node(n);
}

NodeId Parser::parse_if() {
    Token kw = advance();
    NodeId cond = parse_expr();
    NodeId then_b = parse_block();
    NodeId else_b = kInvalidId;
    if (match(TokenKind::KwElse)) {
        if (check(TokenKind::KwIf)) else_b = parse_if();
        else else_b = parse_block();
    }
    Span end = kw.span;
    if (else_b != kInvalidId) end = ast_->nodes[else_b].span;
    else if (then_b != kInvalidId) end = ast_->nodes[then_b].span;

    Node n;
    n.kind = NodeKind::IfStmt;
    n.a = cond;
    n.b = then_b;
    n.c = else_b;
    n.span = join(kw.span, end);
    return ast_->add_node(n);
}

NodeId Parser::parse_while() {
    Token kw = advance();
    NodeId cond = parse_expr();
    NodeId body = parse_block();
    Span end = (body != kInvalidId) ? ast_->nodes[body].span : kw.span;

    Node n;
    n.kind = NodeKind::WhileStmt;
    n.a = cond;
    n.b = body;
    n.span = join(kw.span, end);
    return ast_->add_node(n);
}

// DESIGN: `for` is desugared entirely in the parser into existing nodes, so the
// resolver, ownership pass, MIR and both backends need no `for`-specific code.
//
//   for x in v { BODY }
//   =>
//   {
//       let $for_v_N = v              // Vec is a Copy heap handle: a safe alias
//       var $for_i_N: i64 = 0
//       while $for_i_N < $for_v_N.len() {
//           let x = $for_v_N[$for_i_N]
//           $for_i_N = $for_i_N + 1   // before BODY so `continue` still advances
//           BODY
//       }
//   }
//
// Hidden names come from SourceFile::add_synthetic, which appends parser-only
// text after the real source; `$` is not a valid Rime identifier character, so
// user code cannot collide with them, and N makes nested loops distinct.
// `break`/`continue` inside BODY bind to the generated `while` structurally.
//
// The exclusive range form reuses the same machinery:
//
//   for i in lo..hi { BODY }        // Rust-like: hi is not yielded
//   =>
//   {
//       let $rng_lo_N: i64 = lo    // bounds evaluated once, before the loop
//       let $rng_hi_N: i64 = hi
//       var $rng_i_N: i64 = $rng_lo_N
//       while $rng_i_N < $rng_hi_N {
//           let i = $rng_i_N
//           $rng_i_N = $rng_i_N + 1 // before BODY so `continue` still advances
//           BODY
//       }
//   }
//
// `for i in lo..=hi` is the same with `<=` in the loop condition and the same
// increment, so `hi` is yielded exactly once.
//
// The counter is hidden and `i` is a per-iteration `let`, not a mutable `var`:
// incrementing a user-visible `i` before BODY would make the body observe the
// next value. `..` is not a lexer token; only a `for` header makes the postfix
// `.` stop before a second `.`, so the expression grammar is unchanged.
//
// Scope: Vec<T> or an i64 range. Map/Args fail type checking later (Vec
// indexing reports "only Vec<T>"), and this round copies the element.
NodeId Parser::parse_for() {
    Token kw = advance(); // for
    if (!check(TokenKind::Ident)) {
        diags_.error("E0111", "expected loop variable name", peek().span);
        return kInvalidId;
    }
    Token var_tok = advance();
    if (!expect(TokenKind::KwIn, "'in'")) return kInvalidId;

    // `..` is only meaningful in a for header, so detect it locally instead of
    // adding a range operator to the expression grammar.
    if (check(TokenKind::Dot) && peek(1).kind == TokenKind::Dot) {
        diags_.error("E0111", "expected range start expression before '..'", peek().span);
        advance();
        advance();
        return kInvalidId;
    }
    range_header_ = true;
    NodeId first = parse_expr();
    range_header_ = false;
    if (first == kInvalidId) return kInvalidId;

    if (check(TokenKind::Dot) && peek(1).kind == TokenKind::Dot) {
        advance(); // .
        advance(); // .
        // `..=` makes the end bound inclusive; the lexer has no `..=` token, so
        // consume a following `=` here, only in a for header.
        const bool inclusive = check(TokenKind::Eq);
        if (inclusive) advance();
        if (check(TokenKind::LBrace) || check(TokenKind::Eof)) {
            diags_.error("E0111", "expected range end expression after '..'", peek().span);
            return kInvalidId;
        }
        NodeId hi = parse_expr();
        if (hi == kInvalidId) return kInvalidId;
        if (check(TokenKind::Dot) && peek(1).kind == TokenKind::Dot) {
            diags_.error("E0111", "chained ranges are not supported", peek().span);
            return kInvalidId;
        }
        NodeId body = parse_block();
        if (body == kInvalidId) return kInvalidId;
        return desugar_for_range(kw, var_tok, first, hi, body, inclusive);
    }

    NodeId iterable = first;
    NodeId body = parse_block();
    if (body == kInvalidId) return kInvalidId;

    const std::string suffix = std::to_string(synth_counter_++);
    const Span vec_name = src_.add_synthetic("$for_v_" + suffix);
    const Span idx_name = src_.add_synthetic("$for_i_" + suffix);
    const Span zero_span = src_.add_synthetic("0");
    const Span one_span = src_.add_synthetic("1");
    const Span i64_span = src_.add_synthetic("i64");
    const Span len_span = src_.add_synthetic("len");

    auto ident = [&](Span name) {
        Node n;
        n.kind = NodeKind::Ident;
        n.name = name;
        n.span = kw.span;
        return ast_->add_node(n);
    };
    auto int_lit = [&](Span span) {
        Node n;
        n.kind = NodeKind::IntLit;
        n.span = span;
        return ast_->add_node(n);
    };
    auto binary = [&](BinOp op, NodeId lhs, NodeId rhs) {
        Node n;
        n.kind = NodeKind::Binary;
        n.bin_op = op;
        n.a = lhs;
        n.b = rhs;
        n.span = kw.span;
        return ast_->add_node(n);
    };

    TypeRef i64_ref;
    i64_ref.kind = TypeRefKind::Named;
    i64_ref.name = i64_span;
    i64_ref.span = i64_span;
    const TypeRefId i64_tid = ast_->add_type(i64_ref);

    const Span end_span = ast_->nodes[body].span;

    Node alias;
    alias.kind = NodeKind::LetStmt;
    alias.name = vec_name;
    alias.a = iterable;
    alias.span = join(kw.span, ast_->nodes[iterable].span);
    const NodeId alias_id = ast_->add_node(alias);

    Node init;
    init.kind = NodeKind::VarStmt;
    init.name = idx_name;
    init.type_ref = i64_tid;
    init.a = int_lit(zero_span);
    init.span = var_tok.span;
    const NodeId init_id = ast_->add_node(init);

    Node len_field;
    len_field.kind = NodeKind::FieldAccess;
    len_field.a = ident(vec_name);
    len_field.name = len_span;
    len_field.span = kw.span;
    const NodeId len_field_id = ast_->add_node(len_field);

    Node len_call;
    len_call.kind = NodeKind::Call;
    len_call.a = len_field_id;
    len_call.span = kw.span;
    const NodeId len_call_id = ast_->add_node(len_call);

    const NodeId cond = binary(BinOp::Lt, ident(idx_name), len_call_id);

    Node ix;
    ix.kind = NodeKind::Index;
    ix.a = ident(vec_name);
    ix.b = ident(idx_name);
    ix.span = var_tok.span;
    const NodeId ix_id = ast_->add_node(ix);

    Node elem;
    elem.kind = NodeKind::LetStmt;
    elem.name = var_tok.span;
    elem.a = ix_id;
    elem.span = var_tok.span;
    const NodeId elem_id = ast_->add_node(elem);

    const NodeId inc_rhs = binary(BinOp::Add, ident(idx_name), int_lit(one_span));
    const NodeId inc = binary(BinOp::Assign, ident(idx_name), inc_rhs);
    Node inc_stmt;
    inc_stmt.kind = NodeKind::ExprStmt;
    inc_stmt.a = inc;
    inc_stmt.span = var_tok.span;
    const NodeId inc_stmt_id = ast_->add_node(inc_stmt);

    const std::vector<NodeId> while_stmts{elem_id, inc_stmt_id, body};
    Node wbody;
    wbody.kind = NodeKind::Block;
    wbody.list_start = ast_->push_node_ids(while_stmts);
    wbody.list_len = static_cast<uint32_t>(while_stmts.size());
    wbody.span = join(var_tok.span, end_span);
    const NodeId wbody_id = ast_->add_node(wbody);

    Node wh;
    wh.kind = NodeKind::WhileStmt;
    wh.a = cond;
    wh.b = wbody_id;
    wh.span = join(kw.span, end_span);
    const NodeId wh_id = ast_->add_node(wh);

    const std::vector<NodeId> outer{alias_id, init_id, wh_id};
    Node block;
    block.kind = NodeKind::Block;
    block.list_start = ast_->push_node_ids(outer);
    block.list_len = static_cast<uint32_t>(outer.size());
    block.span = join(kw.span, end_span);
    return ast_->add_node(block);
}

// Range form `for i in lo..hi`: see the design comment in parse_for.
NodeId Parser::desugar_for_range(Token kw, Token var_tok, NodeId lo, NodeId hi, NodeId body,
                                bool inclusive) {
    const std::string suffix = std::to_string(synth_counter_++);
    const Span lo_name = src_.add_synthetic("$rng_lo_" + suffix);
    const Span hi_name = src_.add_synthetic("$rng_hi_" + suffix);
    const Span idx_name = src_.add_synthetic("$rng_i_" + suffix);
    const Span one_span = src_.add_synthetic("1");
    const Span i64_span = src_.add_synthetic("i64");

    auto ident = [&](Span name) {
        Node n;
        n.kind = NodeKind::Ident;
        n.name = name;
        n.span = kw.span;
        return ast_->add_node(n);
    };
    auto int_lit = [&](Span span) {
        Node n;
        n.kind = NodeKind::IntLit;
        n.span = span;
        return ast_->add_node(n);
    };
    auto binary = [&](BinOp op, NodeId lhs, NodeId rhs) {
        Node n;
        n.kind = NodeKind::Binary;
        n.bin_op = op;
        n.a = lhs;
        n.b = rhs;
        n.span = kw.span;
        return ast_->add_node(n);
    };

    TypeRef i64_ref;
    i64_ref.kind = TypeRefKind::Named;
    i64_ref.name = i64_span;
    i64_ref.span = i64_span;
    const TypeRefId i64_tid = ast_->add_type(i64_ref);

    const Span end_span = ast_->nodes[body].span;

    Node lo_let;
    lo_let.kind = NodeKind::LetStmt;
    lo_let.name = lo_name;
    lo_let.type_ref = i64_tid;
    lo_let.a = lo;
    lo_let.span = join(kw.span, ast_->nodes[lo].span);
    const NodeId lo_let_id = ast_->add_node(lo_let);

    Node hi_let;
    hi_let.kind = NodeKind::LetStmt;
    hi_let.name = hi_name;
    hi_let.type_ref = i64_tid;
    hi_let.a = hi;
    hi_let.span = join(kw.span, ast_->nodes[hi].span);
    const NodeId hi_let_id = ast_->add_node(hi_let);

    Node init;
    init.kind = NodeKind::VarStmt;
    init.name = idx_name;
    init.type_ref = i64_tid;
    init.a = ident(lo_name);
    init.span = var_tok.span;
    const NodeId init_id = ast_->add_node(init);

    const NodeId cond =
        binary(inclusive ? BinOp::Le : BinOp::Lt, ident(idx_name), ident(hi_name));

    // `let i = $rng_i`: the loop variable is a per-iteration binding.
    Node elem;
    elem.kind = NodeKind::LetStmt;
    elem.name = var_tok.span;
    elem.a = ident(idx_name);
    elem.span = var_tok.span;
    const NodeId elem_id = ast_->add_node(elem);

    // Increment before BODY so `continue` still advances the counter.
    const NodeId inc_rhs = binary(BinOp::Add, ident(idx_name), int_lit(one_span));
    const NodeId inc = binary(BinOp::Assign, ident(idx_name), inc_rhs);
    Node inc_stmt;
    inc_stmt.kind = NodeKind::ExprStmt;
    inc_stmt.a = inc;
    inc_stmt.span = var_tok.span;
    const NodeId inc_stmt_id = ast_->add_node(inc_stmt);

    const std::vector<NodeId> while_stmts{elem_id, inc_stmt_id, body};
    Node wbody;
    wbody.kind = NodeKind::Block;
    wbody.list_start = ast_->push_node_ids(while_stmts);
    wbody.list_len = static_cast<uint32_t>(while_stmts.size());
    wbody.span = join(var_tok.span, end_span);
    const NodeId wbody_id = ast_->add_node(wbody);

    Node wh;
    wh.kind = NodeKind::WhileStmt;
    wh.a = cond;
    wh.b = wbody_id;
    wh.span = join(kw.span, end_span);
    const NodeId wh_id = ast_->add_node(wh);

    const std::vector<NodeId> outer{lo_let_id, hi_let_id, init_id, wh_id};
    Node block;
    block.kind = NodeKind::Block;
    block.list_start = ast_->push_node_ids(outer);
    block.list_len = static_cast<uint32_t>(outer.size());
    block.span = join(kw.span, end_span);
    return ast_->add_node(block);
}

NodeId Parser::parse_loop() {
    Token kw = advance();
    NodeId body = parse_block();
    Span end = (body != kInvalidId) ? ast_->nodes[body].span : kw.span;

    Node n;
    n.kind = NodeKind::LoopStmt;
    n.b = body;
    n.span = join(kw.span, end);
    return ast_->add_node(n);
}

PatternId Parser::parse_single_pattern() {
    const Token& t = peek();
    if (t.kind == TokenKind::Ident && src_.slice(t.span) == "_") {
        Token tok = advance();
        Pattern p;
        p.kind = PatternKind::Wildcard;
        p.span = tok.span;
        return ast_->add_pattern(p);
    }
    if (t.kind == TokenKind::Minus && peek(1).kind == TokenKind::IntLit) {
        Token m = advance();
        Token lit = advance();
        Pattern p;
        p.kind = PatternKind::IntLit;
        p.neg_int = true;
        p.span = join(m.span, lit.span);
        return ast_->add_pattern(p);
    }
    if (t.kind == TokenKind::IntLit) {
        Token lit = advance();
        Pattern p; p.kind = PatternKind::IntLit; p.span = lit.span;
        return ast_->add_pattern(p);
    }
    if (t.kind == TokenKind::CharLit) {
        Token lit = advance();
        Pattern p; p.kind = PatternKind::CharLit; p.span = lit.span;
        return ast_->add_pattern(p);
    }
    if (t.kind == TokenKind::StringLit) {
        Token lit = advance();
        Pattern p; p.kind = PatternKind::StringLit; p.span = lit.span;
        return ast_->add_pattern(p);
    }
    if (t.kind == TokenKind::KwTrue || t.kind == TokenKind::KwFalse) {
        Token lit = advance();
        Pattern p; p.kind = PatternKind::BoolLit; p.bool_val = (lit.kind == TokenKind::KwTrue); p.span = lit.span;
        return ast_->add_pattern(p);
    }
    if (t.kind == TokenKind::Ident) {
        Token base = advance();
        std::string_view bv = src_.slice(base.span);
        if (match(TokenKind::Dot)) {
            if (!check(TokenKind::Ident)) {
                diags_.error("E0129", "expected variant name after '.' in pattern", peek().span);
                return kInvalidId;
            }
            Token var = advance();
            PatternId inner = kInvalidId;
            Span end = var.span;
            if (match(TokenKind::LParen)) {
                inner = parse_pattern();
                end = peek().span;
                expect(TokenKind::RParen, "')'");
            }
            Pattern p;
            p.kind = PatternKind::Variant;
            p.base_name = base.span;
            p.variant_name = var.span;
            p.inner = inner;
            p.span = join(base.span, end);
            return ast_->add_pattern(p);
        }
        if ((bv == "Some" || bv == "Ok" || bv == "Err") && match(TokenKind::LParen)) {
            PatternId inner = parse_pattern();
            Span end = peek().span;
            expect(TokenKind::RParen, "')'");
            Pattern p;
            p.kind = PatternKind::Variant;
            p.base_name = base.span;
            p.inner = inner;
            p.span = join(base.span, end);
            return ast_->add_pattern(p);
        }
        if (bv == "None") {
            Pattern p;
            p.kind = PatternKind::Variant;
            p.base_name = base.span;
            p.span = base.span;
            return ast_->add_pattern(p);
        }
        Pattern p;
        p.kind = PatternKind::Ident;
        p.base_name = base.span;
        p.span = base.span;
        return ast_->add_pattern(p);
    }
    diags_.error("E0130", std::string("expected pattern, found '") + token_kind_name(t.kind) + "'", t.span);
    return kInvalidId;
}

PatternId Parser::parse_pattern() {
    PatternId first = parse_single_pattern();
    if (first == kInvalidId || !check(TokenKind::Pipe)) return first;
    std::vector<PatternId> alts = {first};
    while (match(TokenKind::Pipe)) {
        PatternId next = parse_single_pattern();
        if (next != kInvalidId) alts.push_back(next);
    }
    Pattern orp;
    orp.kind = PatternKind::Or;
    orp.list_start = ast_->push_pattern_ids(alts);
    orp.list_len = static_cast<uint32_t>(alts.size());
    orp.span = join(ast_->patterns[alts.front()].span, ast_->patterns[alts.back()].span);
    return ast_->add_pattern(orp);
}

NodeId Parser::parse_match() {
    Token kw = advance(); // match
    NodeId scrutinee = parse_expr();
    if (!expect(TokenKind::LBrace, "'{'")) return kInvalidId;

    std::vector<MatchArm> arms;
    while (!check(TokenKind::RBrace) && !check(TokenKind::Eof)) {
        consume_stmt_sep();
        if (check(TokenKind::RBrace)) break;
        PatternId pat = parse_pattern();
        if (pat == kInvalidId) {
            size_t before = pos_;
            synchronize_stmt();
            if (pos_ == before && !check(TokenKind::RBrace) && !check(TokenKind::Eof)) advance();
            continue;
        }
        NodeId guard = kInvalidId;
        if (match(TokenKind::KwIf)) {
            guard = parse_expr();
        }
        if (!expect(TokenKind::FatArrow, "'=>'")) {
            size_t before = pos_;
            synchronize_stmt();
            if (pos_ == before && !check(TokenKind::RBrace) && !check(TokenKind::Eof)) advance();
            continue;
        }
        NodeId body = check(TokenKind::LBrace) ? parse_block() : parse_expr();
        Span end = (body != kInvalidId) ? ast_->nodes[body].span : ast_->patterns[pat].span;
        arms.push_back({pat, guard, body, join(ast_->patterns[pat].span, end)});
        match(TokenKind::Comma);
        consume_stmt_sep();
    }
    Token rbrace = peek();
    expect(TokenKind::RBrace, "'}'");

    Node n;
    n.kind = NodeKind::MatchExpr;
    n.a = scrutinee;
    n.list_start = ast_->push_match_arms(arms);
    n.list_len = static_cast<uint32_t>(arms.size());
    n.span = join(kw.span, rbrace.span);
    return ast_->add_node(n);
}

NodeId Parser::parse_comptime_expr() {
    Token kw = advance(); // comptime
    NodeId body = parse_block();
    Span end = (body != kInvalidId) ? ast_->nodes[body].span : kw.span;
    Node n;
    n.kind = NodeKind::ComptimeExpr;
    n.b = body;
    n.span = join(kw.span, end);
    return ast_->add_node(n);
}

NodeId Parser::parse_region() {
    Token kw = advance(); // region
    if (!check(TokenKind::Ident)) {
        diags_.error("E0133", "expected region name after 'region'", peek().span);
        return kInvalidId;
    }
    Token rname = advance();
    NodeId body = parse_block();
    Span end = (body != kInvalidId) ? ast_->nodes[body].span : rname.span;
    Node n;
    n.kind = NodeKind::RegionExpr;
    n.name = rname.span;
    n.b = body;
    n.span = join(kw.span, end);
    return ast_->add_node(n);
}

NodeId Parser::parse_scope() {
    Token kw = advance(); // scope
    if (!check(TokenKind::Ident)) {
        diags_.error("E0134", "expected scope name after 'scope'", peek().span);
        return kInvalidId;
    }
    Token sname = advance();
    NodeId body = parse_block();
    Span end = (body != kInvalidId) ? ast_->nodes[body].span : sname.span;
    Node n;
    n.kind = NodeKind::ScopeExpr;
    n.name = sname.span;
    n.b = body;
    n.span = join(kw.span, end);
    return ast_->add_node(n);
}

NodeId Parser::parse_unsafe() {
    Token kw = advance(); // unsafe
    NodeId body = parse_block();
    Span end = (body != kInvalidId) ? ast_->nodes[body].span : kw.span;
    Node n;
    n.kind = NodeKind::UnsafeExpr;
    n.b = body;
    n.span = join(kw.span, end);
    return ast_->add_node(n);
}

bool Parser::looks_like_struct_lit() const {
    if (!check(TokenKind::LBrace)) return false;
    if (peek(1).kind == TokenKind::RBrace) return true;
    if (peek(1).kind == TokenKind::Ident) {
        TokenKind k2 = peek(2).kind;
        return k2 == TokenKind::Colon || k2 == TokenKind::Comma || k2 == TokenKind::RBrace;
    }
    return false;
}

NodeId Parser::parse_struct_lit(Token name_tok, const std::vector<TypeRefId>& type_args) {
    expect(TokenKind::LBrace, "'{'");
    std::vector<FieldInit> inits;
    while (!check(TokenKind::RBrace) && !check(TokenKind::Eof)) {
        if (!check(TokenKind::Ident)) {
            diags_.error("E0112", "expected struct field name", peek().span);
            break;
        }
        Token fname = advance();
        NodeId val = kInvalidId;
        if (match(TokenKind::Colon)) {
            val = parse_expr();
        } else {
            Node idn;
            idn.kind = NodeKind::Ident;
            idn.name = fname.span;
            idn.span = fname.span;
            val = ast_->add_node(idn);
        }
        Span fend = (val != kInvalidId) ? ast_->nodes[val].span : fname.span;
        inits.push_back({fname.span, val, join(fname.span, fend)});
        if (!match(TokenKind::Comma)) break;
    }
    Token rbrace = peek();
    expect(TokenKind::RBrace, "'}'");

    Node n;
    n.kind = NodeKind::StructLit;
    n.name = name_tok.span;
    if (!type_args.empty()) {
        TypeRef tr;
        tr.kind = TypeRefKind::Generic;
        tr.name = name_tok.span;
        tr.span = name_tok.span;
        tr.args_start = ast_->push_type_ids(type_args);
        tr.args_len = static_cast<uint32_t>(type_args.size());
        n.type_ref = ast_->add_type(tr);
    }
    n.aux_start = ast_->push_field_inits(inits);
    n.aux_len = static_cast<uint32_t>(inits.size());
    n.span = join(name_tok.span, rbrace.span);
    return ast_->add_node(n);
}

NodeId Parser::parse_prefix() {
    const Token& t = peek();
    switch (t.kind) {
        case TokenKind::IntLit: {
            Token tok = advance();
            Node n; n.kind = NodeKind::IntLit; n.span = tok.span;
            return ast_->add_node(n);
        }
        case TokenKind::FloatLit: {
            Token tok = advance();
            Node n; n.kind = NodeKind::FloatLit; n.span = tok.span;
            return ast_->add_node(n);
        }
        case TokenKind::StringLit: {
            Token tok = advance();
            Node n; n.kind = NodeKind::StringLit; n.span = tok.span;
            return ast_->add_node(n);
        }
        case TokenKind::CharLit: {
            Token tok = advance();
            Node n; n.kind = NodeKind::CharLit; n.span = tok.span;
            return ast_->add_node(n);
        }
        case TokenKind::KwTrue:
        case TokenKind::KwFalse: {
            Token tok = advance();
            Node n;
            n.kind = NodeKind::BoolLit;
            n.bool_val = (tok.kind == TokenKind::KwTrue);
            n.span = tok.span;
            return ast_->add_node(n);
        }
        case TokenKind::LBracket: {
            Token l = advance();
            std::vector<NodeId> elems;
            if (!check(TokenKind::RBracket)) {
                while (true) {
                    NodeId e = parse_expr();
                    if (e == kInvalidId) break;
                    elems.push_back(e);
                    if (!match(TokenKind::Comma)) break;
                    if (check(TokenKind::RBracket)) break;
                }
            }
            Token r = peek();
            expect(TokenKind::RBracket, "']'");
            Node n;
            n.kind = NodeKind::ArrayLit;
            n.list_start = ast_->push_node_ids(elems);
            n.list_len = static_cast<uint32_t>(elems.size());
            n.span = join(l.span, r.span);
            return ast_->add_node(n);
        }
        case TokenKind::KwSelf: {
            Token tok = advance();
            Node n; n.kind = NodeKind::Ident; n.name = tok.span; n.span = tok.span;
            return ast_->add_node(n);
        }
        case TokenKind::KwAwait: {
            Token kw = advance();
            NodeId rhs = parse_expr(24);
            Node n;
            n.kind = NodeKind::AwaitExpr;
            n.a = rhs;
            n.span = (rhs != kInvalidId) ? join(kw.span, ast_->nodes[rhs].span) : kw.span;
            return ast_->add_node(n);
        }
        case TokenKind::KwMatch:
            return parse_match();
        case TokenKind::KwComptime:
            return parse_comptime_expr();
        case TokenKind::KwRegion:
            return parse_region();
        case TokenKind::KwScope:
            return parse_scope();
        case TokenKind::KwUnsafe:
            return parse_unsafe();
        case TokenKind::Ident: {
            Token tok = advance();
            std::string_view name_sv = src_.slice(tok.span);
            if (!name_sv.empty() && name_sv[0] >= 'A' && name_sv[0] <= 'Z') {
                if (looks_like_generic_args()) {
                    size_t saved = pos_;
                    auto targs = parse_generic_args();
                    if (looks_like_struct_lit()) {
                        return parse_struct_lit(tok, targs);
                    }
                    pos_ = saved;
                } else if (looks_like_struct_lit()) {
                    return parse_struct_lit(tok, {});
                }
            }
            Node n; n.kind = NodeKind::Ident; n.name = tok.span; n.span = tok.span;
            return ast_->add_node(n);
        }
        case TokenKind::LParen: {
            Token l = advance();
            if (check(TokenKind::RParen)) {
                Token r = advance();
                Node n; n.kind = NodeKind::UnitLit; n.span = join(l.span, r.span);
                return ast_->add_node(n);
            }
            NodeId inner = parse_expr();
            expect(TokenKind::RParen, "')'");
            return inner;
        }
        case TokenKind::Minus:
        case TokenKind::Bang:
        case TokenKind::Tilde: {
            Token op = advance();
            NodeId rhs = parse_expr(24);
            UnOp u = UnOp::Neg;
            if (op.kind == TokenKind::Bang) u = UnOp::Not;
            else if (op.kind == TokenKind::Tilde) u = UnOp::BitNot;
            Node n;
            n.kind = NodeKind::Unary;
            n.un_op = u;
            n.a = rhs;
            n.span = (rhs != kInvalidId) ? join(op.span, ast_->nodes[rhs].span) : op.span;
            return ast_->add_node(n);
        }
        default:
            diags_.error("E0113",
                         std::string("expected expression, found '") + token_kind_name(t.kind) + "'",
                         t.span);
            return kInvalidId;
    }
}

NodeId Parser::parse_expr(int min_bp) {
    if (nesting_ >= kMaxNesting) {
        if (!nesting_reported_) {
            nesting_reported_ = true;
            diags_.error("E0150", "nesting too deep (limit 512)", peek().span);
        }
        advance();
        return kInvalidId;
    }
    NestGuard nest_guard(nesting_);
    NodeId lhs = parse_prefix();
    if (lhs == kInvalidId) return kInvalidId;

    while (!check(TokenKind::Eof)) {
        const Token& op = peek();

        // Explicit generic call: `foo<i32>(x)`
        if (op.kind == TokenKind::Lt && !op.newline_before && looks_like_generic_args()) {
            size_t saved = pos_;
            auto targs = parse_generic_args();
            if (check(TokenKind::LParen)) {
                advance();
                std::vector<NodeId> args;
                while (!check(TokenKind::RParen) && !check(TokenKind::Eof)) {
                    ParamMode arg_mode = ParamMode::Default;
                    Span mstart = peek().span;
                    if (match(TokenKind::KwInout)) arg_mode = ParamMode::Inout;
                    else if (match(TokenKind::KwRead)) arg_mode = ParamMode::Read;
                    else if (match(TokenKind::KwMove)) arg_mode = ParamMode::Move;
                    NodeId arg = parse_expr();
                    if (arg == kInvalidId) break;
                    if (arg_mode != ParamMode::Default) {
                        Node wrap;
                        wrap.kind = NodeKind::ModeArg;
                        wrap.mode = arg_mode;
                        wrap.a = arg;
                        wrap.span = join(mstart, ast_->nodes[arg].span);
                        arg = ast_->add_node(wrap);
                    }
                    args.push_back(arg);
                    if (!match(TokenKind::Comma)) break;
                }
                Token r = peek();
                expect(TokenKind::RParen, "')'");
                Node call;
                call.kind = NodeKind::Call;
                call.a = lhs;
                call.list_start = ast_->push_node_ids(args);
                call.list_len = static_cast<uint32_t>(args.size());
                TypeRef tr;
                tr.kind = TypeRefKind::Generic;
                tr.args_start = ast_->push_type_ids(targs);
                tr.args_len = static_cast<uint32_t>(targs.size());
                call.type_ref = ast_->add_type(tr);
                call.span = join(ast_->nodes[lhs].span, r.span);
                lhs = ast_->add_node(call);
                continue;
            }
            pos_ = saved;
        }

        // Postfix call `(`
        if (op.kind == TokenKind::LParen && !op.newline_before) {
            advance();
            std::vector<NodeId> args;
            while (!check(TokenKind::RParen) && !check(TokenKind::Eof)) {
                ParamMode arg_mode = ParamMode::Default;
                Span mstart = peek().span;
                if (match(TokenKind::KwInout)) arg_mode = ParamMode::Inout;
                else if (match(TokenKind::KwRead)) arg_mode = ParamMode::Read;
                else if (match(TokenKind::KwMove)) arg_mode = ParamMode::Move;

                NodeId arg = parse_expr();
                if (arg == kInvalidId) break;
                if (arg_mode != ParamMode::Default) {
                    Node wrap;
                    wrap.kind = NodeKind::ModeArg;
                    wrap.mode = arg_mode;
                    wrap.a = arg;
                    wrap.span = join(mstart, ast_->nodes[arg].span);
                    arg = ast_->add_node(wrap);
                }
                args.push_back(arg);
                if (!match(TokenKind::Comma)) break;
            }
            Token r = peek();
            expect(TokenKind::RParen, "')'");
            Node call;
            call.kind = NodeKind::Call;
            call.a = lhs;
            call.list_start = ast_->push_node_ids(args);
            call.list_len = static_cast<uint32_t>(args.size());
            call.span = join(ast_->nodes[lhs].span, r.span);
            lhs = ast_->add_node(call);
            continue;
        }

        // Postfix index `expr[i]`
        if (op.kind == TokenKind::LBracket && !op.newline_before) {
            advance();
            NodeId idx = parse_expr();
            if (idx == kInvalidId) return kInvalidId;
            Token r = peek();
            expect(TokenKind::RBracket, "']'");
            Node ix;
            ix.kind = NodeKind::Index;
            ix.a = lhs;
            ix.b = idx;
            ix.span = join(ast_->nodes[lhs].span, r.span);
            lhs = ast_->add_node(ix);
            continue;
        }

        // Postfix field / method / variant `.`
        if (op.kind == TokenKind::Dot) {
            // A second dot in a `for` header is the range separator, not field access.
            if (range_header_ && peek(1).kind == TokenKind::Dot) break;
            advance();
            if (!check(TokenKind::Ident) && !check(TokenKind::KwRead)) {
                diags_.error("E0114", "expected field, method, or variant name after '.'", peek().span);
                break;
            }
            Token field = advance();
            Node fa;
            fa.kind = NodeKind::FieldAccess;
            fa.a = lhs;
            fa.name = field.span;
            fa.span = join(ast_->nodes[lhs].span, field.span);
            lhs = ast_->add_node(fa);
            continue;
        }

        // Postfix `?` error/option propagation
        if (op.kind == TokenKind::Question && !op.newline_before) {
            Token q = advance();
            Node tr;
            tr.kind = NodeKind::TryExpr;
            tr.a = lhs;
            tr.span = join(ast_->nodes[lhs].span, q.span);
            lhs = ast_->add_node(tr);
            continue;
        }

        if (op.kind == TokenKind::KwAs && min_bp <= 22) {
            advance();
            TypeRefId target = parse_type_ref();
            Span end = (target != kInvalidId) ? ast_->types[target].span : op.span;
            Node c;
            c.kind = NodeKind::Cast;
            c.a = lhs;
            c.type_ref = target;
            c.span = join(ast_->nodes[lhs].span, end);
            lhs = ast_->add_node(c);
            continue;
        }

        if (op.newline_before && (op.kind == TokenKind::Minus || op.kind == TokenKind::Bang ||
                                  op.kind == TokenKind::Amp)) {
            break;
        }

        InfixBp bp = infix_bp(op.kind);
        if (bp.left < 0 || bp.left < min_bp) break;
        advance();
        NodeId rhs = parse_expr(bp.right);
        if (rhs == kInvalidId) break;
        Node b;
        b.kind = NodeKind::Binary;
        b.bin_op = bp.op;
        b.a = lhs;
        b.b = rhs;
        b.span = join(ast_->nodes[lhs].span, ast_->nodes[rhs].span);
        lhs = ast_->add_node(b);
    }
    return lhs;
}

} // namespace rime
