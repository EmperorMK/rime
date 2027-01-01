#include "compiler/mir/lower.hpp"

#include <unordered_map>
#include <unordered_set>

namespace rime {
namespace {

std::string strip_underscores(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (char c : sv) {
        if (c != '_') out.push_back(c);
    }
    return out;
}

// Decodes a char literal's source text (including quotes and escapes) to its code point.
int64_t decode_char_literal(const std::string& text) {
    if (text.size() < 3) return 0;
    char ch = text[1];
    if (ch == '\\' && text.size() >= 4) {
        switch (text[2]) {
            case 'n': return '\n';
            case 'r': return '\r';
            case 't': return '\t';
            case '0': return 0;
            case '\\': return '\\';
            case '\'': return '\'';
            case '"': return '"';
            default: return static_cast<unsigned char>(text[2]);
        }
    }
    return static_cast<unsigned char>(ch);
}

class FnLowerer {
public:
    FnLowerer(const SourceFile& src, const AstArena& ast, const SemanticInfo& sem, uint32_t fn_idx,
               bool direct_awaits)
        : src_(src), ast_(ast), sem_(sem), fn_idx_(fn_idx), direct_awaits_(direct_awaits) {}

    MirFn run() {
        const auto& sig = sem_.functions[fn_idx_];
        fn_.fn_idx = fn_idx_;
        fn_.name = sig.name;
        fn_.c_name = sig.c_name;
        fn_.is_extern = sig.is_extern;
        fn_.ret_type = sig.ret_type;

        var_stacks_.emplace_back();
        for (size_t i = 0; i < sig.param_names.size(); ++i) {
            bool is_inout = (sig.param_modes[i] == ParamMode::Inout);
            LocalId lid = fn_.add_local(sig.param_names[i], sig.param_types[i],
                                        /*is_param=*/true, is_inout, false, false);
            fn_.param_locals.push_back(lid);
            var_stacks_.back()[sig.param_names[i]] = lid;
        }

        cur_bb_ = fn_.add_block();
        fn_.entry = cur_bb_;

        const auto& n = ast_.nodes[sig.decl_node];
        if (n.b != kInvalidId) {
            lower_block_stmts(n.b, n.b, /*emit_drops=*/true);
        }

        if (!is_terminated(cur_bb_)) {
            emit_cleanups(0, 0);
            if (sig.ret_type == sem_.unit_type()) {
                MirTerminator term;
                term.kind = MirTermKind::Return;
                term.has_ret_val = false;
                fn_.blocks[cur_bb_].term = term;
            } else {
                MirTerminator term;
                term.kind = MirTermKind::Unreachable;
                fn_.blocks[cur_bb_].term = term;
            }
        }
        pop_block_cleanups(0);

        var_stacks_.pop_back();
        return std::move(fn_);
    }

private:
    const SourceFile& src_;
    const AstArena& ast_;
    const SemanticInfo& sem_;
    uint32_t fn_idx_;
    bool direct_awaits_ = false;
    MirFn fn_;
    BlockId cur_bb_ = 0;
    Span cur_span_; // span of the statement currently being lowered

    std::vector<std::unordered_map<std::string, LocalId>> var_stacks_;
    std::unordered_map<NodeId, LocalId> region_arenas_;
    std::unordered_map<NodeId, LocalId> conc_scope_locals_;
    enum class CleanupKind : uint8_t { Arena, ConcScope, Channel, Atomic, File, Tcp, TcpListener, Udp, Tls, TlsListener, String, Vec, Slice, Map };
    struct CleanupEntry {
        CleanupKind kind = CleanupKind::Arena;
        LocalId local = kInvalidMirId;
        int loop_depth = 0;
        int block_depth = 0;
    };
    std::vector<CleanupEntry> active_cleanups_;
    std::unordered_map<LocalId, LocalId> handle_origin_; // var local -> owning ChanNew/AtomicNew temp
    int block_depth_ = 0;
    struct LoopCtx {
        BlockId break_bb = 0;
        BlockId cont_bb = 0;
        int depth = 0;
    };
    std::vector<LoopCtx> loop_stack_;

    const BodyMeta& meta() const { return sem_.functions[fn_idx_].meta; }
    uint32_t fn_module_idx() const {
        return ast_.nodes[sem_.functions[fn_idx_].decl_node].module_idx;
    }

    TypeId node_type(NodeId id) const {
        auto it = meta().node_types.find(id);
        return (it != meta().node_types.end()) ? it->second : 0;
    }

    bool is_terminated(BlockId bb) const {
        return fn_.blocks[bb].term.kind != MirTermKind::None;
    }

    void emit_stmt(MirStmt st) {
        if (is_terminated(cur_bb_)) return;
        st.span = cur_span_;
        fn_.blocks[cur_bb_].stmts.push_back(std::move(st));
    }

    void set_goto(BlockId bb, BlockId target) {
        if (fn_.blocks[bb].term.kind != MirTermKind::None) return;
        MirTerminator t;
        t.kind = MirTermKind::Goto;
        t.target = target;
        fn_.blocks[bb].term = t;
    }

    void set_branch(BlockId bb, MirOperand cond, BlockId then_bb, BlockId else_bb) {
        if (fn_.blocks[bb].term.kind != MirTermKind::None) return;
        MirTerminator t;
        t.kind = MirTermKind::Branch;
        t.cond = std::move(cond);
        t.target = then_bb;
        t.else_target = else_bb;
        fn_.blocks[bb].term = t;
    }

    LocalId new_temp(TypeId t) {
        if (t == 0) t = sem_.unit_type();
        return fn_.add_local("", t, false, false, false, true);
    }

    LocalId lookup_local(const std::string& name) const {
        for (auto it = var_stacks_.rbegin(); it != var_stacks_.rend(); ++it) {
            auto f = it->find(name);
            if (f != it->end()) return f->second;
        }
        return kInvalidMirId;
    }

    MirPlace place_for_local(LocalId lid) const {
        MirPlace p;
        p.local = lid;
        if (lid < fn_.locals.size() && fn_.locals[lid].is_inout) {
            p.proj.push_back({MirProjection::Kind::Deref, "", fn_.locals[lid].type_id});
        }
        return p;
    }

    MirOperand read_place(MirPlace p, TypeId t) const {
        return sem_.is_copy(t) ? MirOperand::copy(std::move(p), t)
                               : MirOperand::move_op(std::move(p), t);
    }

    MirOperand addr_of_expr(NodeId id) {
        MirPlace p = lower_place(id);
        TypeId t = node_type(id);
        return MirOperand::addr(std::move(p), t);
    }

    MirOperand assign_to_temp(MirRvalue rv, TypeId t) {
        LocalId tmp = new_temp(t);
        MirStmt st;
        st.kind = MirStmtKind::Assign;
        st.lhs = {tmp, {}};
        st.rhs = std::move(rv);
        emit_stmt(std::move(st));
        return read_place({tmp, {}}, t);
    }

    void emit_drops(const std::vector<std::string>& names) {
        for (const auto& name : names) {
            LocalId lid = lookup_local(name);
            if (lid == kInvalidMirId) continue;
            TypeId t = fn_.locals[lid].type_id;
            uint32_t drop_fi = sem_.lookup_drop(t);
            if (drop_fi == kInvalidId || drop_fi >= sem_.functions.size()) continue;
            MirStmt st;
            st.kind = MirStmtKind::Drop;
            st.local = lid;
            st.drop_fn_idx = drop_fi;
            emit_stmt(std::move(st));
        }
    }

    // Managed handles stored in a container transfer ownership to it: cancel the
    // scope-exit cleanup that would otherwise free the same handle again.
    void transfer_handle_to_container(const MirOperand& val, TypeId t) {
        if (!sem_.has_elem_destructor(t) || t >= sem_.types.size()) return;
        if (val.kind != MirOperandKind::Copy && val.kind != MirOperandKind::Move) return;
        if (!val.place.is_bare_local()) return;
        CleanupKind want;
        switch (sem_.types[t].kind) {
            case TypeKind::String: want = CleanupKind::String; break;
            case TypeKind::File: want = CleanupKind::File; break;
            case TypeKind::TcpStream: want = CleanupKind::Tcp; break;
            case TypeKind::TcpListener: want = CleanupKind::TcpListener; break;
            case TypeKind::UdpSocket: want = CleanupKind::Udp; break;
            case TypeKind::TlsStream: want = CleanupKind::Tls; break;
            case TypeKind::TlsListener: want = CleanupKind::TlsListener; break;
            case TypeKind::Vec: want = CleanupKind::Vec; break;
            case TypeKind::Map: want = CleanupKind::Map; break;
            case TypeKind::Channel: want = CleanupKind::Channel; break;
            case TypeKind::AtomicI64: want = CleanupKind::Atomic; break;
            default: return; // user Drop types are tracked by the ownership pass
        }
        LocalId lid = val.place.local;
        auto oit = handle_origin_.find(lid);
        LocalId origin = (oit != handle_origin_.end()) ? oit->second : lid;
        for (auto it = active_cleanups_.begin(); it != active_cleanups_.end(); ++it) {
            if (it->local == origin && it->kind == want) {
                active_cleanups_.erase(it);
                return;
            }
        }
    }

    void emit_drops_after(NodeId key) {
        auto it = meta().drops_after_block.find(key);
        if (it != meta().drops_after_block.end()) emit_drops(it->second);
    }

    void emit_cleanup_entry(const CleanupEntry& e) {
        MirStmt st;
        st.local = e.local;
        switch (e.kind) {
            case CleanupKind::Arena: st.kind = MirStmtKind::RegionFree; break;
            case CleanupKind::ConcScope: st.kind = MirStmtKind::ScopeFree; break;
            case CleanupKind::Channel: st.kind = MirStmtKind::ChanFree; break;
            case CleanupKind::Atomic: st.kind = MirStmtKind::AtomicFree; break;
            case CleanupKind::File: st.kind = MirStmtKind::FileFree; break;
            case CleanupKind::Tcp: st.kind = MirStmtKind::TcpFree; break;
            case CleanupKind::TcpListener: st.kind = MirStmtKind::TcpListenerFree; break;
            case CleanupKind::Udp: st.kind = MirStmtKind::UdpFree; break;
            case CleanupKind::TlsListener: st.kind = MirStmtKind::TlsListenerFree; break;
            case CleanupKind::Tls: st.kind = MirStmtKind::TlsFree; break;
            case CleanupKind::String: st.kind = MirStmtKind::StringFree; break;
            case CleanupKind::Vec: st.kind = MirStmtKind::VecFree; break;
            case CleanupKind::Slice: st.kind = MirStmtKind::SliceFree; break;
            case CleanupKind::Map: st.kind = MirStmtKind::MapFree; break;
        }
        emit_stmt(std::move(st));
    }

    // Emit cleanups >= min_loop_depth and >= min_block_depth.
    // Always join/free ConcScopes BEFORE Arenas/Channels/Atomics so tasks never see freed handles.
    void emit_cleanups(int min_loop_depth, int min_block_depth, LocalId skip_local = kInvalidMirId) {
        for (auto it = active_cleanups_.rbegin(); it != active_cleanups_.rend(); ++it) {
            if (it->loop_depth >= min_loop_depth && it->block_depth >= min_block_depth &&
                it->kind == CleanupKind::ConcScope && it->local != skip_local) {
                emit_cleanup_entry(*it);
            }
        }
        for (auto it = active_cleanups_.rbegin(); it != active_cleanups_.rend(); ++it) {
            if (it->loop_depth >= min_loop_depth && it->block_depth >= min_block_depth &&
                it->kind != CleanupKind::ConcScope && it->local != skip_local) {
                emit_cleanup_entry(*it);
            }
        }
    }

    void pop_block_cleanups(int min_block_depth) {
        while (!active_cleanups_.empty() && active_cleanups_.back().block_depth >= min_block_depth) {
            active_cleanups_.pop_back();
        }
    }

    void emit_arena_frees(int min_depth) {
        emit_cleanups(min_depth, 0);
    }

    MirPlace lower_place(NodeId id) {
        const auto& n = ast_.nodes[id];
        if (n.kind == NodeKind::Ident) {
            std::string name(src_.slice(n.name));
            LocalId lid = lookup_local(name);
            if (lid != kInvalidMirId) return place_for_local(lid);
        }
        if (n.kind == NodeKind::FieldAccess && !meta().variant_refs.count(id)) {
            MirPlace base = lower_place(n.a);
            base.proj.push_back({MirProjection::Kind::Field, std::string(src_.slice(n.name)), node_type(id), node_type(n.a)});
            return base;
        }
        // Fallback: materialize rvalue into a temp
        MirOperand op = lower_expr(id);
        LocalId tmp = new_temp(node_type(id));
        MirStmt st;
        st.kind = MirStmtKind::Assign;
        st.lhs = {tmp, {}};
        st.rhs.kind = MirRvalueKind::Use;
        st.rhs.a = std::move(op);
        st.rhs.type_id = node_type(id);
        emit_stmt(std::move(st));
        return {tmp, {}};
    }

    void lower_block_stmts(NodeId block_id, NodeId drop_key, bool emit_drops_flag) {
        if (block_id == kInvalidId) return;
        const auto& b = ast_.nodes[block_id];
        for (uint32_t i = 0; i < b.list_len; ++i) {
            if (is_terminated(cur_bb_)) break;
            lower_stmt(ast_.node_ids[b.list_start + i]);
        }
        if (emit_drops_flag && !is_terminated(cur_bb_)) {
            emit_drops_after(drop_key);
        }
    }

