#include "compiler/tooling/tooling.hpp"

#include "compiler/lexer/lexer.hpp"
#include "compiler/ownership/ownership.hpp"
#include "compiler/parser/parser.hpp"
#include "compiler/semantic/modules.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <unistd.h>

namespace fs = std::filesystem;

namespace rime {
namespace {

bool read_file_str(const std::string& path, std::string& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    out = ss.str();
    return true;
}

bool write_file_str(const std::string& path, const std::string& data) {
    fs::path p(path);
    if (p.has_parent_path()) {
        std::error_code ec;
        fs::create_directories(p.parent_path(), ec);
    }
    std::ofstream out(path, std::ios::binary);
    if (!out) return false;
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    return static_cast<bool>(out);
}

std::string trim(std::string_view sv) {
    size_t a = 0;
    while (a < sv.size() && std::isspace(static_cast<unsigned char>(sv[a]))) ++a;
    size_t b = sv.size();
    while (b > a && std::isspace(static_cast<unsigned char>(sv[b - 1]))) --b;
    return std::string(sv.substr(a, b - a));
}

std::string shell_quote_tool(const std::string& s) {
    std::string out = "'";
    for (char c : s) {
        if (c == '\'') out += "'\\''";
        else out.push_back(c);
    }
    out.push_back('\'');
    return out;
}

std::vector<std::string> collect_rime_files(const std::vector<std::string>& targets) {
    std::vector<std::string> files;
    for (const auto& t : targets) {
        std::error_code ec;
        fs::path p(t);
        if (fs::is_directory(p, ec)) {
            std::vector<std::string> sub;
            for (const auto& entry : fs::recursive_directory_iterator(p, ec)) {
                if (entry.is_regular_file() && entry.path().extension() == ".rime") {
                    sub.push_back(entry.path().string());
                }
            }
            std::sort(sub.begin(), sub.end());
            files.insert(files.end(), sub.begin(), sub.end());
        } else {
            files.push_back(t);
        }
    }
    return files;
}

bool is_snake_case(const std::string& s) {
    if (s.empty()) return true;
    for (char c : s) {
        unsigned char uc = static_cast<unsigned char>(c);
        if (std::isupper(uc)) return false;
    }
    return true;
}

bool is_pascal_case(const std::string& s) {
    if (s.empty()) return true;
    return std::isupper(static_cast<unsigned char>(s[0])) != 0;
}

std::string effects_str(uint8_t mask) {
    std::string out;
    auto add = [&](const char* name) {
        if (!out.empty()) out += ", ";
        out += name;
    };
    if (mask & EFF_MUT) add("mut");
    if (mask & EFF_ALLOC) add("alloc");
    if (mask & EFF_IO) add("io");
    if (mask & EFF_ASYNC) add("async");
    if (mask & EFF_UNSAFE) add("unsafe");
    return out.empty() ? "pure" : out;
}

std::string contracts_str(uint8_t mask) {
    std::string out;
    if (mask & CONTRACT_PURE) out += "@pure ";
    if (mask & CONTRACT_NOALLOC) out += "@noalloc ";
    if (mask & CONTRACT_NOIO) out += "@noio ";
    return out;
}

std::string format_type_ref(const AstArena& ast, const SourceFile& src, TypeRefId tid) {
    if (tid == kInvalidId || tid >= ast.types.size()) return "()";
    const auto& tr = ast.types[tid];
    switch (tr.kind) {
        case TypeRefKind::Unit:
            return "()";
        case TypeRefKind::Named:
            return std::string(src.slice(tr.name));
        case TypeRefKind::Option:
            return format_type_ref(ast, src, ast.type_ids[tr.args_start]) + "?";
        case TypeRefKind::Array: {
            std::string s = "[";
            if (tr.args_len > 0) s += format_type_ref(ast, src, ast.type_ids[tr.args_start]);
            s += "; " + std::to_string(tr.array_len) + "]";
            return s;
        }
        case TypeRefKind::Generic: {
            std::string s(src.slice(tr.name));
            s.push_back('<');
            for (uint32_t i = 0; i < tr.args_len; ++i) {
                if (i > 0) s += ", ";
                s += format_type_ref(ast, src, ast.type_ids[tr.args_start + i]);
            }
            s.push_back('>');
            return s;
        }
        case TypeRefKind::Function: {
            std::string s = "fn(";
            for (uint32_t i = 0; i + 1 < tr.args_len; ++i) {
                if (i > 0) s += ", ";
                s += format_type_ref(ast, src, ast.type_ids[tr.args_start + i]);
            }
            s += ") -> ";
            if (tr.args_len > 0) s += format_type_ref(ast, src, ast.type_ids[tr.args_start + tr.args_len - 1]);
            else s += "()";
            return s;
        }
    }
    return "?";
}

// ---------- Formatter helpers ----------

struct TriviaPiece {
    std::string text;
    bool is_comment = false;
    bool same_line_as_prev = false;
    uint32_t blank_lines = 0;
    uint32_t blank_after = 0; // blank line(s) between the last comment and the next token
};

TriviaPiece scan_trivia(const std::string& src, uint32_t from, uint32_t to, bool& saw_nl) {
    TriviaPiece out;
    saw_nl = false;
    uint32_t newlines = 0;
    uint32_t since_comment = 0;
    uint32_t i = from;
    while (i < to) {
        char c = src[i];
        if (c == '\n') {
            saw_nl = true;
            ++newlines;
            ++since_comment;
            ++i;
            continue;
        }
        if (c == ' ' || c == '\t' || c == '\r') {
            ++i;
            continue;
        }
        if (c == '/' && i + 1 < to && src[i + 1] == '/') {
            uint32_t start = i;
            bool inline_c = (newlines == 0 && from > 0);
            while (i < to && src[i] != '\n') ++i;
            std::string piece = src.substr(start, i - start);
            while (!piece.empty() && (piece.back() == ' ' || piece.back() == '\t' || piece.back() == '\r')) {
                piece.pop_back();
            }
            if (!out.is_comment) {
                out.is_comment = true;
                out.same_line_as_prev = inline_c;
                out.blank_lines = newlines > 1 ? 1u : 0u;
                out.text = piece;
            } else {
                out.text.push_back('\n');
                if (since_comment > 1) out.text.push_back('\n');
                out.text += piece;
            }
            since_comment = 0;
            continue;
        }
        if (c == '/' && i + 1 < to && src[i + 1] == '*') {
            uint32_t start = i;
            bool inline_c = (newlines == 0 && from > 0);
            int depth = 1;
            i += 2;
            while (i < to && depth > 0) {
                if (src[i] == '/' && i + 1 < to && src[i + 1] == '*') { ++depth; i += 2; }
                else if (src[i] == '*' && i + 1 < to && src[i + 1] == '/') { --depth; i += 2; }
                else {
                    if (src[i] == '\n') { saw_nl = true; ++newlines; }
                    ++i;
                }
            }
            std::string piece = src.substr(start, i - start);
            if (!out.is_comment) {
                out.is_comment = true;
                out.same_line_as_prev = inline_c;
                out.blank_lines = newlines > 1 ? 1u : 0u;
                out.text = piece;
            } else {
                out.text.push_back('\n');
                if (since_comment > 1) out.text.push_back('\n');
                out.text += piece;
            }
            since_comment = 0;
            continue;
        }
        ++i;
    }
    if (!out.is_comment && newlines > 1) out.blank_lines = 1;
    if (out.is_comment && since_comment > 1) out.blank_after = 1;
    return out;
}

bool is_bin_or_assign_op(TokenKind k) {
    switch (k) {
        case TokenKind::Plus:
        case TokenKind::Minus:
        case TokenKind::Star:
        case TokenKind::Slash:
        case TokenKind::Percent:
        case TokenKind::Eq:
        case TokenKind::EqEq:
        case TokenKind::BangEq:
        case TokenKind::Lt:
        case TokenKind::LtEq:
        case TokenKind::Gt:
        case TokenKind::GtEq:
        case TokenKind::AmpAmp:
        case TokenKind::PipePipe:
        case TokenKind::PlusEq:
        case TokenKind::MinusEq:
        case TokenKind::StarEq:
        case TokenKind::SlashEq:
        case TokenKind::PercentEq:
        case TokenKind::Amp:
        case TokenKind::Pipe:
        case TokenKind::Caret:
        case TokenKind::Arrow:
        case TokenKind::FatArrow:
            return true;
        default:
            return false;
    }
}

bool starts_expr_context(TokenKind prev) {
    switch (prev) {
        case TokenKind::Eof:
        case TokenKind::LParen:
        case TokenKind::LBracket:
        case TokenKind::LBrace:
        case TokenKind::Comma:
        case TokenKind::Colon:
        case TokenKind::Semicolon:
        case TokenKind::KwReturn:
        case TokenKind::KwIf:
        case TokenKind::KwWhile:
        case TokenKind::KwMatch:
            return true;
        default:
            return is_bin_or_assign_op(prev);
    }
}

bool had_ws_between(const std::string& src, uint32_t a_end, uint32_t b_start) {
    for (uint32_t i = a_end; i < b_start && i < src.size(); ++i) {
        if (std::isspace(static_cast<unsigned char>(src[i]))) return true;
    }
    return false;
}

// ---------- Linter ----------

class Linter {
public:
    Linter(const SourceFile& src, const AstArena& ast, const SemanticInfo& sem, Diagnostics& diags)
        : src_(src), ast_(ast), sem_(sem), diags_(diags) {}

    void run() {
        if (ast_.root == kInvalidId) return;
        const auto& root = ast_.nodes[ast_.root];
        for (uint32_t i = 0; i < root.list_len; ++i) {
            check_decl(ast_.node_ids[root.list_start + i]);
        }
    }

private:
    struct VarUse {
        std::string name;
        Span span;
        bool is_mut = false;
        bool read = false;
        bool mutated = false;
    };

    const SourceFile& src_;
    const AstArena& ast_;
    const SemanticInfo& sem_;
    Diagnostics& diags_;
    const FnSig* cur_fn_ = nullptr;
    std::vector<VarUse> vars_;
    std::vector<std::unordered_map<std::string, size_t>> scopes_;

    void push_scope() { scopes_.emplace_back(); }

    void pop_scope() {
        for (const auto& [nm, idx] : scopes_.back()) {
            (void)nm;
            const auto& v = vars_[idx];
            if (!v.name.empty() && v.name[0] == '_') continue;
            if (!v.read && !v.mutated) {
                diags_.warn("W0601", "unused variable '" + v.name + "'", v.span,
                            "prefix with '_' (e.g. '_" + v.name + "') if intentionally unused");
            } else if (v.is_mut && !v.mutated) {
                diags_.warn("W0602", "variable '" + v.name + "' is never mutated", v.span,
                            "use 'let' instead of 'var'");
            }
        }
        scopes_.pop_back();
    }

    size_t lookup(const std::string& nm) const {
        for (auto it = scopes_.rbegin(); it != scopes_.rend(); ++it) {
            auto f = it->find(nm);
            if (f != it->end()) return f->second;
        }
        return static_cast<size_t>(-1);
    }

    void check_decl(NodeId id) {
        if (id == kInvalidId) return;
        const auto& n = ast_.nodes[id];
        std::string nm(src_.slice(n.name));
        switch (n.kind) {
            case NodeKind::FnDecl:
                if (!nm.empty() && !is_snake_case(nm)) {
                    diags_.warn("W0603", "function '" + nm + "' should use snake_case", n.name);
                }
                if (n.b != kInvalidId) {
                    cur_fn_ = nullptr;
                    for (const auto& fn : sem_.functions) {
                        if (fn.decl_node == id) { cur_fn_ = &fn; break; }
                    }
                    vars_.clear();
                    scopes_.clear();
                    push_scope();
                    for (uint32_t i = 0; i < n.aux_len; ++i) {
                        const auto& p = ast_.params[n.aux_start + i];
                        if (p.is_self) continue;
                        std::string pnm(src_.slice(p.name));
                        if (!pnm.empty() && !is_snake_case(pnm)) {
                            diags_.warn("W0603", "parameter '" + pnm + "' should use snake_case", p.name);
                        }
                    }
                    check_block(n.b);
                    pop_scope();
                    cur_fn_ = nullptr;
                }
                break;
            case NodeKind::StructDecl:
            case NodeKind::EnumDecl:
            case NodeKind::TraitDecl:
                if (!nm.empty() && !is_pascal_case(nm)) {
                    diags_.warn("W0603", "type '" + nm + "' should use PascalCase", n.name);
                }
                break;
            case NodeKind::ImplBlock:
                for (uint32_t i = 0; i < n.list_len; ++i) {
                    check_decl(ast_.node_ids[n.list_start + i]);
                }
                break;
            default:
                break;
        }
    }

    void check_block(NodeId bid) {
        if (bid == kInvalidId) return;
        const auto& blk = ast_.nodes[bid];
        bool terminated = false;
        for (uint32_t i = 0; i < blk.list_len; ++i) {
            NodeId sid = ast_.node_ids[blk.list_start + i];
            const auto& st = ast_.nodes[sid];
            if (terminated) {
                diags_.warn("W0605", "unreachable statement", st.span,
                            "remove code after 'return', 'break', or 'continue'");
                break;
            }
            check_stmt(sid);
            if (st.kind == NodeKind::ReturnStmt || st.kind == NodeKind::BreakStmt || st.kind == NodeKind::ContinueStmt) {
                terminated = true;
            }
        }
    }

    void mark_mutated_root(NodeId id) {
        if (id == kInvalidId) return;
        const auto& n = ast_.nodes[id];
        if (n.kind == NodeKind::Ident) {
            size_t idx = lookup(std::string(src_.slice(n.name)));
            if (idx != static_cast<size_t>(-1)) {
                vars_[idx].mutated = true;
            }
        } else if (n.kind == NodeKind::FieldAccess || n.kind == NodeKind::Index) {
            mark_mutated_root(n.a);
        }
    }

    void check_stmt(NodeId id) {
        if (id == kInvalidId) return;
        const auto& n = ast_.nodes[id];
        switch (n.kind) {
            case NodeKind::Block:
                push_scope();
                check_block(id);
                pop_scope();
                break;
            case NodeKind::LetStmt:
            case NodeKind::VarStmt: {
                check_expr(n.a);
                std::string nm(src_.slice(n.name));
                if (!nm.empty() && !is_snake_case(nm)) {
                    diags_.warn("W0603", "variable '" + nm + "' should use snake_case", n.name);
                }
                size_t idx = vars_.size();
                vars_.push_back({nm, n.name, n.kind == NodeKind::VarStmt, false, false});
                scopes_.back()[nm] = idx;
                break;
            }
            case NodeKind::ReturnStmt:
            case NodeKind::ExprStmt:
                check_expr(n.a);
                break;
            case NodeKind::IfStmt:
                check_expr(n.a);
                push_scope();
                check_block(n.b);
                pop_scope();
                if (n.c != kInvalidId) {
                    if (ast_.nodes[n.c].kind == NodeKind::IfStmt) check_stmt(n.c);
                    else {
                        push_scope();
                        check_block(n.c);
                        pop_scope();
                    }
                }
                break;
            case NodeKind::WhileStmt:
                check_expr(n.a);
                push_scope();
                check_block(n.b);
                pop_scope();
                break;
            case NodeKind::LoopStmt:
                push_scope();
                check_block(n.b);
                pop_scope();
                break;
            case NodeKind::RegionExpr:
            case NodeKind::ScopeExpr:
            case NodeKind::UnsafeExpr:
                check_expr(id);
                break;
            default:
                break;
        }
    }

