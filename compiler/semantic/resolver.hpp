#pragma once

#include "compiler/ast/ast.hpp"
#include "compiler/diagnostics/diagnostics.hpp"

#include <algorithm>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace rime {

using TypeId = uint32_t;

enum class TypeKind : uint8_t {
    Error = 0,
    Unit,
    Bool,
    Char,
    Str,
    CStr,      // NUL-terminated C string view (`const char*`)
    I8, I16, I32, I64, Isize,
    U8, U16, U32, U64, Usize,
    F32, F64,
    Struct,
    Enum,
    Option,
    Result,
    RegionRef, // Ref<r, T> bound to generative lexical RegionExpr NodeId
    Task,      // Task<s, T> bound to generative lexical ScopeExpr NodeId
    Channel,   // Channel<T> bounded thread-safe MPMC queue handle
    AtomicI64, // AtomicI64 lock-free atomic counter handle
    Args,      // command-line arguments handle
    File,      // buffered file handle
    String,    // growable heap string handle
    Vec,       // growable heap vector handle Vec<T>
    Slice,     // contiguous view handle Slice<T>
    Map,       // heap hash map handle Map<K, V>
    TcpStream, // connected TCP socket handle
    TcpListener, // bound and listening TCP socket handle
    TlsStream, // connected TLS client stream handle
    UdpSocket, // bound or connected UDP socket handle
    TlsListener, // bound and listening TLS socket handle
    TypeParam,
    Function, // C function pointer type: fn(T1, T2) -> R
};

struct TypeInfo {
    TypeKind kind = TypeKind::Error;
    std::string name;     // display name
    std::string c_name;   // C identifier suffix (for structs/enums/option/result/ref)
    uint32_t decl_id = kInvalidId; // index into structs/enums OR RegionExpr NodeId for RegionRef
    TypeId elem_type = kInvalidId; // Option<elem>, Result<elem, err>, RegionRef<r, elem>, Function return
    TypeId err_type = kInvalidId;  // Result<elem, err>
    TypeId key_type = kInvalidId;  // Map<key, elem>
    std::vector<TypeId> param_types; // Function parameter types
    uint32_t array_len = 0; // fixed inline array length
    bool is_array = false; // true for fixed inline arrays (including [T; 0])
};

struct StructInfo {
    std::string name;
    std::string c_name;
    NodeId decl_node = kInvalidId;
    TypeId type_id = 0;
    bool is_c_repr = false; // `@c_name("...")`: use the C header's type directly
    struct Field {
        std::string name;
        TypeId type_id = 0;
        bool is_pub = false;
    };
    std::vector<Field> fields;
};

struct EnumInfo {
    std::string name;
    std::string c_name;
    NodeId decl_node = kInvalidId;
    TypeId type_id = 0;
    bool has_payload = false;
    struct Variant {
        std::string name;
        TypeId payload_type = kInvalidId; // kInvalidId for unit variant
        uint32_t tag = 0;
    };
    std::vector<Variant> variants;
};

struct GenericStructTemplate {
    std::string name;
    NodeId decl_node = kInvalidId;
    std::vector<std::string> param_names;
};

struct GenericFnTemplate {
    std::string name;
    NodeId decl_node = kInvalidId;
    Visibility visibility = Visibility::Private;
    bool is_pub = false;
    bool is_comptime = false;
    bool is_async = false;
    std::vector<std::string> type_params;
    std::vector<std::string> type_bounds; // empty string if unbounded
};

struct TraitInfo {
    std::string name;
    NodeId decl_node = kInvalidId;
    struct MethodSig {
        std::string name;
        bool has_self = false;
        ParamMode self_mode = ParamMode::Read;
        std::vector<ParamMode> param_modes;
        std::vector<std::string> param_names;
        std::vector<TypeRefId> param_type_refs;
        TypeRefId ret_type_ref = kInvalidId;
    };
    std::vector<MethodSig> methods;
};