    void lower_stmt(NodeId id) {
        if (id == kInvalidId || is_terminated(cur_bb_)) return;
        const auto& n = ast_.nodes[id];
        Span saved_span = cur_span_;
        cur_span_ = n.span;
        switch (n.kind) {
            case NodeKind::Block:
                ++block_depth_;
                var_stacks_.emplace_back();
                lower_block_stmts(id, id, true);
                if (!is_terminated(cur_bb_)) emit_cleanups(0, block_depth_);
                pop_block_cleanups(block_depth_);
                var_stacks_.pop_back();
                --block_depth_;
                break;

            case NodeKind::LetStmt:
            case NodeKind::VarStmt: {
                TypeId t = node_type(id);
                MirOperand val = lower_expr(n.a);
                std::string vname(src_.slice(n.name));
                LocalId lid = fn_.add_local(vname, t, false, false, false, false);
                var_stacks_.back()[vname] = lid;
                if ((val.kind == MirOperandKind::Copy || val.kind == MirOperandKind::Move) &&
                    val.place.is_bare_local()) {
                    auto oit = handle_origin_.find(val.place.local);
                    if (oit != handle_origin_.end()) handle_origin_[lid] = oit->second;
                }
                MirStmt st;
                st.kind = MirStmtKind::Assign;
                st.lhs = {lid, {}};
                st.rhs.kind = MirRvalueKind::Use;
                st.rhs.a = std::move(val);
                st.rhs.type_id = t;
                emit_stmt(std::move(st));
                break;
            }

            case NodeKind::ReturnStmt: {
                auto rit = meta().drops_before_return.find(id);
                if (n.a == kInvalidId) {
                    emit_cleanups(0, 0);
                    if (rit != meta().drops_before_return.end()) emit_drops(rit->second);
                    MirTerminator term;
                    term.kind = MirTermKind::Return;
                    term.has_ret_val = false;
                    fn_.blocks[cur_bb_].term = term;
                } else {
                    TypeId rt = node_type(n.a);
                    MirOperand val = lower_expr(n.a);
                    LocalId skip_handle = kInvalidMirId;
                    if ((val.kind == MirOperandKind::Copy || val.kind == MirOperandKind::Move) &&
                        val.place.is_bare_local()) {
                        auto oit = handle_origin_.find(val.place.local);
                        if (oit != handle_origin_.end()) skip_handle = oit->second;
                    }
                    bool need_tmp = (rit != meta().drops_before_return.end() && !rit->second.empty()) ||
                                    !active_cleanups_.empty();
                    if (need_tmp && rt != sem_.unit_type()) {
                        MirRvalue rv;
                        rv.kind = MirRvalueKind::Use;
                        rv.a = std::move(val);
                        rv.type_id = rt;
                        val = assign_to_temp(std::move(rv), rt);
                    }
                    // Join scopes before running drops and freeing arenas/channels/atomics.
                    for (auto it = active_cleanups_.rbegin(); it != active_cleanups_.rend(); ++it) {
                        if (it->kind == CleanupKind::ConcScope) emit_cleanup_entry(*it);
                    }
                    if (rit != meta().drops_before_return.end()) emit_drops(rit->second);
                    for (auto it = active_cleanups_.rbegin(); it != active_cleanups_.rend(); ++it) {
                        if (it->kind != CleanupKind::ConcScope && it->local != skip_handle) {
                            emit_cleanup_entry(*it);
                        }
                    }
                    MirTerminator term;
                    term.kind = MirTermKind::Return;
                    term.has_ret_val = (rt != sem_.unit_type());
                    term.ret_val = std::move(val);
                    fn_.blocks[cur_bb_].term = term;
                }
                break;
            }

            case NodeKind::IfStmt: {
                MirOperand cond = lower_expr(n.a);
                BlockId then_bb = fn_.add_block();
                BlockId merge_bb = fn_.add_block();
                BlockId else_bb = (n.c != kInvalidId) ? fn_.add_block() : merge_bb;
                set_branch(cur_bb_, std::move(cond), then_bb, else_bb);

                cur_bb_ = then_bb;
                ++block_depth_;
                var_stacks_.emplace_back();
                lower_block_stmts(n.b, n.b, true);
                if (!is_terminated(cur_bb_)) emit_cleanups(0, block_depth_);
                pop_block_cleanups(block_depth_);
                var_stacks_.pop_back();
                --block_depth_;
                if (!is_terminated(cur_bb_)) set_goto(cur_bb_, merge_bb);

                if (n.c != kInvalidId) {
                    cur_bb_ = else_bb;
                    if (ast_.nodes[n.c].kind == NodeKind::IfStmt) {
                        lower_stmt(n.c);
                    } else {
                        ++block_depth_;
                        var_stacks_.emplace_back();
                        lower_block_stmts(n.c, n.c, true);
                        if (!is_terminated(cur_bb_)) emit_cleanups(0, block_depth_);
                        pop_block_cleanups(block_depth_);
                        var_stacks_.pop_back();
                        --block_depth_;
                    }
                    if (!is_terminated(cur_bb_)) set_goto(cur_bb_, merge_bb);
                }
                cur_bb_ = merge_bb;
                break;
            }

            case NodeKind::WhileStmt: {
                BlockId cond_bb = fn_.add_block();
                BlockId body_bb = fn_.add_block();
                BlockId exit_bb = fn_.add_block();
                set_goto(cur_bb_, cond_bb);

                cur_bb_ = cond_bb;
                MirOperand cond = lower_expr(n.a);
                set_branch(cur_bb_, std::move(cond), body_bb, exit_bb);

                int ldepth = static_cast<int>(loop_stack_.size()) + 1;
                loop_stack_.push_back({exit_bb, cond_bb, ldepth});
                cur_bb_ = body_bb;
                ++block_depth_;
                var_stacks_.emplace_back();
                lower_block_stmts(n.b, n.b, true);
                if (!is_terminated(cur_bb_)) emit_cleanups(0, block_depth_);
                pop_block_cleanups(block_depth_);
                var_stacks_.pop_back();
                --block_depth_;
                if (!is_terminated(cur_bb_)) set_goto(cur_bb_, cond_bb);
                loop_stack_.pop_back();

                cur_bb_ = exit_bb;
                break;
            }

            case NodeKind::LoopStmt: {
                BlockId body_bb = fn_.add_block();
                BlockId exit_bb = fn_.add_block();
                set_goto(cur_bb_, body_bb);

                int ldepth = static_cast<int>(loop_stack_.size()) + 1;
                loop_stack_.push_back({exit_bb, body_bb, ldepth});
                cur_bb_ = body_bb;
                ++block_depth_;
                var_stacks_.emplace_back();
                lower_block_stmts(n.b, n.b, true);
                if (!is_terminated(cur_bb_)) emit_cleanups(0, block_depth_);
                pop_block_cleanups(block_depth_);
                var_stacks_.pop_back();
                --block_depth_;
                if (!is_terminated(cur_bb_)) set_goto(cur_bb_, body_bb);
                loop_stack_.pop_back();

                cur_bb_ = exit_bb;
                break;
            }

            case NodeKind::BreakStmt: {
                auto jit = meta().drops_before_jump.find(id);
                if (jit != meta().drops_before_jump.end()) emit_drops(jit->second);
                if (!loop_stack_.empty()) {
                    emit_arena_frees(loop_stack_.back().depth);
                    set_goto(cur_bb_, loop_stack_.back().break_bb);
                }
                break;
            }

            case NodeKind::ContinueStmt: {
                auto jit = meta().drops_before_jump.find(id);
                if (jit != meta().drops_before_jump.end()) emit_drops(jit->second);
                if (!loop_stack_.empty()) {
                    emit_arena_frees(loop_stack_.back().depth);
                    set_goto(cur_bb_, loop_stack_.back().cont_bb);
                }
                break;
            }

            case NodeKind::ExprStmt:
                (void)lower_expr(n.a);
                break;

            case NodeKind::RegionExpr:
            case NodeKind::ScopeExpr:
            case NodeKind::UnsafeExpr:
                (void)lower_expr(id);
                break;

            default:
                break;
        }
        cur_span_ = saved_span;
    }

    MirOperand make_unit_const() const {
        MirConst c;
        c.kind = MirConstKind::Unit;
        c.type_id = sem_.unit_type();
        return MirOperand::cval(std::move(c));
    }

    MirOperand make_int_const(TypeId t, int64_t value) const {
        MirConst c;
        c.kind = MirConstKind::Int;
        c.type_id = t;
        c.int_val = value;
        return MirOperand::cval(std::move(c));
    }

    void emit_assign_local(LocalId dst, MirOperand value, TypeId t) {
        MirStmt st;
        st.kind = MirStmtKind::Assign;
        st.lhs = {dst, {}};
        st.rhs.kind = MirRvalueKind::Use;
        st.rhs.a = std::move(value);
        st.rhs.type_id = t;
        emit_stmt(std::move(st));
    }

    MirOperand lower_array_index_read(NodeId base_node, NodeId idx_node, TypeId elem_t) {
        const TypeId arr_t = node_type(base_node);
        if (!sem_.is_array(arr_t)) return make_unit_const();
        MirPlace base = lower_place(base_node);
        LocalId idx_tmp = new_temp(sem_.i64_type());
        emit_assign_local(idx_tmp, lower_expr(idx_node), sem_.i64_type());
        LocalId res = new_temp(elem_t);
        const BlockId join = fn_.add_block();
        const BlockId oob = fn_.add_block();
        const uint32_t len = sem_.types[arr_t].array_len;
        for (uint32_t k = 0; k < len; ++k) {
            const BlockId take = fn_.add_block();
            const BlockId next = (k + 1 == len) ? oob : fn_.add_block();
            MirRvalue cmp;
            cmp.kind = MirRvalueKind::Binary;
            cmp.bin_op = BinOp::Eq;
            cmp.type_id = sem_.bool_type();
            cmp.a = read_place({idx_tmp, {}}, sem_.i64_type());
            cmp.b = make_int_const(sem_.i64_type(), static_cast<int64_t>(k));
            LocalId cond = new_temp(sem_.bool_type());
            MirStmt cst;
            cst.kind = MirStmtKind::Assign;
            cst.lhs = {cond, {}};
            cst.rhs = std::move(cmp);
            emit_stmt(std::move(cst));
            set_branch(cur_bb_, read_place({cond, {}}, sem_.bool_type()), take, next);

            cur_bb_ = take;
            MirPlace p = base;
            p.proj.push_back({MirProjection::Kind::Field, std::to_string(k), elem_t, arr_t});
            emit_assign_local(res, read_place(std::move(p), elem_t), elem_t);
            set_goto(cur_bb_, join);
            cur_bb_ = next;
        }
        MirTerminator term;
        term.kind = MirTermKind::Unreachable;
        fn_.blocks[cur_bb_].term = term;
        cur_bb_ = join;
        return read_place({res, {}}, elem_t);
    }

    void lower_array_index_store(NodeId base_node, NodeId idx_node, MirOperand value,
                                  TypeId elem_t) {
        const TypeId arr_t = node_type(base_node);
        if (!sem_.is_array(arr_t)) return;
        MirPlace base = lower_place(base_node);
        LocalId val_tmp = new_temp(elem_t);
        emit_assign_local(val_tmp, std::move(value), elem_t);
        LocalId idx_tmp = new_temp(sem_.i64_type());
        emit_assign_local(idx_tmp, lower_expr(idx_node), sem_.i64_type());
        const BlockId join = fn_.add_block();
        const BlockId oob = fn_.add_block();
        const uint32_t len = sem_.types[arr_t].array_len;
        for (uint32_t k = 0; k < len; ++k) {
            const BlockId take = fn_.add_block();
            const BlockId next = (k + 1 == len) ? oob : fn_.add_block();
            MirRvalue cmp;
            cmp.kind = MirRvalueKind::Binary;
            cmp.bin_op = BinOp::Eq;
            cmp.type_id = sem_.bool_type();
            cmp.a = read_place({idx_tmp, {}}, sem_.i64_type());
            cmp.b = make_int_const(sem_.i64_type(), static_cast<int64_t>(k));
            LocalId cond = new_temp(sem_.bool_type());
            MirStmt cst;
            cst.kind = MirStmtKind::Assign;
            cst.lhs = {cond, {}};
            cst.rhs = std::move(cmp);
            emit_stmt(std::move(cst));
            set_branch(cur_bb_, read_place({cond, {}}, sem_.bool_type()), take, next);

            cur_bb_ = take;
            MirPlace p = base;
            p.proj.push_back({MirProjection::Kind::Field, std::to_string(k), elem_t, arr_t});
            MirStmt st;
            st.kind = MirStmtKind::Assign;
            st.lhs = std::move(p);
            st.rhs.kind = MirRvalueKind::Use;
            st.rhs.a = read_place({val_tmp, {}}, elem_t);
            st.rhs.type_id = elem_t;
            emit_stmt(std::move(st));
            set_goto(cur_bb_, join);
            cur_bb_ = next;
        }
        MirTerminator term;
        term.kind = MirTermKind::Unreachable;
        fn_.blocks[cur_bb_].term = term;
        cur_bb_ = join;
    }

    MirOperand lower_const_value(NodeId id, TypeId t) {
        if (id == kInvalidId) return make_unit_const();
        const auto& n = ast_.nodes[id];
        switch (n.kind) {
            case NodeKind::IntLit: {
                MirConst c;
                c.kind = MirConstKind::Int;
                c.type_id = t;
                c.text = strip_underscores(src_.slice(n.span));
                try { c.int_val = std::stoll(c.text, nullptr, 0); } catch (...) { c.int_val = 0; }
                return MirOperand::cval(std::move(c));
            }
            case NodeKind::FloatLit: {
                MirConst c;
                c.kind = MirConstKind::Float;
                c.type_id = t;
                c.text = strip_underscores(src_.slice(n.span));
                try { c.float_val = std::stod(c.text); } catch (...) { c.float_val = 0.0; }
                return MirOperand::cval(std::move(c));
            }
            case NodeKind::StringLit: {
                MirConst c;
                const bool as_cstr = (t == sem_.cstr_type());
                c.kind = as_cstr ? MirConstKind::CStr : MirConstKind::Str;
                c.type_id = as_cstr ? sem_.cstr_type() : sem_.str_type();
                c.text = std::string(src_.slice(n.span));
                return MirOperand::cval(std::move(c));
            }
            case NodeKind::CharLit: {
                MirConst c;
                c.kind = MirConstKind::Char;
                c.type_id = sem_.char_type();
                c.text = std::string(src_.slice(n.span));
                c.int_val = decode_char_literal(c.text);
                return MirOperand::cval(std::move(c));
            }
            case NodeKind::BoolLit: {
                MirConst c;
                c.kind = MirConstKind::Bool;
                c.type_id = sem_.bool_type();
                c.bool_val = n.bool_val;
                return MirOperand::cval(std::move(c));
            }
            case NodeKind::UnitLit:
                return make_unit_const();
            case NodeKind::ArrayLit: {
                if (!sem_.is_array(t)) return make_unit_const();
                TypeId elem_t = sem_.types[t].elem_type;
                MirRvalue rv;
                rv.kind = MirRvalueKind::StructLit;
                rv.type_id = t;
                for (uint32_t i = 0; i < n.list_len && i < sem_.types[t].array_len; ++i) {
                    rv.fields.push_back({std::to_string(i), lower_const_value(ast_.node_ids[n.list_start + i], elem_t)});
                }
                return assign_to_temp(std::move(rv), t);
            }
            default:
                return lower_expr(id);
        }
    }

    LocalId lower_array_to_vec(NodeId base_node, TypeId elem_t) {
        const TypeId arr_t = node_type(base_node);
        if (!sem_.is_array(arr_t)) return kInvalidMirId;
        TypeId vec_t = 0;
        for (TypeId i = 0; i < sem_.types.size(); ++i) {
            if (sem_.types[i].kind == TypeKind::Vec && sem_.types[i].elem_type == elem_t) {
                vec_t = i;
                break;
            }
        }
        if (vec_t == 0) return kInvalidMirId;
        MirPlace base = lower_place(base_node);
        const uint32_t len = sem_.types[arr_t].array_len;
        LocalId vtmp = new_temp(vec_t);
        MirRvalue nv;
        nv.kind = MirRvalueKind::VecNew;
        nv.elem_type = elem_t;
        nv.a = make_int_const(sem_.i64_type(), static_cast<int64_t>(len));
        nv.type_id = vec_t;
        MirStmt nst;
        nst.kind = MirStmtKind::Assign;
        nst.lhs = {vtmp, {}};
        nst.rhs = std::move(nv);
        emit_stmt(std::move(nst));
        int ldepth = loop_stack_.empty() ? 0 : loop_stack_.back().depth;
        active_cleanups_.push_back({CleanupKind::Vec, vtmp, ldepth, block_depth_});
        handle_origin_[vtmp] = vtmp;
        for (uint32_t k = 0; k < len; ++k) {
            MirPlace p = base;
            p.proj.push_back({MirProjection::Kind::Field, std::to_string(k), elem_t, arr_t});
            MirStmt push;
            push.kind = MirStmtKind::VecPush;
            push.rhs.elem_type = elem_t;
            push.rhs.a = read_place({vtmp, {}}, vec_t);
            push.rhs.b = read_place(std::move(p), elem_t);
            emit_stmt(std::move(push));
        }
        return vtmp;
    }

