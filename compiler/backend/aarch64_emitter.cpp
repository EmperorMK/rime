#include "compiler/backend/aarch64_emitter.hpp"

#include <algorithm>
#include <cstring>

namespace rime {
namespace a64 {

bool is_integer_kind(TypeKind k) {
    switch (k) {
        case TypeKind::I8: case TypeKind::I16: case TypeKind::I32:
        case TypeKind::I64: case TypeKind::Isize:
        case TypeKind::U8: case TypeKind::U16: case TypeKind::U32:
        case TypeKind::U64: case TypeKind::Usize:
        case TypeKind::Bool: case TypeKind::Char:
            return true;
        default:
            return false;
    }
}

bool is_signed_kind(TypeKind k) {
    switch (k) {
        case TypeKind::I8: case TypeKind::I16: case TypeKind::I32:
        case TypeKind::I64: case TypeKind::Isize:
            return true;
        default:
            return false;
    }
}

bool is_float_kind(TypeKind k) {
    return k == TypeKind::F32 || k == TypeKind::F64;
}

bool is_aggregate_kind(TypeKind k) {
    return k == TypeKind::Struct || k == TypeKind::Enum ||
           k == TypeKind::Option || k == TypeKind::Result;
}

int align_up(int v, int a) {
    return a ? (v + a - 1) / a * a : v;
}

static bool is_supported_value_kind(TypeKind k) {
    if (is_integer_kind(k) || is_float_kind(k)) return true;
    if (k == TypeKind::Str || k == TypeKind::CStr ||
        k == TypeKind::Unit) return true;
    if (is_aggregate_kind(k)) return true;
    switch (k) {
        case TypeKind::Args: case TypeKind::File: case TypeKind::String:
        case TypeKind::Vec: case TypeKind::Slice: case TypeKind::Map:
        case TypeKind::TcpStream: case TypeKind::TcpListener:
        case TypeKind::TlsStream: case TypeKind::UdpSocket: case TypeKind::TlsListener: case TypeKind::Channel:
        case TypeKind::AtomicI64: case TypeKind::Task:
        case TypeKind::RegionRef: case TypeKind::Function:
            return true;
        default:
            return false;
    }
}

int param_slot_size(TypeId t, Layouts& layouts, const SemanticInfo& sem) {
    if (t >= sem.types.size()) return 8;
    TypeKind k = sem.types[t].kind;
    if (k == TypeKind::Str) return 16;
    if (is_aggregate_kind(k)) {
        return std::max(8, align_up(static_cast<int>(layouts.of(t).size), 8));
    }
    return 8;
}

std::vector<int> param_offsets(const FnSig& sig, Layouts& layouts,
                                const SemanticInfo& sem) {
    std::vector<int> offs;
    int cur = 0;
    for (TypeId t : sig.param_types) {
        offs.push_back(cur);
        cur += param_slot_size(t, layouts, sem);
        cur = align_up(cur, 8);
    }
    return offs;
}

Layout Layouts::of(TypeId t) {
    auto it = memo_.find(t);
    if (it != memo_.end()) return it->second;
    Layout l = compute(t);
    memo_[t] = l;
    return l;
}

uint32_t Layouts::field_offset(TypeId t, const std::string& name) {
    of(t);
    auto it = field_offsets_.find(t);
    if (it == field_offsets_.end()) return 0;
    auto f = it->second.find(name);
    return f == it->second.end() ? 0 : f->second;
}

uint32_t Layouts::enum_payload_offset(TypeId t, const std::string& field_name) {
    of(t);
    const auto& ti = sem_.types[t];
    if (ti.kind != TypeKind::Enum) return 0;
    const auto& en = sem_.enums[ti.decl_id];
    std::string want = field_name;
    if (want.rfind("v_", 0) == 0) want = want.substr(2);
    for (const auto& v : en.variants) {
        if (v.name == want) return enum_union_offsets_[t];
    }
    return enum_union_offsets_[t];
}

uint32_t Layouts::option_value_offset(TypeId t) {
    of(t);
    return option_value_[t];
}

uint32_t Layouts::result_data_offset(TypeId t) {
    of(t);
    return result_data_[t];
}

Layout Layouts::compute(TypeId t) {
    if (t >= sem_.types.size()) return {};
    const auto& ti = sem_.types[t];
    switch (ti.kind) {
        case TypeKind::Unit: return {0, 1};
        case TypeKind::Bool: case TypeKind::I8: case TypeKind::U8: return {1, 1};
        case TypeKind::I16: case TypeKind::U16: return {2, 2};
        case TypeKind::I32: case TypeKind::U32: case TypeKind::F32:
        case TypeKind::Char: return {4, 4};
        case TypeKind::I64: case TypeKind::U64: case TypeKind::Isize:
        case TypeKind::Usize: case TypeKind::F64: return {8, 8};
        case TypeKind::Str: return {16, 8};
        case TypeKind::Struct: {
            const auto& st = sem_.structs[ti.decl_id];
            if (st.fields.empty()) return {1, 1};
            uint32_t off = 0, align = 1;
            auto& offsets = field_offsets_[t];
            for (const auto& f : st.fields) {
                Layout fl = of(f.type_id);
                off = static_cast<uint32_t>(align_up(static_cast<int>(off),
                                                      static_cast<int>(fl.align)));
                offsets[f.name] = off;
                off += fl.size;
                align = std::max(align, fl.align);
            }
            return {static_cast<uint32_t>(align_up(static_cast<int>(off),
                                                    static_cast<int>(align))), align};
        }
        case TypeKind::Enum: {
            const auto& en = sem_.enums[ti.decl_id];
            if (!en.has_payload) return {4, 4};
            uint32_t align = 4;
            for (const auto& v : en.variants) {
                if (v.payload_type != kInvalidId)
                    align = std::max(align, of(v.payload_type).align);
            }
            uint32_t union_off = static_cast<uint32_t>(align_up(4, static_cast<int>(align)));
            enum_union_offsets_[t] = union_off;
            uint32_t max_size = 0;
            for (const auto& v : en.variants) {
                if (v.payload_type != kInvalidId)
                    max_size = std::max(max_size, of(v.payload_type).size);
            }
            return {static_cast<uint32_t>(align_up(static_cast<int>(union_off + max_size),
                                                    static_cast<int>(align))), align};
        }
        case TypeKind::Option: {
            bool has_value = (ti.elem_type != sem_.unit_type());
            Layout el = of(ti.elem_type);
            uint32_t off = 1;
            uint32_t align = std::max<uint32_t>(1, el.align);
            if (has_value) {
                off = static_cast<uint32_t>(align_up(1, static_cast<int>(el.align)));
                option_value_[t] = off;
            }
            return {static_cast<uint32_t>(align_up(
                        static_cast<int>(off + (has_value ? el.size : 0)),
                        static_cast<int>(align))), align};
        }
        case TypeKind::Result: {
            Layout el = of(ti.elem_type);
            Layout er = of(ti.err_type);
            uint32_t align = std::max({1u, el.align, er.align});
            uint32_t off = static_cast<uint32_t>(align_up(1, static_cast<int>(align)));
            result_data_[t] = off;
            return {static_cast<uint32_t>(align_up(
                        static_cast<int>(off + std::max(el.size, er.size)),
                        static_cast<int>(align))), align};
        }
        default:
            return {8, 8};
    }
}

FnEmitter::FnEmitter(const MirFn& fn, const SemanticInfo& sem, Layouts& layouts,
                       std::ostringstream& text, std::ostringstream& rodata,
                       std::map<std::string, std::string>& str_labels,
                       size_t& str_counter, const MirProgram& prog,
                       NativeTargetOS target_os,
                       SchedulerMode scheduler_mode)
    : fn_(fn), sem_(sem), layouts_(layouts), text_(text), rodata_(rodata),
      str_labels_(str_labels), str_counter_(str_counter), target_os_(target_os),
      prog_(prog), sched_(scheduler_mode) {}

bool FnEmitter::fail(const std::string& msg) {
    if (ok_) {
        ok_ = false;
        error_ = msg;
    }
    return false;
}

TypeKind FnEmitter::kind_of(TypeId t) const {
    if (t >= sem_.types.size()) return TypeKind::Error;
    return sem_.types[t].kind;
}

std::string FnEmitter::bb_label(BlockId id) const {
    return ".L" + fn_.c_name + "_bb" + std::to_string(id);
}

std::string FnEmitter::ret_label() const {
    return ".L" + fn_.c_name + "_ret";
}

std::string FnEmitter::new_label(const std::string& prefix) {
    return ".L" + fn_.c_name + "_" + prefix + "_" + std::to_string(local_label_++);
}

std::string FnEmitter::str_label_for(const std::string& raw) {
    auto it = str_labels_.find(raw);
    if (it != str_labels_.end()) return it->second;
    std::string lbl = ".Lstr" + std::to_string(str_counter_++);
    str_labels_.emplace(raw, lbl);
    rodata_ << lbl << ": .string " << raw << "\n";
    rodata_ << ".set " << lbl << "_len, . - " << lbl << " - 1\n";
    return lbl;
}

void FnEmitter::emit_mov_imm(const std::string& reg, uint64_t value) {
    bool first = true;
    for (int shift = 0; shift < 64; shift += 16) {
        uint16_t part = static_cast<uint16_t>((value >> shift) & 0xFFFFULL);
        if (part == 0) continue;
        text_ << (first ? "    movz " : "    movk ") << reg << ", #" << part;
        if (shift != 0) text_ << ", lsl #" << shift;
        text_ << "\n";
        first = false;
    }
    if (first) text_ << "    mov " << reg << ", #0\n";
}

void FnEmitter::emit_addr_dist(const std::string& reg, int dist) {
    if (dist <= 4095) {
        text_ << "    sub " << reg << ", x29, #" << dist << "\n";
    } else {
        emit_mov_imm(reg, static_cast<uint64_t>(dist));
        text_ << "    sub " << reg << ", x29, " << reg << "\n";
    }
}

void FnEmitter::emit_add_imm(const std::string& reg, int imm) {
    if (imm == 0) return;
    if (imm <= 4095) {
        text_ << "    add " << reg << ", " << reg << ", #" << imm << "\n";
    } else {
        emit_mov_imm("x10", static_cast<uint64_t>(imm));
        text_ << "    add " << reg << ", " << reg << ", x10\n";
    }
}

int FnEmitter::scratch_dist(int idx) const {
    return scratch_base_ - idx * 8;
}

void FnEmitter::store_scratch(int idx, const std::string& reg) {
    emit_addr_dist("x10", scratch_dist(idx));
    text_ << "    str " << reg << ", [x10]\n";
}

void FnEmitter::load_scratch(int idx, const std::string& reg) {
    emit_addr_dist("x10", scratch_dist(idx));
    text_ << "    ldr " << reg << ", [x10]\n";
}

void FnEmitter::store_scratch_float(int idx, TypeKind k) {
    emit_addr_dist("x10", scratch_dist(idx));
    text_ << "    str " << (k == TypeKind::F32 ? "s0" : "d0") << ", [x10]\n";
}

void FnEmitter::load_scratch_float(int idx, TypeKind k, const std::string& vreg) {
    (void)k;
    emit_addr_dist("x10", scratch_dist(idx));
    text_ << "    ldr " << vreg << ", [x10]\n";
}

void FnEmitter::canonicalize(const std::string& reg, TypeKind k) {
    const std::string wr = "w" + reg.substr(1);
    switch (k) {
        case TypeKind::I8:
            text_ << "    sxtb " << reg << ", " << wr << "\n"; break;
        case TypeKind::I16:
            text_ << "    sxth " << reg << ", " << wr << "\n"; break;
        case TypeKind::I32:
            text_ << "    sxtw " << reg << ", " << wr << "\n"; break;
        case TypeKind::U8:
            text_ << "    uxtb " << wr << ", " << wr << "\n"; break;
        case TypeKind::U16:
            text_ << "    uxth " << wr << ", " << wr << "\n"; break;
        case TypeKind::U32:
        case TypeKind::Char:
            text_ << "    mov " << wr << ", " << wr << "\n"; break;
        case TypeKind::Bool:
            text_ << "    and " << reg << ", " << reg << ", #1\n"; break;
        case TypeKind::Unit:
            text_ << "    mov " << reg << ", #0\n"; break;
        default:
            break;
    }
}

void FnEmitter::load_scalar_at(const std::string& addr, int off, TypeKind k) {
    const std::string mem = "[" + addr + (off ? ", #" + std::to_string(off) : "") + "]";
    switch (k) {
        case TypeKind::I8:
            text_ << "    ldrsb x0, " << mem << "\n"; break;
        case TypeKind::I16:
            text_ << "    ldrsh x0, " << mem << "\n"; break;
        case TypeKind::I32:
            text_ << "    ldrsw x0, " << mem << "\n"; break;
        case TypeKind::U8:
        case TypeKind::Bool:
            text_ << "    ldrb w0, " << mem << "\n"; break;
        case TypeKind::U16:
            text_ << "    ldrh w0, " << mem << "\n"; break;
        case TypeKind::U32:
        case TypeKind::Char:
            text_ << "    ldr w0, " << mem << "\n"; break;
        default:
            text_ << "    ldr x0, " << mem << "\n"; break;
    }
}

void FnEmitter::store_scalar_at(const std::string& addr, int off, TypeKind k) {
    const std::string mem = "[" + addr + (off ? ", #" + std::to_string(off) : "") + "]";
    switch (k) {
        case TypeKind::I8: case TypeKind::U8: case TypeKind::Bool:
            text_ << "    strb w0, " << mem << "\n"; break;
        case TypeKind::I16: case TypeKind::U16:
            text_ << "    strh w0, " << mem << "\n"; break;
        case TypeKind::I32: case TypeKind::U32: case TypeKind::Char:
            text_ << "    str w0, " << mem << "\n"; break;
        default:
            text_ << "    str x0, " << mem << "\n"; break;
    }
}

int FnEmitter::value_bytes(TypeId t) const {
    TypeKind k = kind_of(t);
    if (k == TypeKind::Str) return 16;
    if (is_aggregate_kind(k)) {
        int s = static_cast<int>(layouts_.of(t).size);
        return s > 0 ? s : 1;
    }
    return 8;
}

bool FnEmitter::allocate_slots() {
    slot_.assign(fn_.locals.size(), 0);
    int cur = 0;
    for (const MirLocal& local : fn_.locals) {
        TypeKind k = kind_of(local.type_id);
        if (!is_supported_value_kind(k) && !local.is_inout &&
            !local.is_arena && !local.is_conc_scope) {
            return fail("aarch64 native backend: unsupported local type");
        }
        int size = 8;
        if (local.is_conc_scope) {
            size = 32;
        } else if (local.is_arena) {
            size = 8;
        } else if (!local.is_inout) {
            if (k == TypeKind::Str) size = 16;
            else if (is_aggregate_kind(k)) {
                size = std::max(8, align_up(static_cast<int>(layouts_.of(local.type_id).size), 8));
            }
        }
        cur += size;
        slot_[local.id] = cur;
    }
    arg_ptr_slot_ = cur + 8;
    cur += 8;
    ret_ptr_slot_ = cur + 8;
    cur += 8;
    cur += 128;
    scratch_base_ = cur;
    cur += 512;
    arg_base_ = cur;
    cur += 512;
    ret_base_ = cur;
    frame_bytes_ = align_up(cur, 16);
    return true;
}

void FnEmitter::emit_prologue() {
    text_ << "    .p2align 2\n";
    text_ << fn_.c_name << ":\n";
    text_ << "    stp x29, x30, [sp, #-16]!\n";
    text_ << "    mov x29, sp\n";
    if (frame_bytes_ <= 4095) {
        text_ << "    sub sp, sp, #" << frame_bytes_ << "\n";
    } else {
        emit_mov_imm("x9", static_cast<uint64_t>(frame_bytes_));
        text_ << "    sub sp, sp, x9\n";
    }
    emit_addr_dist("x9", arg_ptr_slot_);
    text_ << "    str x0, [x9]\n";
    emit_addr_dist("x9", ret_ptr_slot_);
    text_ << "    str x1, [x9]\n";

    for (const MirLocal& local : fn_.locals) {
        int size = 8;
        if (local.is_conc_scope) {
            size = 32;
        } else if (!local.is_inout && !local.is_arena) {
            TypeKind lk0 = kind_of(local.type_id);
            if (lk0 == TypeKind::Str) size = 16;
            else if (is_aggregate_kind(lk0)) {
                size = std::max(8, align_up(static_cast<int>(layouts_.of(local.type_id).size), 8));
            }
        }
        emit_addr_dist("x9", slot_[local.id]);
        zero_bytes("x9", 0, size);
    }

    if (fn_.fn_idx >= sem_.functions.size()) {
        fail("aarch64 native backend: invalid function index");
        return;
    }
    const FnSig& sig = sem_.functions[fn_.fn_idx];
    std::vector<int> poffs = param_offsets(sig, layouts_, sem_);
    for (size_t k = 0; k < fn_.param_locals.size(); ++k) {
        LocalId lid = fn_.param_locals[k];
        const MirLocal& local = fn_.locals[lid];
        const int poff = k < poffs.size() ? poffs[k] : 0;
        emit_addr_dist("x9", arg_ptr_slot_);
        text_ << "    ldr x9, [x9]\n";
        if (poff) emit_add_imm("x9", poff);
        if (local.is_inout) {
            text_ << "    ldr x11, [x9]\n";
            emit_addr_dist("x10", slot_[lid]);
            text_ << "    str x11, [x10]\n";
            continue;
        }
        TypeKind lk = kind_of(local.type_id);
        if (lk == TypeKind::Str) {
            text_ << "    ldr x11, [x9]\n";
            text_ << "    ldr x12, [x9, #8]\n";
            emit_addr_dist("x10", slot_[lid]);
            text_ << "    str x11, [x10]\n";
            text_ << "    str x12, [x10, #8]\n";
        } else if (lk == TypeKind::F32) {
            text_ << "    ldr s0, [x9]\n";
            emit_addr_dist("x10", slot_[lid]);
            text_ << "    str s0, [x10]\n";
        } else if (lk == TypeKind::F64) {
            text_ << "    ldr d0, [x9]\n";
            emit_addr_dist("x10", slot_[lid]);
            text_ << "    str d0, [x10]\n";
        } else if (is_aggregate_kind(lk)) {
            const int size = static_cast<int>(layouts_.of(local.type_id).size);
            emit_addr_dist("x11", slot_[lid]);
            copy_bytes("x9", 0, "x11", 0, size);
        } else {
            text_ << "    ldr x11, [x9]\n";
            canonicalize("x11", lk);
            emit_addr_dist("x10", slot_[lid]);
            text_ << "    str x11, [x10]\n";
        }
    }
}

void FnEmitter::emit() {
    if (fn_.is_extern) return;
    if (!allocate_slots()) return;
    emit_prologue();
    if (!ok_) return;
    for (const MirBasicBlock& bb : fn_.blocks) {
        if (!bb.alive) continue;
        text_ << bb_label(bb.id) << ":\n";
        for (const MirStmt& st : bb.stmts) {
            if (st.span.start < 0x80000000u && !prog_.line_starts.empty()) {
                const uint32_t line = prog_.line_of(st.span.start);
                const uint32_t line_start = prog_.line_starts[line - 1];
                const uint32_t col = st.span.start >= line_start
                                          ? st.span.start - line_start + 1 : 1;
                if (line != last_loc_line_ || col != last_loc_col_) {
                    last_loc_line_ = line;
                    last_loc_col_ = col;
                    text_ << "    .loc 1 " << line << " " << col << "\n";
                }
            }
            if (!emit_stmt(st)) return;
        }
        if (!emit_term(bb.term)) return;
    }
    text_ << ret_label() << ":\n";
    text_ << "    mov sp, x29\n";
    text_ << "    ldp x29, x30, [sp], #16\n";
    text_ << "    ret\n";
    text_ << ".Lrime_fn_end_" << fn_.fn_idx << ":\n";
}

NativeDebugFn FnEmitter::debug_entry() const {
    NativeDebugFn d;
    d.name = fn_.name;
    d.label = fn_.c_name;
    d.end_label = ".Lrime_fn_end_" + std::to_string(fn_.fn_idx);
    for (const MirLocal& loc : fn_.locals) {
        if (loc.name.empty() || loc.type_id == 0) continue;
        if (loc.is_conc_scope || loc.is_arena) continue;
        if (loc.id >= slot_.size() || slot_[loc.id] == 0) continue;
        d.locals.push_back({loc.name, loc.type_id, -slot_[loc.id]});
    }
    return d;
}

bool FnEmitter::place_type(const MirPlace& p, TypeId& out) {
    if (p.local >= fn_.locals.size()) return fail("aarch64 native backend: invalid local");
    TypeId t = fn_.locals[p.local].type_id;
    for (const MirProjection& pr : p.proj) {
        switch (pr.kind) {
            case MirProjection::Kind::Field:
                t = pr.field_type; break;
            case MirProjection::Kind::OptionValue:
                if (t >= sem_.types.size()) return fail("invalid option type");
                t = sem_.types[t].elem_type; break;
            case MirProjection::Kind::ResultOk:
                if (t >= sem_.types.size()) return fail("invalid result type");
                t = sem_.types[t].elem_type; break;
            case MirProjection::Kind::ResultErr:
                if (t >= sem_.types.size()) return fail("invalid result type");
                t = sem_.types[t].err_type; break;
            case MirProjection::Kind::EnumPayload:
                t = pr.field_type; break;
            case MirProjection::Kind::Deref:
                break;
        }
    }
    out = t;
    return true;
}

bool FnEmitter::emit_place_addr(const MirPlace& p, const std::string& reg) {
    if (p.local >= fn_.locals.size()) {
        return fail("aarch64 native backend: invalid local");
    }
    TypeId t = fn_.locals[p.local].type_id;
    size_t i = 0;
    if (!p.proj.empty() && p.proj[0].kind == MirProjection::Kind::Deref) {
        emit_addr_dist("x10", slot_[p.local]);
        text_ << "    ldr " << reg << ", [x10]\n";
        i = 1;
    } else {
        emit_addr_dist(reg, slot_[p.local]);
    }
    int add = 0;
    for (; i < p.proj.size(); ++i) {
        const MirProjection& pr = p.proj[i];
        switch (pr.kind) {
            case MirProjection::Kind::Field:
                add += static_cast<int>(layouts_.field_offset(t, pr.field_name));
                t = pr.field_type;
                break;
            case MirProjection::Kind::OptionValue:
                add += static_cast<int>(layouts_.option_value_offset(t));
                t = sem_.types[t].elem_type;
                break;
            case MirProjection::Kind::ResultOk:
                add += static_cast<int>(layouts_.result_data_offset(t));
                t = sem_.types[t].elem_type;
                break;
            case MirProjection::Kind::ResultErr:
                add += static_cast<int>(layouts_.result_data_offset(t));
                t = sem_.types[t].err_type;
                break;
            case MirProjection::Kind::EnumPayload:
                add += static_cast<int>(layouts_.enum_payload_offset(t, pr.field_name));
                t = pr.field_type;
                break;
            case MirProjection::Kind::Deref:
                return fail("aarch64 native backend: multiple derefs are not supported");
        }
    }
    emit_add_imm(reg, add);
    return true;
}

void FnEmitter::copy_bytes(const std::string& src, int src_off,
                            const std::string& dst, int dst_off, int size) {
    int i = 0;
    for (; i + 8 <= size; i += 8) {
        text_ << "    ldr x12, [" << src;
        if (src_off + i) text_ << ", #" << (src_off + i);
        text_ << "]\n";
        text_ << "    str x12, [" << dst;
        if (dst_off + i) text_ << ", #" << (dst_off + i);
        text_ << "]\n";
    }
    for (; i < size; ++i) {
        text_ << "    ldrb w12, [" << src;
        if (src_off + i) text_ << ", #" << (src_off + i);
        text_ << "]\n";
        text_ << "    strb w12, [" << dst;
        if (dst_off + i) text_ << ", #" << (dst_off + i);
        text_ << "]\n";
    }
}

void FnEmitter::zero_bytes(const std::string& base, int off, int size) {
    int i = 0;
    for (; i + 8 <= size; i += 8) {
        text_ << "    str xzr, [" << base;
        if (off + i) text_ << ", #" << (off + i);
        text_ << "]\n";
    }
    for (; i < size; ++i) {
        text_ << "    strb wzr, [" << base;
        if (off + i) text_ << ", #" << (off + i);
        text_ << "]\n";
    }
}

void FnEmitter::load_place_value(const MirPlace& p) {
    TypeId t = 0;
    if (!place_type(p, t)) return;
    TypeKind k = kind_of(t);
    if (is_aggregate_kind(k)) {
        if (k == TypeKind::Enum && t < sem_.types.size() &&
            !sem_.enums[sem_.types[t].decl_id].has_payload) {
            emit_place_addr(p, "x11");
            text_ << "    ldr w0, [x11]\n";
            return;
        }
        fail("aarch64 native backend: aggregate value must be copied");
        return;
    }
    emit_place_addr(p, "x11");
    if (k == TypeKind::Str) {
        text_ << "    ldr x0, [x11]\n";
        text_ << "    ldr x1, [x11, #8]\n";
    } else if (k == TypeKind::F32) {
        text_ << "    ldr s0, [x11]\n";
    } else if (k == TypeKind::F64) {
        text_ << "    ldr d0, [x11]\n";
    } else {
        load_scalar_at("x11", 0, k);
    }
}

bool FnEmitter::store_place_value(const MirPlace& p) {
    TypeId t = 0;
    if (!place_type(p, t)) return false;
    TypeKind k = kind_of(t);
    if (is_aggregate_kind(k)) {
        if (k == TypeKind::Enum && t < sem_.types.size() &&
            !sem_.enums[sem_.types[t].decl_id].has_payload) {
            emit_place_addr(p, "x11");
            text_ << "    str w0, [x11]\n";
            return true;
        }
        return fail("aarch64 native backend: aggregate value must be copied");
    }
    if (k != TypeKind::Str && k != TypeKind::F32 && k != TypeKind::F64)
        canonicalize("x0", k);
    emit_place_addr(p, "x11");
    if (k == TypeKind::Str) {
        text_ << "    str x0, [x11]\n";
        text_ << "    str x1, [x11, #8]\n";
    } else if (k == TypeKind::F32) {
        text_ << "    str s0, [x11]\n";
    } else if (k == TypeKind::F64) {
        text_ << "    str d0, [x11]\n";
    } else {
        store_scalar_at("x11", 0, k);
    }
    return true;
}

bool FnEmitter::eval_operand(const MirOperand& op) {
    switch (op.kind) {
        case MirOperandKind::Copy:
        case MirOperandKind::Move:
            load_place_value(op.place);
            return ok_;
        case MirOperandKind::Const:
            return emit_const(op.constant);
        case MirOperandKind::AddrOf:
            return fail("aarch64 native backend: address-of operand is only supported in calls");
    }
    return fail("aarch64 native backend: unknown operand");
}

bool FnEmitter::emit_const(const MirConst& c) {
    switch (c.kind) {
        case MirConstKind::Unit:
            text_ << "    mov x0, #0\n";
            return true;
        case MirConstKind::Bool:
            text_ << "    mov x0, #" << (c.bool_val ? 1 : 0) << "\n";
            return true;
        case MirConstKind::Int:
        case MirConstKind::Char:
            emit_mov_imm("x0", static_cast<uint64_t>(c.int_val));
            return true;
        case MirConstKind::Float: {
            if (kind_of(c.type_id) == TypeKind::F32) {
                float f = static_cast<float>(c.float_val);
                uint32_t bits = 0;
                std::memcpy(&bits, &f, sizeof(bits));
                emit_mov_imm("x0", bits);
                text_ << "    fmov s0, w0\n";
            } else {
                uint64_t bits = 0;
                std::memcpy(&bits, &c.float_val, sizeof(bits));
                emit_mov_imm("x0", bits);
                text_ << "    fmov d0, x0\n";
            }
            return true;
        }
        case MirConstKind::Str: {
            std::string lbl = str_label_for(c.text);
            text_ << "    adrp x0, " << lbl << "\n";
            text_ << "    add x0, x0, :lo12:" << lbl << "\n";
            text_ << "    ldr x1, =" << lbl << "_len\n";
            return true;
        }
        case MirConstKind::CStr: {
            std::string lbl = str_label_for(c.text);
            text_ << "    adrp x0, " << lbl << "\n";
            text_ << "    add x0, x0, :lo12:" << lbl << "\n";
            return true;
        }
        case MirConstKind::EnumUnitTag: {
            if (c.enum_idx >= sem_.enums.size() ||
                c.variant_idx >= sem_.enums[c.enum_idx].variants.size())
                return fail("aarch64 native backend: invalid enum constant");
            emit_mov_imm("x0", sem_.enums[c.enum_idx].variants[c.variant_idx].tag);
            return true;
        }
        case MirConstKind::FnAddr: {
            bool is_extern = false;
            for (const FnSig& f : sem_.functions) {
                if (f.c_name == c.text) {
                    is_extern = f.is_extern;
                    break;
                }
            }
            if (is_extern) {
                text_ << "    adrp x0, :got:" << c.text << "\n";
                text_ << "    ldr x0, [x0, :got_lo12:" << c.text << "]\n";
            } else {
                text_ << "    adrp x0, " << c.text << "\n";
                text_ << "    add x0, x0, :lo12:" << c.text << "\n";
            }
            return true;
        }
        default:
            return fail("aarch64 native backend: unsupported constant");
    }
}

bool FnEmitter::emit_binary_int(BinOp op, TypeKind opk) {
    const bool sgn = is_signed_kind(opk);
    switch (op) {
        case BinOp::Add: text_ << "    add x0, x1, x0\n"; return true;
        case BinOp::Sub: text_ << "    sub x0, x1, x0\n"; return true;
        case BinOp::Mul: text_ << "    mul x0, x1, x0\n"; return true;
        case BinOp::Div:
            text_ << "    " << (sgn ? "sdiv" : "udiv") << " x0, x1, x0\n"; return true;
        case BinOp::Mod:
            text_ << "    " << (sgn ? "sdiv" : "udiv") << " x2, x1, x0\n";
            text_ << "    msub x0, x2, x0, x1\n";
            return true;
        case BinOp::Eq:
            text_ << "    cmp x1, x0\n    cset x0, eq\n"; return true;
        case BinOp::Ne:
            text_ << "    cmp x1, x0\n    cset x0, ne\n"; return true;
        case BinOp::Lt:
            text_ << "    cmp x1, x0\n    cset x0, " << (sgn ? "lt" : "lo") << "\n"; return true;
        case BinOp::Le:
            text_ << "    cmp x1, x0\n    cset x0, " << (sgn ? "le" : "ls") << "\n"; return true;
        case BinOp::Gt:
            text_ << "    cmp x1, x0\n    cset x0, " << (sgn ? "gt" : "hi") << "\n"; return true;
        case BinOp::Ge:
            text_ << "    cmp x1, x0\n    cset x0, " << (sgn ? "ge" : "hs") << "\n"; return true;
        case BinOp::And:
        case BinOp::BitAnd: text_ << "    and x0, x1, x0\n"; return true;
        case BinOp::Or:
        case BinOp::BitOr: text_ << "    orr x0, x1, x0\n"; return true;
        case BinOp::BitXor: text_ << "    eor x0, x1, x0\n"; return true;
        default:
            return fail("aarch64 native backend: unsupported binary operator");
    }
}

bool FnEmitter::emit_binary_float(BinOp op, TypeKind opk) {
    const bool f32 = opk == TypeKind::F32;
    const char* sfx = f32 ? "s" : "d";
    switch (op) {
        case BinOp::Add:
            text_ << "    fadd " << sfx << "0, " << sfx << "1, " << sfx << "0\n"; return true;
        case BinOp::Sub:
            text_ << "    fsub " << sfx << "0, " << sfx << "1, " << sfx << "0\n"; return true;
        case BinOp::Mul:
            text_ << "    fmul " << sfx << "0, " << sfx << "1, " << sfx << "0\n"; return true;
        case BinOp::Div:
            text_ << "    fdiv " << sfx << "0, " << sfx << "1, " << sfx << "0\n"; return true;
        case BinOp::Mod:
            text_ << "    fmov " << sfx << "2, " << sfx << "0\n";
            text_ << "    fmov " << sfx << "0, " << sfx << "1\n";
            text_ << "    fmov " << sfx << "1, " << sfx << "2\n";
            text_ << "    bl " << (f32 ? "fmodf" : "fmod") << "\n";
            return true;
        case BinOp::Eq:
            text_ << "    fcmp " << sfx << "1, " << sfx << "0\n    cset x0, eq\n"; return true;
        case BinOp::Ne:
            text_ << "    fcmp " << sfx << "1, " << sfx << "0\n    cset x0, ne\n"; return true;
        case BinOp::Lt:
            text_ << "    fcmp " << sfx << "1, " << sfx << "0\n    cset x0, mi\n"; return true;
        case BinOp::Le:
            text_ << "    fcmp " << sfx << "1, " << sfx << "0\n    cset x0, ls\n"; return true;
        case BinOp::Gt:
            text_ << "    fcmp " << sfx << "1, " << sfx << "0\n    cset x0, gt\n"; return true;
        case BinOp::Ge:
            text_ << "    fcmp " << sfx << "1, " << sfx << "0\n    cset x0, ge\n"; return true;
        default:
            return fail("aarch64 native backend: unsupported float binary operator");
    }
}

bool FnEmitter::emit_unary(UnOp op, TypeKind k) {
    if (is_float_kind(k)) {
        if (op != UnOp::Neg)
            return fail("aarch64 native backend: unsupported float unary operator");
        text_ << "    fneg " << (k == TypeKind::F32 ? "s0" : "d0") << ", "
              << (k == TypeKind::F32 ? "s0" : "d0") << "\n";
        return true;
    }
    switch (op) {
        case UnOp::Neg: text_ << "    neg x0, x0\n"; return true;
        case UnOp::Not: text_ << "    cmp x0, #0\n    cset x0, eq\n"; return true;
        case UnOp::BitNot: text_ << "    mvn x0, x0\n"; return true;
    }
    return fail("aarch64 native backend: unknown unary operator");
}

bool FnEmitter::emit_cast(TypeKind from, TypeKind to) {
    if (from == TypeKind::Str || from == TypeKind::CStr ||
        from == TypeKind::Struct ||
        from == TypeKind::Option || from == TypeKind::Result) {
        return fail("aarch64 native backend: unsupported cast source");
    }
    if (to == TypeKind::Str || to == TypeKind::CStr ||
        to == TypeKind::Struct || to == TypeKind::Enum ||
        to == TypeKind::Option || to == TypeKind::Result) {
        return fail("aarch64 native backend: unsupported cast target");
    }
    if (is_float_kind(from) && is_float_kind(to)) {
        if (from == to) return true;
        if (to == TypeKind::F32) text_ << "    fcvt s0, d0\n";
        else text_ << "    fcvt d0, s0\n";
        return true;
    }
    if (is_float_kind(from) && (is_integer_kind(to) || to == TypeKind::Unit)) {
        const bool sgn = is_signed_kind(to);
        text_ << "    " << (sgn ? "fcvtzs" : "fcvtzu") << " x0, "
              << (from == TypeKind::F32 ? "s0" : "d0") << "\n";
        canonicalize("x0", to);
        return true;
    }
    if ((is_integer_kind(from) || from == TypeKind::Unit) && is_float_kind(to)) {
        canonicalize("x0", from);
        const bool sgn = is_signed_kind(from);
        text_ << "    " << (sgn ? "scvtf" : "ucvtf") << " "
              << (to == TypeKind::F32 ? "s0" : "d0") << ", x0\n";
        return true;
    }
    if ((is_integer_kind(from) || from == TypeKind::Unit || from == TypeKind::Enum) &&
        (is_integer_kind(to) || to == TypeKind::Unit)) {
        canonicalize("x0", to);
        return true;
    }
    return fail("aarch64 native backend: unsupported cast");
}

bool FnEmitter::emit_print(const MirStmt& st) {
    const TypeKind k = kind_of(st.op.type_id);
    const bool darwin = target_os_ == NativeTargetOS::MacOS;
    auto emit_printf_call = [&](const std::string& fmt) {
        text_ << "    adrp x0, " << fmt << "\n";
        text_ << "    add x0, x0, :lo12:" << fmt << "\n";
        text_ << "    bl printf\n";
        if (darwin) text_ << "    add sp, sp, #16\n";
    };
    if (k == TypeKind::Str) {
        if (!eval_operand(st.op)) return false;
        text_ << "    mov x2, x1\n";
        text_ << "    mov x1, #1\n";
        if (target_os_ == NativeTargetOS::Windows) {
            text_ << "    bl .Lrime_win_stdout\n";
            text_ << "    mov x3, x0\n";
        } else {
            text_ << "    adrp x3, :got:stdout\n";
            text_ << "    ldr x3, [x3, :got_lo12:stdout]\n";
            text_ << "    ldr x3, [x3]\n";
        }
        text_ << "    bl fwrite\n";
        if (st.newline) {
            text_ << "    mov w0, #10\n";
            text_ << "    bl putchar\n";
        }
        return true;
    }
    if (is_float_kind(k)) {
        if (!eval_operand(st.op)) return false;
        if (k == TypeKind::F32) text_ << "    fcvt d0, s0\n";
        const std::string fmt = st.newline ? ".Lfmt_g_nl" : ".Lfmt_g";
        if (darwin) {
            // Darwin arm64 passes variadic arguments on the stack.
            text_ << "    sub sp, sp, #16\n";
            text_ << "    str d0, [sp]\n";
        }
        emit_printf_call(fmt);
        return true;
    }
    if (!is_integer_kind(k)) {
        return fail("aarch64 native backend: unsupported print type");
    }
    if (!eval_operand(st.op)) return false;
    if (k == TypeKind::Bool) {
        text_ << "    adrp x1, .Ltrue\n    add x1, x1, :lo12:.Ltrue\n";
        text_ << "    adrp x2, .Lfalse\n    add x2, x2, :lo12:.Lfalse\n";
        text_ << "    cmp x0, #0\n    csel x1, x1, x2, ne\n";
        if (darwin) {
            text_ << "    sub sp, sp, #16\n";
            text_ << "    str x1, [sp]\n";
        }
        const std::string fmt = st.newline ? ".Lfmt_s_nl" : ".Lfmt_s";
        emit_printf_call(fmt);
        return true;
    }
    if (k == TypeKind::Char) {
        if (darwin) {
            text_ << "    sub sp, sp, #16\n";
            text_ << "    str x0, [sp]\n";
        } else {
            text_ << "    mov x1, x0\n";
        }
        const std::string fmt = st.newline ? ".Lfmt_c_nl" : ".Lfmt_c";
        emit_printf_call(fmt);
        return true;
    }
    if (darwin) {
        text_ << "    sub sp, sp, #16\n";
        text_ << "    str x0, [sp]\n";
    } else {
        text_ << "    mov x1, x0\n";
    }
    const bool sgn = is_signed_kind(k);
    const std::string fmt = sgn
        ? (st.newline ? ".Lfmt_i64_nl" : ".Lfmt_i64")
        : (st.newline ? ".Lfmt_u64_nl" : ".Lfmt_u64");
    emit_printf_call(fmt);
    return true;
}

bool FnEmitter::assign_operand_to_place(TypeId t, const MirPlace& dest, int extra_off,
                                         const MirOperand& op) {
    TypeKind k = kind_of(t);
    if (is_aggregate_kind(k)) {
        if (op.kind == MirOperandKind::Copy || op.kind == MirOperandKind::Move) {
            if (!emit_place_addr(op.place, "x9")) return false;
            if (!emit_place_addr(dest, "x11")) return false;
            emit_add_imm("x11", extra_off);
            copy_bytes("x9", 0, "x11", 0, value_bytes(t));
            return true;
        }
        if (op.kind == MirOperandKind::Const &&
            op.constant.kind == MirConstKind::OptionNone) {
            if (!emit_place_addr(dest, "x11")) return false;
            emit_add_imm("x11", extra_off);
            zero_bytes("x11", 0, value_bytes(t));
            return true;
        }
        if (op.kind == MirOperandKind::Const &&
            op.constant.kind == MirConstKind::EnumUnitTag) {
            if (!emit_place_addr(dest, "x11")) return false;
            emit_add_imm("x11", extra_off);
            zero_bytes("x11", 0, value_bytes(t));
            const MirConst& c = op.constant;
            if (c.enum_idx >= sem_.enums.size() ||
                c.variant_idx >= sem_.enums[c.enum_idx].variants.size())
                return fail("aarch64 native backend: invalid enum constant");
            uint32_t tag = sem_.enums[c.enum_idx].variants[c.variant_idx].tag;
            emit_mov_imm("x12", tag);
            text_ << "    str w12, [x11]\n";
            return true;
        }
        return fail("aarch64 native backend: unsupported aggregate operand");
    }
    if (!eval_operand(op)) return false;
    if (k != TypeKind::Str && !is_float_kind(k)) canonicalize("x0", k);
    if (!emit_place_addr(dest, "x11")) return false;
    emit_add_imm("x11", extra_off);
    if (k == TypeKind::Str) {
        text_ << "    str x0, [x11]\n";
        text_ << "    str x1, [x11, #8]\n";
    } else if (k == TypeKind::F32) {
        text_ << "    str s0, [x11]\n";
    } else if (k == TypeKind::F64) {
        text_ << "    str d0, [x11]\n";
    } else {
        store_scalar_at("x11", 0, k);
    }
    return true;
}

} // namespace a64
} // namespace rime
