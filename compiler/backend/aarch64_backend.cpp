#include "compiler/backend/aarch64_backend.hpp"

#include <algorithm>
#include <cstdint>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace rime {
namespace {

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

bool is_supported_value_kind(TypeKind k) {
    return is_integer_kind(k) || k == TypeKind::Str ||
           k == TypeKind::CStr || k == TypeKind::Unit;
}

int align_up(int v, int a) {
    return a ? (v + a - 1) / a * a : v;
}

std::string wreg(const std::string& reg) {
    return "w" + reg.substr(1);
}

class AArch64FnEmitter {
public:
    AArch64FnEmitter(const MirFn& fn, const SemanticInfo& sem,
                      std::ostringstream& text, std::ostringstream& rodata,
                      std::map<std::string, std::string>& str_labels,
                      size_t& str_counter)
        : fn_(fn), sem_(sem), text_(text), rodata_(rodata),
          str_labels_(str_labels), str_counter_(str_counter) {}

    bool ok() const { return ok_; }
    const std::string& error() const { return error_; }

    void emit() {
        if (fn_.is_extern) return;
        if (!fn_.blocks.empty() &&
            !is_supported_value_kind(kind_of(fn_.ret_type))) {
            fail("aarch64 native backend: unsupported return type");
            return;
        }
        if (!allocate_slots()) return;
        emit_prologue();
        if (!ok_) return;
        for (const MirBasicBlock& bb : fn_.blocks) {
            if (!bb.alive) continue;
            text_ << bb_label(bb.id) << ":\n";
            for (const MirStmt& st : bb.stmts) {
                if (!emit_stmt(st)) return;
            }
            if (!emit_term(bb.term)) return;
        }
        text_ << ret_label() << ":\n";
        text_ << "    mov sp, x29\n";
        text_ << "    ldp x29, x30, [sp], #16\n";
        text_ << "    ret\n";
    }

private:
    const MirFn& fn_;
    const SemanticInfo& sem_;
    std::ostringstream& text_;
    std::ostringstream& rodata_;
    std::map<std::string, std::string>& str_labels_;
    size_t& str_counter_;

    bool ok_ = true;
    std::string error_;

    std::vector<int> slot_; // positive byte distance below x29 to the local's first byte
    int local_bytes_ = 0;
    int scratch_base_ = 0;
    int frame_bytes_ = 0;

    bool fail(const std::string& msg) {
        if (ok_) {
            ok_ = false;
            error_ = msg;
        }
        return false;
    }

    TypeKind kind_of(TypeId t) const {
        if (t >= sem_.types.size()) return TypeKind::Error;
        return sem_.types[t].kind;
    }

    std::string bb_label(BlockId id) const {
        return ".L" + fn_.c_name + "_bb" + std::to_string(id);
    }

    std::string ret_label() const {
        return ".L" + fn_.c_name + "_ret";
    }

    std::string str_label_for(const std::string& raw) {
        auto it = str_labels_.find(raw);
        if (it != str_labels_.end()) return it->second;
        std::string lbl = ".Lstr" + std::to_string(str_counter_++);
        str_labels_.emplace(raw, lbl);
        rodata_ << lbl << ": .string " << raw << "\n";
        rodata_ << ".set " << lbl << "_len, . - " << lbl << " - 1\n";
        return lbl;
    }

    void emit_mov_imm(const std::string& reg, uint64_t value) {
        bool first = true;
        for (int shift = 0; shift < 64; shift += 16) {
            uint16_t part = static_cast<uint16_t>((value >> shift) & 0xFFFFULL);
            if (part == 0) continue;
            text_ << (first ? "    movz " : "    movk ") << reg
                  << ", #" << part;
            if (shift != 0) text_ << ", lsl #" << shift;
            text_ << "\n";
            first = false;
        }
        if (first) text_ << "    mov " << reg << ", #0\n";
    }

    void emit_slot_addr(const std::string& reg, int off) {
        if (off <= 4095) {
            text_ << "    sub " << reg << ", x29, #" << off << "\n";
        } else {
            emit_mov_imm(reg, static_cast<uint64_t>(off));
            text_ << "    sub " << reg << ", x29, " << reg << "\n";
        }
    }