    MirOperand lower_expr(NodeId id) {
        if (id == kInvalidId || is_terminated(cur_bb_)) return make_unit_const();
        const auto& n = ast_.nodes[id];
        TypeId t = node_type(id);
        switch (n.kind) {
            case NodeKind::IntLit: {
                MirConst c;
                c.kind = MirConstKind::Int;
                c.type_id = t;
                c.text = strip_underscores(src_.slice(n.span));
                try { c.int_val = std::stoll(c.text, nullptr, 0); } catch (...) { c.int_val = 0; }
                return MirOperand::cval(std::move(c));
            }
            case NodeKind::FloatLit: {
                MirConst c;
                c.kind = MirConstKind::Float;
                c.type_id = t;
                c.text = strip_underscores(src_.slice(n.span));
                try { c.float_val = std::stod(c.text); } catch (...) { c.float_val = 0.0; }
                return MirOperand::cval(std::move(c));
            }
            case NodeKind::StringLit: {
                MirConst c;
                bool as_cstr = (t == sem_.cstr_type());
                c.kind = as_cstr ? MirConstKind::CStr : MirConstKind::Str;
                c.type_id = as_cstr ? sem_.cstr_type() : sem_.str_type();
                c.text = std::string(src_.slice(n.span));
                return MirOperand::cval(std::move(c));
            }
            case NodeKind::CharLit: {
                MirConst c;
                c.kind = MirConstKind::Char;
                c.type_id = sem_.char_type();
                c.text = std::string(src_.slice(n.span));
                c.int_val = decode_char_literal(c.text);
                return MirOperand::cval(std::move(c));
            }
            case NodeKind::BoolLit: {
                MirConst c;
                c.kind = MirConstKind::Bool;
                c.type_id = sem_.bool_type();
                c.bool_val = n.bool_val;
                return MirOperand::cval(std::move(c));
            }
            case NodeKind::UnitLit:
                return make_unit_const();

            case NodeKind::ArrayLit: {
                if (t == 0 || !sem_.is_array(t)) return make_unit_const();
                MirRvalue rv;
                rv.kind = MirRvalueKind::StructLit;
                rv.type_id = t;
                for (uint32_t i = 0; i < n.list_len; ++i) {
                    rv.fields.push_back({std::to_string(i), lower_expr(ast_.node_ids[n.list_start + i])});
                }
                return assign_to_temp(std::move(rv), t);
            }

            case NodeKind::ComptimeExpr: {
                auto it = meta().comptime_vals.find(id);
                MirConst c;
                c.type_id = t;
                if (it != meta().comptime_vals.end()) {
                    if (it->second.is_bool) {
                        c.kind = MirConstKind::Bool;
                        c.bool_val = it->second.bool_val;
                    } else {
                        c.kind = MirConstKind::Int;
                        c.int_val = it->second.int_val;
                    }
                } else {
                    c.kind = MirConstKind::Int;
                    c.int_val = 0;
                }
                return MirOperand::cval(std::move(c));
            }

            case NodeKind::Ident: {
                std::string name(src_.slice(n.name));
                if (name == "None") {
                    auto nit = meta().none_types.find(id);
                    MirConst c;
                    c.kind = MirConstKind::OptionNone;
                    c.type_id = (nit != meta().none_types.end()) ? nit->second : t;
                    return MirOperand::cval(std::move(c));
                }
                uint32_t const_id = kInvalidId;
                auto crid = meta().const_refs.find(id);
                if (crid != meta().const_refs.end()) const_id = crid->second;
                else const_id = sem_.find_const_in_module(name, fn_module_idx());
                if (const_id != kInvalidId) {
                    const auto& ci = sem_.consts[const_id];
                    if (sem_.is_array(ci.type_id) && ci.init_node != kInvalidId) {
                        return lower_const_value(ci.init_node, ci.type_id);
                    }
                    MirConst c;
                    c.type_id = ci.type_id;
                    if (ci.is_bool) {
                        c.kind = MirConstKind::Bool;
                        c.bool_val = ci.bool_val;
                    } else if (ci.is_float) {
                        c.kind = MirConstKind::Float;
                        c.float_val = ci.float_val;
                    } else {
                        c.kind = MirConstKind::Int;
                        c.int_val = ci.int_val;
                    }
                    c.text = ci.name;
                    return MirOperand::cval(std::move(c));
                }
                LocalId lid = lookup_local(name);
                if (lid != kInvalidMirId) {
                    return read_place(place_for_local(lid), t);
                }
                auto frit = meta().fn_refs_by_node.find(id);
                if (frit != meta().fn_refs_by_node.end()) {
                    MirConst c;
                    c.kind = MirConstKind::FnAddr;
                    c.type_id = t;
                    c.text = sem_.functions[frit->second].c_name;
                    return MirOperand::cval(std::move(c));
                }
                if (auto fit = sem_.fn_by_name.find(name); fit != sem_.fn_by_name.end()) {
                    MirConst c;
                    c.kind = MirConstKind::FnAddr;
                    c.type_id = t;
                    c.text = sem_.functions[fit->second].c_name;
                    return MirOperand::cval(std::move(c));
                }
                return make_unit_const();
            }

            case NodeKind::FieldAccess: {
                auto ev = meta().variant_refs.find(id);
                if (ev != meta().variant_refs.end()) {
                    const auto& en = sem_.enums[ev->second.enum_idx];
                    if (en.has_payload) {
                        MirRvalue rv;
                        rv.kind = MirRvalueKind::VariantCtor;
                        rv.target_id = ev->second.enum_idx;
                        rv.variant_idx = ev->second.variant_idx;
                        rv.type_id = en.type_id;
                        return assign_to_temp(std::move(rv), en.type_id);
                    }
                    MirConst c;
                    c.kind = MirConstKind::EnumUnitTag;
                    c.type_id = en.type_id;
                    c.enum_idx = ev->second.enum_idx;
                    c.variant_idx = ev->second.variant_idx;
                    return MirOperand::cval(std::move(c));
                }
                MirPlace p = lower_place(id);
                return read_place(std::move(p), t);
            }

            case NodeKind::Unary: {
                MirRvalue rv;
                rv.kind = MirRvalueKind::Unary;
                rv.un_op = n.un_op;
                rv.a = lower_expr(n.a);
                rv.type_id = t;
                return assign_to_temp(std::move(rv), t);
            }

            case NodeKind::Binary: {
                if (n.bin_op == BinOp::Assign) {
                    if (ast_.nodes[n.a].kind == NodeKind::Index) {
                        const NodeId base_node = ast_.nodes[n.a].a;
                        const TypeId base_t = node_type(base_node);
                        if (base_t != 0 && sem_.is_array(base_t)) {
                            MirOperand rhs = lower_expr(n.b);
                            lower_array_index_store(base_node, ast_.nodes[n.a].b, std::move(rhs),
                                                     sem_.types[base_t].elem_type);
                            return make_unit_const();
                        }
                    }
                    auto dit = meta().drop_before_assign.find(id);
                    MirOperand rhs = lower_expr(n.b);
                    if (dit != meta().drop_before_assign.end()) {
                        TypeId rt = node_type(n.b);
                        MirRvalue trv;
                        trv.kind = MirRvalueKind::Use;
                        trv.a = std::move(rhs);
                        trv.type_id = rt;
                        rhs = assign_to_temp(std::move(trv), rt);
                        emit_drops({dit->second});
                    }
                    MirPlace lhs = lower_place(n.a);
                    MirStmt st;
                    st.kind = MirStmtKind::Assign;
                    st.lhs = std::move(lhs);
                    st.rhs.kind = MirRvalueKind::Use;
                    st.rhs.a = std::move(rhs);
                    st.rhs.type_id = node_type(n.b);
                    emit_stmt(std::move(st));
                    return make_unit_const();
                }
                if (n.bin_op == BinOp::AddAssign || n.bin_op == BinOp::SubAssign ||
                    n.bin_op == BinOp::MulAssign || n.bin_op == BinOp::DivAssign ||
                    n.bin_op == BinOp::ModAssign) {
                    MirOperand rhs = lower_expr(n.b);
                    MirPlace lhs = lower_place(n.a);
                    MirStmt st;
                    st.kind = MirStmtKind::CompoundAssign;
                    st.lhs = std::move(lhs);
                    st.compound_op = n.bin_op;
                    st.op = std::move(rhs);
                    emit_stmt(std::move(st));
                    return make_unit_const();
                }
                if (n.bin_op == BinOp::And || n.bin_op == BinOp::Or) {
                    // Short-circuit CFG lowering
                    bool is_and = (n.bin_op == BinOp::And);
                    LocalId res = new_temp(sem_.bool_type());
                    MirOperand lhs = lower_expr(n.a);
                    BlockId rhs_bb = fn_.add_block();
                    BlockId short_bb = fn_.add_block();
                    BlockId join_bb = fn_.add_block();
                    if (is_and) set_branch(cur_bb_, std::move(lhs), rhs_bb, short_bb);
                    else set_branch(cur_bb_, std::move(lhs), short_bb, rhs_bb);

                    cur_bb_ = rhs_bb;
                    MirOperand rv = lower_expr(n.b);
                    MirStmt st1;
                    st1.kind = MirStmtKind::Assign;
                    st1.lhs = {res, {}};
                    st1.rhs.kind = MirRvalueKind::Use;
                    st1.rhs.a = std::move(rv);
                    st1.rhs.type_id = sem_.bool_type();
                    emit_stmt(std::move(st1));
                    if (!is_terminated(cur_bb_)) set_goto(cur_bb_, join_bb);

                    cur_bb_ = short_bb;
                    MirConst sc;
                    sc.kind = MirConstKind::Bool;
                    sc.type_id = sem_.bool_type();
                    sc.bool_val = !is_and;
                    MirStmt st2;
                    st2.kind = MirStmtKind::Assign;
                    st2.lhs = {res, {}};
                    st2.rhs.kind = MirRvalueKind::Use;
                    st2.rhs.a = MirOperand::cval(sc);
                    st2.rhs.type_id = sem_.bool_type();
                    emit_stmt(std::move(st2));
                    set_goto(cur_bb_, join_bb);

                    cur_bb_ = join_bb;
                    return MirOperand::copy({res, {}}, sem_.bool_type());
                }
                MirRvalue rv;
                rv.kind = MirRvalueKind::Binary;
                rv.bin_op = n.bin_op;
                rv.a = lower_expr(n.a);
                rv.b = lower_expr(n.b);
                rv.type_id = t;
                return assign_to_temp(std::move(rv), t);
            }

            case NodeKind::StructLit: {
                auto sit = meta().struct_lit_types.find(id);
                TypeId st_tid = (sit != meta().struct_lit_types.end()) ? sit->second : t;
                MirRvalue rv;
                rv.kind = MirRvalueKind::StructLit;
                rv.type_id = st_tid;
                for (uint32_t i = 0; i < n.aux_len; ++i) {
                    const auto& fi = ast_.field_inits[n.aux_start + i];
                    rv.fields.push_back({std::string(src_.slice(fi.name)), lower_expr(fi.value)});
                }
                return assign_to_temp(std::move(rv), st_tid);
            }

            case NodeKind::Cast: {
                MirRvalue rv;
                rv.kind = MirRvalueKind::Cast;
                rv.a = lower_expr(n.a);
                rv.type_id = t;
                return assign_to_temp(std::move(rv), t);
            }

            case NodeKind::TryExpr: {
                TypeId inner_t = node_type(n.a);
                MirOperand inner_op = lower_expr(n.a);
                LocalId inner_tmp = new_temp(inner_t);
                MirStmt astmt;
                astmt.kind = MirStmtKind::Assign;
                astmt.lhs = {inner_tmp, {}};
                astmt.rhs.kind = MirRvalueKind::Use;
                astmt.rhs.a = std::move(inner_op);
                astmt.rhs.type_id = inner_t;
                emit_stmt(std::move(astmt));

                const auto& ti = sem_.types[inner_t];
                TypeId ret_t = sem_.functions[fn_idx_].ret_type;
                BlockId ok_bb = fn_.add_block();
                BlockId err_bb = fn_.add_block();

                MirRvalue tag_rv;
                tag_rv.kind = (ti.kind == TypeKind::Option) ? MirRvalueKind::OptionIsSome : MirRvalueKind::ResultIsOk;
                tag_rv.a = MirOperand::copy({inner_tmp, {}}, inner_t);
                tag_rv.type_id = sem_.bool_type();
                MirOperand is_ok_op = assign_to_temp(std::move(tag_rv), sem_.bool_type());
                set_branch(cur_bb_, std::move(is_ok_op), ok_bb, err_bb);

                cur_bb_ = err_bb;
                emit_arena_frees(0);
                if (ti.kind == TypeKind::Option) {
                    MirConst nc;
                    nc.kind = MirConstKind::OptionNone;
                    nc.type_id = ret_t;
                    MirTerminator rt;
                    rt.kind = MirTermKind::Return;
                    rt.has_ret_val = true;
                    rt.ret_val = MirOperand::cval(nc);
                    fn_.blocks[cur_bb_].term = rt;
                } else {
                    MirRvalue erv;
                    erv.kind = MirRvalueKind::ResultErr;
                    erv.type_id = ret_t;
                    if (ti.err_type != sem_.unit_type()) {
                        MirPlace ep;
                        ep.local = inner_tmp;
                        ep.proj.push_back({MirProjection::Kind::ResultErr, "", ti.err_type});
                        erv.a = read_place(ep, ti.err_type);
                    }
                    MirOperand eop = assign_to_temp(std::move(erv), ret_t);
                    MirTerminator rt;
                    rt.kind = MirTermKind::Return;
                    rt.has_ret_val = true;
                    rt.ret_val = std::move(eop);
                    fn_.blocks[cur_bb_].term = rt;
                }

                cur_bb_ = ok_bb;
                if (ti.elem_type == sem_.unit_type()) return make_unit_const();
                MirPlace okp;
                okp.local = inner_tmp;
                okp.proj.push_back({ti.kind == TypeKind::Option ? MirProjection::Kind::OptionValue
                                                                : MirProjection::Kind::ResultOk,
                                    "", ti.elem_type});
                return read_place(okp, ti.elem_type);
            }

            case NodeKind::AwaitExpr:
                return lower_await(id);

            case NodeKind::Call:
                return lower_call(id);

            case NodeKind::Index: {
                const TypeId obj_t = node_type(n.a);
                if (obj_t != 0 && sem_.is_array(obj_t)) {
                    return lower_array_index_read(n.a, n.b, t);
                }
                return lower_call(id);
            }

            case NodeKind::MatchExpr:
                return lower_match(id, t);

            case NodeKind::RegionExpr: {
                LocalId arena_lid = fn_.add_local("", 0, false, false, /*is_arena=*/true, true);
                MirStmt nst;
                nst.kind = MirStmtKind::Assign;
                nst.lhs = {arena_lid, {}};
                nst.rhs.kind = MirRvalueKind::RegionNew;
                emit_stmt(std::move(nst));

                int ldepth = loop_stack_.empty() ? 0 : loop_stack_.back().depth;
                ++block_depth_;
                int my_depth = block_depth_;
                region_arenas_[id] = arena_lid;
                active_cleanups_.push_back({CleanupKind::Arena, arena_lid, ldepth, my_depth});
                var_stacks_.emplace_back();

                bool has_val = (t != 0 && t != sem_.unit_type());
                MirOperand res = make_unit_const();
                if (n.b != kInvalidId) {
                    const auto& blk = ast_.nodes[n.b];
                    for (uint32_t i = 0; i < blk.list_len; ++i) {
                        if (is_terminated(cur_bb_)) break;
                        NodeId sid = ast_.node_ids[blk.list_start + i];
                        if (has_val && i + 1 == blk.list_len && ast_.nodes[sid].kind == NodeKind::ExprStmt) {
                            MirOperand tv = lower_expr(ast_.nodes[sid].a);
                            MirRvalue trv;
                            trv.kind = MirRvalueKind::Use;
                            trv.a = std::move(tv);
                            trv.type_id = t;
                            res = assign_to_temp(std::move(trv), t);
                        } else {
                            lower_stmt(sid);
                        }
                    }
                }
                if (!is_terminated(cur_bb_)) {
                    emit_cleanups(0, my_depth + 1);
                    emit_drops_after(id);
                    MirStmt fst;
                    fst.kind = MirStmtKind::RegionFree;
                    fst.local = arena_lid;
                    emit_stmt(std::move(fst));
                }
                pop_block_cleanups(my_depth);
                var_stacks_.pop_back();
                --block_depth_;
                region_arenas_.erase(id);
                return has_val ? res : make_unit_const();
            }

            case NodeKind::ScopeExpr: {
                LocalId scope_lid = fn_.add_local("", 0, false, false, false, true, /*is_conc_scope=*/true);
                MirStmt nst;
                nst.kind = MirStmtKind::Assign;
                nst.lhs = {scope_lid, {}};
                nst.rhs.kind = MirRvalueKind::ScopeNew;
                emit_stmt(std::move(nst));

                int ldepth = loop_stack_.empty() ? 0 : loop_stack_.back().depth;
                ++block_depth_;
                int my_depth = block_depth_;
                conc_scope_locals_[id] = scope_lid;
                active_cleanups_.push_back({CleanupKind::ConcScope, scope_lid, ldepth, my_depth});
                var_stacks_.emplace_back();

                bool has_val = (t != 0 && t != sem_.unit_type() && sem_.types[t].kind != TypeKind::Task);
                MirOperand res = make_unit_const();
                if (n.b != kInvalidId) {
                    const auto& blk = ast_.nodes[n.b];
                    for (uint32_t i = 0; i < blk.list_len; ++i) {
                        if (is_terminated(cur_bb_)) break;
                        NodeId sid = ast_.node_ids[blk.list_start + i];
                        if (has_val && i + 1 == blk.list_len && ast_.nodes[sid].kind == NodeKind::ExprStmt) {
                            MirOperand tv = lower_expr(ast_.nodes[sid].a);
                            MirRvalue trv;
                            trv.kind = MirRvalueKind::Use;
                            trv.a = std::move(tv);
                            trv.type_id = t;
                            res = assign_to_temp(std::move(trv), t);
                        } else {
                            lower_stmt(sid);
                        }
                    }
                }
                if (!is_terminated(cur_bb_)) {
                    // Join all tasks in this scope FIRST before dropping/freeing inner locals!
                    MirStmt fst;
                    fst.kind = MirStmtKind::ScopeFree;
                    fst.local = scope_lid;
                    emit_stmt(std::move(fst));
                    emit_drops_after(id);
                    emit_cleanups(0, my_depth + 1);
                }
                pop_block_cleanups(my_depth);
                var_stacks_.pop_back();
                --block_depth_;
                conc_scope_locals_.erase(id);
                return has_val ? res : make_unit_const();
            }

            case NodeKind::UnsafeExpr: {
                var_stacks_.emplace_back();
                bool has_val = (t != 0 && t != sem_.unit_type());
                MirOperand res = make_unit_const();
                if (n.b != kInvalidId) {
                    const auto& blk = ast_.nodes[n.b];
                    for (uint32_t i = 0; i < blk.list_len; ++i) {
                        if (is_terminated(cur_bb_)) break;
                        NodeId sid = ast_.node_ids[blk.list_start + i];
                        if (has_val && i + 1 == blk.list_len && ast_.nodes[sid].kind == NodeKind::ExprStmt) {
                            MirOperand tv = lower_expr(ast_.nodes[sid].a);
                            MirRvalue trv;
                            trv.kind = MirRvalueKind::Use;
                            trv.a = std::move(tv);
                            trv.type_id = t;
                            res = assign_to_temp(std::move(trv), t);
                        } else {
                            lower_stmt(sid);
                        }
                    }
                }
                if (!is_terminated(cur_bb_)) emit_drops_after(id);
                var_stacks_.pop_back();
                return has_val ? res : make_unit_const();
            }

            default:
                return make_unit_const();
        }
    }

