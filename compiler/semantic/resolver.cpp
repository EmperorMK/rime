#include "compiler/semantic/resolver.hpp"

#include <cstdlib>
#include <functional>
#include <set>
#include <sstream>
#include <string>
#include <unordered_set>

namespace rime {
namespace {

static constexpr int kMaxComptimeSteps = 100000;

struct TypeScopeGuard {
    uint32_t& slot;
    uint32_t prev;
    TypeScopeGuard(uint32_t& s, uint32_t v) : slot(s), prev(s) { slot = v; }
    ~TypeScopeGuard() { slot = prev; }
};

std::string strip_underscores(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (char c : sv) {
        if (c != '_') out.push_back(c);
    }
    return out;
}

bool parse_int_literal(std::string_view sv, int64_t& out) {
    std::string clean = strip_underscores(sv);
    int base = 10;
    const char* p = clean.c_str();
    if (clean.size() > 2 && clean[0] == '0' && (clean[1] == 'x' || clean[1] == 'X')) {
        base = 16; p += 2;
    } else if (clean.size() > 2 && clean[0] == '0' && (clean[1] == 'b' || clean[1] == 'B')) {
        base = 2; p += 2;
    }
    char* end = nullptr;
    unsigned long long v = std::strtoull(p, &end, base);
    if (end == p) return false;
    out = static_cast<int64_t>(v);
    return true;
}

bool is_assign_op(BinOp op) {
    return op == BinOp::Assign || op == BinOp::AddAssign || op == BinOp::SubAssign ||
           op == BinOp::MulAssign || op == BinOp::DivAssign || op == BinOp::ModAssign;
}

std::string sanitize_c_name(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '_') {
            out.push_back(c);
        } else {
            out.push_back('_');
        }
    }
    return out;
}

} // namespace

bool SemanticInfo::is_integer(TypeId t) const {
    if (t >= types.size()) return false;
    switch (types[t].kind) {
        case TypeKind::I8: case TypeKind::I16: case TypeKind::I32:
        case TypeKind::I64: case TypeKind::Isize:
        case TypeKind::U8: case TypeKind::U16: case TypeKind::U32:
        case TypeKind::U64: case TypeKind::Usize:
            return true;
        default: return false;
    }
}

bool SemanticInfo::is_float(TypeId t) const {
    if (t >= types.size()) return false;
    return types[t].kind == TypeKind::F32 || types[t].kind == TypeKind::F64;
}

bool SemanticInfo::is_array(TypeId t) const {
    return t != 0 && t < types.size() && types[t].kind == TypeKind::Struct &&
           types[t].is_array;
}

const std::string& SemanticInfo::type_name(TypeId t) const {
    static const std::string kErr = "<error>";
    if (t >= types.size()) return kErr;
    return types[t].name;
}

const std::string& SemanticInfo::c_type_name(TypeId t) const {
    static const std::string kErr = "int32_t";
    if (t >= types.size()) return kErr;
    return types[t].c_name;
}

bool SemanticInfo::type_implements_trait(TypeId t, const std::string& trait_name) const {
    for (const auto& imp : impls) {
        if (imp.target_type == t && imp.trait_name == trait_name) return true;
    }
    return false;
}

uint32_t SemanticInfo::lookup_method(TypeId t, const std::string& method_name) const {
    for (const auto& imp : impls) {
        if (imp.target_type == t) {
            auto it = imp.methods.find(method_name);
            if (it != imp.methods.end()) return it->second;
        }
    }
    return kInvalidId;
}

uint32_t SemanticInfo::lookup_drop(TypeId t) const {
    for (const auto& imp : impls) {
        if (imp.target_type == t && imp.trait_name == "Drop") {
            auto it = imp.methods.find("drop");
            if (it != imp.methods.end()) return it->second;
        }
    }
    return kInvalidId;
}

bool SemanticInfo::has_elem_destructor(TypeId t) const {
    if (t == 0 || t >= types.size()) return false;
    switch (types[t].kind) {
        case TypeKind::String:
        case TypeKind::File:
        case TypeKind::TcpStream:
        case TypeKind::TcpListener:
        case TypeKind::TlsStream:
        case TypeKind::UdpSocket:
        case TypeKind::TlsListener:
        case TypeKind::Vec:
        case TypeKind::Map:
        case TypeKind::Channel:
        case TypeKind::AtomicI64:
            return true;
        case TypeKind::Struct:
        case TypeKind::Enum:
            return lookup_drop(t) != kInvalidId;
        default:
            return false;
    }
}

bool SemanticInfo::is_c_repr_struct(TypeId t) const {
    if (t >= types.size() || types[t].kind != TypeKind::Struct) return false;
    uint32_t d = types[t].decl_id;
    return d < structs.size() && structs[d].is_c_repr;
}

bool SemanticInfo::is_copy(TypeId t) const {
    if (t == 0 || t >= types.size()) return true;
    const auto& ti = types[t];
    switch (ti.kind) {
        case TypeKind::Error:
        case TypeKind::Unit:
        case TypeKind::Bool:
        case TypeKind::Char:
        case TypeKind::Str:
        case TypeKind::CStr:
        case TypeKind::I8: case TypeKind::I16: case TypeKind::I32:
        case TypeKind::I64: case TypeKind::Isize:
        case TypeKind::U8: case TypeKind::U16: case TypeKind::U32:
        case TypeKind::U64: case TypeKind::Usize:
        case TypeKind::F32: case TypeKind::F64:
        case TypeKind::RegionRef:
        case TypeKind::Channel:
        case TypeKind::AtomicI64:
        case TypeKind::Args:
        case TypeKind::File:
        case TypeKind::String:
        case TypeKind::Vec:
        case TypeKind::Slice:
        case TypeKind::Map:
        case TypeKind::TcpStream:
        case TypeKind::TcpListener:
        case TypeKind::TlsStream:
        case TypeKind::UdpSocket:
        case TypeKind::TlsListener:
        case TypeKind::Function:
            return true;
        case TypeKind::Task:
            return false;
        case TypeKind::Option:
            return is_copy(ti.elem_type);
        case TypeKind::Result:
            return is_copy(ti.elem_type) && is_copy(ti.err_type);
        case TypeKind::Enum: {
            if (lookup_drop(t) != kInvalidId) return false;
            return !enums[ti.decl_id].has_payload;
        }
        case TypeKind::Struct:
            if (ti.is_array) return is_copy(ti.elem_type);
            // Structs are affine (move-only) by default in Rime.
            return false;
        case TypeKind::TypeParam:
            return false;
    }
    return false;
}

Resolver::Resolver(const SourceFile& src, const AstArena& ast, Diagnostics& diags)
    : src_(src), ast_(ast), diags_(diags) {
    register_builtins();
}

void Resolver::register_builtins() {
    auto add = [&](TypeKind k, const char* name, const char* cname) {
        TypeId id = static_cast<TypeId>(sem_.types.size());
        sem_.types.push_back({k, name, cname, kInvalidId, kInvalidId, kInvalidId, kInvalidId, {}});
        sem_.type_by_name[name] = id;
    };
    add(TypeKind::Error, "<error>", "int32_t"); // 0
    add(TypeKind::Unit, "()", "void");          // 1
    add(TypeKind::Bool, "bool", "bool");        // 2
    add(TypeKind::Char, "char", "uint32_t");    // 3
    add(TypeKind::Str, "str", "rime_str");      // 4
    add(TypeKind::I8, "i8", "int8_t");          // 5
    add(TypeKind::I16, "i16", "int16_t");       // 6
    add(TypeKind::I32, "i32", "int32_t");       // 7
    add(TypeKind::I64, "i64", "int64_t");       // 8
    add(TypeKind::Isize, "isize", "ptrdiff_t"); // 9
    add(TypeKind::U8, "u8", "uint8_t");         // 10
    add(TypeKind::U16, "u16", "uint16_t");      // 11
    add(TypeKind::U32, "u32", "uint32_t");      // 12
    add(TypeKind::U64, "u64", "uint64_t");      // 13
    add(TypeKind::Usize, "usize", "size_t");    // 14
    add(TypeKind::F32, "f32", "float");         // 15
    add(TypeKind::F64, "f64", "double");        // 16
    add(TypeKind::AtomicI64, "AtomicI64", "rime_atomic_i64*"); // 17
    add(TypeKind::Args, "Args", "rime_args*");                 // 18
    add(TypeKind::File, "File", "rime_file*");                 // 19
    add(TypeKind::String, "String", "rime_string*");           // 20
    add(TypeKind::TcpStream, "TcpStream", "rime_tcp_stream*"); // 21
    add(TypeKind::TcpListener, "TcpListener", "rime_tcp_listener*"); // 22
    add(TypeKind::TlsStream, "TlsStream", "rime_tls*"); // 23
    add(TypeKind::CStr, "cstr", "const char*"); // 24
    add(TypeKind::UdpSocket, "UdpSocket", "rime_udp_socket*"); // 25
    add(TypeKind::TlsListener, "TlsListener", "rime_tls_listener*"); // 26

    // Built-in Drop trait so `impl Drop for T { fn drop(inout self) { ... } }` works out of the box
    TraitInfo drop_tr;
    drop_tr.name = "Drop";
    TraitInfo::MethodSig drop_m;
    drop_m.name = "drop";
    drop_m.has_self = true;
    drop_m.self_mode = ParamMode::Inout;
    drop_tr.methods.push_back(std::move(drop_m));
    sem_.trait_by_name["Drop"] = static_cast<uint32_t>(sem_.traits.size());
    sem_.traits.push_back(std::move(drop_tr));
}

TypeId Resolver::get_or_create_option(TypeId elem) {
    if (elem == 0 || elem >= sem_.types.size()) return 0;
    std::string key = std::to_string(elem);
    auto it = sem_.option_cache.find(key);
    if (it != sem_.option_cache.end()) return it->second;

    TypeId id = static_cast<TypeId>(sem_.types.size());
    std::string disp = sem_.type_name(elem) + "?";
    std::string cname = "rm_opt_" + std::to_string(id);
    sem_.types.push_back({TypeKind::Option, disp, cname, kInvalidId, elem, kInvalidId, kInvalidId, {}});
    sem_.option_cache[key] = id;
    return id;
}

TypeId Resolver::get_or_create_result(TypeId ok_t, TypeId err_t) {
    if (ok_t == 0 || err_t == 0) return 0;
    std::string key = std::to_string(ok_t) + ":" + std::to_string(err_t);
    auto it = sem_.result_cache.find(key);
    if (it != sem_.result_cache.end()) return it->second;

    TypeId id = static_cast<TypeId>(sem_.types.size());
    std::string disp = "Result<" + sem_.type_name(ok_t) + ", " + sem_.type_name(err_t) + ">";
    std::string cname = "rm_res_" + std::to_string(id);
    sem_.types.push_back({TypeKind::Result, disp, cname, kInvalidId, ok_t, err_t, kInvalidId, {}});
    sem_.result_cache[key] = id;
    return id;
}

TypeId Resolver::get_or_create_region_ref(NodeId region_node, TypeId elem) {
    if (elem == 0 || elem >= sem_.types.size()) return 0;
    std::string key = std::to_string(region_node) + ":" + std::to_string(elem);
    auto it = sem_.region_ref_cache.find(key);
    if (it != sem_.region_ref_cache.end()) return it->second;

    TypeId id = static_cast<TypeId>(sem_.types.size());
    std::string rname = sem_.region_names.count(region_node) ? sem_.region_names[region_node] : "r";
    std::string disp = "Ref<" + rname + ", " + sem_.type_name(elem) + ">";
    std::string cname = sem_.c_type_name(elem) + "*";
    sem_.types.push_back({TypeKind::RegionRef, disp, cname, region_node, elem, kInvalidId, kInvalidId, {}});
    sem_.region_ref_cache[key] = id;
    return id;
}

NodeId Resolver::lookup_region(const std::string& name) const {
    for (auto it = region_scopes_.rbegin(); it != region_scopes_.rend(); ++it) {
        if (it->first == name) return it->second;
    }
    return kInvalidId;
}

TypeId Resolver::get_or_create_task(NodeId scope_node, TypeId elem) {
    if (elem == 0 || elem >= sem_.types.size()) return 0;
    std::string key = std::to_string(scope_node) + ":" + std::to_string(elem);
    auto it = sem_.task_cache.find(key);
    if (it != sem_.task_cache.end()) return it->second;

    TypeId id = static_cast<TypeId>(sem_.types.size());
    std::string sname = sem_.scope_names.count(scope_node) ? sem_.scope_names[scope_node] : "s";
    std::string disp = "Task<" + sname + ", " + sem_.type_name(elem) + ">";
    std::string cname = "rime_task*";
    sem_.types.push_back({TypeKind::Task, disp, cname, scope_node, elem, kInvalidId, kInvalidId, {}});
    sem_.task_cache[key] = id;
    return id;
}

TypeId Resolver::get_or_create_future(TypeId elem) {
    if (elem == 0 || elem >= sem_.types.size()) return 0;
    std::string key = "future:" + std::to_string(elem);
    auto it = sem_.task_cache.find(key);
    if (it != sem_.task_cache.end()) return it->second;

    TypeId id = static_cast<TypeId>(sem_.types.size());
    std::string disp = "Task<" + sem_.type_name(elem) + ">";
    std::string cname = "rime_task*";
    sem_.types.push_back({TypeKind::Task, disp, cname, kInvalidId, elem, kInvalidId, kInvalidId, {}});
    sem_.task_cache[key] = id;
    return id;
}

TypeId Resolver::get_or_create_channel(TypeId elem) {
    if (elem == 0 || elem >= sem_.types.size()) return 0;
    std::string key = std::to_string(elem);
    auto it = sem_.channel_cache.find(key);
    if (it != sem_.channel_cache.end()) return it->second;

    TypeId id = static_cast<TypeId>(sem_.types.size());
    std::string disp = "Channel<" + sem_.type_name(elem) + ">";
    std::string cname = "rime_chan*";
    sem_.types.push_back({TypeKind::Channel, disp, cname, kInvalidId, elem, kInvalidId, kInvalidId, {}});
    sem_.channel_cache[key] = id;
    return id;
}

TypeId Resolver::get_or_create_vec(TypeId elem) {
    if (elem == 0 || elem >= sem_.types.size()) return 0;
    std::string key = std::to_string(elem);
    auto it = sem_.vec_cache.find(key);
    if (it != sem_.vec_cache.end()) return it->second;

    TypeId id = static_cast<TypeId>(sem_.types.size());
    std::string disp = "Vec<" + sem_.type_name(elem) + ">";
    sem_.types.push_back({TypeKind::Vec, disp, "rime_vec*", kInvalidId, elem, kInvalidId, kInvalidId, {}});
    sem_.vec_cache[key] = id;
    return id;
}

TypeId Resolver::get_or_create_slice(TypeId elem) {
    if (elem == 0 || elem >= sem_.types.size()) return 0;
    std::string key = std::to_string(elem);
    auto it = sem_.slice_cache.find(key);
    if (it != sem_.slice_cache.end()) return it->second;

    TypeId id = static_cast<TypeId>(sem_.types.size());
    std::string disp = "Slice<" + sem_.type_name(elem) + ">";
    sem_.types.push_back({TypeKind::Slice, disp, "rime_slice*", kInvalidId, elem, kInvalidId, kInvalidId, {}});
    sem_.slice_cache[key] = id;
    return id;
}

TypeId Resolver::get_or_create_map(TypeId key, TypeId value) {
    if (key == 0 || key >= sem_.types.size()) return 0;
    if (value == 0 || value >= sem_.types.size()) return 0;
    std::string k = std::to_string(key) + "_" + std::to_string(value);
    auto it = sem_.map_cache.find(k);
    if (it != sem_.map_cache.end()) return it->second;

    TypeId id = static_cast<TypeId>(sem_.types.size());
    std::string disp = "Map<" + sem_.type_name(key) + ", " + sem_.type_name(value) + ">";
    sem_.types.push_back({TypeKind::Map, disp, "rime_map*", kInvalidId, value, kInvalidId, key, {}});
    sem_.map_cache[k] = id;
    return id;
}

TypeId Resolver::get_or_create_array(TypeId elem, uint32_t len) {
    if (elem == 0 || elem >= sem_.types.size()) return 0;
    std::string key = std::to_string(elem) + ":" + std::to_string(len);
    auto it = sem_.array_cache.find(key);
    if (it != sem_.array_cache.end()) return it->second;

    TypeId id = static_cast<TypeId>(sem_.types.size());
    std::string disp = "[" + sem_.type_name(elem) + "; " + std::to_string(len) + "]";
    std::string cname = "rm_array_" + std::to_string(id);
    uint32_t si = static_cast<uint32_t>(sem_.structs.size());
    sem_.types.push_back({TypeKind::Struct, disp, cname, si, elem, kInvalidId, kInvalidId, {}, len, true});
    StructInfo st;
    st.name = disp;
    st.c_name = cname;
    st.decl_node = kInvalidId;
    st.type_id = id;
    st.is_c_repr = false;
    for (uint32_t i = 0; i < len; ++i) {
        st.fields.push_back({std::to_string(i), elem, true});
    }
    sem_.structs.push_back(std::move(st));
    sem_.array_cache[key] = id;
    return id;
}

NodeId Resolver::lookup_conc_scope(const std::string& name) const {
    for (auto it = conc_scopes_.rbegin(); it != conc_scopes_.rend(); ++it) {
        if (it->first == name) return it->second;
    }
    return kInvalidId;
}

TypeId Resolver::get_or_create_fn_type(const std::vector<TypeId>& params, TypeId ret) {
    if (ret == 0 || ret >= sem_.types.size()) return 0;
    std::string key = std::to_string(ret);
    std::string disp = "fn(";
    for (size_t i = 0; i < params.size(); ++i) {
        if (i > 0) {
            key += ",";
            disp += ", ";
        }
        key += std::to_string(params[i]);
        disp += sem_.type_name(params[i]);
    }
    key += ")->" + std::to_string(ret);
    disp += ") -> " + sem_.type_name(ret);
    auto it = sem_.fn_type_cache.find(key);
    if (it != sem_.fn_type_cache.end()) return it->second;

    TypeId id = static_cast<TypeId>(sem_.types.size());
    TypeInfo ti;
    ti.kind = TypeKind::Function;
    ti.name = disp;
    ti.c_name = "void*";
    ti.elem_type = ret;
    ti.param_types = params;
    sem_.types.push_back(std::move(ti));
    sem_.fn_type_cache[key] = id;
    return id;
}