    int scratch_off(int idx) const {
        return scratch_base_ + (idx + 1) * 8;
    }

    void store_scratch(int idx, const std::string& reg) {
        emit_slot_addr("x9", scratch_off(idx));
        text_ << "    str " << reg << ", [x9]\n";
    }

    void load_scratch(int idx, const std::string& reg) {
        emit_slot_addr("x9", scratch_off(idx));
        text_ << "    ldr " << reg << ", [x9]\n";
    }

    bool allocate_slots() {
        slot_.assign(fn_.locals.size(), 0);
        for (const MirLocal& local : fn_.locals) {
            TypeKind k = kind_of(local.type_id);
            if (!is_supported_value_kind(k)) {
                return fail("aarch64 native backend: unsupported local type");
            }
            if (local.is_inout || local.is_arena || local.is_conc_scope) {
                return fail("aarch64 native backend: inout/region/scope locals are not supported yet");
            }
            if (!local.is_param && !local.is_temp &&
                k != TypeKind::Str && k != TypeKind::CStr && k != TypeKind::Unit &&
                !is_integer_kind(k)) {
                return fail("aarch64 native backend: unsupported local type");
            }
            local_bytes_ += (k == TypeKind::Str) ? 16 : 8;
            slot_[local.id] = local_bytes_;
        }
        scratch_base_ = local_bytes_;
        frame_bytes_ = align_up(local_bytes_ + 128, 16);
        return true;
    }

    void canonicalize(const std::string& reg, TypeKind k) {
        const std::string wr = wreg(reg);
        switch (k) {
            case TypeKind::I8:
                text_ << "    sxtb " << reg << ", " << wr << "\n";
                break;
            case TypeKind::I16:
                text_ << "    sxth " << reg << ", " << wr << "\n";
                break;
            case TypeKind::I32:
                text_ << "    sxtw " << reg << ", " << wr << "\n";
                break;
            case TypeKind::U8:
                text_ << "    uxtb " << wr << ", " << wr << "\n";
                break;
            case TypeKind::U16:
                text_ << "    uxth " << wr << ", " << wr << "\n";
                break;
            case TypeKind::U32:
            case TypeKind::Char:
                text_ << "    mov " << wr << ", " << wr << "\n";
                break;
            case TypeKind::Bool:
                text_ << "    cmp " << reg << ", #0\n";
                text_ << "    cset " << reg << ", ne\n";
                break;
            case TypeKind::Unit:
                text_ << "    mov " << reg << ", #0\n";
                break;
            default:
                break;
        }
    }

    void emit_prologue() {
        text_ << "    .p2align 2\n";
        text_ << fn_.c_name << ":\n";
        text_ << "    stp x29, x30, [sp, #-16]!\n";
        text_ << "    mov x29, sp\n";
        if (frame_bytes_ > 0) {
            if (frame_bytes_ <= 4095) {
                text_ << "    sub sp, sp, #" << frame_bytes_ << "\n";
            } else {
                emit_mov_imm("x9", static_cast<uint64_t>(frame_bytes_));
                text_ << "    sub sp, sp, x9\n";
            }
        }
        size_t reg = 0;
        for (LocalId lid : fn_.param_locals) {
            TypeKind k = kind_of(fn_.locals[lid].type_id);
            if (k == TypeKind::Str) {
                if (reg + 2 > 8) {
                    fail("aarch64 native backend: more than 8 argument registers are not supported yet");
                    return;
                }
                emit_slot_addr("x9", slot_[lid]);
                text_ << "    str x" << reg << ", [x9]\n";
                text_ << "    str x" << (reg + 1) << ", [x9, #8]\n";
                reg += 2;
            } else {
                if (reg >= 8) {
                    fail("aarch64 native backend: more than 8 argument registers are not supported yet");
                    return;
                }
                text_ << "    mov x10, x" << reg << "\n";
                canonicalize("x10", k);
                emit_slot_addr("x9", slot_[lid]);
                text_ << "    str x10, [x9]\n";
                reg += 1;
            }
        }
    }

    void load_local_value(LocalId lid) {
        TypeKind k = kind_of(fn_.locals[lid].type_id);
        emit_slot_addr("x9", slot_[lid]);
        text_ << "    ldr x0, [x9]\n";
        if (k == TypeKind::Str) text_ << "    ldr x1, [x9, #8]\n";
    }