    void check_expr(NodeId id) {
        if (id == kInvalidId) return;
        const auto& n = ast_.nodes[id];
        switch (n.kind) {
            case NodeKind::Ident: {
                size_t idx = lookup(std::string(src_.slice(n.name)));
                if (idx != static_cast<size_t>(-1)) vars_[idx].read = true;
                break;
            }
            case NodeKind::FieldAccess:
            case NodeKind::Unary:
            case NodeKind::Cast:
            case NodeKind::TryExpr:
            case NodeKind::AwaitExpr:
            case NodeKind::ModeArg:
                if (n.kind == NodeKind::ModeArg && n.mode == ParamMode::Inout) {
                    mark_mutated_root(n.a);
                }
                check_expr(n.a);
                break;
            case NodeKind::Index:
                check_expr(n.a);
                check_expr(n.b);
                break;
            case NodeKind::Binary:
                if (n.bin_op == BinOp::Assign || n.bin_op == BinOp::AddAssign ||
                    n.bin_op == BinOp::SubAssign || n.bin_op == BinOp::MulAssign ||
                    n.bin_op == BinOp::DivAssign || n.bin_op == BinOp::ModAssign) {
                    mark_mutated_root(n.a);
                    if (n.bin_op != BinOp::Assign) check_expr(n.a);
                    check_expr(n.b);
                } else {
                    check_expr(n.a);
                    check_expr(n.b);
                }
                break;
            case NodeKind::Call:
                if (cur_fn_ && n.a != kInvalidId && ast_.nodes[n.a].kind == NodeKind::FieldAccess) {
                    auto cit = cur_fn_->meta.calls.find(id);
                    if (cit != cur_fn_->meta.calls.end()) {
                        const auto& rc = cit->second;
                        if (rc.kind == CallKind::NormalFn && rc.target_id < sem_.functions.size()) {
                            const auto& callee = sem_.functions[rc.target_id];
                            if (callee.is_method && !callee.param_modes.empty() &&
                                callee.param_modes[0] == ParamMode::Inout) {
                                mark_mutated_root(ast_.nodes[n.a].a);
                            }
                        } else if (rc.kind == CallKind::RegionWrite || rc.kind == CallKind::ChanSend ||
                                   rc.kind == CallKind::ChanClose || rc.kind == CallKind::AtomicStore ||
                                   rc.kind == CallKind::AtomicAdd || rc.kind == CallKind::ScopeCancel) {
                            mark_mutated_root(ast_.nodes[n.a].a);
                        }
                    }
                }
                check_expr(n.a);
                for (uint32_t i = 0; i < n.list_len; ++i) check_expr(ast_.node_ids[n.list_start + i]);
                break;
            case NodeKind::StructLit:
                for (uint32_t i = 0; i < n.aux_len; ++i) check_expr(ast_.field_inits[n.aux_start + i].value);
                break;
            case NodeKind::ArrayLit:
                for (uint32_t i = 0; i < n.list_len; ++i) check_expr(ast_.node_ids[n.list_start + i]);
                break;
            case NodeKind::MatchExpr:
                check_expr(n.a);
                for (uint32_t i = 0; i < n.list_len; ++i) {
                    const auto& arm = ast_.match_arms[n.list_start + i];
                    push_scope();
                    if (arm.guard != kInvalidId) check_expr(arm.guard);
                    if (ast_.nodes[arm.body].kind == NodeKind::Block) check_block(arm.body);
                    else check_expr(arm.body);
                    pop_scope();
                }
                break;
            case NodeKind::UnsafeExpr:
                if (n.b != kInvalidId && ast_.nodes[n.b].list_len == 0) {
                    diags_.warn("W0604", "empty 'unsafe' block", n.span, "remove redundant 'unsafe { }'");
                }
                push_scope();
                check_block(n.b);
                pop_scope();
                break;
            case NodeKind::RegionExpr:
            case NodeKind::ScopeExpr:
                push_scope();
                check_block(n.b);
                pop_scope();
                break;
            default:
                break;
        }
    }
};

// ---------- Doc comment extraction ----------

std::string leading_doc_comment(const SourceFile& src, uint32_t decl_offset) {
    LineCol lc = src.locate(decl_offset);
    std::vector<std::string> lines;
    uint32_t line = lc.line;
    while (line > 1) {
        --line;
        std::string txt = trim(src.line_text(line));
        if (txt.rfind("// === module ", 0) == 0) break;
        if (txt.rfind("///", 0) == 0) {
            lines.push_back(trim(txt.substr(3)));
        } else if (txt.rfind("//", 0) == 0) {
            lines.push_back(trim(txt.substr(2)));
        } else {
            break;
        }
    }
    std::reverse(lines.begin(), lines.end());
    std::string out;
    for (size_t i = 0; i < lines.size(); ++i) {
        if (i > 0) out.push_back('\n');
        out += lines[i];
    }
    return out;
}

// ---------- Minimal JSON-RPC helpers for LSP ----------

std::string json_escape(std::string_view sv) {
    std::string out;
    out.reserve(sv.size() + 8);
    for (char c : sv) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default: out.push_back(c); break;
        }
    }
    return out;
}

bool json_extract_string(const std::string& json, const std::string& key, std::string& out, size_t start = 0) {
    std::string pat = "\"" + key + "\"";
    size_t pos = json.find(pat, start);
    if (pos == std::string::npos) return false;
    pos = json.find(':', pos + pat.size());
    if (pos == std::string::npos) return false;
    ++pos;
    while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos]))) ++pos;
    if (pos >= json.size() || json[pos] != '"') return false;
    ++pos;
    out.clear();
    while (pos < json.size() && json[pos] != '"') {
        if (json[pos] == '\\' && pos + 1 < json.size()) {
            ++pos;
            switch (json[pos]) {
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                default: out.push_back(json[pos]); break;
            }
        } else {
            out.push_back(json[pos]);
        }
        ++pos;
    }
    return true;
}

bool json_extract_int(const std::string& json, const std::string& key, int64_t& out, size_t start = 0) {
    std::string pat = "\"" + key + "\"";
    size_t pos = json.find(pat, start);
    if (pos == std::string::npos) return false;
    pos = json.find(':', pos + pat.size());
    if (pos == std::string::npos) return false;
    ++pos;
    while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos]))) ++pos;
    size_t end = pos;
    if (end < json.size() && json[end] == '-') ++end;
    while (end < json.size() && std::isdigit(static_cast<unsigned char>(json[end]))) ++end;
    if (end == pos) return false;
    out = std::stoll(json.substr(pos, end - pos));
    return true;
}

std::string json_extract_id(const std::string& json) {
    std::string pat = "\"id\"";
    size_t pos = json.find(pat);
    if (pos == std::string::npos) return "";
    pos = json.find(':', pos + pat.size());
    if (pos == std::string::npos) return "";
    ++pos;
    while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos]))) ++pos;
    if (pos >= json.size()) return "";
    if (json[pos] == '"') {
        size_t end = pos + 1;
        while (end < json.size() && json[end] != '"') {
            if (json[end] == '\\') ++end;
            ++end;
        }
        return json.substr(pos, std::min(end + 1, json.size()) - pos);
    }
    size_t end = pos;
    while (end < json.size() && (std::isdigit(static_cast<unsigned char>(json[end])) || json[end] == '-')) ++end;
    return json.substr(pos, end - pos);
}

void lsp_send(const std::string& body) {
    std::cout << "Content-Length: " << body.size() << "\r\n\r\n" << body;
    std::cout.flush();
}

bool lsp_recv(std::string& body) {
    std::string line;
    size_t content_len = 0;
    bool got_header = false;
    while (std::getline(std::cin, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) break;
        got_header = true;
        if (line.rfind("Content-Length:", 0) == 0) {
            content_len = static_cast<size_t>(std::stoull(trim(line.substr(15))));
        }
    }
    if (!got_header && !std::cin) return false;
    if (content_len == 0) return false;
    body.resize(content_len);
    std::cin.read(body.data(), static_cast<std::streamsize>(content_len));
    return static_cast<size_t>(std::cin.gcount()) == content_len;
}

std::string uri_to_path(const std::string& uri) {
    if (uri.rfind("file://", 0) == 0) return uri.substr(7);
    return uri;
}

std::string word_at_pos(const SourceFile& src, uint32_t line_0, uint32_t col_0) {
    std::string_view lt = src.line_text(line_0 + 1);
    if (col_0 >= lt.size()) return "";
    auto is_ident = [](char c) {
        return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
    };
    size_t a = col_0;
    if (!is_ident(lt[a]) && a > 0 && is_ident(lt[a - 1])) --a;
    if (!is_ident(lt[a])) return "";
    size_t b = a;
    while (a > 0 && is_ident(lt[a - 1])) --a;
    while (b < lt.size() && is_ident(lt[b])) ++b;
    return std::string(lt.substr(a, b - a));
}

uint32_t offset_at_pos(const SourceFile& src, uint32_t line_0, uint32_t col_0) {
    size_t pos = 0;
    uint32_t line = 0;
    while (line < line_0 && pos < src.text.size()) {
        if (src.text[pos] == '\n') ++line;
        ++pos;
    }
    size_t line_end = src.text.find('\n', pos);
    if (line_end == std::string::npos) line_end = src.text.size();
    size_t off = pos + col_0;
    if (off > line_end) off = line_end;
    return static_cast<uint32_t>(off);
}

std::string lsp_range_json(const SourceFile& src, uint32_t start, uint32_t end) {
    LineCol a = src.locate(start);
    LineCol b = src.locate(end);
    std::ostringstream oss;
    oss << "{\"start\":{\"line\":" << (a.line - 1) << ",\"character\":" << (a.col - 1)
        << "},\"end\":{\"line\":" << (b.line - 1) << ",\"character\":" << (b.col - 1) << "}}";
    return oss.str();
}

std::string lsp_location_json(const std::string& uri, const SourceFile& src,
                               uint32_t start, uint32_t end) {
    return "{\"uri\":\"" + json_escape(uri) + "\",\"range\":" +
           lsp_range_json(src, start, end) + "}";
}

bool is_ident_name(const std::string& s) {
    if (s.empty()) return false;
    auto first = [](char c) {
        return std::isalpha(static_cast<unsigned char>(c)) || c == '_';
    };
    if (!first(s[0])) return false;
    for (char c : s) {
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_') return false;
    }
    return true;
}

struct LspDocument {
    std::string uri;
    std::string path;
    std::string text;
};

std::string canonical_lsp_path(const std::string& path) {
    std::error_code ec;
    fs::path canon = fs::weakly_canonical(fs::path(path), ec);
    if (!ec) return canon.string();
    fs::path abs = fs::absolute(fs::path(path), ec);
    return ec ? path : abs.string();
}

std::string path_to_file_uri(const std::string& path) {
    return "file://" + path;
}

std::vector<std::string> scan_use_module_paths(const std::string& text) {
    std::vector<std::string> out;
    SourceFile sf("<lsp>", text);
    Diagnostics diags;
    Lexer lexer(sf, diags);
    auto tokens = lexer.tokenize();
    int depth = 0;
    for (size_t i = 0; i < tokens.size(); ++i) {
        if (tokens[i].kind == TokenKind::LBrace) { ++depth; continue; }
        if (tokens[i].kind == TokenKind::RBrace) { if (depth > 0) --depth; continue; }
        if (tokens[i].kind != TokenKind::KwUse || depth != 0) continue;
        size_t j = i + 1;
        if (j >= tokens.size() || tokens[j].kind != TokenKind::Ident) continue;
        std::string path(sf.slice(tokens[j].span));
        ++j;
        while (j < tokens.size() && tokens[j].kind == TokenKind::Dot) {
            ++j;
            if (j >= tokens.size()) break;
            if (tokens[j].kind == TokenKind::LBrace) break;
            if (tokens[j].kind != TokenKind::Ident) break;
            path += ".";
            path += sf.slice(tokens[j].span);
            ++j;
        }
        out.push_back(path);
    }
    return out;
}

} // namespace

// ---------- Public APIs ----------

uint64_t hash_bytes(const std::string& data) {
    uint64_t h = 14695981039346656037ULL;
    for (unsigned char c : data) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    return h;
}

std::string hash_hex(uint64_t h) {
    std::ostringstream ss;
    ss << std::hex << std::setw(16) << std::setfill('0') << h;
    return ss.str();
}

namespace {

struct RawDependency {
    std::string name;
    std::string path;
    std::string version;
};

std::string strip_toml_comment(const std::string& s);
std::string unquote_toml_string(const std::string& s);

struct SemVer {
    uint64_t major = 0;
    uint64_t minor = 0;
    uint64_t patch = 0;
};

bool parse_semver(const std::string& raw, SemVer& out) {
    std::string s = trim(raw);
    if (s.empty()) return false;
    std::vector<std::string> parts;
    size_t start = 0;
    for (size_t i = 0; i <= s.size(); ++i) {
        if (i == s.size() || s[i] == '.') {
            parts.push_back(s.substr(start, i - start));
            start = i + 1;
        }
    }
    if (parts.size() != 3) return false;
    uint64_t nums[3] = {0, 0, 0};
    for (size_t i = 0; i < 3; ++i) {
        const std::string& p = parts[i];
        if (p.empty()) return false;
        uint64_t val = 0;
        for (char c : p) {
            if (!std::isdigit(static_cast<unsigned char>(c))) return false;
            const uint64_t digit = static_cast<uint64_t>(c - '0');
            if (val > (std::numeric_limits<uint64_t>::max() - digit) / 10) return false;
            val = val * 10 + digit;
        }
        nums[i] = val;
    }
    out = SemVer{nums[0], nums[1], nums[2]};
    return true;
}

int compare_semver(const SemVer& a, const SemVer& b) {
    if (a.major != b.major) return a.major < b.major ? -1 : 1;
    if (a.minor != b.minor) return a.minor < b.minor ? -1 : 1;
    if (a.patch != b.patch) return a.patch < b.patch ? -1 : 1;
    return 0;
}

enum class ConstraintOp {
    Eq,
    Gt,
    Gte,
    Lt,
    Lte,
    Caret,
    Tilde,
};

struct VersionTerm {
    ConstraintOp op = ConstraintOp::Eq;
    SemVer version;
};

struct VersionConstraint {
    std::vector<VersionTerm> terms;
};

bool parse_version_constraint(const std::string& raw, VersionConstraint& out, std::string& error) {
    out = VersionConstraint{};
    std::string s = trim(raw);
    if (s.empty() || s == "*") return true;
    size_t start = 0;
    for (size_t i = 0; i <= s.size(); ++i) {
        if (i != s.size() && s[i] != ',') continue;
        std::string term = trim(s.substr(start, i - start));
        start = i + 1;
        if (term.empty()) {
            error = "empty term in version constraint '" + raw + "'";
            return false;
        }
        ConstraintOp op = ConstraintOp::Eq;
        std::string v = term;
        if (term.rfind(">=", 0) == 0) {
            op = ConstraintOp::Gte;
            v = trim(term.substr(2));
        } else if (term.rfind("<=", 0) == 0) {
            op = ConstraintOp::Lte;
            v = trim(term.substr(2));
        } else if (term.rfind("^", 0) == 0) {
            op = ConstraintOp::Caret;
            v = trim(term.substr(1));
        } else if (term.rfind("~", 0) == 0) {
            op = ConstraintOp::Tilde;
            v = trim(term.substr(1));
        } else if (term.rfind(">", 0) == 0) {
            op = ConstraintOp::Gt;
            v = trim(term.substr(1));
        } else if (term.rfind("<", 0) == 0) {
            op = ConstraintOp::Lt;
            v = trim(term.substr(1));
        } else if (term.rfind("=", 0) == 0) {
            op = ConstraintOp::Eq;
            v = trim(term.substr(1));
        }
        if (v == "*" && op == ConstraintOp::Eq) continue;
        SemVer sv;
        if (!parse_semver(v, sv)) {
            error = "invalid version '" + v + "' in constraint '" + raw + "'";
            return false;
        }
        out.terms.push_back(VersionTerm{op, sv});
    }
    return true;
}

bool version_satisfies(const SemVer& v, const VersionConstraint& c) {
    for (const VersionTerm& t : c.terms) {
        if (t.op == ConstraintOp::Eq) {
            if (compare_semver(v, t.version) != 0) return false;
        } else if (t.op == ConstraintOp::Gt) {
            if (compare_semver(v, t.version) <= 0) return false;
        } else if (t.op == ConstraintOp::Gte) {
            if (compare_semver(v, t.version) < 0) return false;
        } else if (t.op == ConstraintOp::Lt) {
            if (compare_semver(v, t.version) >= 0) return false;
        } else if (t.op == ConstraintOp::Lte) {
            if (compare_semver(v, t.version) > 0) return false;
        } else if (t.op == ConstraintOp::Caret) {
            if (compare_semver(v, t.version) < 0) return false;
            SemVer upper;
            if (t.version.major > 0) upper = SemVer{t.version.major + 1, 0, 0};
            else if (t.version.minor > 0) upper = SemVer{0, t.version.minor + 1, 0};
            else upper = SemVer{0, 0, t.version.patch + 1};
            if (compare_semver(v, upper) >= 0) return false;
        } else if (t.op == ConstraintOp::Tilde) {
            if (compare_semver(v, t.version) < 0) return false;
            SemVer upper{t.version.major, t.version.minor + 1, 0};
            if (compare_semver(v, upper) >= 0) return false;
        }
    }
    return true;
}

struct LockEntry {
    std::string name;
    std::string version;
    std::string source;
    std::string checksum;
};

std::string registry_root() {
    const char* env = std::getenv("RIME_REGISTRY");
    if (env && *env) return env;
    const char* xdg = std::getenv("XDG_CACHE_HOME");
    if (xdg && *xdg) return (fs::path(xdg) / "rime" / "registry").string();
    const char* home = std::getenv("HOME");
    if (!home || !*home) home = std::getenv("USERPROFILE");
    if (home && *home) return (fs::path(home) / ".cache" / "rime" / "registry").string();
    return "rime-registry";
}

std::string package_checksum(const fs::path& dir) {
    std::vector<std::pair<std::string, fs::path>> files;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code fec;
        if (!it->is_regular_file(fec)) continue;
        fs::path rel = fs::relative(it->path(), dir, fec);
        files.emplace_back(fec ? it->path().filename().string() : rel.generic_string(), it->path());
    }
    std::sort(files.begin(), files.end());
    std::string blob;
    for (const auto& f : files) {
        std::string content;
        if (!read_file_str(f.second.string(), content)) continue;
        blob += f.first;
        blob.push_back('\0');
        blob += content;
        blob.push_back('\0');
    }
    return "fnv1a64:" + hash_hex(hash_bytes(blob));
}