enum class CallKind : uint8_t {
    NormalFn,
    BuiltinPrint,
    BuiltinPrintln,
    EnumVariantCtor,
    OptionSome,
    ResultOk,
    ResultErr,
    RegionAlloc, // r.alloc(val) -> Ref<r, T>
    RegionRead,  // p.read() -> T
    RegionWrite, // p.write(val) -> ()
    ScopeSpawn,       // s.spawn(fn_call) -> Task<s, T>
    ScopeCancel,      // s.cancel() -> ()
    ScopeIsCancelled, // s.is_cancelled() -> bool
    TaskJoin,         // h.join() -> T
    ChanNew,          // channel<T>(cap) -> Channel<T>
    ChanSend,         // ch.send(val) -> bool
    ChanRecv,         // ch.recv() -> T?
    ChanClose,        // ch.close() -> ()
    AtomicNew,        // atomic_i64(init) -> AtomicI64
    AtomicLoad,       // a.load() -> i64
    AtomicStore,      // a.store(val) -> ()
    AtomicAdd,        // a.add(delta) -> i64
    ArgsLen,          // args.len() -> i64
    ArgsGet,          // args.get(i) -> str?
    ArgsIndex,        // args[i] -> str (bounds-checked, aborts)
    ArrayLen,         // a.len() -> i64 (fixed array length)
    ArrayIndex,       // a[i] -> T (bounds-checked)
    ArrayAsSlice,    // a.as_slice() -> Slice<T>
    ArraySlice,      // a.slice(start, end) -> Slice<T>
    BuiltinReadLine, // read_line() -> str?
    BuiltinReadAll,  // read_all() -> str
    FileOpen,         // file_open(path, mode) -> File
    FileIsOpen,       // f.is_open() -> bool
    FileReadLine,    // f.read_line() -> str?
    FileReadAll,     // f.read_all() -> str
    FileWrite,       // f.write(data) -> bool
    FileSeek,        // f.seek(offset, whence) -> i64
    FileTell,        // f.tell() -> i64
    FileFlush,       // f.flush() -> ()
    FileClose,       // f.close() -> ()
    StringNew,       // string_new() -> String
    StringFrom,      // string_from(s) -> String
    StringLen,       // s.len() -> i64
    StringIsEmpty,   // s.is_empty() -> bool
    StringPush,      // s.push(data) -> ()
    StringPushChar,  // s.push_char(c) -> ()
    StringClear,     // s.clear() -> ()
    StringAsStr,     // s.as_str() -> str
    StrSlice,        // s.slice(start, end) -> str
    StrFind,         // s.find(needle) -> i64?
    StrRFind,        // s.rfind(needle) -> i64?
    StrContains,     // s.contains(needle) -> bool
    StrLen,          // s.len() -> i64
    StrIsEmpty,      // s.is_empty() -> bool
    StrStartsWith,   // s.starts_with(prefix) -> bool
    StrEndsWith,     // s.ends_with(suffix) -> bool
    StrTrim,         // s.trim() -> str
    StrParseI64,     // s.parse_i64() -> i64?
    StrToCStr,       // to_cstr(s) -> cstr (heap copy, NUL-terminated)
    CStrToStr,       // cstr_to_str(c) -> str (strlen view)
    VecNew,          // vec<T>(cap) -> Vec<T>
    VecLen,          // v.len() -> i64
    VecCapacity,     // v.capacity() -> i64
    VecIsEmpty,      // v.is_empty() -> bool
    VecPush,         // v.push(val) -> ()
    VecPop,          // v.pop() -> T?
    VecGet,          // v.get(i) -> T?
    VecIndex,        // v[i] -> T (bounds-checked, aborts)
    VecSet,          // v.set(i, val) -> bool
    VecClear,        // v.clear() -> ()
    VecAsSlice,      // v.as_slice() -> Slice<T>
    VecSlice,        // v.slice(start, end) -> Slice<T>
    SliceLen,        // s.len() -> i64
    SliceIsEmpty,    // s.is_empty() -> bool
    SliceGet,        // s.get(i) -> T?
    MapNew,          // map<K, V>(cap) -> Map<K, V>
    MapLen,          // m.len() -> i64
    MapIsEmpty,      // m.is_empty() -> bool
    MapInsert,       // m.insert(k, v) -> bool (true if the key was new)
    MapGet,          // m.get(k) -> V?
    MapContains,     // m.contains(k) -> bool
    MapRemove,       // m.remove(k) -> bool
    MapClear,        // m.clear() -> ()
    MapKeys,         // m.keys() -> Vec<K>
    TcpConnect,      // tcp_connect(host, port) -> TcpStream?
    TcpSend,         // s.send(data) -> i64 (bytes sent, -1 on error)
    TcpRecv,         // s.recv(max) -> str?
    TcpClose,        // s.close() -> ()
    TcpIsOpen,       // s.is_open() -> bool
    TcpListen,       // tcp_listen(host, port) -> TcpListener
    TcpAccept,       // l.accept() -> TcpStream
    TcpListenerPort, // l.port() -> i64
    TcpListenerIsOpen, // l.is_open() -> bool
    TcpListenerClose,  // l.close() -> ()
    UdpBind,           // udp_bind(host, port) -> UdpSocket
    UdpConnect,        // udp_connect(host, port) -> UdpSocket
    UdpSend,           // s.send(data) -> i64 (one datagram)
    UdpSendTo,         // s.send_to(host, port, data) -> i64 (one datagram)
    UdpRecv,           // s.recv(max) -> str?
    UdpIsOpen,         // s.is_open() -> bool
    UdpPort,           // s.port() -> i64
    UdpClose,          // s.close() -> ()
    TlsConnect,        // tls_connect(host, port) -> TlsStream
    TlsConnectInsecure, // tls_connect_insecure(host, port) -> TlsStream (skips cert verification)
    TlsSend,           // s.send(data) -> i64 (bytes sent, -1 on error)
    TlsRecv,           // s.recv(max) -> str?
    TlsClose,          // s.close() -> ()
    TlsIsOpen,         // s.is_open() -> bool
    TlsListen,          // tls_listen(host, port, cert, key) -> TlsListener
    TlsListenerAccept, // l.accept() -> TlsStream
    TlsListenerPort,    // l.port() -> i64
    TlsListenerIsOpen,  // l.is_open() -> bool
    TlsListenerClose,   // l.close() -> ()
};

