#pragma once

#include "compiler/ast/ast.hpp"
#include "compiler/semantic/resolver.hpp"

#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace rime {

using LocalId = uint32_t;
using BlockId = uint32_t;
static constexpr uint32_t kInvalidMirId = 0xFFFFFFFFu;

struct MirProjection {
    enum class Kind : uint8_t {
        Field,          // .f_<name>
        OptionValue,    // .value
        ResultOk,       // .data.ok
        ResultErr,      // .data.err
        EnumPayload,    // .data.v_<variant>
        Deref,          // *local (for inout param or RegionRef)
    };
    Kind kind = Kind::Field;
    std::string field_name;
    TypeId field_type = 0;
    TypeId owner_type = 0; // struct type for Field projections
};

struct MirPlace {
    LocalId local = 0;
    std::vector<MirProjection> proj;

    bool is_bare_local() const { return proj.empty(); }
};

enum class MirConstKind : uint8_t {
    Unit,
    Bool,
    Int,
    Float,
    Char,
    Str,
    CStr,
    GlobalConst,
    EnumUnitTag,
    OptionNone,
    FnAddr, // C function pointer constant; text = function c_name
};

struct MirConst {
    MirConstKind kind = MirConstKind::Unit;
    TypeId type_id = 1;
    int64_t int_val = 0;
    double float_val = 0.0;
    bool bool_val = false;
    std::string text; // raw literal text (for Str/Char/GlobalConst/EnumUnitTag)
    uint32_t enum_idx = 0;
    uint32_t variant_idx = 0;
};

enum class MirOperandKind : uint8_t {
    Copy,
    Move,
    Const,
    AddrOf, // &place (for inout calls)
};

struct MirOperand {
    MirOperandKind kind = MirOperandKind::Copy;
    MirPlace place;
    MirConst constant;
    TypeId type_id = 0;

    static MirOperand copy(MirPlace p, TypeId t) {
        MirOperand op;
        op.kind = MirOperandKind::Copy;
        op.place = std::move(p);
        op.type_id = t;
        return op;
    }
    static MirOperand move_op(MirPlace p, TypeId t) {
        MirOperand op;
        op.kind = MirOperandKind::Move;
        op.place = std::move(p);
        op.type_id = t;
        return op;
    }
    static MirOperand cval(MirConst c) {
        MirOperand op;
        op.kind = MirOperandKind::Const;
        op.type_id = c.type_id;
        op.constant = std::move(c);
        return op;
    }
    static MirOperand addr(MirPlace p, TypeId t) {
        MirOperand op;
        op.kind = MirOperandKind::AddrOf;
        op.place = std::move(p);
        op.type_id = t;
        return op;
    }
};