bool copy_package_files(const fs::path& src_dir, const fs::path& dst_dir, std::string& error) {
    std::error_code ec;
    fs::create_directories(dst_dir, ec);
    if (ec) {
        error = "could not create package directory '" + dst_dir.string() + "': " + ec.message();
        return false;
    }
    for (fs::recursive_directory_iterator it(src_dir, fs::directory_options::skip_permission_denied, ec), end;
         !ec && it != end; it.increment(ec)) {
        std::error_code e2;
        if (it->is_directory(e2)) {
            const std::string name = it->path().filename().string();
            if (name == ".git" || name == "target" || name == "build" || name == "node_modules") {
                it.disable_recursion_pending();
            }
            continue;
        }
        if (!it->is_regular_file(e2)) continue;
        fs::path rel = fs::relative(it->path(), src_dir, e2);
        if (e2 || rel.empty()) continue;
        if (rel == "rime.lock") continue;
        fs::path dst = dst_dir / rel;
        fs::create_directories(dst.parent_path(), e2);
        if (e2) {
            error = "could not create directory '" + dst.parent_path().string() + "': " + e2.message();
            return false;
        }
        fs::copy_file(it->path(), dst, fs::copy_options::overwrite_existing, e2);
        if (e2) {
            error = "could not copy '" + it->path().string() + "': " + e2.message();
            return false;
        }
    }
    if (ec) {
        error = "could not read package directory '" + src_dir.string() + "': " + ec.message();
        return false;
    }
    return true;
}

bool read_lockfile(const fs::path& lock_path, std::map<std::string, LockEntry>& out,
                    std::string& error) {
    std::error_code ec;
    if (!fs::is_regular_file(lock_path, ec)) return true;
    std::string text;
    if (!read_file_str(lock_path.string(), text)) {
        error = "could not read lockfile '" + lock_path.string() + "'";
        return false;
    }
    std::istringstream iss(text);
    std::string section;
    std::string line;
    while (std::getline(iss, line)) {
        std::string t = trim(line);
        if (t.empty() || t[0] == '#') continue;
        if (t.front() == '[' && t.back() == ']') {
            std::string name = trim(t.substr(1, t.size() - 2));
            if (name.rfind("package.", 0) == 0) {
                section = name.substr(8);
                out[section].name = section;
            } else {
                section.clear();
            }
            continue;
        }
        if (section.empty()) continue;
        size_t eq = t.find('=');
        if (eq == std::string::npos) {
            error = "malformed line in lockfile '" + lock_path.string() + "': '" + t + "'";
            return false;
        }
        std::string k = trim(t.substr(0, eq));
        std::string v = unquote_toml_string(strip_toml_comment(t.substr(eq + 1)));
        if (k == "version") out[section].version = v;
        else if (k == "source") out[section].source = v;
        else if (k == "checksum") out[section].checksum = v;
    }
    return true;
}

bool is_registry_url(const std::string& root) {
    return root.rfind("http://", 0) == 0 || root.rfind("https://", 0) == 0;
}

std::string registry_cache_root() {
    const char* env = std::getenv("RIME_REGISTRY_CACHE");
    if (env && *env) return env;
    const char* build_cache = std::getenv("RIME_CACHE_DIR");
    if (build_cache && *build_cache) return (fs::path(build_cache) / "registry").string();
    const char* xdg = std::getenv("XDG_CACHE_HOME");
    if (xdg && *xdg) return (fs::path(xdg) / "rime" / "registry").string();
    const char* home = std::getenv("HOME");
    if (!home || !*home) home = std::getenv("USERPROFILE");
    if (home && *home) return (fs::path(home) / ".cache" / "rime" / "registry").string();
    return "rime-registry-cache";
}

std::string quote_shell_arg(const std::string& s) {
    std::string out = "'";
    for (char c : s) {
        if (c == '\'') out += "'\\''";
        else out.push_back(c);
    }
    out.push_back('\'');
    return out;
}

bool fetch_url(const std::string& url, const fs::path& out_path) {
    std::string cmd = "curl -fsSL --retry 2 " + quote_shell_arg(url) + " -o " +
                      quote_shell_arg(out_path.string()) + " 2>/dev/null";
    return std::system(cmd.c_str()) == 0 && fs::is_regular_file(out_path);
}

bool extract_tarball(const fs::path& tarball, const fs::path& dest) {
    std::error_code ec;
    fs::remove_all(dest, ec);
    fs::create_directories(dest, ec);
    if (ec) return false;
    std::string cmd = "tar -xzf " + quote_shell_arg(tarball.string()) + " -C " +
                      quote_shell_arg(dest.string()) + " 2>/dev/null";
    return std::system(cmd.c_str()) == 0;
}

// Fetches a package from a static HTTP(S) registry:
//   <root>/<name>/index              newline-separated versions
//   <root>/<name>/<version>.tar.gz   package archive (rime.toml at root or one top-level dir)
bool prepare_remote_registry_package(const std::string& root, const std::string& name,
                                      const VersionConstraint& constraint,
                                      const std::string& constraint_text,
                                      const LockEntry* locked, fs::path& out_dir,
                                      std::string& out_version, std::string& error) {
    fs::path cache = fs::path(registry_cache_root()) / name;
    std::error_code ec;
    fs::create_directories(cache, ec);
    if (ec) {
        error = "could not create registry cache '" + cache.string() + "'";
        return false;
    }
    std::string locked_version;
    if (locked && locked->source == "registry") {
        SemVer lv;
        if (parse_semver(locked->version, lv) && version_satisfies(lv, constraint)) {
            fs::path locked_dir = cache / locked->version;
            if (fs::is_regular_file(locked_dir / "rime.toml", ec)) {
                out_dir = locked_dir;
                out_version = locked->version;
                return true;
            }
            locked_version = locked->version;
        }
    }
    std::string target_version = locked_version;
    if (target_version.empty()) {
        fs::path index_path = cache / ".index.tmp";
        std::string index_url = root + "/" + name + "/index";
        if (!fetch_url(index_url, index_path)) {
            error = "could not fetch registry index '" + index_url + "'";
            return false;
        }
        std::string index_text;
        if (!read_file_str(index_path.string(), index_text)) {
            error = "could not read registry index '" + index_url + "'";
            return false;
        }
        fs::remove(index_path, ec);
        bool found = false;
        SemVer best;
        std::string best_str;
        std::istringstream iss(index_text);
        std::string line;
        while (std::getline(iss, line)) {
            std::string v = trim(strip_toml_comment(line));
            if (v.empty()) continue;
            SemVer sv;
            if (!parse_semver(v, sv)) continue;
            if (!version_satisfies(sv, constraint)) continue;
            if (!found || compare_semver(sv, best) > 0) {
                found = true;
                best = sv;
                best_str = v;
            }
        }
        if (!found) {
            std::string req = constraint_text.empty() ? "*" : constraint_text;
            error = "no version of dependency '" + name + "' in registry '" + root +
                    "' satisfies '" + req + "'";
            return false;
        }
        target_version = best_str;
    }
    fs::path package_dir = cache / target_version;
    if (!fs::is_regular_file(package_dir / "rime.toml", ec)) {
        std::string url = root + "/" + name + "/" + target_version + ".tar.gz";
        fs::path tarball = cache / ("." + target_version + ".tar.gz");
        if (!fetch_url(url, tarball)) {
            error = "could not fetch registry package '" + url + "'";
            return false;
        }
        fs::path staging = cache / ("." + target_version + ".extract");
        if (!extract_tarball(tarball, staging)) {
            fs::remove(tarball, ec);
            fs::remove_all(staging, ec);
            error = "could not extract registry package '" + url + "' (requires tar)";
            return false;
        }
        fs::path package_root = staging;
        if (!fs::is_regular_file(package_root / "rime.toml", ec)) {
            bool found_sub = false;
            fs::path sub;
            std::error_code it_ec;
            for (fs::directory_iterator it(staging, it_ec), end; !it_ec && it != end; it.increment(it_ec)) {
                std::error_code fec;
                if (it->is_directory(fec) && fs::is_regular_file(it->path() / "rime.toml", fec)) {
                    if (found_sub) {
                        found_sub = false;
                        break;
                    }
                    found_sub = true;
                    sub = it->path();
                }
            }
            if (!found_sub) {
                fs::remove(tarball, ec);
                fs::remove_all(staging, ec);
                error = "registry package '" + url + "' has no rime.toml";
                return false;
            }
            package_root = sub;
        }
        fs::remove_all(package_dir, ec);
        fs::rename(package_root, package_dir, ec);
        if (ec) {
            error = "could not install registry package into '" + package_dir.string() + "': " + ec.message();
            fs::remove(tarball, ec);
            fs::remove_all(staging, ec);
            return false;
        }
        fs::remove_all(staging, ec);
        fs::remove(tarball, ec);
    }
    out_dir = package_dir;
    out_version = target_version;
    return true;
}

bool write_lockfile(const fs::path& lock_path, const std::vector<ManifestDependency>& deps,
                     std::string& error) {
    std::error_code ec;
    if (deps.empty() && !fs::is_regular_file(lock_path, ec)) return true;
    std::vector<const ManifestDependency*> sorted;
    sorted.reserve(deps.size());
    for (const ManifestDependency& d : deps) sorted.push_back(&d);
    std::sort(sorted.begin(), sorted.end(), [](const ManifestDependency* a, const ManifestDependency* b) {
        return a->name < b->name;
    });
    std::ostringstream oss;
    oss << "# Generated by rime. Do not edit manually.\n";
    oss << "lock_version = 1\n";
    for (const ManifestDependency* d : sorted) {
        oss << "\n[package." << d->name << "]\n";
        oss << "version = \"" << d->version << "\"\n";
        oss << "source = \"" << d->source << "\"\n";
        if (!d->checksum.empty()) oss << "checksum = \"" << d->checksum << "\"\n";
    }
    std::string content = oss.str();
    std::string existing;
    if (read_file_str(lock_path.string(), existing) && existing == content) return true;
    if (!write_file_str(lock_path.string(), content)) {
        error = "could not write lockfile '" + lock_path.string() + "'";
        return false;
    }
    return true;
}

std::string strip_toml_comment(const std::string& s) {
    bool quoted = false;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '"') quoted = !quoted;
        else if (s[i] == '#' && !quoted) return s.substr(0, i);
    }
    return s;
}

std::string unquote_toml_string(const std::string& s) {
    std::string t = trim(s);
    if (t.size() >= 2 && t.front() == '"' && t.back() == '"') {
        return t.substr(1, t.size() - 2);
    }
    return t;
}

std::vector<std::string> split_inline_table(const std::string& body) {
    std::vector<std::string> parts;
    bool quoted = false;
    size_t start = 0;
    for (size_t i = 0; i < body.size(); ++i) {
        if (body[i] == '"') quoted = !quoted;
        if (body[i] == ',' && !quoted) {
            parts.push_back(body.substr(start, i - start));
            start = i + 1;
        }
    }
    if (start <= body.size()) parts.push_back(body.substr(start));
    return parts;
}

bool parse_dependency_value(const std::string& name, const std::string& raw,
                             RawDependency& out, std::string& error) {
    out.name = name;
    std::string value = trim(strip_toml_comment(raw));
    if (value.empty()) {
        error = "dependency '" + name + "' has an empty value";
        return false;
    }
    if (value.front() == '{') {
        if (value.back() != '}') {
            error = "dependency '" + name + "' has an unterminated inline table";
            return false;
        }
        std::string body = value.substr(1, value.size() - 2);
        for (const std::string& part : split_inline_table(body)) {
            std::string piece = trim(part);
            if (piece.empty()) continue;
            size_t eq = piece.find('=');
            if (eq == std::string::npos) {
                error = "dependency '" + name + "' has malformed inline table entry '" + piece + "'";
                return false;
            }
            std::string key = trim(piece.substr(0, eq));
            std::string val = unquote_toml_string(piece.substr(eq + 1));
            if (key == "path") {
                out.path = val;
            } else if (key == "version") {
                out.version = val;
            } else {
                error = "dependency '" + name + "' has unsupported key '" + key +
                        "' (supported keys: 'path', 'version')";
                return false;
            }
        }
        if (out.path.empty() && out.version.empty()) {
            error = "dependency '" + name + "' must specify a 'path' or 'version'";
            return false;
        }
        return true;
    }
    out.path = unquote_toml_string(value);
    if (out.path.empty()) {
        error = "dependency '" + name + "' has an empty path";
        return false;
    }
    return true;
}

bool parse_manifest_text(const std::string& text, Manifest& out,
                          std::vector<RawDependency>& raw_deps, std::string& error) {
    std::istringstream iss(text);
    std::string section;
    std::string line;
    std::map<std::string, size_t> dep_index;
    auto dep_for = [&](const std::string& name) -> RawDependency& {
        auto it = dep_index.find(name);
        if (it != dep_index.end()) return raw_deps[it->second];
        dep_index[name] = raw_deps.size();
        raw_deps.push_back(RawDependency{name, "", ""});
        return raw_deps.back();
    };
    while (std::getline(iss, line)) {
        std::string t = trim(line);
        if (t.empty() || t[0] == '#') continue;
        if (t.front() == '[' && t.back() == ']') {
            section = trim(t.substr(1, t.size() - 2));
            continue;
        }
        size_t eq = t.find('=');
        if (eq == std::string::npos) continue;
        std::string k = trim(t.substr(0, eq));
        std::string raw_val = t.substr(eq + 1);
        if (section == "package") {
            std::string v = unquote_toml_string(strip_toml_comment(raw_val));
            if (k == "name") out.name = v;
            else if (k == "version") out.version = v;
            else if (k == "entry") out.entry = v;
        } else if (section == "build") {
            std::string v = unquote_toml_string(strip_toml_comment(raw_val));
            if (k == "profile") out.profile = v;
        } else if (section == "dependencies") {
            RawDependency parsed;
            if (!parse_dependency_value(k, raw_val, parsed, error)) return false;
            RawDependency& dest = dep_for(k);
            dest.path = parsed.path;
            dest.version = parsed.version;
        } else if (section.rfind("dependencies.", 0) == 0) {
            std::string dep_name = trim(section.substr(13));
            if (dep_name.empty()) continue;
            std::string v = unquote_toml_string(strip_toml_comment(raw_val));
            if (k == "path") dep_for(dep_name).path = v;
            else if (k == "version") dep_for(dep_name).version = v;
            else {
                error = "dependency '" + dep_name + "' has unsupported key '" + k +
                        "' (supported keys: 'path', 'version')";
                return false;
            }
        }
    }
    for (const auto& dep : raw_deps) {
        if (dep.path.empty() && dep.version.empty()) {
            error = "dependency '" + dep.name + "' must specify a 'path' or 'version'";
            return false;
        }
    }
    return true;
}

bool parse_manifest_file(const fs::path& mpath, Manifest& out,
                          std::vector<RawDependency>& raw_deps, std::string& error) {
    std::string text;
    if (!read_file_str(mpath.string(), text)) {
        error = "could not find '" + mpath.string() + "'";
        return false;
    }
    out.found = true;
    out.dir = mpath.has_parent_path() ? mpath.parent_path().string() : ".";
    return parse_manifest_text(text, out, raw_deps, error);
}

std::string canonical_dir(const fs::path& p) {
    std::error_code ec;
    fs::path canon = fs::weakly_canonical(p, ec);
    return ec ? fs::absolute(p, ec).string() : canon.string();
}

} // namespace

std::string combine_constraint_text(const std::vector<std::string>& parts) {
    std::vector<std::string> unique;
    for (const auto& part : parts) {
        if (part.empty()) continue;
        if (std::find(unique.begin(), unique.end(), part) == unique.end()) unique.push_back(part);
    }
    std::string out;
    for (size_t i = 0; i < unique.size(); ++i) {
        if (i > 0) out += ", ";
        out += unique[i];
    }
    return out;
}

std::string constraint_display(const std::string& constraint) {
    return constraint.empty() ? "*" : constraint;
}