    void store_local_value(LocalId lid) {
        TypeKind k = kind_of(fn_.locals[lid].type_id);
        if (k != TypeKind::Str) canonicalize("x0", k);
        emit_slot_addr("x9", slot_[lid]);
        if (k == TypeKind::Str) {
            text_ << "    str x0, [x9]\n";
            text_ << "    str x1, [x9, #8]\n";
        } else {
            text_ << "    str x0, [x9]\n";
        }
    }

    bool eval_operand(const MirOperand& op) {
        switch (op.kind) {
            case MirOperandKind::Copy:
            case MirOperandKind::Move:
                if (!op.place.is_bare_local()) {
                    return fail("aarch64 native backend: place projections are not supported yet");
                }
                load_local_value(op.place.local);
                return true;
            case MirOperandKind::Const:
                return emit_const(op.constant);
            case MirOperandKind::AddrOf:
                return fail("aarch64 native backend: inout/address-of operands are not supported yet");
        }
        return fail("aarch64 native backend: unknown operand");
    }

    bool emit_const(const MirConst& c) {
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
            default:
                return fail("aarch64 native backend: unsupported constant");
        }
    }

    bool emit_binary_op(BinOp op, TypeKind opk) {
        const bool sgn = is_signed_kind(opk);
        switch (op) {
            case BinOp::Add:
                text_ << "    add x0, x1, x0\n";
                return true;
            case BinOp::Sub:
                text_ << "    sub x0, x1, x0\n";
                return true;
            case BinOp::Mul:
                text_ << "    mul x0, x1, x0\n";
                return true;
            case BinOp::Div:
                text_ << "    " << (sgn ? "sdiv" : "udiv") << " x0, x1, x0\n";
                return true;
            case BinOp::Mod:
                text_ << "    " << (sgn ? "sdiv" : "udiv") << " x2, x1, x0\n";
                text_ << "    msub x0, x2, x0, x1\n";
                return true;
            case BinOp::Eq:
                text_ << "    cmp x1, x0\n";
                text_ << "    cset x0, eq\n";
                return true;
            case BinOp::Ne:
                text_ << "    cmp x1, x0\n";
                text_ << "    cset x0, ne\n";
                return true;
            case BinOp::Lt:
                text_ << "    cmp x1, x0\n";
                text_ << "    cset x0, " << (sgn ? "lt" : "lo") << "\n";
                return true;
            case BinOp::Le:
                text_ << "    cmp x1, x0\n";
                text_ << "    cset x0, " << (sgn ? "le" : "ls") << "\n";
                return true;
            case BinOp::Gt:
                text_ << "    cmp x1, x0\n";
                text_ << "    cset x0, " << (sgn ? "gt" : "hi") << "\n";
                return true;
            case BinOp::Ge:
                text_ << "    cmp x1, x0\n";
                text_ << "    cset x0, " << (sgn ? "ge" : "hs") << "\n";
                return true;
            case BinOp::And:
                text_ << "    and x0, x1, x0\n";
                return true;
            case BinOp::Or:
                text_ << "    orr x0, x1, x0\n";
                return true;
            case BinOp::BitAnd:
                text_ << "    and x0, x1, x0\n";
                return true;
            case BinOp::BitOr:
                text_ << "    orr x0, x1, x0\n";
                return true;
            case BinOp::BitXor:
                text_ << "    eor x0, x1, x0\n";
                return true;
            default:
                return fail("aarch64 native backend: unsupported binary operator");
        }
    }

    bool emit_cast(TypeKind from, TypeKind to) {
        if (!is_integer_kind(from) && from != TypeKind::Unit) {
            return fail("aarch64 native backend: unsupported cast source");
        }
        if (!is_integer_kind(to) && to != TypeKind::Unit) {
            return fail("aarch64 native backend: unsupported cast target");
        }
        canonicalize("x0", to);
        return true;
    }