TypeId Resolver::resolve_type_ref(TypeRefId tid) {
    if (tid == kInvalidId || tid >= ast_.types.size()) return 0;
    const auto& tr = ast_.types[tid];
    if (tr.kind == TypeRefKind::Unit) return sem_.unit_type();
    if (tr.kind == TypeRefKind::Function) {
        std::vector<TypeId> params;
        TypeId ret = sem_.unit_type();
        if (tr.args_len > 0) {
            for (uint32_t i = 0; i + 1 < tr.args_len; ++i) {
                params.push_back(resolve_type_ref(ast_.type_ids[tr.args_start + i]));
            }
            ret = resolve_type_ref(ast_.type_ids[tr.args_start + tr.args_len - 1]);
        }
        return get_or_create_fn_type(params, ret);
    }
    if (tr.kind == TypeRefKind::Option) {
        TypeId inner = resolve_type_ref(ast_.type_ids[tr.args_start]);
        return get_or_create_option(inner);
    }
    if (tr.kind == TypeRefKind::Array) {
        TypeId elem = resolve_type_ref(ast_.type_ids[tr.args_start]);
        if (elem == sem_.unit_type()) {
            diags_.error("E0300", "array element type cannot be '()'", tr.span);
            return 0;
        }
        return get_or_create_array(elem, tr.array_len);
    }
    if (tr.kind == TypeRefKind::Generic) {
        std::string name(src_.slice(tr.name));
        std::vector<TypeId> args;
        for (uint32_t i = 0; i < tr.args_len; ++i) {
            args.push_back(resolve_type_ref(ast_.type_ids[tr.args_start + i]));
        }
        if (name == "Option") {
            if (args.size() != 1) {
                diags_.error("E0300", "Option<T> expects exactly 1 type argument", tr.span);
                return 0;
            }
            return get_or_create_option(args[0]);
        }
        if (name == "Result") {
            if (args.size() != 2) {
                diags_.error("E0300", "Result<T, E> expects exactly 2 type arguments", tr.span);
                return 0;
            }
            return get_or_create_result(args[0], args[1]);
        }
        if (name == "Channel") {
            if (args.size() != 1) {
                diags_.error("E0300", "Channel<T> expects exactly 1 type argument", tr.span);
                return 0;
            }
            sem_.uses_concurrency = true;
            return get_or_create_channel(args[0]);
        }
        if (name == "Vec") {
            if (args.size() != 1) {
                diags_.error("E0300", "Vec<T> expects exactly 1 type argument", tr.span);
                return 0;
            }
            if (args[0] == sem_.unit_type()) {
                diags_.error("E0300", "Vec element type cannot be '()'", tr.span);
                return 0;
            }
            return get_or_create_vec(args[0]);
        }
        if (name == "Slice") {
            if (args.size() != 1) {
                diags_.error("E0300", "Slice<T> expects exactly 1 type argument", tr.span);
                return 0;
            }
            return get_or_create_slice(args[0]);
        }
        if (name == "Map") {
            if (args.size() != 2) {
                diags_.error("E0300", "Map<K, V> expects exactly 2 type arguments", tr.span);
                return 0;
            }
            return get_or_create_map(args[0], args[1]);
        }
        uint32_t git = find_gen_struct_in_scope(name);
        if (git != kInvalidId) {
            return instantiate_struct(git, args, tr.span);
        }
        diags_.error("E0201", "unknown generic type '" + name + "'", tr.span);
        return 0;
    }

    std::string name(src_.slice(tr.name));
    if (active_subst_) {
        auto sit = active_subst_->find(name);
        if (sit != active_subst_->end()) return sit->second;
    }
    TypeId resolved_tid = find_type_in_scope(name);
    if (resolved_tid == kInvalidId) {
        diags_.error("E0201", "unknown type '" + name + "'", tr.span);
        return 0;
    }
    return resolved_tid;
}

TypeId Resolver::instantiate_struct(uint32_t gen_idx, const std::vector<TypeId>& args, Span sp) {
    const auto& gt = sem_.gen_structs[gen_idx];
    if (args.size() != gt.param_names.size()) {
        diags_.error("E0310",
                     "generic struct '" + gt.name + "' expects " + std::to_string(gt.param_names.size()) +
                         " type argument(s), got " + std::to_string(args.size()),
                     sp);
        return 0;
    }
    std::ostringstream key_ss;
    key_ss << gen_idx;
    for (TypeId a : args) key_ss << "_" << a;
    std::string key = key_ss.str();
    auto cit = sem_.struct_inst_cache.find(key);
    if (cit != sem_.struct_inst_cache.end()) return cit->second;

    std::unordered_map<std::string, TypeId> subst;
    std::string disp = gt.name + "<";
    std::string cname = "rm_" + gt.name;
    for (size_t i = 0; i < args.size(); ++i) {
        if (i > 0) disp += ", ";
        disp += sem_.type_name(args[i]);
        cname += "_" + sanitize_c_name(sem_.type_name(args[i]));
        subst[gt.param_names[i]] = args[i];
    }
    disp += ">";
    cname += "_s" + std::to_string(sem_.structs.size());

    uint32_t si = static_cast<uint32_t>(sem_.structs.size());
    TypeId tid = static_cast<TypeId>(sem_.types.size());
    sem_.types.push_back({TypeKind::Struct, disp, cname, si, kInvalidId, kInvalidId, kInvalidId, {}});
    sem_.struct_inst_cache[key] = tid;
    sem_.structs.push_back({disp, cname, gt.decl_node, tid, false, {}});

    // Resolve fields under substitution
    const auto* prev = active_subst_;
    active_subst_ = &subst;
    const auto& n = ast_.nodes[gt.decl_node];
    TypeScopeGuard type_guard(type_lookup_module_, n.module_idx);
    std::vector<StructInfo::Field> fields;
    for (uint32_t i = 0; i < n.aux_len; ++i) {
        const auto& fd = ast_.fields[n.aux_start + i];
        std::string fname(src_.slice(fd.name));
        TypeId ft = resolve_type_ref(fd.type);
        fields.push_back({fname, ft, fd.is_pub});
    }
    active_subst_ = prev;
    sem_.structs[si].fields = std::move(fields);
    return tid;
}

uint32_t Resolver::instantiate_fn(uint32_t gen_idx, const std::vector<TypeId>& args, Span call_span) {
    const auto& gt = sem_.gen_fns[gen_idx];
    if (args.size() != gt.type_params.size()) {
        diags_.error("E0311",
                     "generic function '" + gt.name + "' expects " + std::to_string(gt.type_params.size()) +
                         " type argument(s), got " + std::to_string(args.size()),
                     call_span);
        return kInvalidId;
    }

    // Verify trait bounds at instantiation site
    for (size_t i = 0; i < args.size(); ++i) {
        if (!gt.type_bounds[i].empty() && args[i] != 0) {
            if (!sem_.type_implements_trait(args[i], gt.type_bounds[i])) {
                diags_.error("E0312",
                             "type '" + sem_.type_name(args[i]) + "' does not implement trait '" +
                                 gt.type_bounds[i] + "' required by '" + gt.name + "'",
                             call_span);
                return kInvalidId;
            }
        }
    }

    std::ostringstream key_ss;
    key_ss << gen_idx;
    for (TypeId a : args) key_ss << "_" << a;
    std::string key = key_ss.str();
    auto cit = sem_.fn_inst_cache.find(key);
    if (cit != sem_.fn_inst_cache.end()) return cit->second;

    std::unordered_map<std::string, TypeId> subst;
    std::string cname = "rm_fn_" + gt.name + "_g" + std::to_string(sem_.functions.size());
    for (size_t i = 0; i < args.size(); ++i) {
        subst[gt.type_params[i]] = args[i];
    }

    const auto* prev = active_subst_;
    active_subst_ = &subst;
    const auto& n = ast_.nodes[gt.decl_node];
    TypeScopeGuard type_guard(type_lookup_module_, n.module_idx);
    FnSig sig;
    sig.name = gt.name;
    sig.c_name = cname;
    sig.decl_node = gt.decl_node;
    sig.is_pub = gt.is_pub;
    sig.is_comptime = gt.is_comptime;
    sig.is_async = gt.is_async;
    sig.type_subst = subst;
    sig.ret_type = resolve_type_ref(n.type_ref);
    for (uint32_t p = 0; p < n.aux_len; ++p) {
        const auto& pd = ast_.params[n.aux_start + p];
        sig.param_modes.push_back(pd.mode);
        sig.param_names.emplace_back(src_.slice(pd.name));
        sig.param_types.push_back(resolve_type_ref(pd.type));
    }
    active_subst_ = prev;

    uint32_t fi = static_cast<uint32_t>(sem_.functions.size());
    sem_.fn_inst_cache[key] = fi;
    sem_.functions.push_back(std::move(sig));
    pending_fn_checks_.push_back(fi);
    return fi;
}

void Resolver::collect_declarations() {
    const auto& prog = ast_.nodes[ast_.root];

    // Pass 1: register type names, generic struct templates, traits
    for (uint32_t i = 0; i < prog.list_len; ++i) {
        NodeId id = ast_.node_ids[prog.list_start + i];
        const auto& n = ast_.nodes[id];
        std::string name(src_.slice(n.name));
        if (n.kind == NodeKind::CIncludeDecl) {
            std::string_view text = src_.slice(n.name);
            if (text.size() >= 2 && text.front() == '"' && text.back() == '"') {
                text = text.substr(1, text.size() - 2);
            }
            sem_.c_includes.emplace_back(text);
            continue;
        }
        TypeScopeGuard type_guard(type_lookup_module_, n.module_idx);
        if (n.kind == NodeKind::StructDecl) {
            const bool scoped = (n.module_idx != kInvalidId);
            if (n.gen_len > 0) {
                GenericStructTemplate gt{name, id, {}};
                for (uint32_t g = 0; g < n.gen_len; ++g) {
                    gt.param_names.emplace_back(src_.slice(ast_.gen_params[n.gen_start + g].name));
                }
                if (scoped) {
                    if (sem_.gen_struct_by_mod[n.module_idx].count(name)) {
                        diags_.error("E0202", "duplicate type '" + name + "'", n.name);
                        continue;
                    }
                    sem_.gen_struct_by_mod[n.module_idx][name] = static_cast<uint32_t>(sem_.gen_structs.size());
                } else {
                    sem_.gen_struct_by_name[name] = static_cast<uint32_t>(sem_.gen_structs.size());
                }
                sem_.gen_structs.push_back(std::move(gt));
                continue;
            }
            bool duplicate = scoped ? (sem_.type_by_mod[n.module_idx].count(name) > 0)
                                     : (sem_.type_by_name.count(name) > 0);
            if (duplicate) {
                diags_.error("E0202", "duplicate type '" + name + "'", n.name);
                continue;
            }
            uint32_t si = static_cast<uint32_t>(sem_.structs.size());
            TypeId tid = static_cast<TypeId>(sem_.types.size());
            std::string cname = scoped ? ("rm_" + name + "_m" + std::to_string(n.module_idx))
                                        : ("rm_" + name);
            bool is_c_repr = false;
            if (n.c_name.len() > 0) {
                if (n.gen_len > 0) {
                    diags_.error("E0135", "'@c_name' cannot be used on generic struct '" + name + "'", n.c_name);
                } else {
                    std::string_view text = src_.slice(n.c_name);
                    if (text.size() >= 2 && text.front() == '"' && text.back() == '"') {
                        text = text.substr(1, text.size() - 2);
                    }
                    if (text.empty()) {
                        diags_.error("E0136", "'@c_name' requires a non-empty C type name", n.c_name);
                    } else {
                        cname = std::string(text);
                        is_c_repr = true;
                    }
                }
            }
            sem_.types.push_back({TypeKind::Struct, name, cname, si, kInvalidId, kInvalidId, kInvalidId, {}});
            if (scoped) sem_.type_by_mod[n.module_idx][name] = tid;
            else sem_.type_by_name[name] = tid;
            sem_.structs.push_back({name, cname, id, tid, is_c_repr, {}});
        } else if (n.kind == NodeKind::EnumDecl) {
            const bool scoped = (n.module_idx != kInvalidId);
            bool duplicate = scoped ? (sem_.type_by_mod[n.module_idx].count(name) > 0)
                                     : (sem_.type_by_name.count(name) > 0);
            if (duplicate) {
                diags_.error("E0202", "duplicate type '" + name + "'", n.name);
                continue;
            }
            uint32_t ei = static_cast<uint32_t>(sem_.enums.size());
            TypeId tid = static_cast<TypeId>(sem_.types.size());
            std::string cname = scoped ? ("rm_" + name + "_m" + std::to_string(n.module_idx))
                                        : ("rm_" + name);
            sem_.types.push_back({TypeKind::Enum, name, cname, ei, kInvalidId, kInvalidId, kInvalidId, {}});
            if (scoped) sem_.type_by_mod[n.module_idx][name] = tid;
            else sem_.type_by_name[name] = tid;
            sem_.enums.push_back({name, cname, id, tid, false, {}});
        } else if (n.kind == NodeKind::TraitDecl) {
            if (sem_.trait_by_name.count(name)) {
                diags_.error("E0313", "duplicate trait '" + name + "'", n.name);
                continue;
            }
            TraitInfo ti;
            ti.name = name;
            ti.decl_node = id;
            for (uint32_t m = 0; m < n.list_len; ++m) {
                const auto& mn = ast_.nodes[ast_.node_ids[n.list_start + m]];
                TraitInfo::MethodSig ms;
                ms.name = std::string(src_.slice(mn.name));
                ms.ret_type_ref = mn.type_ref;
                for (uint32_t p = 0; p < mn.aux_len; ++p) {
                    const auto& pd = ast_.params[mn.aux_start + p];
                    if (pd.is_self && p == 0) {
                        ms.has_self = true;
                        ms.self_mode = pd.mode;
                    } else {
                        ms.param_modes.push_back(pd.mode);
                        ms.param_names.emplace_back(src_.slice(pd.name));
                        ms.param_type_refs.push_back(pd.type);
                    }
                }
                ti.methods.push_back(std::move(ms));
            }
            sem_.trait_by_name[name] = static_cast<uint32_t>(sem_.traits.size());
            sem_.traits.push_back(std::move(ti));
        }
    }

    // Pass 2: concrete struct fields & enum variants
    for (size_t si = 0; si < sem_.structs.size(); ++si) {
        if (sem_.structs[si].decl_node == kInvalidId) continue;
        const NodeId decl_node = sem_.structs[si].decl_node;
        const auto& n = ast_.nodes[decl_node];
        TypeScopeGuard type_guard(type_lookup_module_, n.module_idx);
        for (uint32_t i = 0; i < n.aux_len; ++i) {
            const auto& fd = ast_.fields[n.aux_start + i];
            std::string fname(src_.slice(fd.name));
            for (const auto& existing : sem_.structs[si].fields) {
                if (existing.name == fname) {
                    diags_.error("E0203", "duplicate field '" + fname + "' in struct '" + sem_.structs[si].name + "'", fd.name);
                }
            }
            TypeId ft = resolve_type_ref(fd.type);
            sem_.structs[si].fields.push_back({fname, ft, fd.is_pub});
        }
    }
    for (auto& en : sem_.enums) {
        const auto& n = ast_.nodes[en.decl_node];
        TypeScopeGuard type_guard(type_lookup_module_, n.module_idx);
        for (uint32_t i = 0; i < n.aux_len; ++i) {
            const auto& vd = ast_.variants[n.aux_start + i];
            std::string vname(src_.slice(vd.name));
            for (const auto& existing : en.variants) {
                if (existing.name == vname) {
                    diags_.error("E0204", "duplicate variant '" + vname + "' in enum '" + en.name + "'", vd.name);
                }
            }
            TypeId pt = (vd.payload_type != kInvalidId) ? resolve_type_ref(vd.payload_type) : kInvalidId;
            if (pt != kInvalidId) en.has_payload = true;
            en.variants.push_back({vname, pt, i});
        }
    }

    // Pass 3: functions (concrete & generic templates), consts, impl blocks
    for (uint32_t i = 0; i < prog.list_len; ++i) {
        NodeId id = ast_.node_ids[prog.list_start + i];
        const auto& n = ast_.nodes[id];
        TypeScopeGuard type_guard(type_lookup_module_, n.module_idx);
        std::string name(src_.slice(n.name));
        // Module-owned items are registered per-module so same-module calls
        // resolve while the flat namespace remains for main-file items.
        bool scoped = (n.module_idx != kInvalidId);
        if (n.kind == NodeKind::FnDecl) {
            if (n.is_extern && n.gen_len > 0) {
                diags_.error("E0207", "extern \"C\" function '" + name + "' cannot be generic", n.name);
                continue;
            }
            if (n.gen_len > 0) {
                GenericFnTemplate gt{name, id, n.visibility, n.is_pub(), n.is_comptime, n.is_async, {}, {}};
                for (uint32_t g = 0; g < n.gen_len; ++g) {
                    const auto& gp = ast_.gen_params[n.gen_start + g];
                    gt.type_params.emplace_back(src_.slice(gp.name));
                    gt.type_bounds.emplace_back(gp.bound.len() > 0 ? src_.slice(gp.bound) : std::string_view{});
                }
                if (scoped) {
                    if (sem_.gen_fn_by_mod[n.module_idx].count(name)) {
                        diags_.error("E0205", "duplicate generic function '" + name + "' in module", n.name);
                        continue;
                    }
                    sem_.gen_fn_by_mod[n.module_idx][name] = static_cast<uint32_t>(sem_.gen_fns.size());
                } else {
                    sem_.gen_fn_by_name[name] = static_cast<uint32_t>(sem_.gen_fns.size());
                }
                sem_.gen_fns.push_back(std::move(gt));
                continue;
            }
            if (scoped ? sem_.fn_by_mod[n.module_idx].count(name) : sem_.fn_by_name.count(name)) {
                diags_.error("E0205", "duplicate function '" + name + "'", n.name);
                continue;
            }
            FnSig sig;
            sig.name = name;
            sig.c_name = n.is_extern ? name
                                     : (scoped ? ("rm_fn_" + name + "_m" + std::to_string(n.module_idx))
                                               : ("rm_fn_" + name));
            sig.decl_node = id;
            sig.visibility = n.visibility;
            sig.is_pub = n.is_pub();
            sig.is_comptime = n.is_comptime;
            sig.is_unsafe = n.is_unsafe;
            sig.is_async = n.is_async;
            sig.is_extern = n.is_extern;
            sig.contracts = n.contracts;
            sig.ret_type = resolve_type_ref(n.type_ref);
            for (uint32_t p = 0; p < n.aux_len; ++p) {
                const auto& pd = ast_.params[n.aux_start + p];
                sig.param_modes.push_back(pd.mode);
                sig.param_names.emplace_back(src_.slice(pd.name));
                sig.param_types.push_back(resolve_type_ref(pd.type));
            }
            uint32_t fi = static_cast<uint32_t>(sem_.functions.size());
            if (scoped) sem_.fn_by_mod[n.module_idx][name] = fi;
            else sem_.fn_by_name[name] = fi;
            sem_.functions.push_back(std::move(sig));
            pending_fn_checks_.push_back(fi);
        } else if (n.kind == NodeKind::ConstDecl) {
            if (scoped ? sem_.const_by_mod[n.module_idx].count(name) : sem_.const_by_name.count(name)) {
                diags_.error("E0206", "duplicate const '" + name + "'", n.name);
                continue;
            }
            ConstInfo ci;
            ci.name = name;
            ci.decl_node = id;
            ci.init_node = n.a;
            ci.visibility = n.visibility;
            ci.type_id = (n.type_ref != kInvalidId) ? resolve_type_ref(n.type_ref) : kInvalidId;
            if (scoped) sem_.const_by_mod[n.module_idx][name] = static_cast<uint32_t>(sem_.consts.size());
            else sem_.const_by_name[name] = static_cast<uint32_t>(sem_.consts.size());
            sem_.consts.push_back(std::move(ci));
        } else if (n.kind == NodeKind::ImplBlock) {
            std::string trait_name(src_.slice(n.extra_name));
            std::string target_name(src_.slice(n.name));
            if (!sem_.trait_by_name.count(trait_name)) {
                diags_.error("E0314", "unknown trait '" + trait_name + "'", n.extra_name);
                continue;
            }
            TypeId target_tid = find_type_in_scope(target_name);
            if (target_tid == kInvalidId) {
                diags_.error("E0315", "unknown target type '" + target_name + "' in impl", n.name);
                continue;
            }
            ImplEntry imp;
            imp.trait_name = trait_name;
            imp.target_type = target_tid;
            for (uint32_t m = 0; m < n.list_len; ++m) {
                NodeId mid = ast_.node_ids[n.list_start + m];
                const auto& mn = ast_.nodes[mid];
                std::string mname(src_.slice(mn.name));
                FnSig sig;
                sig.name = mname;
                sig.c_name = "rm_impl_" + sanitize_c_name(target_name) + "_" + mname + "_" + std::to_string(sem_.functions.size());
                sig.decl_node = mid;
                sig.is_pub = mn.is_pub();
                sig.is_method = true;
                sig.self_type = target_tid;
                sig.ret_type = resolve_type_ref(mn.type_ref);
                for (uint32_t p = 0; p < mn.aux_len; ++p) {
                    const auto& pd = ast_.params[mn.aux_start + p];
                    sig.param_modes.push_back(pd.mode);
                    sig.param_names.emplace_back(src_.slice(pd.name));
                    sig.param_types.push_back(pd.is_self ? target_tid : resolve_type_ref(pd.type));
                }
                uint32_t fi = static_cast<uint32_t>(sem_.functions.size());
                imp.methods[mname] = fi;
                sem_.functions.push_back(std::move(sig));
                pending_fn_checks_.push_back(fi);
            }
            check_impl_conformance(imp, n.span);
            sem_.impls.push_back(std::move(imp));
        }
    }

    // Pass 4: validate structs that cross the C ABI (`@c_name` or used by an
    // `extern "C"` signature). Only scalar and str fields are representable.
    auto is_c_abi_field_type = [&](TypeId ft) {
        if (ft >= sem_.types.size()) return false;
        switch (sem_.types[ft].kind) {
            case TypeKind::Bool:
            case TypeKind::Char:
            case TypeKind::I8: case TypeKind::I16: case TypeKind::I32:
            case TypeKind::I64: case TypeKind::Isize:
            case TypeKind::U8: case TypeKind::U16: case TypeKind::U32:
            case TypeKind::U64: case TypeKind::Usize:
            case TypeKind::F32: case TypeKind::F64:
            case TypeKind::Str:
            case TypeKind::CStr:
                return true;
            default:
                return false;
        }
    };
    std::unordered_set<uint32_t> checked_c_structs;
    auto check_struct_for_c_abi = [&](uint32_t si) {
        if (si >= sem_.structs.size() || !checked_c_structs.insert(si).second) return;
        const auto& st = sem_.structs[si];
        const auto& sn = ast_.nodes[st.decl_node];
        if (st.fields.empty()) {
            diags_.error("E0145", "struct '" + st.name + "' has no fields and cannot cross the C ABI", sn.name);
            return;
        }
        for (const auto& f : st.fields) {
            if (!is_c_abi_field_type(f.type_id)) {
                diags_.error("E0145",
                             "struct '" + st.name + "' field '" + f.name + "' has type '" +
                                 sem_.type_name(f.type_id) + "', which cannot cross the C ABI",
                             sn.name);
            }
        }
    };
    for (uint32_t si = 0; si < sem_.structs.size(); ++si) {
        if (sem_.structs[si].is_c_repr) check_struct_for_c_abi(si);
    }
    for (const auto& fn : sem_.functions) {
        if (!fn.is_extern) continue;
        auto check_extern_type = [&](TypeId t) {
            if (t < sem_.types.size() && sem_.types[t].kind == TypeKind::Struct) {
                check_struct_for_c_abi(sem_.types[t].decl_id);
            }
        };
        check_extern_type(fn.ret_type);
        for (TypeId pt : fn.param_types) check_extern_type(pt);
    }
}