bool unify_manifest_constraints(const std::vector<RawDependency>& root_deps,
                                 const fs::path& root_base,
                                 const std::map<std::string, LockEntry>& lock,
                                 std::map<std::string, std::string>& combined_out,
                                 std::string& error) {
    struct PendingDep {
        RawDependency raw;
        fs::path base_dir;
    };
    std::map<std::string, std::vector<std::string>> constraints;
    std::map<std::string, fs::path> path_choices;
    std::set<std::string> expanded;
    std::vector<PendingDep> pending;
    for (const auto& raw : root_deps) pending.push_back({raw, root_base});

    while (!pending.empty()) {
        for (const auto& item : pending) {
            const RawDependency& raw = item.raw;
            VersionConstraint parsed;
            std::string perr;
            if (!parse_version_constraint(raw.version, parsed, perr)) {
                error = "dependency '" + raw.name + "' has invalid version constraint '" +
                        raw.version + "': " + perr;
                return false;
            }
            constraints[raw.name].push_back(raw.version);
            if (!raw.path.empty()) {
                fs::path dep_dir = fs::path(raw.path);
                if (dep_dir.is_relative()) dep_dir = item.base_dir / dep_dir;
                std::error_code ec;
                if (!fs::is_directory(dep_dir, ec)) {
                    error = "dependency '" + raw.name + "' path '" + raw.path +
                            "' is not a directory";
                    return false;
                }
                std::string canon = canonical_dir(dep_dir);
                auto pit = path_choices.find(raw.name);
                if (pit != path_choices.end() && pit->second.string() != canon) {
                    error = "duplicate dependency name '" + raw.name + "' (resolves to both '" +
                            pit->second.string() + "' and '" + canon + "')";
                    return false;
                }
                path_choices[raw.name] = fs::path(canon);
            } else {
                auto mit = path_choices.find(raw.name);
                if (mit != path_choices.end()) {
                    error = "dependency '" + raw.name +
                            "' is requested both as a path dependency and from a registry";
                    return false;
                }
            }
        }
        pending.clear();

        for (const auto& kv : constraints) {
            const std::string& name = kv.first;
            const std::string combined = combine_constraint_text(kv.second);
            const std::string display = constraint_display(combined);
            VersionConstraint constraint;
            std::string cerr;
            if (!parse_version_constraint(combined, constraint, cerr)) {
                error = "dependency '" + name + "' has invalid version constraint '" + combined +
                        "': " + cerr;
                return false;
            }
            fs::path dep_dir;
            std::string source;
            std::string resolved_version;
            auto pit = path_choices.find(name);
            if (pit != path_choices.end()) {
                source = "path";
                dep_dir = pit->second;
            } else {
                source = "registry";
                const std::string root = registry_root();
                auto lock_it = lock.find(name);
                const LockEntry* locked = lock_it == lock.end() ? nullptr : &lock_it->second;
                if (is_registry_url(root)) {
                    if (!prepare_remote_registry_package(root, name, constraint, display, locked,
                                                         dep_dir, resolved_version, error)) {
                        return false;
                    }
                } else {
                    fs::path pkg_root = fs::path(root) / name;
                    std::error_code ec;
                    if (!fs::is_directory(pkg_root, ec)) {
                        error = "dependency '" + name + "' not found in registry '" + root + "'";
                        return false;
                    }
                    std::string candidate_version;
                    if (locked && locked->source == "registry") {
                        SemVer lv;
                        if (parse_semver(locked->version, lv) && version_satisfies(lv, constraint)) {
                            fs::path locked_dir = pkg_root / locked->version;
                            if (fs::is_directory(locked_dir, ec)) {
                                candidate_version = locked->version;
                            } else {
                                error = "locked version '" + locked->version + "' of dependency '" +
                                        name + "' not found in registry '" + root + "'";
                                return false;
                            }
                        }
                    }
                    if (candidate_version.empty()) {
                        bool found = false;
                        SemVer best;
                        std::string best_str;
                        for (fs::directory_iterator it(pkg_root, ec), end; !ec && it != end; it.increment(ec)) {
                            if (!it->is_directory(ec)) continue;
                            std::string vname = it->path().filename().string();
                            SemVer sv;
                            if (!parse_semver(vname, sv)) continue;
                            if (!version_satisfies(sv, constraint)) continue;
                            if (!found || compare_semver(sv, best) > 0) {
                                found = true;
                                best = sv;
                                best_str = vname;
                            }
                        }
                        if (!found) {
                            error = "no version of dependency '" + name + "' in registry '" +
                                    root + "' satisfies '" + display + "'";
                            return false;
                        }
                        candidate_version = best_str;
                    }
                    dep_dir = pkg_root / candidate_version;
                    resolved_version = candidate_version;
                }
            }
            const std::string canon = canonical_dir(dep_dir);
            fs::path dep_manifest_path = fs::path(canon) / "rime.toml";
            std::error_code ec;
            if (!fs::is_regular_file(dep_manifest_path, ec)) {
                if (source == "registry") {
                    error = "dependency '" + name + "' not found in registry '" + registry_root() + "'";
                } else {
                    error = "dependency '" + name + "' has no rime.toml in '" + canon + "'";
                }
                return false;
            }
            Manifest dep_manifest;
            std::vector<RawDependency> dep_raw;
            if (!parse_manifest_file(dep_manifest_path, dep_manifest, dep_raw, error)) return false;
            SemVer dep_semver;
            if (!parse_semver(dep_manifest.version, dep_semver)) {
                error = "dependency '" + name + "' has invalid version '" + dep_manifest.version + "'";
                return false;
            }
            if (source == "registry" && dep_manifest.version != resolved_version) {
                error = "registry package '" + name + "' at version '" + resolved_version +
                        "' declares version '" + dep_manifest.version + "'";
                return false;
            }
            if (!version_satisfies(dep_semver, constraint)) {
                error = "dependency '" + name + "' version '" + dep_manifest.version +
                        "' does not satisfy '" + display + "'";
                return false;
            }
            const std::string key = source + ":" + canon + ":" + dep_manifest.version;
            if (expanded.insert(key).second) {
                for (const auto& dep : dep_raw) pending.push_back({dep, fs::path(canon)});
            }
        }
    }

    for (const auto& kv : constraints) {
        combined_out[kv.first] = combine_constraint_text(kv.second);
    }
    return true;
}

bool load_manifest(const std::string& dir_or_file, Manifest& out, std::string& error) {
    fs::path p(dir_or_file);
    fs::path mpath;
    if (fs::is_directory(p)) {
        mpath = p / "rime.toml";
        out.dir = p.string();
    } else if (p.filename() == "rime.toml") {
        mpath = p;
        out.dir = p.has_parent_path() ? p.parent_path().string() : ".";
    } else {
        out.found = false;
        return true;
    }

    std::vector<RawDependency> raw_deps;
    if (!parse_manifest_file(mpath, out, raw_deps, error)) return false;
    out.dependencies.clear();

    fs::path lock_path = mpath.parent_path() / "rime.lock";
    std::map<std::string, LockEntry> lock;
    if (!read_lockfile(lock_path, lock, error)) return false;

    const fs::path root_base = fs::absolute(mpath.parent_path());
    std::map<std::string, std::string> unified_constraints;
    if (!unify_manifest_constraints(raw_deps, root_base, lock, unified_constraints, error)) {
        return false;
    }

    std::set<std::string> active;
    active.insert(canonical_dir(mpath.parent_path()));
    std::map<std::string, std::string> seen;

    std::function<bool(const std::vector<RawDependency>&, const fs::path&, std::string&)> resolve_deps =
        [&](const std::vector<RawDependency>& deps, const fs::path& base_dir, std::string& err) -> bool {
            for (const RawDependency& raw : deps) {
                const std::string effective_constraint =
                    unified_constraints.count(raw.name) ? unified_constraints.at(raw.name) : raw.version;
                VersionConstraint constraint;
                if (!parse_version_constraint(effective_constraint, constraint, err)) {
                    err = "dependency '" + raw.name + "' has invalid version constraint '" + raw.version + "': " + err;
                    return false;
                }
                fs::path dep_dir;
                std::string source;
                std::string resolved_version;
                if (!raw.path.empty()) {
                    source = "path";
                    dep_dir = fs::path(raw.path);
                    if (dep_dir.is_relative()) dep_dir = base_dir / dep_dir;
                    std::error_code ec;
                    if (!fs::is_directory(dep_dir, ec)) {
                        err = "dependency '" + raw.name + "' path '" + raw.path + "' is not a directory";
                        return false;
                    }
                } else {
                    source = "registry";
                    std::string root = registry_root();
                    auto lock_it = lock.find(raw.name);
                    const LockEntry* locked = lock_it == lock.end() ? nullptr : &lock_it->second;
                    if (is_registry_url(root)) {
                        if (!prepare_remote_registry_package(root, raw.name, constraint, effective_constraint,
                                                             locked, dep_dir, resolved_version, err)) {
                            return false;
                        }
                    } else {
                        fs::path pkg_root = fs::path(root) / raw.name;
                        std::error_code ec;
                        if (!fs::is_directory(pkg_root, ec)) {
                            err = "dependency '" + raw.name + "' not found in registry '" + root + "'";
                            return false;
                        }
                        std::string candidate_version;
                        if (locked && locked->source == "registry") {
                            SemVer lv;
                            if (parse_semver(locked->version, lv) && version_satisfies(lv, constraint)) {
                                fs::path locked_dir = pkg_root / locked->version;
                                if (fs::is_directory(locked_dir, ec)) {
                                    candidate_version = locked->version;
                                } else {
                                    err = "locked version '" + locked->version + "' of dependency '" +
                                          raw.name + "' not found in registry '" + root + "'";
                                    return false;
                                }
                            }
                        }
                        if (candidate_version.empty()) {
                            bool found = false;
                            SemVer best;
                            std::string best_str;
                            for (fs::directory_iterator it(pkg_root, ec), end; !ec && it != end; it.increment(ec)) {
                                if (!it->is_directory(ec)) continue;
                                std::string vname = it->path().filename().string();
                                SemVer sv;
                                if (!parse_semver(vname, sv)) continue;
                                if (!version_satisfies(sv, constraint)) continue;
                                if (!found || compare_semver(sv, best) > 0) {
                                    found = true;
                                    best = sv;
                                    best_str = vname;
                                }
                            }
                            if (!found) {
                                const std::string req = constraint_display(effective_constraint);
                                err = "no version of dependency '" + raw.name + "' in registry '" +
                                      root + "' satisfies '" + req + "'";
                                return false;
                            }
                            candidate_version = best_str;
                        }
                        dep_dir = pkg_root / candidate_version;
                        resolved_version = candidate_version;
                    }
                }
                std::string canon = canonical_dir(dep_dir);
                if (active.count(canon)) {
                    err = "dependency cycle detected at '" + canon + "'";
                    return false;
                }
                fs::path dep_manifest_path = fs::path(canon) / "rime.toml";
                std::error_code ec;
                if (!fs::is_regular_file(dep_manifest_path, ec)) {
                    err = "dependency '" + raw.name + "' has no rime.toml in '" + canon + "'";
                    return false;
                }
                Manifest dep_manifest;
                std::vector<RawDependency> dep_raw;
                if (!parse_manifest_file(dep_manifest_path, dep_manifest, dep_raw, err)) return false;
                if (source == "registry" || !effective_constraint.empty()) {
                    SemVer dep_semver;
                    if (!parse_semver(dep_manifest.version, dep_semver)) {
                        err = "dependency '" + raw.name + "' has invalid version '" + dep_manifest.version + "'";
                        return false;
                    }
                    if (source == "registry" && dep_manifest.version != resolved_version) {
                        err = "registry package '" + raw.name + "' at version '" + resolved_version +
                              "' declares version '" + dep_manifest.version + "'";
                        return false;
                    }
                    if (!version_satisfies(dep_semver, constraint)) {
                        err = "dependency '" + raw.name + "' version '" + dep_manifest.version +
                              "' does not satisfy '" + effective_constraint + "'";
                        return false;
                    }
                }
                fs::path entry_path = fs::path(canon) / dep_manifest.entry;
                if (!fs::is_regular_file(entry_path, ec)) {
                    err = "dependency '" + raw.name + "' entry '" + dep_manifest.entry +
                          "' not found in '" + canon + "'";
                    return false;
                }
                auto prev = seen.find(raw.name);
                if (prev != seen.end()) {
                    if (prev->second == canon) continue;
                    err = "duplicate dependency name '" + raw.name + "' (resolves to both '" +
                          prev->second + "' and '" + canon + "')";
                    return false;
                }
                ManifestDependency md;
                md.name = raw.name;
                md.path = canon;
                md.entry = dep_manifest.entry;
                md.version = dep_manifest.version;
                md.constraint = effective_constraint;
                md.source = source;
                if (source == "registry") {
                    md.checksum = package_checksum(dep_dir);
                    auto lock_it = lock.find(raw.name);
                    if (lock_it != lock.end() && lock_it->second.source == "registry" &&
                        lock_it->second.version == md.version && !lock_it->second.checksum.empty() &&
                        lock_it->second.checksum != md.checksum) {
                        err = "checksum mismatch for dependency '" + raw.name + "' version '" + md.version + "'";
                        return false;
                    }
                }
                seen[raw.name] = canon;
                out.dependencies.push_back(std::move(md));
                active.insert(canon);
                bool ok = resolve_deps(dep_raw, fs::path(canon), err);
                active.erase(canon);
                if (!ok) return false;
            }
            return true;
        };

    if (!resolve_deps(raw_deps, root_base, error)) return false;
    if (!write_lockfile(lock_path, out.dependencies, error)) return false;
    return true;
}

int cmd_publish(const std::string& dir, const std::string& registry_override,
                 const std::string& token_override) {
    Manifest manifest;
    std::string err;
    if (!load_manifest(dir, manifest, err)) {
        std::cerr << "error: " << err << "\n";
        return 1;
    }
    if (manifest.name.empty() || manifest.name == "." || manifest.name == ".." ||
        manifest.name.find('/') != std::string::npos || manifest.name.find('\\') != std::string::npos) {
        std::cerr << "error: invalid package name '" << manifest.name << "'\n";
        return 1;
    }
    SemVer sv;
    if (!parse_semver(manifest.version, sv)) {
        std::cerr << "error: package '" << manifest.name << "' version '" << manifest.version
                  << "' is not semver (expected MAJOR.MINOR.PATCH)\n";
        return 1;
    }
    std::error_code ec;
    fs::path pkg_dir(dir);
    if (fs::is_regular_file(pkg_dir, ec)) pkg_dir = pkg_dir.parent_path();
    pkg_dir = fs::absolute(pkg_dir, ec);
    if (!fs::is_directory(pkg_dir, ec)) {
        std::cerr << "error: package directory '" << pkg_dir.string() << "' does not exist\n";
        return 1;
    }
    const std::string root = registry_override.empty() ? registry_root() : registry_override;

    if (!is_registry_url(root)) {
        fs::path dest = fs::path(root) / manifest.name / manifest.version;
        if (fs::is_directory(dest, ec)) {
            std::cerr << "error: package " << manifest.name << " " << manifest.version
                      << " already exists in registry '" << root << "'\n";
            return 1;
        }
        if (!copy_package_files(pkg_dir, dest, err)) {
            std::cerr << "error: " << err << "\n";
            return 1;
        }
        std::cout << "published " << manifest.name << " " << manifest.version << " to " << root << "\n";
        return 0;
    }

    std::string token = token_override;
    if (token.empty()) {
        const char* env = std::getenv("RIME_REGISTRY_TOKEN");
        if (env) token = env;
    }
    if (token.empty()) {
        std::cerr << "error: publishing to '" << root
                  << "' requires RIME_REGISTRY_TOKEN or --token\n";
        return 1;
    }
    if (token.find('\n') != std::string::npos || token.find('\r') != std::string::npos) {
        std::cerr << "error: registry token must be a single line\n";
        return 1;
    }

    char tmpl[] = "/tmp/rime_publish_XXXXXX";
    char* td = mkdtemp(tmpl);
    if (!td) {
        std::cerr << "error: could not create temporary directory for publishing\n";
        return 1;
    }
    fs::path tmp(td);
    auto cleanup = [&]() {
        std::error_code ce;
        fs::remove_all(tmp, ce);
    };
    fs::path staging = tmp / "pkg";
    if (!copy_package_files(pkg_dir, staging, err)) {
        std::cerr << "error: " << err << "\n";
        cleanup();
        return 1;
    }
    fs::path tarball = tmp / (manifest.version + ".tar.gz");
    std::string tar_cmd = "tar -czf " + quote_shell_arg(tarball.string()) + " -C " +
                           quote_shell_arg(staging.string()) + " .";
    if (std::system(tar_cmd.c_str()) != 0) {
        std::cerr << "error: could not create package archive\n";
        cleanup();
        return 1;
    }

    const std::string index_url = root + "/" + manifest.name + "/index";
    fs::path index_file = tmp / "index";
    std::string existing_index;
    if (fetch_url(index_url, index_file)) {
        read_file_str(index_file.string(), existing_index);
    }
    std::vector<std::string> versions;
    {
        std::istringstream iss(existing_index);
        std::string line;
        while (std::getline(iss, line)) {
            std::string v = trim(strip_toml_comment(line));
            if (!v.empty()) versions.push_back(v);
        }
    }
    if (std::find(versions.begin(), versions.end(), manifest.version) == versions.end()) {
        versions.push_back(manifest.version);
    }
    std::sort(versions.begin(), versions.end(), [](const std::string& a, const std::string& b) {
        SemVer sa, sb;
        bool oka = parse_semver(a, sa);
        bool okb = parse_semver(b, sb);
        if (oka && okb) return compare_semver(sa, sb) < 0;
        return a < b;
    });
    {
        std::ofstream idx(index_file, std::ios::binary | std::ios::trunc);
        for (const auto& v : versions) idx << v << "\n";
    }

    fs::path curl_cfg = tmp / "curl.cfg";
    {
        std::ofstream cfg(curl_cfg, std::ios::binary | std::ios::trunc);
        std::string esc;
        for (char c : token) {
            if (c == '\\' || c == '"') esc.push_back('\\');
            esc.push_back(c);
        }
        cfg << "header = \"Authorization: Bearer " << esc << "\"\n";
    }
    std::error_code perr;
    fs::permissions(curl_cfg, fs::perms::owner_read | fs::perms::owner_write,
                    fs::perm_options::replace, perr);

    auto put_file = [&](const std::string& url, const fs::path& file, const char* content_type) {
        std::string cmd = "curl -fsSL -X PUT -K " + quote_shell_arg(curl_cfg.string()) +
                           " -H " + quote_shell_arg(std::string("Content-Type: ") + content_type) +
                           " --data-binary @" + quote_shell_arg(file.string()) + " " +
                           quote_shell_arg(url);
        return std::system(cmd.c_str()) == 0;
    };
    const std::string tarball_url = root + "/" + manifest.name + "/" + manifest.version + ".tar.gz";
    if (!put_file(tarball_url, tarball, "application/gzip")) {
        std::cerr << "error: failed to upload '" << tarball_url << "'\n";
        cleanup();
        return 1;
    }
    if (!put_file(index_url, index_file, "text/plain")) {
        std::cerr << "error: failed to upload '" << index_url << "'\n";
        cleanup();
        return 1;
    }
    cleanup();
    std::cout << "published " << manifest.name << " " << manifest.version << " to " << root << "\n";
    return 0;
}