    MirOperand lower_await(NodeId id) {
        const auto& n = ast_.nodes[id];
        TypeId result_t = node_type(id);
        if (result_t == 0) return make_unit_const();

        bool is_async_call = false;
        uint32_t target_fn = kInvalidId;
        if (n.a != kInvalidId && ast_.nodes[n.a].kind == NodeKind::Call) {
            auto cit = meta().calls.find(n.a);
            if (cit != meta().calls.end() && cit->second.kind == CallKind::NormalFn) {
                target_fn = cit->second.target_id;
                if (target_fn < sem_.functions.size() && sem_.functions[target_fn].is_async)
                    is_async_call = true;
            }
        }

        if (is_async_call && direct_awaits_) {
            // With the pthread scheduler an immediately awaited async call does
            // not need a separate scoped OS thread; run it inline on this stack.
            return lower_expr(n.a);
        }

        if (is_async_call) {
            const auto& call_n = ast_.nodes[n.a];
            const auto& csig = sem_.functions[target_fn];
            TypeId task_t = 0;
            auto tit = meta().await_task_types.find(id);
            if (tit != meta().await_task_types.end()) task_t = tit->second;

            LocalId scope_lid = fn_.add_local("", 0, false, false, false, true, true);
            MirStmt nst;
            nst.kind = MirStmtKind::Assign;
            nst.lhs = {scope_lid, {}};
            nst.rhs.kind = MirRvalueKind::ScopeNew;
            emit_stmt(std::move(nst));

            std::vector<MirOperand> sargs;
            for (uint32_t i = 0; i < call_n.list_len; ++i) {
                NodeId raw = ast_.node_ids[call_n.list_start + i];
                const auto& an = ast_.nodes[raw];
                NodeId arg_expr = (an.kind == NodeKind::ModeArg) ? an.a : raw;
                bool is_inout = (an.kind == NodeKind::ModeArg && an.mode == ParamMode::Inout) ||
                                 (i < csig.param_modes.size() && csig.param_modes[i] == ParamMode::Inout);
                if (is_inout) sargs.push_back(addr_of_expr(arg_expr));
                else sargs.push_back(lower_expr(arg_expr));
            }

            LocalId dest = new_temp(task_t);
            MirStmt spawn;
            spawn.kind = MirStmtKind::ScopeSpawn;
            spawn.spawn_fn_idx = target_fn;
            spawn.spawn_scope_local = scope_lid;
            spawn.spawn_dest = dest;
            spawn.spawn_args = std::move(sargs);
            spawn.spawn_ret_type = csig.ret_type;
            emit_stmt(std::move(spawn));

            MirRvalue rv;
            rv.kind = MirRvalueKind::TaskJoin;
            rv.a = MirOperand::move_op({dest, {}}, task_t);
            rv.type_id = result_t;
            rv.elem_type = result_t;
            MirOperand result_op = make_unit_const();
            if (result_t == sem_.unit_type()) {
                LocalId tmp = new_temp(sem_.unit_type());
                MirStmt jst;
                jst.kind = MirStmtKind::Assign;
                jst.lhs = {tmp, {}};
                jst.rhs = std::move(rv);
                emit_stmt(std::move(jst));
            } else {
                result_op = assign_to_temp(std::move(rv), result_t);
            }

            MirStmt fst;
            fst.kind = MirStmtKind::ScopeFree;
            fst.local = scope_lid;
            emit_stmt(std::move(fst));
            return result_op;
        }

        MirOperand task_op = lower_expr(n.a);
        MirRvalue rv;
        rv.kind = MirRvalueKind::TaskJoin;
        rv.a = std::move(task_op);
        rv.type_id = result_t;
        rv.elem_type = result_t;
        if (result_t == sem_.unit_type()) {
            LocalId tmp = new_temp(sem_.unit_type());
            MirStmt jst;
            jst.kind = MirStmtKind::Assign;
            jst.lhs = {tmp, {}};
            jst.rhs = std::move(rv);
            emit_stmt(std::move(jst));
            return make_unit_const();
        }
        return assign_to_temp(std::move(rv), result_t);
    }