struct ResolvedCall {
    CallKind kind = CallKind::NormalFn;
    uint32_t target_id = kInvalidId; // fn index or enum index
    uint32_t variant_idx = 0;        // for EnumVariantCtor
    TypeId result_type = 0;
};

struct VariantRef {
    uint32_t enum_idx = 0;
    uint32_t variant_idx = 0;
};

struct ComptimeValue {
    bool is_bool = false;
    int64_t int_val = 0;
    bool bool_val = false;
};

// Per-concrete-function resolved metadata so monomorphized instances never collide.
struct BodyMeta {
    std::unordered_map<NodeId, TypeId> node_types;
    std::unordered_map<NodeId, TypeId> await_task_types;
    // Ident NodeId -> declaration span start of the variable it resolves to.
    std::unordered_map<NodeId, uint32_t> ident_bindings;
    std::unordered_map<NodeId, ResolvedCall> calls;
    std::unordered_map<NodeId, VariantRef> variant_refs;
    std::unordered_map<NodeId, uint32_t> const_refs;
    std::unordered_map<NodeId, uint32_t> fn_refs_by_node;
    std::unordered_map<NodeId, TypeId> none_types; // NodeId of `None` ident -> concrete Option<T>
    std::unordered_map<NodeId, TypeId> struct_lit_types;
    std::unordered_map<NodeId, ComptimeValue> comptime_vals;
    std::unordered_map<PatternId, VariantRef> pat_variants;
    std::unordered_map<PatternId, TypeId> pat_bind_types;
    // Phase 4: populated by OwnershipAnalyzer (ordered drop var names per scope exit / stmt)
    std::unordered_map<NodeId, std::vector<std::string>> drops_after_block;
    std::unordered_map<NodeId, std::vector<std::string>> drops_before_return;
    std::unordered_map<NodeId, std::vector<std::string>> drops_before_jump;
    std::unordered_map<NodeId, std::string> drop_before_assign;
    std::vector<uint32_t> fn_refs; // top-level functions referenced as values
};

