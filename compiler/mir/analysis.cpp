#include "compiler/mir/analysis.hpp"

#include <algorithm>

namespace rime {

LocalBitSet::LocalBitSet(size_t size) {
    resize(size);
}

void LocalBitSet::resize(size_t size) {
    size_ = size;
    const size_t words = (size + 63u) / 64u;
    words_.resize(words, 0u);
    if (words > 0 && (size % 64u) != 0u) {
        words_.back() &= (uint64_t(1) << (size % 64u)) - 1u;
    }
}

void LocalBitSet::set(LocalId id) {
    if (id == kInvalidMirId) return;
    if (static_cast<size_t>(id) >= size_) resize(static_cast<size_t>(id) + 1u);
    words_[id / 64u] |= uint64_t(1) << (id % 64u);
}

void LocalBitSet::clear(LocalId id) {
    if (id == kInvalidMirId || static_cast<size_t>(id) >= size_) return;
    words_[id / 64u] &= ~(uint64_t(1) << (id % 64u));
}

bool LocalBitSet::test(LocalId id) const {
    if (id == kInvalidMirId || static_cast<size_t>(id) >= size_) return false;
    return (words_[id / 64u] & (uint64_t(1) << (id % 64u))) != 0u;
}

bool LocalBitSet::any() const {
    for (uint64_t w : words_) {
        if (w != 0u) return true;
    }
    return false;
}

size_t LocalBitSet::count() const {
    size_t n = 0;
    for (uint64_t w : words_) n += static_cast<size_t>(__builtin_popcountll(w));
    return n;
}

void LocalBitSet::or_with(const LocalBitSet& other) {
    if (other.size_ > size_) resize(other.size_);
    for (size_t i = 0; i < other.words_.size(); ++i) words_[i] |= other.words_[i];
}

void LocalBitSet::subtract(const LocalBitSet& other) {
    const size_t n = std::min(words_.size(), other.words_.size());
    for (size_t i = 0; i < n; ++i) words_[i] &= ~other.words_[i];
}

bool LocalBitSet::operator==(const LocalBitSet& other) const {
    return size_ == other.size_ && words_ == other.words_;
}

std::vector<LocalId> LocalBitSet::values() const {
    std::vector<LocalId> out;
    out.reserve(count());
    for (size_t id = 0; id < size_; ++id) {
        if (test(static_cast<LocalId>(id))) out.push_back(static_cast<LocalId>(id));
    }
    return out;
}

bool mir_rvalue_uses_a(MirRvalueKind k) {
    return k != MirRvalueKind::RegionNew &&
           k != MirRvalueKind::StructLit &&
           k != MirRvalueKind::ScopeNew &&
           k != MirRvalueKind::ScopeIsCancelled &&
           k != MirRvalueKind::StdinReadLine &&
           k != MirRvalueKind::StdinReadAll &&
           k != MirRvalueKind::StringNew;
}

bool mir_rvalue_uses_b(MirRvalueKind k) {
    return k == MirRvalueKind::Binary ||
           k == MirRvalueKind::ChanSend ||
           k == MirRvalueKind::AtomicAdd ||
           k == MirRvalueKind::ArgsGet ||
           k == MirRvalueKind::ArgsIndex ||
           k == MirRvalueKind::FileOpen ||
           k == MirRvalueKind::FileWrite ||
           k == MirRvalueKind::FileSeek ||
           k == MirRvalueKind::TcpConnect ||
           k == MirRvalueKind::TcpSend ||
           k == MirRvalueKind::TcpRecv ||
           k == MirRvalueKind::TcpListen ||
           k == MirRvalueKind::UdpBind ||
           k == MirRvalueKind::UdpConnect ||
           k == MirRvalueKind::UdpSend ||
           k == MirRvalueKind::UdpSendTo ||
           k == MirRvalueKind::UdpRecv ||
           k == MirRvalueKind::TlsConnect ||
           k == MirRvalueKind::TlsConnectInsecure ||
           k == MirRvalueKind::TlsSend ||
           k == MirRvalueKind::TlsRecv ||
           k == MirRvalueKind::TlsListen ||
           k == MirRvalueKind::VecGet ||
           k == MirRvalueKind::VecIndex ||
           k == MirRvalueKind::VecSet ||
           k == MirRvalueKind::VecSlice ||
           k == MirRvalueKind::StrSlice ||
           k == MirRvalueKind::StrFind ||
           k == MirRvalueKind::StrRFind ||
           k == MirRvalueKind::StrContains ||
           k == MirRvalueKind::StrStartsWith ||
           k == MirRvalueKind::StrEndsWith ||
           k == MirRvalueKind::SliceGet ||
           k == MirRvalueKind::MapGet ||
           k == MirRvalueKind::MapContains ||
           k == MirRvalueKind::MapRemove;
}

bool mir_rvalue_uses_c(MirRvalueKind k) {
    return k == MirRvalueKind::VecSet || k == MirRvalueKind::VecSlice ||
           k == MirRvalueKind::StrSlice || k == MirRvalueKind::FileSeek ||
           k == MirRvalueKind::UdpSendTo ||
           k == MirRvalueKind::TlsListen;
}

void collect_mir_operand_effects(const MirOperand& op,
                                  LocalBitSet& uses,
                                  LocalBitSet& defs,
                                  LocalBitSet* address_taken) {
    if (op.kind == MirOperandKind::Const) return;
    const LocalId lid = op.place.local;
    if (lid == kInvalidMirId) return;
    uses.set(lid);
    if (op.kind == MirOperandKind::AddrOf) {
        // The callee or spawned task can read or write through the pointer.
        defs.set(lid);
        if (address_taken) address_taken->set(lid);
    }
}

void collect_mir_rvalue_effects(const MirRvalue& rv,
                                 LocalBitSet& uses,
                                 LocalBitSet& defs,
                                 LocalBitSet* address_taken) {
    if (mir_rvalue_uses_a(rv.kind)) {
        if (rv.kind != MirRvalueKind::VariantCtor || rv.a.type_id != 0) {
            collect_mir_operand_effects(rv.a, uses, defs, address_taken);
        }
    }
    if (mir_rvalue_uses_b(rv.kind)) {
        collect_mir_operand_effects(rv.b, uses, defs, address_taken);
    }
    if (mir_rvalue_uses_c(rv.kind)) {
        collect_mir_operand_effects(rv.c, uses, defs, address_taken);
    }
    if ((rv.kind == MirRvalueKind::RegionAlloc || rv.kind == MirRvalueKind::ScopeIsCancelled) &&
        rv.arena_local != kInvalidMirId) {
        uses.set(rv.arena_local);
    }
    for (const MirFieldInit& fi : rv.fields) {
        collect_mir_operand_effects(fi.value, uses, defs, address_taken);
    }
}

void collect_mir_stmt_effects(const MirStmt& st,
                               LocalBitSet& uses,
                               LocalBitSet& defs,
                               LocalBitSet* address_taken) {
    switch (st.kind) {
        case MirStmtKind::Nop:
            return;
        case MirStmtKind::Assign:
            if (st.lhs.local != kInvalidMirId) {
                defs.set(st.lhs.local);
                // Writing a projected field mutates the base aggregate in place.
                if (!st.lhs.proj.empty()) uses.set(st.lhs.local);
            }
            collect_mir_rvalue_effects(st.rhs, uses, defs, address_taken);
            return;
        case MirStmtKind::CompoundAssign:
            if (st.lhs.local != kInvalidMirId) {
                uses.set(st.lhs.local);
                defs.set(st.lhs.local);
            }
            collect_mir_operand_effects(st.op, uses, defs, address_taken);
            return;
        case MirStmtKind::RegionWrite:
        case MirStmtKind::AtomicStore:
        case MirStmtKind::StringPush:
        case MirStmtKind::StringPushChar:
        case MirStmtKind::VecPush:
            collect_mir_operand_effects(st.rhs.a, uses, defs, address_taken);
            collect_mir_operand_effects(st.rhs.b, uses, defs, address_taken);
            return;
        case MirStmtKind::MapInsert:
            collect_mir_operand_effects(st.rhs.a, uses, defs, address_taken);
            collect_mir_operand_effects(st.rhs.b, uses, defs, address_taken);
            collect_mir_operand_effects(st.rhs.c, uses, defs, address_taken);
            return;
        case MirStmtKind::Print:
        case MirStmtKind::ChanClose:
        case MirStmtKind::FileFlush:
        case MirStmtKind::FileClose:
        case MirStmtKind::TcpClose:
        case MirStmtKind::TcpListenerClose:
        case MirStmtKind::UdpClose:
        case MirStmtKind::TlsClose:
        case MirStmtKind::TlsListenerClose:
        case MirStmtKind::StringClear:
        case MirStmtKind::VecClear:
        case MirStmtKind::MapClear:
            collect_mir_operand_effects(st.op, uses, defs, address_taken);
            return;
        case MirStmtKind::Drop:
        case MirStmtKind::RegionFree:
        case MirStmtKind::ScopeCancel:
        case MirStmtKind::ScopeFree:
        case MirStmtKind::ChanFree:
        case MirStmtKind::AtomicFree:
        case MirStmtKind::FileFree:
        case MirStmtKind::TcpFree:
        case MirStmtKind::TcpListenerFree:
        case MirStmtKind::UdpFree:
        case MirStmtKind::TlsFree:
        case MirStmtKind::TlsListenerFree:
        case MirStmtKind::StringFree:
        case MirStmtKind::VecFree:
        case MirStmtKind::SliceFree:
        case MirStmtKind::MapFree:
            if (st.local != kInvalidMirId) uses.set(st.local);
            return;
        case MirStmtKind::ScopeSpawn:
            if (st.spawn_scope_local != kInvalidMirId) uses.set(st.spawn_scope_local);
            for (const MirOperand& arg : st.spawn_args) {
                collect_mir_operand_effects(arg, uses, defs, address_taken);
            }
            if (st.spawn_dest != kInvalidMirId) defs.set(st.spawn_dest);
            return;
    }
}

void collect_mir_term_effects(const MirTerminator& term,
                               LocalBitSet& uses,
                               LocalBitSet& defs,
                               LocalBitSet* address_taken) {
    switch (term.kind) {
        case MirTermKind::Branch:
            collect_mir_operand_effects(term.cond, uses, defs, address_taken);
            return;
        case MirTermKind::Call:
            for (const MirOperand& arg : term.args) {
                collect_mir_operand_effects(arg, uses, defs, address_taken);
            }
            if (term.has_call_dest && term.call_dest.local != kInvalidMirId) {
                defs.set(term.call_dest.local);
                if (!term.call_dest.proj.empty()) uses.set(term.call_dest.local);
            }
            return;
        case MirTermKind::Return:
            if (term.has_ret_val) {
                collect_mir_operand_effects(term.ret_val, uses, defs, address_taken);
            }
            return;
        case MirTermKind::None:
        case MirTermKind::Goto:
        case MirTermKind::Unreachable:
            return;
    }
}

MirFnAnalysis analyze_mir(const MirFn& fn) {
    MirFnAnalysis out;
    out.local_count = fn.locals.size();
    out.address_taken.resize(out.local_count);
    out.blocks.resize(fn.blocks.size());

    // 1. Per-instruction uses/defs and block-level upward-exposed uses/defs.
    for (size_t bi = 0; bi < fn.blocks.size(); ++bi) {
        const MirBasicBlock& bb = fn.blocks[bi];
        MirBlockAnalysis& ba = out.blocks[bi];
        ba.uses.resize(out.local_count);
        ba.defs.resize(out.local_count);
        ba.live_in.resize(out.local_count);
        ba.live_out.resize(out.local_count);
        if (!bb.alive) continue;

        ba.stmts.resize(bb.stmts.size());
        for (size_t i = 0; i < bb.stmts.size(); ++i) {
            MirInstAnalysis& ia = ba.stmts[i];
            ia.uses.resize(out.local_count);
            ia.defs.resize(out.local_count);
            ia.live_before.resize(out.local_count);
            ia.live_after.resize(out.local_count);
            collect_mir_stmt_effects(bb.stmts[i], ia.uses, ia.defs, &out.address_taken);

            LocalBitSet exposed = ia.uses;
            exposed.subtract(ba.defs);
            ba.uses.or_with(exposed);
            ba.defs.or_with(ia.defs);
        }
        ba.term.uses.resize(out.local_count);
        ba.term.defs.resize(out.local_count);
        ba.term.live_before.resize(out.local_count);
        ba.term.live_after.resize(out.local_count);
        collect_mir_term_effects(bb.term, ba.term.uses, ba.term.defs, &out.address_taken);
        {
            LocalBitSet exposed = ba.term.uses;
            exposed.subtract(ba.defs);
            ba.uses.or_with(exposed);
            ba.defs.or_with(ba.term.defs);
        }

        auto add_succ = [&](BlockId to) {
            if (to == kInvalidMirId || to >= fn.blocks.size() || !fn.blocks[to].alive) return;
            if (std::find(ba.successors.begin(), ba.successors.end(), to) == ba.successors.end()) {
                ba.successors.push_back(to);
            }
        };
        switch (bb.term.kind) {
            case MirTermKind::Goto:
                add_succ(bb.term.target);
                break;
            case MirTermKind::Branch:
                add_succ(bb.term.target);
                add_succ(bb.term.else_target);
                break;
            case MirTermKind::Call:
                add_succ(bb.term.target);
                break;
            case MirTermKind::None:
            case MirTermKind::Return:
            case MirTermKind::Unreachable:
                break;
        }
    }

    for (size_t bi = 0; bi < fn.blocks.size(); ++bi) {
        for (BlockId succ : out.blocks[bi].successors) {
            out.blocks[succ].predecessors.push_back(static_cast<BlockId>(bi));
        }
    }

    // 2. Dataflow fixed point: live_in = uses U (live_out - defs),
    //    live_out = union(live_in of successors).
    bool changed = true;
    while (changed) {
        changed = false;
        for (size_t bi = 0; bi < fn.blocks.size(); ++bi) {
            if (!fn.blocks[bi].alive) continue;
            MirBlockAnalysis& ba = out.blocks[bi];
            LocalBitSet live_out(out.local_count);
            for (BlockId succ : ba.successors) {
                live_out.or_with(out.blocks[succ].live_in);
            }
            LocalBitSet live_in = ba.uses;
            LocalBitSet killed = live_out;
            killed.subtract(ba.defs);
            live_in.or_with(killed);
            if (live_in != ba.live_in || live_out != ba.live_out) {
                ba.live_in = std::move(live_in);
                ba.live_out = std::move(live_out);
                changed = true;
            }
        }
    }

    // 3. Backward instruction-level liveness and per-call live-across sets.
    for (size_t bi = 0; bi < fn.blocks.size(); ++bi) {
        const MirBasicBlock& bb = fn.blocks[bi];
        if (!bb.alive) continue;
        MirBlockAnalysis& ba = out.blocks[bi];
        LocalBitSet live = ba.live_out;

        ba.term.live_after = live;
        ba.term.live_before = ba.term.uses;
        {
            LocalBitSet tail = live;
            tail.subtract(ba.term.defs);
            ba.term.live_before.or_with(tail);
        }
        live = ba.term.live_before;

        for (size_t i = ba.stmts.size(); i-- > 0;) {
            MirInstAnalysis& ia = ba.stmts[i];
            ia.live_after = live;
            ia.live_before = ia.uses;
            LocalBitSet tail = live;
            tail.subtract(ia.defs);
            ia.live_before.or_with(tail);
            live = ia.live_before;
        }

        if (bb.term.kind == MirTermKind::Call) {
            MirCallLiveness call;
            call.block = bb.id;
            call.statement_index = bb.stmts.size();
            call.is_terminator = true;
            call.live_before = ba.term.live_before;
            call.live_after = ba.term.live_after;
            out.calls.push_back(std::move(call));
        }
    }

    return out;
}

bool mir_program_uses_blocking_io(const MirProgram& prog) {
    auto blocking = [](MirRvalueKind k) {
        switch (k) {
            case MirRvalueKind::StdinReadLine:
            case MirRvalueKind::StdinReadAll:
            case MirRvalueKind::FileOpen:
            case MirRvalueKind::FileReadLine:
            case MirRvalueKind::FileReadAll:
            case MirRvalueKind::FileWrite:
            case MirRvalueKind::FileSeek:
            case MirRvalueKind::FileTell:
            case MirRvalueKind::TcpConnect:
            case MirRvalueKind::TcpSend:
            case MirRvalueKind::TcpRecv:
            case MirRvalueKind::TcpListen:
            case MirRvalueKind::TcpAccept:
            case MirRvalueKind::UdpBind:
            case MirRvalueKind::UdpConnect:
            case MirRvalueKind::UdpSend:
            case MirRvalueKind::UdpSendTo:
            case MirRvalueKind::UdpRecv:
            case MirRvalueKind::TlsConnect:
            case MirRvalueKind::TlsConnectInsecure:
            case MirRvalueKind::TlsSend:
            case MirRvalueKind::TlsRecv:
            case MirRvalueKind::TlsListen:
            case MirRvalueKind::TlsListenerAccept:
                return true;
            default:
                return false;
        }
    };
    for (const MirFn& fn : prog.functions) {
        for (const MirBasicBlock& bb : fn.blocks) {
            if (!bb.alive) continue;
            for (const MirStmt& st : bb.stmts) {
                if (st.kind == MirStmtKind::Assign && blocking(st.rhs.kind)) return true;
            }
        }
    }
    return false;
}

} // namespace rime