    BinOp compound_to_binop(BinOp op) const {
        switch (op) {
            case BinOp::AddAssign: return BinOp::Add;
            case BinOp::SubAssign: return BinOp::Sub;
            case BinOp::MulAssign: return BinOp::Mul;
            case BinOp::DivAssign: return BinOp::Div;
            case BinOp::ModAssign: return BinOp::Mod;
            default: return op;
        }
    }

    bool emit_stmt(const MirStmt& st) {
        switch (st.kind) {
            case MirStmtKind::Nop:
                return true;
            case MirStmtKind::Print:
                return emit_print(st);
            case MirStmtKind::Assign: {
                if (!st.lhs.is_bare_local()) {
                    return fail("aarch64 native backend: place projections are not supported yet");
                }
                const LocalId lid = st.lhs.local;
                const TypeKind lk = kind_of(fn_.locals[lid].type_id);
                switch (st.rhs.kind) {
                    case MirRvalueKind::Use:
                        if (!eval_operand(st.rhs.a)) return false;
                        break;
                    case MirRvalueKind::Binary: {
                        if (!is_integer_kind(lk)) {
                            return fail("aarch64 native backend: binary operations require an integer/bool result");
                        }
                        const TypeKind opk = kind_of(st.rhs.a.type_id);
                        if (!is_integer_kind(opk)) {
                            return fail("aarch64 native backend: unsupported binary operand type");
                        }
                        if (!eval_operand(st.rhs.a)) return false;
                        store_scratch(0, "x0");
                        if (!eval_operand(st.rhs.b)) return false;
                        load_scratch(0, "x1");
                        if (!emit_binary_op(st.rhs.bin_op, opk)) return false;
                        break;
                    }
                    case MirRvalueKind::Unary: {
                        if (!is_integer_kind(lk)) {
                            return fail("aarch64 native backend: unary operations require an integer/bool result");
                        }
                        const TypeKind uk = kind_of(st.rhs.a.type_id);
                        if (!is_integer_kind(uk)) {
                            return fail("aarch64 native backend: unsupported unary operand type");
                        }
                        if (!eval_operand(st.rhs.a)) return false;
                        switch (st.rhs.un_op) {
                            case UnOp::Neg:
                                text_ << "    neg x0, x0\n";
                                break;
                            case UnOp::Not:
                                text_ << "    cmp x0, #0\n";
                                text_ << "    cset x0, eq\n";
                                break;
                            case UnOp::BitNot:
                                text_ << "    mvn x0, x0\n";
                                break;
                        }
                        break;
                    }
                    case MirRvalueKind::Cast: {
                        const TypeKind from = kind_of(st.rhs.a.type_id);
                        const TypeKind to = kind_of(st.rhs.type_id);
                        if (!eval_operand(st.rhs.a)) return false;
                        if (!emit_cast(from, to)) return false;
                        break;
                    }
                    default:
                        return fail("aarch64 native backend: unsupported rvalue");
                }
                store_local_value(lid);
                return true;
            }
            case MirStmtKind::CompoundAssign: {
                if (!st.lhs.is_bare_local()) {
                    return fail("aarch64 native backend: place projections are not supported yet");
                }
                const LocalId lid = st.lhs.local;
                const TypeKind lk = kind_of(fn_.locals[lid].type_id);
                if (!is_integer_kind(lk)) {
                    return fail("aarch64 native backend: compound assignment requires an integer/bool target");
                }
                load_local_value(lid);
                store_scratch(0, "x0");
                if (!eval_operand(st.op)) return false;
                load_scratch(0, "x1");
                BinOp op = compound_to_binop(st.compound_op);
                if (op == st.compound_op) {
                    return fail("aarch64 native backend: unsupported compound operator");
                }
                if (!emit_binary_op(op, lk)) return false;
                store_local_value(lid);
                return true;
            }
            default:
                return fail("aarch64 native backend: unsupported statement");
        }
    }

