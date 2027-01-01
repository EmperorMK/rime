#pragma once

#include "compiler/ast/ast.hpp"
#include "compiler/diagnostics/diagnostics.hpp"
#include "compiler/lexer/lexer.hpp"

#include <vector>

namespace rime {

class Parser {
public:
    Parser(const SourceFile& src, const std::vector<Token>& tokens, Diagnostics& diags);
    Parser(const SourceFile& src, const std::vector<Token>& tokens, Diagnostics& diags,
           AstArena& arena);
    AstArena parse();
    NodeId parse_program();

private:
    const SourceFile& src_;
    const std::vector<Token>& tokens_;
    Diagnostics& diags_;
    AstArena owned_;
    AstArena* ast_ = nullptr;
    size_t pos_ = 0;
    uint32_t synth_counter_ = 0;
    // Inside a `for` header: stop at a two-dot sequence so `lo..hi` can be
    // detected without adding a range operator to the expression grammar.
    bool range_header_ = false;

    // Recursion guard: deeply nested input must produce a diagnostic, not a stack overflow.
    static constexpr int kMaxNesting = 512;
    int nesting_ = 0;
    bool nesting_reported_ = false;
    struct NestGuard {
        int& depth;
        explicit NestGuard(int& d) : depth(d) { ++depth; }
        ~NestGuard() { --depth; }
    };

    const Token& peek(size_t offset = 0) const;
    const Token& advance();
    bool check(TokenKind k) const { return peek().kind == k; }
    bool match(TokenKind k);
    bool expect(TokenKind k, const char* what);
    void consume_stmt_sep();
    void synchronize_top();
    void synchronize_stmt();

    TypeRefId parse_type_ref();
    std::pair<uint32_t, uint32_t> parse_generic_params();
    bool looks_like_generic_args() const;
    std::vector<TypeRefId> parse_generic_args();

    NodeId parse_top_decl();
    NodeId parse_use_decl(Span start_span);
    NodeId parse_extern_fn(Visibility vis, bool is_comptime, bool is_unsafe, uint8_t contracts,
                            Span start_span);
    NodeId parse_fn_decl(Visibility vis, bool is_comptime, bool is_unsafe, bool is_async,
                         uint8_t contracts, bool allow_no_body, Span start_span);
    NodeId parse_struct_decl(Visibility vis, Span start_span);
    NodeId parse_enum_decl(Visibility vis, Span start_span);
    NodeId parse_const_decl(Visibility vis, Span start_span);
    NodeId parse_trait_decl(Visibility vis, Span start_span);
    NodeId parse_impl_block(Span start_span);
    NodeId parse_region();
    NodeId parse_scope();
    NodeId parse_unsafe();

    NodeId parse_block();
    NodeId parse_stmt();
    NodeId parse_let_or_var(bool is_var);
    NodeId parse_return();
    NodeId parse_if();
    NodeId parse_while();
    NodeId parse_for();
    NodeId desugar_for_range(Token kw, Token var_tok, NodeId lo, NodeId hi, NodeId body,
                             bool inclusive);
    NodeId parse_loop();
    NodeId parse_match();
    NodeId parse_comptime_expr();
    PatternId parse_pattern();
    PatternId parse_single_pattern();

    NodeId parse_expr(int min_bp = 0);
    NodeId parse_prefix();
    NodeId parse_struct_lit(Token name_tok, const std::vector<TypeRefId>& type_args);
    bool looks_like_struct_lit() const;
};

} // namespace rime