int cmd_init(const std::string& dir) {
    fs::path root(dir);
    std::error_code ec;
    fs::create_directories(root / "src", ec);
    fs::create_directories(root / "tests", ec);
    std::string pkg_name = fs::absolute(root).filename().string();
    if (pkg_name.empty()) pkg_name = "rime_app";

    std::string manifest =
        "[package]\n"
        "name = \"" + pkg_name + "\"\n"
        "version = \"0.1.0\"\n"
        "entry = \"src/main.rime\"\n"
        "\n"
        "[build]\n"
        "profile = \"debug\"\n"
        "\n"
        "# Local path dependencies:\n"
        "# [dependencies]\n"
        "# helper = { path = \"../helper\" }\n";
    std::string main_src =
        "/// Entry point for " + pkg_name + ".\n"
        "pub fn main() -> i32 {\n"
        "    println(\"hello from " + pkg_name + "\")\n"
        "    return 0\n"
        "}\n";
    std::string test_src =
        "fn test_basic_math() -> i32 {\n"
        "    if 2 + 2 == 4 {\n"
        "        return 0\n"
        "    }\n"
        "    return 1\n"
        "}\n";

    if (!write_file_str((root / "rime.toml").string(), manifest) ||
        !write_file_str((root / "src/main.rime").string(), main_src) ||
        !write_file_str((root / "tests/basic_test.rime").string(), test_src)) {
        std::cerr << "error: failed to scaffold project in '" << dir << "'\n";
        return 1;
    }
    std::cout << "initialized Rime project '" << pkg_name << "' in " << dir << "\n";
    return 0;
}

std::string format_rime_source(const std::string& source, const std::string& path) {
    SourceFile sf(path, source);
    Diagnostics diags;
    Lexer lex(sf, diags);
    auto toks = lex.tokenize();
    if (diags.has_errors()) return source; // never mangle invalid source

    // Parse the source so formatting is guided by real AST structure rather
    // than punctuation heuristics alone. If parsing fails, leave the file alone.
    Parser parser(sf, toks, diags);
    AstArena ast = parser.parse();
    if (diags.has_errors() || ast.root == kInvalidId) return source;

    std::set<uint32_t> block_opens;
    std::set<uint32_t> break_after;
    std::vector<std::pair<uint32_t, uint32_t>> lbrace_spans;
    for (const auto& tk : toks) {
        if (tk.kind == TokenKind::Eof) break;
        if (tk.kind == TokenKind::LBrace) lbrace_spans.push_back({tk.span.start, tk.span.end});
    }
    auto mark_first_lbrace = [&](Span span) {
        for (const auto& lb : lbrace_spans) {
            if (lb.first >= span.start && lb.first < span.end) {
                block_opens.insert(lb.first);
                break;
            }
        }
    };
    for (const auto& node : ast.nodes) {
        if (node.kind == NodeKind::Block) {
            block_opens.insert(node.span.start);
            for (uint32_t i = 0; i < node.list_len; ++i) {
                NodeId child = ast.node_ids[node.list_start + i];
                if (child < ast.nodes.size()) break_after.insert(ast.nodes[child].span.end);
            }
        } else if (node.kind == NodeKind::StructDecl) {
            mark_first_lbrace(node.span);
            for (uint32_t i = 0; i < node.aux_len; ++i) {
                const auto& fd = ast.fields[node.aux_start + i];
                break_after.insert(fd.span.end);
            }
        } else if (node.kind == NodeKind::EnumDecl) {
            mark_first_lbrace(node.span);
            for (uint32_t i = 0; i < node.aux_len; ++i) {
                const auto& vd = ast.variants[node.aux_start + i];
                break_after.insert(vd.span.end);
            }
        } else if (node.kind == NodeKind::TraitDecl || node.kind == NodeKind::ImplBlock ||
                   node.kind == NodeKind::MatchExpr) {
            mark_first_lbrace(node.span);
        }
    }

    std::string out;
    int indent = 0;
    auto push_indent = [&]() {
        for (int i = 0; i < indent; ++i) out += "    ";
    };

    uint32_t prev_end = 0;
    TokenKind prev_kind = TokenKind::Eof;
    bool prev_was_unary = false;
    bool at_line_start = true;
    bool pending_break = false;
    bool comma_break = false;
    int angle_depth = 0;
    std::vector<bool> angle_is_generic;
    bool in_import_brace = false;
    std::vector<bool> brace_is_block;

    for (size_t ti = 0; ti < toks.size(); ++ti) {
        const auto& tk = toks[ti];
        if (tk.kind == TokenKind::Eof) break;

        bool saw_nl = false;
        TriviaPiece tr = scan_trivia(source, prev_end, tk.span.start, saw_nl);
        bool consumed_comment = false;

        if (pending_break) {
            if (tr.is_comment && tr.same_line_as_prev && !at_line_start) {
                out += " ";
                out += tr.text;
                out += "\n";
                at_line_start = true;
                saw_nl = true;
                consumed_comment = true;
                pending_break = false;
            } else {
                if (!at_line_start) out += "\n";
                at_line_start = true;
                pending_break = false;
            }
        }

        if (tr.is_comment && !consumed_comment) {
            if (tr.same_line_as_prev && !at_line_start) {
                out += " ";
                out += tr.text;
                out += "\n";
            } else {
                if (!at_line_start) out += "\n";
                if (tr.blank_lines > 0 && !out.empty() && out.back() == '\n') {
                    // Preserve at most one blank line between top-level/blocks
                    if (out.size() >= 2 && out[out.size() - 2] != '\n') out += "\n";
                }
                std::istringstream css(tr.text);
                std::string cline;
                while (std::getline(css, cline)) {
                    if (!cline.empty()) push_indent();
                    out += cline;
                    out += "\n";
                }
                if (tr.blank_after > 0 && tk.kind != TokenKind::RBrace) out += "\n";
            }
            at_line_start = true;
            saw_nl = true;
        } else if (!tr.is_comment && saw_nl && !at_line_start) {
            out += "\n";
            if (tr.blank_lines > 0 && out.size() >= 2 && out[out.size() - 2] != '\n') {
                out += "\n";
            }
            at_line_start = true;
        } else if (consumed_comment && tr.blank_after > 0 && tk.kind != TokenKind::RBrace) {
            out += "\n";
        }

        bool closing_block = false;
        if (tk.kind == TokenKind::RBrace) {
            if (in_import_brace) {
                if (!brace_is_block.empty()) brace_is_block.pop_back();
            } else {
                closing_block = !brace_is_block.empty() && brace_is_block.back();
                if (!brace_is_block.empty()) brace_is_block.pop_back();
                if (indent > 0) --indent;
                if (!at_line_start && prev_kind != TokenKind::LBrace) {
                    out += "\n";
                    at_line_start = true;
                }
            }
        }

        std::string_view slice = sf.slice(tk.span);
        bool cur_is_unary = false;
        if (at_line_start) {
            push_indent();
            at_line_start = false;
            cur_is_unary = (tk.kind == TokenKind::Minus || tk.kind == TokenKind::Bang || tk.kind == TokenKind::Tilde);
        } else {
            bool need_space = true;
            if (tk.kind == TokenKind::Comma || tk.kind == TokenKind::Semicolon ||
                tk.kind == TokenKind::RParen || tk.kind == TokenKind::RBracket ||
                tk.kind == TokenKind::Dot || tk.kind == TokenKind::Colon ||
                tk.kind == TokenKind::Question) {
                need_space = false;
            } else if (prev_kind == TokenKind::LParen || prev_kind == TokenKind::LBracket ||
                       prev_kind == TokenKind::Dot || prev_kind == TokenKind::At) {
                need_space = false;
            } else if (tk.kind == TokenKind::LParen &&
                       (prev_kind == TokenKind::Ident || prev_kind == TokenKind::KwSelf ||
                        prev_kind == TokenKind::KwRead || prev_kind == TokenKind::KwMove ||
                        prev_kind == TokenKind::Gt || prev_kind == TokenKind::RParen ||
                        prev_kind == TokenKind::KwTrue || prev_kind == TokenKind::KwFalse)) {
                need_space = false;
            } else if (tk.kind == TokenKind::LBracket && prev_kind == TokenKind::Ident) {
                need_space = false;
            } else if (tk.kind == TokenKind::Lt && prev_kind == TokenKind::Ident &&
                       !had_ws_between(source, prev_end, tk.span.start)) {
                need_space = false;
                angle_is_generic.push_back(true);
                ++angle_depth;
            } else if (prev_kind == TokenKind::Lt && angle_depth > 0 && !angle_is_generic.empty() && angle_is_generic.back()) {
                need_space = false;
            } else if (tk.kind == TokenKind::Gt && angle_depth > 0 && !angle_is_generic.empty() && angle_is_generic.back()) {
                need_space = false;
                angle_is_generic.pop_back();
                --angle_depth;
            } else if (tk.kind == TokenKind::LBrace && prev_kind == TokenKind::RBrace) {
                need_space = true;
            } else if (prev_was_unary) {
                need_space = false;
            } else if (prev_kind == TokenKind::LBrace && tk.kind == TokenKind::RBrace) {
                need_space = false;
            } else if (in_import_brace && (prev_kind == TokenKind::LBrace || tk.kind == TokenKind::RBrace)) {
                need_space = false;
            }
            if (need_space) out += " ";
            if ((tk.kind == TokenKind::Minus || tk.kind == TokenKind::Bang || tk.kind == TokenKind::Tilde) &&
                starts_expr_context(prev_kind)) {
                cur_is_unary = true;
            }
        }

        out.append(slice.data(), slice.size());

        if (tk.kind == TokenKind::LBrace) {
            if (prev_kind == TokenKind::Dot) {
                // `use a.b.{X, Y}` import list stays inline; never indents the block.
                in_import_brace = true;
                brace_is_block.push_back(false);
            } else {
                bool is_block = block_opens.count(tk.span.start) > 0;
                brace_is_block.push_back(is_block);
                ++indent;
                if (is_block) {
                    bool next_is_rbrace = (ti + 1 < toks.size() && toks[ti + 1].kind == TokenKind::RBrace);
                    if (!next_is_rbrace) pending_break = true;
                }
            }
        } else if (tk.kind == TokenKind::RBrace && in_import_brace) {
            in_import_brace = false;
        } else if (tk.kind == TokenKind::Semicolon) {
            pending_break = true;
            comma_break = false;
        } else if (tk.kind == TokenKind::Comma && comma_break) {
            pending_break = true;
            comma_break = false;
        } else if (break_after.count(tk.span.end)) {
            bool next_semicolon = (ti + 1 < toks.size() && toks[ti + 1].kind == TokenKind::Semicolon);
            bool next_comma = (ti + 1 < toks.size() && toks[ti + 1].kind == TokenKind::Comma);
            if (next_comma) comma_break = true;
            else if (!next_semicolon) pending_break = true;
        }

        if (tk.kind == TokenKind::RBrace && !in_import_brace && closing_block) {
            bool next_is_else = (ti + 1 < toks.size() && toks[ti + 1].kind == TokenKind::KwElse);
            if (!next_is_else && ti + 1 < toks.size() && toks[ti + 1].kind != TokenKind::Eof) {
                pending_break = true;
            }
        }
        // Wrap long comma/operator-separated lines at a token boundary. The
        // formatted text is still validated against the original token stream
        // below, so a wrap can never change program meaning.
        if (!pending_break && !comma_break && !in_import_brace &&
            (tk.kind == TokenKind::Comma || tk.kind == TokenKind::AmpAmp ||
             tk.kind == TokenKind::PipePipe || tk.kind == TokenKind::Plus)) {
            bool safe_next = ti + 1 < toks.size() && toks[ti + 1].kind != TokenKind::Eof &&
                              toks[ti + 1].kind != TokenKind::RParen &&
                              toks[ti + 1].kind != TokenKind::RBracket &&
                              toks[ti + 1].kind != TokenKind::RBrace &&
                              toks[ti + 1].kind != TokenKind::Comma &&
                              toks[ti + 1].kind != TokenKind::Semicolon;
            size_t nl = out.rfind('\n');
            size_t line_len = out.size() - (nl == std::string::npos ? 0 : nl + 1);
            if (safe_next && line_len >= 100) {
                pending_break = true;
            }
        }
        prev_end = tk.span.end;
        prev_kind = tk.kind;
        prev_was_unary = cur_is_unary;
    }

    // Trailing comment after last token
    bool dummy_nl = false;
    TriviaPiece tail = scan_trivia(source, prev_end, static_cast<uint32_t>(source.size()), dummy_nl);
    if (tail.is_comment) {
        if (tail.same_line_as_prev && !at_line_start) {
            out += " ";
            out += tail.text;
        } else {
            if (!at_line_start) out += "\n";
            out += tail.text;
        }
    }
    if (!out.empty() && out.back() != '\n') out.push_back('\n');

    // AST round-trip safety check: the formatted text must parse and preserve
    // the exact token stream, otherwise keep the original source.
    {
        SourceFile check_sf(path, out);
        Diagnostics check_diags;
        Lexer check_lex(check_sf, check_diags);
        auto check_toks = check_lex.tokenize();
        if (check_diags.has_errors()) return source;
        Parser check_parser(check_sf, check_toks, check_diags);
        check_parser.parse();
        if (check_diags.has_errors()) return source;
        if (check_toks.size() != toks.size()) return source;
        for (size_t i = 0; i < toks.size(); ++i) {
            if (toks[i].kind != check_toks[i].kind ||
                sf.slice(toks[i].span) != check_sf.slice(check_toks[i].span)) {
                return source;
            }
        }
    }
    return out;
}

int cmd_fmt(const std::vector<std::string>& targets, bool check_only, bool write_in_place) {
    auto files = collect_rime_files(targets);
    if (files.empty()) {
        std::cerr << "error: no .rime files found\n";
        return 1;
    }
    bool any_diff = false;
    for (const auto& f : files) {
        std::string src;
        if (!read_file_str(f, src)) {
            std::cerr << "error: could not open '" << f << "'\n";
            return 1;
        }
        std::string formatted = format_rime_source(src, f);
        if (check_only) {
            if (formatted != src) {
                std::cerr << "would reformat: " << f << "\n";
                any_diff = true;
            }
        } else if (write_in_place) {
            if (formatted != src) {
                if (!write_file_str(f, formatted)) {
                    std::cerr << "error: failed to write '" << f << "'\n";
                    return 1;
                }
            }
        } else {
            std::cout << formatted;
        }
    }
    return (check_only && any_diff) ? 1 : 0;
}

void run_lint_checks(const SourceFile& src, const AstArena& ast, const SemanticInfo& sem, Diagnostics& diags) {
    Linter linter(src, ast, sem, diags);
    linter.run();
}

int cmd_lint(const std::vector<std::string>& targets) {
    auto files = collect_rime_files(targets);
    if (files.empty()) {
        std::cerr << "error: no .rime files found\n";
        return 1;
    }
    bool had_error = false;
    size_t total_warnings = 0;
    for (const auto& f : files) {
        SourceFile src;
        Diagnostics diags;
        AstArena ast;
        if (!load_program(f, src, ast, diags)) {
            if (diags.has_errors()) std::cerr << diags.render(src);
            had_error = true;
            continue;
        }
        Resolver resolver(src, ast, diags);
        SemanticInfo sem = resolver.analyze();
        if (diags.has_errors()) {
            std::cerr << diags.render(src);
            had_error = true;
            continue;
        }
        OwnershipAnalyzer own(src, ast, sem, diags);
        own.analyze();
        if (diags.has_errors()) {
            std::cerr << diags.render(src);
            had_error = true;
            continue;
        }
        run_lint_checks(src, ast, sem, diags);
        for (const auto& d : diags.all()) {
            if (d.severity == Severity::Warning) ++total_warnings;
        }
        if (!diags.all().empty()) {
            std::cerr << diags.render(src);
        }
    }
    std::cerr << "lint: checked " << files.size() << " file(s), "
              << total_warnings << " warning(s)\n";
    return had_error ? 1 : 0;
}

std::vector<ModuleDependency> doc_module_dependencies(const std::string& file) {
    std::vector<ModuleDependency> deps;
    std::error_code ec;
    fs::path dir = fs::absolute(fs::path(file).parent_path(), ec);
    if (ec || dir.empty()) dir = fs::current_path(ec);
    while (!dir.empty()) {
        if (fs::exists(dir / "rime.toml", ec)) {
            Manifest manifest;
            std::string err;
            if (load_manifest(dir.string(), manifest, err)) {
                for (const auto& dep : manifest.dependencies) {
                    deps.push_back(ModuleDependency{dep.name, dep.path, dep.entry});
                }
            }
            break;
        }
        fs::path parent = dir.parent_path();
        if (parent == dir) break;
        dir = parent;
    }
    return deps;
}