    MirOperand lower_call(NodeId id) {
        const auto& n = ast_.nodes[id];
        auto cit = meta().calls.find(id);
        if (cit == meta().calls.end()) return make_unit_const();
        const auto& rc = cit->second;

        if (rc.kind == CallKind::BuiltinPrint || rc.kind == CallKind::BuiltinPrintln) {
            MirStmt st;
            st.kind = MirStmtKind::Print;
            st.op = lower_expr(ast_.node_ids[n.list_start]);
            st.newline = (rc.kind == CallKind::BuiltinPrintln);
            emit_stmt(std::move(st));
            return make_unit_const();
        }

        if (rc.kind == CallKind::OptionSome || rc.kind == CallKind::ResultOk || rc.kind == CallKind::ResultErr) {
            MirRvalue rv;
            rv.kind = (rc.kind == CallKind::OptionSome) ? MirRvalueKind::OptionSome
                    : (rc.kind == CallKind::ResultOk)   ? MirRvalueKind::ResultOk
                                                        : MirRvalueKind::ResultErr;
            rv.type_id = rc.result_type;
            if (n.list_len > 0) rv.a = lower_expr(ast_.node_ids[n.list_start]);
            return assign_to_temp(std::move(rv), rc.result_type);
        }

        if (rc.kind == CallKind::EnumVariantCtor) {
            MirRvalue rv;
            rv.kind = MirRvalueKind::VariantCtor;
            rv.target_id = rc.target_id;
            rv.variant_idx = rc.variant_idx;
            rv.type_id = rc.result_type;
            if (n.list_len > 0) rv.a = lower_expr(ast_.node_ids[n.list_start]);
            return assign_to_temp(std::move(rv), rc.result_type);
        }

        if (rc.kind == CallKind::RegionAlloc) {
            auto ait = region_arenas_.find(rc.target_id);
            MirRvalue rv;
            rv.kind = MirRvalueKind::RegionAlloc;
            rv.arena_local = (ait != region_arenas_.end()) ? ait->second : kInvalidMirId;
            rv.a = lower_expr(ast_.node_ids[n.list_start]);
            rv.type_id = rc.result_type;
            return assign_to_temp(std::move(rv), rc.result_type);
        }

        if (rc.kind == CallKind::RegionRead) {
            const auto& fa = ast_.nodes[n.a];
            MirRvalue rv;
            rv.kind = MirRvalueKind::RegionRead;
            rv.a = lower_expr(fa.a);
            rv.type_id = rc.result_type;
            return assign_to_temp(std::move(rv), rc.result_type);
        }

        if (rc.kind == CallKind::RegionWrite) {
            const auto& fa = ast_.nodes[n.a];
            MirStmt st;
            st.kind = MirStmtKind::RegionWrite;
            st.rhs.a = lower_expr(fa.a);
            st.rhs.b = lower_expr(ast_.node_ids[n.list_start]);
            emit_stmt(std::move(st));
            return make_unit_const();
        }

        if (rc.kind == CallKind::ScopeSpawn) {
            auto sit = conc_scope_locals_.find(rc.target_id);
            LocalId scope_lid = (sit != conc_scope_locals_.end()) ? sit->second : kInvalidMirId;
            NodeId inner_id = ast_.node_ids[n.list_start];
            const auto& inner_n = ast_.nodes[inner_id];
            auto icit = meta().calls.find(inner_id);
            if (icit == meta().calls.end() || icit->second.kind != CallKind::NormalFn) {
                return make_unit_const();
            }
            const auto& csig = sem_.functions[icit->second.target_id];
            std::vector<MirOperand> sargs;
            for (uint32_t i = 0; i < inner_n.list_len; ++i) {
                NodeId raw = ast_.node_ids[inner_n.list_start + i];
                const auto& an = ast_.nodes[raw];
                NodeId arg_expr = (an.kind == NodeKind::ModeArg) ? an.a : raw;
                bool is_inout = (an.kind == NodeKind::ModeArg && an.mode == ParamMode::Inout) ||
                                (i < csig.param_modes.size() && csig.param_modes[i] == ParamMode::Inout);
                if (is_inout) sargs.push_back(addr_of_expr(arg_expr));
                else sargs.push_back(lower_expr(arg_expr));
            }
            LocalId dest = new_temp(rc.result_type);
            MirStmt st;
            st.kind = MirStmtKind::ScopeSpawn;
            st.spawn_fn_idx = icit->second.target_id;
            st.spawn_scope_local = scope_lid;
            st.spawn_dest = dest;
            st.spawn_args = std::move(sargs);
            st.spawn_ret_type = csig.ret_type;
            emit_stmt(std::move(st));
            return MirOperand::move_op({dest, {}}, rc.result_type);
        }

        if (rc.kind == CallKind::ScopeCancel) {
            auto sit = conc_scope_locals_.find(rc.target_id);
            MirStmt st;
            st.kind = MirStmtKind::ScopeCancel;
            st.local = (sit != conc_scope_locals_.end()) ? sit->second : kInvalidMirId;
            emit_stmt(std::move(st));
            return make_unit_const();
        }

        if (rc.kind == CallKind::ScopeIsCancelled) {
            auto sit = conc_scope_locals_.find(rc.target_id);
            MirRvalue rv;
            rv.kind = MirRvalueKind::ScopeIsCancelled;
            rv.arena_local = (sit != conc_scope_locals_.end()) ? sit->second : kInvalidMirId;
            rv.type_id = sem_.bool_type();
            return assign_to_temp(std::move(rv), sem_.bool_type());
        }

        if (rc.kind == CallKind::TaskJoin) {
            const auto& fa = ast_.nodes[n.a];
            MirRvalue rv;
            rv.kind = MirRvalueKind::TaskJoin;
            rv.a = lower_expr(fa.a);
            rv.type_id = rc.result_type;
            rv.elem_type = rc.result_type;
            if (rc.result_type == sem_.unit_type()) {
                LocalId tmp = new_temp(sem_.unit_type());
                MirStmt st;
                st.kind = MirStmtKind::Assign;
                st.lhs = {tmp, {}};
                st.rhs = std::move(rv);
                emit_stmt(std::move(st));
                return make_unit_const();
            }
            return assign_to_temp(std::move(rv), rc.result_type);
        }

        if (rc.kind == CallKind::ChanNew) {
            TypeId elem_t = sem_.types[rc.result_type].elem_type;
            MirRvalue rv;
            rv.kind = MirRvalueKind::ChanNew;
            rv.a = lower_expr(ast_.node_ids[n.list_start]);
            rv.type_id = rc.result_type;
            rv.elem_type = elem_t;
            LocalId tmp = new_temp(rc.result_type);
            MirStmt st;
            st.kind = MirStmtKind::Assign;
            st.lhs = {tmp, {}};
            st.rhs = std::move(rv);
            emit_stmt(std::move(st));
            int ldepth = loop_stack_.empty() ? 0 : loop_stack_.back().depth;
            active_cleanups_.push_back({CleanupKind::Channel, tmp, ldepth, block_depth_});
            handle_origin_[tmp] = tmp;
            return MirOperand::copy({tmp, {}}, rc.result_type);
        }

        if (rc.kind == CallKind::ChanSend) {
            const auto& fa = ast_.nodes[n.a];
            MirRvalue rv;
            rv.kind = MirRvalueKind::ChanSend;
            rv.a = lower_expr(fa.a);
            rv.b = lower_expr(ast_.node_ids[n.list_start]);
            rv.type_id = sem_.bool_type();
            rv.elem_type = rc.target_id;
            return assign_to_temp(std::move(rv), sem_.bool_type());
        }

        if (rc.kind == CallKind::ChanRecv) {
            const auto& fa = ast_.nodes[n.a];
            MirRvalue rv;
            rv.kind = MirRvalueKind::ChanRecv;
            rv.a = lower_expr(fa.a);
            rv.type_id = rc.result_type;
            rv.elem_type = rc.target_id;
            return assign_to_temp(std::move(rv), rc.result_type);
        }

        if (rc.kind == CallKind::ChanClose) {
            const auto& fa = ast_.nodes[n.a];
            MirStmt st;
            st.kind = MirStmtKind::ChanClose;
            st.op = lower_expr(fa.a);
            emit_stmt(std::move(st));
            return make_unit_const();
        }

        if (rc.kind == CallKind::AtomicNew) {
            MirRvalue rv;
            rv.kind = MirRvalueKind::AtomicNew;
            rv.a = lower_expr(ast_.node_ids[n.list_start]);
            rv.type_id = rc.result_type;
            LocalId tmp = new_temp(rc.result_type);
            MirStmt st;
            st.kind = MirStmtKind::Assign;
            st.lhs = {tmp, {}};
            st.rhs = std::move(rv);
            emit_stmt(std::move(st));
            int ldepth = loop_stack_.empty() ? 0 : loop_stack_.back().depth;
            active_cleanups_.push_back({CleanupKind::Atomic, tmp, ldepth, block_depth_});
            handle_origin_[tmp] = tmp;
            return MirOperand::copy({tmp, {}}, rc.result_type);
        }

        if (rc.kind == CallKind::AtomicLoad) {
            const auto& fa = ast_.nodes[n.a];
            MirRvalue rv;
            rv.kind = MirRvalueKind::AtomicLoad;
            rv.a = lower_expr(fa.a);
            rv.type_id = sem_.i64_type();
            return assign_to_temp(std::move(rv), sem_.i64_type());
        }

        if (rc.kind == CallKind::AtomicStore) {
            const auto& fa = ast_.nodes[n.a];
            MirStmt st;
            st.kind = MirStmtKind::AtomicStore;
            st.rhs.a = lower_expr(fa.a);
            st.rhs.b = lower_expr(ast_.node_ids[n.list_start]);
            emit_stmt(std::move(st));
            return make_unit_const();
        }

        if (rc.kind == CallKind::AtomicAdd) {
            const auto& fa = ast_.nodes[n.a];
            MirRvalue rv;
            rv.kind = MirRvalueKind::AtomicAdd;
            rv.a = lower_expr(fa.a);
            rv.b = lower_expr(ast_.node_ids[n.list_start]);
            rv.type_id = sem_.i64_type();
            return assign_to_temp(std::move(rv), sem_.i64_type());
        }

        if (rc.kind == CallKind::ArrayLen) {
            return make_int_const(sem_.i64_type(), static_cast<int64_t>(rc.target_id));
        }

        if (rc.kind == CallKind::ArrayIndex) {
            return lower_array_index_read(n.a, n.b, rc.result_type);
        }

        if (rc.kind == CallKind::ArrayAsSlice || rc.kind == CallKind::ArraySlice) {
            const auto& fa = ast_.nodes[n.a];
            MirOperand start, finish;
            if (rc.kind == CallKind::ArraySlice) {
                start = lower_expr(ast_.node_ids[n.list_start]);
                finish = lower_expr(ast_.node_ids[n.list_start + 1]);
            }
            LocalId vtmp = lower_array_to_vec(fa.a, rc.target_id);
            if (vtmp == kInvalidMirId) return make_unit_const();
            TypeId vec_t = fn_.locals[vtmp].type_id;
            MirRvalue rv;
            rv.kind = (rc.kind == CallKind::ArrayAsSlice) ? MirRvalueKind::VecAsSlice
                                                          : MirRvalueKind::VecSlice;
            rv.elem_type = rc.target_id;
            rv.a = read_place({vtmp, {}}, vec_t);
            if (rc.kind == CallKind::ArraySlice) {
                rv.b = std::move(start);
                rv.c = std::move(finish);
            }
            rv.type_id = rc.result_type;
            return assign_to_temp(std::move(rv), rc.result_type);
        }

        if (rc.kind == CallKind::ArgsLen) {
            const auto& fa = ast_.nodes[n.a];
            MirRvalue rv;
            rv.kind = MirRvalueKind::ArgsLen;
            rv.a = lower_expr(fa.a);
            rv.type_id = sem_.i64_type();
            return assign_to_temp(std::move(rv), sem_.i64_type());
        }

        if (rc.kind == CallKind::ArgsGet) {
            const auto& fa = ast_.nodes[n.a];
            MirRvalue rv;
            rv.kind = MirRvalueKind::ArgsGet;
            rv.a = lower_expr(fa.a);
            rv.b = lower_expr(ast_.node_ids[n.list_start]);
            rv.type_id = rc.result_type;
            return assign_to_temp(std::move(rv), rc.result_type);
        }

        if (rc.kind == CallKind::ArgsIndex) {
            MirRvalue rv;
            rv.kind = MirRvalueKind::ArgsIndex;
            rv.elem_type = rc.result_type;
            rv.a = lower_expr(n.a);
            rv.b = lower_expr(n.b);
            rv.type_id = rc.result_type;
            return assign_to_temp(std::move(rv), rc.result_type);
        }

        if (rc.kind == CallKind::BuiltinReadLine) {
            MirRvalue rv;
            rv.kind = MirRvalueKind::StdinReadLine;
            rv.type_id = rc.result_type;
            return assign_to_temp(std::move(rv), rc.result_type);
        }

        if (rc.kind == CallKind::BuiltinReadAll) {
            MirRvalue rv;
            rv.kind = MirRvalueKind::StdinReadAll;
            rv.type_id = rc.result_type;
            return assign_to_temp(std::move(rv), rc.result_type);
        }

        if (rc.kind == CallKind::FileOpen) {
            MirRvalue rv;
            rv.kind = MirRvalueKind::FileOpen;
            rv.a = lower_expr(ast_.node_ids[n.list_start]);
            rv.b = lower_expr(ast_.node_ids[n.list_start + 1]);
            rv.type_id = rc.result_type;
            LocalId tmp = new_temp(rc.result_type);
            MirStmt st;
            st.kind = MirStmtKind::Assign;
            st.lhs = {tmp, {}};
            st.rhs = std::move(rv);
            emit_stmt(std::move(st));
            int ldepth = loop_stack_.empty() ? 0 : loop_stack_.back().depth;
            active_cleanups_.push_back({CleanupKind::File, tmp, ldepth, block_depth_});
            handle_origin_[tmp] = tmp;
            return MirOperand::copy({tmp, {}}, rc.result_type);
        }

        if (rc.kind == CallKind::FileIsOpen) {
            const auto& fa = ast_.nodes[n.a];
            MirRvalue rv;
            rv.kind = MirRvalueKind::FileIsOpen;
            rv.a = lower_expr(fa.a);
            rv.type_id = sem_.bool_type();
            return assign_to_temp(std::move(rv), sem_.bool_type());
        }

        if (rc.kind == CallKind::FileReadLine || rc.kind == CallKind::FileReadAll) {
            const auto& fa = ast_.nodes[n.a];
            MirRvalue rv;
            rv.kind = (rc.kind == CallKind::FileReadLine) ? MirRvalueKind::FileReadLine
                                                         : MirRvalueKind::FileReadAll;
            rv.a = lower_expr(fa.a);
            rv.type_id = rc.result_type;
            return assign_to_temp(std::move(rv), rc.result_type);
        }

        if (rc.kind == CallKind::FileWrite) {
            const auto& fa = ast_.nodes[n.a];
            MirRvalue rv;
            rv.kind = MirRvalueKind::FileWrite;
            rv.a = lower_expr(fa.a);
            rv.b = lower_expr(ast_.node_ids[n.list_start]);
            rv.type_id = sem_.bool_type();
            return assign_to_temp(std::move(rv), sem_.bool_type());
        }

        if (rc.kind == CallKind::FileSeek || rc.kind == CallKind::FileTell) {
            const auto& fa = ast_.nodes[n.a];
            MirRvalue rv;
            rv.kind = (rc.kind == CallKind::FileSeek) ? MirRvalueKind::FileSeek
                                                       : MirRvalueKind::FileTell;
            rv.a = lower_expr(fa.a);
            if (rc.kind == CallKind::FileSeek) {
                rv.b = lower_expr(ast_.node_ids[n.list_start]);
                rv.c = lower_expr(ast_.node_ids[n.list_start + 1]);
            }
            rv.type_id = sem_.i64_type();
            return assign_to_temp(std::move(rv), sem_.i64_type());
        }

        if (rc.kind == CallKind::FileFlush || rc.kind == CallKind::FileClose) {
            const auto& fa = ast_.nodes[n.a];
            MirStmt st;
            st.kind = (rc.kind == CallKind::FileFlush) ? MirStmtKind::FileFlush : MirStmtKind::FileClose;
            st.op = lower_expr(fa.a);
            emit_stmt(std::move(st));
            return make_unit_const();
        }

        if (rc.kind == CallKind::TcpConnect) {
            MirRvalue rv;
            rv.kind = MirRvalueKind::TcpConnect;
            rv.a = lower_expr(ast_.node_ids[n.list_start]);
            rv.b = lower_expr(ast_.node_ids[n.list_start + 1]);
            rv.type_id = rc.result_type;
            LocalId tmp = new_temp(rc.result_type);
            MirStmt st;
            st.kind = MirStmtKind::Assign;
            st.lhs = {tmp, {}};
            st.rhs = std::move(rv);
            emit_stmt(std::move(st));
            int ldepth = loop_stack_.empty() ? 0 : loop_stack_.back().depth;
            active_cleanups_.push_back({CleanupKind::Tcp, tmp, ldepth, block_depth_});
            handle_origin_[tmp] = tmp;
            return MirOperand::copy({tmp, {}}, rc.result_type);
        }

        if (rc.kind == CallKind::TcpIsOpen) {
            const auto& fa = ast_.nodes[n.a];
            MirRvalue rv;
            rv.kind = MirRvalueKind::TcpIsOpen;
            rv.a = lower_expr(fa.a);
            rv.type_id = sem_.bool_type();
            return assign_to_temp(std::move(rv), sem_.bool_type());
        }

        if (rc.kind == CallKind::TcpSend) {
            const auto& fa = ast_.nodes[n.a];
            MirRvalue rv;
            rv.kind = MirRvalueKind::TcpSend;
            rv.a = lower_expr(fa.a);
            rv.b = lower_expr(ast_.node_ids[n.list_start]);
            rv.type_id = sem_.i64_type();
            return assign_to_temp(std::move(rv), sem_.i64_type());
        }

        if (rc.kind == CallKind::TcpRecv) {
            const auto& fa = ast_.nodes[n.a];
            MirRvalue rv;
            rv.kind = MirRvalueKind::TcpRecv;
            rv.a = lower_expr(fa.a);
            rv.b = lower_expr(ast_.node_ids[n.list_start]);
            rv.type_id = rc.result_type;
            return assign_to_temp(std::move(rv), rc.result_type);
        }

        if (rc.kind == CallKind::TcpClose) {
            const auto& fa = ast_.nodes[n.a];
            MirStmt st;
            st.kind = MirStmtKind::TcpClose;
            st.op = lower_expr(fa.a);
            emit_stmt(std::move(st));
            return make_unit_const();
        }

        if (rc.kind == CallKind::TcpListen) {
            MirRvalue rv;
            rv.kind = MirRvalueKind::TcpListen;
            rv.a = lower_expr(ast_.node_ids[n.list_start]);
            rv.b = lower_expr(ast_.node_ids[n.list_start + 1]);
            rv.type_id = rc.result_type;
            LocalId tmp = new_temp(rc.result_type);
            MirStmt st;
            st.kind = MirStmtKind::Assign;
            st.lhs = {tmp, {}};
            st.rhs = std::move(rv);
            emit_stmt(std::move(st));
            int ldepth = loop_stack_.empty() ? 0 : loop_stack_.back().depth;
            active_cleanups_.push_back({CleanupKind::TcpListener, tmp, ldepth, block_depth_});
            handle_origin_[tmp] = tmp;
            return MirOperand::copy({tmp, {}}, rc.result_type);
        }

        if (rc.kind == CallKind::TcpListenerIsOpen || rc.kind == CallKind::TcpListenerPort) {
            const auto& fa = ast_.nodes[n.a];
            MirRvalue rv;
            rv.kind = (rc.kind == CallKind::TcpListenerIsOpen) ? MirRvalueKind::TcpListenerIsOpen
                                                              : MirRvalueKind::TcpListenerPort;
            rv.a = lower_expr(fa.a);
            rv.type_id = rc.result_type;
            return assign_to_temp(std::move(rv), rc.result_type);
        }

        if (rc.kind == CallKind::TcpAccept) {
            const auto& fa = ast_.nodes[n.a];
            MirRvalue rv;
            rv.kind = MirRvalueKind::TcpAccept;
            rv.a = lower_expr(fa.a);
            rv.type_id = rc.result_type;
            LocalId tmp = new_temp(rc.result_type);
            MirStmt st;
            st.kind = MirStmtKind::Assign;
            st.lhs = {tmp, {}};
            st.rhs = std::move(rv);
            emit_stmt(std::move(st));
            int ldepth = loop_stack_.empty() ? 0 : loop_stack_.back().depth;
            active_cleanups_.push_back({CleanupKind::Tcp, tmp, ldepth, block_depth_});
            handle_origin_[tmp] = tmp;
            return MirOperand::copy({tmp, {}}, rc.result_type);
        }

        if (rc.kind == CallKind::TcpListenerClose) {
            const auto& fa = ast_.nodes[n.a];
            MirStmt st;
            st.kind = MirStmtKind::TcpListenerClose;
            st.op = lower_expr(fa.a);
            emit_stmt(std::move(st));
            return make_unit_const();
        }

        if (rc.kind == CallKind::UdpBind || rc.kind == CallKind::UdpConnect) {
            MirRvalue rv;
            rv.kind = (rc.kind == CallKind::UdpBind) ? MirRvalueKind::UdpBind : MirRvalueKind::UdpConnect;
            rv.a = lower_expr(ast_.node_ids[n.list_start]);
            rv.b = lower_expr(ast_.node_ids[n.list_start + 1]);
            rv.type_id = rc.result_type;
            LocalId tmp = new_temp(rc.result_type);
            MirStmt st;
            st.kind = MirStmtKind::Assign;
            st.lhs = {tmp, {}};
            st.rhs = std::move(rv);
            emit_stmt(std::move(st));
            int ldepth = loop_stack_.empty() ? 0 : loop_stack_.back().depth;
            active_cleanups_.push_back({CleanupKind::Udp, tmp, ldepth, block_depth_});
            handle_origin_[tmp] = tmp;
            return MirOperand::copy({tmp, {}}, rc.result_type);
        }

        if (rc.kind == CallKind::TlsListen) {
            MirRvalue rv;
            rv.kind = MirRvalueKind::TlsListen;
            rv.a = lower_expr(ast_.node_ids[n.list_start]);
            rv.b = lower_expr(ast_.node_ids[n.list_start + 1]);
            rv.c = lower_expr(ast_.node_ids[n.list_start + 2]);
            rv.fields.push_back({"key", lower_expr(ast_.node_ids[n.list_start + 3])});
            rv.type_id = rc.result_type;
            LocalId tmp = new_temp(rc.result_type);
            MirStmt st;
            st.kind = MirStmtKind::Assign;
            st.lhs = {tmp, {}};
            st.rhs = std::move(rv);
            emit_stmt(std::move(st));
            int ldepth = loop_stack_.empty() ? 0 : loop_stack_.back().depth;
            active_cleanups_.push_back({CleanupKind::TlsListener, tmp, ldepth, block_depth_});
            handle_origin_[tmp] = tmp;
            return MirOperand::copy({tmp, {}}, rc.result_type);
        }

        if (rc.kind == CallKind::UdpIsOpen || rc.kind == CallKind::UdpPort) {
            const auto& fa = ast_.nodes[n.a];
            MirRvalue rv;
            rv.kind = (rc.kind == CallKind::UdpIsOpen) ? MirRvalueKind::UdpIsOpen : MirRvalueKind::UdpPort;
            rv.a = lower_expr(fa.a);
            rv.type_id = rc.result_type;
            return assign_to_temp(std::move(rv), rc.result_type);
        }

        if (rc.kind == CallKind::TlsListenerIsOpen || rc.kind == CallKind::TlsListenerPort) {
            const auto& fa = ast_.nodes[n.a];
            MirRvalue rv;
            rv.kind = (rc.kind == CallKind::TlsListenerIsOpen) ? MirRvalueKind::TlsListenerIsOpen
                                                               : MirRvalueKind::TlsListenerPort;
            rv.a = lower_expr(fa.a);
            rv.type_id = rc.result_type;
            return assign_to_temp(std::move(rv), rc.result_type);
        }

        if (rc.kind == CallKind::UdpSend) {
            const auto& fa = ast_.nodes[n.a];
            MirRvalue rv;
            rv.kind = MirRvalueKind::UdpSend;
            rv.a = lower_expr(fa.a);
            rv.b = lower_expr(ast_.node_ids[n.list_start]);
            rv.type_id = sem_.i64_type();
            return assign_to_temp(std::move(rv), sem_.i64_type());
        }

        if (rc.kind == CallKind::UdpSendTo) {
            const auto& fa = ast_.nodes[n.a];
            MirRvalue rv;
            rv.kind = MirRvalueKind::UdpSendTo;
            rv.a = lower_expr(fa.a);
            rv.b = lower_expr(ast_.node_ids[n.list_start]);
            rv.c = lower_expr(ast_.node_ids[n.list_start + 1]);
            rv.fields.push_back({"data", lower_expr(ast_.node_ids[n.list_start + 2])});
            rv.type_id = sem_.i64_type();
            return assign_to_temp(std::move(rv), sem_.i64_type());
        }

        if (rc.kind == CallKind::UdpRecv) {
            const auto& fa = ast_.nodes[n.a];
            MirRvalue rv;
            rv.kind = MirRvalueKind::UdpRecv;
            rv.a = lower_expr(fa.a);
            rv.b = lower_expr(ast_.node_ids[n.list_start]);
            rv.type_id = rc.result_type;
            return assign_to_temp(std::move(rv), rc.result_type);
        }

        if (rc.kind == CallKind::UdpClose) {
            const auto& fa = ast_.nodes[n.a];
            MirStmt st;
            st.kind = MirStmtKind::UdpClose;
            st.op = lower_expr(fa.a);
            emit_stmt(std::move(st));
            return make_unit_const();
        }

        if (rc.kind == CallKind::TlsListenerAccept) {
            const auto& fa = ast_.nodes[n.a];
            MirRvalue rv;
            rv.kind = MirRvalueKind::TlsListenerAccept;
            rv.a = lower_expr(fa.a);
            rv.type_id = rc.result_type;
            LocalId tmp = new_temp(rc.result_type);
            MirStmt st;
            st.kind = MirStmtKind::Assign;
            st.lhs = {tmp, {}};
            st.rhs = std::move(rv);
            emit_stmt(std::move(st));
            int ldepth = loop_stack_.empty() ? 0 : loop_stack_.back().depth;
            active_cleanups_.push_back({CleanupKind::Tls, tmp, ldepth, block_depth_});
            handle_origin_[tmp] = tmp;
            return MirOperand::copy({tmp, {}}, rc.result_type);
        }

        if (rc.kind == CallKind::TlsListenerClose) {
            const auto& fa = ast_.nodes[n.a];
            MirStmt st;
            st.kind = MirStmtKind::TlsListenerClose;
            st.op = lower_expr(fa.a);
            emit_stmt(std::move(st));
            return make_unit_const();
        }

        if (rc.kind == CallKind::TlsConnect || rc.kind == CallKind::TlsConnectInsecure) {
            MirRvalue rv;
            rv.kind = (rc.kind == CallKind::TlsConnect) ? MirRvalueKind::TlsConnect
                                                        : MirRvalueKind::TlsConnectInsecure;
            rv.a = lower_expr(ast_.node_ids[n.list_start]);
            rv.b = lower_expr(ast_.node_ids[n.list_start + 1]);
            rv.type_id = rc.result_type;
            LocalId tmp = new_temp(rc.result_type);
            MirStmt st;
            st.kind = MirStmtKind::Assign;
            st.lhs = {tmp, {}};
            st.rhs = std::move(rv);
            emit_stmt(std::move(st));
            int ldepth = loop_stack_.empty() ? 0 : loop_stack_.back().depth;
            active_cleanups_.push_back({CleanupKind::Tls, tmp, ldepth, block_depth_});
            handle_origin_[tmp] = tmp;
            return MirOperand::copy({tmp, {}}, rc.result_type);
        }

        if (rc.kind == CallKind::TlsIsOpen) {
            const auto& fa = ast_.nodes[n.a];
            MirRvalue rv;
            rv.kind = MirRvalueKind::TlsIsOpen;
            rv.a = lower_expr(fa.a);
            rv.type_id = sem_.bool_type();
            return assign_to_temp(std::move(rv), sem_.bool_type());
        }

        if (rc.kind == CallKind::TlsSend) {
            const auto& fa = ast_.nodes[n.a];
            MirRvalue rv;
            rv.kind = MirRvalueKind::TlsSend;
            rv.a = lower_expr(fa.a);
            rv.b = lower_expr(ast_.node_ids[n.list_start]);
            rv.type_id = sem_.i64_type();
            return assign_to_temp(std::move(rv), sem_.i64_type());
        }

        if (rc.kind == CallKind::TlsRecv) {
            const auto& fa = ast_.nodes[n.a];
            MirRvalue rv;
            rv.kind = MirRvalueKind::TlsRecv;
            rv.a = lower_expr(fa.a);
            rv.b = lower_expr(ast_.node_ids[n.list_start]);
            rv.type_id = rc.result_type;
            return assign_to_temp(std::move(rv), rc.result_type);
        }

        if (rc.kind == CallKind::TlsClose) {
            const auto& fa = ast_.nodes[n.a];
            MirStmt st;
            st.kind = MirStmtKind::TlsClose;
            st.op = lower_expr(fa.a);
            emit_stmt(std::move(st));
            return make_unit_const();
        }

        if (rc.kind == CallKind::StringNew || rc.kind == CallKind::StringFrom) {
            MirRvalue rv;
            rv.kind = (rc.kind == CallKind::StringNew) ? MirRvalueKind::StringNew
                                                       : MirRvalueKind::StringFrom;
            if (rc.kind == CallKind::StringFrom) {
                rv.a = lower_expr(ast_.node_ids[n.list_start]);
            }
            rv.type_id = rc.result_type;
            LocalId tmp = new_temp(rc.result_type);
            MirStmt st;
            st.kind = MirStmtKind::Assign;
            st.lhs = {tmp, {}};
            st.rhs = std::move(rv);
            emit_stmt(std::move(st));
            int ldepth = loop_stack_.empty() ? 0 : loop_stack_.back().depth;
            active_cleanups_.push_back({CleanupKind::String, tmp, ldepth, block_depth_});
            handle_origin_[tmp] = tmp;
            return MirOperand::copy({tmp, {}}, rc.result_type);
        }

        if (rc.kind == CallKind::StringLen || rc.kind == CallKind::StringIsEmpty ||
            rc.kind == CallKind::StringAsStr) {
            const auto& fa = ast_.nodes[n.a];
            MirRvalue rv;
            rv.kind = (rc.kind == CallKind::StringLen) ? MirRvalueKind::StringLen
                      : (rc.kind == CallKind::StringIsEmpty) ? MirRvalueKind::StringIsEmpty
                                                             : MirRvalueKind::StringAsStr;
            rv.a = lower_expr(fa.a);
            rv.type_id = rc.result_type;
            return assign_to_temp(std::move(rv), rc.result_type);
        }

        if (rc.kind == CallKind::StrSlice) {
            const auto& fa = ast_.nodes[n.a];
            MirRvalue rv;
            rv.kind = MirRvalueKind::StrSlice;
            rv.a = lower_expr(fa.a);
            rv.b = lower_expr(ast_.node_ids[n.list_start]);
            rv.c = lower_expr(ast_.node_ids[n.list_start + 1]);
            rv.type_id = rc.result_type;
            return assign_to_temp(std::move(rv), rc.result_type);
        }

        if (rc.kind == CallKind::StrLen || rc.kind == CallKind::StrIsEmpty) {
            const auto& fa = ast_.nodes[n.a];
            MirRvalue rv;
            rv.kind = (rc.kind == CallKind::StrLen) ? MirRvalueKind::StrLen
                                                    : MirRvalueKind::StrIsEmpty;
            rv.a = lower_expr(fa.a);
            rv.type_id = rc.result_type;
            return assign_to_temp(std::move(rv), rc.result_type);
        }

        if (rc.kind == CallKind::StrFind || rc.kind == CallKind::StrRFind ||
            rc.kind == CallKind::StrContains) {
            const auto& fa = ast_.nodes[n.a];
            MirRvalue rv;
            rv.kind = (rc.kind == CallKind::StrFind) ? MirRvalueKind::StrFind
                    : (rc.kind == CallKind::StrRFind) ? MirRvalueKind::StrRFind
                                                       : MirRvalueKind::StrContains;
            rv.a = lower_expr(fa.a);
            rv.b = lower_expr(ast_.node_ids[n.list_start]);
            rv.type_id = rc.result_type;
            return assign_to_temp(std::move(rv), rc.result_type);
        }

        if (rc.kind == CallKind::StrStartsWith || rc.kind == CallKind::StrEndsWith) {
            const auto& fa = ast_.nodes[n.a];
            MirRvalue rv;
            rv.kind = (rc.kind == CallKind::StrStartsWith) ? MirRvalueKind::StrStartsWith
                                                          : MirRvalueKind::StrEndsWith;
            rv.a = lower_expr(fa.a);
            rv.b = lower_expr(ast_.node_ids[n.list_start]);
            rv.type_id = rc.result_type;
            return assign_to_temp(std::move(rv), rc.result_type);
        }

        if (rc.kind == CallKind::StrToCStr || rc.kind == CallKind::CStrToStr) {
            MirRvalue rv;
            rv.kind = (rc.kind == CallKind::StrToCStr) ? MirRvalueKind::StrToCStr
                                                       : MirRvalueKind::CStrToStr;
            rv.a = lower_expr(ast_.node_ids[n.list_start]);
            rv.type_id = rc.result_type;
            return assign_to_temp(std::move(rv), rc.result_type);
        }

        if (rc.kind == CallKind::StrTrim || rc.kind == CallKind::StrParseI64) {
            const auto& fa = ast_.nodes[n.a];
            MirRvalue rv;
            rv.kind = (rc.kind == CallKind::StrTrim) ? MirRvalueKind::StrTrim
                                                    : MirRvalueKind::StrParseI64;
            rv.a = lower_expr(fa.a);
            rv.type_id = rc.result_type;
            return assign_to_temp(std::move(rv), rc.result_type);
        }

        if (rc.kind == CallKind::StringPush || rc.kind == CallKind::StringPushChar) {
            const auto& fa = ast_.nodes[n.a];
            MirStmt st;
            st.kind = (rc.kind == CallKind::StringPush) ? MirStmtKind::StringPush
                                                         : MirStmtKind::StringPushChar;
            st.rhs.a = lower_expr(fa.a);
            st.rhs.b = lower_expr(ast_.node_ids[n.list_start]);
            emit_stmt(std::move(st));
            return make_unit_const();
        }

        if (rc.kind == CallKind::StringClear) {
            const auto& fa = ast_.nodes[n.a];
            MirStmt st;
            st.kind = MirStmtKind::StringClear;
            st.op = lower_expr(fa.a);
            emit_stmt(std::move(st));
            return make_unit_const();
        }

        if (rc.kind == CallKind::VecNew) {
            MirRvalue rv;
            rv.kind = MirRvalueKind::VecNew;
            rv.elem_type = rc.target_id;
            rv.a = lower_expr(ast_.node_ids[n.list_start]);
            rv.type_id = rc.result_type;
            LocalId tmp = new_temp(rc.result_type);
            MirStmt st;
            st.kind = MirStmtKind::Assign;
            st.lhs = {tmp, {}};
            st.rhs = std::move(rv);
            emit_stmt(std::move(st));
            int ldepth = loop_stack_.empty() ? 0 : loop_stack_.back().depth;
            active_cleanups_.push_back({CleanupKind::Vec, tmp, ldepth, block_depth_});
            handle_origin_[tmp] = tmp;
            return MirOperand::copy({tmp, {}}, rc.result_type);
        }

        if (rc.kind == CallKind::VecLen || rc.kind == CallKind::VecCapacity ||
            rc.kind == CallKind::VecIsEmpty) {
            const auto& fa = ast_.nodes[n.a];
            MirRvalue rv;
            rv.kind = (rc.kind == CallKind::VecLen) ? MirRvalueKind::VecLen
                      : (rc.kind == CallKind::VecCapacity) ? MirRvalueKind::VecCapacity
                                                           : MirRvalueKind::VecIsEmpty;
            rv.a = lower_expr(fa.a);
            rv.type_id = rc.result_type;
            return assign_to_temp(std::move(rv), rc.result_type);
        }

        if (rc.kind == CallKind::VecPush) {
            const auto& fa = ast_.nodes[n.a];
            MirStmt st;
            st.kind = MirStmtKind::VecPush;
            st.rhs.elem_type = rc.target_id;
            st.rhs.a = lower_expr(fa.a);
            st.rhs.b = lower_expr(ast_.node_ids[n.list_start]);
            transfer_handle_to_container(st.rhs.b, rc.target_id);
            emit_stmt(std::move(st));
            return make_unit_const();
        }

        if (rc.kind == CallKind::VecClear) {
            const auto& fa = ast_.nodes[n.a];
            MirStmt st;
            st.kind = MirStmtKind::VecClear;
            st.op = lower_expr(fa.a);
            emit_stmt(std::move(st));
            return make_unit_const();
        }

        if (rc.kind == CallKind::VecGet || rc.kind == CallKind::VecPop) {
            const auto& fa = ast_.nodes[n.a];
            MirRvalue rv;
            rv.kind = (rc.kind == CallKind::VecGet) ? MirRvalueKind::VecGet : MirRvalueKind::VecPop;
            rv.elem_type = rc.target_id;
            rv.a = lower_expr(fa.a);
            if (rc.kind == CallKind::VecGet) rv.b = lower_expr(ast_.node_ids[n.list_start]);
            rv.type_id = rc.result_type;
            return assign_to_temp(std::move(rv), rc.result_type);
        }

        if (rc.kind == CallKind::VecIndex) {
            MirRvalue rv;
            rv.kind = MirRvalueKind::VecIndex;
            rv.elem_type = rc.result_type;
            rv.a = lower_expr(n.a);
            rv.b = lower_expr(n.b);
            rv.type_id = rc.result_type;
            return assign_to_temp(std::move(rv), rc.result_type);
        }

        if (rc.kind == CallKind::VecSet) {
            const auto& fa = ast_.nodes[n.a];
            MirRvalue rv;
            rv.kind = MirRvalueKind::VecSet;
            rv.elem_type = rc.target_id;
            rv.a = lower_expr(fa.a);
            rv.b = lower_expr(ast_.node_ids[n.list_start]);
            rv.c = lower_expr(ast_.node_ids[n.list_start + 1]);
            transfer_handle_to_container(rv.c, rc.target_id);
            rv.type_id = sem_.bool_type();
            return assign_to_temp(std::move(rv), rc.result_type);
        }

        if (rc.kind == CallKind::VecAsSlice || rc.kind == CallKind::VecSlice) {
            const auto& fa = ast_.nodes[n.a];
            MirRvalue rv;
            rv.kind = (rc.kind == CallKind::VecAsSlice) ? MirRvalueKind::VecAsSlice
                                                       : MirRvalueKind::VecSlice;
            rv.elem_type = rc.target_id;
            rv.a = lower_expr(fa.a);
            if (rc.kind == CallKind::VecSlice) {
                rv.b = lower_expr(ast_.node_ids[n.list_start]);
                rv.c = lower_expr(ast_.node_ids[n.list_start + 1]);
            }
            rv.type_id = rc.result_type;
            LocalId tmp = new_temp(rc.result_type);
            MirStmt st;
            st.kind = MirStmtKind::Assign;
            st.lhs = {tmp, {}};
            st.rhs = std::move(rv);
            emit_stmt(std::move(st));
            int ldepth = loop_stack_.empty() ? 0 : loop_stack_.back().depth;
            active_cleanups_.push_back({CleanupKind::Slice, tmp, ldepth, block_depth_});
            handle_origin_[tmp] = tmp;
            return MirOperand::copy({tmp, {}}, rc.result_type);
        }

        if (rc.kind == CallKind::SliceLen || rc.kind == CallKind::SliceIsEmpty) {
            const auto& fa = ast_.nodes[n.a];
            MirRvalue rv;
            rv.kind = (rc.kind == CallKind::SliceLen) ? MirRvalueKind::SliceLen
                                                     : MirRvalueKind::SliceIsEmpty;
            rv.a = lower_expr(fa.a);
            rv.type_id = rc.result_type;
            return assign_to_temp(std::move(rv), rc.result_type);
        }

        if (rc.kind == CallKind::SliceGet) {
            const auto& fa = ast_.nodes[n.a];
            MirRvalue rv;
            rv.kind = MirRvalueKind::SliceGet;
            rv.elem_type = rc.target_id;
            rv.a = lower_expr(fa.a);
            rv.b = lower_expr(ast_.node_ids[n.list_start]);
            rv.type_id = rc.result_type;
            return assign_to_temp(std::move(rv), rc.result_type);
        }

        if (rc.kind == CallKind::MapNew) {
            MirRvalue rv;
            rv.kind = MirRvalueKind::MapNew;
            rv.a = lower_expr(ast_.node_ids[n.list_start]);
            rv.type_id = rc.result_type;
            LocalId tmp = new_temp(rc.result_type);
            MirStmt st;
            st.kind = MirStmtKind::Assign;
            st.lhs = {tmp, {}};
            st.rhs = std::move(rv);
            emit_stmt(std::move(st));
            int ldepth = loop_stack_.empty() ? 0 : loop_stack_.back().depth;
            active_cleanups_.push_back({CleanupKind::Map, tmp, ldepth, block_depth_});
            handle_origin_[tmp] = tmp;
            return MirOperand::copy({tmp, {}}, rc.result_type);
        }

        if (rc.kind == CallKind::MapLen || rc.kind == CallKind::MapIsEmpty) {
            const auto& fa = ast_.nodes[n.a];
            MirRvalue rv;
            rv.kind = (rc.kind == CallKind::MapLen) ? MirRvalueKind::MapLen : MirRvalueKind::MapIsEmpty;
            rv.a = lower_expr(fa.a);
            rv.type_id = rc.result_type;
            return assign_to_temp(std::move(rv), rc.result_type);
        }

        if (rc.kind == CallKind::MapInsert) {
            const auto& fa = ast_.nodes[n.a];
            MirStmt st;
            st.kind = MirStmtKind::MapInsert;
            st.rhs.a = lower_expr(fa.a);
            st.rhs.b = lower_expr(ast_.node_ids[n.list_start]);
            st.rhs.c = lower_expr(ast_.node_ids[n.list_start + 1]);
            if (st.rhs.a.type_id != 0 && st.rhs.a.type_id < sem_.types.size()) {
                const auto& mti = sem_.types[st.rhs.a.type_id];
                transfer_handle_to_container(st.rhs.b, mti.key_type);
                transfer_handle_to_container(st.rhs.c, mti.elem_type);
            }
            emit_stmt(std::move(st));
            return make_unit_const();
        }

        if (rc.kind == CallKind::MapGet || rc.kind == CallKind::MapContains ||
            rc.kind == CallKind::MapRemove) {
            const auto& fa = ast_.nodes[n.a];
            MirRvalue rv;
            rv.kind = (rc.kind == CallKind::MapGet)     ? MirRvalueKind::MapGet
                      : (rc.kind == CallKind::MapContains) ? MirRvalueKind::MapContains
                                                          : MirRvalueKind::MapRemove;
            rv.a = lower_expr(fa.a);
            rv.b = lower_expr(ast_.node_ids[n.list_start]);
            rv.type_id = rc.result_type;
            return assign_to_temp(std::move(rv), rc.result_type);
        }

        if (rc.kind == CallKind::MapClear) {
            const auto& fa = ast_.nodes[n.a];
            MirStmt st;
            st.kind = MirStmtKind::MapClear;
            st.op = lower_expr(fa.a);
            emit_stmt(std::move(st));
            return make_unit_const();
        }

        if (rc.kind == CallKind::MapKeys) {
            const auto& fa = ast_.nodes[n.a];
            MirRvalue rv;
            rv.kind = MirRvalueKind::MapKeys;
            rv.a = lower_expr(fa.a);
            rv.type_id = rc.result_type;
            LocalId tmp = new_temp(rc.result_type);
            MirStmt st;
            st.kind = MirStmtKind::Assign;
            st.lhs = {tmp, {}};
            st.rhs = std::move(rv);
            emit_stmt(std::move(st));
            int ldepth = loop_stack_.empty() ? 0 : loop_stack_.back().depth;
            active_cleanups_.push_back({CleanupKind::Vec, tmp, ldepth, block_depth_});
            handle_origin_[tmp] = tmp;
            return MirOperand::copy({tmp, {}}, rc.result_type);
        }

        // Direct call terminator
        const auto& sig = sem_.functions[rc.target_id];
        std::vector<MirOperand> args;
        if (sig.is_method) {
            const auto& fa = ast_.nodes[n.a];
            if (sig.param_modes[0] == ParamMode::Inout) args.push_back(addr_of_expr(fa.a));
            else args.push_back(lower_expr(fa.a));
            for (uint32_t i = 0; i < n.list_len; ++i) {
                NodeId raw = ast_.node_ids[n.list_start + i];
                NodeId inner = (ast_.nodes[raw].kind == NodeKind::ModeArg) ? ast_.nodes[raw].a : raw;
                if (sig.param_modes[i + 1] == ParamMode::Inout) args.push_back(addr_of_expr(inner));
                else args.push_back(lower_expr(inner));
            }
        } else {
            for (uint32_t i = 0; i < n.list_len; ++i) {
                NodeId raw = ast_.node_ids[n.list_start + i];
                const auto& an = ast_.nodes[raw];
                NodeId inner = (an.kind == NodeKind::ModeArg) ? an.a : raw;
                bool is_inout = (an.kind == NodeKind::ModeArg && an.mode == ParamMode::Inout) ||
                                (i < sig.param_modes.size() && sig.param_modes[i] == ParamMode::Inout);
                if (is_inout) args.push_back(addr_of_expr(inner));
                else args.push_back(lower_expr(inner));
            }
        }

        BlockId next_bb = fn_.add_block();
        bool has_dest = (sig.ret_type != sem_.unit_type());
        LocalId dest = has_dest ? new_temp(sig.ret_type) : kInvalidMirId;

        MirTerminator term;
        term.kind = MirTermKind::Call;
        term.fn_idx = rc.target_id;
        term.args = std::move(args);
        term.has_call_dest = has_dest;
        if (has_dest) term.call_dest = {dest, {}};
        term.target = next_bb;
        fn_.blocks[cur_bb_].term = term;

        cur_bb_ = next_bb;
        return has_dest ? read_place({dest, {}}, sig.ret_type) : make_unit_const();
    }