struct FnSig {
    std::string name;
    std::string c_name;
    NodeId decl_node = kInvalidId;
    Visibility visibility = Visibility::Private;
    bool is_pub = false;
    bool is_comptime = false;
    bool is_unsafe = false;
    bool is_async = false;
    bool is_extern = false;
    bool is_method = false;
    uint8_t contracts = CONTRACT_NONE;
    uint8_t effects = EFF_NONE; // populated transitively by OwnershipAnalyzer
    TypeId self_type = kInvalidId;
    std::vector<ParamMode> param_modes;
    std::vector<std::string> param_names;
    std::vector<TypeId> param_types;
    TypeId ret_type = 0;
    std::unordered_map<std::string, TypeId> type_subst;
    BodyMeta meta;
};

struct ConstInfo {
    std::string name;
    NodeId decl_node = kInvalidId;
    NodeId init_node = kInvalidId;
    Visibility visibility = Visibility::Private;
    TypeId type_id = 0;
    int64_t int_val = 0;
    bool bool_val = false;
    bool is_bool = false;
    bool is_float = false;
    double float_val = 0.0;
};

struct ImplEntry {
    std::string trait_name;
    TypeId target_type = 0;
    // method name -> concrete FnSig index in SemanticInfo::functions
    std::unordered_map<std::string, uint32_t> methods;
};

struct SemanticInfo {
    std::vector<TypeInfo> types;
    std::vector<StructInfo> structs;
    std::vector<EnumInfo> enums;
    std::vector<FnSig> functions;
    std::vector<ConstInfo> consts;
    std::vector<TraitInfo> traits;
    std::vector<ImplEntry> impls;

    std::unordered_map<std::string, TypeId> type_by_name;
    std::unordered_map<uint32_t, std::unordered_map<std::string, TypeId>> type_by_mod;
    std::unordered_map<std::string, uint32_t> fn_by_name;
    std::unordered_map<std::string, uint32_t> const_by_name;
    std::unordered_map<std::string, uint32_t> trait_by_name;

    std::vector<GenericStructTemplate> gen_structs;
    std::unordered_map<std::string, uint32_t> gen_struct_by_name;
    std::unordered_map<uint32_t, std::unordered_map<std::string, uint32_t>> gen_struct_by_mod;
    std::vector<GenericFnTemplate> gen_fns;
    std::unordered_map<std::string, uint32_t> gen_fn_by_name;

    // Per-module scope for private module items (phase 10 issue #1): private
    // functions, generic templates and consts of a module live here, keyed by
    // the defining module, so same-module calls resolve without polluting the
    // flat namespace or colliding across modules.
    std::unordered_map<uint32_t, std::unordered_map<std::string, uint32_t>> fn_by_mod;
    std::unordered_map<uint32_t, std::unordered_map<std::string, uint32_t>> gen_fn_by_mod;
    std::unordered_map<uint32_t, std::unordered_map<std::string, uint32_t>> const_by_mod;

    // Scope-aware const lookup: the flat table first, then the given module's
    // private consts. kInvalidId as module_idx means main-file scope (flat only).
    uint32_t find_const_in_module(const std::string& name, uint32_t module_idx) const {
        auto it = const_by_name.find(name);
        if (it != const_by_name.end()) return it->second;
        if (module_idx != kInvalidId) {
            auto mod_it = const_by_mod.find(module_idx);
            if (mod_it != const_by_mod.end()) {
                auto mit = mod_it->second.find(name);
                if (mit != mod_it->second.end()) return mit->second;
            }
        }
        return kInvalidId;
    }

    std::unordered_map<std::string, TypeId> option_cache;
    std::unordered_map<std::string, TypeId> result_cache;
    std::unordered_map<std::string, TypeId> region_ref_cache;
    std::unordered_map<std::string, TypeId> task_cache;
    std::unordered_map<std::string, TypeId> channel_cache;
    std::unordered_map<std::string, TypeId> vec_cache;
    std::unordered_map<std::string, TypeId> slice_cache;
    std::unordered_map<std::string, TypeId> map_cache;
    std::unordered_map<std::string, TypeId> array_cache;
    std::unordered_map<std::string, TypeId> fn_type_cache;
    std::unordered_map<std::string, TypeId> struct_inst_cache;
    std::unordered_map<std::string, uint32_t> fn_inst_cache;
    // Maps RegionExpr NodeId -> region name, ScopeExpr NodeId -> scope name
    std::unordered_map<NodeId, std::string> region_names;
    std::unordered_map<NodeId, std::string> scope_names;
    std::vector<std::string> c_includes; // `@c_include("header.h")` directives
    bool uses_concurrency = false;
    bool uses_sockets = false;
    bool uses_tls = false;