std::string generate_docs_markdown(const std::vector<std::string>& files, bool& had_error) {
    std::ostringstream out;
    out << "# API Reference\n\n";
    std::set<std::string> documented;
    for (const auto& f : files) {
        auto deps = doc_module_dependencies(f);
        SourceFile src;
        Diagnostics diags;
        AstArena ast;
        if (!load_program(f, src, ast, diags, nullptr, deps)) {
            if (diags.has_errors()) std::cerr << diags.render(src);
            had_error = true;
            continue;
        }
        Resolver resolver(src, ast, diags);
        SemanticInfo sem = resolver.analyze();
        if (diags.has_errors()) {
            std::cerr << diags.render(src);
            had_error = true;
            continue;
        }
        OwnershipAnalyzer own(src, ast, sem, diags);
        own.analyze();
        if (diags.has_errors()) {
            std::cerr << diags.render(src);
            had_error = true;
            continue;
        }

        std::unordered_map<NodeId, uint32_t> fn_by_decl;
        for (uint32_t i = 0; i < sem.functions.size(); ++i) {
            fn_by_decl[sem.functions[i].decl_node] = i;
        }
        std::vector<std::pair<int, std::string>> origins;
        origins.push_back({-1, f});
        for (size_t m = 0; m < ast.module_paths.size(); ++m) {
            origins.push_back({static_cast<int>(m), ast.module_paths[m]});
        }
        const auto& root = ast.nodes[ast.root];
        for (const auto& [origin_idx, label] : origins) {
            std::error_code cec;
            std::string canon = fs::weakly_canonical(label, cec).string();
            if (cec) canon = fs::absolute(label, cec).string();
            if (!documented.insert(canon).second) continue;

            std::vector<NodeId> items;
            for (uint32_t i = 0; i < root.list_len; ++i) {
                NodeId nid = ast.node_ids[root.list_start + i];
                const auto& n = ast.nodes[nid];
                if (n.kind == NodeKind::UseDecl || !n.is_pub()) continue;
                if (origin_idx < 0) {
                    if (n.module_idx != kInvalidId) continue;
                } else if (n.module_idx != static_cast<uint32_t>(origin_idx)) {
                    continue;
                }
                items.push_back(nid);
            }
            if (items.empty() && origin_idx >= 0) continue;

            out << "## `" << label << "`\n\n";
            bool any = false;
            for (NodeId nid : items) {
                const auto& n = ast.nodes[nid];
                std::string name(src.slice(n.name));
                std::string doc = leading_doc_comment(src, n.span.start);
                if (n.kind == NodeKind::StructDecl) {
                    any = true;
                    out << "### `struct " << name << "`\n\n";
                    if (!doc.empty()) out << doc << "\n\n";
                    out << "```rime\npub struct " << name << " {\n";
                    for (uint32_t fi = 0; fi < n.aux_len; ++fi) {
                        const auto& fd = ast.fields[n.aux_start + fi];
                        out << "    " << (fd.is_pub ? "pub " : "") << src.slice(fd.name)
                            << ": " << format_type_ref(ast, src, fd.type) << "\n";
                    }
                    out << "}\n```\n\n";
                } else if (n.kind == NodeKind::EnumDecl) {
                    any = true;
                    out << "### `enum " << name << "`\n\n";
                    if (!doc.empty()) out << doc << "\n\n";
                    out << "```rime\npub enum " << name << " {\n";
                    for (uint32_t vi = 0; vi < n.aux_len; ++vi) {
                        const auto& v = ast.variants[n.aux_start + vi];
                        out << "    " << src.slice(v.name);
                        if (v.payload_type != kInvalidId) out << "(" << format_type_ref(ast, src, v.payload_type) << ")";
                        out << "\n";
                    }
                    out << "}\n```\n\n";
                } else if (n.kind == NodeKind::TraitDecl) {
                    any = true;
                    out << "### `trait " << name << "`\n\n";
                    if (!doc.empty()) out << doc << "\n\n";
                } else if (n.kind == NodeKind::FnDecl) {
                    any = true;
                    out << "### `fn " << name << "`\n\n";
                    if (!doc.empty()) out << doc << "\n\n";
                    out << "```rime\n" << contracts_str(n.contracts)
                        << (n.is_async ? "async " : "")
                        << (n.is_comptime ? "comptime " : "")
                        << (n.is_unsafe ? "unsafe " : "")
                        << "pub fn " << name << "(";
                    for (uint32_t pi = 0; pi < n.aux_len; ++pi) {
                        if (pi > 0) out << ", ";
                        const auto& p = ast.params[n.aux_start + pi];
                        if (p.mode == ParamMode::Read) out << "read ";
                        else if (p.mode == ParamMode::Inout) out << "inout ";
                        else if (p.mode == ParamMode::Move) out << "move ";
                        out << src.slice(p.name);
                        if (!p.is_self && p.type != kInvalidId) out << ": " << format_type_ref(ast, src, p.type);
                    }
                    out << ")";
                    if (n.type_ref != kInvalidId) out << " -> " << format_type_ref(ast, src, n.type_ref);
                    out << "\n```\n\n";
                    auto fit = fn_by_decl.find(nid);
                    if (fit != fn_by_decl.end()) {
                        out << "Effects: `" << effects_str(sem.functions[fit->second].effects) << "`\n\n";
                    }
                } else if (n.kind == NodeKind::ConstDecl) {
                    any = true;
                    out << "### `const " << name << "`\n\n";
                    if (!doc.empty()) out << doc << "\n\n";
                }
            }
            if (!any) out << "_No public declarations._\n\n";
        }
    }
    return out.str();
}

int cmd_doc(const std::vector<std::string>& targets, const std::string& out_path) {
    for (const auto& t : targets) {
        std::error_code ec;
        if (!fs::exists(t, ec)) {
            std::cerr << "error: no such file or directory: '" << t << "'\n";
            return 1;
        }
    }
    auto files = collect_rime_files(targets);
    if (files.empty()) {
        std::cerr << "error: no .rime files found\n";
        return 1;
    }
    bool had_error = false;
    std::string md = generate_docs_markdown(files, had_error);
    if (out_path.empty()) {
        std::cout << md;
    } else {
        if (!write_file_str(out_path, md)) {
            std::cerr << "error: failed to write '" << out_path << "'\n";
            return 1;
        }
        std::cout << "wrote documentation to " << out_path << "\n";
    }
    return had_error ? 1 : 0;
}

int cmd_test(const std::string& target, const std::string& rime_exe) {
    std::vector<std::string> files = collect_rime_files({target});
    int passed = 0;
    int failed = 0;

    for (const auto& f : files) {
        std::string text;
        if (!read_file_str(f, text)) {
            std::cerr << "  FAIL: " << f << " (cannot read)\n";
            ++failed;
            continue;
        }
        SourceFile src(f, text);
        Diagnostics diags;
        Lexer lexer(src, diags);
        auto tokens = lexer.tokenize();
        Parser parser(src, tokens, diags);
        AstArena ast = parser.parse();
        if (diags.has_errors() || ast.root == kInvalidId) {
            std::cerr << "  FAIL: " << f << " (parse error)\n" << diags.render(src);
            ++failed;
            continue;
        }

        std::vector<std::pair<std::string, bool>> test_fns; // (name, returns_value)
        bool has_main = false;
        const auto& root = ast.nodes[ast.root];
        for (uint32_t i = 0; i < root.list_len; ++i) {
            const auto& n = ast.nodes[ast.node_ids[root.list_start + i]];
            if (n.kind != NodeKind::FnDecl) continue;
            std::string nm(src.slice(n.name));
            if (nm == "main") has_main = true;
            if (nm.rfind("test_", 0) == 0 && n.aux_len == 0) {
                test_fns.push_back({nm, n.type_ref != kInvalidId});
            }
        }
        if (test_fns.empty()) continue;
        if (has_main) {
            std::cerr << "  SKIP: " << f << " (already defines main)\n";
            continue;
        }

        std::ostringstream synth;
        synth << text << "\n\npub fn main() -> i32 {\n    var failed = 0\n";
        for (const auto& [tn, has_ret] : test_fns) {
            if (has_ret) {
                synth << "    if " << tn << "() != 0 {\n"
                      << "        println(\"FAIL: " << tn << "\")\n"
                      << "        failed += 1\n"
                      << "    } else {\n"
                      << "        println(\"PASS: " << tn << "\")\n"
                      << "    }\n";
            } else {
                synth << "    " << tn << "()\n"
                      << "    println(\"PASS: " << tn << "\")\n";
            }
        }
        synth << "    return failed\n}\n";

        fs::path tmp_dir = fs::path(f).parent_path();
        if (tmp_dir.empty()) tmp_dir = fs::temp_directory_path();
        fs::path tmp_src = tmp_dir / ("rime_test_" + std::to_string(static_cast<long>(getpid())) + ".rime");
        if (!write_file_str(tmp_src.string(), synth.str())) {
            tmp_src = fs::temp_directory_path() /
                       ("rime_test_" + std::to_string(static_cast<long>(getpid())) + ".rime");
            if (!write_file_str(tmp_src.string(), synth.str())) {
                std::cerr << "  FAIL: " << f << " (could not write runner)\n";
                ++failed;
                continue;
            }
        }
        std::string run_cmd = shell_quote_tool(rime_exe) + " run " + shell_quote_tool(tmp_src.string());
        int rc = std::system(run_cmd.c_str());
        fs::remove(tmp_src);
        int exit_code = (rc == -1) ? 1 : (WIFEXITED(rc) ? WEXITSTATUS(rc) : 1);
        if (exit_code == 0) {
            passed += static_cast<int>(test_fns.size());
        } else {
            failed += exit_code;
            passed += std::max(0, static_cast<int>(test_fns.size()) - exit_code);
        }
    }

    std::cout << "test summary: " << passed << " passed, " << failed << " failed\n";
    return failed == 0 ? 0 : 1;
}

struct LspBindingScope {
    std::string name;
    uint32_t decl_start = 0;
    uint32_t scope_end = 0;
    int depth = 0;
    int id = 0;
};

struct LspLocalAnalysis {
    std::vector<LspBindingScope> bindings;
    std::set<uint32_t> top_decl_starts;
    std::set<std::string> top_decl_names;
    int next_id = 0;

    int resolve(const std::string& nm, uint32_t off) const {
        const LspBindingScope* best = nullptr;
        for (const auto& b : bindings) {
            if (b.name != nm) continue;
            if (off < b.decl_start || off >= b.scope_end) continue;
            if (!best || b.depth > best->depth ||
                (b.depth == best->depth && b.decl_start > best->decl_start)) {
                best = &b;
            }
        }
        return best ? best->id : -1;
    }

    int decl_start_for(int id) const {
        for (const auto& b : bindings) {
            if (b.id == id) return static_cast<int>(b.decl_start);
        }
        return -1;
    }
};

LspLocalAnalysis analyze_lsp_locals(const SourceFile& src) {
    LspLocalAnalysis a;
    Diagnostics diags;
    Lexer lexer(src, diags);
    auto toks = lexer.tokenize();
    Parser parser(src, toks, diags);
    AstArena ast = parser.parse();
    if (ast.root == kInvalidId) return a;
    const auto& root = ast.nodes[ast.root];
    for (uint32_t i = 0; i < root.list_len; ++i) {
        const auto& n = ast.nodes[ast.node_ids[root.list_start + i]];
        if (n.kind == NodeKind::FnDecl || n.kind == NodeKind::StructDecl ||
            n.kind == NodeKind::EnumDecl || n.kind == NodeKind::ConstDecl ||
            n.kind == NodeKind::TraitDecl) {
            a.top_decl_starts.insert(n.name.start);
            a.top_decl_names.insert(std::string(src.slice(n.name)));
        }
    }

    std::function<void(NodeId, int, uint32_t)> walk_stmt;
    std::function<void(NodeId, int, uint32_t)> walk_expr;
    auto add_binding = [&](Span decl, uint32_t scope_end, int depth) {
        if (decl.len() == 0) return;
        LspBindingScope b;
        b.name = std::string(src.slice(decl));
        b.decl_start = decl.start;
        b.scope_end = scope_end;
        b.depth = depth;
        b.id = a.next_id++;
        a.bindings.push_back(std::move(b));
    };

    walk_expr = [&](NodeId id, int depth, uint32_t scope_end) {
        if (id == kInvalidId) return;
        const auto& n = ast.nodes[id];
        switch (n.kind) {
            case NodeKind::Block:
                walk_stmt(id, depth, scope_end);
                break;
            case NodeKind::Binary:
                walk_expr(n.a, depth, scope_end);
                walk_expr(n.b, depth, scope_end);
                break;
            case NodeKind::Unary:
            case NodeKind::FieldAccess:
            case NodeKind::Cast:
            case NodeKind::TryExpr:
            case NodeKind::AwaitExpr:
            case NodeKind::ModeArg:
                walk_expr(n.a, depth, scope_end);
                break;
            case NodeKind::Index:
                walk_expr(n.a, depth, scope_end);
                walk_expr(n.b, depth, scope_end);
                break;
            case NodeKind::Call:
                walk_expr(n.a, depth, scope_end);
                for (uint32_t i = 0; i < n.list_len; ++i) {
                    walk_expr(ast.node_ids[n.list_start + i], depth, scope_end);
                }
                break;
            case NodeKind::ArrayLit:
                for (uint32_t i = 0; i < n.list_len; ++i) {
                    walk_expr(ast.node_ids[n.list_start + i], depth, scope_end);
                }
                break;
            case NodeKind::StructLit:
                for (uint32_t i = 0; i < n.aux_len; ++i) {
                    walk_expr(ast.field_inits[n.aux_start + i].value, depth, scope_end);
                }
                break;
            case NodeKind::MatchExpr:
                walk_expr(n.a, depth, scope_end);
                for (uint32_t i = 0; i < n.list_len; ++i) {
                    walk_expr(ast.match_arms[n.list_start + i].body, depth, scope_end);
                }
                break;
            case NodeKind::RegionExpr:
            case NodeKind::ScopeExpr:
            case NodeKind::UnsafeExpr:
            case NodeKind::ComptimeExpr:
                if (n.b != kInvalidId) walk_stmt(n.b, depth, scope_end);
                break;
            default:
                break;
        }
    };

    walk_stmt = [&](NodeId id, int depth, uint32_t scope_end) {
        if (id == kInvalidId) return;
        const auto& n = ast.nodes[id];
        switch (n.kind) {
            case NodeKind::Block: {
                const uint32_t bend = n.span.end;
                for (uint32_t i = 0; i < n.list_len; ++i) {
                    walk_stmt(ast.node_ids[n.list_start + i], depth + 1, bend);
                }
                break;
            }
            case NodeKind::FnDecl: {
                if (n.b == kInvalidId) break;
                const uint32_t bend = ast.nodes[n.b].span.end;
                for (uint32_t i = 0; i < n.aux_len; ++i) {
                    const auto& pd = ast.params[n.aux_start + i];
                    if (!pd.is_self) add_binding(pd.name, bend, depth + 1);
                }
                walk_stmt(n.b, depth, bend);
                break;
            }
            case NodeKind::LetStmt:
            case NodeKind::VarStmt:
                if (n.name.len() > 0) add_binding(n.name, scope_end, depth);
                walk_expr(n.a, depth, scope_end);
                break;
            case NodeKind::ExprStmt:
            case NodeKind::ReturnStmt:
                walk_expr(n.a, depth, scope_end);
                break;
            case NodeKind::IfStmt:
                walk_expr(n.a, depth, scope_end);
                walk_stmt(n.b, depth, scope_end);
                walk_stmt(n.c, depth, scope_end);
                break;
            case NodeKind::WhileStmt:
                walk_expr(n.a, depth, scope_end);
                walk_stmt(n.b, depth, scope_end);
                break;
            case NodeKind::LoopStmt:
                walk_stmt(n.b, depth, scope_end);
                break;
            case NodeKind::UseDecl:
            case NodeKind::BreakStmt:
            case NodeKind::ContinueStmt:
                break;
            default:
                walk_expr(id, depth, scope_end);
                break;
        }
    };

    for (uint32_t i = 0; i < root.list_len; ++i) {
        const NodeId id = ast.node_ids[root.list_start + i];
        if (ast.nodes[id].kind == NodeKind::FnDecl) {
            walk_stmt(id, 0, ast.nodes[ast.nodes[id].b].span.end);
        }
    }
    return a;
}

bool lsp_ident_preceded_by_dot(const SourceFile& src, uint32_t off) {
    while (off > 0) {
        char c = src.text[off - 1];
        if (c == ' ' || c == '\t') {
            --off;
            continue;
        }
        return c == '.';
    }
    return false;
}

int lsp_local_binding_at(const SourceFile& src, const std::string& word, uint32_t off) {
    LspLocalAnalysis a = analyze_lsp_locals(src);
    return a.resolve(word, off);
}

std::vector<Span> lsp_local_references(const SourceFile& src, const std::string& word,
                                        int binding_id, bool include_declaration) {
    std::vector<Span> spans;
    LspLocalAnalysis a = analyze_lsp_locals(src);
    const int decl_start = a.decl_start_for(binding_id);
    Diagnostics diags;
    Lexer lexer(src, diags);
    auto toks = lexer.tokenize();
    for (const auto& t : toks) {
        if (t.kind != TokenKind::Ident) continue;
        if (src.slice(t.span) != word) continue;
        if (a.resolve(word, t.span.start) != binding_id) continue;
        if (!include_declaration && decl_start >= 0 &&
            t.span.start == static_cast<uint32_t>(decl_start)) {
            continue;
        }
        spans.push_back(t.span);
    }
    return spans;
}