    MirOperand lower_pattern_cond(PatternId pid, LocalId scrut_local, TypeId scrut_t, const std::vector<MirProjection>& path) {
        const auto& p = ast_.patterns[pid];
        const auto& sti = sem_.types[scrut_t];
        auto make_bool = [&](bool v) {
            MirConst c;
            c.kind = MirConstKind::Bool;
            c.type_id = sem_.bool_type();
            c.bool_val = v;
            return MirOperand::cval(c);
        };
        auto cur_place = [&]() -> MirPlace {
            MirPlace pl;
            pl.local = scrut_local;
            pl.proj = path;
            return pl;
        };

        switch (p.kind) {
            case PatternKind::Wildcard:
            case PatternKind::Ident:
                return make_bool(true);
            case PatternKind::IntLit: {
                MirConst c;
                c.kind = MirConstKind::Int;
                c.type_id = scrut_t;
                c.text = strip_underscores(src_.slice(p.span));
                try { c.int_val = std::stoll(c.text, nullptr, 0); } catch (...) { c.int_val = 0; }
                MirRvalue rv;
                rv.kind = MirRvalueKind::Binary;
                rv.bin_op = BinOp::Eq;
                rv.a = read_place(cur_place(), scrut_t);
                rv.b = MirOperand::cval(c);
                rv.type_id = sem_.bool_type();
                return assign_to_temp(std::move(rv), sem_.bool_type());
            }
            case PatternKind::BoolLit: {
                MirRvalue rv;
                rv.kind = MirRvalueKind::Binary;
                rv.bin_op = BinOp::Eq;
                rv.a = read_place(cur_place(), scrut_t);
                rv.b = make_bool(p.bool_val);
                rv.type_id = sem_.bool_type();
                return assign_to_temp(std::move(rv), sem_.bool_type());
            }
            case PatternKind::CharLit: {
                MirConst c;
                c.kind = MirConstKind::Char;
                c.type_id = scrut_t;
                c.text = std::string(src_.slice(p.span));
                c.int_val = decode_char_literal(c.text);
                MirRvalue rv;
                rv.kind = MirRvalueKind::Binary;
                rv.bin_op = BinOp::Eq;
                rv.a = read_place(cur_place(), scrut_t);
                rv.b = MirOperand::cval(c);
                rv.type_id = sem_.bool_type();
                return assign_to_temp(std::move(rv), sem_.bool_type());
            }
            case PatternKind::StringLit: {
                MirConst c;
                c.kind = MirConstKind::Str;
                c.type_id = sem_.str_type();
                c.text = std::string(src_.slice(p.span));
                MirRvalue rv;
                rv.kind = MirRvalueKind::Binary;
                rv.bin_op = BinOp::Eq;
                rv.a = read_place(cur_place(), scrut_t);
                rv.b = MirOperand::cval(c);
                rv.type_id = sem_.bool_type();
                return assign_to_temp(std::move(rv), sem_.bool_type());
            }
            case PatternKind::Variant: {
                std::string bname(src_.slice(p.base_name));
                MirOperand tag_ok = make_bool(false);
                std::vector<MirProjection> sub_path = path;
                TypeId sub_t = 0;

                if (sti.kind == TypeKind::Option) {
                    MirRvalue irv;
                    irv.kind = MirRvalueKind::OptionIsSome;
                    irv.a = read_place(cur_place(), scrut_t);
                    irv.type_id = sem_.bool_type();
                    tag_ok = assign_to_temp(std::move(irv), sem_.bool_type());
                    if (bname != "Some") {
                        MirRvalue nrv;
                        nrv.kind = MirRvalueKind::Unary;
                        nrv.un_op = UnOp::Not;
                        nrv.a = std::move(tag_ok);
                        nrv.type_id = sem_.bool_type();
                        tag_ok = assign_to_temp(std::move(nrv), sem_.bool_type());
                    } else {
                        sub_path.push_back({MirProjection::Kind::OptionValue, "", sti.elem_type});
                        sub_t = sti.elem_type;
                    }
                } else if (sti.kind == TypeKind::Result) {
                    MirRvalue irv;
                    irv.kind = MirRvalueKind::ResultIsOk;
                    irv.a = read_place(cur_place(), scrut_t);
                    irv.type_id = sem_.bool_type();
                    tag_ok = assign_to_temp(std::move(irv), sem_.bool_type());
                    if (bname != "Ok") {
                        MirRvalue nrv;
                        nrv.kind = MirRvalueKind::Unary;
                        nrv.un_op = UnOp::Not;
                        nrv.a = std::move(tag_ok);
                        nrv.type_id = sem_.bool_type();
                        tag_ok = assign_to_temp(std::move(nrv), sem_.bool_type());
                        sub_path.push_back({MirProjection::Kind::ResultErr, "", sti.err_type});
                        sub_t = sti.err_type;
                    } else {
                        sub_path.push_back({MirProjection::Kind::ResultOk, "", sti.elem_type});
                        sub_t = sti.elem_type;
                    }
                } else if (sti.kind == TypeKind::Enum) {
                    auto vit = meta().pat_variants.find(pid);
                    if (vit != meta().pat_variants.end()) {
                        const auto& en = sem_.enums[vit->second.enum_idx];
                        const auto& v = en.variants[vit->second.variant_idx];
                        MirOperand tag_op;
                        if (en.has_payload) {
                            MirRvalue drv;
                            drv.kind = MirRvalueKind::EnumTag;
                            drv.a = read_place(cur_place(), scrut_t);
                            drv.type_id = sem_.i32_type();
                            tag_op = assign_to_temp(std::move(drv), sem_.i32_type());
                        } else {
                            tag_op = read_place(cur_place(), scrut_t);
                        }
                        MirConst tc;
                        tc.kind = MirConstKind::EnumUnitTag;
                        tc.type_id = en.type_id;
                        tc.enum_idx = vit->second.enum_idx;
                        tc.variant_idx = vit->second.variant_idx;
                        MirRvalue eq;
                        eq.kind = MirRvalueKind::Binary;
                        eq.bin_op = BinOp::Eq;
                        eq.a = std::move(tag_op);
                        eq.b = MirOperand::cval(tc);
                        eq.type_id = sem_.bool_type();
                        tag_ok = assign_to_temp(std::move(eq), sem_.bool_type());
                        if (en.has_payload && v.payload_type != kInvalidId) {
                            sub_path.push_back({MirProjection::Kind::EnumPayload, "v_" + v.name, v.payload_type});
                            sub_t = v.payload_type;
                        }
                    }
                }

                if (p.inner != kInvalidId && sub_t != 0 &&
                    ast_.patterns[p.inner].kind != PatternKind::Wildcard &&
                    ast_.patterns[p.inner].kind != PatternKind::Ident) {
                    LocalId combined = new_temp(sem_.bool_type());
                    BlockId sub_bb = fn_.add_block();
                    BlockId fail_bb = fn_.add_block();
                    BlockId done_bb = fn_.add_block();
                    set_branch(cur_bb_, std::move(tag_ok), sub_bb, fail_bb);

                    cur_bb_ = sub_bb;
                    MirOperand sub_ok = lower_pattern_cond(p.inner, scrut_local, sub_t, sub_path);
                    MirStmt st1;
                    st1.kind = MirStmtKind::Assign;
                    st1.lhs = {combined, {}};
                    st1.rhs.kind = MirRvalueKind::Use;
                    st1.rhs.a = std::move(sub_ok);
                    st1.rhs.type_id = sem_.bool_type();
                    emit_stmt(std::move(st1));
                    set_goto(cur_bb_, done_bb);

                    cur_bb_ = fail_bb;
                    MirStmt st2;
                    st2.kind = MirStmtKind::Assign;
                    st2.lhs = {combined, {}};
                    st2.rhs.kind = MirRvalueKind::Use;
                    st2.rhs.a = make_bool(false);
                    st2.rhs.type_id = sem_.bool_type();
                    emit_stmt(std::move(st2));
                    set_goto(cur_bb_, done_bb);

                    cur_bb_ = done_bb;
                    return MirOperand::copy({combined, {}}, sem_.bool_type());
                }
                return tag_ok;
            }
            case PatternKind::Or: {
                if (p.list_len == 0) return make_bool(false);
                LocalId res = new_temp(sem_.bool_type());
                BlockId hit_bb = fn_.add_block();
                BlockId miss_bb = fn_.add_block();
                BlockId done_bb = fn_.add_block();
                for (uint32_t i = 0; i < p.list_len; ++i) {
                    MirOperand c = lower_pattern_cond(ast_.pattern_ids[p.list_start + i], scrut_local, scrut_t, path);
                    BlockId next_bb = (i + 1 == p.list_len) ? miss_bb : fn_.add_block();
                    set_branch(cur_bb_, std::move(c), hit_bb, next_bb);
                    if (i + 1 != p.list_len) cur_bb_ = next_bb;
                }
                cur_bb_ = hit_bb;
                MirStmt st1;
                st1.kind = MirStmtKind::Assign;
                st1.lhs = {res, {}};
                st1.rhs.kind = MirRvalueKind::Use;
                st1.rhs.a = make_bool(true);
                st1.rhs.type_id = sem_.bool_type();
                emit_stmt(std::move(st1));
                set_goto(cur_bb_, done_bb);

                cur_bb_ = miss_bb;
                MirStmt st2;
                st2.kind = MirStmtKind::Assign;
                st2.lhs = {res, {}};
                st2.rhs.kind = MirRvalueKind::Use;
                st2.rhs.a = make_bool(false);
                st2.rhs.type_id = sem_.bool_type();
                emit_stmt(std::move(st2));
                set_goto(cur_bb_, done_bb);

                cur_bb_ = done_bb;
                return MirOperand::copy({res, {}}, sem_.bool_type());
            }
        }
        return make_bool(false);
    }