void Resolver::check_impl_conformance(const ImplEntry& impl, Span impl_span) {
    const auto& tr = sem_.traits[sem_.trait_by_name[impl.trait_name]];
    for (const auto& req : tr.methods) {
        auto mit = impl.methods.find(req.name);
        if (mit == impl.methods.end()) {
            diags_.error("E0316",
                         "impl '" + impl.trait_name + "' for '" + sem_.type_name(impl.target_type) +
                             "' is missing method '" + req.name + "'",
                         impl_span);
            continue;
        }
        const auto& actual = sem_.functions[mit->second];
        size_t expected_params = req.param_names.size() + (req.has_self ? 1 : 0);
        if (actual.param_types.size() != expected_params) {
            diags_.error("E0317",
                         "method '" + req.name + "' parameter count mismatch in impl '" + impl.trait_name + "'",
                         ast_.nodes[actual.decl_node].name);
        }
    }
}

bool Resolver::eval_comptime_expr(NodeId id, ComptimeValue& out,
                                  std::unordered_map<std::string, ComptimeValue>& env,
                                  int& steps) {
    if (id == kInvalidId) return false;
    if (++steps > kMaxComptimeSteps) {
        diags_.error("E0330", "comptime evaluation exceeded step limit", ast_.nodes[id].span);
        return false;
    }
    const auto& n = ast_.nodes[id];
    switch (n.kind) {
        case NodeKind::IntLit:
            out.is_bool = false;
            return parse_int_literal(src_.slice(n.span), out.int_val);
        case NodeKind::BoolLit:
            out.is_bool = true;
            out.bool_val = n.bool_val;
            return true;
        case NodeKind::Ident: {
            std::string name(src_.slice(n.name));
            auto it = env.find(name);
            if (it != env.end()) { out = it->second; return true; }
            uint32_t cid = find_const_in_scope(name);
            if (cid != kInvalidId) {
                const auto& c = sem_.consts[cid];
                out.is_bool = c.is_bool;
                out.int_val = c.int_val;
                out.bool_val = c.bool_val;
                return true;
            }
            return false;
        }
        case NodeKind::Unary: {
            ComptimeValue sub;
            if (!eval_comptime_expr(n.a, sub, env, steps)) return false;
            if (n.un_op == UnOp::Neg) { out = {false, -sub.int_val, false}; return true; }
            if (n.un_op == UnOp::Not) { out = {true, 0, !sub.bool_val}; return true; }
            out = {false, ~sub.int_val, false};
            return true;
        }
        case NodeKind::Binary: {
            ComptimeValue a, b;
            if (!eval_comptime_expr(n.a, a, env, steps) || !eval_comptime_expr(n.b, b, env, steps)) return false;
            switch (n.bin_op) {
                case BinOp::Add: out = {false, a.int_val + b.int_val, false}; return true;
                case BinOp::Sub: out = {false, a.int_val - b.int_val, false}; return true;
                case BinOp::Mul: out = {false, a.int_val * b.int_val, false}; return true;
                case BinOp::Div: if (b.int_val == 0) return false; out = {false, a.int_val / b.int_val, false}; return true;
                case BinOp::Mod: if (b.int_val == 0) return false; out = {false, a.int_val % b.int_val, false}; return true;
                case BinOp::Eq: out = {true, 0, a.is_bool ? (a.bool_val == b.bool_val) : (a.int_val == b.int_val)}; return true;
                case BinOp::Ne: out = {true, 0, a.is_bool ? (a.bool_val != b.bool_val) : (a.int_val != b.int_val)}; return true;
                case BinOp::Lt: out = {true, 0, a.int_val < b.int_val}; return true;
                case BinOp::Le: out = {true, 0, a.int_val <= b.int_val}; return true;
                case BinOp::Gt: out = {true, 0, a.int_val > b.int_val}; return true;
                case BinOp::Ge: out = {true, 0, a.int_val >= b.int_val}; return true;
                case BinOp::And: out = {true, 0, a.bool_val && b.bool_val}; return true;
                case BinOp::Or: out = {true, 0, a.bool_val || b.bool_val}; return true;
                default: return false;
            }
        }
        case NodeKind::Call: {
            const auto& callee = ast_.nodes[n.a];
            if (callee.kind != NodeKind::Ident) return false;
            std::string fname(src_.slice(callee.name));
            uint32_t comptime_fn = find_fn_in_scope(fname);
            if (comptime_fn == kInvalidId || !sem_.functions[comptime_fn].is_comptime) return false;
            std::vector<ComptimeValue> args;
            for (uint32_t i = 0; i < n.list_len; ++i) {
                ComptimeValue av;
                if (!eval_comptime_expr(ast_.node_ids[n.list_start + i], av, env, steps)) return false;
                args.push_back(av);
            }
            return eval_comptime_fn(comptime_fn, args, out, steps, n.span);
        }
        default:
            return false;
    }
}

bool Resolver::eval_comptime_block(NodeId block_id, ComptimeValue& out,
                                   std::unordered_map<std::string, ComptimeValue>& env,
                                   int& steps, bool& returned) {
    if (block_id == kInvalidId) return false;
    const auto& b = ast_.nodes[block_id];
    for (uint32_t i = 0; i < b.list_len; ++i) {
        if (++steps > kMaxComptimeSteps) {
            diags_.error("E0330", "comptime evaluation exceeded step limit", b.span);
            return false;
        }
        NodeId sid = ast_.node_ids[b.list_start + i];
        const auto& s = ast_.nodes[sid];
        if (s.kind == NodeKind::LetStmt || s.kind == NodeKind::VarStmt) {
            ComptimeValue v;
            if (!eval_comptime_expr(s.a, v, env, steps)) return false;
            env[std::string(src_.slice(s.name))] = v;
        } else if (s.kind == NodeKind::ReturnStmt) {
            if (s.a != kInvalidId && !eval_comptime_expr(s.a, out, env, steps)) return false;
            returned = true;
            return true;
        } else if (s.kind == NodeKind::IfStmt) {
            ComptimeValue c;
            if (!eval_comptime_expr(s.a, c, env, steps)) return false;
            if (c.bool_val) {
                if (!eval_comptime_block(s.b, out, env, steps, returned)) return false;
            } else if (s.c != kInvalidId) {
                if (ast_.nodes[s.c].kind == NodeKind::IfStmt) {
                    ComptimeValue dummy;
                    Node wrap; wrap.kind = NodeKind::Block;
                    // direct eval of else-if via tiny recursion
                    auto eval_if = [&](auto&& self, NodeId if_id) -> bool {
                        const auto& ix = ast_.nodes[if_id];
                        ComptimeValue ic;
                        if (!eval_comptime_expr(ix.a, ic, env, steps)) return false;
                        if (ic.bool_val) return eval_comptime_block(ix.b, out, env, steps, returned);
                        if (ix.c != kInvalidId) {
                            if (ast_.nodes[ix.c].kind == NodeKind::IfStmt) return self(self, ix.c);
                            return eval_comptime_block(ix.c, out, env, steps, returned);
                        }
                        return true;
                    };
                    (void)dummy; (void)wrap;
                    if (!eval_if(eval_if, s.c)) return false;
                } else {
                    if (!eval_comptime_block(s.c, out, env, steps, returned)) return false;
                }
            }
            if (returned) return true;
        } else if (s.kind == NodeKind::WhileStmt) {
            while (true) {
                ComptimeValue c;
                if (!eval_comptime_expr(s.a, c, env, steps)) return false;
                if (!c.bool_val) break;
                if (!eval_comptime_block(s.b, out, env, steps, returned)) return false;
                if (returned) return true;
            }
        } else if (s.kind == NodeKind::ExprStmt) {
            const auto& e = ast_.nodes[s.a];
            if (e.kind == NodeKind::Binary && is_assign_op(e.bin_op) && ast_.nodes[e.a].kind == NodeKind::Ident) {
                std::string name(src_.slice(ast_.nodes[e.a].name));
                ComptimeValue rv;
                if (!eval_comptime_expr(e.b, rv, env, steps)) return false;
                auto& lv = env[name];
                if (e.bin_op == BinOp::Assign) lv = rv;
                else if (e.bin_op == BinOp::AddAssign) lv.int_val += rv.int_val;
                else if (e.bin_op == BinOp::SubAssign) lv.int_val -= rv.int_val;
                else if (e.bin_op == BinOp::MulAssign) lv.int_val *= rv.int_val;
                else if (e.bin_op == BinOp::DivAssign && rv.int_val != 0) lv.int_val /= rv.int_val;
            } else if (i + 1 == b.list_len) {
                if (!eval_comptime_expr(s.a, out, env, steps)) return false;
            }
        }
    }
    return true;
}

bool Resolver::eval_comptime_fn(uint32_t fn_idx, const std::vector<ComptimeValue>& args,
                                ComptimeValue& out, int& steps, Span call_span) {
    const auto& sig = sem_.functions[fn_idx];
    if (args.size() != sig.param_names.size()) return false;
    std::unordered_map<std::string, ComptimeValue> env;
    for (size_t i = 0; i < args.size(); ++i) env[sig.param_names[i]] = args[i];
    bool returned = false;
    if (!eval_comptime_block(ast_.nodes[sig.decl_node].b, out, env, steps, returned)) {
        return false;
    }
    (void)call_span;
    return true;
}

void Resolver::check_const(ConstInfo& ci) {
    const auto& n = ast_.nodes[ci.decl_node];
    if (n.a == kInvalidId) return;
    const auto& init_n = ast_.nodes[n.a];
    if (init_n.kind == NodeKind::ArrayLit) {
        if (ci.type_id == kInvalidId || ci.type_id == 0) {
            TypeId elem = 0;
            if (init_n.list_len > 0) {
                switch (ast_.nodes[ast_.node_ids[init_n.list_start]].kind) {
                    case NodeKind::IntLit: elem = sem_.i32_type(); break;
                    case NodeKind::BoolLit: elem = sem_.bool_type(); break;
                    case NodeKind::FloatLit: elem = sem_.f64_type(); break;
                    case NodeKind::StringLit: elem = sem_.str_type(); break;
                    default: break;
                }
            }
            if (elem == 0) {
                diags_.error("E0211", "const '" + ci.name + "' initializer must be a compile-time constant expression", init_n.span);
                ci.type_id = 0;
                return;
            }
            ci.type_id = get_or_create_array(elem, init_n.list_len);
        }
        if (sem_.is_array(ci.type_id)) {
            if (init_n.list_len != sem_.types[ci.type_id].array_len) {
                diags_.error("E0220",
                             "type mismatch: expected '" + sem_.type_name(ci.type_id) + "', found array of " +
                                 std::to_string(init_n.list_len) + " element(s)",
                             init_n.span);
            }
            return;
        }
    }
    if (ci.type_id != kInvalidId && sem_.is_array(ci.type_id)) {
        diags_.error("E0211", "const '" + ci.name + "' initializer must be a compile-time constant expression", init_n.span);
        return;
    }
    // Pre-evaluation runs before any function body, so there is no current
    // function to take a module scope from: names in the initializer resolve
    // in the const's own module.
    struct ConstScopeGuard {
        uint32_t& slot;
        uint32_t prev;
        ~ConstScopeGuard() { slot = prev; }
    } const_scope{const_lookup_module_, const_lookup_module_};
    const_lookup_module_ = n.module_idx;
    std::unordered_map<std::string, ComptimeValue> env;
    int steps = 0;
    ComptimeValue cv;
    if (eval_comptime_expr(n.a, cv, env, steps)) {
        ci.is_bool = cv.is_bool;
        ci.int_val = cv.int_val;
        ci.bool_val = cv.bool_val;
        if (ci.type_id == kInvalidId) ci.type_id = cv.is_bool ? sem_.bool_type() : sem_.i32_type();
        return;
    }
    const auto& val_n = ast_.nodes[n.a];
    if (val_n.kind == NodeKind::FloatLit) {
        ci.is_float = true;
        ci.float_val = std::strtod(strip_underscores(src_.slice(val_n.span)).c_str(), nullptr);
        if (ci.type_id == kInvalidId) ci.type_id = sem_.f64_type();
        return;
    }
    if (val_n.kind == NodeKind::ComptimeExpr) {
        bool ret = false;
        if (eval_comptime_block(val_n.b, cv, env, steps, ret)) {
            ci.is_bool = cv.is_bool;
            ci.int_val = cv.int_val;
            ci.bool_val = cv.bool_val;
            if (ci.type_id == kInvalidId) ci.type_id = cv.is_bool ? sem_.bool_type() : sem_.i32_type();
            return;
        }
    }
    diags_.error("E0211", "const '" + ci.name + "' initializer must be a compile-time constant expression", val_n.span);
    if (ci.type_id == kInvalidId) ci.type_id = 0;
}

const Resolver::VarBinding* Resolver::lookup_var(const std::string& name) const {
    for (auto it = scopes_.rbegin(); it != scopes_.rend(); ++it) {
        for (auto vit = it->rbegin(); vit != it->rend(); ++vit) {
            if (vit->name == name) return &(*vit);
        }
    }
    return nullptr;
}

void Resolver::define_var(const std::string& name, TypeId t, bool is_mut, Span sp) {
    scopes_.back().push_back({name, t, is_mut, sp});
}

bool Resolver::is_mutable_place(NodeId id, std::string* reason) const {
    if (id == kInvalidId) return false;
    const auto& n = ast_.nodes[id];
    if (n.kind == NodeKind::Ident) {
        std::string name(src_.slice(n.name));
        const VarBinding* v = lookup_var(name);
        if (!v) return false;
        if (!v->is_mut) {
            if (reason) *reason = "binding '" + name + "' was declared immutable with 'let'";
            return false;
        }
        return true;
    }
    if (n.kind == NodeKind::FieldAccess) return is_mutable_place(n.a, reason);
    if (reason) *reason = "expression is not an assignable place";
    return false;
}

SemanticInfo Resolver::analyze() {
    if (ast_.root == kInvalidId) return std::move(sem_);
    collect_declarations();
    for (auto& ci : sem_.consts) check_const(ci);

    auto mit = sem_.fn_by_name.find("main");
    if (mit != sem_.fn_by_name.end()) {
        const auto& msig = sem_.functions[mit->second];
        bool ok = msig.param_types.empty() ||
                  (msig.param_types.size() == 1 &&
                   sem_.types[msig.param_types[0]].kind == TypeKind::Args);
        if (!ok) {
            diags_.error("E0238", "main expects 0 parameters or a single 'Args' parameter",
                         ast_.nodes[msig.decl_node].span);
        }
    }

    // Worklist loop: checking a function may instantiate generic functions, pushing more indices!
    for (size_t i = 0; i < pending_fn_checks_.size(); ++i) {
        check_fn_body(pending_fn_checks_[i]);
    }
    return std::move(sem_);
}

void Resolver::check_fn_body(uint32_t fn_idx) {
    current_fn_idx_ = fn_idx;
    awaited_call_ = kInvalidId;
    const auto& sig = sem_.functions[fn_idx];
    current_ret_type_ = sig.ret_type;
    active_subst_ = sig.type_subst.empty() ? nullptr : &sig.type_subst;

    push_scope();
    const auto& n = ast_.nodes[sig.decl_node];
    for (size_t i = 0; i < sig.param_names.size(); ++i) {
        bool is_mut = (sig.param_modes[i] == ParamMode::Inout || sig.param_modes[i] == ParamMode::Move);
        define_var(sig.param_names[i], sig.param_types[i], is_mut, ast_.params[n.aux_start + i].name);
    }
    if (n.b != kInvalidId) {
        const auto& body = ast_.nodes[n.b];
        for (uint32_t i = 0; i < body.list_len; ++i) {
            check_stmt(ast_.node_ids[body.list_start + i]);
        }
    }
    pop_scope();
    active_subst_ = nullptr;
}