    TypeId unit_type() const { return 1; }
    TypeId bool_type() const { return 2; }
    TypeId char_type() const { return 3; }
    TypeId str_type() const { return 4; }
    TypeId i32_type() const { return 7; }
    TypeId i64_type() const { return 8; }
    TypeId f64_type() const { return 16; }
    TypeId atomic_i64_type() const { return 17; }
    TypeId file_type() const { return 19; }
    TypeId string_type() const { return 20; }
    TypeId tcp_stream_type() const { return 21; }
    TypeId tcp_listener_type() const { return 22; }
    TypeId tls_stream_type() const { return 23; }
    TypeId cstr_type() const { return 24; }
    TypeId cstr_type() const { return 24; }
    TypeId udp_socket_type() const { return 25; }
    TypeId tls_listener_type() const { return 26; }

    bool is_integer(TypeId t) const;
    bool is_float(TypeId t) const;
    bool is_numeric(TypeId t) const { return is_integer(t) || is_float(t); }
    bool is_array(TypeId t) const;
    bool is_copy(TypeId t) const;
    bool is_c_repr_struct(TypeId t) const;
    uint32_t lookup_drop(TypeId t) const;
    // True when a value of this type owns a runtime resource that must be released
    // when a container element holding it is destroyed or overwritten.
    bool has_elem_destructor(TypeId t) const;
    const std::string& type_name(TypeId t) const;
    const std::string& c_type_name(TypeId t) const;
    bool type_implements_trait(TypeId t, const std::string& trait_name) const;
    uint32_t lookup_method(TypeId t, const std::string& method_name) const;
};

class Resolver {
public:
    Resolver(const SourceFile& src, const AstArena& ast, Diagnostics& diags);
    SemanticInfo analyze();

private:
    struct VarBinding {
        std::string name;
        TypeId type_id = 0;
        bool is_mut = false;
        Span decl_span;
    };

    const SourceFile& src_;
    const AstArena& ast_;
    Diagnostics& diags_;
    SemanticInfo sem_;

    std::vector<std::vector<VarBinding>> scopes_;
    std::vector<std::pair<std::string, NodeId>> region_scopes_;
    std::vector<std::pair<std::string, NodeId>> conc_scopes_;
    std::vector<uint32_t> pending_fn_checks_;
    uint32_t current_fn_idx_ = kInvalidId;
    NodeId awaited_call_ = kInvalidId;
    std::vector<NodeId> async_unawaited_reported_;
    mutable bool fn_lookup_ambiguous_ = false;
    // Module scope for const initializer pre-evaluation (check_const);
    // kInvalidId means use the calling function's module as usual.
    uint32_t const_lookup_module_ = kInvalidId;
    uint32_t type_lookup_module_ = kInvalidId;
    TypeId current_ret_type_ = 1;
    int loop_depth_ = 0;
    const std::unordered_map<std::string, TypeId>* active_subst_ = nullptr;

    void register_builtins();
    TypeId get_or_create_option(TypeId elem);
    TypeId get_or_create_result(TypeId ok_t, TypeId err_t);
    TypeId get_or_create_region_ref(NodeId region_node, TypeId elem);
    TypeId get_or_create_task(NodeId scope_node, TypeId elem);
    TypeId get_or_create_channel(TypeId elem);
    TypeId get_or_create_vec(TypeId elem);
    TypeId get_or_create_slice(TypeId elem);
    TypeId get_or_create_map(TypeId key, TypeId value);
    TypeId get_or_create_array(TypeId elem, uint32_t len);
    TypeId get_or_create_fn_type(const std::vector<TypeId>& params, TypeId ret);
    NodeId lookup_region(const std::string& name) const;
    NodeId lookup_conc_scope(const std::string& name) const;
    TypeId resolve_type_ref(TypeRefId tid);
    TypeId instantiate_struct(uint32_t gen_idx, const std::vector<TypeId>& args, Span sp);
    uint32_t instantiate_fn(uint32_t gen_idx, const std::vector<TypeId>& args, Span call_span);