    void bind_pattern(PatternId pid, LocalId scrut_local, TypeId scrut_t, const std::vector<MirProjection>& path) {
        const auto& p = ast_.patterns[pid];
        const auto& sti = sem_.types[scrut_t];
        if (p.kind == PatternKind::Ident) {
            std::string bname(src_.slice(p.base_name));
            LocalId lid = fn_.add_local(bname, scrut_t, false, false, false, false);
            var_stacks_.back()[bname] = lid;
            MirPlace src_p;
            src_p.local = scrut_local;
            src_p.proj = path;
            MirStmt st;
            st.kind = MirStmtKind::Assign;
            st.lhs = {lid, {}};
            st.rhs.kind = MirRvalueKind::Use;
            st.rhs.a = read_place(src_p, scrut_t);
            st.rhs.type_id = scrut_t;
            emit_stmt(std::move(st));
        } else if (p.kind == PatternKind::Variant && p.inner != kInvalidId) {
            std::string bname(src_.slice(p.base_name));
            std::vector<MirProjection> sub = path;
            if (sti.kind == TypeKind::Option && bname == "Some" && sti.elem_type != sem_.unit_type()) {
                sub.push_back({MirProjection::Kind::OptionValue, "", sti.elem_type});
                bind_pattern(p.inner, scrut_local, sti.elem_type, sub);
            } else if (sti.kind == TypeKind::Result && bname == "Ok" && sti.elem_type != sem_.unit_type()) {
                sub.push_back({MirProjection::Kind::ResultOk, "", sti.elem_type});
                bind_pattern(p.inner, scrut_local, sti.elem_type, sub);
            } else if (sti.kind == TypeKind::Result && bname == "Err" && sti.err_type != sem_.unit_type()) {
                sub.push_back({MirProjection::Kind::ResultErr, "", sti.err_type});
                bind_pattern(p.inner, scrut_local, sti.err_type, sub);
            } else if (sti.kind == TypeKind::Enum) {
                auto vit = meta().pat_variants.find(pid);
                if (vit != meta().pat_variants.end()) {
                    const auto& en = sem_.enums[vit->second.enum_idx];
                    const auto& v = en.variants[vit->second.variant_idx];
                    if (v.payload_type != kInvalidId && v.payload_type != sem_.unit_type()) {
                        sub.push_back({MirProjection::Kind::EnumPayload, "v_" + v.name, v.payload_type});
                        bind_pattern(p.inner, scrut_local, v.payload_type, sub);
                    }
                }
            }
        }
    }