std::vector<Span> lsp_top_level_references(const SourceFile& src, const std::string& word,
                                            bool include_declaration) {
    std::vector<Span> spans;
    LspLocalAnalysis a = analyze_lsp_locals(src);
    Diagnostics diags;
    Lexer lexer(src, diags);
    auto toks = lexer.tokenize();
    for (const auto& t : toks) {
        if (t.kind != TokenKind::Ident) continue;
        if (src.slice(t.span) != word) continue;
        if (lsp_ident_preceded_by_dot(src, t.span.start)) continue;
        if (a.resolve(word, t.span.start) >= 0) continue;
        if (!include_declaration && a.top_decl_starts.count(t.span.start)) continue;
        spans.push_back(t.span);
    }
    return spans;
}

bool lsp_is_keyword_token(TokenKind k) {
    return k >= TokenKind::KwFn && k <= TokenKind::KwUse;
}

bool lsp_is_operator_token(TokenKind k) {
    return k >= TokenKind::Plus && k <= TokenKind::Tilde;
}

bool lsp_is_builtin_type_name(const std::string& name) {
    static const std::set<std::string> kTypes = {
        "i8", "i16", "i32", "i64", "isize", "u8", "u16", "u32", "u64", "usize",
        "f32", "f64", "bool", "char", "str", "cstr", "Args", "String", "Vec",
        "Slice", "Map", "File", "TcpStream", "TcpListener", "TlsStream", "TlsListener", "UdpSocket", "Channel",
        "AtomicI64", "Task", "Option", "Result"
    };
    return kTypes.count(name) > 0;
}

char lsp_next_nonspace(const std::string& text, size_t pos) {
    while (pos < text.size()) {
        char c = text[pos];
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n') return c;
        ++pos;
    }
    return '\0';
}

void lsp_collect_symbol_classes(const SourceFile& src, bool include_params,
                                 std::set<std::string>& fn_names,
                                 std::set<std::string>& type_names,
                                 std::set<std::string>& param_names) {
    Diagnostics diags;
    Lexer lexer(src, diags);
    auto toks = lexer.tokenize();
    Parser parser(src, toks, diags);
    AstArena ast = parser.parse();
    if (ast.root == kInvalidId) return;
    const auto& root = ast.nodes[ast.root];
    for (uint32_t i = 0; i < root.list_len; ++i) {
        const auto& n = ast.nodes[ast.node_ids[root.list_start + i]];
        const std::string name(src.slice(n.name));
        if (n.kind == NodeKind::FnDecl) {
            fn_names.insert(name);
            if (include_params) {
                for (uint32_t p = 0; p < n.aux_len; ++p) {
                    const auto& pd = ast.params[n.aux_start + p];
                    if (!pd.is_self) param_names.insert(std::string(src.slice(pd.name)));
                }
            }
        } else if (n.kind == NodeKind::StructDecl || n.kind == NodeKind::EnumDecl ||
                   n.kind == NodeKind::TraitDecl) {
            type_names.insert(name);
        } else if (n.kind == NodeKind::ConstDecl) {
            param_names.insert(name);
        }
    }
}

std::vector<int> lsp_semantic_token_data(const SourceFile& src,
                                          const std::vector<LspDocument>& related) {
    std::set<std::string> fn_names, type_names, param_names;
    lsp_collect_symbol_classes(src, true, fn_names, type_names, param_names);
    for (const auto& rd : related) {
        if (rd.path == src.path) {
            continue;
        }
        SourceFile rsrc(rd.path, rd.text);
        lsp_collect_symbol_classes(rsrc, false, fn_names, type_names, param_names);
    }

    Diagnostics diags;
    Lexer lexer(src, diags);
    auto toks = lexer.tokenize();
    std::vector<int> data;
    int prev_line = 0;
    int prev_char = 0;
    for (const auto& t : toks) {
        if (t.kind == TokenKind::Eof || t.kind == TokenKind::Invalid) continue;
        int type_idx = -1;
        if (lsp_is_keyword_token(t.kind)) {
            type_idx = 0;
        } else if (t.kind == TokenKind::Ident) {
            const std::string word(src.slice(t.span));
            const bool member = lsp_ident_preceded_by_dot(src, t.span.start);
            const char next = lsp_next_nonspace(src.text, t.span.end);
            if (member) {
                type_idx = (next == '(') ? 3 : 4;
            } else if (type_names.count(word) || lsp_is_builtin_type_name(word)) {
                type_idx = 1;
            } else if (fn_names.count(word) || next == '(') {
                type_idx = 2;
            } else if (param_names.count(word)) {
                type_idx = 6;
            } else {
                type_idx = 5;
            }
        } else if (t.kind == TokenKind::StringLit || t.kind == TokenKind::CharLit) {
            type_idx = 7;
        } else if (t.kind == TokenKind::IntLit || t.kind == TokenKind::FloatLit) {
            type_idx = 8;
        } else if (lsp_is_operator_token(t.kind)) {
            type_idx = 9;
        }
        if (type_idx < 0) continue;
        LineCol a = src.locate(t.span.start);
        LineCol b = src.locate(t.span.end);
        if (a.line != b.line) continue;
        const int line0 = static_cast<int>(a.line) - 1;
        const int char0 = static_cast<int>(a.col) - 1;
        const int len = static_cast<int>(b.col) - static_cast<int>(a.col);
        if (len <= 0) continue;
        const int delta_line = line0 - prev_line;
        const int delta_start = (delta_line == 0) ? (char0 - prev_char) : char0;
        if (delta_line < 0 || delta_start < 0) continue;
        data.push_back(delta_line);
        data.push_back(delta_start);
        data.push_back(len);
        data.push_back(type_idx);
        data.push_back(0);
        prev_line = line0;
        prev_char = char0;
    }
    return data;
}

