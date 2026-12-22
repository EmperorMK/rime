#include "compiler/backend/x86_64_backend.hpp"

#include <cstdint>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace rime {
namespace {

constexpr const char* kArgRegs64[] = {"%rdi", "%rsi", "%rdx", "%rcx", "%r8", "%r9"};
constexpr const char* kArgRegs32[] = {"%edi", "%esi", "%edx", "%ecx", "%r8d", "%r9d"};

bool is_integer(TypeKind k) {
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

bool is_signed(TypeKind k) {
    switch (k) {
        case TypeKind::I8: case TypeKind::I16: case TypeKind::I32:
        case TypeKind::I64: case TypeKind::Isize:
            return true;
        default:
            return false;
    }
}

// Emits one Rime function as System V AMD64 assembly (GNU as, AT&T syntax).
// Values live in 8-byte stack slots (16 for `str`); %rax is the accumulator
// and %r10/%rcx are scratch. Correctness first: no register allocation yet.
class FnEmitter {
public:
    FnEmitter(const MirFn& fn, const MirProgram& prog, const SemanticInfo& sem,
              std::ostringstream& text, std::ostringstream& rodata,
              std::map<std::string, std::string>& str_labels,
              size_t& str_counter)
        : fn_(fn), prog_(prog), sem_(sem), text_(text), rodata_(rodata),
          str_labels_(str_labels), str_counter_(str_counter) {}

    bool ok() const { return ok_; }
    const std::string& error() const { return error_; }

    void emit() {
        if (fn_.is_extern) return;
        allocate_slots();
        if (!ok_) return;
        emit_prologue();
        if (!ok_) return;
        for (const MirBasicBlock& bb : fn_.blocks) {
            if (!bb.alive) continue;
            text_ << bb_label(bb.id) << ":\n";
            for (const MirStmt& st : bb.stmts) {
                emit_stmt(st);
                if (!ok_) return;
            }
            emit_term(bb.term);
            if (!ok_) return;
        }
        text_ << ret_label() << ":\n";
        text_ << "    leave\n";
        text_ << "    ret\n";
    }

private:
    TypeKind kind(TypeId t) const { return sem_.types[t].kind; }
    const std::string& type_name_of(TypeId t) const { return sem_.types[t].name; }
    std::string mem(int off) const { return std::to_string(off) + "(%rbp)"; }
    std::string bb_label(BlockId id) const {
        return ".L" + std::to_string(fn_.fn_idx) + "_" + std::to_string(id);
    }
    std::string ret_label() const { return ".Lret" + std::to_string(fn_.fn_idx); }
    bool fail(const std::string& msg) {
        ok_ = false;
        error_ = msg;
        return false;
    }

    static bool scalar_kind(TypeKind k) {
        return k == TypeKind::Unit || k == TypeKind::Str || is_integer(k);
    }

    void allocate_slots() {
        slot_.assign(fn_.locals.size(), 0);
        int off = 0;
        for (const MirLocal& loc : fn_.locals) {
            TypeKind k = kind(loc.type_id);
            if (!scalar_kind(k)) {
                fail("native backend: unsupported local type '" + type_name_of(loc.type_id) + "'");
                return;
            }
            int sz = (k == TypeKind::Str) ? 16 : 8;
            off -= sz;
            slot_[loc.id] = off;
        }
        // 48 bytes of call scratch keeps argument staging simple and aligned.
        scratch_ = off - 48;
        off = scratch_;
        frame_ = ((-off) + 15) / 16 * 16;
    }

    void emit_prologue() {
        text_ << "    .p2align 4\n";
        text_ << fn_.c_name << ":\n";
        text_ << "    pushq %rbp\n";
        text_ << "    movq %rsp, %rbp\n";
        if (frame_ > 0) text_ << "    subq $" << frame_ << ", %rsp\n";
        for (size_t i = 0; i < fn_.param_locals.size(); ++i) {
            LocalId lid = fn_.param_locals[i];
            if (i >= 6) {
                fail("native backend: more than 6 parameters");
                return;
            }
            TypeKind k = kind(fn_.locals[lid].type_id);
            if (k == TypeKind::Str) {
                fail("native backend: str parameters are not supported yet");
                return;
            }
            switch (k) {
                case TypeKind::I8: case TypeKind::I16: case TypeKind::I32:
                    text_ << "    movslq " << kArgRegs32[i] << ", %rax\n";
                    text_ << "    movq %rax, " << mem(slot_[lid]) << "\n";
                    break;
                case TypeKind::U8: case TypeKind::U16: case TypeKind::U32:
                case TypeKind::Bool: case TypeKind::Char:
                    text_ << "    movl " << kArgRegs32[i] << ", %eax\n";
                    text_ << "    movq %rax, " << mem(slot_[lid]) << "\n";
                    break;
                default:
                    text_ << "    movq " << kArgRegs64[i] << ", " << mem(slot_[lid]) << "\n";
                    break;
            }
        }
    }

    bool emit_stmt(const MirStmt& st) {
        switch (st.kind) {
            case MirStmtKind::Nop:
            case MirStmtKind::Drop:
                return true;
            case MirStmtKind::Assign:
                if (!emit_rvalue(st.rhs)) return false;
                return store_lhs(st.lhs);
            case MirStmtKind::CompoundAssign: {
                if (!load_place(st.lhs)) return false;
                text_ << "    movq %rax, %r10\n";
                if (!eval_operand(st.op)) return false;
                BinOp op = st.compound_op;
                switch (op) {
                    case BinOp::AddAssign: op = BinOp::Add; break;
                    case BinOp::SubAssign: op = BinOp::Sub; break;
                    case BinOp::MulAssign: op = BinOp::Mul; break;
                    case BinOp::DivAssign: op = BinOp::Div; break;
                    case BinOp::ModAssign: op = BinOp::Mod; break;
                    default: break;
                }
                if (!emit_binop(op, kind(st.op.type_id))) return false;
                return store_lhs(st.lhs);
            }
            case MirStmtKind::Print:
                return emit_print(st);
            default:
                return fail("native backend: unsupported statement");
        }
    }

    bool emit_rvalue(const MirRvalue& rv) {
        switch (rv.kind) {
            case MirRvalueKind::Use:
                return eval_operand(rv.a);
            case MirRvalueKind::Binary: {
                if (rv.a.type_id == sem_.str_type()) {
                    return fail("native backend: str comparison is not supported yet");
                }
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, %r10\n";
                if (!eval_operand(rv.b)) return false;
                return emit_binop(rv.bin_op, kind(rv.type_id));
            }
            case MirRvalueKind::Unary: {
                if (!eval_operand(rv.a)) return false;
                return emit_unop(rv.un_op);
            }
            case MirRvalueKind::Cast: {
                if (!eval_operand(rv.a)) return false;
                return emit_cast(kind(rv.type_id));
            }
            default:
                return fail("native backend: unsupported rvalue");
        }
    }

    bool eval_operand(const MirOperand& op) {
        switch (op.kind) {
            case MirOperandKind::Copy:
            case MirOperandKind::Move:
                return load_place(op.place);
            case MirOperandKind::Const:
                return emit_const(op.constant);
            case MirOperandKind::AddrOf:
                return fail("native backend: inout/address-of operands are not supported yet");
        }
        return fail("native backend: unknown operand");
    }

    bool emit_const(const MirConst& c) {
        switch (c.kind) {
            case MirConstKind::Unit:
                text_ << "    xorl %eax, %eax\n";
                return true;
            case MirConstKind::Bool:
                text_ << "    movl $" << (c.bool_val ? 1 : 0) << ", %eax\n";
                return true;
            case MirConstKind::Int:
            case MirConstKind::Char:
                text_ << "    movabsq $" << c.int_val << ", %rax\n";
                return true;
            case MirConstKind::Str:
                text_ << "    leaq " << str_label_for(c.text) << "(%rip), %rax\n";
                return true;
            default:
                return fail("native backend: unsupported constant");
        }
    }

    bool load_place(const MirPlace& p) {
        if (!p.proj.empty()) {
            return fail("native backend: place projections are not supported yet");
        }
        TypeKind k = kind(fn_.locals[p.local].type_id);
        if (k == TypeKind::Str) {
            return fail("native backend: str values are only supported in print");
        }
        text_ << "    movq " << mem(slot_[p.local]) << ", %rax\n";
        return true;
    }

    bool store_lhs(const MirPlace& lhs) {
        if (!lhs.proj.empty()) {
            return fail("native backend: place projections are not supported yet");
        }
        text_ << "    movq %rax, " << mem(slot_[lhs.local]) << "\n";
        return true;
    }

    bool emit_binop(BinOp op, TypeKind k) {
        const bool sgn = is_signed(k);
        switch (op) {
            case BinOp::Add:
                text_ << "    addq %r10, %rax\n";
                return true;
            case BinOp::Sub:
                text_ << "    movq %rax, %rcx\n    movq %r10, %rax\n    subq %rcx, %rax\n";
                return true;
            case BinOp::Mul:
                text_ << "    imulq %r10, %rax\n";
                return true;
            case BinOp::Div:
            case BinOp::Mod:
                text_ << "    movq %rax, %rcx\n    movq %r10, %rax\n";
                if (sgn) text_ << "    cqto\n    idivq %rcx\n";
                else text_ << "    xorl %edx, %edx\n    divq %rcx\n";
                if (op == BinOp::Mod) text_ << "    movq %rdx, %rax\n";
                return true;
            case BinOp::BitAnd:
            case BinOp::And:
                text_ << "    andq %r10, %rax\n";
                return true;
            case BinOp::BitOr:
            case BinOp::Or:
                text_ << "    orq %r10, %rax\n";
                return true;
            case BinOp::BitXor:
                text_ << "    xorq %r10, %rax\n";
                return true;
            case BinOp::Eq:
                text_ << "    cmpq %rax, %r10\n    sete %al\n    movzbq %al, %rax\n";
                return true;
            case BinOp::Ne:
                text_ << "    cmpq %rax, %r10\n    setne %al\n    movzbq %al, %rax\n";
                return true;
            case BinOp::Lt:
                text_ << "    cmpq %rax, %r10\n    set" << (sgn ? "l" : "b") << " %al\n    movzbq %al, %rax\n";
                return true;
            case BinOp::Le:
                text_ << "    cmpq %rax, %r10\n    set" << (sgn ? "le" : "be") << " %al\n    movzbq %al, %rax\n";
                return true;
            case BinOp::Gt:
                text_ << "    cmpq %rax, %r10\n    set" << (sgn ? "g" : "a") << " %al\n    movzbq %al, %rax\n";
                return true;
            case BinOp::Ge:
                text_ << "    cmpq %rax, %r10\n    set" << (sgn ? "ge" : "ae") << " %al\n    movzbq %al, %rax\n";
                return true;
            default:
                return fail("native backend: unsupported binary operator");
        }
    }

    bool emit_unop(UnOp op) {
        switch (op) {
            case UnOp::Neg:
                text_ << "    negq %rax\n";
                return true;
            case UnOp::Not:
                text_ << "    xorq $1, %rax\n";
                return true;
            case UnOp::BitNot:
                text_ << "    notq %rax\n";
                return true;
        }
        return fail("native backend: unknown unary operator");
    }

    bool emit_cast(TypeKind target) {
        switch (target) {
            case TypeKind::I8: text_ << "    movsbq %al, %rax\n"; return true;
            case TypeKind::I16: text_ << "    movswq %ax, %rax\n"; return true;
            case TypeKind::I32: text_ << "    movslq %eax, %rax\n"; return true;
            case TypeKind::U8: text_ << "    movzbq %al, %rax\n"; return true;
            case TypeKind::U16: text_ << "    movzwq %ax, %rax\n"; return true;
            case TypeKind::U32: text_ << "    movl %eax, %eax\n"; return true;
            case TypeKind::Bool:
                text_ << "    testq %rax, %rax\n    setne %al\n    movzbq %al, %rax\n";
                return true;
            case TypeKind::Char:
                text_ << "    movl %eax, %eax\n";
                return true;
            case TypeKind::Unit:
                text_ << "    xorl %eax, %eax\n";
                return true;
            case TypeKind::I64: case TypeKind::Isize:
            case TypeKind::U64: case TypeKind::Usize:
                return true;
            default:
                return fail("native backend: unsupported cast target");
        }
    }

    bool emit_print(const MirStmt& st) {
        const TypeKind k = kind(st.op.type_id);
        if (k == TypeKind::Str) {
            if (st.op.kind == MirOperandKind::Const && st.op.constant.kind == MirConstKind::Str) {
                text_ << "    leaq " << str_label_for(st.op.constant.text) << "(%rip), %rsi\n";
                text_ << "    leaq " << (st.newline ? ".Lfmt_s_nl" : ".Lfmt_s") << "(%rip), %rdi\n";
                text_ << "    xorl %eax, %eax\n    call printf@PLT\n";
                return true;
            }
            if ((st.op.kind == MirOperandKind::Copy || st.op.kind == MirOperandKind::Move) &&
                st.op.place.proj.empty()) {
                LocalId lid = st.op.place.local;
                text_ << "    movq " << mem(slot_[lid]) << ", %rdi\n";
                text_ << "    movl $1, %esi\n";
                text_ << "    movq " << mem(slot_[lid] + 8) << ", %rdx\n";
                text_ << "    movq stdout@GOTPCREL(%rip), %rax\n    movq (%rax), %rcx\n";
                text_ << "    call fwrite@PLT\n";
                if (st.newline) text_ << "    movl $10, %edi\n    call putchar@PLT\n";
                return true;
            }
            return fail("native backend: unsupported str print operand");
        }
        if (!eval_operand(st.op)) return false;
        if (k == TypeKind::Bool) {
            text_ << "    leaq .Ltrue(%rip), %rsi\n";
            text_ << "    leaq .Lfalse(%rip), %rdx\n";
            text_ << "    testq %rax, %rax\n";
            text_ << "    cmoveq %rdx, %rsi\n";
            text_ << "    leaq " << (st.newline ? ".Lfmt_s_nl" : ".Lfmt_s") << "(%rip), %rdi\n";
            text_ << "    xorl %eax, %eax\n    call printf@PLT\n";
            return true;
        }
        if (k == TypeKind::Char) {
            text_ << "    movl %eax, %esi\n";
            text_ << "    leaq " << (st.newline ? ".Lfmt_c_nl" : ".Lfmt_c") << "(%rip), %rdi\n";
            text_ << "    xorl %eax, %eax\n    call printf@PLT\n";
            return true;
        }
        if (!is_integer(k)) return fail("native backend: unsupported print type");
        const bool sgn = is_signed(k);
        text_ << "    movq %rax, %rsi\n";
        if (sgn) text_ << "    leaq " << (st.newline ? ".Lfmt_i64_nl" : ".Lfmt_i64") << "(%rip), %rdi\n";
        else text_ << "    leaq " << (st.newline ? ".Lfmt_u64_nl" : ".Lfmt_u64") << "(%rip), %rdi\n";
        text_ << "    xorl %eax, %eax\n    call printf@PLT\n";
        return true;
    }

    bool emit_term(const MirTerminator& t) {
        switch (t.kind) {
            case MirTermKind::None:
                return true;
            case MirTermKind::Goto:
                text_ << "    jmp " << bb_label(t.target) << "\n";
                return true;
            case MirTermKind::Branch:
                if (!eval_operand(t.cond)) return false;
                text_ << "    testq %rax, %rax\n";
                text_ << "    jne " << bb_label(t.target) << "\n";
                text_ << "    jmp " << bb_label(t.else_target) << "\n";
                return true;
            case MirTermKind::Return:
                if (t.has_ret_val && !eval_operand(t.ret_val)) return false;
                text_ << "    jmp " << ret_label() << "\n";
                return true;
            case MirTermKind::Call: {
                if (t.args.size() > 6) return fail("native backend: more than 6 call arguments");
                for (size_t i = 0; i < t.args.size(); ++i) {
                    if (!eval_operand(t.args[i])) return false;
                    text_ << "    movq %rax, " << mem(scratch_ + static_cast<int>(i) * 8) << "\n";
                }
                for (size_t i = 0; i < t.args.size(); ++i)
                    text_ << "    movq " << mem(scratch_ + static_cast<int>(i) * 8) << ", "
                          << kArgRegs64[i] << "\n";
                const FnSig& sig = sem_.functions[t.fn_idx];
                text_ << "    call " << sig.c_name << (sig.is_extern ? "@PLT" : "") << "\n";
                if (t.has_call_dest) {
                    if (!t.call_dest.proj.empty())
                        return fail("native backend: place projections are not supported yet");
                    text_ << "    movq %rax, " << mem(slot_[t.call_dest.local]) << "\n";
                }
                if (t.target != kInvalidMirId) text_ << "    jmp " << bb_label(t.target) << "\n";
                return true;
            }
            case MirTermKind::Unreachable:
                text_ << "    ud2\n";
                return true;
        }
        return fail("native backend: unknown terminator");
    }

    std::string str_label_for(const std::string& raw) {
        auto it = str_labels_.find(raw);
        if (it != str_labels_.end()) return it->second;
        std::string lbl = ".Lstr" + std::to_string(str_counter_++);
        str_labels_.emplace(raw, lbl);
        rodata_ << lbl << ": .string " << raw << "\n";
        return lbl;
    }

    const MirFn& fn_;
    const MirProgram& prog_;
    const SemanticInfo& sem_;
    std::ostringstream& text_;
    std::ostringstream& rodata_;
    std::map<std::string, std::string>& str_labels_;
    size_t& str_counter_;
    std::vector<int> slot_;
    int scratch_ = 0;
    int frame_ = 0;
    bool ok_ = true;
    std::string error_;
};

} // namespace

CodegenOutput X86_64Backend::emit_mir(const MirProgram& mir, const SemanticInfo& sem,
                                      OptProfile) {
    CodegenOutput out;
    std::ostringstream text;
    std::ostringstream rodata;
    std::map<std::string, std::string> str_labels;
    size_t str_counter = 0;

    text << "    .text\n";
    for (const MirFn& fn : mir.functions) {
        FnEmitter e(fn, mir, sem, text, rodata, str_labels, str_counter);
        e.emit();
        if (!e.ok()) {
            out.ok = false;
            out.error = e.error();
            return out;
        }
    }

    if (mir.entry_fn_idx != kInvalidMirId) {
        const FnSig& main_sig = sem.functions[mir.entry_fn_idx];
        text << "    .globl main\n";
        text << "    .type main, @function\n";
        text << "main:\n";
        text << "    pushq %rbp\n";
        text << "    movq %rsp, %rbp\n";
        text << "    call " << main_sig.c_name << "\n";
        text << "    leave\n";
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