    MirOperand lower_match(NodeId id, TypeId res_t) {
        const auto& n = ast_.nodes[id];
        TypeId scrut_t = node_type(n.a);
        MirOperand sv = lower_expr(n.a);
        LocalId scrut_local = new_temp(scrut_t);
        MirStmt sst;
        sst.kind = MirStmtKind::Assign;
        sst.lhs = {scrut_local, {}};
        sst.rhs.kind = MirRvalueKind::Use;
        sst.rhs.a = std::move(sv);
        sst.rhs.type_id = scrut_t;
        emit_stmt(std::move(sst));

        bool has_val = (res_t != 0 && res_t != sem_.unit_type());
        LocalId dest = has_val ? new_temp(res_t) : kInvalidMirId;
        BlockId join_bb = fn_.add_block();
        bool has_dest_cleanup = false;
        CleanupKind dest_cleanup_kind = CleanupKind::String;

        for (uint32_t i = 0; i < n.list_len; ++i) {
            const auto& arm = ast_.match_arms[n.list_start + i];
            BlockId next_arm_bb = (i + 1 == n.list_len) ? join_bb : fn_.add_block();
            BlockId bind_bb = fn_.add_block();

            MirOperand cond = lower_pattern_cond(arm.pattern, scrut_local, scrut_t, {});
            set_branch(cur_bb_, std::move(cond), bind_bb, next_arm_bb);

            cur_bb_ = bind_bb;
            var_stacks_.emplace_back();
            bind_pattern(arm.pattern, scrut_local, scrut_t, {});
            if (arm.guard != kInvalidId) {
                BlockId body_bb = fn_.add_block();
                MirOperand g = lower_expr(arm.guard);
                set_branch(cur_bb_, std::move(g), body_bb, next_arm_bb);
                cur_bb_ = body_bb;
            }

            const size_t cleanup_mark = active_cleanups_.size();
            LocalId result_local = kInvalidMirId;
            const auto note_result = [&](const MirOperand& op) {
                if ((op.kind == MirOperandKind::Copy || op.kind == MirOperandKind::Move) &&
                    op.place.is_bare_local()) {
                    result_local = op.place.local;
                }
            };
            const auto& body = ast_.nodes[arm.body];
            if (body.kind == NodeKind::Block) {
                for (uint32_t bi = 0; bi < body.list_len; ++bi) {
                    if (is_terminated(cur_bb_)) break;
                    NodeId sid = ast_.node_ids[body.list_start + bi];
                    if (has_val && bi + 1 == body.list_len && ast_.nodes[sid].kind == NodeKind::ExprStmt) {
                        MirOperand v = lower_expr(ast_.nodes[sid].a);
                        note_result(v);
                        MirStmt astmt;
                        astmt.kind = MirStmtKind::Assign;
                        astmt.lhs = {dest, {}};
                        astmt.rhs.kind = MirRvalueKind::Use;
                        astmt.rhs.a = std::move(v);
                        astmt.rhs.type_id = res_t;
                        emit_stmt(std::move(astmt));
                    } else {
                        lower_stmt(sid);
                    }
                }
                if (!is_terminated(cur_bb_)) emit_drops_after(arm.body);
            } else {
                MirOperand v = lower_expr(arm.body);
                note_result(v);
                if (has_val && !is_terminated(cur_bb_)) {
                    MirStmt astmt;
                    astmt.kind = MirStmtKind::Assign;
                    astmt.lhs = {dest, {}};
                    astmt.rhs.kind = MirRvalueKind::Use;
                    astmt.rhs.a = std::move(v);
                    astmt.rhs.type_id = res_t;
                    emit_stmt(std::move(astmt));
                }
            }
            if (!is_terminated(cur_bb_)) {
                for (size_t ci = cleanup_mark; ci < active_cleanups_.size(); ++ci) {
                    const CleanupEntry& e = active_cleanups_[ci];
                    bool is_result_cleanup = false;
                    if (has_val && result_local != kInvalidMirId) {
                        LocalId origin = result_local;
                        auto oit = handle_origin_.find(origin);
                        if (oit != handle_origin_.end()) origin = oit->second;
                        if (e.local == result_local || e.local == origin) {
                            is_result_cleanup = true;
                        }
                    }
                    if (is_result_cleanup) {
                        if (!has_dest_cleanup) {
                            has_dest_cleanup = true;
                            dest_cleanup_kind = e.kind;
                        }
                    } else {
                        emit_cleanup_entry(e);
                    }
                }
            }
            active_cleanups_.resize(cleanup_mark);
            var_stacks_.pop_back();
            if (!is_terminated(cur_bb_)) set_goto(cur_bb_, join_bb);
            cur_bb_ = next_arm_bb;
        }

        cur_bb_ = join_bb;
        if (has_val && has_dest_cleanup) {
            int ldepth = loop_stack_.empty() ? 0 : loop_stack_.back().depth;
            active_cleanups_.push_back({dest_cleanup_kind, dest, ldepth, block_depth_});
            handle_origin_[dest] = dest;
        }
        return has_val ? read_place({dest, {}}, res_t) : make_unit_const();
    }
};

} // namespace

MirProgram lower_to_mir(const SourceFile& src,
                        const AstArena& ast,
                        const SemanticInfo& sem,
                        bool direct_awaits) {
    MirProgram prog;
    prog.uses_concurrency = sem.uses_concurrency;
    // Protocol runtimes are emitted only when reachable code actually uses them;
    // importing a stdlib module such as std.http must not force OpenSSL headers.
    prog.uses_sockets = false;
    prog.uses_tls = false;
    prog.source_path = src.path;
    prog.line_starts = src.line_starts;

    // Compute reachable concrete functions from `main` (including implicit Drop::drop impls).
    std::unordered_set<uint32_t> reachable;
    auto mit = sem.fn_by_name.find("main");
    if (mit != sem.fn_by_name.end()) {
        prog.entry_fn_idx = mit->second;
        std::vector<uint32_t> work = {mit->second};
        reachable.insert(mit->second);
        // Element types held in Vec/Map containers need their Drop impl kept even
        // when no binding of that type appears in the function.
        auto mark_elem_drop = [&](auto&& self, TypeId et) -> void {
            if (et == 0 || et >= sem.types.size()) return;
            const auto& eti = sem.types[et];
            if (eti.kind == TypeKind::Vec) {
                self(self, eti.elem_type);
                return;
            }
            if (eti.kind == TypeKind::Map) {
                self(self, eti.key_type);
                self(self, eti.elem_type);
                return;
            }
            uint32_t drop_fi = sem.lookup_drop(et);
            if (drop_fi != kInvalidId && drop_fi < sem.functions.size() && reachable.insert(drop_fi).second) {
                work.push_back(drop_fi);
            }
        };
        while (!work.empty()) {
            uint32_t fi = work.back();
            work.pop_back();
            for (const auto& [nid, rc] : sem.functions[fi].meta.calls) {
                (void)nid;
                if (rc.kind == CallKind::NormalFn && rc.target_id < sem.functions.size()) {
                    if (reachable.insert(rc.target_id).second) work.push_back(rc.target_id);
                }
            }
            for (uint32_t ref : sem.functions[fi].meta.fn_refs) {
                if (ref < sem.functions.size() && reachable.insert(ref).second) work.push_back(ref);
            }
            for (const auto& [nid, tid] : sem.functions[fi].meta.node_types) {
                auto k = ast.nodes[nid].kind;
                if (k == NodeKind::LetStmt || k == NodeKind::VarStmt) {
                    uint32_t drop_fi = sem.lookup_drop(tid);
                    if (drop_fi != kInvalidId && drop_fi < sem.functions.size()) {
                        if (reachable.insert(drop_fi).second) work.push_back(drop_fi);
                    }
                }
                if (tid != 0 && tid < sem.types.size()) {
                    const auto& nti = sem.types[tid];
                    if (nti.kind == TypeKind::Vec) mark_elem_drop(mark_elem_drop, nti.elem_type);
                    else if (nti.kind == TypeKind::Map) {
                        mark_elem_drop(mark_elem_drop, nti.key_type);
                        mark_elem_drop(mark_elem_drop, nti.elem_type);
                    }
                }
            }
            for (size_t pi = 0; pi < sem.functions[fi].param_types.size(); ++pi) {
                if (sem.functions[fi].param_modes[pi] == ParamMode::Move) {
                    uint32_t drop_fi = sem.lookup_drop(sem.functions[fi].param_types[pi]);
                    if (drop_fi != kInvalidId && drop_fi < sem.functions.size()) {
                        if (reachable.insert(drop_fi).second) work.push_back(drop_fi);
                    }
                }
            }
        }
    } else {
        for (uint32_t fi = 0; fi < static_cast<uint32_t>(sem.functions.size()); ++fi) {
            if (!sem.functions[fi].is_comptime) reachable.insert(fi);
        }
    }

    for (uint32_t fi = 0; fi < static_cast<uint32_t>(sem.functions.size()); ++fi) {
        if (!reachable.count(fi)) continue;
        FnLowerer fl(src, ast, sem, fi, direct_awaits);
        prog.functions.push_back(fl.run());
    }

    for (const auto& fn : prog.functions) {
        for (const auto& bb : fn.blocks) {
            for (const auto& st : bb.stmts) {
                switch (st.kind) {
                    case MirStmtKind::TcpClose:
                    case MirStmtKind::TcpFree:
                    case MirStmtKind::TcpListenerClose:
                    case MirStmtKind::TcpListenerFree:
                    case MirStmtKind::UdpClose:
                    case MirStmtKind::UdpFree:
                        prog.uses_sockets = true;
                        break;
                    case MirStmtKind::TlsClose:
                    case MirStmtKind::TlsFree:
                    case MirStmtKind::TlsListenerClose:
                    case MirStmtKind::TlsListenerFree:
                        prog.uses_tls = true;
                        break;
                    default:
                        break;
                }
                switch (st.rhs.kind) {
                    case MirRvalueKind::TcpConnect:
                    case MirRvalueKind::TcpIsOpen:
                    case MirRvalueKind::TcpSend:
                    case MirRvalueKind::TcpRecv:
                    case MirRvalueKind::TcpListen:
                    case MirRvalueKind::TcpAccept:
                    case MirRvalueKind::TcpListenerPort:
                    case MirRvalueKind::TcpListenerIsOpen:
                    case MirRvalueKind::UdpBind:
                    case MirRvalueKind::UdpConnect:
                    case MirRvalueKind::UdpIsOpen:
                    case MirRvalueKind::UdpPort:
                    case MirRvalueKind::UdpSend:
                    case MirRvalueKind::UdpSendTo:
                    case MirRvalueKind::UdpRecv:
                        prog.uses_sockets = true;
                        break;
                    case MirRvalueKind::TlsConnect:
                    case MirRvalueKind::TlsConnectInsecure:
                    case MirRvalueKind::TlsIsOpen:
                    case MirRvalueKind::TlsSend:
                    case MirRvalueKind::TlsRecv:
                    case MirRvalueKind::TlsListen:
                    case MirRvalueKind::TlsListenerAccept:
                    case MirRvalueKind::TlsListenerPort:
                    case MirRvalueKind::TlsListenerIsOpen:
                        prog.uses_tls = true;
                        break;
                    default:
                        break;
                }
            }
        }
    }

    return prog;
}

} // namespace rime