int cmd_lsp() {
    std::unordered_map<std::string, std::string> docs;

    auto load_document_text = [&](const std::string& path, std::string& out) -> bool {
        const std::string canon = canonical_lsp_path(path);
        for (const auto& kv : docs) {
            if (canonical_lsp_path(uri_to_path(kv.first)) == canon) {
                out = kv.second;
                return true;
            }
        }
        return read_file_str(path, out);
    };
    auto uri_for_path = [&](const std::string& path) -> std::string {
        const std::string canon = canonical_lsp_path(path);
        for (const auto& kv : docs) {
            if (canonical_lsp_path(uri_to_path(kv.first)) == canon) return kv.first;
        }
        return path_to_file_uri(canon);
    };
    auto forward_docs = [&](const std::string& start_path) {
        std::vector<LspDocument> out;
        std::set<std::string> seen;
        const std::string start_canon = canonical_lsp_path(start_path);
        std::string start_text;
        if (!load_document_text(start_canon, start_text)) return out;
        seen.insert(start_canon);
        out.push_back({uri_for_path(start_canon), start_canon, start_text});
        std::vector<std::string> queue{start_canon};
        while (!queue.empty()) {
            const std::string cur = queue.back();
            queue.pop_back();
            std::string cur_text;
            if (!load_document_text(cur, cur_text)) continue;
            for (const std::string& mod : scan_use_module_paths(cur_text)) {
                const std::string found = resolve_module_file(cur, mod);
                if (found.empty()) continue;
                const std::string canon = canonical_lsp_path(found);
                if (!seen.insert(canon).second) continue;
                std::string text;
                if (!load_document_text(canon, text)) continue;
                out.push_back({uri_for_path(canon), canon, text});
                queue.push_back(canon);
            }
        }
        return out;
    };
    auto workspace_docs = [&](const std::string& start_path) {
        std::vector<LspDocument> out;
        std::set<std::string> seen;
        auto add_doc = [&](const std::string& path) {
            const std::string canon = canonical_lsp_path(path);
            if (!seen.insert(canon).second) return;
            std::string text;
            if (!load_document_text(canon, text)) return;
            out.push_back({uri_for_path(canon), canon, text});
        };
        for (const auto& kv : docs) add_doc(uri_to_path(kv.first));

        const std::string start_canon = canonical_lsp_path(start_path);
        fs::path start_dir = fs::path(start_canon).parent_path();
        if (start_dir.empty() || start_dir == start_dir.root_path()) return out;

        fs::path root = start_dir;
        bool has_manifest = false;
        std::error_code ec;
        for (fs::path dir = start_dir; !dir.empty(); dir = dir.parent_path()) {
            std::error_code e2;
            if (fs::exists(dir / "rime.toml", e2)) {
                root = dir;
                has_manifest = true;
                break;
            }
            if (dir == dir.root_path()) break;
        }

        auto add_file = [&](const fs::path& p) {
            if (out.size() >= 4096) return;
            if (p.extension() != ".rime") return;
            std::error_code e3;
            if (!fs::is_regular_file(p, e3)) return;
            if (fs::file_size(p, e3) > 4 * 1024 * 1024) return;
            add_doc(p.string());
        };

        if (has_manifest) {
            fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec);
            const fs::recursive_directory_iterator end;
            for (; !ec && it != end && out.size() < 4096; it.increment(ec)) {
                std::error_code e4;
                if (it->is_directory(e4)) {
                    const std::string name = it->path().filename().string();
                    if (name == ".git" || name == "build" || name == "target" || name == "node_modules") {
                        it.disable_recursion_pending();
                    }
                    continue;
                }
                if (it->is_regular_file(e4)) add_file(it->path());
            }
        } else {
            for (const auto& entry : fs::directory_iterator(root, fs::directory_options::skip_permission_denied, ec)) {
                if (out.size() >= 4096) break;
                add_file(entry.path());
            }
        }
        return out;
    };
    auto related_docs = [&](const std::string& uri) {
        std::vector<LspDocument> out;
        const std::string start = canonical_lsp_path(uri_to_path(uri));
        std::string start_text;
        if (!load_document_text(start, start_text)) return out;
        out = forward_docs(start);
        std::set<std::string> seen;
        for (const auto& d : out) seen.insert(d.path);
        for (const auto& wd : workspace_docs(start)) {
            const std::string& p = wd.path;
            if (seen.count(p)) continue;
            std::vector<LspDocument> fwd = forward_docs(p);
            bool imports_start = false;
            for (const auto& d : fwd) {
                if (d.path == start) { imports_start = true; break; }
            }
            if (!imports_start) continue;
            for (const auto& d : fwd) {
                if (seen.insert(d.path).second) out.push_back(d);
            }
        }
        return out;
    };

    auto publish_diags = [&](const std::string& uri, const std::string& text) {
        const std::string path = uri_to_path(uri);
        std::map<std::string, std::string> vfiles;
        for (const auto& kv : docs) {
            vfiles[canonical_lsp_path(uri_to_path(kv.first))] = kv.second;
        }
        vfiles[canonical_lsp_path(path)] = text;
        SourceFile src;
        AstArena ast;
        Diagnostics diags;
        if (load_program(path, src, ast, diags, nullptr, {}, &vfiles) && !diags.has_errors()) {
            Resolver resolver(src, ast, diags);
            SemanticInfo sem = resolver.analyze();
            if (!diags.has_errors()) {
                OwnershipAnalyzer own(src, ast, sem, diags);
                own.analyze();
                if (!diags.has_errors()) run_lint_checks(src, ast, sem, diags);
            }
        }
        std::ostringstream oss;
        oss << "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\",\"params\":{\"uri\":\""
            << json_escape(uri) << "\",\"diagnostics\":[";
        bool first = true;
        for (const auto& d : diags.all()) {
            if (d.severity == Severity::Note) continue;
            if (!first) oss << ",";
            first = false;
            LineCol a = src.locate(d.span.start);
            LineCol b = src.locate(std::max(d.span.start, d.span.end));
            int sev = (d.severity == Severity::Error) ? 1 : 2;
            oss << "{\"range\":{\"start\":{\"line\":" << (a.line - 1) << ",\"character\":" << (a.col - 1)
                << "},\"end\":{\"line\":" << (b.line - 1) << ",\"character\":" << (b.col - 1)
                << "}},\"severity\":" << sev << ",\"code\":\"" << json_escape(d.code)
                << "\",\"source\":\"rime\",\"message\":\"" << json_escape(d.message) << "\"}";
        }
        oss << "]}}";
        lsp_send(oss.str());
    };

    std::string msg;
    while (lsp_recv(msg)) {
        std::string method;
        json_extract_string(msg, "method", method);
        std::string id = json_extract_id(msg);

        if (method == "initialize") {
            std::string resp =
                "{\"jsonrpc\":\"2.0\",\"id\":" + (id.empty() ? "null" : id) +
                ",\"result\":{\"capabilities\":{\"textDocumentSync\":1,"
                "\"hoverProvider\":true,\"documentSymbolProvider\":true,\"definitionProvider\":true,"
                "\"completionProvider\":{\"resolveProvider\":false,\"triggerCharacters\":[\".\"]},"
                "\"referencesProvider\":true,\"renameProvider\":{\"prepareProvider\":true},"
                "\"semanticTokensProvider\":{\"legend\":{\"tokenTypes\":[\"keyword\",\"type\",\"function\",\"method\",\"property\",\"variable\",\"parameter\",\"string\",\"number\",\"operator\"],\"tokenModifiers\":[]},\"full\":true}},"
                "\"serverInfo\":{\"name\":\"rime-lsp\",\"version\":\"0.8.0\"}}}";
            lsp_send(resp);
        } else if (method == "textDocument/didOpen") {
            std::string uri, text;
            json_extract_string(msg, "uri", uri);
            json_extract_string(msg, "text", text);
            docs[uri] = text;
            publish_diags(uri, text);
        } else if (method == "textDocument/didChange") {
            std::string uri, text;
            json_extract_string(msg, "uri", uri);
            size_t changes_pos = msg.find("\"contentChanges\"");
            if (changes_pos != std::string::npos && json_extract_string(msg, "text", text, changes_pos)) {
                docs[uri] = text;
                publish_diags(uri, text);
            }
        } else if (method == "textDocument/didClose") {
            std::string uri;
            json_extract_string(msg, "uri", uri);
            docs.erase(uri);
        } else if (method == "textDocument/documentSymbol") {
            std::string uri;
            json_extract_string(msg, "uri", uri);
            std::ostringstream oss;
            oss << "{\"jsonrpc\":\"2.0\",\"id\":" << (id.empty() ? "null" : id) << ",\"result\":[";
            auto dit = docs.find(uri);
            if (dit != docs.end()) {
                SourceFile src(uri_to_path(uri), dit->second);
                Diagnostics diags;
                Lexer lexer(src, diags);
                auto toks = lexer.tokenize();
                Parser parser(src, toks, diags);
                AstArena ast = parser.parse();
                if (ast.root != kInvalidId) {
                    const auto& root = ast.nodes[ast.root];
                    bool first = true;
                    for (uint32_t i = 0; i < root.list_len; ++i) {
                        const auto& n = ast.nodes[ast.node_ids[root.list_start + i]];
                        int skind = 0;
                        if (n.kind == NodeKind::FnDecl) skind = 12;
                        else if (n.kind == NodeKind::StructDecl) skind = 23;
                        else if (n.kind == NodeKind::EnumDecl) skind = 10;
                        else if (n.kind == NodeKind::TraitDecl) skind = 11;
                        else if (n.kind == NodeKind::ConstDecl) skind = 14;
                        else continue;
                        if (!first) oss << ",";
                        first = false;
                        LineCol a = src.locate(n.name.start);
                        LineCol b = src.locate(n.name.end);
                        oss << "{\"name\":\"" << json_escape(src.slice(n.name))
                            << "\",\"kind\":" << skind
                            << ",\"range\":{\"start\":{\"line\":" << (a.line - 1) << ",\"character\":" << (a.col - 1)
                            << "},\"end\":{\"line\":" << (b.line - 1) << ",\"character\":" << (b.col - 1)
                            << "}},\"selectionRange\":{\"start\":{\"line\":" << (a.line - 1) << ",\"character\":" << (a.col - 1)
                            << "},\"end\":{\"line\":" << (b.line - 1) << ",\"character\":" << (b.col - 1) << "}}}";
                    }
                }
            }
            oss << "]}";
            lsp_send(oss.str());
        } else if (method == "textDocument/hover") {
            std::string uri;
            json_extract_string(msg, "uri", uri);
            int64_t line = 0, ch = 0;
            size_t pos_off = msg.find("\"position\"");
            if (pos_off != std::string::npos) {
                json_extract_int(msg, "line", line, pos_off);
                json_extract_int(msg, "character", ch, pos_off);
            }
            std::string info;
            auto dit = docs.find(uri);
            if (dit != docs.end()) {
                SourceFile src(uri_to_path(uri), dit->second);
                std::string word = word_at_pos(src, static_cast<uint32_t>(std::max<int64_t>(0, line)),
                                               static_cast<uint32_t>(std::max<int64_t>(0, ch)));
                Diagnostics diags;
                Lexer lexer(src, diags);
                auto toks = lexer.tokenize();
                Parser parser(src, toks, diags);
                AstArena ast = parser.parse();
                if (!diags.has_errors()) {
                    Resolver resolver(src, ast, diags);
                    SemanticInfo sem = resolver.analyze();
                    if (!diags.has_errors()) {
                        OwnershipAnalyzer own(src, ast, sem, diags);
                        own.analyze();
                    }
                    auto fit = sem.fn_by_name.find(word);
                    if (fit != sem.fn_by_name.end()) {
                        const auto& sig = sem.functions[fit->second];
                        info = "fn " + sig.name + "(...) -> " + sem.type_name(sig.ret_type) +
                               " [effects: " + effects_str(sig.effects) + "]";
                    } else {
                        auto tit = sem.type_by_name.find(word);
                        if (tit != sem.type_by_name.end()) {
                            info = "type " + sem.type_name(tit->second);
                        }
                    }
                }
            }
            if (info.empty()) {
                auto dit = docs.find(uri);
                if (dit != docs.end()) {
                    SourceFile src(uri_to_path(uri), dit->second);
                    std::string word = word_at_pos(src, static_cast<uint32_t>(std::max<int64_t>(0, line)),
                                                   static_cast<uint32_t>(std::max<int64_t>(0, ch)));
                    const std::string current = canonical_lsp_path(src.path);
                    if (!word.empty()) {
                        for (const auto& rd : related_docs(uri)) {
                            if (rd.path == current) continue;
                            SourceFile rsrc(rd.path, rd.text);
                            Diagnostics rdiags;
                            Lexer rlexer(rsrc, rdiags);
                            auto rtoks = rlexer.tokenize();
                            Parser rparser(rsrc, rtoks, rdiags);
                            AstArena rast = rparser.parse();
                            if (rdiags.has_errors()) continue;
                            Resolver rresolver(rsrc, rast, rdiags);
                            SemanticInfo rsem = rresolver.analyze();
                            if (rdiags.has_errors()) continue;
                            auto fit = rsem.fn_by_name.find(word);
                            if (fit != rsem.fn_by_name.end()) {
                                const auto& sig = rsem.functions[fit->second];
                                info = "fn " + sig.name + "(...) -> " + rsem.type_name(sig.ret_type) +
                                       " [effects: " + effects_str(sig.effects) + "]";
                                break;
                            }
                            auto tit = rsem.type_by_name.find(word);
                            if (tit != rsem.type_by_name.end()) {
                                info = "type " + rsem.type_name(tit->second);
                                break;
                            }
                        }
                    }
                }
            }
            if (info.empty()) {
                lsp_send("{\"jsonrpc\":\"2.0\",\"id\":" + (id.empty() ? "null" : id) + ",\"result\":null}");
            } else {
                lsp_send("{\"jsonrpc\":\"2.0\",\"id\":" + (id.empty() ? "null" : id) +
                         ",\"result\":{\"contents\":{\"kind\":\"plaintext\",\"value\":\"" +
                         json_escape(info) + "\"}}}");
            }
        } else if (method == "textDocument/definition") {
            std::string uri;
            json_extract_string(msg, "uri", uri);
            int64_t line = 0, ch = 0;
            size_t pos_off = msg.find("\"position\"");
            if (pos_off != std::string::npos) {
                json_extract_int(msg, "line", line, pos_off);
                json_extract_int(msg, "character", ch, pos_off);
            }
            std::string loc = "null";
            auto dit = docs.find(uri);
            if (dit != docs.end()) {
                SourceFile src(uri_to_path(uri), dit->second);
                std::string word = word_at_pos(src, static_cast<uint32_t>(std::max<int64_t>(0, line)),
                                               static_cast<uint32_t>(std::max<int64_t>(0, ch)));
                if (!word.empty()) {
                    for (const auto& rd : related_docs(uri)) {
                        SourceFile rsrc(rd.path, rd.text);
                        Diagnostics diags;
                        Lexer lexer(rsrc, diags);
                        auto toks = lexer.tokenize();
                        Parser parser(rsrc, toks, diags);
                        AstArena ast = parser.parse();
                        if (ast.root == kInvalidId) continue;
                        const auto& root = ast.nodes[ast.root];
                        for (uint32_t i = 0; i < root.list_len; ++i) {
                            const auto& n = ast.nodes[ast.node_ids[root.list_start + i]];
                            if (rsrc.slice(n.name) == word) {
                                loc = lsp_location_json(rd.uri, rsrc, n.name.start, n.name.end);
                                break;
                            }
                        }
                        if (loc != "null") break;
                    }
                }
            }
            lsp_send("{\"jsonrpc\":\"2.0\",\"id\":" + (id.empty() ? "null" : id) + ",\"result\":" + loc + "}");
        } else if (method == "textDocument/completion") {
            std::string uri;
            json_extract_string(msg, "uri", uri);
            int64_t line = 0, ch = 0;
            size_t pos_off = msg.find("\"position\"");
            if (pos_off != std::string::npos) {
                json_extract_int(msg, "line", line, pos_off);
                json_extract_int(msg, "character", ch, pos_off);
            }
            std::ostringstream items;
            bool first = true;
            auto add_item = [&](const std::string& label, int kind) {
                if (!first) items << ",";
                first = false;
                items << "{\"label\":\"" << json_escape(label) << "\",\"kind\":" << kind << "}";
            };
            auto dit = docs.find(uri);
            if (dit != docs.end()) {
                SourceFile src(uri_to_path(uri), dit->second);
                uint32_t offset = offset_at_pos(src, static_cast<uint32_t>(std::max<int64_t>(0, line)),
                                                static_cast<uint32_t>(std::max<int64_t>(0, ch)));
                auto is_ident_char = [](char c) {
                    return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
                };
                size_t word_start = offset;
                while (word_start > 0 && is_ident_char(src.text[word_start - 1])) --word_start;
                size_t back = word_start;
                while (back > 0 && (src.text[back - 1] == ' ' || src.text[back - 1] == '\t')) --back;
                bool member_ctx = back > 0 && src.text[back - 1] == '.';
                if (member_ctx) {
                    static const char* methods[] = {
                        "len", "is_empty", "rfind", "contains", "push", "push_char",
                        "clear", "as_str", "get", "pop", "set", "slice", "as_slice",
                        "insert", "remove"};
                    for (const char* m : methods) add_item(m, 2);
                } else {
                    static const char* keywords[] = {
                        "fn", "let", "var", "const", "struct", "enum", "pub", "if", "else",
                        "while", "for", "in", "loop", "break", "continue", "return", "true",
                        "false", "read", "inout", "move", "as", "unsafe", "match", "trait",
                        "impl", "self", "comptime", "region", "scope", "extern", "use"};
                    for (const char* kw : keywords) add_item(kw, 14);
                    static const char* types[] = {
                        "i8", "i16", "i32", "i64", "i128", "u8", "u16", "u32", "u64",
                        "u128", "f32", "f64", "bool", "str", "cstr"};
                    for (const char* ty : types) add_item(ty, 22);
                    Diagnostics diags;
                    Lexer lexer(src, diags);
                    auto toks = lexer.tokenize();
                    Parser parser(src, toks, diags);
                    AstArena ast = parser.parse();
                    if (ast.root != kInvalidId) {
                        const auto& root = ast.nodes[ast.root];
                        for (uint32_t i = 0; i < root.list_len; ++i) {
                            const auto& n = ast.nodes[ast.node_ids[root.list_start + i]];
                            std::string name(src.slice(n.name));
                            if (name.empty()) continue;
                            if (n.kind == NodeKind::FnDecl) add_item(name, 3);
                            else if (n.kind == NodeKind::StructDecl) add_item(name, 22);
                            else if (n.kind == NodeKind::EnumDecl) add_item(name, 13);
                            else if (n.kind == NodeKind::ConstDecl) add_item(name, 21);
                            else if (n.kind == NodeKind::TraitDecl) add_item(name, 8);
                        }
                    }
                    const std::string current = canonical_lsp_path(src.path);
                    for (const auto& rd : related_docs(uri)) {
                        if (rd.path == current) continue;
                        SourceFile rsrc(rd.path, rd.text);
                        Diagnostics rdiags;
                        Lexer rlexer(rsrc, rdiags);
                        auto rtoks = rlexer.tokenize();
                        Parser rparser(rsrc, rtoks, rdiags);
                        AstArena rast = rparser.parse();
                        if (rast.root == kInvalidId) continue;
                        const auto& rroot = rast.nodes[rast.root];
                        for (uint32_t i = 0; i < rroot.list_len; ++i) {
                            const auto& n = rast.nodes[rast.node_ids[rroot.list_start + i]];
                            if (!n.is_pub()) continue;
                            std::string name(rsrc.slice(n.name));
                            if (name.empty()) continue;
                            if (n.kind == NodeKind::FnDecl) add_item(name, 3);
                            else if (n.kind == NodeKind::StructDecl) add_item(name, 22);
                            else if (n.kind == NodeKind::EnumDecl) add_item(name, 13);
                            else if (n.kind == NodeKind::ConstDecl) add_item(name, 21);
                            else if (n.kind == NodeKind::TraitDecl) add_item(name, 8);
                        }
                    }
                }
            }
            lsp_send("{\"jsonrpc\":\"2.0\",\"id\":" + (id.empty() ? "null" : id) +
                     ",\"result\":[" + items.str() + "]}");
        } else if (method == "textDocument/semanticTokens/full") {
            std::string uri;
            json_extract_string(msg, "uri", uri);
            std::string text;
            auto dit = docs.find(uri);
            if (dit != docs.end()) {
                text = dit->second;
            } else {
                load_document_text(uri_to_path(uri), text);
            }
            SourceFile src(uri_to_path(uri), text);
            std::vector<LspDocument> related = related_docs(uri);
            std::vector<int> data = lsp_semantic_token_data(src, related);
            std::ostringstream oss;
            oss << "{\"jsonrpc\":\"2.0\",\"id\":" << (id.empty() ? "null" : id) << ",\"result\":{\"data\":[";
            for (size_t i = 0; i < data.size(); ++i) {
                if (i > 0) oss << ",";
                oss << data[i];
            }
            oss << "]}}";
            lsp_send(oss.str());
        } else if (method == "textDocument/references") {
            std::string uri;
            json_extract_string(msg, "uri", uri);
            int64_t line = 0, ch = 0;
            size_t pos_off = msg.find("\"position\"");
            if (pos_off != std::string::npos) {
                json_extract_int(msg, "line", line, pos_off);
                json_extract_int(msg, "character", ch, pos_off);
            }
            bool include_declaration = true;
            size_t inc = msg.find("\"includeDeclaration\"");
            if (inc != std::string::npos) {
                size_t colon = msg.find(':', inc);
                if (colon != std::string::npos) {
                    size_t v = msg.find_first_not_of(" \t\r\n", colon + 1);
                    if (v != std::string::npos && msg.compare(v, 5, "false") == 0) include_declaration = false;
                }
            }
            std::string result = "[]";
            auto dit = docs.find(uri);
            if (dit != docs.end()) {
                SourceFile src(uri_to_path(uri), dit->second);
                std::string word = word_at_pos(src, static_cast<uint32_t>(std::max<int64_t>(0, line)),
                                               static_cast<uint32_t>(std::max<int64_t>(0, ch)));
                if (!word.empty()) {
                    const uint32_t off = offset_at_pos(src, static_cast<uint32_t>(std::max<int64_t>(0, line)),
                                                        static_cast<uint32_t>(std::max<int64_t>(0, ch)));
                    const int local_id = lsp_local_binding_at(src, word, off);
                    std::ostringstream oss;
                    oss << "[";
                    bool first = true;
                    auto append_doc = [&](const std::string& doc_uri, const SourceFile& doc_src,
                                           const std::vector<Span>& spans) {
                        for (const auto& sp : spans) {
                            if (!first) oss << ",";
                            first = false;
                            oss << lsp_location_json(doc_uri, doc_src, sp.start, sp.end);
                        }
                    };
                    if (local_id >= 0) {
                        append_doc(uri, src, lsp_local_references(src, word, local_id, include_declaration));
                    } else {
                        for (const auto& rd : related_docs(uri)) {
                            SourceFile rsrc(rd.path, rd.text);
                            append_doc(rd.uri, rsrc, lsp_top_level_references(rsrc, word, include_declaration));
                        }
                    }
                    oss << "]";
                    result = oss.str();
                }
            }
            lsp_send("{\"jsonrpc\":\"2.0\",\"id\":" + (id.empty() ? "null" : id) +
                     ",\"result\":" + result + "}");
        } else if (method == "textDocument/prepareRename") {
            std::string uri;
            json_extract_string(msg, "uri", uri);
            int64_t line = 0, ch = 0;
            size_t pos_off = msg.find("\"position\"");
            if (pos_off != std::string::npos) {
                json_extract_int(msg, "line", line, pos_off);
                json_extract_int(msg, "character", ch, pos_off);
            }
            std::string result = "null";
            auto dit = docs.find(uri);
            if (dit != docs.end()) {
                SourceFile src(uri_to_path(uri), dit->second);
                uint32_t off = offset_at_pos(src, static_cast<uint32_t>(std::max<int64_t>(0, line)),
                                             static_cast<uint32_t>(std::max<int64_t>(0, ch)));
                auto is_ident_char = [](char c) {
                    return std::isalnum(static_cast<unsigned char>(c)) || c == '_';
                };
                uint32_t a = off;
                uint32_t b = off;
                while (a > 0 && is_ident_char(src.text[a - 1])) --a;
                while (b < src.text.size() && is_ident_char(src.text[b])) ++b;
                if (a < b) {
                    std::string word = src.text.substr(a, b - a);
                    if (is_ident_name(word)) {
                        result = "{\"range\":" + lsp_range_json(src, a, b) +
                                 ",\"placeholder\":\"" + json_escape(word) + "\"}";
                    }
                }
            }
            lsp_send("{\"jsonrpc\":\"2.0\",\"id\":" + (id.empty() ? "null" : id) +
                     ",\"result\":" + result + "}");
        } else if (method == "textDocument/rename") {
            std::string uri;
            json_extract_string(msg, "uri", uri);
            std::string new_name;
            json_extract_string(msg, "newName", new_name);
            if (!is_ident_name(new_name)) {
                lsp_send("{\"jsonrpc\":\"2.0\",\"id\":" + (id.empty() ? "null" : id) +
                         ",\"error\":{\"code\":-32602,\"message\":\"Invalid new name\"}}");
                continue;
            }
            int64_t line = 0, ch = 0;
            size_t pos_off = msg.find("\"position\"");
            if (pos_off != std::string::npos) {
                json_extract_int(msg, "line", line, pos_off);
                json_extract_int(msg, "character", ch, pos_off);
            }
            std::string result = "null";
            auto dit = docs.find(uri);
            if (dit != docs.end()) {
                SourceFile src(uri_to_path(uri), dit->second);
                std::string word = word_at_pos(src, static_cast<uint32_t>(std::max<int64_t>(0, line)),
                                               static_cast<uint32_t>(std::max<int64_t>(0, ch)));
                if (!word.empty()) {
                    const uint32_t off = offset_at_pos(src, static_cast<uint32_t>(std::max<int64_t>(0, line)),
                                                        static_cast<uint32_t>(std::max<int64_t>(0, ch)));
                    const int local_id = lsp_local_binding_at(src, word, off);
                    std::vector<std::pair<std::string, std::pair<SourceFile, std::vector<Span>>>> edits;
                    if (local_id >= 0) {
                        edits.push_back({uri, {src, lsp_local_references(src, word, local_id, true)}});
                    } else {
                        for (const auto& rd : related_docs(uri)) {
                            SourceFile rsrc(rd.path, rd.text);
                            auto spans = lsp_top_level_references(rsrc, word, true);
                            if (!spans.empty()) edits.push_back({rd.uri, {rsrc, std::move(spans)}});
                        }
                    }
                    std::ostringstream oss;
                    oss << "{\"changes\":{";
                    bool first_file = true;
                    for (const auto& entry : edits) {
                        const auto& rd_uri = entry.first;
                        const SourceFile& rsrc = entry.second.first;
                        const auto& spans = entry.second.second;
                        if (spans.empty()) continue;
                        if (!first_file) oss << ",";
                        first_file = false;
                        oss << "\"" << json_escape(rd_uri) << "\":[";
                        bool first = true;
                        for (const auto& sp : spans) {
                            if (!first) oss << ",";
                            first = false;
                            oss << "{\"range\":" << lsp_range_json(rsrc, sp.start, sp.end)
                                << ",\"newText\":\"" << json_escape(new_name) << "\"}";
                        }
                        oss << "]";
                    }
                    oss << "}}";
                    if (!first_file) result = oss.str();
                }
            }
            lsp_send("{\"jsonrpc\":\"2.0\",\"id\":" + (id.empty() ? "null" : id) +
                     ",\"result\":" + result + "}");
        } else if (method == "shutdown") {
            lsp_send("{\"jsonrpc\":\"2.0\",\"id\":" + (id.empty() ? "null" : id) + ",\"result\":null}");
        } else if (method == "exit") {
            break;
        } else if (!id.empty()) {
            // Unhandled request: answer so the client does not hang.
            lsp_send("{\"jsonrpc\":\"2.0\",\"id\":" + id +
                     ",\"error\":{\"code\":-32601,\"message\":\"Method not found: " +
                     json_escape(method) + "\"}}");
        }
    }
    return 0;
}

} // namespace rime