enum class MirRvalueKind : uint8_t {
    Use,
    Binary,
    Unary,
    Cast,
    StructLit,
    VariantCtor,
    OptionSome,
    ResultOk,
    ResultErr,
    RegionNew,
    RegionAlloc,
    RegionRead,
    OptionIsSome,
    ResultIsOk,
    EnumTag,
    ScopeNew,
    ScopeIsCancelled,
    TaskJoin,
    ChanNew,
    ChanSend,
    ChanRecv,
    AtomicNew,
    AtomicLoad,
    AtomicAdd,
    ArgsLen,
    ArgsGet,
    ArgsIndex,     // args[i] -> str (bounds-checked, aborts)
    StdinReadLine,
    StdinReadAll,
    FileOpen,
    FileIsOpen,
    FileReadLine,
    FileReadAll,
    FileWrite,
    FileSeek,         // f.seek(offset, whence) -> i64
    FileTell,         // f.tell() -> i64
    TcpConnect,
    TcpIsOpen,
    TcpSend,
    TcpRecv,
    TcpListen,
    TcpAccept,
    TcpListenerPort,
    TcpListenerIsOpen,
    UdpBind,          // udp_bind(host, port)
    UdpConnect,       // udp_connect(host, port)
    UdpIsOpen,        // s.is_open()
    UdpPort,          // s.port()
    UdpSend,          // s.send(data)
    UdpSendTo,        // s.send_to(host, port, data)
    UdpRecv,          // s.recv(max)
    TlsConnect,       // tls_connect(host, port)
    TlsConnectInsecure, // tls_connect_insecure(host, port)
    TlsIsOpen,        // t.is_open()
    TlsSend,          // t.send(data)
    TlsRecv,          // t.recv(max)
    TlsListen,        // tls_listen(host, port, cert, key)
    TlsListenerAccept, // l.accept()
    TlsListenerPort,   // l.port()
    TlsListenerIsOpen, // l.is_open()
    StringNew,
    StringFrom,
    StringLen,
    StringIsEmpty,
    StringAsStr,
    StrSlice,      // s.slice(start, end) -> str
    StrFind,       // s.find(needle) -> i64?
    StrRFind,      // s.rfind(needle) -> i64?
    StrContains,   // s.contains(needle) -> bool
    StrLen,        // s.len() -> i64
    StrIsEmpty,    // s.is_empty() -> bool
    StrStartsWith, // s.starts_with(prefix) -> bool
    StrEndsWith,   // s.ends_with(suffix) -> bool
    StrTrim,       // s.trim() -> str
    StrParseI64,   // s.parse_i64() -> i64?
    StrToCStr,     // to_cstr(s) -> cstr (heap copy, NUL-terminated)
    CStrToStr,     // cstr_to_str(c) -> str (strlen view)
    VecNew,        // vec<T>(cap) -> Vec<T>
    VecLen,        // v.len() -> i64
    VecCapacity,   // v.capacity() -> i64
    VecIsEmpty,    // v.is_empty() -> bool
    VecGet,        // v.get(i) -> T?
    VecIndex,      // v[i] -> T (bounds-checked, aborts)
    VecPop,        // v.pop() -> T?
    VecSet,        // v.set(i, val) -> bool
    VecAsSlice,    // v.as_slice() -> Slice<T>
    VecSlice,      // v.slice(start, end) -> Slice<T>
    MapNew,        // map<K, V>(cap) -> Map<K, V>
    MapLen,        // m.len() -> i64
    MapIsEmpty,    // m.is_empty() -> bool
    MapGet,        // m.get(k) -> V?
    MapContains,   // m.contains(k) -> bool
    MapRemove,     // m.remove(k) -> bool
    MapKeys,       // m.keys() -> Vec<K>
    SliceLen,      // s.len() -> i64
    SliceIsEmpty,  // s.is_empty() -> bool
    SliceGet,      // s.get(i) -> T?
};

struct MirFieldInit {
    std::string name;
    MirOperand value;
};

struct MirRvalue {
    MirRvalueKind kind = MirRvalueKind::Use;
    BinOp bin_op = BinOp::Add;
    UnOp un_op = UnOp::Neg;
    TypeId type_id = 0;

    MirOperand a;
    MirOperand b;
    MirOperand c;

    // Aggregate / enum metadata
    uint32_t target_id = kInvalidMirId; // enum_idx or region local id
    uint32_t variant_idx = 0;
    std::vector<MirFieldInit> fields;
    LocalId arena_local = kInvalidMirId; // for RegionAlloc
    TypeId elem_type = 0;                // for ChanNew / ChanSend / ChanRecv / TaskJoin
};

enum class MirStmtKind : uint8_t {
    Assign,         // lhs = rvalue
    CompoundAssign, // lhs <op>= rhs
    RegionWrite,    // *ptr = value
    RegionFree,     // rime_arena_free(&arena_local)
    Drop,           // drop(&local)
    Print,          // print/println(op)
    ScopeSpawn,     // dest = s.spawn(fn(args...))
    ScopeCancel,    // s.cancel()
    ScopeFree,      // rime_scope_free(scope_local)
    ChanClose,      // ch.close()
    ChanFree,       // rime_chan_free(local)
    AtomicStore,    // a.store(val)
    AtomicFree,     // rime_atomic_i64_free(local)
    FileFlush,      // f.flush()
    FileClose,      // f.close()
    FileFree,       // rime_file_free(local)
    TcpClose,       // s.close()
    TcpFree,        // rime_tcp_free(local)
    TcpListenerClose, // l.close()
    TcpListenerFree,  // rime_tcp_listener_free(local)
    UdpClose,         // s.close()
    UdpFree,          // rime_udp_free(local)
    TlsClose,      // t.close()
    TlsFree,       // rime_tls_free(local)
    TlsListenerClose, // l.close()
    TlsListenerFree,  // rime_tls_listener_free(local)
    StringPush,    // s.push(data)
    StringPushChar,// s.push_char(c)
    StringClear,   // s.clear()
    StringFree,    // rime_string_free(local)
    VecPush,       // v.push(val)
    VecClear,      // v.clear()
    VecFree,       // rime_vec_free(local)
    SliceFree,     // rime_slice_free(local)
    MapInsert,     // m.insert(key, val)
    MapClear,      // m.clear()
    MapFree,       // rime_map_free(local)
    Nop,
};