    void collect_declarations();
    void check_const(ConstInfo& ci);
    void check_impl_conformance(const ImplEntry& impl, Span impl_span);
    void check_fn_body(uint32_t fn_idx);

    void check_stmt(NodeId id);
    TypeId check_expr(NodeId id, TypeId expected = kInvalidId);
    TypeId check_call(NodeId id, TypeId expected = kInvalidId);
    TypeId check_method_call(NodeId id, NodeId receiver, const std::string& mname,
                             const std::vector<NodeId>& raw_args, Span span);
    TypeId check_direct_fn_call(NodeId id, uint32_t fi, const std::string& fname,
                                 const std::vector<NodeId>& raw_args, Span span);
    TypeId check_match(NodeId id, TypeId expected = kInvalidId);
    TypeId check_try(NodeId id);
    TypeId check_comptime_expr(NodeId id);

    void bind_pattern(PatternId pid, TypeId scrut_t, bool& binds_err);
    void check_exhaustiveness(NodeId match_node, TypeId scrut_t, uint32_t arms_start, uint32_t arms_len);

    bool unify_type_param(TypeRefId tr_id, TypeId actual,
                          const std::vector<std::string>& tparams,
                          std::unordered_map<std::string, TypeId>& inferred);

    bool eval_comptime_block(NodeId block_id, ComptimeValue& out,
                             std::unordered_map<std::string, ComptimeValue>& env,
                             int& steps, bool& returned);
    bool eval_comptime_expr(NodeId id, ComptimeValue& out,
                            std::unordered_map<std::string, ComptimeValue>& env,
                            int& steps);
    bool eval_comptime_fn(uint32_t fn_idx, const std::vector<ComptimeValue>& args,
                          ComptimeValue& out, int& steps, Span call_span);

    bool is_mutable_place(NodeId id, std::string* reason = nullptr) const;
    const VarBinding* lookup_var(const std::string& name) const;
    void push_scope() { scopes_.emplace_back(); }
    void pop_scope() { scopes_.pop_back(); }
    void define_var(const std::string& name, TypeId t, bool is_mut, Span sp);