void Resolver::check_stmt(NodeId id) {
    if (id == kInvalidId) return;
    const auto& n = ast_.nodes[id];
    switch (n.kind) {
        case NodeKind::Block:
            push_scope();
            for (uint32_t i = 0; i < n.list_len; ++i) {
                check_stmt(ast_.node_ids[n.list_start + i]);
            }
            pop_scope();
            break;
        case NodeKind::LetStmt:
        case NodeKind::VarStmt: {
            TypeId ann = (n.type_ref != kInvalidId) ? resolve_type_ref(n.type_ref) : kInvalidId;
            TypeId init_t = check_expr(n.a, ann);
            TypeId final_t = (ann != kInvalidId) ? ann : init_t;
            if (ann != kInvalidId && init_t != 0 && ann != 0 && init_t != ann) {
                diags_.error("E0220",
                             "type mismatch: expected '" + sem_.type_name(ann) + "', found '" + sem_.type_name(init_t) + "'",
                             ast_.nodes[n.a].span);
            }
            define_var(std::string(src_.slice(n.name)), final_t, n.kind == NodeKind::VarStmt, n.name);
            cur_meta().node_types[id] = final_t;
            break;
        }
        case NodeKind::ReturnStmt: {
            TypeId val_t = (n.a != kInvalidId) ? check_expr(n.a, current_ret_type_) : sem_.unit_type();
            if (val_t != 0 && sem_.types[val_t].kind == TypeKind::Task) {
                NodeId snode = sem_.types[val_t].decl_id;
                if (snode == kInvalidId) {
                    diags_.error("E0502",
                                 "task handle '" + sem_.type_name(val_t) + "' cannot escape via return",
                                 n.a != kInvalidId ? ast_.nodes[n.a].span : n.span,
                                 "await or join the task before returning");
                } else {
                    std::string sname = sem_.scope_names.count(snode) ? sem_.scope_names[snode] : "s";
                    diags_.error("E0502",
                                 "task handle '" + sem_.type_name(val_t) + "' cannot escape owning scope '" +
                                     sname + "' via return",
                                 n.a != kInvalidId ? ast_.nodes[n.a].span : n.span,
                                 "call '.join()' on the task before exiting the scope");
                }
            } else if (val_t != 0 && current_ret_type_ != 0 && val_t != current_ret_type_) {
                diags_.error("E0221",
                             "return type mismatch: expected '" + sem_.type_name(current_ret_type_) +
                                 "', found '" + sem_.type_name(val_t) + "'",
                             n.span);
            }
            break;
        }
        case NodeKind::IfStmt: {
            TypeId ct = check_expr(n.a, sem_.bool_type());
            if (ct != 0 && ct != sem_.bool_type()) {
                diags_.error("E0222", "'if' condition must be bool, found '" + sem_.type_name(ct) + "'", ast_.nodes[n.a].span);
            }
            check_stmt(n.b);
            if (n.c != kInvalidId) check_stmt(n.c);
            break;
        }
        case NodeKind::WhileStmt: {
            TypeId ct = check_expr(n.a, sem_.bool_type());
            if (ct != 0 && ct != sem_.bool_type()) {
                diags_.error("E0223", "'while' condition must be bool, found '" + sem_.type_name(ct) + "'", ast_.nodes[n.a].span);
            }
            ++loop_depth_;
            check_stmt(n.b);
            --loop_depth_;
            break;
        }
        case NodeKind::LoopStmt:
            ++loop_depth_;
            check_stmt(n.b);
            --loop_depth_;
            break;
        case NodeKind::BreakStmt:
            if (loop_depth_ == 0) diags_.error("E0224", "'break' outside of loop", n.span);
            break;
        case NodeKind::ContinueStmt:
            if (loop_depth_ == 0) diags_.error("E0225", "'continue' outside of loop", n.span);
            break;
        case NodeKind::ExprStmt:
            check_expr(n.a);
            break;
        case NodeKind::RegionExpr:
        case NodeKind::ScopeExpr:
        case NodeKind::UnsafeExpr:
            check_expr(id);
            break;
        default:
            break;
    }
}

bool Resolver::unify_type_param(TypeRefId tr_id, TypeId actual,
                                const std::vector<std::string>& tparams,
                                std::unordered_map<std::string, TypeId>& inferred) {
    if (tr_id == kInvalidId || actual == 0) return true;
    const auto& tr = ast_.types[tr_id];
    if (tr.kind == TypeRefKind::Named) {
        std::string nm(src_.slice(tr.name));
        for (const auto& tp : tparams) {
            if (tp == nm) {
                auto it = inferred.find(tp);
                if (it == inferred.end()) {
                    inferred[tp] = actual;
                    return true;
                }
                return it->second == actual;
            }
        }
        return true;
    }
    if (tr.kind == TypeRefKind::Option && sem_.types[actual].kind == TypeKind::Option) {
        return unify_type_param(ast_.type_ids[tr.args_start], sem_.types[actual].elem_type, tparams, inferred);
    }
    if (tr.kind == TypeRefKind::Generic) {
        std::string nm(src_.slice(tr.name));
        if (tr.args_len == 1 &&
            (nm == "Vec" || nm == "Slice" || nm == "Option" || nm == "Channel")) {
            TypeKind want = nm == "Vec"     ? TypeKind::Vec
                          : nm == "Slice"   ? TypeKind::Slice
                          : nm == "Option"  ? TypeKind::Option
                                            : TypeKind::Channel;
            if (sem_.types[actual].kind == want) {
                return unify_type_param(ast_.type_ids[tr.args_start], sem_.types[actual].elem_type,
                                        tparams, inferred);
            }
        }
        if (tr.args_len == 2 && nm == "Result" && sem_.types[actual].kind == TypeKind::Result) {
            return unify_type_param(ast_.type_ids[tr.args_start], sem_.types[actual].elem_type,
                                    tparams, inferred) &&
                   unify_type_param(ast_.type_ids[tr.args_start + 1], sem_.types[actual].err_type,
                                    tparams, inferred);
        }
        if (tr.args_len == 2 && nm == "Map" && sem_.types[actual].kind == TypeKind::Map) {
            return unify_type_param(ast_.type_ids[tr.args_start], sem_.types[actual].key_type,
                                    tparams, inferred) &&
                   unify_type_param(ast_.type_ids[tr.args_start + 1], sem_.types[actual].elem_type,
                                    tparams, inferred);
        }
        return true;
    }
    return true;
}

TypeId Resolver::check_method_call(NodeId id, NodeId receiver, const std::string& mname,
                                   const std::vector<NodeId>& raw_args, Span span) {
    TypeId recv_t = check_expr(receiver);
    if (recv_t == 0) return 0;

    uint32_t fi = sem_.lookup_method(recv_t, mname);
    if (fi == kInvalidId) {
        diags_.error("E0318",
                     "type '" + sem_.type_name(recv_t) + "' has no method '" + mname + "'",
                     span);
        return 0;
    }
    const auto& sig = sem_.functions[fi];
    if (raw_args.size() + 1 != sig.param_types.size()) {
        diags_.error("E0233",
                     "method '" + mname + "' expects " + std::to_string(sig.param_types.size() - 1) +
                         " argument(s), got " + std::to_string(raw_args.size()),
                     span);
        return sig.ret_type;
    }
    // Check mutability if receiver is `inout self`
    if (sig.param_modes[0] == ParamMode::Inout) {
        std::string reason;
        if (!is_mutable_place(receiver, &reason)) {
            diags_.error("E0235", "cannot call 'inout self' method on immutable place: " + reason, ast_.nodes[receiver].span);
        }
    }
    for (size_t i = 0; i < raw_args.size(); ++i) {
        NodeId arg_id = raw_args[i];
        const auto& arg_n = ast_.nodes[arg_id];
        NodeId inner = (arg_n.kind == NodeKind::ModeArg) ? arg_n.a : arg_id;
        TypeId expected = sig.param_types[i + 1];
        TypeId at = check_expr(inner, expected);
        if (at != 0 && expected != 0 && at != expected) {
            diags_.error("E0237",
                         "argument type mismatch: expected '" + sem_.type_name(expected) +
                             "', found '" + sem_.type_name(at) + "'",
                         ast_.nodes[inner].span);
        }
    }
    cur_meta().calls[id] = {CallKind::NormalFn, fi, 0, sig.ret_type};
    cur_meta().node_types[id] = sig.ret_type;
    return sig.ret_type;
}

TypeId Resolver::check_direct_fn_call(NodeId id, uint32_t fi, const std::string& fname,
                                      const std::vector<NodeId>& raw_args, Span span) {
    const auto& sig = sem_.functions[fi];
    if (raw_args.size() != sig.param_types.size()) {
        diags_.error("E0233",
                     "function '" + fname + "' expects " + std::to_string(sig.param_types.size()) +
                         " argument(s), got " + std::to_string(raw_args.size()),
                     span);
        return sig.ret_type;
    }
    for (size_t i = 0; i < raw_args.size(); ++i) {
        NodeId arg_id = raw_args[i];
        const auto& arg_n = ast_.nodes[arg_id];
        ParamMode pmode = sig.param_modes[i];
        TypeId exp_t = sig.param_types[i];
        NodeId inner = arg_id;
        ParamMode call_mode = ParamMode::Default;
        if (arg_n.kind == NodeKind::ModeArg) {
            call_mode = arg_n.mode;
            inner = arg_n.a;
        }
        if (pmode == ParamMode::Inout) {
            if (call_mode != ParamMode::Inout) {
                diags_.error("E0234", "parameter '" + sig.param_names[i] +
                             "' requires explicit 'inout' at call site", arg_n.span,
                             "write `inout <place>` to make mutation visible at the call site");
            }
            std::string reason;
            if (!is_mutable_place(inner, &reason)) {
                diags_.error("E0235", "cannot pass immutable place as 'inout': " + reason,
                             ast_.nodes[inner].span,
                             "declare the binding with 'var' instead of 'let'");
            }
        } else if (call_mode == ParamMode::Inout) {
            diags_.error("E0236", "unexpected 'inout' for non-inout parameter '" + sig.param_names[i] + "'",
                         arg_n.span);
        }
        TypeId at = check_expr(inner, exp_t);
        if (at != 0 && exp_t != 0 && at != exp_t) {
            diags_.error("E0237",
                         "argument type mismatch for '" + sig.param_names[i] + "': expected '" +
                             sem_.type_name(exp_t) + "', found '" + sem_.type_name(at) + "'",
                         ast_.nodes[inner].span);
        }
    }
    cur_meta().calls[id] = {CallKind::NormalFn, fi, 0, sig.ret_type};
    cur_meta().node_types[id] = sig.ret_type;
    return sig.ret_type;
}