struct MirStmt {
    MirStmtKind kind = MirStmtKind::Nop;
    MirPlace lhs;
    MirRvalue rhs;
    BinOp compound_op = BinOp::AddAssign;
    MirOperand op;
    LocalId local = kInvalidMirId; // for Drop / RegionFree / ScopeFree / ScopeCancel / ChanFree / AtomicFree
    uint32_t drop_fn_idx = kInvalidMirId;
    bool newline = false;

    // ScopeSpawn fields
    uint32_t spawn_fn_idx = kInvalidMirId;
    LocalId spawn_scope_local = kInvalidMirId;
    LocalId spawn_dest = kInvalidMirId;
    std::vector<MirOperand> spawn_args;
    TypeId spawn_ret_type = 0;
    bool spawn_lazy = false;

    // Source location (byte-offset span into the .rime source); empty for synthetic stmts.
    Span span;
};

enum class MirTermKind : uint8_t {
    None,
    Goto,
    Branch,
    Call,
    Return,
    Unreachable,
};

struct MirTerminator {
    MirTermKind kind = MirTermKind::None;
    BlockId target = kInvalidMirId;
    BlockId else_target = kInvalidMirId;
    MirOperand cond;
    MirOperand ret_val;
    bool has_ret_val = false;

    // Call terminator fields (direct call to concrete FnSig)
    uint32_t fn_idx = kInvalidMirId;
    std::vector<MirOperand> args;
    MirPlace call_dest;
    bool has_call_dest = false;
};

struct MirBasicBlock {
    BlockId id = 0;
    std::vector<MirStmt> stmts;
    MirTerminator term;
    bool alive = true;
};

struct MirLocal {
    LocalId id = 0;
    std::string name; // empty for compiler-generated temp
    TypeId type_id = 0;
    bool is_param = false;
    bool is_inout = false;
    bool is_arena = false;
    bool is_temp = false;
    bool is_conc_scope = false;
};

struct MirFn {
    uint32_t fn_idx = 0; // index into SemanticInfo::functions
    std::string name;
    std::string c_name;
    bool is_extern = false;
    TypeId ret_type = 1;
    std::vector<LocalId> param_locals;
    std::vector<MirLocal> locals;
    std::vector<MirBasicBlock> blocks;
    BlockId entry = 0;

    LocalId add_local(std::string name, TypeId t, bool is_param = false,
                      bool is_inout = false, bool is_arena = false, bool is_temp = false,
                      bool is_conc_scope = false) {
        LocalId id = static_cast<LocalId>(locals.size());
        locals.push_back({id, std::move(name), t, is_param, is_inout, is_arena, is_temp, is_conc_scope});
        return id;
    }

    BlockId add_block() {
        BlockId id = static_cast<BlockId>(blocks.size());
        MirBasicBlock bb;
        bb.id = id;
        blocks.push_back(std::move(bb));
        return id;
    }
};

struct MirProgram {
    std::vector<MirFn> functions;
    uint32_t entry_fn_idx = kInvalidMirId; // SemanticInfo::functions index of `main`
    bool uses_concurrency = false;
    bool uses_sockets = false;
    bool uses_tls = false;
    bool debug_info = false;

    // Source map for `#line` emission: path plus byte offsets of each line start.
    std::string source_path;
    std::vector<uint32_t> line_starts;

    uint32_t line_of(uint32_t offset) const {
        if (line_starts.empty()) return 1;
        auto it = std::upper_bound(line_starts.begin(), line_starts.end(), offset);
        if (it != line_starts.begin()) --it;
        return static_cast<uint32_t>(it - line_starts.begin()) + 1;
    }
};

struct MirOptStats {
    size_t blocks_before = 0;
    size_t blocks_after = 0;
    size_t stmts_before = 0;
    size_t stmts_after = 0;
    size_t const_folds = 0;
    size_t branches_folded = 0;
    size_t copies_propagated = 0;
    size_t dead_assigns_removed = 0;
    size_t blocks_pruned = 0;
};

std::string dump_mir(const MirProgram& prog, const SemanticInfo& sem);
void count_mir_size(const MirProgram& prog, size_t& out_blocks, size_t& out_stmts);

} // namespace rime