    BodyMeta& cur_meta() { return sem_.functions[current_fn_idx_].meta; }
    uint32_t caller_module_idx() const {
        if (current_fn_idx_ == kInvalidId || current_fn_idx_ >= sem_.functions.size()) return kInvalidId;
        return ast_.nodes[sem_.functions[current_fn_idx_].decl_node].module_idx;
    }
    // Module scope for a name lookup: the const being pre-evaluated when one
    // is (check_const sets const_lookup_module_), else the calling function's.
    uint32_t lookup_module() const {
        return const_lookup_module_ != kInvalidId ? const_lookup_module_ : caller_module_idx();
    }
    uint32_t module_index_for_name(const std::string& dotted) const {
        for (size_t i = 0; i < ast_.module_names.size(); ++i) {
            if (ast_.module_names[i] == dotted) return static_cast<uint32_t>(i);
        }
        uint32_t found = kInvalidId;
        for (size_t i = 0; i < ast_.module_names.size(); ++i) {
            const std::string& n = ast_.module_names[i];
            if (n.size() <= dotted.size()) continue;
            if (n.compare(n.size() - dotted.size(), dotted.size(), dotted) != 0) continue;
            if (n[n.size() - dotted.size() - 1] != '.') continue;
            if (found != kInvalidId) return kInvalidId;
            found = static_cast<uint32_t>(i);
        }
        return found;
    }
    uint32_t find_fn_in_module(uint32_t module_idx, const std::string& name) const {
        auto mit = sem_.fn_by_mod.find(module_idx);
        if (mit == sem_.fn_by_mod.end()) return kInvalidId;
        auto it = mit->second.find(name);
        return it == mit->second.end() ? kInvalidId : it->second;
    }
    bool item_visible(Visibility vis, uint32_t owner, uint32_t importer) const {
        if (vis == Visibility::Public) return true;
        if (owner == importer) return true;
        if (vis != Visibility::Package) return false;
        if (owner >= ast_.module_packages.size()) return false;
        const std::string& owner_pkg = ast_.module_packages[owner];
        if (importer == kInvalidId) return owner_pkg == ast_.main_package;
        if (importer >= ast_.module_packages.size()) return false;
        return owner_pkg == ast_.module_packages[importer];
    }
    bool type_visible(TypeId tid, uint32_t owner, uint32_t importer) const {
        if (importer == owner) return true;
        if (tid == kInvalidId || tid >= sem_.types.size()) return false;
        const auto& ti = sem_.types[tid];
        NodeId decl = kInvalidId;
        if (ti.kind == TypeKind::Struct && ti.decl_id < sem_.structs.size()) {
            decl = sem_.structs[ti.decl_id].decl_node;
        } else if (ti.kind == TypeKind::Enum && ti.decl_id < sem_.enums.size()) {
            decl = sem_.enums[ti.decl_id].decl_node;
        }
        if (decl == kInvalidId) return true;
        return item_visible(ast_.nodes[decl].visibility, owner, importer);
    }
    uint32_t find_gen_in_module(uint32_t module_idx, const std::string& name) const {
        auto mit = sem_.gen_fn_by_mod.find(module_idx);
        if (mit == sem_.gen_fn_by_mod.end()) return kInvalidId;
        auto it = mit->second.find(name);
        return it == mit->second.end() ? kInvalidId : it->second;
    }
    uint32_t type_scope_module() const {
        return type_lookup_module_ != kInvalidId ? type_lookup_module_ : lookup_module();
    }
    TypeId find_type_in_scope(const std::string& name) const {
        uint32_t m = type_scope_module();
        if (m != kInvalidId) {
            auto mit = sem_.type_by_mod.find(m);
            if (mit != sem_.type_by_mod.end()) {
                auto it = mit->second.find(name);
                if (it != mit->second.end()) return it->second;
            }
        }
        auto it = sem_.type_by_name.find(name);
        if (it != sem_.type_by_name.end()) return it->second;
        for (const auto& imp : ast_.module_imports) {
            if (imp.importer != m) continue;
            bool selected = imp.import_all ||
                            std::find(imp.names.begin(), imp.names.end(), name) != imp.names.end();
            if (!selected) continue;
            uint32_t target = module_index_for_name(imp.module);
            if (target == kInvalidId) continue;
            auto tmit = sem_.type_by_mod.find(target);
            if (tmit == sem_.type_by_mod.end()) continue;
            auto it2 = tmit->second.find(name);
            if (it2 != tmit->second.end() && type_visible(it2->second, target, m)) return it2->second;
        }
        return kInvalidId;
    }
    uint32_t find_gen_struct_in_scope(const std::string& name) const {
        uint32_t m = type_scope_module();
        if (m != kInvalidId) {
            auto mit = sem_.gen_struct_by_mod.find(m);
            if (mit != sem_.gen_struct_by_mod.end()) {
                auto it = mit->second.find(name);
                if (it != mit->second.end()) return it->second;
            }
        }
        auto it = sem_.gen_struct_by_name.find(name);
        if (it != sem_.gen_struct_by_name.end()) return it->second;
        for (const auto& imp : ast_.module_imports) {
            if (imp.importer != m) continue;
            bool selected = imp.import_all ||
                            std::find(imp.names.begin(), imp.names.end(), name) != imp.names.end();
            if (!selected) continue;
            uint32_t target = module_index_for_name(imp.module);
            if (target == kInvalidId) continue;
            auto tmit = sem_.gen_struct_by_mod.find(target);
            if (tmit == sem_.gen_struct_by_mod.end()) continue;
            auto it2 = tmit->second.find(name);
            if (it2 == tmit->second.end()) continue;
            const auto& gt = sem_.gen_structs[it2->second];
            if (gt.decl_node < ast_.nodes.size() &&
                item_visible(ast_.nodes[gt.decl_node].visibility, target, m)) {
                return it2->second;
            }
        }
        return kInvalidId;
    }
    bool module_has_import(uint32_t importer, uint32_t target) const {
        if (importer == target) return true;
        for (const auto& imp : ast_.module_imports) {
            if (imp.importer != importer) continue;
            if (module_index_for_name(imp.module) == target) return true;
        }
        return false;
    }
    uint32_t find_imported_fn(uint32_t module_idx, const std::string& name,
                              bool* ambiguous) const {
        uint32_t found = kInvalidId;
        for (const auto& imp : ast_.module_imports) {
            if (imp.importer != module_idx) continue;
            bool selected = imp.import_all;
            if (!selected) {
                selected = std::find(imp.names.begin(), imp.names.end(), name) != imp.names.end();
            }
            if (!selected) continue;
            uint32_t target = module_index_for_name(imp.module);
            if (target == kInvalidId) continue;
            uint32_t fi = find_fn_in_module(target, name);
            if (fi == kInvalidId) continue;
            if (!item_visible(sem_.functions[fi].visibility, target, module_idx)) continue;
            if (found != kInvalidId && found != fi) {
                if (ambiguous) *ambiguous = true;
                return kInvalidId;
            }
            found = fi;
        }
        return found;
    }
    uint32_t find_imported_gen(uint32_t module_idx, const std::string& name,
                               bool* ambiguous) const {
        uint32_t found = kInvalidId;
        for (const auto& imp : ast_.module_imports) {
            if (imp.importer != module_idx) continue;
            bool selected = imp.import_all;
            if (!selected) {
                selected = std::find(imp.names.begin(), imp.names.end(), name) != imp.names.end();
            }
            if (!selected) continue;
            uint32_t target = module_index_for_name(imp.module);
            if (target == kInvalidId) continue;
            uint32_t gi = find_gen_in_module(target, name);
            if (gi == kInvalidId) continue;
            if (!item_visible(sem_.gen_fns[gi].visibility, target, module_idx)) continue;
            if (found != kInvalidId && found != gi) {
                if (ambiguous) *ambiguous = true;
                return kInvalidId;
            }
            found = gi;
        }
        return found;
    }
    // Scope-aware lookup: own module (or main file) first, then names imported
    // by that module. Ambiguity is recorded for the caller's diagnostic.
    uint32_t find_fn_in_scope(const std::string& name) const {
        fn_lookup_ambiguous_ = false;
        uint32_t m = lookup_module();
        if (m == kInvalidId) {
            auto it = sem_.fn_by_name.find(name);
            if (it != sem_.fn_by_name.end()) return it->second;
        } else {
            uint32_t direct = find_fn_in_module(m, name);
            if (direct != kInvalidId) return direct;
        }
        return find_imported_fn(m, name, &fn_lookup_ambiguous_);
    }
    uint32_t find_gen_in_scope(const std::string& name) const {
        fn_lookup_ambiguous_ = false;
        uint32_t m = lookup_module();
        if (m == kInvalidId) {
            auto it = sem_.gen_fn_by_name.find(name);
            if (it != sem_.gen_fn_by_name.end()) return it->second;
        } else {
            uint32_t direct = find_gen_in_module(m, name);
            if (direct != kInvalidId) return direct;
        }
        return find_imported_gen(m, name, &fn_lookup_ambiguous_);
    }
    uint32_t find_const_in_scope(const std::string& name) const {
        uint32_t m = lookup_module();
        if (m == kInvalidId) {
            auto it = sem_.const_by_name.find(name);
            if (it != sem_.const_by_name.end()) return it->second;
        } else {
            uint32_t direct = sem_.find_const_in_module(name, m);
            if (direct != kInvalidId) return direct;
        }
        for (const auto& imp : ast_.module_imports) {
            if (imp.importer != m) continue;
            bool selected = imp.import_all ||
                            std::find(imp.names.begin(), imp.names.end(), name) != imp.names.end();
            if (!selected) continue;
            uint32_t target = module_index_for_name(imp.module);
            if (target == kInvalidId) continue;
            auto tmit = sem_.const_by_mod.find(target);
            if (tmit == sem_.const_by_mod.end()) continue;
            auto it2 = tmit->second.find(name);
            if (it2 == tmit->second.end()) continue;
            if (item_visible(sem_.consts[it2->second].visibility, target, m)) return it2->second;
        }
        return kInvalidId;
    }
};

} // namespace rime
