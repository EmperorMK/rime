#include "compiler/mir/analysis.hpp"

#include <iostream>
#include <string>
#include <vector>

using namespace rime;

namespace {

int g_failures = 0;

void check(bool ok, const std::string& msg) {
    if (!ok) {
        std::cerr << "FAIL: " << msg << "\n";
        ++g_failures;
    }
}

std::string ids_to_string(const std::vector<LocalId>& ids) {
    std::string out;
    for (size_t i = 0; i < ids.size(); ++i) {
        if (i > 0) out += ", ";
        out += std::to_string(ids[i]);
    }
    return out;
}

void check_set(const LocalBitSet& set, std::vector<LocalId> expected, const std::string& name) {
    std::vector<LocalId> actual = set.values();
    if (actual != expected) {
        std::cerr << "FAIL: " << name << " expected [" << ids_to_string(expected)
                  << "] got [" << ids_to_string(actual) << "]\n";
        ++g_failures;
    }
}

void check_ids(const std::vector<BlockId>& actual, std::vector<BlockId> expected, const std::string& name) {
    if (actual != expected) {
        std::cerr << "FAIL: " << name << " expected [" << ids_to_string(expected)
                  << "] got [" << ids_to_string(actual) << "]\n";
        ++g_failures;
    }
}

MirOperand op_copy(LocalId id) {
    MirPlace p;
    p.local = id;
    return MirOperand::copy(p, 1);
}

MirOperand op_move(LocalId id) {
    MirPlace p;
    p.local = id;
    return MirOperand::move_op(p, 1);
}

MirOperand op_addr(LocalId id) {
    MirPlace p;
    p.local = id;
    return MirOperand::addr(p, 1);
}

MirOperand const_int(int64_t v) {
    MirConst c;
    c.kind = MirConstKind::Int;
    c.type_id = 1;
    c.int_val = v;
    return MirOperand::cval(c);
}

void test_local_bitset() {
    LocalBitSet s(70);
    s.set(0);
    s.set(63);
    s.set(64);
    s.set(69);
    check(s.count() == 4, "bitset count");
    check_set(s, {0, 63, 64, 69}, "bitset values");
    check(s.test(0) && !s.test(1) && s.test(69), "bitset test");
    check(s.any(), "bitset any");

    LocalBitSet t(70);
    t.set(64);
    t.set(65);
    LocalBitSet u = s;
    u.subtract(t);
    check_set(u, {0, 63, 69}, "bitset subtract");
    LocalBitSet v = u;
    v.or_with(t);
    check_set(v, {0, 63, 64, 65, 69}, "bitset or_with");
    check(LocalBitSet(3) == LocalBitSet(3), "bitset empty equality");

    LocalBitSet grow;
    grow.set(65);
    check(grow.size() == 66 && grow.test(65), "bitset auto-grow");
    grow.clear(65);
    check(!grow.test(65), "bitset clear");
}

void test_straight_line() {
    MirFn fn;
    LocalId p = fn.add_local("p", 1);
    LocalId x = fn.add_local("x", 1);
    LocalId y = fn.add_local("y", 1);
    BlockId b = fn.add_block();
    fn.entry = b;

    MirStmt s0;
    s0.kind = MirStmtKind::Assign;
    s0.lhs.local = x;
    s0.rhs.kind = MirRvalueKind::Use;
    s0.rhs.a = op_copy(p);
    MirStmt s1;
    s1.kind = MirStmtKind::Assign;
    s1.lhs.local = y;
    s1.rhs.kind = MirRvalueKind::Binary;
    s1.rhs.a = op_copy(x);
    s1.rhs.b = const_int(2);
    fn.blocks[b].stmts.push_back(std::move(s0));
    fn.blocks[b].stmts.push_back(std::move(s1));
    fn.blocks[b].term.kind = MirTermKind::Return;
    fn.blocks[b].term.has_ret_val = true;
    fn.blocks[b].term.ret_val = op_copy(y);

    MirFnAnalysis a = analyze_mir(fn);
    check(a.local_count == 3, "straight local_count");
    check_set(a.blocks[b].uses, {p}, "straight block uses");
    check_set(a.blocks[b].defs, {x, y}, "straight block defs");
    check_set(a.blocks[b].live_in, {p}, "straight live_in");
    check_set(a.blocks[b].live_out, {}, "straight live_out");
    check_set(a.blocks[b].stmts[0].live_before, {p}, "straight stmt0 live_before");
    check_set(a.blocks[b].stmts[0].live_after, {x}, "straight stmt0 live_after");
    check_set(a.blocks[b].stmts[1].live_before, {x}, "straight stmt1 live_before");
    check_set(a.blocks[b].stmts[1].live_after, {y}, "straight stmt1 live_after");
    check_set(a.blocks[b].term.live_before, {y}, "straight term live_before");
    check_set(a.blocks[b].term.live_after, {}, "straight term live_after");
    check(a.calls.empty(), "straight has no calls");
    check(!a.address_taken.any(), "straight has no address-taken locals");
}

void test_loop_and_unreachable() {
    MirFn fn;
    LocalId x = fn.add_local("x", 1);
    LocalId cond = fn.add_local("cond", 1);
    LocalId z = fn.add_local("z", 1);
    BlockId b0 = fn.add_block();
    BlockId b1 = fn.add_block();
    BlockId b2 = fn.add_block();
    BlockId b3 = fn.add_block();
    BlockId b4 = fn.add_block();
    BlockId b5 = fn.add_block();
    fn.entry = b0;

    {
        MirStmt st;
        st.kind = MirStmtKind::Assign;
        st.lhs.local = x;
        st.rhs.kind = MirRvalueKind::Use;
        st.rhs.a = const_int(1);
        fn.blocks[b0].stmts.push_back(std::move(st));
        fn.blocks[b0].term.kind = MirTermKind::Goto;
        fn.blocks[b0].term.target = b1;
    }
    {
        MirStmt st;
        st.kind = MirStmtKind::Assign;
        st.lhs.local = cond;
        st.rhs.kind = MirRvalueKind::Binary;
        st.rhs.a = op_copy(x);
        st.rhs.b = const_int(10);
        fn.blocks[b1].stmts.push_back(std::move(st));
        fn.blocks[b1].term.kind = MirTermKind::Branch;
        fn.blocks[b1].term.cond = op_copy(cond);
        fn.blocks[b1].term.target = b2;
        fn.blocks[b1].term.else_target = b3;
    }
    {
        MirStmt st;
        st.kind = MirStmtKind::Assign;
        st.lhs.local = x;
        st.rhs.kind = MirRvalueKind::Binary;
        st.rhs.a = op_copy(x);
        st.rhs.b = const_int(1);
        fn.blocks[b2].stmts.push_back(std::move(st));
        fn.blocks[b2].term.kind = MirTermKind::Goto;
        fn.blocks[b2].term.target = b1;
    }
    {
        fn.blocks[b3].term.kind = MirTermKind::Return;
        fn.blocks[b3].term.has_ret_val = true;
        fn.blocks[b3].term.ret_val = op_copy(x);
    }
    {
        // Alive but unreachable block; its liveness must not leak into entry.
        fn.blocks[b4].term.kind = MirTermKind::Return;
        fn.blocks[b4].term.has_ret_val = true;
        fn.blocks[b4].term.ret_val = op_copy(z);
    }
    {
        // Explicitly dead block; analysis leaves it empty.
        fn.blocks[b5].alive = false;
        MirStmt st;
        st.kind = MirStmtKind::Drop;
        st.local = z;
        fn.blocks[b5].stmts.push_back(std::move(st));
    }

    MirFnAnalysis a = analyze_mir(fn);
    check_ids(a.blocks[b1].successors, {b2, b3}, "loop b1 successors");
    check_ids(a.blocks[b1].predecessors, {b0, b2}, "loop b1 predecessors");
    check_ids(a.blocks[b2].predecessors, {b1}, "loop b2 predecessors");
    check_ids(a.blocks[b3].predecessors, {b1}, "loop b3 predecessors");

    check_set(a.blocks[b0].uses, {}, "loop b0 uses");
    check_set(a.blocks[b0].live_in, {}, "loop b0 live_in");
    check_set(a.blocks[b0].live_out, {x}, "loop b0 live_out");
    check_set(a.blocks[b1].uses, {x}, "loop b1 uses");
    check_set(a.blocks[b1].defs, {cond}, "loop b1 defs");
    check_set(a.blocks[b1].live_in, {x}, "loop b1 live_in");
    check_set(a.blocks[b1].live_out, {x}, "loop b1 live_out");
    check_set(a.blocks[b2].live_in, {x}, "loop b2 live_in");
    check_set(a.blocks[b2].live_out, {x}, "loop b2 live_out");
    check_set(a.blocks[b3].live_in, {x}, "loop b3 live_in");
    check_set(a.blocks[b4].live_in, {z}, "unreachable b4 live_in");
    check(!a.blocks[b0].live_in.test(z), "unreachable b4 does not affect b0");
    check(a.blocks[b5].live_in.count() == 0 && a.blocks[b5].successors.empty(),
          "dead block is left empty");
}

void test_move_copy_and_call() {
    MirFn fn;
    LocalId arg = fn.add_local("arg", 1);
    LocalId tmp = fn.add_local("tmp", 1);
    LocalId moved = fn.add_local("moved", 1);
    LocalId result = fn.add_local("result", 1);
    BlockId b0 = fn.add_block();
    BlockId b1 = fn.add_block();
    fn.entry = b0;

    MirStmt s0;
    s0.kind = MirStmtKind::Assign;
    s0.lhs.local = tmp;
    s0.rhs.kind = MirRvalueKind::Use;
    s0.rhs.a = op_copy(arg);
    MirStmt s1;
    s1.kind = MirStmtKind::Assign;
    s1.lhs.local = moved;
    s1.rhs.kind = MirRvalueKind::Use;
    s1.rhs.a = op_move(tmp);
    fn.blocks[b0].stmts.push_back(std::move(s0));
    fn.blocks[b0].stmts.push_back(std::move(s1));
    fn.blocks[b0].term.kind = MirTermKind::Call;
    fn.blocks[b0].term.fn_idx = 42;
    fn.blocks[b0].term.args.push_back(op_copy(moved));
    fn.blocks[b0].term.has_call_dest = true;
    fn.blocks[b0].term.call_dest.local = result;
    fn.blocks[b0].term.target = b1;

    fn.blocks[b1].term.kind = MirTermKind::Return;
    fn.blocks[b1].term.has_ret_val = true;
    fn.blocks[b1].term.ret_val = op_copy(result);

    MirFnAnalysis a = analyze_mir(fn);
    check_set(a.blocks[b0].uses, {arg}, "call block uses");
    check_set(a.blocks[b0].defs, {tmp, moved, result}, "call block defs");
    check_set(a.blocks[b0].live_in, {arg}, "call block live_in");
    check_set(a.blocks[b0].live_out, {result}, "call block live_out");
    check_set(a.blocks[b0].stmts[0].uses, {arg}, "copy stmt uses");
    check_set(a.blocks[b0].stmts[1].uses, {tmp}, "move stmt uses");
    check_set(a.blocks[b0].term.uses, {moved}, "call term uses");
    check_set(a.blocks[b0].term.defs, {result}, "call term defs");
    check_set(a.blocks[b0].term.live_before, {moved}, "call term live_before");
    check_set(a.blocks[b0].term.live_after, {result}, "call term live_after");
    check(a.calls.size() == 1, "one call liveness entry");
    if (a.calls.size() == 1) {
        check(a.calls[0].block == b0 && a.calls[0].statement_index == 2 &&
                  a.calls[0].is_terminator,
              "call liveness location");
        check_set(a.calls[0].live_before, {moved}, "call liveness live_before");
        check_set(a.calls[0].live_after, {result}, "call liveness live_after");
    }
}

void test_address_taken_call() {
    MirFn fn;
    LocalId x = fn.add_local("x", 1);
    LocalId r = fn.add_local("r", 1);
    BlockId b0 = fn.add_block();
    BlockId b1 = fn.add_block();
    fn.entry = b0;

    fn.blocks[b0].term.kind = MirTermKind::Call;
    fn.blocks[b0].term.fn_idx = 7;
    fn.blocks[b0].term.args.push_back(op_addr(x));
    fn.blocks[b0].term.has_call_dest = true;
    fn.blocks[b0].term.call_dest.local = r;
    fn.blocks[b0].term.target = b1;
    fn.blocks[b1].term.kind = MirTermKind::Return;
    fn.blocks[b1].term.has_ret_val = true;
    fn.blocks[b1].term.ret_val = op_copy(r);

    MirFnAnalysis a = analyze_mir(fn);
    check(a.address_taken.test(x), "AddrOf marks x address-taken");
    check(!a.address_taken.test(r), "call result is not address-taken");
    check_set(a.blocks[b0].term.uses, {x}, "AddrOf call uses x");
    check_set(a.blocks[b0].term.defs, {x, r}, "AddrOf call defs x and r");
    check_set(a.blocks[b0].term.live_before, {x}, "AddrOf call live_before");
    check_set(a.blocks[b0].term.live_after, {r}, "AddrOf call live_after");
    check(a.calls.size() == 1, "AddrOf call has liveness entry");
}

void test_projection_drop_spawn() {
    MirFn fn;
    LocalId obj = fn.add_local("obj", 1);
    LocalId val = fn.add_local("val", 1);
    LocalId dropped = fn.add_local("dropped", 1);
    LocalId scope = fn.add_local("scope", 1);
    LocalId task = fn.add_local("task", 1);
    LocalId cap = fn.add_local("cap", 1);
    BlockId b = fn.add_block();
    fn.entry = b;

    MirStmt s0;
    s0.kind = MirStmtKind::Assign;
    s0.lhs.local = obj;
    s0.lhs.proj.push_back({MirProjection::Kind::Field, "field", 1, 1});
    s0.rhs.kind = MirRvalueKind::Use;
    s0.rhs.a = op_copy(val);
    fn.blocks[b].stmts.push_back(std::move(s0));

    MirStmt s1;
    s1.kind = MirStmtKind::Print;
    s1.op = op_copy(obj);
    fn.blocks[b].stmts.push_back(std::move(s1));

    MirStmt s2;
    s2.kind = MirStmtKind::Drop;
    s2.local = dropped;
    fn.blocks[b].stmts.push_back(std::move(s2));

    MirStmt s3;
    s3.kind = MirStmtKind::ScopeFree;
    s3.local = scope;
    fn.blocks[b].stmts.push_back(std::move(s3));

    MirStmt s4;
    s4.kind = MirStmtKind::ScopeSpawn;
    s4.spawn_scope_local = scope;
    s4.spawn_args.push_back(op_addr(cap));
    s4.spawn_dest = task;
    fn.blocks[b].stmts.push_back(std::move(s4));

    MirFnAnalysis a = analyze_mir(fn);
    check_set(a.blocks[b].stmts[0].uses, {obj, val}, "projected assignment uses obj and val");
    check_set(a.blocks[b].stmts[0].defs, {obj}, "projected assignment defs obj");
    check_set(a.blocks[b].stmts[1].uses, {obj}, "print uses obj");
    check_set(a.blocks[b].stmts[2].uses, {dropped}, "drop uses dropped");
    check_set(a.blocks[b].stmts[3].uses, {scope}, "scope free uses scope");
    check_set(a.blocks[b].stmts[4].uses, {scope, cap}, "spawn uses scope and capture");
    check_set(a.blocks[b].stmts[4].defs, {task, cap}, "spawn defs capture addr and task");
    check(a.address_taken.test(cap), "spawn inout capture is address-taken");
    check(a.address_taken.count() == 1, "only spawn inout capture is address-taken");
    check_set(a.blocks[b].uses, {obj, val, dropped, scope, cap}, "combined block uses");
    check_set(a.blocks[b].defs, {obj, task, cap}, "combined block defs");
}

void test_atomic_container_and_fields() {
    MirFn fn;
    LocalId a = fn.add_local("a", 1);
    LocalId b = fn.add_local("b", 1);
    LocalId c = fn.add_local("c", 1);
    LocalId d = fn.add_local("d", 1);
    LocalId agg = fn.add_local("agg", 1);
    BlockId blk = fn.add_block();
    fn.entry = blk;

    MirStmt s0;
    s0.kind = MirStmtKind::AtomicStore;
    s0.rhs.a = op_copy(a);
    s0.rhs.b = op_copy(b);
    fn.blocks[blk].stmts.push_back(std::move(s0));

    MirStmt s1;
    s1.kind = MirStmtKind::StringPush;
    s1.rhs.a = op_copy(a);
    s1.rhs.b = op_copy(b);
    fn.blocks[blk].stmts.push_back(std::move(s1));

    MirStmt s2;
    s2.kind = MirStmtKind::VecPush;
    s2.rhs.a = op_copy(a);
    s2.rhs.b = op_copy(b);
    fn.blocks[blk].stmts.push_back(std::move(s2));

    MirStmt s3;
    s3.kind = MirStmtKind::MapInsert;
    s3.rhs.a = op_copy(a);
    s3.rhs.b = op_copy(b);
    s3.rhs.c = op_copy(c);
    fn.blocks[blk].stmts.push_back(std::move(s3));

    MirStmt s4;
    s4.kind = MirStmtKind::VecClear;
    s4.op = op_copy(d);
    fn.blocks[blk].stmts.push_back(std::move(s4));

    MirStmt s5;
    s5.kind = MirStmtKind::Assign;
    s5.lhs.local = agg;
    s5.rhs.kind = MirRvalueKind::StructLit;
    s5.rhs.fields.push_back({"field", op_copy(c)});
    fn.blocks[blk].stmts.push_back(std::move(s5));

    MirFnAnalysis res = analyze_mir(fn);
    check_set(res.blocks[blk].uses, {a, b, c, d}, "atomic/container/struct-lit uses");
    check_set(res.blocks[blk].defs, {agg}, "atomic/container/struct-lit defs");
    check_set(res.blocks[blk].stmts[3].uses, {a, b, c}, "map insert uses a b c");
    check_set(res.blocks[blk].stmts[4].uses, {d}, "vec clear uses d");
    check_set(res.blocks[blk].stmts[5].uses, {c}, "struct literal field uses c");
}

void test_blocking_io_detection() {
    MirProgram prog;
    check(!mir_program_uses_blocking_io(prog), "empty program has no blocking io");
    MirFn fn;
    BlockId b = fn.add_block();
    MirStmt st;
    st.kind = MirStmtKind::Assign;
    st.rhs.kind = MirRvalueKind::ChanSend;
    fn.blocks[b].stmts.push_back(st);
    prog.functions.push_back(fn);
    check(!mir_program_uses_blocking_io(prog), "channel operations are not blocking io");
    prog.functions[0].blocks[b].stmts[0].rhs.kind = MirRvalueKind::TcpAccept;
    check(mir_program_uses_blocking_io(prog), "tcp accept is blocking io");
}

} // namespace

int main() {
    test_local_bitset();
    test_straight_line();
    test_loop_and_unreachable();
    test_move_copy_and_call();
    test_address_taken_call();
    test_projection_drop_spawn();
    test_atomic_container_and_fields();
    test_blocking_io_detection();
    if (g_failures != 0) {
        std::cerr << g_failures << " MIR analysis check(s) failed\n";
        return 1;
    }
    std::cout << "MIR analysis tests passed\n";
    return 0;
}