TypeId Resolver::check_call(NodeId id, TypeId expected) {
    const auto& n = ast_.nodes[id];
    const auto& callee = ast_.nodes[n.a];
    std::vector<NodeId> raw_args;
    for (uint32_t i = 0; i < n.list_len; ++i) raw_args.push_back(ast_.node_ids[n.list_start + i]);

    // Region allocator call (`r.alloc(val)`) / Region handle (`p.read()`, `p.write(val)`)
    if (callee.kind == NodeKind::FieldAccess) {
        const auto& obj = ast_.nodes[callee.a];
        std::string member(src_.slice(callee.name));
        if (obj.kind == NodeKind::Ident) {
            std::string oname(src_.slice(obj.name));
            NodeId rnode = lookup_region(oname);
            if (rnode != kInvalidId) {
                if (member == "alloc") {
                    if (raw_args.size() != 1) {
                        diags_.error("E0422", "'region.alloc' expects exactly 1 argument", n.span);
                        return 0;
                    }
                    TypeId vt = check_expr(raw_args[0]);
                    TypeId ref_t = get_or_create_region_ref(rnode, vt);
                    cur_meta().calls[id] = {CallKind::RegionAlloc, rnode, 0, ref_t};
                    cur_meta().node_types[id] = ref_t;
                    return ref_t;
                }
                diags_.error("E0423", "region '" + oname + "' has no method '" + member + "'", callee.name);
                return 0;
            }
            NodeId snode = lookup_conc_scope(oname);
            if (snode != kInvalidId) {
                sem_.uses_concurrency = true;
                if (member == "spawn") {
                    if (raw_args.size() != 1) {
                        diags_.error("E0505", "'scope.spawn' expects exactly 1 function call argument", n.span);
                        return 0;
                    }
                    NodeId inner_call = raw_args[0];
                    if (ast_.nodes[inner_call].kind != NodeKind::Call) {
                        diags_.error("E0505", "'scope.spawn' requires a direct function call", ast_.nodes[inner_call].span,
                                     "write `s.spawn(worker(args...))`");
                        return 0;
                    }
                    TypeId rt = check_expr(inner_call);
                    TypeId task_t = get_or_create_task(snode, rt == 0 ? sem_.unit_type() : rt);
                    cur_meta().calls[id] = {CallKind::ScopeSpawn, snode, 0, task_t};
                    cur_meta().node_types[id] = task_t;
                    return task_t;
                }
                if (member == "cancel" && raw_args.empty()) {
                    cur_meta().calls[id] = {CallKind::ScopeCancel, snode, 0, sem_.unit_type()};
                    cur_meta().node_types[id] = sem_.unit_type();
                    return sem_.unit_type();
                }
                if (member == "is_cancelled" && raw_args.empty()) {
                    cur_meta().calls[id] = {CallKind::ScopeIsCancelled, snode, 0, sem_.bool_type()};
                    cur_meta().node_types[id] = sem_.bool_type();
                    return sem_.bool_type();
                }
                diags_.error("E0506", "scope '" + oname + "' has no method '" + member + "'", callee.name);
                return 0;
            }
            TypeId enum_tid = find_type_in_scope(oname);
            if (enum_tid != kInvalidId && sem_.types[enum_tid].kind == TypeKind::Enum) {
                uint32_t ei = sem_.types[enum_tid].decl_id;
                const auto& en = sem_.enums[ei];
                for (uint32_t vi = 0; vi < en.variants.size(); ++vi) {
                    if (en.variants[vi].name == member) {
                        TypeId pt = en.variants[vi].payload_type;
                        if (pt == kInvalidId) {
                            diags_.error("E0303", "unit variant '" + en.name + "." + member + "' takes no payload", n.span);
                            return en.type_id;
                        }
                        if (raw_args.size() != 1) {
                            diags_.error("E0304", "variant '" + en.name + "." + member + "' expects 1 argument", n.span);
                            return en.type_id;
                        }
                        TypeId at = check_expr(raw_args[0], pt);
                        if (at != 0 && at != pt) {
                            diags_.error("E0237",
                                         "variant payload mismatch: expected '" + sem_.type_name(pt) +
                                             "', found '" + sem_.type_name(at) + "'",
                                         ast_.nodes[raw_args[0]].span);
                        }
                        cur_meta().calls[id] = {CallKind::EnumVariantCtor, ei, vi, en.type_id};
                        cur_meta().node_types[id] = en.type_id;
                        return en.type_id;
                    }
                }
                diags_.error("E0250", "enum '" + en.name + "' has no variant '" + member + "'", callee.name);
                return 0;
            }
        }
        // Module-qualified call: `mod.fn(...)` or `pkg.mod.fn(...)`.
        std::string module_path;
        bool have_path = false;
        {
            std::function<bool(NodeId, std::string&)> collect_path =
                [&](NodeId nid, std::string& out_path) -> bool {
                if (nid == kInvalidId) return false;
                const auto& qn = ast_.nodes[nid];
                if (qn.kind == NodeKind::Ident) {
                    out_path = std::string(src_.slice(qn.name));
                    return true;
                }
                if (qn.kind == NodeKind::FieldAccess) {
                    std::string prefix;
                    if (!collect_path(qn.a, prefix)) return false;
                    out_path = prefix + "." + std::string(src_.slice(qn.name));
                    return true;
                }
                return false;
            };
            have_path = collect_path(callee.a, module_path);
        }
        if (have_path) {
            uint32_t target_mod = module_index_for_name(module_path);
            if (target_mod != kInvalidId) {
                bool shadowed = false;
                if (ast_.nodes[callee.a].kind == NodeKind::Ident) {
                    if (lookup_var(module_path) != nullptr) shadowed = true;
                    if (sem_.type_by_name.count(module_path)) shadowed = true;
                }
                if (!shadowed) {
                    uint32_t caller_mod = lookup_module();
                    if (!module_has_import(caller_mod, target_mod)) {
                        diags_.error("E0601",
                                     "module '" + module_path + "' is not imported by this file",
                                     ast_.nodes[callee.a].span);
                        return 0;
                    }
                    uint32_t mfi = find_fn_in_module(target_mod, member);
                    if (mfi != kInvalidId) {
                        if (!item_visible(sem_.functions[mfi].visibility, target_mod, caller_mod)) {
                            diags_.error("E0232",
                                         "module '" + module_path + "' has no public function '" +
                                             member + "'",
                                         callee.name);
                            return 0;
                        }
                        return check_direct_fn_call(id, mfi, module_path + "." + member,
                                                     raw_args, n.span);
                    }
                    diags_.error("E0232",
                                 "module '" + module_path + "' has no function '" + member + "'",
                                 callee.name);
                    return 0;
                }
            }
        }
        // Check RegionRef `.read()` / `.write(val)`
        TypeId obj_t = check_expr(callee.a);
        if (obj_t != 0 && sem_.types[obj_t].kind == TypeKind::RegionRef) {
            TypeId elem_t = sem_.types[obj_t].elem_type;
            if (member == "read" && raw_args.empty()) {
                cur_meta().calls[id] = {CallKind::RegionRead, kInvalidId, 0, elem_t};
                cur_meta().node_types[id] = elem_t;
                return elem_t;
            }
            if (member == "write" && raw_args.size() == 1) {
                TypeId vt = check_expr(raw_args[0], elem_t);
                if (vt != 0 && vt != elem_t) {
                    diags_.error("E0237",
                                 "region write type mismatch: expected '" + sem_.type_name(elem_t) +
                                     "', found '" + sem_.type_name(vt) + "'",
                                 ast_.nodes[raw_args[0]].span);
                }
                cur_meta().calls[id] = {CallKind::RegionWrite, kInvalidId, 0, sem_.unit_type()};
                cur_meta().node_types[id] = sem_.unit_type();
                return sem_.unit_type();
            }
            diags_.error("E0424", "region handle '" + sem_.type_name(obj_t) + "' only supports '.read()' and '.write(val)'", callee.name);
            return 0;
        }
        // Check Task<s, T> `.join()`
        if (obj_t != 0 && sem_.types[obj_t].kind == TypeKind::Task) {
            TypeId elem_t = sem_.types[obj_t].elem_type;
            if (member == "join" && raw_args.empty()) {
                cur_meta().calls[id] = {CallKind::TaskJoin, sem_.types[obj_t].decl_id, 0, elem_t};
                cur_meta().node_types[id] = elem_t;
                return elem_t;
            }
            diags_.error("E0506", "task handle '" + sem_.type_name(obj_t) + "' only supports '.join()'", callee.name);
            return 0;
        }
        // Check Channel<T> `.send(val)`, `.recv()`, `.close()`
        if (obj_t != 0 && sem_.types[obj_t].kind == TypeKind::Channel) {
            TypeId elem_t = sem_.types[obj_t].elem_type;
            if (member == "send" && raw_args.size() == 1) {
                TypeId vt = check_expr(raw_args[0], elem_t);
                if (vt != 0 && vt != elem_t) {
                    diags_.error("E0237",
                                 "channel send type mismatch: expected '" + sem_.type_name(elem_t) +
                                     "', found '" + sem_.type_name(vt) + "'",
                                 ast_.nodes[raw_args[0]].span);
                }
                cur_meta().calls[id] = {CallKind::ChanSend, elem_t, 0, sem_.bool_type()};
                cur_meta().node_types[id] = sem_.bool_type();
                return sem_.bool_type();
            }
            if (member == "recv" && raw_args.empty()) {
                TypeId opt_t = get_or_create_option(elem_t);
                cur_meta().calls[id] = {CallKind::ChanRecv, elem_t, 0, opt_t};
                cur_meta().node_types[id] = opt_t;
                return opt_t;
            }
            if (member == "close" && raw_args.empty()) {
                cur_meta().calls[id] = {CallKind::ChanClose, kInvalidId, 0, sem_.unit_type()};
                cur_meta().node_types[id] = sem_.unit_type();
                return sem_.unit_type();
            }
            diags_.error("E0506", "channel '" + sem_.type_name(obj_t) + "' supports '.send(val)', '.recv()', and '.close()'", callee.name);
            return 0;
        }
        // Check AtomicI64 `.load()`, `.store(v)`, `.add(delta)`
        if (obj_t != 0 && sem_.types[obj_t].kind == TypeKind::AtomicI64) {
            if (member == "load" && raw_args.empty()) {
                cur_meta().calls[id] = {CallKind::AtomicLoad, kInvalidId, 0, sem_.i64_type()};
                cur_meta().node_types[id] = sem_.i64_type();
                return sem_.i64_type();
            }
            if (member == "store" && raw_args.size() == 1) {
                check_expr(raw_args[0], sem_.i64_type());
                cur_meta().calls[id] = {CallKind::AtomicStore, kInvalidId, 0, sem_.unit_type()};
                cur_meta().node_types[id] = sem_.unit_type();
                return sem_.unit_type();
            }
            if (member == "add" && raw_args.size() == 1) {
                check_expr(raw_args[0], sem_.i64_type());
                cur_meta().calls[id] = {CallKind::AtomicAdd, kInvalidId, 0, sem_.i64_type()};
                cur_meta().node_types[id] = sem_.i64_type();
                return sem_.i64_type();
            }
            diags_.error("E0506", "AtomicI64 supports '.load()', '.store(val)', and '.add(delta)'", callee.name);
            return 0;
        }
        // Check Args `.len()`, `.get(index)`
        if (obj_t != 0 && sem_.types[obj_t].kind == TypeKind::Args) {
            if (member == "len" && raw_args.empty()) {
                cur_meta().calls[id] = {CallKind::ArgsLen, kInvalidId, 0, sem_.i64_type()};
                cur_meta().node_types[id] = sem_.i64_type();
                return sem_.i64_type();
            }
            if (member == "get" && raw_args.size() == 1) {
                check_expr(raw_args[0], sem_.i64_type());
                TypeId opt_t = get_or_create_option(sem_.str_type());
                cur_meta().calls[id] = {CallKind::ArgsGet, kInvalidId, 0, opt_t};
                cur_meta().node_types[id] = opt_t;
                return opt_t;
            }
            diags_.error("E0506", "Args supports '.len()' and '.get(index)'", callee.name);
            return 0;
        }
        // Check File `.is_open()`, `.read_line()`, `.read_all()`, `.write(data)`, `.flush()`, `.close()`
        if (obj_t != 0 && sem_.types[obj_t].kind == TypeKind::File) {
            if (member == "is_open" && raw_args.empty()) {
                cur_meta().calls[id] = {CallKind::FileIsOpen, kInvalidId, 0, sem_.bool_type()};
                cur_meta().node_types[id] = sem_.bool_type();
                return sem_.bool_type();
            }
            if (member == "read_line" && raw_args.empty()) {
                TypeId opt_t = get_or_create_option(sem_.str_type());
                cur_meta().calls[id] = {CallKind::FileReadLine, kInvalidId, 0, opt_t};
                cur_meta().node_types[id] = opt_t;
                return opt_t;
            }
            if (member == "read_all" && raw_args.empty()) {
                cur_meta().calls[id] = {CallKind::FileReadAll, kInvalidId, 0, sem_.str_type()};
                cur_meta().node_types[id] = sem_.str_type();
                return sem_.str_type();
            }
            if (member == "write" && raw_args.size() == 1) {
                check_expr(raw_args[0], sem_.str_type());
                cur_meta().calls[id] = {CallKind::FileWrite, kInvalidId, 0, sem_.bool_type()};
                cur_meta().node_types[id] = sem_.bool_type();
                return sem_.bool_type();
            }
            if (member == "seek" && raw_args.size() == 2) {
                check_expr(raw_args[0], sem_.i64_type());
                check_expr(raw_args[1], sem_.i64_type());
                cur_meta().calls[id] = {CallKind::FileSeek, kInvalidId, 0, sem_.i64_type()};
                cur_meta().node_types[id] = sem_.i64_type();
                return sem_.i64_type();
            }
            if (member == "tell" && raw_args.empty()) {
                cur_meta().calls[id] = {CallKind::FileTell, kInvalidId, 0, sem_.i64_type()};
                cur_meta().node_types[id] = sem_.i64_type();
                return sem_.i64_type();
            }
            if (member == "flush" && raw_args.empty()) {
                cur_meta().calls[id] = {CallKind::FileFlush, kInvalidId, 0, sem_.unit_type()};
                cur_meta().node_types[id] = sem_.unit_type();
                return sem_.unit_type();
            }
            if (member == "close" && raw_args.empty()) {
                cur_meta().calls[id] = {CallKind::FileClose, kInvalidId, 0, sem_.unit_type()};
                cur_meta().node_types[id] = sem_.unit_type();
                return sem_.unit_type();
            }
            diags_.error("E0506", "File supports '.is_open()', '.read_line()', '.read_all()', '.write(data)', '.seek(offset, whence)', '.tell()', '.flush()', and '.close()'", callee.name);
            return 0;
        }
        if (obj_t != 0 && sem_.types[obj_t].kind == TypeKind::TcpStream) {
            if (member == "is_open" && raw_args.empty()) {
                cur_meta().calls[id] = {CallKind::TcpIsOpen, kInvalidId, 0, sem_.bool_type()};
                cur_meta().node_types[id] = sem_.bool_type();
                return sem_.bool_type();
            }
            if (member == "send" && raw_args.size() == 1) {
                check_expr(raw_args[0], sem_.str_type());
                cur_meta().calls[id] = {CallKind::TcpSend, kInvalidId, 0, sem_.i64_type()};
                cur_meta().node_types[id] = sem_.i64_type();
                return sem_.i64_type();
            }
            if (member == "recv" && raw_args.size() == 1) {
                check_expr(raw_args[0], sem_.i64_type());
                TypeId opt_t = get_or_create_option(sem_.str_type());
                cur_meta().calls[id] = {CallKind::TcpRecv, kInvalidId, 0, opt_t};
                cur_meta().node_types[id] = opt_t;
                return opt_t;
            }
            if (member == "close" && raw_args.empty()) {
                cur_meta().calls[id] = {CallKind::TcpClose, kInvalidId, 0, sem_.unit_type()};
                cur_meta().node_types[id] = sem_.unit_type();
                return sem_.unit_type();
            }
            diags_.error("E0506", "TcpStream supports '.is_open()', '.send(data)', '.recv(max)', and '.close()'", callee.name);
            return 0;
        }
        if (obj_t != 0 && sem_.types[obj_t].kind == TypeKind::TcpListener) {
            if (member == "is_open" && raw_args.empty()) {
                cur_meta().calls[id] = {CallKind::TcpListenerIsOpen, kInvalidId, 0, sem_.bool_type()};
                cur_meta().node_types[id] = sem_.bool_type();
                return sem_.bool_type();
            }
            if (member == "port" && raw_args.empty()) {
                cur_meta().calls[id] = {CallKind::TcpListenerPort, kInvalidId, 0, sem_.i64_type()};
                cur_meta().node_types[id] = sem_.i64_type();
                return sem_.i64_type();
            }
            if (member == "accept" && raw_args.empty()) {
                cur_meta().calls[id] = {CallKind::TcpAccept, kInvalidId, 0, sem_.tcp_stream_type()};
                cur_meta().node_types[id] = sem_.tcp_stream_type();
                return sem_.tcp_stream_type();
            }
            if (member == "close" && raw_args.empty()) {
                cur_meta().calls[id] = {CallKind::TcpListenerClose, kInvalidId, 0, sem_.unit_type()};
                cur_meta().node_types[id] = sem_.unit_type();
                return sem_.unit_type();
            }
            diags_.error("E0506", "TcpListener supports '.is_open()', '.port()', '.accept()', and '.close()'", callee.name);
            return 0;
        }
        if (obj_t != 0 && sem_.types[obj_t].kind == TypeKind::UdpSocket) {
            if (member == "is_open" && raw_args.empty()) {
                cur_meta().calls[id] = {CallKind::UdpIsOpen, kInvalidId, 0, sem_.bool_type()};
                cur_meta().node_types[id] = sem_.bool_type();
                return sem_.bool_type();
            }
            if (member == "port" && raw_args.empty()) {
                cur_meta().calls[id] = {CallKind::UdpPort, kInvalidId, 0, sem_.i64_type()};
                cur_meta().node_types[id] = sem_.i64_type();
                return sem_.i64_type();
            }
            if (member == "send" && raw_args.size() == 1) {
                check_expr(raw_args[0], sem_.str_type());
                cur_meta().calls[id] = {CallKind::UdpSend, kInvalidId, 0, sem_.i64_type()};
                cur_meta().node_types[id] = sem_.i64_type();
                return sem_.i64_type();
            }
            if (member == "send_to" && raw_args.size() == 3) {
                check_expr(raw_args[0], sem_.str_type());
                check_expr(raw_args[1], sem_.i64_type());
                check_expr(raw_args[2], sem_.str_type());
                cur_meta().calls[id] = {CallKind::UdpSendTo, kInvalidId, 0, sem_.i64_type()};
                cur_meta().node_types[id] = sem_.i64_type();
                return sem_.i64_type();
            }
            if (member == "recv" && raw_args.size() == 1) {
                check_expr(raw_args[0], sem_.i64_type());
                TypeId opt_t = get_or_create_option(sem_.str_type());
                cur_meta().calls[id] = {CallKind::UdpRecv, kInvalidId, 0, opt_t};
                cur_meta().node_types[id] = opt_t;
                return opt_t;
            }
            if (member == "close" && raw_args.empty()) {
                cur_meta().calls[id] = {CallKind::UdpClose, kInvalidId, 0, sem_.unit_type()};
                cur_meta().node_types[id] = sem_.unit_type();
                return sem_.unit_type();
            }
            diags_.error("E0506", "UdpSocket supports '.is_open()', '.port()', '.send(data)', '.send_to(host, port, data)', '.recv(max)', and '.close()'", callee.name);
            return 0;
        }
        if (obj_t != 0 && sem_.types[obj_t].kind == TypeKind::TlsListener) {
            if (member == "is_open" && raw_args.empty()) {
                cur_meta().calls[id] = {CallKind::TlsListenerIsOpen, kInvalidId, 0, sem_.bool_type()};
                cur_meta().node_types[id] = sem_.bool_type();
                return sem_.bool_type();
            }
            if (member == "port" && raw_args.empty()) {
                cur_meta().calls[id] = {CallKind::TlsListenerPort, kInvalidId, 0, sem_.i64_type()};
                cur_meta().node_types[id] = sem_.i64_type();
                return sem_.i64_type();
            }
            if (member == "accept" && raw_args.empty()) {
                cur_meta().calls[id] = {CallKind::TlsListenerAccept, kInvalidId, 0, sem_.tls_stream_type()};
                cur_meta().node_types[id] = sem_.tls_stream_type();
                return sem_.tls_stream_type();
            }
            if (member == "close" && raw_args.empty()) {
                cur_meta().calls[id] = {CallKind::TlsListenerClose, kInvalidId, 0, sem_.unit_type()};
                cur_meta().node_types[id] = sem_.unit_type();
                return sem_.unit_type();
            }
            diags_.error("E0506", "TlsListener supports '.is_open()', '.port()', '.accept()', and '.close()'", callee.name);
            return 0;
        }
        if (obj_t != 0 && sem_.types[obj_t].kind == TypeKind::TlsStream) {
            if (member == "is_open" && raw_args.empty()) {
                cur_meta().calls[id] = {CallKind::TlsIsOpen, kInvalidId, 0, sem_.bool_type()};
                cur_meta().node_types[id] = sem_.bool_type();
                return sem_.bool_type();
            }
            if (member == "send" && raw_args.size() == 1) {
                check_expr(raw_args[0], sem_.str_type());
                cur_meta().calls[id] = {CallKind::TlsSend, kInvalidId, 0, sem_.i64_type()};
                cur_meta().node_types[id] = sem_.i64_type();
                return sem_.i64_type();
            }
            if (member == "recv" && raw_args.size() == 1) {
                check_expr(raw_args[0], sem_.i64_type());
                TypeId opt_t = get_or_create_option(sem_.str_type());
                cur_meta().calls[id] = {CallKind::TlsRecv, kInvalidId, 0, opt_t};
                cur_meta().node_types[id] = opt_t;
                return opt_t;
            }
            if (member == "close" && raw_args.empty()) {
                cur_meta().calls[id] = {CallKind::TlsClose, kInvalidId, 0, sem_.unit_type()};
                cur_meta().node_types[id] = sem_.unit_type();
                return sem_.unit_type();
            }
            diags_.error("E0506", "TlsStream supports '.is_open()', '.send(data)', '.recv(max)', and '.close()'", callee.name);
            return 0;
        }
        // Check str `.slice(start, end)`
        if (obj_t != 0 && sem_.types[obj_t].kind == TypeKind::Str) {
            if (member == "len" && raw_args.empty()) {
                cur_meta().calls[id] = {CallKind::StrLen, kInvalidId, 0, sem_.i64_type()};
                cur_meta().node_types[id] = sem_.i64_type();
                return sem_.i64_type();
            }
            if (member == "is_empty" && raw_args.empty()) {
                cur_meta().calls[id] = {CallKind::StrIsEmpty, kInvalidId, 0, sem_.bool_type()};
                cur_meta().node_types[id] = sem_.bool_type();
                return sem_.bool_type();
            }
            if (member == "slice" && raw_args.size() == 2) {
                check_expr(raw_args[0], sem_.i64_type());
                check_expr(raw_args[1], sem_.i64_type());
                cur_meta().calls[id] = {CallKind::StrSlice, kInvalidId, 0, sem_.str_type()};
                cur_meta().node_types[id] = sem_.str_type();
                return sem_.str_type();
            }
            if (member == "find" && raw_args.size() == 1) {
                check_expr(raw_args[0], sem_.str_type());
                TypeId opt_t = get_or_create_option(sem_.i64_type());
                cur_meta().calls[id] = {CallKind::StrFind, kInvalidId, 0, opt_t};
                cur_meta().node_types[id] = opt_t;
                return opt_t;
            }
            if (member == "rfind" && raw_args.size() == 1) {
                check_expr(raw_args[0], sem_.str_type());
                TypeId opt_t = get_or_create_option(sem_.i64_type());
                cur_meta().calls[id] = {CallKind::StrRFind, kInvalidId, 0, opt_t};
                cur_meta().node_types[id] = opt_t;
                return opt_t;
            }
            if (member == "contains" && raw_args.size() == 1) {
                check_expr(raw_args[0], sem_.str_type());
                cur_meta().calls[id] = {CallKind::StrContains, kInvalidId, 0, sem_.bool_type()};
                cur_meta().node_types[id] = sem_.bool_type();
                return sem_.bool_type();
            }
            if (member == "starts_with" && raw_args.size() == 1) {
                check_expr(raw_args[0], sem_.str_type());
                cur_meta().calls[id] = {CallKind::StrStartsWith, kInvalidId, 0, sem_.bool_type()};
                cur_meta().node_types[id] = sem_.bool_type();
                return sem_.bool_type();
            }
            if (member == "ends_with" && raw_args.size() == 1) {
                check_expr(raw_args[0], sem_.str_type());
                cur_meta().calls[id] = {CallKind::StrEndsWith, kInvalidId, 0, sem_.bool_type()};
                cur_meta().node_types[id] = sem_.bool_type();
                return sem_.bool_type();
            }
            if (member == "trim" && raw_args.empty()) {
                cur_meta().calls[id] = {CallKind::StrTrim, kInvalidId, 0, sem_.str_type()};
                cur_meta().node_types[id] = sem_.str_type();
                return sem_.str_type();
            }
            if (member == "parse_i64" && raw_args.empty()) {
                TypeId opt_t = get_or_create_option(sem_.i64_type());
                cur_meta().calls[id] = {CallKind::StrParseI64, kInvalidId, 0, opt_t};
                cur_meta().node_types[id] = opt_t;
                return opt_t;
            }
            diags_.error("E0506", "str supports '.len()', '.is_empty()', '.slice(start, end)', '.find(needle)', '.rfind(needle)', '.contains(needle)', '.starts_with(prefix)', '.ends_with(suffix)', '.trim()', and '.parse_i64()'", callee.name);
            return 0;
        }
        // Check String `.len()`, `.is_empty()`, `.push(data)`, `.push_char(c)`, `.clear()`, `.as_str()`
        if (obj_t != 0 && sem_.types[obj_t].kind == TypeKind::String) {
            if (member == "len" && raw_args.empty()) {
                cur_meta().calls[id] = {CallKind::StringLen, kInvalidId, 0, sem_.i64_type()};
                cur_meta().node_types[id] = sem_.i64_type();
                return sem_.i64_type();
            }
            if (member == "is_empty" && raw_args.empty()) {
                cur_meta().calls[id] = {CallKind::StringIsEmpty, kInvalidId, 0, sem_.bool_type()};
                cur_meta().node_types[id] = sem_.bool_type();
                return sem_.bool_type();
            }
            if (member == "push" && raw_args.size() == 1) {
                check_expr(raw_args[0], sem_.str_type());
                cur_meta().calls[id] = {CallKind::StringPush, kInvalidId, 0, sem_.unit_type()};
                cur_meta().node_types[id] = sem_.unit_type();
                return sem_.unit_type();
            }
            if (member == "push_char" && raw_args.size() == 1) {
                check_expr(raw_args[0], sem_.char_type());
                cur_meta().calls[id] = {CallKind::StringPushChar, kInvalidId, 0, sem_.unit_type()};
                cur_meta().node_types[id] = sem_.unit_type();
                return sem_.unit_type();
            }
            if (member == "clear" && raw_args.empty()) {
                cur_meta().calls[id] = {CallKind::StringClear, kInvalidId, 0, sem_.unit_type()};
                cur_meta().node_types[id] = sem_.unit_type();
                return sem_.unit_type();
            }
            if (member == "as_str" && raw_args.empty()) {
                cur_meta().calls[id] = {CallKind::StringAsStr, kInvalidId, 0, sem_.str_type()};
                cur_meta().node_types[id] = sem_.str_type();
                return sem_.str_type();
            }
            diags_.error("E0506", "String supports '.len()', '.is_empty()', '.push(data)', '.push_char(c)', '.clear()', and '.as_str()'", callee.name);
            return 0;
        }
        // Check Vec<T> `.len()`, `.capacity()`, `.is_empty()`, `.push(val)`, `.clear()`
        if (obj_t != 0 && sem_.types[obj_t].kind == TypeKind::Vec) {
            TypeId elem_t = sem_.types[obj_t].elem_type;
            if (member == "len" && raw_args.empty()) {
                cur_meta().calls[id] = {CallKind::VecLen, kInvalidId, 0, sem_.i64_type()};
                cur_meta().node_types[id] = sem_.i64_type();
                return sem_.i64_type();
            }
            if (member == "capacity" && raw_args.empty()) {
                cur_meta().calls[id] = {CallKind::VecCapacity, kInvalidId, 0, sem_.i64_type()};
                cur_meta().node_types[id] = sem_.i64_type();
                return sem_.i64_type();
            }
            if (member == "is_empty" && raw_args.empty()) {
                cur_meta().calls[id] = {CallKind::VecIsEmpty, kInvalidId, 0, sem_.bool_type()};
                cur_meta().node_types[id] = sem_.bool_type();
                return sem_.bool_type();
            }
            if (member == "push" && raw_args.size() == 1) {
                check_expr(raw_args[0], elem_t);
                cur_meta().calls[id] = {CallKind::VecPush, elem_t, 0, sem_.unit_type()};
                cur_meta().node_types[id] = sem_.unit_type();
                return sem_.unit_type();
            }
            if (member == "clear" && raw_args.empty()) {
                cur_meta().calls[id] = {CallKind::VecClear, kInvalidId, 0, sem_.unit_type()};
                cur_meta().node_types[id] = sem_.unit_type();
                return sem_.unit_type();
            }
            if (member == "get" && raw_args.size() == 1) {
                check_expr(raw_args[0], sem_.i64_type());
                TypeId opt_t = get_or_create_option(elem_t);
                cur_meta().calls[id] = {CallKind::VecGet, elem_t, 0, opt_t};
                cur_meta().node_types[id] = opt_t;
                return opt_t;
            }
            if (member == "pop" && raw_args.empty()) {
                TypeId opt_t = get_or_create_option(elem_t);
                cur_meta().calls[id] = {CallKind::VecPop, elem_t, 0, opt_t};
                cur_meta().node_types[id] = opt_t;
                return opt_t;
            }
            if (member == "set" && raw_args.size() == 2) {
                check_expr(raw_args[0], sem_.i64_type());
                check_expr(raw_args[1], elem_t);
                cur_meta().calls[id] = {CallKind::VecSet, elem_t, 0, sem_.bool_type()};
                cur_meta().node_types[id] = sem_.bool_type();
                return sem_.bool_type();
            }
            if (member == "as_slice" && raw_args.empty()) {
                TypeId sl_t = get_or_create_slice(elem_t);
                cur_meta().calls[id] = {CallKind::VecAsSlice, elem_t, 0, sl_t};
                cur_meta().node_types[id] = sl_t;
                return sl_t;
            }
            if (member == "slice" && raw_args.size() == 2) {
                check_expr(raw_args[0], sem_.i64_type());
                check_expr(raw_args[1], sem_.i64_type());
                TypeId sl_t = get_or_create_slice(elem_t);
                cur_meta().calls[id] = {CallKind::VecSlice, elem_t, 0, sl_t};
                cur_meta().node_types[id] = sl_t;
                return sl_t;
            }
            diags_.error("E0506", "Vec supports '.len()', '.capacity()', '.is_empty()', '.push(val)', '.get(i)', '.pop()', '.set(i, val)', '.as_slice()', '.slice(start, end)', and '.clear()'", callee.name);
            return 0;
        }
        // Check fixed inline array `.len()`, `.as_slice()`, `.slice(start, end)`
        if (obj_t != 0 && sem_.is_array(obj_t)) {
            TypeId elem_t = sem_.types[obj_t].elem_type;
            if (member == "len" && raw_args.empty()) {
                cur_meta().calls[id] = {CallKind::ArrayLen, sem_.types[obj_t].array_len, 0, sem_.i64_type()};
                cur_meta().node_types[id] = sem_.i64_type();
                return sem_.i64_type();
            }
            if (member == "as_slice" && raw_args.empty()) {
                get_or_create_vec(elem_t);
                TypeId sl_t = get_or_create_slice(elem_t);
                cur_meta().calls[id] = {CallKind::ArrayAsSlice, elem_t, 0, sl_t};
                cur_meta().node_types[id] = sl_t;
                return sl_t;
            }
            if (member == "slice" && raw_args.size() == 2) {
                check_expr(raw_args[0], sem_.i64_type());
                check_expr(raw_args[1], sem_.i64_type());
                get_or_create_vec(elem_t);
                TypeId sl_t = get_or_create_slice(elem_t);
                cur_meta().calls[id] = {CallKind::ArraySlice, elem_t, 0, sl_t};
                cur_meta().node_types[id] = sl_t;
                return sl_t;
            }
            diags_.error("E0506", "fixed array supports '.len()', '.as_slice()', '.slice(start, end)', and indexing", callee.name);
            return 0;
        }
        // Check Slice<T> `.len()`, `.is_empty()`, `.get(index)`
        if (obj_t != 0 && sem_.types[obj_t].kind == TypeKind::Slice) {
            TypeId elem_t = sem_.types[obj_t].elem_type;
            if (member == "len" && raw_args.empty()) {
                cur_meta().calls[id] = {CallKind::SliceLen, kInvalidId, 0, sem_.i64_type()};
                cur_meta().node_types[id] = sem_.i64_type();
                return sem_.i64_type();
            }
            if (member == "is_empty" && raw_args.empty()) {
                cur_meta().calls[id] = {CallKind::SliceIsEmpty, kInvalidId, 0, sem_.bool_type()};
                cur_meta().node_types[id] = sem_.bool_type();
                return sem_.bool_type();
            }
            if (member == "get" && raw_args.size() == 1) {
                check_expr(raw_args[0], sem_.i64_type());
                TypeId opt_t = get_or_create_option(elem_t);
                cur_meta().calls[id] = {CallKind::SliceGet, elem_t, 0, opt_t};
                cur_meta().node_types[id] = opt_t;
                return opt_t;
            }
            diags_.error("E0506", "Slice supports '.len()', '.is_empty()', and '.get(index)'", callee.name);
            return 0;
        }
        // Check Map<K, V> container methods
        if (obj_t != 0 && sem_.types[obj_t].kind == TypeKind::Map) {
            TypeId key_t = sem_.types[obj_t].key_type;
            TypeId val_t = sem_.types[obj_t].elem_type;
            if (member == "len" && raw_args.empty()) {
                cur_meta().calls[id] = {CallKind::MapLen, kInvalidId, 0, sem_.i64_type()};
                cur_meta().node_types[id] = sem_.i64_type();
                return sem_.i64_type();
            }
            if (member == "is_empty" && raw_args.empty()) {
                cur_meta().calls[id] = {CallKind::MapIsEmpty, kInvalidId, 0, sem_.bool_type()};
                cur_meta().node_types[id] = sem_.bool_type();
                return sem_.bool_type();
            }
            if (member == "insert" && raw_args.size() == 2) {
                check_expr(raw_args[0], key_t);
                check_expr(raw_args[1], val_t);
                cur_meta().calls[id] = {CallKind::MapInsert, key_t, 0, sem_.unit_type()};
                cur_meta().node_types[id] = sem_.unit_type();
                return sem_.unit_type();
            }
            if (member == "get" && raw_args.size() == 1) {
                check_expr(raw_args[0], key_t);
                TypeId opt_t = get_or_create_option(val_t);
                cur_meta().calls[id] = {CallKind::MapGet, key_t, 0, opt_t};
                cur_meta().node_types[id] = opt_t;
                return opt_t;
            }
            if (member == "contains" && raw_args.size() == 1) {
                check_expr(raw_args[0], key_t);
                cur_meta().calls[id] = {CallKind::MapContains, key_t, 0, sem_.bool_type()};
                cur_meta().node_types[id] = sem_.bool_type();
                return sem_.bool_type();
            }
            if (member == "remove" && raw_args.size() == 1) {
                check_expr(raw_args[0], key_t);
                cur_meta().calls[id] = {CallKind::MapRemove, key_t, 0, sem_.bool_type()};
                cur_meta().node_types[id] = sem_.bool_type();
                return sem_.bool_type();
            }
            if (member == "clear" && raw_args.empty()) {
                cur_meta().calls[id] = {CallKind::MapClear, kInvalidId, 0, sem_.unit_type()};
                cur_meta().node_types[id] = sem_.unit_type();
                return sem_.unit_type();
            }
            if (member == "keys" && raw_args.empty()) {
                TypeId vec_t = get_or_create_vec(key_t);
                cur_meta().calls[id] = {CallKind::MapKeys, kInvalidId, 0, vec_t};
                cur_meta().node_types[id] = vec_t;
                return vec_t;
            }
            diags_.error("E0506", "Map supports '.len()', '.is_empty()', '.insert(key, val)', '.get(key)', '.contains(key)', '.remove(key)', '.clear()', and '.keys()'", callee.name);
            return 0;
        }
        return check_method_call(id, callee.a, member, raw_args, n.span);
    }

    if (callee.kind != NodeKind::Ident) {
        diags_.error("E0230", "unsupported call target", callee.span);
        return 0;
    }
    std::string fname(src_.slice(callee.name));

    // Built-in printing
    if (fname == "println" || fname == "print") {
        if (raw_args.size() != 1) {
            diags_.error("E0231", "'" + fname + "' expects exactly 1 argument", n.span);
            return sem_.unit_type();
        }
        TypeId arg_t = check_expr(raw_args[0]);
        if (arg_t != 0) {
            TypeKind ak = sem_.types[arg_t].kind;
            if (ak == TypeKind::Option || ak == TypeKind::Result || ak == TypeKind::Struct) {
                diags_.error("E0604",
                             "'" + fname + "' cannot print an aggregate value; match on it or project a field first",
                             n.span);
                return sem_.unit_type();
            }
        }
        CallKind ck = (fname == "println") ? CallKind::BuiltinPrintln : CallKind::BuiltinPrint;
        cur_meta().calls[id] = {ck, kInvalidId, 0, sem_.unit_type()};
        cur_meta().node_types[id] = sem_.unit_type();
        return sem_.unit_type();
    }

    // Built-in stdin reading
    if (fname == "read_line") {
        if (!raw_args.empty()) {
            diags_.error("E0231", "'read_line' expects no arguments", n.span);
            return 0;
        }
        TypeId opt_t = get_or_create_option(sem_.str_type());
        cur_meta().calls[id] = {CallKind::BuiltinReadLine, kInvalidId, 0, opt_t};
        cur_meta().node_types[id] = opt_t;
        return opt_t;
    }
    if (fname == "read_all") {
        if (!raw_args.empty()) {
            diags_.error("E0231", "'read_all' expects no arguments", n.span);
            return 0;
        }
        cur_meta().calls[id] = {CallKind::BuiltinReadAll, kInvalidId, 0, sem_.str_type()};
        cur_meta().node_types[id] = sem_.str_type();
        return sem_.str_type();
    }

    // Built-in file opening
    if (fname == "file_open") {
        if (raw_args.size() != 2) {
            diags_.error("E0231", "'file_open' expects 2 arguments (path, mode)", n.span);
            return 0;
        }
        check_expr(raw_args[0], sem_.str_type());
        check_expr(raw_args[1], sem_.str_type());
        cur_meta().calls[id] = {CallKind::FileOpen, kInvalidId, 0, sem_.file_type()};
        cur_meta().node_types[id] = sem_.file_type();
        return sem_.file_type();
    }

    if (fname == "tcp_connect") {
        if (raw_args.size() != 2) {
            diags_.error("E0231", "'tcp_connect' expects 2 arguments (host, port)", n.span);
            return 0;
        }
        check_expr(raw_args[0], sem_.str_type());
        check_expr(raw_args[1], sem_.i64_type());
        sem_.uses_sockets = true;
        cur_meta().calls[id] = {CallKind::TcpConnect, kInvalidId, 0, sem_.tcp_stream_type()};
        cur_meta().node_types[id] = sem_.tcp_stream_type();
        return sem_.tcp_stream_type();
    }

    if (fname == "tcp_listen") {
        if (raw_args.size() != 2) {
            diags_.error("E0231", "'tcp_listen' expects 2 arguments (host, port)", n.span);
            return 0;
        }
        check_expr(raw_args[0], sem_.str_type());
        check_expr(raw_args[1], sem_.i64_type());
        sem_.uses_sockets = true;
        cur_meta().calls[id] = {CallKind::TcpListen, kInvalidId, 0, sem_.tcp_listener_type()};
        cur_meta().node_types[id] = sem_.tcp_listener_type();
        return sem_.tcp_listener_type();
    }

    if (fname == "udp_bind" || fname == "udp_connect") {
        if (raw_args.size() != 2) {
            diags_.error("E0231", "'" + fname + "' expects 2 arguments (host, port)", n.span);
            return 0;
        }
        check_expr(raw_args[0], sem_.str_type());
        check_expr(raw_args[1], sem_.i64_type());
        sem_.uses_sockets = true;
        CallKind kind = (fname == "udp_bind") ? CallKind::UdpBind : CallKind::UdpConnect;
        cur_meta().calls[id] = {kind, kInvalidId, 0, sem_.udp_socket_type()};
        cur_meta().node_types[id] = sem_.udp_socket_type();
        return sem_.udp_socket_type();
    }

    if (fname == "tls_listen") {
        if (raw_args.size() != 4) {
            diags_.error("E0231", "'tls_listen' expects 4 arguments (host, port, cert_path, key_path)", n.span);
            return 0;
        }
        check_expr(raw_args[0], sem_.str_type());
        check_expr(raw_args[1], sem_.i64_type());
        check_expr(raw_args[2], sem_.str_type());
        check_expr(raw_args[3], sem_.str_type());
        sem_.uses_tls = true;
        cur_meta().calls[id] = {CallKind::TlsListen, kInvalidId, 0, sem_.tls_listener_type()};
        cur_meta().node_types[id] = sem_.tls_listener_type();
        return sem_.tls_listener_type();
    }

    if (fname == "tls_connect" || fname == "tls_connect_insecure") {
        if (raw_args.size() != 2) {
            diags_.error("E0231", "'" + fname + "' expects 2 arguments (host, port)", n.span);
            return 0;
        }
        check_expr(raw_args[0], sem_.str_type());
        check_expr(raw_args[1], sem_.i64_type());
        sem_.uses_tls = true;
        cur_meta().calls[id] = {(fname == "tls_connect") ? CallKind::TlsConnect : CallKind::TlsConnectInsecure,
                                kInvalidId, 0, sem_.tls_stream_type()};
        cur_meta().node_types[id] = sem_.tls_stream_type();
        return sem_.tls_stream_type();
    }

    // Built-in dynamic string constructors
    if (fname == "string_new") {
        if (!raw_args.empty()) {
            diags_.error("E0231", "'string_new' expects no arguments", n.span);
            return 0;
        }
        cur_meta().calls[id] = {CallKind::StringNew, kInvalidId, 0, sem_.string_type()};
        cur_meta().node_types[id] = sem_.string_type();
        return sem_.string_type();
    }
    if (fname == "string_from") {
        if (raw_args.size() != 1) {
            diags_.error("E0231", "'string_from' expects 1 argument", n.span);
            return 0;
        }
        check_expr(raw_args[0], sem_.str_type());
        cur_meta().calls[id] = {CallKind::StringFrom, kInvalidId, 0, sem_.string_type()};
        cur_meta().node_types[id] = sem_.string_type();
        return sem_.string_type();
    }

    if (fname == "to_cstr") {
        if (raw_args.size() != 1) {
            diags_.error("E0231", "'to_cstr' expects 1 argument", n.span);
            return 0;
        }
        check_expr(raw_args[0], sem_.str_type());
        cur_meta().calls[id] = {CallKind::StrToCStr, kInvalidId, 0, sem_.cstr_type()};
        cur_meta().node_types[id] = sem_.cstr_type();
        return sem_.cstr_type();
    }
    if (fname == "cstr_to_str") {
        if (raw_args.size() != 1) {
            diags_.error("E0231", "'cstr_to_str' expects 1 argument", n.span);
            return 0;
        }
        check_expr(raw_args[0], sem_.cstr_type());
        cur_meta().calls[id] = {CallKind::CStrToStr, kInvalidId, 0, sem_.str_type()};
        cur_meta().node_types[id] = sem_.str_type();
        return sem_.str_type();
    }

    // Built-in Option/Result constructors
    if (fname == "Some") {
        if (raw_args.size() != 1) {
            diags_.error("E0301", "'Some' expects 1 argument", n.span);
            return 0;
        }
        TypeId exp_inner = (expected != kInvalidId && expected != 0 && sem_.types[expected].kind == TypeKind::Option)
                               ? sem_.types[expected].elem_type
                               : kInvalidId;
        TypeId vt = check_expr(raw_args[0], exp_inner);
        TypeId opt_t = get_or_create_option(vt);
        cur_meta().calls[id] = {CallKind::OptionSome, kInvalidId, 0, opt_t};
        cur_meta().node_types[id] = opt_t;
        return opt_t;
    }
    if (fname == "Ok" || fname == "Err") {
        if (raw_args.size() != 1) {
            diags_.error("E0302", "'" + fname + "' expects 1 argument", n.span);
            return 0;
        }
        if (expected == kInvalidId || expected == 0 || sem_.types[expected].kind != TypeKind::Result) {
            diags_.error("E0302",
                         "cannot infer Result<T, E> type for '" + fname + "'",
                         n.span,
                         "add an explicit type annotation (e.g. `let r: Result<i32, str> = " + fname + "(...)`)");
            return 0;
        }
        bool is_ok = (fname == "Ok");
        TypeId want = is_ok ? sem_.types[expected].elem_type : sem_.types[expected].err_type;
        TypeId at = check_expr(raw_args[0], want);
        if (at != 0 && at != want) {
            diags_.error("E0237",
                         "'" + fname + "' payload mismatch: expected '" + sem_.type_name(want) +
                             "', found '" + sem_.type_name(at) + "'",
                         ast_.nodes[raw_args[0]].span);
        }
        cur_meta().calls[id] = {is_ok ? CallKind::ResultOk : CallKind::ResultErr, kInvalidId, 0, expected};
        cur_meta().node_types[id] = expected;
        return expected;
    }

    // Built-in container constructor: vec<T>(cap)
    if (fname == "vec") {
        TypeId elem_t = 0;
        if (n.type_ref != kInvalidId && ast_.types[n.type_ref].args_len == 1) {
            elem_t = resolve_type_ref(ast_.type_ids[ast_.types[n.type_ref].args_start]);
        } else {
            diags_.error("E0508", "cannot infer element type for 'vec'", n.span,
                         "specify it explicitly as `vec<T>(capacity)`");
            return 0;
        }
        if (raw_args.size() != 1) {
            diags_.error("E0508", "'vec<T>(cap)' expects exactly 1 capacity argument", n.span);
            return 0;
        }
        check_expr(raw_args[0], sem_.i64_type());
        if (elem_t == sem_.unit_type()) {
            diags_.error("E0508", "Vec element type cannot be '()'", n.span);
            return 0;
        }
        TypeId vt = get_or_create_vec(elem_t);
        cur_meta().calls[id] = {CallKind::VecNew, elem_t, 0, vt};
        cur_meta().node_types[id] = vt;
        return vt;
    }

    // Built-in container constructor: map<K, V>(cap)
    if (fname == "map") {
        TypeId key_t = 0;
        TypeId val_t = 0;
        if (n.type_ref != kInvalidId && ast_.types[n.type_ref].args_len == 2) {
            key_t = resolve_type_ref(ast_.type_ids[ast_.types[n.type_ref].args_start]);
            val_t = resolve_type_ref(ast_.type_ids[ast_.types[n.type_ref].args_start + 1]);
        } else {
            diags_.error("E0508", "cannot infer key/value types for 'map'", n.span,
                         "specify them explicitly as `map<K, V>(capacity)`");
            return 0;
        }
        if (raw_args.size() != 1) {
            diags_.error("E0508", "'map<K, V>(cap)' expects exactly 1 capacity argument", n.span);
            return 0;
        }
        check_expr(raw_args[0], sem_.i64_type());
        TypeId mt = get_or_create_map(key_t, val_t);
        cur_meta().calls[id] = {CallKind::MapNew, kInvalidId, 0, mt};
        cur_meta().node_types[id] = mt;
        return mt;
    }

    // Built-in concurrency constructors: channel<T>(cap), atomic_i64(init)
    if (fname == "channel") {
        sem_.uses_concurrency = true;
        TypeId elem_t = 0;
        if (n.type_ref != kInvalidId && ast_.types[n.type_ref].args_len == 1) {
            elem_t = resolve_type_ref(ast_.type_ids[ast_.types[n.type_ref].args_start]);
        } else if (expected != kInvalidId && expected != 0 && sem_.types[expected].kind == TypeKind::Channel) {
            elem_t = sem_.types[expected].elem_type;
        } else {
            diags_.error("E0507", "cannot infer element type for 'channel'", n.span,
                         "specify it explicitly as `channel<T>(capacity)`");
            return 0;
        }
        if (raw_args.size() != 1) {
            diags_.error("E0507", "'channel<T>(cap)' expects exactly 1 capacity argument", n.span);
            return 0;
        }
        check_expr(raw_args[0], sem_.i32_type());
        TypeId ch_t = get_or_create_channel(elem_t);
        cur_meta().calls[id] = {CallKind::ChanNew, elem_t, 0, ch_t};
        cur_meta().node_types[id] = ch_t;
        return ch_t;
    }
    if (fname == "atomic_i64") {
        sem_.uses_concurrency = true;
        if (raw_args.size() != 1) {
            diags_.error("E0507", "'atomic_i64(init)' expects exactly 1 initial value", n.span);
            return 0;
        }
        check_expr(raw_args[0], sem_.i64_type());
        TypeId at_t = sem_.atomic_i64_type();
        cur_meta().calls[id] = {CallKind::AtomicNew, kInvalidId, 0, at_t};
        cur_meta().node_types[id] = at_t;
        return at_t;
    }

    // Generic function call (explicit `f<T>(x)` or inferred `f(x)`)
    uint32_t gidx = find_gen_in_scope(fname);
    if (gidx != kInvalidId) {
        const auto& gt = sem_.gen_fns[gidx];
        std::vector<TypeId> targs;
        if (n.type_ref != kInvalidId) {
            const auto& tr = ast_.types[n.type_ref];
            for (uint32_t i = 0; i < tr.args_len; ++i) {
                targs.push_back(resolve_type_ref(ast_.type_ids[tr.args_start + i]));
            }
            for (auto a : raw_args) {
                NodeId inner = (ast_.nodes[a].kind == NodeKind::ModeArg) ? ast_.nodes[a].a : a;
                check_expr(inner);
            }
        } else {
            const auto& fn_node = ast_.nodes[gt.decl_node];
            std::unordered_map<std::string, TypeId> inferred;
            for (uint32_t i = 0; i < raw_args.size() && i < fn_node.aux_len; ++i) {
                NodeId inner = (ast_.nodes[raw_args[i]].kind == NodeKind::ModeArg) ? ast_.nodes[raw_args[i]].a : raw_args[i];
                TypeId at = check_expr(inner);
                unify_type_param(ast_.params[fn_node.aux_start + i].type, at, gt.type_params, inferred);
            }
            for (const auto& tp : gt.type_params) {
                auto it = inferred.find(tp);
                if (it == inferred.end()) {
                    diags_.error("E0319",
                                 "could not infer generic type parameter '" + tp + "' for '" + fname + "'",
                                 n.span,
                                 "specify it explicitly as `" + fname + "<Type>(...)`");
                    return 0;
                }
                targs.push_back(it->second);
            }
        }
        uint32_t fi = instantiate_fn(gidx, targs, n.span);
        if (fi == kInvalidId) return 0;
        const auto& sig = sem_.functions[fi];
        if (raw_args.size() != sig.param_types.size()) {
            diags_.error("E0233",
                         "function '" + fname + "' expects " + std::to_string(sig.param_types.size()) +
                             " argument(s), got " + std::to_string(raw_args.size()),
                         n.span);
            return sig.ret_type;
        }
        for (size_t i = 0; i < raw_args.size(); ++i) {
            NodeId arg_id = raw_args[i];
            const auto& arg_n = ast_.nodes[arg_id];
            ParamMode call_mode = (arg_n.kind == NodeKind::ModeArg) ? arg_n.mode : ParamMode::Default;
            NodeId inner = (arg_n.kind == NodeKind::ModeArg) ? arg_n.a : arg_id;
            if (sig.param_modes[i] == ParamMode::Inout && call_mode != ParamMode::Inout) {
                diags_.error("E0234", "parameter '" + sig.param_names[i] + "' requires explicit 'inout'", arg_n.span);
            }
            TypeId at = check_expr(inner, sig.param_types[i]);
            if (at != 0 && sig.param_types[i] != 0 && at != sig.param_types[i]) {
                diags_.error("E0237",
                             "argument type mismatch: expected '" + sem_.type_name(sig.param_types[i]) +
                                 "', found '" + sem_.type_name(at) + "'",
                             ast_.nodes[inner].span);
            }
        }
        cur_meta().calls[id] = {CallKind::NormalFn, fi, 0, sig.ret_type};
        cur_meta().node_types[id] = sig.ret_type;
        return sig.ret_type;
    }

    uint32_t fi = find_fn_in_scope(fname);
    if (fi == kInvalidId) {
        if (fn_lookup_ambiguous_) {
            diags_.error("E0605",
                         "ambiguous function '" + fname +
                             "' imported from multiple modules; qualify it with a module path",
                         callee.span);
        } else {
            diags_.error("E0232", "undefined function '" + fname + "'", callee.span);
        }
        return 0;
    }
    const auto& sig = sem_.functions[fi];
    if (raw_args.size() != sig.param_types.size()) {
        diags_.error("E0233",
                     "function '" + fname + "' expects " + std::to_string(sig.param_types.size()) +
                         " argument(s), got " + std::to_string(raw_args.size()),
                     n.span);
        return sig.ret_type;
    }
    for (size_t i = 0; i < raw_args.size(); ++i) {
        NodeId arg_id = raw_args[i];
        const auto& arg_n = ast_.nodes[arg_id];
        ParamMode pmode = sig.param_modes[i];
        TypeId exp_t = sig.param_types[i];
        NodeId inner = arg_id;
        ParamMode call_mode = ParamMode::Default;
        if (arg_n.kind == NodeKind::ModeArg) {
            call_mode = arg_n.mode;
            inner = arg_n.a;
        }
        if (pmode == ParamMode::Inout) {
            if (call_mode != ParamMode::Inout) {
                diags_.error("E0234",
                             "parameter '" + sig.param_names[i] + "' requires explicit 'inout' at call site",
                             arg_n.span,
                             "write `inout <place>` to make mutation visible at the call site");
            }
            std::string reason;
            if (!is_mutable_place(inner, &reason)) {
                diags_.error("E0235", "cannot pass immutable place as 'inout': " + reason, ast_.nodes[inner].span,
                             "declare the binding with 'var' instead of 'let'");
            }
        } else if (call_mode == ParamMode::Inout) {
            diags_.error("E0236", "unexpected 'inout' for non-inout parameter '" + sig.param_names[i] + "'", arg_n.span);
        }
        TypeId at = check_expr(inner, exp_t);
        if (at != 0 && exp_t != 0 && at != exp_t) {
            diags_.error("E0237",
                         "argument type mismatch for '" + sig.param_names[i] + "': expected '" +
                             sem_.type_name(exp_t) + "', found '" + sem_.type_name(at) + "'",
                         ast_.nodes[inner].span);
        }
    }
    cur_meta().calls[id] = {CallKind::NormalFn, fi, 0, sig.ret_type};
    cur_meta().node_types[id] = sig.ret_type;
    return sig.ret_type;
}