    bool emit_print(const MirStmt& st) {
        const TypeKind k = kind_of(st.op.type_id);
        if (k == TypeKind::Str) {
            if (!eval_operand(st.op)) return false;
            // fwrite(ptr, 1, len, stdout) then putchar('\n')
            text_ << "    mov x2, x1\n";
            text_ << "    mov x1, #1\n";
            text_ << "    adrp x3, :got:stdout\n";
            text_ << "    ldr x3, [x3, :got_lo12:stdout]\n";
            text_ << "    ldr x3, [x3]\n";
            text_ << "    bl fwrite\n";
            if (st.newline) {
                text_ << "    mov w0, #10\n";
                text_ << "    bl putchar\n";
            }
            return true;
        }
        if (!is_integer_kind(k)) {
            return fail("aarch64 native backend: unsupported print type");
        }
        if (!eval_operand(st.op)) return false;
        if (k == TypeKind::Bool) {
            text_ << "    adrp x1, .Ltrue\n";
            text_ << "    add x1, x1, :lo12:.Ltrue\n";
            text_ << "    adrp x2, .Lfalse\n";
            text_ << "    add x2, x2, :lo12:.Lfalse\n";
            text_ << "    cmp x0, #0\n";
            text_ << "    csel x1, x1, x2, ne\n";
            const std::string fmt = st.newline ? ".Lfmt_s_nl" : ".Lfmt_s";
            text_ << "    adrp x0, " << fmt << "\n";
            text_ << "    add x0, x0, :lo12:" << fmt << "\n";
            text_ << "    bl printf\n";
            return true;
        }
        if (k == TypeKind::Char) {
            text_ << "    mov x1, x0\n";
            const std::string fmt = st.newline ? ".Lfmt_c_nl" : ".Lfmt_c";
            text_ << "    adrp x0, " << fmt << "\n";
            text_ << "    add x0, x0, :lo12:" << fmt << "\n";
            text_ << "    bl printf\n";
            return true;
        }
        text_ << "    mov x1, x0\n";
        const bool sgn = is_signed_kind(k);
        std::string fmt;
        if (sgn) fmt = st.newline ? ".Lfmt_i64_nl" : ".Lfmt_i64";
        else fmt = st.newline ? ".Lfmt_u64_nl" : ".Lfmt_u64";
        text_ << "    adrp x0, " << fmt << "\n";
        text_ << "    add x0, x0, :lo12:" << fmt << "\n";
        text_ << "    bl printf\n";
        return true;
    }

    bool emit_term(const MirTerminator& t) {
        switch (t.kind) {
            case MirTermKind::None:
                text_ << "    b " << ret_label() << "\n";
                return true;
            case MirTermKind::Goto:
                text_ << "    b " << bb_label(t.target) << "\n";
                return true;
            case MirTermKind::Branch:
                if (!eval_operand(t.cond)) return false;
                text_ << "    cmp x0, #0\n";
                text_ << "    b.ne " << bb_label(t.target) << "\n";
                text_ << "    b " << bb_label(t.else_target) << "\n";
                return true;
            case MirTermKind::Return:
                if (t.has_ret_val) {
                    if (!eval_operand(t.ret_val)) return false;
                    if (is_integer_kind(kind_of(fn_.ret_type))) {
                        canonicalize("x0", kind_of(fn_.ret_type));
                    }
                } else {
                    text_ << "    mov x0, #0\n";
                }
                text_ << "    b " << ret_label() << "\n";
                return true;
            case MirTermKind::Call:
                return emit_call(t);
            case MirTermKind::Unreachable:
                text_ << "    brk #1\n";
                return true;
        }
        return fail("aarch64 native backend: unknown terminator");
    }

