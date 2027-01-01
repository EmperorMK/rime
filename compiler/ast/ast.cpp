#include "compiler/ast/ast.hpp"

#include <sstream>

namespace rime {
namespace {

const char* mode_name(ParamMode m) {
    switch (m) {
        case ParamMode::Default: return "";
        case ParamMode::Read: return "read ";
        case ParamMode::Inout: return "inout ";
        case ParamMode::Move: return "move ";
    }
    return "";
}

const char* binop_name(BinOp op) {
    switch (op) {
        case BinOp::Add: return "+";
        case BinOp::Sub: return "-";
        case BinOp::Mul: return "*";
        case BinOp::Div: return "/";
        case BinOp::Mod: return "%";
        case BinOp::Eq: return "==";
        case BinOp::Ne: return "!=";
        case BinOp::Lt: return "<";
        case BinOp::Le: return "<=";
        case BinOp::Gt: return ">";
        case BinOp::Ge: return ">=";
        case BinOp::And: return "&&";
        case BinOp::Or: return "||";
        case BinOp::BitAnd: return "&";
        case BinOp::BitOr: return "|";
        case BinOp::BitXor: return "^";
        case BinOp::Assign: return "=";
        case BinOp::AddAssign: return "+=";
        case BinOp::SubAssign: return "-=";
        case BinOp::MulAssign: return "*=";
        case BinOp::DivAssign: return "/=";
        case BinOp::ModAssign: return "%=";
    }
    return "?";
}

const char* unop_name(UnOp op) {
    switch (op) {
        case UnOp::Neg: return "-";
        case UnOp::Not: return "!";
        case UnOp::BitNot: return "~";
    }
    return "?";
}

void dump_type(const AstArena& ast, const SourceFile& src, TypeRefId tid, std::ostringstream& out) {
    if (tid == kInvalidId || tid >= ast.types.size()) {
        out << "<inferred>";
        return;
    }
    const auto& t = ast.types[tid];
    if (t.kind == TypeRefKind::Unit) {
        out << "()";
    } else if (t.kind == TypeRefKind::Option) {
        dump_type(ast, src, ast.type_ids[t.args_start], out);
        out << "?";
    } else if (t.kind == TypeRefKind::Generic) {
        out << src.slice(t.name) << "<";
        for (uint32_t i = 0; i < t.args_len; ++i) {
            if (i > 0) out << ", ";
            dump_type(ast, src, ast.type_ids[t.args_start + i], out);
        }
        out << ">";
    } else if (t.kind == TypeRefKind::Function) {
        out << "fn(";
        for (uint32_t i = 0; i + 1 < t.args_len; ++i) {
            if (i > 0) out << ", ";
            dump_type(ast, src, ast.type_ids[t.args_start + i], out);
        }
        out << ") -> ";
        if (t.args_len > 0) dump_type(ast, src, ast.type_ids[t.args_start + t.args_len - 1], out);
        else out << "()";
    } else {
        out << src.slice(t.name);
    }
}

void dump_pattern(const AstArena& ast, const SourceFile& src, PatternId pid, std::ostringstream& out) {
    if (pid == kInvalidId || pid >= ast.patterns.size()) return;
    const auto& p = ast.patterns[pid];
    switch (p.kind) {
        case PatternKind::Wildcard: out << "_"; break;
        case PatternKind::Ident: out << src.slice(p.base_name); break;
        case PatternKind::IntLit:
            if (p.neg_int) out << "-";
            out << src.slice(p.span);
            break;
        case PatternKind::BoolLit: out << (p.bool_val ? "true" : "false"); break;
        case PatternKind::CharLit:
        case PatternKind::StringLit: out << src.slice(p.span); break;
        case PatternKind::Variant:
            out << src.slice(p.base_name);
            if (p.variant_name.len() > 0) out << "." << src.slice(p.variant_name);
            if (p.inner != kInvalidId) {
                out << "(";
                dump_pattern(ast, src, p.inner, out);
                out << ")";
            }
            break;
        case PatternKind::Or:
            for (uint32_t i = 0; i < p.list_len; ++i) {
                if (i > 0) out << " | ";
                dump_pattern(ast, src, ast.pattern_ids[p.list_start + i], out);
            }
            break;
    }
}

void dump_generics(const AstArena& ast, const SourceFile& src, uint32_t start, uint32_t len, std::ostringstream& out) {
    if (len == 0) return;
    out << "<";
    for (uint32_t i = 0; i < len; ++i) {
        if (i > 0) out << ", ";
        const auto& g = ast.gen_params[start + i];
        out << src.slice(g.name);
        if (g.bound.len() > 0) out << ": " << src.slice(g.bound);
    }
    out << ">";
}

static const char* vis_prefix(const Node& n) {
    switch (n.visibility) {
        case Visibility::Public: return "pub ";
        case Visibility::Package: return "pub(pkg) ";
        default: return "";
    }
}

void dump_node(const AstArena& ast, const SourceFile& src, NodeId id, int indent, std::ostringstream& out) {
    if (id == kInvalidId || id >= ast.nodes.size()) return;
    const auto& n = ast.nodes[id];
    for (int i = 0; i < indent; ++i) out << "  ";
    switch (n.kind) {
        case NodeKind::Program:
            out << "Program\n";
            for (uint32_t i = 0; i < n.list_len; ++i) {
                dump_node(ast, src, ast.node_ids[n.list_start + i], indent + 1, out);
            }
            break;
        case NodeKind::FnDecl:
            out << vis_prefix(n) << (n.is_extern ? "extern \"C\" " : "")
                << (n.is_async ? "async " : "")
                << (n.is_comptime ? "comptime " : "") << "fn " << src.slice(n.name);
            dump_generics(ast, src, n.gen_start, n.gen_len, out);
            out << "(";
            for (uint32_t i = 0; i < n.aux_len; ++i) {
                if (i > 0) out << ", ";
                const auto& p = ast.params[n.aux_start + i];
                out << mode_name(p.mode) << src.slice(p.name);
                if (!p.is_self) {
                    out << ": ";
                    dump_type(ast, src, p.type, out);
                }
            }
            out << ") -> ";
            dump_type(ast, src, n.type_ref, out);
            out << "\n";
            if (n.b != kInvalidId) dump_node(ast, src, n.b, indent + 1, out);
            break;
        case NodeKind::UseDecl: {
            out << "use " << src.slice(n.name);
            if (n.list_len > 0) {
                out << ".{";
                for (uint32_t i = 0; i < n.list_len; ++i) {
                    if (i > 0) out << ", ";
                    out << src.slice(ast.use_names[n.list_start + i]);
                }
                out << "}";
            }
            out << "\n";
            break;
        }
        case NodeKind::CIncludeDecl:
            out << "@c_include(" << src.slice(n.name) << ")\n";
            break;
        case NodeKind::StructDecl:
            if (n.c_name.len() > 0) out << "@c_name(" << src.slice(n.c_name) << ") ";
            out << vis_prefix(n) << "struct " << src.slice(n.name);
            dump_generics(ast, src, n.gen_start, n.gen_len, out);
            out << "\n";
            for (uint32_t i = 0; i < n.aux_len; ++i) {
                const auto& f = ast.fields[n.aux_start + i];
                for (int j = 0; j < indent + 1; ++j) out << "  ";
                out << (f.is_pub ? "pub " : "") << src.slice(f.name) << ": ";
                dump_type(ast, src, f.type, out);
                out << "\n";
            }
            break;
        case NodeKind::EnumDecl:
            out << vis_prefix(n) << "enum " << src.slice(n.name) << "\n";
            for (uint32_t i = 0; i < n.aux_len; ++i) {
                const auto& v = ast.variants[n.aux_start + i];
                for (int j = 0; j < indent + 1; ++j) out << "  ";
                out << src.slice(v.name);
                if (v.payload_type != kInvalidId) {
                    out << "(";
                    dump_type(ast, src, v.payload_type, out);
                    out << ")";
                }
                out << "\n";
            }
            break;
        case NodeKind::TraitDecl:
            out << vis_prefix(n) << "trait " << src.slice(n.name) << "\n";
            for (uint32_t i = 0; i < n.list_len; ++i) {
                dump_node(ast, src, ast.node_ids[n.list_start + i], indent + 1, out);
            }
            break;
        case NodeKind::ImplBlock:
            out << "impl " << src.slice(n.extra_name) << " for " << src.slice(n.name) << "\n";
            for (uint32_t i = 0; i < n.list_len; ++i) {
                dump_node(ast, src, ast.node_ids[n.list_start + i], indent + 1, out);
            }
            break;
        case NodeKind::ConstDecl:
            out << vis_prefix(n) << "const " << src.slice(n.name) << ": ";
            dump_type(ast, src, n.type_ref, out);
            out << "\n";
            dump_node(ast, src, n.a, indent + 1, out);
            break;
        case NodeKind::Block:
            out << "Block\n";
            for (uint32_t i = 0; i < n.list_len; ++i) {
                dump_node(ast, src, ast.node_ids[n.list_start + i], indent + 1, out);
            }
            break;
        case NodeKind::LetStmt:
        case NodeKind::VarStmt:
            out << (n.kind == NodeKind::LetStmt ? "Let " : "Var ") << src.slice(n.name) << ": ";
            dump_type(ast, src, n.type_ref, out);
            out << "\n";
            dump_node(ast, src, n.a, indent + 1, out);
            break;
        case NodeKind::ReturnStmt:
            out << "Return\n";
            if (n.a != kInvalidId) dump_node(ast, src, n.a, indent + 1, out);
            break;
        case NodeKind::IfStmt:
            out << "If\n";
            dump_node(ast, src, n.a, indent + 1, out);
            dump_node(ast, src, n.b, indent + 1, out);
            if (n.c != kInvalidId) dump_node(ast, src, n.c, indent + 1, out);
            break;
        case NodeKind::WhileStmt:
            out << "While\n";
            dump_node(ast, src, n.a, indent + 1, out);
            dump_node(ast, src, n.b, indent + 1, out);
            break;
        case NodeKind::LoopStmt:
            out << "Loop\n";
            dump_node(ast, src, n.b, indent + 1, out);
            break;
        case NodeKind::BreakStmt: out << "Break\n"; break;
        case NodeKind::ContinueStmt: out << "Continue\n"; break;
        case NodeKind::ExprStmt:
            out << "ExprStmt\n";
            dump_node(ast, src, n.a, indent + 1, out);
            break;
        case NodeKind::IntLit: out << "Int(" << src.slice(n.span) << ")\n"; break;
        case NodeKind::FloatLit: out << "Float(" << src.slice(n.span) << ")\n"; break;
        case NodeKind::StringLit: out << "String(" << src.slice(n.span) << ")\n"; break;
        case NodeKind::CharLit: out << "Char(" << src.slice(n.span) << ")\n"; break;
        case NodeKind::BoolLit: out << "Bool(" << (n.bool_val ? "true" : "false") << ")\n"; break;
        case NodeKind::UnitLit: out << "Unit()\n"; break;
        case NodeKind::ArrayLit:
            out << "Array\n";
            for (uint32_t i = 0; i < n.list_len; ++i) {
                dump_node(ast, src, ast.node_ids[n.list_start + i], indent + 1, out);
            }
            break;
        case NodeKind::Ident: out << "Ident(" << src.slice(n.name) << ")\n"; break;
        case NodeKind::Binary:
            out << "Binary(" << binop_name(n.bin_op) << ")\n";
            dump_node(ast, src, n.a, indent + 1, out);
            dump_node(ast, src, n.b, indent + 1, out);
            break;
        case NodeKind::Unary:
            out << "Unary(" << unop_name(n.un_op) << ")\n";
            dump_node(ast, src, n.a, indent + 1, out);
            break;
        case NodeKind::Call:
            out << "Call\n";
            dump_node(ast, src, n.a, indent + 1, out);
            for (uint32_t i = 0; i < n.list_len; ++i) {
                dump_node(ast, src, ast.node_ids[n.list_start + i], indent + 1, out);
            }
            break;
        case NodeKind::Index:
            out << "Index\n";
            dump_node(ast, src, n.a, indent + 1, out);
            dump_node(ast, src, n.b, indent + 1, out);
            break;
        case NodeKind::FieldAccess:
            out << "Field(." << src.slice(n.name) << ")\n";
            dump_node(ast, src, n.a, indent + 1, out);
            break;
        case NodeKind::StructLit:
            out << "StructLit(" << src.slice(n.name) << ")\n";
            for (uint32_t i = 0; i < n.aux_len; ++i) {
                const auto& fi = ast.field_inits[n.aux_start + i];
                for (int j = 0; j < indent + 1; ++j) out << "  ";
                out << src.slice(fi.name) << ":\n";
                dump_node(ast, src, fi.value, indent + 2, out);
            }
            break;
        case NodeKind::Cast:
            out << "Cast -> ";
            dump_type(ast, src, n.type_ref, out);
            out << "\n";
            dump_node(ast, src, n.a, indent + 1, out);
            break;
        case NodeKind::ModeArg:
            out << "ModeArg(" << mode_name(n.mode) << ")\n";
            dump_node(ast, src, n.a, indent + 1, out);
            break;
        case NodeKind::MatchExpr:
            out << "Match\n";
            dump_node(ast, src, n.a, indent + 1, out);
            for (uint32_t i = 0; i < n.list_len; ++i) {
                const auto& arm = ast.match_arms[n.list_start + i];
                for (int j = 0; j < indent + 1; ++j) out << "  ";
                out << "Arm ";
                dump_pattern(ast, src, arm.pattern, out);
                out << " =>\n";
                dump_node(ast, src, arm.body, indent + 2, out);
            }
            break;
        case NodeKind::TryExpr:
            out << "Try(?)\n";
            dump_node(ast, src, n.a, indent + 1, out);
            break;
        case NodeKind::AwaitExpr:
            out << "Await\n";
            dump_node(ast, src, n.a, indent + 1, out);
            break;
        case NodeKind::ComptimeExpr:
            out << "Comptime\n";
            dump_node(ast, src, n.b, indent + 1, out);
            break;
        case NodeKind::RegionExpr:
            out << "Region(" << src.slice(n.name) << ")\n";
            dump_node(ast, src, n.b, indent + 1, out);
            break;
        case NodeKind::ScopeExpr:
            out << "Scope(" << src.slice(n.name) << ")\n";
            dump_node(ast, src, n.b, indent + 1, out);
            break;
        case NodeKind::UnsafeExpr:
            out << "Unsafe\n";
            dump_node(ast, src, n.b, indent + 1, out);
            break;
    }
}

} // namespace

std::string dump_ast(const AstArena& ast, const SourceFile& src) {
    std::ostringstream out;
    dump_node(ast, src, ast.root, 0, out);
    return out.str();
}

} // namespace rime