void Resolver::bind_pattern(PatternId pid, TypeId scrut_t, bool& binds_err) {
    if (pid == kInvalidId) return;
    const auto& p = ast_.patterns[pid];
    switch (p.kind) {
        case PatternKind::Wildcard:
            break;
        case PatternKind::Ident:
            define_var(std::string(src_.slice(p.base_name)), scrut_t, false, p.span);
            cur_meta().pat_bind_types[pid] = scrut_t;
            break;
        case PatternKind::IntLit:
            if (scrut_t != 0 && !sem_.is_integer(scrut_t)) {
                diags_.error("E0322", "integer pattern does not match '" + sem_.type_name(scrut_t) + "'", p.span);
                binds_err = true;
            }
            break;
        case PatternKind::BoolLit:
            if (scrut_t != 0 && scrut_t != sem_.bool_type()) {
                diags_.error("E0322", "bool pattern does not match '" + sem_.type_name(scrut_t) + "'", p.span);
                binds_err = true;
            }
            break;
        case PatternKind::CharLit:
            if (scrut_t != 0 && scrut_t != sem_.char_type()) {
                diags_.error("E0322", "char pattern does not match '" + sem_.type_name(scrut_t) + "'", p.span);
                binds_err = true;
            }
            break;
        case PatternKind::StringLit:
            if (scrut_t != 0 && scrut_t != sem_.str_type()) {
                diags_.error("E0322", "string pattern does not match '" + sem_.type_name(scrut_t) + "'", p.span);
                binds_err = true;
            }
            break;
        case PatternKind::Variant: {
            std::string bname(src_.slice(p.base_name));
            std::string vname(src_.slice(p.variant_name));
            const auto& sti = sem_.types[scrut_t];
            if (sti.kind == TypeKind::Option) {
                if (bname == "Some" && vname.empty()) {
                    if (p.inner != kInvalidId) bind_pattern(p.inner, sti.elem_type, binds_err);
                } else if (bname == "None" && vname.empty()) {
                    if (p.inner != kInvalidId) {
                        diags_.error("E0323", "'None' pattern takes no payload", p.span);
                    }
                } else {
                    diags_.error("E0324", "expected 'Some(...)' or 'None' for '" + sti.name + "'", p.span);
                    binds_err = true;
                }
                break;
            }
            if (sti.kind == TypeKind::Result) {
                if (bname == "Ok" && vname.empty()) {
                    if (p.inner != kInvalidId) bind_pattern(p.inner, sti.elem_type, binds_err);
                } else if (bname == "Err" && vname.empty()) {
                    if (p.inner != kInvalidId) bind_pattern(p.inner, sti.err_type, binds_err);
                } else {
                    diags_.error("E0324", "expected 'Ok(...)' or 'Err(...)' for '" + sti.name + "'", p.span);
                    binds_err = true;
                }
                break;
            }
            if (sti.kind == TypeKind::Enum) {
                const auto& en = sem_.enums[sti.decl_id];
                if (bname != en.name) {
                    diags_.error("E0324", "pattern enum '" + bname + "' does not match '" + en.name + "'", p.span);
                    binds_err = true;
                    break;
                }
                bool found = false;
                for (uint32_t vi = 0; vi < en.variants.size(); ++vi) {
                    if (en.variants[vi].name == vname) {
                        found = true;
                        cur_meta().pat_variants[pid] = {sti.decl_id, vi};
                        TypeId pt = en.variants[vi].payload_type;
                        if (pt != kInvalidId && p.inner != kInvalidId) {
                            bind_pattern(p.inner, pt, binds_err);
                        } else if (pt == kInvalidId && p.inner != kInvalidId) {
                            diags_.error("E0323", "unit variant '" + vname + "' takes no payload pattern", p.span);
                        }
                        break;
                    }
                }
                if (!found) {
                    diags_.error("E0250", "enum '" + en.name + "' has no variant '" + vname + "'", p.variant_name);
                    binds_err = true;
                }
                break;
            }
            diags_.error("E0324", "variant pattern cannot match type '" + sti.name + "'", p.span);
            binds_err = true;
            break;
        }
        case PatternKind::Or:
            for (uint32_t i = 0; i < p.list_len; ++i) {
                bind_pattern(ast_.pattern_ids[p.list_start + i], scrut_t, binds_err);
            }
            break;
    }
}

