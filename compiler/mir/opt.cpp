#include "compiler/mir/opt.hpp"

#include <queue>
#include <unordered_map>
#include <unordered_set>

namespace rime {
namespace {

bool is_int_const(const MirOperand& op, int64_t& out) {
    if (op.kind == MirOperandKind::Const && op.constant.kind == MirConstKind::Int) {
        out = op.constant.int_val;
        return true;
    }
    return false;
}

bool is_bool_const(const MirOperand& op, bool& out) {
    if (op.kind == MirOperandKind::Const && op.constant.kind == MirConstKind::Bool) {
        out = op.constant.bool_val;
        return true;
    }
    return false;
}

bool is_pure_rvalue(const MirRvalue& rv) {
    switch (rv.kind) {
        case MirRvalueKind::RegionNew:
        case MirRvalueKind::RegionAlloc:
        case MirRvalueKind::RegionRead:
        case MirRvalueKind::ScopeNew:
        case MirRvalueKind::ScopeIsCancelled:
        case MirRvalueKind::TaskJoin:
        case MirRvalueKind::ChanNew:
        case MirRvalueKind::ChanSend:
        case MirRvalueKind::ChanRecv:
        case MirRvalueKind::AtomicNew:
        case MirRvalueKind::AtomicLoad:
        case MirRvalueKind::AtomicAdd:
        case MirRvalueKind::StdinReadLine:
        case MirRvalueKind::StdinReadAll:
        case MirRvalueKind::FileOpen:
        case MirRvalueKind::FileReadLine:
        case MirRvalueKind::FileReadAll:
        case MirRvalueKind::FileWrite:
        case MirRvalueKind::FileSeek:
        case MirRvalueKind::FileTell:
        case MirRvalueKind::StringNew:
        case MirRvalueKind::StringFrom:
        case MirRvalueKind::StringLen:
        case MirRvalueKind::StringIsEmpty:
        case MirRvalueKind::StringAsStr:
        case MirRvalueKind::VecSet:
        case MirRvalueKind::MapRemove:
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
            return false;
        case MirRvalueKind::Binary:
            // Avoid eliminating potentially trapping integer div/mod
            if (rv.bin_op == BinOp::Div || rv.bin_op == BinOp::Mod) return false;
            return true;
        default:
            return true;
    }
}

bool rvalue_uses_a(MirRvalueKind k) {
    return k != MirRvalueKind::RegionNew &&
           k != MirRvalueKind::StructLit &&
           k != MirRvalueKind::ScopeNew &&
           k != MirRvalueKind::ScopeIsCancelled &&
           k != MirRvalueKind::StdinReadLine &&
           k != MirRvalueKind::StdinReadAll &&
           k != MirRvalueKind::StringNew;
}

bool rvalue_uses_b(MirRvalueKind k) {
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

bool rvalue_uses_c(MirRvalueKind k) {
    return k == MirRvalueKind::VecSet || k == MirRvalueKind::VecSlice ||
           k == MirRvalueKind::StrSlice || k == MirRvalueKind::FileSeek ||
           k == MirRvalueKind::UdpSendTo ||
           k == MirRvalueKind::TlsListen;
}

void mark_operand_reads(const MirOperand& op, std::unordered_set<LocalId>& used) {
    if (op.kind == MirOperandKind::Copy || op.kind == MirOperandKind::Move || op.kind == MirOperandKind::AddrOf) {
        used.insert(op.place.local);
    }
}

void mark_rvalue_reads(const MirRvalue& rv, std::unordered_set<LocalId>& used) {
    if (rvalue_uses_a(rv.kind)) {
        if (rv.kind != MirRvalueKind::VariantCtor || rv.a.type_id != 0) {
            mark_operand_reads(rv.a, used);
        }
    }
    if (rvalue_uses_b(rv.kind)) {
        mark_operand_reads(rv.b, used);
    }
    if (rvalue_uses_c(rv.kind)) {
        mark_operand_reads(rv.c, used);
    }
    if ((rv.kind == MirRvalueKind::RegionAlloc || rv.kind == MirRvalueKind::ScopeIsCancelled) &&
        rv.arena_local != kInvalidMirId) {
        used.insert(rv.arena_local);
    }
    for (const auto& fi : rv.fields) mark_operand_reads(fi.value, used);
}

// Compute locals that are modified multiple times or address-taken (unsafe for naive local copy-prop).
std::unordered_set<LocalId> find_addr_taken(const MirFn& fn) {
    std::unordered_set<LocalId> s;
    auto check_op = [&](const MirOperand& op) {
        if (op.kind == MirOperandKind::AddrOf) s.insert(op.place.local);
    };
    for (const auto& bb : fn.blocks) {
        if (!bb.alive) continue;
        for (const auto& st : bb.stmts) {
            if (st.kind == MirStmtKind::Assign) {
                if (rvalue_uses_a(st.rhs.kind)) check_op(st.rhs.a);
                if (rvalue_uses_b(st.rhs.kind)) check_op(st.rhs.b);
                if (rvalue_uses_c(st.rhs.kind)) check_op(st.rhs.c);
                for (const auto& fi : st.rhs.fields) check_op(fi.value);
            } else if (st.kind == MirStmtKind::CompoundAssign || st.kind == MirStmtKind::Print ||
                       st.kind == MirStmtKind::ChanClose) {
                check_op(st.op);
            } else if (st.kind == MirStmtKind::RegionWrite || st.kind == MirStmtKind::AtomicStore) {
                check_op(st.rhs.a);
                check_op(st.rhs.b);
            } else if (st.kind == MirStmtKind::ScopeSpawn) {
                for (const auto& a : st.spawn_args) check_op(a);
            } else if (st.kind == MirStmtKind::Drop) {
                s.insert(st.local);
            }
        }
        if (bb.term.kind == MirTermKind::Call) {
            for (const auto& a : bb.term.args) check_op(a);
        } else if (bb.term.kind == MirTermKind::Branch) {
            check_op(bb.term.cond);
        } else if (bb.term.kind == MirTermKind::Return && bb.term.has_ret_val) {
            check_op(bb.term.ret_val);
        }
    }
    return s;
}

void rewrite_operand(MirOperand& op,
                     const std::unordered_map<LocalId, MirConst>& const_env,
                     const std::unordered_map<LocalId, LocalId>& copy_env,
                     MirOptStats& stats,
                     bool& changed) {
    if (op.kind != MirOperandKind::Copy && op.kind != MirOperandKind::Move) return;
    if (!op.place.is_bare_local()) return;
    auto cit = const_env.find(op.place.local);
    if (cit != const_env.end()) {
        op = MirOperand::cval(cit->second);
        ++stats.copies_propagated;
        changed = true;
        return;
    }
    auto cp = copy_env.find(op.place.local);
    if (cp != copy_env.end() && cp->second != op.place.local) {
        op.place.local = cp->second;
        ++stats.copies_propagated;
        changed = true;
    }
}

bool fold_rvalue(MirRvalue& rv, const SemanticInfo& sem, MirOptStats& stats) {
    if (rv.kind == MirRvalueKind::Unary) {
        int64_t iv = 0;
        bool bv = false;
        if (rv.un_op == UnOp::Neg && is_int_const(rv.a, iv)) {
            MirConst c;
            c.kind = MirConstKind::Int;
            c.type_id = rv.type_id;
            c.int_val = -iv;
            rv.kind = MirRvalueKind::Use;
            rv.a = MirOperand::cval(c);
            ++stats.const_folds;
            return true;
        }
        if (rv.un_op == UnOp::BitNot && is_int_const(rv.a, iv)) {
            MirConst c;
            c.kind = MirConstKind::Int;
            c.type_id = rv.type_id;
            c.int_val = ~iv;
            rv.kind = MirRvalueKind::Use;
            rv.a = MirOperand::cval(c);
            ++stats.const_folds;
            return true;
        }
        if (rv.un_op == UnOp::Not && is_bool_const(rv.a, bv)) {
            MirConst c;
            c.kind = MirConstKind::Bool;
            c.type_id = sem.bool_type();
            c.bool_val = !bv;
            rv.kind = MirRvalueKind::Use;
            rv.a = MirOperand::cval(c);
            ++stats.const_folds;
            return true;
        }
    }
    if (rv.kind == MirRvalueKind::Binary) {
        int64_t a = 0, b = 0;
        if (is_int_const(rv.a, a) && is_int_const(rv.b, b)) {
            MirConst c;
            bool ok = true;
            switch (rv.bin_op) {
                case BinOp::Add: c.kind = MirConstKind::Int; c.type_id = rv.type_id; c.int_val = a + b; break;
                case BinOp::Sub: c.kind = MirConstKind::Int; c.type_id = rv.type_id; c.int_val = a - b; break;
                case BinOp::Mul: c.kind = MirConstKind::Int; c.type_id = rv.type_id; c.int_val = a * b; break;
                case BinOp::Div:
                    if (b == 0 || (a == INT64_MIN && b == -1)) ok = false;
                    else { c.kind = MirConstKind::Int; c.type_id = rv.type_id; c.int_val = a / b; }
                    break;
                case BinOp::Mod:
                    if (b == 0 || (a == INT64_MIN && b == -1)) ok = false;
                    else { c.kind = MirConstKind::Int; c.type_id = rv.type_id; c.int_val = a % b; }
                    break;
                case BinOp::BitAnd: c.kind = MirConstKind::Int; c.type_id = rv.type_id; c.int_val = a & b; break;
                case BinOp::BitOr:  c.kind = MirConstKind::Int; c.type_id = rv.type_id; c.int_val = a | b; break;
                case BinOp::BitXor: c.kind = MirConstKind::Int; c.type_id = rv.type_id; c.int_val = a ^ b; break;
                case BinOp::Eq: c.kind = MirConstKind::Bool; c.type_id = sem.bool_type(); c.bool_val = (a == b); break;
                case BinOp::Ne: c.kind = MirConstKind::Bool; c.type_id = sem.bool_type(); c.bool_val = (a != b); break;
                case BinOp::Lt: c.kind = MirConstKind::Bool; c.type_id = sem.bool_type(); c.bool_val = (a < b); break;
                case BinOp::Le: c.kind = MirConstKind::Bool; c.type_id = sem.bool_type(); c.bool_val = (a <= b); break;
                case BinOp::Gt: c.kind = MirConstKind::Bool; c.type_id = sem.bool_type(); c.bool_val = (a > b); break;
                case BinOp::Ge: c.kind = MirConstKind::Bool; c.type_id = sem.bool_type(); c.bool_val = (a >= b); break;
                default: ok = false; break;
            }
            if (ok) {
                rv.kind = MirRvalueKind::Use;
                rv.a = MirOperand::cval(c);
                rv.b = MirOperand{};
                ++stats.const_folds;
                return true;
            }
        }
        bool ba = false, bb = false;
        if (is_bool_const(rv.a, ba) && is_bool_const(rv.b, bb)) {
            if (rv.bin_op == BinOp::Eq || rv.bin_op == BinOp::Ne) {
                MirConst c;
                c.kind = MirConstKind::Bool;
                c.type_id = sem.bool_type();
                c.bool_val = (rv.bin_op == BinOp::Eq) ? (ba == bb) : (ba != bb);
                rv.kind = MirRvalueKind::Use;
                rv.a = MirOperand::cval(c);
                rv.b = MirOperand{};
                ++stats.const_folds;
                return true;
            }
        }
    }
    return false;
}

// Applies `fn` to every operand read by a statement, mirroring the read
// positions used by eliminate_dead_temps.
template <typename Stmt, typename Fn>
void for_each_stmt_read(Stmt& st, Fn&& fn) {
    switch (st.kind) {
        case MirStmtKind::Nop:
            return;
        case MirStmtKind::Assign:
            if (rvalue_uses_a(st.rhs.kind) &&
                !(st.rhs.kind == MirRvalueKind::VariantCtor && st.rhs.a.type_id == 0))
                fn(st.rhs.a);
            if (rvalue_uses_b(st.rhs.kind)) fn(st.rhs.b);
            if (rvalue_uses_c(st.rhs.kind)) fn(st.rhs.c);
            for (auto& fi : st.rhs.fields) fn(fi.value);
            return;
        case MirStmtKind::CompoundAssign:
        case MirStmtKind::Print:
        case MirStmtKind::ChanClose:
        case MirStmtKind::FileFlush:
        case MirStmtKind::FileClose:
        case MirStmtKind::StringClear:
        case MirStmtKind::VecClear:
        case MirStmtKind::MapClear:
        case MirStmtKind::TcpClose:
        case MirStmtKind::TcpListenerClose:
        case MirStmtKind::UdpClose:
        case MirStmtKind::TlsClose:
            fn(st.op);
            return;
        case MirStmtKind::RegionWrite:
        case MirStmtKind::AtomicStore:
        case MirStmtKind::StringPush:
        case MirStmtKind::StringPushChar:
        case MirStmtKind::VecPush:
            fn(st.rhs.a);
            fn(st.rhs.b);
            return;
        case MirStmtKind::MapInsert:
            fn(st.rhs.a);
            fn(st.rhs.b);
            fn(st.rhs.c);
            return;
        case MirStmtKind::ScopeSpawn:
            for (auto& a : st.spawn_args) fn(a);
            return;
        default:
            return;
    }
}

// True when every path from the function entry to `target` passes through
// `def`. Both blocks must be reachable.
bool block_dominates(const MirFn& fn, BlockId def, BlockId target) {
    if (def == target) return true;
    if (fn.entry >= fn.blocks.size() || def >= fn.blocks.size() || target >= fn.blocks.size())
        return false;
    auto reachable = [&](BlockId goal, bool stop_at_def) {
        std::vector<bool> vis(fn.blocks.size(), false);
        std::queue<BlockId> q;
        vis[fn.entry] = true;
        q.push(fn.entry);
        while (!q.empty()) {
            BlockId cur = q.front();
            q.pop();
            if (cur == goal) return true;
            if (stop_at_def && cur == def) continue;
            const auto& t = fn.blocks[cur].term;
            auto push = [&](BlockId tgt) {
                if (tgt != kInvalidMirId && tgt < fn.blocks.size() &&
                    fn.blocks[tgt].alive && !vis[tgt]) {
                    vis[tgt] = true;
                    q.push(tgt);
                }
            };
            if (t.kind == MirTermKind::Goto || t.kind == MirTermKind::Call) push(t.target);
            else if (t.kind == MirTermKind::Branch) { push(t.target); push(t.else_target); }
        }
        return false;
    };
    if (!reachable(def, false) || !reachable(target, false)) return false;
    return !reachable(target, true);
}

// Eliminates a one-shot enum alias such as `_2 = move _0(op)` by rewriting
// every read of the destination to the source, when the source is never
// written, neither local has a Drop, and the definition dominates all uses.
// Returns true after rewriting one alias.
bool propagate_enum_move_alias_once(MirFn& fn, const SemanticInfo& sem, MirOptStats& stats) {
    const size_t n = fn.locals.size();
    if (n == 0) return false;
    std::vector<int> write_cnt(n, 0);
    std::vector<int> read_cnt(n, 0);
    std::vector<int> other_cnt(n, 0);
    struct Def { size_t bb; size_t stmt; LocalId dst; LocalId src; };
    std::vector<Def> defs;
    auto note_read = [&](const MirOperand& op) {
        if (op.kind == MirOperandKind::Copy || op.kind == MirOperandKind::Move) {
            if (op.place.local < n) ++read_cnt[op.place.local];
        } else if (op.kind == MirOperandKind::AddrOf) {
            if (op.place.local < n) ++other_cnt[op.place.local];
        }
    };
    auto note_term_reads = [&](const MirTerminator& term) {
        if (term.kind == MirTermKind::Branch) note_read(term.cond);
        else if (term.kind == MirTermKind::Return && term.has_ret_val) note_read(term.ret_val);
        else if (term.kind == MirTermKind::Call) {
            for (const auto& a : term.args) note_read(a);
            if (term.has_call_dest && term.call_dest.local < n) ++write_cnt[term.call_dest.local];
        }
    };
    for (size_t bi = 0; bi < fn.blocks.size(); ++bi) {
        const MirBasicBlock& bb = fn.blocks[bi];
        if (!bb.alive) continue;
        for (size_t si = 0; si < bb.stmts.size(); ++si) {
            const MirStmt& st = bb.stmts[si];
            if (st.kind == MirStmtKind::Nop) continue;
            if (st.kind == MirStmtKind::Assign) {
                if (st.lhs.local < n) {
                    ++write_cnt[st.lhs.local];
                    if (!st.lhs.is_bare_local()) ++other_cnt[st.lhs.local];
                }
                if (st.rhs.arena_local != kInvalidMirId && st.rhs.arena_local < n)
                    ++other_cnt[st.rhs.arena_local];
                if (st.lhs.is_bare_local() && st.rhs.kind == MirRvalueKind::Use &&
                    (st.rhs.a.kind == MirOperandKind::Copy ||
                     st.rhs.a.kind == MirOperandKind::Move) &&
                    st.rhs.a.place.is_bare_local() &&
                    st.lhs.local != st.rhs.a.place.local) {
                    defs.push_back({bi, si, st.lhs.local, st.rhs.a.place.local});
                }
            } else if (st.kind == MirStmtKind::CompoundAssign) {
                if (st.lhs.local < n) {
                    ++write_cnt[st.lhs.local];
                    ++other_cnt[st.lhs.local];
                }
            } else if (st.kind == MirStmtKind::ScopeSpawn) {
                if (st.spawn_dest < n) ++write_cnt[st.spawn_dest];
                if (st.spawn_scope_local < n) ++other_cnt[st.spawn_scope_local];
            } else if (st.kind == MirStmtKind::Drop || st.kind == MirStmtKind::RegionFree ||
                       st.kind == MirStmtKind::ScopeCancel || st.kind == MirStmtKind::ScopeFree ||
                       st.kind == MirStmtKind::ChanFree || st.kind == MirStmtKind::AtomicFree ||
                       st.kind == MirStmtKind::FileFree || st.kind == MirStmtKind::StringFree ||
                       st.kind == MirStmtKind::VecFree || st.kind == MirStmtKind::SliceFree ||
                       st.kind == MirStmtKind::MapFree || st.kind == MirStmtKind::TcpFree ||
                       st.kind == MirStmtKind::TcpListenerFree || st.kind == MirStmtKind::UdpFree ||
                       st.kind == MirStmtKind::TlsFree) {
                if (st.local < n) ++other_cnt[st.local];
            } else if (st.kind == MirStmtKind::RegionWrite) {
                if (st.lhs.local < n) ++other_cnt[st.lhs.local];
            }
            for_each_stmt_read(st, note_read);
        }
        note_term_reads(bb.term);
    }
    auto rewrite_op = [&](MirOperand& op, LocalId from, LocalId to) {
        if ((op.kind == MirOperandKind::Copy || op.kind == MirOperandKind::Move) &&
            op.place.local == from) {
            op.place.local = to;
        }
    };
    for (const Def& d : defs) {
        if (d.dst >= n || d.src >= n) continue;
        const MirLocal& dl = fn.locals[d.dst];
        const MirLocal& sl = fn.locals[d.src];
        if (dl.is_param || dl.is_inout || dl.is_arena || dl.is_conc_scope) continue;
        if (sl.is_inout || sl.is_arena || sl.is_conc_scope) continue;
        if (write_cnt[d.dst] != 1 || other_cnt[d.dst] != 0) continue;
        if (read_cnt[d.dst] == 0) continue;
        if (write_cnt[d.src] != 0 || other_cnt[d.src] != 0) continue;
        if (dl.type_id == 0 || dl.type_id != sl.type_id) continue;
        if (dl.type_id >= sem.types.size()) continue;
        if (sem.types[dl.type_id].kind != TypeKind::Enum) continue;
        if (sem.lookup_drop(dl.type_id) != kInvalidId) continue;
        // Definition must dominate every read, and reads in the same block
        // must come after the definition.
        bool reads_ok = true;
        for (size_t bi = 0; bi < fn.blocks.size() && reads_ok; ++bi) {
            const MirBasicBlock& bb = fn.blocks[bi];
            if (!bb.alive) continue;
            bool has_read = false;
            for (size_t si = 0; si < bb.stmts.size() && !has_read; ++si) {
                if (bb.stmts[si].kind == MirStmtKind::Nop) continue;
                for_each_stmt_read(bb.stmts[si], [&](const MirOperand& op) {
                    if ((op.kind == MirOperandKind::Copy ||
                         op.kind == MirOperandKind::Move) &&
                        op.place.local == d.dst) {
                        has_read = true;
                        if (bi == d.bb && si < d.stmt) reads_ok = false;
                    }
                });
            }
            if (bb.term.kind == MirTermKind::Branch) {
                const MirOperand& op = bb.term.cond;
                if ((op.kind == MirOperandKind::Copy || op.kind == MirOperandKind::Move) &&
                    op.place.local == d.dst) has_read = true;
            } else if (bb.term.kind == MirTermKind::Return && bb.term.has_ret_val) {
                const MirOperand& op = bb.term.ret_val;
                if ((op.kind == MirOperandKind::Copy || op.kind == MirOperandKind::Move) &&
                    op.place.local == d.dst) has_read = true;
            } else if (bb.term.kind == MirTermKind::Call) {
                for (const auto& op : bb.term.args) {
                    if ((op.kind == MirOperandKind::Copy ||
                         op.kind == MirOperandKind::Move) &&
                        op.place.local == d.dst) has_read = true;
                }
            }
            if (has_read && !block_dominates(fn, static_cast<BlockId>(d.bb),
                                              static_cast<BlockId>(bi)))
                reads_ok = false;
        }
        if (!reads_ok) continue;
        for (auto& bb : fn.blocks) {
            if (!bb.alive) continue;
            for (auto& st : bb.stmts) {
                if (st.kind == MirStmtKind::Nop) continue;
                for_each_stmt_read(st, [&](MirOperand& op) {
                    rewrite_op(op, d.dst, d.src);
                });
            }
            auto rw_term = [&](MirOperand& op) { rewrite_op(op, d.dst, d.src); };
            if (bb.term.kind == MirTermKind::Branch) rw_term(bb.term.cond);
            else if (bb.term.kind == MirTermKind::Return && bb.term.has_ret_val)
                rw_term(bb.term.ret_val);
            else if (bb.term.kind == MirTermKind::Call)
                for (auto& a : bb.term.args) rw_term(a);
        }
        fn.blocks[d.bb].stmts[d.stmt].kind = MirStmtKind::Nop;
        ++stats.copies_propagated;
        return true;
    }
    return false;
}

bool optimize_fn_local(MirFn& fn, const SemanticInfo& sem, bool do_copy_prop, MirOptStats& stats) {
    bool changed = false;
    auto addr_taken = find_addr_taken(fn);

    for (auto& bb : fn.blocks) {
        if (!bb.alive) continue;
        std::unordered_map<LocalId, MirConst> const_env;
        std::unordered_map<LocalId, LocalId> copy_env;

        auto invalidate = [&](LocalId lid) {
            const_env.erase(lid);
            copy_env.erase(lid);
            for (auto it = copy_env.begin(); it != copy_env.end(); ) {
                if (it->second == lid) it = copy_env.erase(it);
                else ++it;
            }
        };

        for (auto& st : bb.stmts) {
            if (st.kind == MirStmtKind::Nop) continue;
            if (st.kind == MirStmtKind::Assign) {
                if (do_copy_prop) {
                    if (rvalue_uses_a(st.rhs.kind)) rewrite_operand(st.rhs.a, const_env, copy_env, stats, changed);
                    if (rvalue_uses_b(st.rhs.kind)) rewrite_operand(st.rhs.b, const_env, copy_env, stats, changed);
                    if (rvalue_uses_c(st.rhs.kind)) rewrite_operand(st.rhs.c, const_env, copy_env, stats, changed);
                    for (auto& fi : st.rhs.fields) rewrite_operand(fi.value, const_env, copy_env, stats, changed);
                }
                if (fold_rvalue(st.rhs, sem, stats)) changed = true;

                if (st.lhs.is_bare_local() && !addr_taken.count(st.lhs.local) && !fn.locals[st.lhs.local].is_inout) {
                    LocalId lid = st.lhs.local;
                    invalidate(lid);
                    if (st.rhs.kind == MirRvalueKind::Use) {
                        if (st.rhs.a.kind == MirOperandKind::Const &&
                            (st.rhs.a.constant.kind == MirConstKind::Int ||
                             st.rhs.a.constant.kind == MirConstKind::Bool)) {
                            const_env[lid] = st.rhs.a.constant;
                        } else if (do_copy_prop &&
                                   (st.rhs.a.kind == MirOperandKind::Copy || st.rhs.a.kind == MirOperandKind::Move) &&
                                   st.rhs.a.place.is_bare_local() &&
                                   !addr_taken.count(st.rhs.a.place.local) &&
                                   !fn.locals[st.rhs.a.place.local].is_inout &&
                                   sem.is_copy(fn.locals[st.rhs.a.place.local].type_id)) {
                            copy_env[lid] = st.rhs.a.place.local;
                        }
                    }
                } else {
                    invalidate(st.lhs.local);
                }
            } else if (st.kind == MirStmtKind::CompoundAssign) {
                if (do_copy_prop) rewrite_operand(st.op, const_env, copy_env, stats, changed);
                invalidate(st.lhs.local);
            } else if (st.kind == MirStmtKind::RegionWrite || st.kind == MirStmtKind::AtomicStore) {
                if (do_copy_prop) {
                    rewrite_operand(st.rhs.a, const_env, copy_env, stats, changed);
                    rewrite_operand(st.rhs.b, const_env, copy_env, stats, changed);
                }
            } else if (st.kind == MirStmtKind::ScopeSpawn) {
                if (do_copy_prop) {
                    for (auto& a : st.spawn_args) rewrite_operand(a, const_env, copy_env, stats, changed);
                }
                invalidate(st.spawn_dest);
            } else if (st.kind == MirStmtKind::Print || st.kind == MirStmtKind::ChanClose) {
                if (do_copy_prop) rewrite_operand(st.op, const_env, copy_env, stats, changed);
            } else if (st.kind == MirStmtKind::Drop) {
                invalidate(st.local);
            }
        }

        if (bb.term.kind == MirTermKind::Branch) {
            if (do_copy_prop) rewrite_operand(bb.term.cond, const_env, copy_env, stats, changed);
            bool bv = false;
            if (is_bool_const(bb.term.cond, bv)) {
                bb.term.kind = MirTermKind::Goto;
                bb.term.target = bv ? bb.term.target : bb.term.else_target;
                bb.term.else_target = kInvalidMirId;
                ++stats.branches_folded;
                changed = true;
            }
        } else if (bb.term.kind == MirTermKind::Return && bb.term.has_ret_val) {
            if (do_copy_prop) rewrite_operand(bb.term.ret_val, const_env, copy_env, stats, changed);
        } else if (bb.term.kind == MirTermKind::Call) {
            if (do_copy_prop) {
                for (auto& a : bb.term.args) rewrite_operand(a, const_env, copy_env, stats, changed);
            }
        }
    }
    return changed;
}

bool thread_empty_gotos(MirFn& fn) {
    bool changed = false;
    auto resolve = [&](BlockId start) -> BlockId {
        BlockId cur = start;
        for (int depth = 0; depth < 16; ++depth) {
            if (cur >= fn.blocks.size() || !fn.blocks[cur].alive) break;
            const auto& bb = fn.blocks[cur];
            bool empty = true;
            for (const auto& st : bb.stmts) {
                if (st.kind != MirStmtKind::Nop) { empty = false; break; }
            }
            if (empty && bb.term.kind == MirTermKind::Goto && bb.term.target != cur) {
                cur = bb.term.target;
            } else {
                break;
            }
        }
        return cur;
    };

    for (auto& bb : fn.blocks) {
        if (!bb.alive) continue;
        if (bb.term.kind == MirTermKind::Goto || bb.term.kind == MirTermKind::Call) {
            BlockId nt = resolve(bb.term.target);
            if (nt != bb.term.target) { bb.term.target = nt; changed = true; }
        } else if (bb.term.kind == MirTermKind::Branch) {
            BlockId nt = resolve(bb.term.target);
            BlockId ne = resolve(bb.term.else_target);
            if (nt != bb.term.target) { bb.term.target = nt; changed = true; }
            if (ne != bb.term.else_target) { bb.term.else_target = ne; changed = true; }
            if (bb.term.target == bb.term.else_target) {
                // Only collapse if cond has no side effects (already true for MirOperand)
                bb.term.kind = MirTermKind::Goto;
                bb.term.else_target = kInvalidMirId;
                changed = true;
            }
        }
    }
    return changed;
}

bool prune_unreachable(MirFn& fn, MirOptStats& stats) {
    std::vector<bool> vis(fn.blocks.size(), false);
    if (fn.entry >= fn.blocks.size()) return false;
    std::queue<BlockId> q;
    vis[fn.entry] = true;
    q.push(fn.entry);
    while (!q.empty()) {
        BlockId id = q.front();
        q.pop();
        const auto& t = fn.blocks[id].term;
        auto push = [&](BlockId target) {
            if (target < fn.blocks.size() && !vis[target]) {
                vis[target] = true;
                q.push(target);
            }
        };
        if (t.kind == MirTermKind::Goto || t.kind == MirTermKind::Call) push(t.target);
        else if (t.kind == MirTermKind::Branch) {
            push(t.target);
            push(t.else_target);
        }
    }
    bool changed = false;
    for (size_t i = 0; i < fn.blocks.size(); ++i) {
        if (fn.blocks[i].alive && !vis[i]) {
            fn.blocks[i].alive = false;
            fn.blocks[i].stmts.clear();
            ++stats.blocks_pruned;
            changed = true;
        }
    }
    return changed;
}

bool eliminate_dead_temps(MirFn& fn, MirOptStats& stats) {
    std::unordered_set<LocalId> used;
    for (const auto& bb : fn.blocks) {
        if (!bb.alive) continue;
        for (const auto& st : bb.stmts) {
            if (st.kind == MirStmtKind::Nop) continue;
            if (st.kind == MirStmtKind::Assign) {
                if (!st.lhs.is_bare_local()) used.insert(st.lhs.local);
                mark_rvalue_reads(st.rhs, used);
            } else if (st.kind == MirStmtKind::CompoundAssign) {
                used.insert(st.lhs.local);
                mark_operand_reads(st.op, used);
            } else if (st.kind == MirStmtKind::RegionWrite || st.kind == MirStmtKind::AtomicStore) {
                mark_operand_reads(st.rhs.a, used);
                mark_operand_reads(st.rhs.b, used);
            } else if (st.kind == MirStmtKind::ScopeSpawn) {
                used.insert(st.spawn_scope_local);
                used.insert(st.spawn_dest);
                for (const auto& a : st.spawn_args) mark_operand_reads(a, used);
            } else if (st.kind == MirStmtKind::Drop || st.kind == MirStmtKind::RegionFree ||
                       st.kind == MirStmtKind::ScopeCancel || st.kind == MirStmtKind::ScopeFree ||
                       st.kind == MirStmtKind::ChanFree || st.kind == MirStmtKind::AtomicFree ||
                       st.kind == MirStmtKind::FileFree || st.kind == MirStmtKind::StringFree ||
                       st.kind == MirStmtKind::VecFree || st.kind == MirStmtKind::SliceFree ||
                       st.kind == MirStmtKind::MapFree || st.kind == MirStmtKind::TcpFree ||
                       st.kind == MirStmtKind::TcpListenerFree || st.kind == MirStmtKind::UdpFree ||
                       st.kind == MirStmtKind::TlsFree || st.kind == MirStmtKind::TlsListenerFree) {
                used.insert(st.local);
            } else if (st.kind == MirStmtKind::Print || st.kind == MirStmtKind::ChanClose ||
                       st.kind == MirStmtKind::FileFlush || st.kind == MirStmtKind::FileClose ||
                       st.kind == MirStmtKind::StringClear || st.kind == MirStmtKind::VecClear ||
                       st.kind == MirStmtKind::MapClear || st.kind == MirStmtKind::TcpClose ||
                       st.kind == MirStmtKind::TcpListenerClose || st.kind == MirStmtKind::UdpClose ||
                       st.kind == MirStmtKind::TlsClose || st.kind == MirStmtKind::TlsListenerClose) {
                mark_operand_reads(st.op, used);
            } else if (st.kind == MirStmtKind::StringPush || st.kind == MirStmtKind::StringPushChar ||
                       st.kind == MirStmtKind::VecPush) {
                mark_operand_reads(st.rhs.a, used);
                mark_operand_reads(st.rhs.b, used);
            } else if (st.kind == MirStmtKind::MapInsert) {
                mark_operand_reads(st.rhs.a, used);
                mark_operand_reads(st.rhs.b, used);
                mark_operand_reads(st.rhs.c, used);
            }
        }
        if (bb.term.kind == MirTermKind::Branch) mark_operand_reads(bb.term.cond, used);
        else if (bb.term.kind == MirTermKind::Return && bb.term.has_ret_val) mark_operand_reads(bb.term.ret_val, used);
        else if (bb.term.kind == MirTermKind::Call) {
            for (const auto& a : bb.term.args) mark_operand_reads(a, used);
            if (bb.term.has_call_dest && !bb.term.call_dest.is_bare_local()) {
                used.insert(bb.term.call_dest.local);
            }
        }
    }

    bool changed = false;
    for (auto& bb : fn.blocks) {
        if (!bb.alive) continue;
        for (auto& st : bb.stmts) {
            if (st.kind == MirStmtKind::Assign && st.lhs.is_bare_local() &&
                !fn.locals[st.lhs.local].is_param && !fn.locals[st.lhs.local].is_arena &&
                !fn.locals[st.lhs.local].is_conc_scope &&
                !used.count(st.lhs.local) && is_pure_rvalue(st.rhs)) {
                st.kind = MirStmtKind::Nop;
                ++stats.dead_assigns_removed;
                changed = true;
            }
        }
    }
    return changed;
}

} // namespace

bool verify_mir(const MirProgram& prog, const SemanticInfo& sem, std::string& error) {
    for (const auto& fn : prog.functions) {
        if (fn.blocks.empty() || fn.entry >= fn.blocks.size()) {
            error = "MIR verify failed in '" + fn.name + "': invalid entry block";
            return false;
        }
        for (const auto& bb : fn.blocks) {
            if (!bb.alive) continue;
            if (bb.term.kind == MirTermKind::None) {
                error = "MIR verify failed in '" + fn.name + "' bb" + std::to_string(bb.id) + ": missing terminator";
                return false;
            }
            if (bb.term.kind == MirTermKind::Goto) {
                if (bb.term.target >= fn.blocks.size() || !fn.blocks[bb.term.target].alive) {
                    error = "MIR verify failed in '" + fn.name + "' bb" + std::to_string(bb.id) + ": invalid goto target";
                    return false;
                }
            } else if (bb.term.kind == MirTermKind::Branch) {
                if (bb.term.target >= fn.blocks.size() || !fn.blocks[bb.term.target].alive ||
                    bb.term.else_target >= fn.blocks.size() || !fn.blocks[bb.term.else_target].alive) {
                    error = "MIR verify failed in '" + fn.name + "' bb" + std::to_string(bb.id) + ": invalid branch target";
                    return false;
                }
            } else if (bb.term.kind == MirTermKind::Call) {
                if (bb.term.fn_idx >= sem.functions.size()) {
                    error = "MIR verify failed in '" + fn.name + "' bb" + std::to_string(bb.id) + ": invalid call target fn";
                    return false;
                }
                if (bb.term.target >= fn.blocks.size() || !fn.blocks[bb.term.target].alive) {
                    error = "MIR verify failed in '" + fn.name + "' bb" + std::to_string(bb.id) + ": invalid call continuation block";
                    return false;
                }
            }
            for (const auto& st : bb.stmts) {
                if (st.kind == MirStmtKind::Assign || st.kind == MirStmtKind::CompoundAssign) {
                    if (st.lhs.local >= fn.locals.size()) {
                        error = "MIR verify failed in '" + fn.name + "': local out of range";
                        return false;
                    }
                }
                if (st.kind == MirStmtKind::Drop || st.kind == MirStmtKind::RegionFree ||
                    st.kind == MirStmtKind::ScopeCancel || st.kind == MirStmtKind::ScopeFree ||
                    st.kind == MirStmtKind::ChanFree || st.kind == MirStmtKind::AtomicFree ||
                    st.kind == MirStmtKind::FileFree || st.kind == MirStmtKind::StringFree ||
                    st.kind == MirStmtKind::VecFree || st.kind == MirStmtKind::SliceFree ||
                    st.kind == MirStmtKind::MapFree || st.kind == MirStmtKind::TcpFree ||
                    st.kind == MirStmtKind::TcpListenerFree || st.kind == MirStmtKind::UdpFree ||
                    st.kind == MirStmtKind::TlsFree || st.kind == MirStmtKind::TlsListenerFree) {
                    if (st.local >= fn.locals.size()) {
                        error = "MIR verify failed in '" + fn.name + "': drop/free local out of range";
                        return false;
                    }
                }
                if (st.kind == MirStmtKind::ScopeSpawn) {
                    if (st.spawn_fn_idx >= sem.functions.size()) {
                        error = "MIR verify failed in '" + fn.name + "': invalid spawn target fn";
                        return false;
                    }
                    if (st.spawn_scope_local >= fn.locals.size() || st.spawn_dest >= fn.locals.size()) {
                        error = "MIR verify failed in '" + fn.name + "': spawn local out of range";
                        return false;
                    }
                }
            }
        }
    }
    return true;
}

MirOptStats optimize_mir(MirProgram& prog, const SemanticInfo& sem, OptProfile profile) {
    MirOptStats stats;
    count_mir_size(prog, stats.blocks_before, stats.stmts_before);

    if (profile == OptProfile::Debug) {
        stats.blocks_after = stats.blocks_before;
        stats.stmts_after = stats.stmts_before;
        return stats;
    }

    int max_iters = (profile == OptProfile::Release) ? 8 : 1;
    bool do_copy_prop = (profile == OptProfile::Release);

    for (auto& fn : prog.functions) {
        for (int iter = 0; iter < max_iters; ++iter) {
            bool c = false;
            c |= optimize_fn_local(fn, sem, do_copy_prop, stats);
            if (do_copy_prop) {
                while (propagate_enum_move_alias_once(fn, sem, stats)) c = true;
            }
            c |= thread_empty_gotos(fn);
            c |= prune_unreachable(fn, stats);
            if (do_copy_prop) c |= eliminate_dead_temps(fn, stats);
            if (!c) break;
        }
        // Final compaction of Nop statements
        for (auto& bb : fn.blocks) {
            if (!bb.alive) continue;
            std::vector<MirStmt> compacted;
            compacted.reserve(bb.stmts.size());
            for (auto& st : bb.stmts) {
                if (st.kind != MirStmtKind::Nop) compacted.push_back(std::move(st));
            }
            bb.stmts = std::move(compacted);
        }
    }

    count_mir_size(prog, stats.blocks_after, stats.stmts_after);
    return stats;
}

} // namespace rime
