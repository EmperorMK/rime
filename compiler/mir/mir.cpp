#include "compiler/mir/mir.hpp"

#include <sstream>

namespace rime {
namespace {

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

void write_place(std::ostringstream& os, const MirPlace& p, const MirFn& fn) {
    if (p.local < fn.locals.size() && !fn.locals[p.local].name.empty()) {
        os << "_" << p.local << "(" << fn.locals[p.local].name << ")";
    } else {
        os << "_" << p.local;
    }
    for (const auto& pr : p.proj) {
        switch (pr.kind) {
            case MirProjection::Kind::Field: os << "." << pr.field_name; break;
            case MirProjection::Kind::OptionValue: os << ".value"; break;
            case MirProjection::Kind::ResultOk: os << ".ok"; break;
            case MirProjection::Kind::ResultErr: os << ".err"; break;
            case MirProjection::Kind::EnumPayload: os << "." << pr.field_name; break;
            case MirProjection::Kind::Deref: os << ".*"; break;
        }
    }
}

void write_const(std::ostringstream& os, const MirConst& c, const SemanticInfo& sem) {
    switch (c.kind) {
        case MirConstKind::Unit: os << "()"; break;
        case MirConstKind::Bool: os << (c.bool_val ? "true" : "false"); break;
        case MirConstKind::Int: os << c.int_val; break;
        case MirConstKind::Float: os << c.float_val; break;
        case MirConstKind::Char: os << c.text; break;
        case MirConstKind::Str: os << c.text; break;
        case MirConstKind::CStr: os << c.text; break;
        case MirConstKind::GlobalConst: os << "const(" << c.text << ")"; break;
        case MirConstKind::EnumUnitTag:
            if (c.enum_idx < sem.enums.size()) {
                os << sem.enums[c.enum_idx].name << "." << sem.enums[c.enum_idx].variants[c.variant_idx].name;
            } else {
                os << "tag(" << c.variant_idx << ")";
            }
            break;
        case MirConstKind::OptionNone: os << "None"; break;
        case MirConstKind::FnAddr: os << "fn(" << c.text << ")"; break;
    }
}

void write_op(std::ostringstream& os, const MirOperand& op, const MirFn& fn, const SemanticInfo& sem) {
    switch (op.kind) {
        case MirOperandKind::Copy:
            os << "copy ";
            write_place(os, op.place, fn);
            break;
        case MirOperandKind::Move:
            os << "move ";
            write_place(os, op.place, fn);
            break;
        case MirOperandKind::AddrOf:
            os << "&";
            write_place(os, op.place, fn);
            break;
        case MirOperandKind::Const:
            write_const(os, op.constant, sem);
            break;
    }
}

void write_rvalue(std::ostringstream& os, const MirRvalue& rv, const MirFn& fn, const SemanticInfo& sem) {
    switch (rv.kind) {
        case MirRvalueKind::Use:
            write_op(os, rv.a, fn, sem);
            break;
        case MirRvalueKind::Binary:
            write_op(os, rv.a, fn, sem);
            os << " " << binop_name(rv.bin_op) << " ";
            write_op(os, rv.b, fn, sem);
            break;
        case MirRvalueKind::Unary:
            os << (rv.un_op == UnOp::Neg ? "-" : (rv.un_op == UnOp::Not ? "!" : "~"));
            write_op(os, rv.a, fn, sem);
            break;
        case MirRvalueKind::Cast:
            write_op(os, rv.a, fn, sem);
            os << " as " << sem.type_name(rv.type_id);
            break;
        case MirRvalueKind::StructLit:
            os << sem.type_name(rv.type_id) << " { ";
            for (size_t i = 0; i < rv.fields.size(); ++i) {
                if (i > 0) os << ", ";
                os << rv.fields[i].name << ": ";
                write_op(os, rv.fields[i].value, fn, sem);
            }
            os << " }";
            break;
        case MirRvalueKind::VariantCtor:
            if (rv.target_id < sem.enums.size()) {
                os << sem.enums[rv.target_id].name << "." << sem.enums[rv.target_id].variants[rv.variant_idx].name << "(";
                if (rv.a.type_id != 0) write_op(os, rv.a, fn, sem);
                os << ")";
            } else {
                os << "variant()";
            }
            break;
        case MirRvalueKind::OptionSome:
            os << "Some(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::ResultOk:
            os << "Ok(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::ResultErr:
            os << "Err(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::RegionNew:
            os << "region_new()";
            break;
        case MirRvalueKind::RegionAlloc:
            os << "region_alloc(_" << rv.arena_local << ", ";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::RegionRead:
            os << "region_read(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::OptionIsSome:
            os << "is_some(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::ResultIsOk:
            os << "is_ok(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::EnumTag:
            os << "discriminant(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::ScopeNew:
            os << "scope_new()";
            break;
        case MirRvalueKind::ScopeIsCancelled:
            os << "scope_is_cancelled(_" << rv.arena_local << ")";
            break;
        case MirRvalueKind::TaskJoin:
            os << "task_join(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::ChanNew:
            os << "chan_new<" << sem.type_name(rv.elem_type) << ">(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::ChanSend:
            os << "chan_send(";
            write_op(os, rv.a, fn, sem);
            os << ", ";
            write_op(os, rv.b, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::ChanRecv:
            os << "chan_recv(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::AtomicNew:
            os << "atomic_i64_new(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::AtomicLoad:
            os << "atomic_i64_load(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::AtomicAdd:
            os << "atomic_i64_add(";
            write_op(os, rv.a, fn, sem);
            os << ", ";
            write_op(os, rv.b, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::ArgsLen:
            os << "args_len(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::ArgsGet:
            os << "args_get(";
            write_op(os, rv.a, fn, sem);
            os << ", ";
            write_op(os, rv.b, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::ArgsIndex:
            os << "args_index(";
            write_op(os, rv.a, fn, sem);
            os << ", ";
            write_op(os, rv.b, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::StdinReadLine:
            os << "stdin_read_line()";
            break;
        case MirRvalueKind::StdinReadAll:
            os << "stdin_read_all()";
            break;
        case MirRvalueKind::FileOpen:
            os << "file_open(";
            write_op(os, rv.a, fn, sem);
            os << ", ";
            write_op(os, rv.b, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::FileIsOpen:
            os << "file_is_open(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::FileReadLine:
            os << "file_read_line(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::FileReadAll:
            os << "file_read_all(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::FileWrite:
            os << "file_write(";
            write_op(os, rv.a, fn, sem);
            os << ", ";
            write_op(os, rv.b, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::FileSeek:
            os << "file_seek(";
            write_op(os, rv.a, fn, sem);
            os << ", ";
            write_op(os, rv.b, fn, sem);
            os << ", ";
            write_op(os, rv.c, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::FileTell:
            os << "file_tell(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::TcpConnect:
            os << "tcp_connect(";
            write_op(os, rv.a, fn, sem);
            os << ", ";
            write_op(os, rv.b, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::TcpIsOpen:
            os << "tcp_is_open(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::TcpSend:
            os << "tcp_send(";
            write_op(os, rv.a, fn, sem);
            os << ", ";
            write_op(os, rv.b, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::TcpRecv:
            os << "tcp_recv(";
            write_op(os, rv.a, fn, sem);
            os << ", ";
            write_op(os, rv.b, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::TcpListen:
            os << "tcp_listen(";
            write_op(os, rv.a, fn, sem);
            os << ", ";
            write_op(os, rv.b, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::TcpAccept:
            os << "tcp_accept(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::TcpListenerPort:
            os << "tcp_listener_port(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::TcpListenerIsOpen:
            os << "tcp_listener_is_open(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::UdpBind:
            os << "udp_bind(";
            write_op(os, rv.a, fn, sem);
            os << ", ";
            write_op(os, rv.b, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::UdpConnect:
            os << "udp_connect(";
            write_op(os, rv.a, fn, sem);
            os << ", ";
            write_op(os, rv.b, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::UdpIsOpen:
            os << "udp_is_open(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::UdpPort:
            os << "udp_port(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::UdpSend:
            os << "udp_send(";
            write_op(os, rv.a, fn, sem);
            os << ", ";
            write_op(os, rv.b, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::UdpSendTo:
            os << "udp_send_to(";
            write_op(os, rv.a, fn, sem);
            os << ", ";
            write_op(os, rv.b, fn, sem);
            os << ", ";
            write_op(os, rv.c, fn, sem);
            os << ", ";
            if (!rv.fields.empty()) write_op(os, rv.fields[0].value, fn, sem);
            else os << "<missing>";
            os << ")";
            break;
        case MirRvalueKind::UdpRecv:
            os << "udp_recv(";
            write_op(os, rv.a, fn, sem);
            os << ", ";
            write_op(os, rv.b, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::TlsConnect:
            os << "tls_connect(";
            write_op(os, rv.a, fn, sem);
            os << ", ";
            write_op(os, rv.b, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::TlsConnectInsecure:
            os << "tls_connect_insecure(";
            write_op(os, rv.a, fn, sem);
            os << ", ";
            write_op(os, rv.b, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::TlsIsOpen:
            os << "tls_is_open(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::TlsSend:
            os << "tls_send(";
            write_op(os, rv.a, fn, sem);
            os << ", ";
            write_op(os, rv.b, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::TlsRecv:
            os << "tls_recv(";
            write_op(os, rv.a, fn, sem);
            os << ", ";
            write_op(os, rv.b, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::TlsListen:
            os << "tls_listen(";
            write_op(os, rv.a, fn, sem);
            os << ", ";
            write_op(os, rv.b, fn, sem);
            os << ", ";
            write_op(os, rv.c, fn, sem);
            os << ", ";
            if (!rv.fields.empty()) write_op(os, rv.fields[0].value, fn, sem);
            else os << "<none>";
            os << ")";
            break;
        case MirRvalueKind::TlsListenerAccept:
            os << "tls_listener_accept(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::TlsListenerPort:
            os << "tls_listener_port(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::TlsListenerIsOpen:
            os << "tls_listener_is_open(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::StringNew:
            os << "string_new()";
            break;
        case MirRvalueKind::StringFrom:
            os << "string_from(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::StringLen:
            os << "string_len(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::StringIsEmpty:
            os << "string_is_empty(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::StringAsStr:
            os << "string_as_str(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::StrSlice:
            os << "str_slice(";
            write_op(os, rv.a, fn, sem);
            os << ", ";
            write_op(os, rv.b, fn, sem);
            os << ", ";
            write_op(os, rv.c, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::StrFind:
            os << "str_find(";
            write_op(os, rv.a, fn, sem);
            os << ", ";
            write_op(os, rv.b, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::StrRFind:
            os << "str_rfind(";
            write_op(os, rv.a, fn, sem);
            os << ", ";
            write_op(os, rv.b, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::StrContains:
            os << "str_contains(";
            write_op(os, rv.a, fn, sem);
            os << ", ";
            write_op(os, rv.b, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::StrLen:
            os << "str_len(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::StrIsEmpty:
            os << "str_is_empty(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::StrStartsWith:
            os << "str_starts_with(";
            write_op(os, rv.a, fn, sem);
            os << ", ";
            write_op(os, rv.b, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::StrEndsWith:
            os << "str_ends_with(";
            write_op(os, rv.a, fn, sem);
            os << ", ";
            write_op(os, rv.b, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::StrTrim:
            os << "str_trim(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::StrParseI64:
            os << "str_parse_i64(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::StrToCStr:
            os << "to_cstr(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::CStrToStr:
            os << "cstr_to_str(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::VecNew:
            os << "vec_new(";
            write_op(os, rv.a, fn, sem);
            os << ", elem=";
            os << sem.type_name(rv.elem_type);
            os << ")";
            break;
        case MirRvalueKind::VecLen:
            os << "vec_len(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::VecCapacity:
            os << "vec_capacity(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::VecIsEmpty:
            os << "vec_is_empty(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::VecGet:
            os << "vec_get(";
            write_op(os, rv.a, fn, sem);
            os << ", ";
            write_op(os, rv.b, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::VecIndex:
            os << "vec_index(";
            write_op(os, rv.a, fn, sem);
            os << ", ";
            write_op(os, rv.b, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::VecPop:
            os << "vec_pop(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::VecSet:
            os << "vec_set(";
            write_op(os, rv.a, fn, sem);
            os << ", ";
            write_op(os, rv.b, fn, sem);
            os << ", ";
            write_op(os, rv.c, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::VecAsSlice:
            os << "vec_as_slice(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::VecSlice:
            os << "vec_slice(";
            write_op(os, rv.a, fn, sem);
            os << ", ";
            write_op(os, rv.b, fn, sem);
            os << ", ";
            write_op(os, rv.c, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::SliceLen:
            os << "slice_len(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::SliceIsEmpty:
            os << "slice_is_empty(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::SliceGet:
            os << "slice_get(";
            write_op(os, rv.a, fn, sem);
            os << ", ";
            write_op(os, rv.b, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::MapNew:
            os << "map_new(";
            write_op(os, rv.a, fn, sem);
            os << ", key=";
            os << sem.type_name(sem.types[rv.type_id].key_type);
            os << ", val=";
            os << sem.type_name(sem.types[rv.type_id].elem_type);
            os << ")";
            break;
        case MirRvalueKind::MapLen:
            os << "map_len(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::MapIsEmpty:
            os << "map_is_empty(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::MapGet:
            os << "map_get(";
            write_op(os, rv.a, fn, sem);
            os << ", ";
            write_op(os, rv.b, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::MapContains:
            os << "map_contains(";
            write_op(os, rv.a, fn, sem);
            os << ", ";
            write_op(os, rv.b, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::MapRemove:
            os << "map_remove(";
            write_op(os, rv.a, fn, sem);
            os << ", ";
            write_op(os, rv.b, fn, sem);
            os << ")";
            break;
        case MirRvalueKind::MapKeys:
            os << "map_keys(";
            write_op(os, rv.a, fn, sem);
            os << ")";
            break;
    }
}

} // namespace

std::string dump_mir(const MirProgram& prog, const SemanticInfo& sem) {
    std::ostringstream os;
    for (const auto& fn : prog.functions) {
        os << "fn " << fn.name << "(";
        for (size_t i = 0; i < fn.param_locals.size(); ++i) {
            if (i > 0) os << ", ";
            const auto& l = fn.locals[fn.param_locals[i]];
            os << "_" << l.id;
            if (!l.name.empty()) os << "(" << l.name << ")";
            os << ": " << (l.is_inout ? "inout " : "") << sem.type_name(l.type_id);
        }
        os << ") -> " << sem.type_name(fn.ret_type) << " {\n";
        for (const auto& l : fn.locals) {
            if (l.is_param) continue;
            os << "    let _" << l.id;
            if (!l.name.empty()) os << "(" << l.name << ")";
            os << ": " << (l.is_arena ? "Arena" : (l.is_conc_scope ? "Scope" : sem.type_name(l.type_id))) << "\n";
        }
        for (const auto& bb : fn.blocks) {
            if (!bb.alive) continue;
            os << "  bb" << bb.id << ":\n";
            for (const auto& st : bb.stmts) {
                if (st.kind == MirStmtKind::Nop) continue;
                os << "    ";
                switch (st.kind) {
                    case MirStmtKind::Assign:
                        write_place(os, st.lhs, fn);
                        os << " = ";
                        write_rvalue(os, st.rhs, fn, sem);
                        break;
                    case MirStmtKind::CompoundAssign:
                        write_place(os, st.lhs, fn);
                        os << " " << binop_name(st.compound_op) << " ";
                        write_op(os, st.op, fn, sem);
                        break;
                    case MirStmtKind::RegionWrite:
                        os << "region_write(";
                        write_op(os, st.rhs.a, fn, sem);
                        os << ", ";
                        write_op(os, st.rhs.b, fn, sem);
                        os << ")";
                        break;
                    case MirStmtKind::RegionFree:
                        os << "region_free(_" << st.local << ")";
                        break;
                    case MirStmtKind::Drop:
                        os << "drop(_" << st.local << ")";
                        break;
                    case MirStmtKind::Print:
                        os << (st.newline ? "println(" : "print(");
                        write_op(os, st.op, fn, sem);
                        os << ")";
                        break;
                    case MirStmtKind::ScopeSpawn:
                        os << "_" << st.spawn_dest << " = " << (st.spawn_lazy ? "scope_defer(" : "scope_spawn(")
                           << "_" << st.spawn_scope_local << ", ";
                        if (st.spawn_fn_idx < sem.functions.size()) os << sem.functions[st.spawn_fn_idx].name;
                        else os << "fn#" << st.spawn_fn_idx;
                        os << "(";
                        for (size_t ai = 0; ai < st.spawn_args.size(); ++ai) {
                            if (ai > 0) os << ", ";
                            write_op(os, st.spawn_args[ai], fn, sem);
                        }
                        os << "))";
                        break;
                    case MirStmtKind::ScopeCancel:
                        os << "scope_cancel(_" << st.local << ")";
                        break;
                    case MirStmtKind::ScopeFree:
                        os << "scope_free(_" << st.local << ")";
                        break;
                    case MirStmtKind::ChanClose:
                        os << "chan_close(";
                        write_op(os, st.op, fn, sem);
                        os << ")";
                        break;
                    case MirStmtKind::ChanFree:
                        os << "chan_free(_" << st.local << ")";
                        break;
                    case MirStmtKind::AtomicStore:
                        os << "atomic_i64_store(";
                        write_op(os, st.rhs.a, fn, sem);
                        os << ", ";
                        write_op(os, st.rhs.b, fn, sem);
                        os << ")";
                        break;
                    case MirStmtKind::AtomicFree:
                        os << "atomic_i64_free(_" << st.local << ")";
                        break;
                    case MirStmtKind::FileFlush:
                        os << "file_flush(";
                        write_op(os, st.op, fn, sem);
                        os << ")";
                        break;
                    case MirStmtKind::FileClose:
                        os << "file_close(";
                        write_op(os, st.op, fn, sem);
                        os << ")";
                        break;
                    case MirStmtKind::FileFree:
                        os << "file_free(_" << st.local << ")";
                        break;
                    case MirStmtKind::TcpClose:
                        os << "tcp_close(";
                        write_op(os, st.op, fn, sem);
                        os << ")";
                        break;
                    case MirStmtKind::TcpFree:
                        os << "tcp_free(_" << st.local << ")";
                        break;
                    case MirStmtKind::TcpListenerClose:
                        os << "tcp_listener_close(";
                        write_op(os, st.op, fn, sem);
                        os << ")";
                        break;
                    case MirStmtKind::TcpListenerFree:
                        os << "tcp_listener_free(_" << st.local << ")";
                        break;
                    case MirStmtKind::UdpClose:
                        os << "udp_close(";
                        write_op(os, st.op, fn, sem);
                        os << ")";
                        break;
                    case MirStmtKind::UdpFree:
                        os << "udp_free(_" << st.local << ")";
                        break;
                    case MirStmtKind::TlsClose:
                        os << "tls_close(";
                        write_op(os, st.op, fn, sem);
                        os << ")";
                        break;
                    case MirStmtKind::TlsFree:
                        os << "tls_free(_" << st.local << ")";
                        break;
                    case MirStmtKind::TlsListenerClose:
                        os << "tls_listener_close(";
                        write_op(os, st.op, fn, sem);
                        os << ")";
                        break;
                    case MirStmtKind::TlsListenerFree:
                        os << "tls_listener_free(_" << st.local << ")";
                        break;
                    case MirStmtKind::StringPush:
                        os << "string_push(";
                        write_op(os, st.rhs.a, fn, sem);
                        os << ", ";
                        write_op(os, st.rhs.b, fn, sem);
                        os << ")";
                        break;
                    case MirStmtKind::StringPushChar:
                        os << "string_push_char(";
                        write_op(os, st.rhs.a, fn, sem);
                        os << ", ";
                        write_op(os, st.rhs.b, fn, sem);
                        os << ")";
                        break;
                    case MirStmtKind::StringClear:
                        os << "string_clear(";
                        write_op(os, st.op, fn, sem);
                        os << ")";
                        break;
                    case MirStmtKind::StringFree:
                        os << "string_free(_" << st.local << ")";
                        break;
                    case MirStmtKind::VecPush:
                        os << "vec_push(";
                        write_op(os, st.rhs.a, fn, sem);
                        os << ", ";
                        write_op(os, st.rhs.b, fn, sem);
                        os << ")";
                        break;
                    case MirStmtKind::VecClear:
                        os << "vec_clear(";
                        write_op(os, st.op, fn, sem);
                        os << ")";
                        break;
                    case MirStmtKind::VecFree:
                        os << "vec_free(_" << st.local << ")";
                        break;
                    case MirStmtKind::SliceFree:
                        os << "slice_free(_" << st.local << ")";
                        break;
                    case MirStmtKind::MapInsert:
                        os << "map_insert(";
                        write_op(os, st.rhs.a, fn, sem);
                        os << ", ";
                        write_op(os, st.rhs.b, fn, sem);
                        os << ", ";
                        write_op(os, st.rhs.c, fn, sem);
                        os << ")";
                        break;
                    case MirStmtKind::MapClear:
                        os << "map_clear(";
                        write_op(os, st.op, fn, sem);
                        os << ")";
                        break;
                    case MirStmtKind::MapFree:
                        os << "map_free(_" << st.local << ")";
                        break;
                    case MirStmtKind::Nop:
                        break;
                }
                os << "\n";
            }
            os << "    ";
            switch (bb.term.kind) {
                case MirTermKind::Goto:
                    os << "goto -> bb" << bb.term.target;
                    break;
                case MirTermKind::Branch:
                    os << "switchBool(";
                    write_op(os, bb.term.cond, fn, sem);
                    os << ") -> [true: bb" << bb.term.target << ", false: bb" << bb.term.else_target << "]";
                    break;
                case MirTermKind::Call:
                    if (bb.term.has_call_dest) {
                        write_place(os, bb.term.call_dest, fn);
                        os << " = ";
                    }
                    os << sem.functions[bb.term.fn_idx].name << "(";
                    for (size_t i = 0; i < bb.term.args.size(); ++i) {
                        if (i > 0) os << ", ";
                        write_op(os, bb.term.args[i], fn, sem);
                    }
                    os << ") -> bb" << bb.term.target;
                    break;
                case MirTermKind::Return:
                    os << "return";
                    if (bb.term.has_ret_val) {
                        os << " ";
                        write_op(os, bb.term.ret_val, fn, sem);
                    }
                    break;
                case MirTermKind::Unreachable:
                    os << "unreachable";
                    break;
                case MirTermKind::None:
                    os << "<unterminated>";
                    break;
            }
            os << "\n";
        }
        os << "}\n\n";
    }
    return os.str();
}

void count_mir_size(const MirProgram& prog, size_t& out_blocks, size_t& out_stmts) {
    out_blocks = 0;
    out_stmts = 0;
    for (const auto& fn : prog.functions) {
        for (const auto& bb : fn.blocks) {
            if (!bb.alive) continue;
            ++out_blocks;
            for (const auto& st : bb.stmts) {
                if (st.kind != MirStmtKind::Nop) ++out_stmts;
            }
        }
    }
}

} // namespace rime