void Resolver::check_exhaustiveness(NodeId match_node, TypeId scrut_t, uint32_t arms_start, uint32_t arms_len) {
    if (scrut_t == 0) return;
    const auto& sti = sem_.types[scrut_t];
    bool has_wildcard = false;
    bool seen_true = false, seen_false = false;
    bool seen_some = false, seen_none = false;
    bool seen_ok = false, seen_err = false;
    std::set<std::string> seen_variants;

    auto mark = [&](auto&& self, PatternId pid) -> void {
        const auto& p = ast_.patterns[pid];
        if (p.kind == PatternKind::Wildcard || p.kind == PatternKind::Ident) {
            has_wildcard = true;
        } else if (p.kind == PatternKind::BoolLit) {
            if (p.bool_val) seen_true = true; else seen_false = true;
        } else if (p.kind == PatternKind::Variant) {
            std::string b(src_.slice(p.base_name));
            std::string v(src_.slice(p.variant_name));
            if (sti.kind == TypeKind::Option) {
                if (b == "Some") seen_some = true;
                if (b == "None") seen_none = true;
            } else if (sti.kind == TypeKind::Result) {
                if (b == "Ok") seen_ok = true;
                if (b == "Err") seen_err = true;
            } else if (sti.kind == TypeKind::Enum) {
                seen_variants.insert(v);
            }
        } else if (p.kind == PatternKind::Or) {
            for (uint32_t i = 0; i < p.list_len; ++i) self(self, ast_.pattern_ids[p.list_start + i]);
        }
    };

    for (uint32_t i = 0; i < arms_len; ++i) {
        const auto& arm = ast_.match_arms[arms_start + i];
        if (has_wildcard) {
            diags_.warn("W0321", "unreachable match arm after wildcard pattern", arm.span);
        }
        if (arm.guard == kInvalidId) {
            mark(mark, arm.pattern);
        }
    }

    if (has_wildcard) return;
    if (sti.kind == TypeKind::Bool) {
        if (!seen_true || !seen_false) {
            std::string missing = (!seen_true && !seen_false) ? "true, false" : (!seen_true ? "true" : "false");
            diags_.error("E0320", "non-exhaustive match on 'bool': missing " + missing, ast_.nodes[match_node].span);
        }
    } else if (sti.kind == TypeKind::Option) {
        if (!seen_some || !seen_none) {
            std::string missing = (!seen_some && !seen_none) ? "Some(_), None" : (!seen_some ? "Some(_)" : "None");
            diags_.error("E0320", "non-exhaustive match on '" + sti.name + "': missing " + missing, ast_.nodes[match_node].span);
        }
    } else if (sti.kind == TypeKind::Result) {
        if (!seen_ok || !seen_err) {
            std::string missing = (!seen_ok && !seen_err) ? "Ok(_), Err(_)" : (!seen_ok ? "Ok(_)" : "Err(_)");
            diags_.error("E0320", "non-exhaustive match on '" + sti.name + "': missing " + missing, ast_.nodes[match_node].span);
        }
    } else if (sti.kind == TypeKind::Enum) {
        const auto& en = sem_.enums[sti.decl_id];
        std::string missing;
        for (const auto& v : en.variants) {
            if (!seen_variants.count(v.name)) {
                if (!missing.empty()) missing += ", ";
                missing += en.name + "." + v.name;
            }
        }
        if (!missing.empty()) {
            diags_.error("E0320", "non-exhaustive match on '" + en.name + "': missing " + missing, ast_.nodes[match_node].span);
        }
    } else {
        diags_.error("E0320",
                     "non-exhaustive match on '" + sti.name + "': add a wildcard '_' arm",
                     ast_.nodes[match_node].span);
    }
}

TypeId Resolver::check_match(NodeId id, TypeId expected) {
    const auto& n = ast_.nodes[id];
    TypeId scrut_t = check_expr(n.a);
    TypeId result_t = (expected != kInvalidId) ? expected : kInvalidId;

    for (uint32_t i = 0; i < n.list_len; ++i) {
        const auto& arm = ast_.match_arms[n.list_start + i];
        push_scope();
        bool berr = false;
        bind_pattern(arm.pattern, scrut_t, berr);
        if (arm.guard != kInvalidId) {
            TypeId gt = check_expr(arm.guard, sem_.bool_type());
            if (gt != 0 && gt != sem_.bool_type()) {
                diags_.error("E0325", "match guard must be bool, found '" + sem_.type_name(gt) + "'", ast_.nodes[arm.guard].span);
            }
        }
        TypeId arm_t = sem_.unit_type();
        if (ast_.nodes[arm.body].kind == NodeKind::Block) {
            const auto& blk = ast_.nodes[arm.body];
            for (uint32_t s = 0; s < blk.list_len; ++s) {
                NodeId sid = ast_.node_ids[blk.list_start + s];
                if (s + 1 == blk.list_len && ast_.nodes[sid].kind == NodeKind::ExprStmt) {
                    arm_t = check_expr(ast_.nodes[sid].a, result_t);
                } else {
                    check_stmt(sid);
                }
            }
        } else {
            arm_t = check_expr(arm.body, result_t);
        }
        if (result_t == kInvalidId || result_t == 0) result_t = arm_t;
        else if (arm_t != 0 && arm_t != result_t && expected != sem_.unit_type()) {
            diags_.error("E0326",
                         "match arm type mismatch: expected '" + sem_.type_name(result_t) +
                             "', found '" + sem_.type_name(arm_t) + "'",
                         ast_.nodes[arm.body].span);
        }
        pop_scope();
    }

    check_exhaustiveness(id, scrut_t, n.list_start, n.list_len);
    if (result_t == kInvalidId) result_t = sem_.unit_type();
    cur_meta().node_types[id] = result_t;
    return result_t;
}

TypeId Resolver::check_try(NodeId id) {
    const auto& n = ast_.nodes[id];
    TypeId inner_t = check_expr(n.a);
    if (inner_t == 0) return 0;
    const auto& ti = sem_.types[inner_t];
    const auto& ret_info = sem_.types[current_ret_type_];

    if (ti.kind == TypeKind::Option) {
        if (ret_info.kind != TypeKind::Option) {
            diags_.error("E0305",
                         "cannot use '?' on '" + ti.name + "' inside function returning '" + ret_info.name + "'",
                         n.span,
                         "change function return type to an Option (`T?`)");
            return 0;
        }
        cur_meta().node_types[id] = ti.elem_type;
        return ti.elem_type;
    }
    if (ti.kind == TypeKind::Result) {
        if (ret_info.kind != TypeKind::Result || ret_info.err_type != ti.err_type) {
            diags_.error("E0306",
                         "cannot use '?' on '" + ti.name + "' inside function returning '" + ret_info.name + "'",
                         n.span,
                         "enclosing function must return Result<..., " + sem_.type_name(ti.err_type) + ">");
            return 0;
        }
        cur_meta().node_types[id] = ti.elem_type;
        return ti.elem_type;
    }
    diags_.error("E0307", "'?' requires Option or Result operand, found '" + ti.name + "'", n.span);
    return 0;
}

TypeId Resolver::check_comptime_expr(NodeId id) {
    const auto& n = ast_.nodes[id];
    std::unordered_map<std::string, ComptimeValue> env;
    int steps = 0;
    bool returned = false;
    ComptimeValue cv;
    if (!eval_comptime_block(n.b, cv, env, steps, returned)) {
        diags_.error("E0331", "failed to evaluate 'comptime' block at compile time", n.span);
        return 0;
    }
    cur_meta().comptime_vals[id] = cv;
    TypeId t = cv.is_bool ? sem_.bool_type() : sem_.i32_type();
    cur_meta().node_types[id] = t;
    return t;
}