    bool emit_call(const MirTerminator& t) {
        const FnSig& sig = sem_.functions[t.fn_idx];
        std::vector<int> scheduled; // scratch index for each argument register in order
        int next_scratch = 0;
        for (const MirOperand& arg : t.args) {
            if (arg.kind == MirOperandKind::AddrOf) {
                return fail("aarch64 native backend: inout/address-of call arguments are not supported yet");
            }
            const TypeKind ak = kind_of(arg.type_id);
            if (!is_supported_value_kind(ak)) {
                return fail("aarch64 native backend: unsupported call argument type");
            }
            if (ak == TypeKind::Str) {
                if (!eval_operand(arg)) return false;
                if (next_scratch + 2 > 16) {
                    return fail("aarch64 native backend: too many call arguments");
                }
                const int idx0 = next_scratch++;
                const int idx1 = next_scratch++;
                store_scratch(idx0, "x0");
                store_scratch(idx1, "x1");
                if (sig.is_extern) {
                    if (scheduled.size() >= 8) {
                        return fail("aarch64 native backend: more than 8 argument registers are not supported yet");
                    }
                    scheduled.push_back(idx0);
                } else {
                    if (scheduled.size() + 2 > 8) {
                        return fail("aarch64 native backend: more than 8 argument registers are not supported yet");
                    }
                    scheduled.push_back(idx0);
                    scheduled.push_back(idx1);
                }
            } else {
                if (!eval_operand(arg)) return false;
                canonicalize("x0", ak);
                if (next_scratch >= 16) {
                    return fail("aarch64 native backend: too many call arguments");
                }
                const int idx = next_scratch++;
                store_scratch(idx, "x0");
                if (scheduled.size() >= 8) {
                    return fail("aarch64 native backend: more than 8 argument registers are not supported yet");
                }
                scheduled.push_back(idx);
            }
        }
        for (size_t r = 0; r < scheduled.size(); ++r) {
            load_scratch(scheduled[r], "x" + std::to_string(r));
        }
        text_ << "    bl " << sig.c_name << "\n";
        if (t.has_call_dest) {
            if (!t.call_dest.is_bare_local()) {
                return fail("aarch64 native backend: place projections are not supported yet");
            }
            const TypeKind dk = kind_of(fn_.locals[t.call_dest.local].type_id);
            if (!is_supported_value_kind(dk)) {
                return fail("aarch64 native backend: unsupported call result type");
            }
            if (dk == TypeKind::Str) {
                store_local_value(t.call_dest.local);
            } else {
                canonicalize("x0", dk);
                store_local_value(t.call_dest.local);
            }
        }
        if (t.target != kInvalidMirId) {
            text_ << "    b " << bb_label(t.target) << "\n";
        }
        return true;
    }
};

} // namespace

CodegenOutput AArch64Backend::emit_mir(const MirProgram& mir,
                                        const SemanticInfo& sem,
                                        OptProfile) {
    CodegenOutput out;
    std::ostringstream text;
    std::ostringstream rodata;
    std::map<std::string, std::string> str_labels;
    size_t str_counter = 0;

    text << "    .text\n";
    for (const MirFn& fn : mir.functions) {
        if (fn.is_extern) continue;
        AArch64FnEmitter e(fn, sem, text, rodata, str_labels, str_counter);
        e.emit();
        if (!e.ok()) {
            out.ok = false;
            out.error = e.error();
            return out;
        }
    }

    if (mir.entry_fn_idx != kInvalidMirId) {
        const FnSig& main_sig = sem.functions[mir.entry_fn_idx];
        if (!main_sig.param_types.empty()) {
            out.ok = false;
            out.error = "aarch64 native backend: main with arguments is not supported yet";
            return out;
        }
        text << "    .p2align 2\n";
        text << "    .globl main\n";
        text << "    .type main, @function\n";
        text << "main:\n";
        text << "    stp x29, x30, [sp, #-16]!\n";
        text << "    mov x29, sp\n";
        text << "    bl " << main_sig.c_name << "\n";
        if (main_sig.ret_type == sem.unit_type() || main_sig.ret_type == 0) {
            text << "    mov x0, #0\n";
        }
        text << "    mov sp, x29\n";
        text << "    ldp x29, x30, [sp], #16\n";
        text << "    ret\n";
    }

    text << "    .section .rodata\n";
    text << ".Lfmt_i64: .string \"%lld\"\n";
    text << ".Lfmt_i64_nl: .string \"%lld\\n\"\n";
    text << ".Lfmt_u64: .string \"%llu\"\n";
    text << ".Lfmt_u64_nl: .string \"%llu\\n\"\n";
    text << ".Lfmt_s: .string \"%s\"\n";
    text << ".Lfmt_s_nl: .string \"%s\\n\"\n";
    text << ".Lfmt_c: .string \"%c\"\n";
    text << ".Lfmt_c_nl: .string \"%c\\n\"\n";
    text << ".Ltrue: .string \"true\"\n";
    text << ".Lfalse: .string \"false\"\n";
    text << rodata.str();
    text << "    .section .note.GNU-stack,\"\",@progbits\n";

    out.ok = true;
    out.source = text.str();
    return out;
}

} // namespace rime