TypeId Resolver::check_expr(NodeId id, TypeId expected) {
    if (id == kInvalidId) return 0;
    const auto& n = ast_.nodes[id];
    TypeId result = 0;

    switch (n.kind) {
        case NodeKind::IntLit:
            result = (expected != kInvalidId && sem_.is_integer(expected)) ? expected : sem_.i32_type();
            break;
        case NodeKind::FloatLit:
            result = (expected != kInvalidId && sem_.is_float(expected)) ? expected : sem_.f64_type();
            break;
        case NodeKind::StringLit:
            // A literal is NUL-terminated, so it can also be used as a `cstr`.
            result = (expected != kInvalidId && expected != 0 &&
                      sem_.types[expected].kind == TypeKind::CStr)
                         ? expected
                         : sem_.str_type();
            break;
        case NodeKind::CharLit: result = sem_.char_type(); break;
        case NodeKind::BoolLit: result = sem_.bool_type(); break;
        case NodeKind::UnitLit: result = sem_.unit_type(); break;
        case NodeKind::Ident: {
            std::string name(src_.slice(n.name));
            if (name == "None") {
                if (expected == kInvalidId || expected == 0 || sem_.types[expected].kind != TypeKind::Option) {
                    diags_.error("E0301", "cannot infer type for 'None'", n.span,
                                 "add an explicit type annotation (e.g. `let x: i32? = None`)");
                    result = 0;
                } else {
                    cur_meta().none_types[id] = expected;
                    result = expected;
                }
                break;
            }
            if (const VarBinding* v = lookup_var(name)) {
                result = v->type_id;
                cur_meta().ident_bindings[id] = v->decl_span.start;
            } else if (uint32_t cid = find_const_in_scope(name); cid != kInvalidId) {
                cur_meta().const_refs[id] = cid;
                result = sem_.consts[cid].type_id;
            } else {
                uint32_t fi = find_fn_in_scope(name);
                if (fi != kInvalidId) {
                    const auto& fsig = sem_.functions[fi];
                    cur_meta().fn_refs.push_back(fi);
                    cur_meta().fn_refs_by_node[id] = fi;
                    result = get_or_create_fn_type(fsig.param_types, fsig.ret_type);
                } else if (fn_lookup_ambiguous_) {
                    diags_.error("E0605",
                                 "ambiguous function '" + name +
                                     "' imported from multiple modules; qualify it with a module path",
                                 n.span);
                    result = 0;
                } else {
                    diags_.error("E0240", "undefined identifier '" + name + "'", n.span);
                    result = 0;
                }
            }
            break;
        }
        case NodeKind::Unary: {
            TypeId sub = check_expr(n.a, expected);
            if (n.un_op == UnOp::Neg) {
                if (sub != 0 && !sem_.is_numeric(sub)) diags_.error("E0241", "unary '-' requires numeric operand", n.span);
                result = sub;
            } else if (n.un_op == UnOp::Not) {
                if (sub != 0 && sub != sem_.bool_type()) diags_.error("E0242", "unary '!' requires bool operand", n.span);
                result = sem_.bool_type();
            } else {
                if (sub != 0 && !sem_.is_integer(sub)) diags_.error("E0243", "unary '~' requires integer operand", n.span);
                result = sub;
            }
            break;
        }
        case NodeKind::Binary: {
            if (is_assign_op(n.bin_op)) {
                std::string reason;
                bool assign_ok = false;
                if (ast_.nodes[n.a].kind == NodeKind::Index) {
                    TypeId base_t = check_expr(ast_.nodes[n.a].a);
                    if (base_t != 0 && sem_.is_array(base_t)) {
                        assign_ok = is_mutable_place(ast_.nodes[n.a].a, &reason);
                    } else {
                        assign_ok = is_mutable_place(n.a, &reason);
                    }
                } else {
                    assign_ok = is_mutable_place(n.a, &reason);
                }
                if (!assign_ok) {
                    diags_.error("E0244", "cannot assign: " + reason, ast_.nodes[n.a].span,
                                 "declare the binding with 'var' instead of 'let'");
                }
                TypeId lt = check_expr(n.a);
                TypeId rt = check_expr(n.b, lt);
                if (lt != 0 && rt != 0 && lt != rt) {
                    bool both_same_elem_ref =
                        sem_.types[lt].kind == TypeKind::RegionRef &&
                        sem_.types[rt].kind == TypeKind::RegionRef &&
                        sem_.types[lt].elem_type == sem_.types[rt].elem_type;
                    if (!both_same_elem_ref) {
                        diags_.error("E0245",
                                     "assignment type mismatch: expected '" + sem_.type_name(lt) +
                                         "', found '" + sem_.type_name(rt) + "'",
                                     ast_.nodes[n.b].span);
                    }
                }
                result = sem_.unit_type();
                break;
            }
            TypeId lt = check_expr(n.a, expected);
            TypeId rt = check_expr(n.b, lt != 0 ? lt : expected);
            if (lt != 0 && rt != 0 && lt != rt) {
                diags_.error("E0246",
                             "binary operand type mismatch: '" + sem_.type_name(lt) + "' vs '" + sem_.type_name(rt) + "'",
                             n.span);
            }
            switch (n.bin_op) {
                case BinOp::Eq: case BinOp::Ne:
                case BinOp::Lt: case BinOp::Le:
                case BinOp::Gt: case BinOp::Ge:
                case BinOp::And: case BinOp::Or:
                    result = sem_.bool_type();
                    break;
                default:
                    result = (lt != 0) ? lt : rt;
                    break;
            }
            break;
        }
        case NodeKind::Call: {
            result = check_call(id, expected);
            if (result != 0 && id != awaited_call_) {
                auto cit = cur_meta().calls.find(id);
                if (cit != cur_meta().calls.end() && cit->second.kind == CallKind::NormalFn &&
                    cit->second.target_id < sem_.functions.size() &&
                    sem_.functions[cit->second.target_id].is_async) {
                    if (current_fn_idx_ == kInvalidId || !sem_.functions[current_fn_idx_].is_async) {
                        diags_.error("E0509",
                                     "'async' call is only allowed inside an 'async fn'",
                                     ast_.nodes[id].span,
                                     "add 'async' to the enclosing function declaration");
                    }
                    sem_.uses_concurrency = true;
                    TypeId fut_t = get_or_create_future(sem_.functions[cit->second.target_id].ret_type);
                    if (fut_t != 0) {
                        cur_meta().node_types[id] = fut_t;
                        result = fut_t;
                    }
                }
            }
            break;
        }
        case NodeKind::ArrayLit: {
            TypeId expected_elem = 0;
            if (expected != 0 && expected < sem_.types.size() && sem_.is_array(expected)) {
                expected_elem = sem_.types[expected].elem_type;
            }
            TypeId elem_t = expected_elem;
            for (uint32_t i = 0; i < n.list_len; ++i) {
                TypeId et = check_expr(ast_.node_ids[n.list_start + i], elem_t != 0 ? elem_t : kInvalidId);
                if (elem_t == 0) {
                    elem_t = et;
                } else if (et != 0 && et != elem_t) {
                    diags_.error("E0246",
                                 "array element type mismatch: '" + sem_.type_name(elem_t) +
                                     "' vs '" + sem_.type_name(et) + "'",
                                 ast_.nodes[ast_.node_ids[n.list_start + i]].span);
                }
            }
            if (n.list_len == 0) {
                if (expected_elem == 0) {
                    diags_.error("E0259", "cannot infer element type for an empty array literal", n.span,
                                 "add an explicit array type annotation such as `[i64; 0]`");
                    result = 0;
                } else {
                    result = get_or_create_array(expected_elem, 0);
                }
                break;
            }
            if (elem_t == 0) {
                result = 0;
                break;
            }
            result = get_or_create_array(elem_t, n.list_len);
            break;
        }
        case NodeKind::Index: {
            TypeId obj_t = check_expr(n.a);
            TypeId idx_t = check_expr(n.b, sem_.i64_type());
            if (obj_t == 0) break;
            if (sem_.types[obj_t].kind == TypeKind::Args) {
                if (idx_t != 0 && idx_t != sem_.i64_type()) {
                    diags_.error("E0258", "index must be i64, got '" + sem_.type_name(idx_t) + "'", n.span);
                    break;
                }
                // args[i] -> str, a non-owning view into argv[i].
                cur_meta().calls[id] = {CallKind::ArgsIndex, kInvalidId, 0, sem_.str_type()};
                cur_meta().node_types[id] = sem_.str_type();
                result = sem_.str_type();
                break;
            }
            if (sem_.is_array(obj_t)) {
                if (idx_t != 0 && idx_t != sem_.i64_type()) {
                    diags_.error("E0258", "array index must be i64, got '" + sem_.type_name(idx_t) + "'", n.span);
                    break;
                }
                TypeId elem_t = sem_.types[obj_t].elem_type;
                cur_meta().calls[id] = {CallKind::ArrayIndex, kInvalidId, 0, elem_t};
                cur_meta().node_types[id] = elem_t;
                result = elem_t;
                break;
            }
            if (sem_.types[obj_t].kind != TypeKind::Vec) {
                diags_.error("E0257", "cannot index type '" + sem_.type_name(obj_t) + "' (only Vec<T>, Args, and fixed arrays)", n.span);
                break;
            }
            if (idx_t != 0 && idx_t != sem_.i64_type()) {
                diags_.error("E0258", "Vec index must be i64, got '" + sem_.type_name(idx_t) + "'", n.span);
                break;
            }
            TypeId elem_t = sem_.types[obj_t].elem_type;
            cur_meta().calls[id] = {CallKind::VecIndex, kInvalidId, 0, elem_t};
            cur_meta().node_types[id] = elem_t;
            result = elem_t;
            break;
        }
        case NodeKind::FieldAccess: {
            const auto& obj = ast_.nodes[n.a];
            if (obj.kind == NodeKind::Ident) {
                std::string oname(src_.slice(obj.name));
                TypeId enum_tid = find_type_in_scope(oname);
                if (enum_tid != kInvalidId && sem_.types[enum_tid].kind == TypeKind::Enum) {
                    uint32_t ei = sem_.types[enum_tid].decl_id;
                    const auto& en = sem_.enums[ei];
                    std::string vname(src_.slice(n.name));
                    for (uint32_t vi = 0; vi < en.variants.size(); ++vi) {
                        if (en.variants[vi].name == vname) {
                            cur_meta().variant_refs[id] = {ei, vi};
                            result = en.type_id;
                            break;
                        }
                    }
                    if (result == 0) {
                        diags_.error("E0250", "enum '" + en.name + "' has no variant '" + vname + "'", n.name);
                    }
                    break;
                }
            }
            TypeId ot = check_expr(n.a);
            if (ot != 0 && sem_.types[ot].kind == TypeKind::Struct) {
                const auto& st = sem_.structs[sem_.types[ot].decl_id];
                std::string fname(src_.slice(n.name));
                for (const auto& f : st.fields) {
                    if (f.name == fname) { result = f.type_id; break; }
                }
                if (result == 0) {
                    diags_.error("E0251", "struct '" + st.name + "' has no field '" + fname + "'", n.name);
                }
            } else if (ot != 0) {
                diags_.error("E0252", "type '" + sem_.type_name(ot) + "' has no fields", n.span);
            }
            break;
        }
        case NodeKind::StructLit: {
            std::string sname(src_.slice(n.name));
            TypeId st_tid = 0;
            uint32_t git = find_gen_struct_in_scope(sname);
            if (git != kInvalidId) {
                uint32_t gidx = git;
                const auto& gt = sem_.gen_structs[gidx];
                std::vector<TypeId> targs;
                if (n.type_ref != kInvalidId) {
                    const auto& tr = ast_.types[n.type_ref];
                    for (uint32_t i = 0; i < tr.args_len; ++i) {
                        targs.push_back(resolve_type_ref(ast_.type_ids[tr.args_start + i]));
                    }
                } else {
                    // Infer generic struct type params from field init exprs
                    std::unordered_map<std::string, TypeId> inferred;
                    const auto& sn = ast_.nodes[gt.decl_node];
                    for (uint32_t i = 0; i < n.aux_len; ++i) {
                        const auto& fi = ast_.field_inits[n.aux_start + i];
                        std::string fname(src_.slice(fi.name));
                        TypeId vt = check_expr(fi.value);
                        for (uint32_t k = 0; k < sn.aux_len; ++k) {
                            const auto& fd = ast_.fields[sn.aux_start + k];
                            if (src_.slice(fd.name) == fname) {
                                unify_type_param(fd.type, vt, gt.param_names, inferred);
                            }
                        }
                    }
                    for (const auto& tp : gt.param_names) {
                        auto it = inferred.find(tp);
                        if (it == inferred.end()) {
                            diags_.error("E0319", "cannot infer generic parameter '" + tp + "' for struct '" + sname + "'", n.span);
                            return 0;
                        }
                        targs.push_back(it->second);
                    }
                }
                st_tid = instantiate_struct(gidx, targs, n.span);
            } else {
                TypeId tid = find_type_in_scope(sname);
                if (tid == kInvalidId || sem_.types[tid].kind != TypeKind::Struct) {
                    diags_.error("E0253", "unknown struct type '" + sname + "'", n.name);
                    return 0;
                }
                st_tid = tid;
            }
            if (st_tid == 0) return 0;
            const auto& st = sem_.structs[sem_.types[st_tid].decl_id];
            std::vector<bool> seen(st.fields.size(), false);
            for (uint32_t i = 0; i < n.aux_len; ++i) {
                const auto& fi = ast_.field_inits[n.aux_start + i];
                std::string fname(src_.slice(fi.name));
                int found = -1;
                for (size_t k = 0; k < st.fields.size(); ++k) {
                    if (st.fields[k].name == fname) { found = static_cast<int>(k); break; }
                }
                if (found < 0) {
                    diags_.error("E0254", "struct '" + st.name + "' has no field '" + fname + "'", fi.name);
                    check_expr(fi.value);
                    continue;
                }
                seen[found] = true;
                TypeId vt = check_expr(fi.value, st.fields[found].type_id);
                if (vt != 0 && st.fields[found].type_id != 0 && vt != st.fields[found].type_id) {
                    diags_.error("E0255",
                                 "field '" + fname + "' type mismatch: expected '" +
                                     sem_.type_name(st.fields[found].type_id) + "', found '" + sem_.type_name(vt) + "'",
                                 ast_.nodes[fi.value].span);
                }
            }
            for (size_t k = 0; k < st.fields.size(); ++k) {
                if (!seen[k]) {
                    diags_.error("E0256", "missing field '" + st.fields[k].name + "' in struct '" + st.name + "'", n.span);
                }
            }
            cur_meta().struct_lit_types[id] = st_tid;
            result = st_tid;
            break;
        }
        case NodeKind::Cast: {
            TypeId src_t = check_expr(n.a);
            TypeId dst_t = resolve_type_ref(n.type_ref);
            if (src_t != 0 && dst_t != 0) {
                bool ok = (src_t == dst_t) ||
                          (sem_.is_numeric(src_t) && sem_.is_numeric(dst_t)) ||
                          (sem_.types[src_t].kind == TypeKind::Bool && sem_.is_integer(dst_t)) ||
                          (sem_.types[src_t].kind == TypeKind::Enum && sem_.is_integer(dst_t));
                if (!ok) {
                    diags_.error("E0260",
                                 "invalid cast from '" + sem_.type_name(src_t) + "' to '" + sem_.type_name(dst_t) + "'",
                                 n.span);
                }
            }
            result = dst_t;
            break;
        }
        case NodeKind::MatchExpr:
            result = check_match(id, expected);
            break;
        case NodeKind::TryExpr:
            result = check_try(id);
            break;
        case NodeKind::AwaitExpr: {
            if (current_fn_idx_ == kInvalidId || !sem_.functions[current_fn_idx_].is_async) {
                diags_.error("E0509", "'await' is only allowed inside an 'async fn'", n.span,
                             "add 'async' to the enclosing function declaration");
            }
            sem_.uses_concurrency = true;
            NodeId prev_awaited = awaited_call_;
            if (n.a != kInvalidId && ast_.nodes[n.a].kind == NodeKind::Call) {
                awaited_call_ = n.a;
            }
            TypeId inner_t = check_expr(n.a, expected);
            awaited_call_ = prev_awaited;
            if (inner_t == 0) {
                result = 0;
                break;
            }
            bool is_async_call = false;
            if (n.a != kInvalidId) {
                auto cit = cur_meta().calls.find(n.a);
                if (cit != cur_meta().calls.end() && cit->second.kind == CallKind::NormalFn &&
                    cit->second.target_id < sem_.functions.size() &&
                    sem_.functions[cit->second.target_id].is_async) {
                    is_async_call = true;
                }
            }
            if (is_async_call) {
                TypeId task_t = get_or_create_task(id, inner_t);
                if (task_t != 0) cur_meta().await_task_types[id] = task_t;
                result = inner_t;
            } else if (sem_.types[inner_t].kind == TypeKind::Task) {
                cur_meta().await_task_types[id] = inner_t;
                result = sem_.types[inner_t].elem_type;
            } else {
                diags_.error("E0510",
                             "'await' expects a call to an 'async fn' or a value of type 'Task', found '" +
                                 sem_.type_name(inner_t) + "'",
                             n.span);
                result = 0;
            }
            break;
        }
        case NodeKind::ComptimeExpr:
            result = check_comptime_expr(id);
            break;
        case NodeKind::RegionExpr: {
            std::string rname(src_.slice(n.name));
            sem_.region_names[id] = rname;
            region_scopes_.push_back({rname, id});
            push_scope();
            TypeId res = sem_.unit_type();
            if (n.b != kInvalidId) {
                const auto& blk = ast_.nodes[n.b];
                for (uint32_t i = 0; i < blk.list_len; ++i) {
                    NodeId sid = ast_.node_ids[blk.list_start + i];
                    if (i + 1 == blk.list_len && ast_.nodes[sid].kind == NodeKind::ExprStmt) {
                        res = check_expr(ast_.nodes[sid].a, expected);
                    } else {
                        check_stmt(sid);
                    }
                }
            }
            pop_scope();
            region_scopes_.pop_back();
            result = res;
            break;
        }
        case NodeKind::ScopeExpr: {
            sem_.uses_concurrency = true;
            std::string sname(src_.slice(n.name));
            sem_.scope_names[id] = sname;
            conc_scopes_.push_back({sname, id});
            push_scope();
            TypeId res = sem_.unit_type();
            if (n.b != kInvalidId) {
                const auto& blk = ast_.nodes[n.b];
                for (uint32_t i = 0; i < blk.list_len; ++i) {
                    NodeId sid = ast_.node_ids[blk.list_start + i];
                    if (i + 1 == blk.list_len && ast_.nodes[sid].kind == NodeKind::ExprStmt) {
                        res = check_expr(ast_.nodes[sid].a, expected);
                    } else {
                        check_stmt(sid);
                    }
                }
            }
            pop_scope();
            conc_scopes_.pop_back();
            result = res;
            break;
        }
        case NodeKind::UnsafeExpr: {
            push_scope();
            TypeId res = sem_.unit_type();
            if (n.b != kInvalidId) {
                const auto& blk = ast_.nodes[n.b];
                for (uint32_t i = 0; i < blk.list_len; ++i) {
                    NodeId sid = ast_.node_ids[blk.list_start + i];
                    if (i + 1 == blk.list_len && ast_.nodes[sid].kind == NodeKind::ExprStmt) {
                        res = check_expr(ast_.nodes[sid].a, expected);
                    } else {
                        check_stmt(sid);
                    }
                }
            }
            pop_scope();
            result = res;
            break;
        }
        case NodeKind::ModeArg:
            diags_.error("E0261", "ownership mode modifier is only valid on function call arguments", n.span);
            result = check_expr(n.a, expected);
            break;
        default:
            break;
    }

    cur_meta().node_types[id] = result;
    return result;
}

} // namespace rime
