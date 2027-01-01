#pragma once

#include "compiler/diagnostics/diagnostics.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace rime {

using NodeId = uint32_t;
using TypeRefId = uint32_t;
using PatternId = uint32_t;
static constexpr uint32_t kInvalidId = 0xFFFFFFFFu;

enum class ParamMode : uint8_t {
    Default = 0, // read for non-Copy, value copy for small Copy
    Read,
    Inout,
    Move,
};

enum class TypeRefKind : uint8_t {
    Named,
    Unit,
    Option,  // T?
    Generic, // Name<T1, T2, ...>
    Function, // fn(T1, T2) -> R; type_ids = [params..., return]
    Array,   // [T; N]; args = [T], name = span of N
};

struct TypeRef {
    TypeRefKind kind = TypeRefKind::Named;
    Span name;
    Span span;
    uint32_t args_start = 0; // slice into AstArena::type_ids
    uint32_t args_len = 0;
    uint32_t array_len = 0; // fixed inline array length for TypeRefKind::Array
};

struct GenericParam {
    Span name;
    Span bound; // empty span if unconstrained
    Span span;
};

struct Param {
    ParamMode mode = ParamMode::Default;
    Span name;
    TypeRefId type = kInvalidId; // kInvalidId allowed for `self` receiver
    bool is_self = false;
    Span span;
};

struct FieldDecl {
    bool is_pub = false;
    Span name;
    TypeRefId type = kInvalidId;
    Span span;
};

struct EnumVariant {
    Span name;
    TypeRefId payload_type = kInvalidId; // kInvalidId for unit variant
    Span span;
};

enum class PatternKind : uint8_t {
    Wildcard,  // _
    Ident,     // x (or unit variant if resolved)
    IntLit,
    BoolLit,
    CharLit,
    StringLit,
    Variant,   // Enum.Var / Enum.Var(inner) / Some(inner) / None / Ok(inner) / Err(inner)
    Or,        // p1 | p2 | ...
};

struct Pattern {
    PatternKind kind = PatternKind::Wildcard;
    bool bool_val = false;
    bool neg_int = false;
    Span span;
    Span base_name;    // enum name or "Some"/"None"/"Ok"/"Err"
    Span variant_name; // variant name (empty if bare Some/None/Ok/Err)
    PatternId inner = kInvalidId;
    uint32_t list_start = 0; // for Or patterns (slice into pattern_ids)
    uint32_t list_len = 0;
};

struct MatchArm {
    PatternId pattern = kInvalidId;
    NodeId guard = kInvalidId; // optional `if cond`
    NodeId body = kInvalidId;  // expr or block
    Span span;
};

enum class BinOp : uint8_t {
    Add, Sub, Mul, Div, Mod,
    Eq, Ne, Lt, Le, Gt, Ge,
    And, Or,
    BitAnd, BitOr, BitXor,
    Assign, AddAssign, SubAssign, MulAssign, DivAssign, ModAssign,
};

enum class UnOp : uint8_t {
    Neg, Not, BitNot,
};

enum class NodeKind : uint8_t {
    Program,

    // Declarations
    FnDecl,
    StructDecl,
    EnumDecl,
    ConstDecl,
    TraitDecl,
    ImplBlock,
    UseDecl,
    CIncludeDecl,

    // Statements
    Block,
    LetStmt,
    VarStmt,
    ReturnStmt,
    IfStmt,
    WhileStmt,
    LoopStmt,
    BreakStmt,
    ContinueStmt,
    ExprStmt,

    // Expressions
    IntLit,
    FloatLit,
    StringLit,
    CharLit,
    BoolLit,
    UnitLit,
    Ident,
    ArrayLit,    // [e1, e2, ...]
    Binary,
    Unary,
    Call,
    Index,        // expr[i]
    FieldAccess,
    StructLit,
    Cast,
    ModeArg,
    MatchExpr,
    TryExpr,      // expr?
    AwaitExpr,    // await expr
    ComptimeExpr, // comptime { ... }
    RegionExpr,   // region r { ... }
    UnsafeExpr,   // unsafe { ... }
    ScopeExpr,    // scope s { ... }
};

enum EffectFlag : uint8_t {
    EFF_NONE   = 0,
    EFF_MUT    = 1 << 0,
    EFF_ALLOC  = 1 << 1,
    EFF_IO     = 1 << 2,
    EFF_ASYNC  = 1 << 3,
    EFF_UNSAFE = 1 << 4,
};

enum ContractFlag : uint8_t {
    CONTRACT_NONE    = 0,
    CONTRACT_PURE    = 1 << 0,
    CONTRACT_NOALLOC = 1 << 1,
    CONTRACT_NOIO    = 1 << 2,
};

struct FieldInit {
    Span name;
    NodeId value = kInvalidId;
    Span span;
};

// Item visibility. `pub` exports to every importer, `pub(pkg)` only to modules
// of the same package, and Private (the default) stays inside the module.
enum class Visibility : uint8_t { Private, Package, Public };

struct Node {
    NodeKind kind = NodeKind::Program;
    Visibility visibility = Visibility::Private;
    uint32_t module_idx = kInvalidId; // module owning a merged item; kInvalidId = main file
    bool is_pub() const { return visibility == Visibility::Public; }
    bool is_comptime = false;
    bool is_unsafe = false;
    bool is_async = false;
    bool is_extern = false;
    bool bool_val = false;
    uint8_t contracts = CONTRACT_NONE;
    ParamMode mode = ParamMode::Default;
    BinOp bin_op = BinOp::Add;
    UnOp un_op = UnOp::Neg;

    Span span;
    Span name;       // ident, decl name, field name, impl target type
    Span extra_name; // trait name in `impl Trait for Type`
    Span c_name;     // `@c_name("...")` C type name override on a struct

    TypeRefId type_ref = kInvalidId; // annotation, return type, cast target, or struct-lit type args container

    // Generic child slots
    NodeId a = kInvalidId;
    NodeId b = kInvalidId;
    NodeId c = kInvalidId;

    // Slice 1: node_ids or match_arms
    uint32_t list_start = 0;
    uint32_t list_len = 0;

    // Slice 2: params, fields, variants, or field_inits
    uint32_t aux_start = 0;
    uint32_t aux_len = 0;

    // Slice 3: generic_params (for FnDecl, StructDecl, ImplBlock)
    uint32_t gen_start = 0;
    uint32_t gen_len = 0;
};

struct ModuleImportInfo {
    std::string module;              // dotted module path as written in `use`
    std::vector<std::string> names;  // selected names; empty means import all
    bool import_all = false;
    uint32_t importer = kInvalidId;   // module index; kInvalidId = main file
};

struct AstArena {
    std::vector<Node> nodes;
    std::vector<TypeRef> types;
    std::vector<TypeRefId> type_ids;
    std::vector<GenericParam> gen_params;
    std::vector<NodeId> node_ids;
    std::vector<Param> params;
    std::vector<FieldDecl> fields;
    std::vector<EnumVariant> variants;
    std::vector<FieldInit> field_inits;
    std::vector<Pattern> patterns;
    std::vector<PatternId> pattern_ids;
    std::vector<Span> use_names;      // selected names in `use a.b.{X, Y}`
    std::vector<MatchArm> match_arms;
    std::vector<std::string> module_names;         // dotted name by module index
    std::vector<std::string> module_paths;          // canonical source path by module index
    std::vector<std::string> module_packages;      // package directory by module index
    std::string main_package;                      // package directory of main file
    std::vector<ModuleImportInfo> module_imports; // resolved `use` edges
    NodeId root = kInvalidId;

    NodeId add_node(Node n) {
        NodeId id = static_cast<NodeId>(nodes.size());
        nodes.push_back(n);
        return id;
    }

    TypeRefId add_type(TypeRef t) {
        TypeRefId id = static_cast<TypeRefId>(types.size());
        types.push_back(t);
        return id;
    }

    uint32_t push_type_ids(const std::vector<TypeRefId>& ids) {
        uint32_t start = static_cast<uint32_t>(type_ids.size());
        type_ids.insert(type_ids.end(), ids.begin(), ids.end());
        return start;
    }

    uint32_t push_gen_params(const std::vector<GenericParam>& gs) {
        uint32_t start = static_cast<uint32_t>(gen_params.size());
        gen_params.insert(gen_params.end(), gs.begin(), gs.end());
        return start;
    }

    uint32_t push_node_ids(const std::vector<NodeId>& ids) {
        uint32_t start = static_cast<uint32_t>(node_ids.size());
        node_ids.insert(node_ids.end(), ids.begin(), ids.end());
        return start;
    }

    uint32_t push_params(const std::vector<Param>& ps) {
        uint32_t start = static_cast<uint32_t>(params.size());
        params.insert(params.end(), ps.begin(), ps.end());
        return start;
    }

    uint32_t push_fields(const std::vector<FieldDecl>& fs) {
        uint32_t start = static_cast<uint32_t>(fields.size());
        fields.insert(fields.end(), fs.begin(), fs.end());
        return start;
    }

    uint32_t push_variants(const std::vector<EnumVariant>& vs) {
        uint32_t start = static_cast<uint32_t>(variants.size());
        variants.insert(variants.end(), vs.begin(), vs.end());
        return start;
    }

    uint32_t push_field_inits(const std::vector<FieldInit>& fi) {
        uint32_t start = static_cast<uint32_t>(field_inits.size());
        field_inits.insert(field_inits.end(), fi.begin(), fi.end());
        return start;
    }

    PatternId add_pattern(Pattern p) {
        PatternId id = static_cast<PatternId>(patterns.size());
        patterns.push_back(p);
        return id;
    }

    uint32_t push_pattern_ids(const std::vector<PatternId>& ids) {
        uint32_t start = static_cast<uint32_t>(pattern_ids.size());
        pattern_ids.insert(pattern_ids.end(), ids.begin(), ids.end());
        return start;
    }

    uint32_t push_match_arms(const std::vector<MatchArm>& arms) {
        uint32_t start = static_cast<uint32_t>(match_arms.size());
        match_arms.insert(match_arms.end(), arms.begin(), arms.end());
        return start;
    }

    uint32_t push_use_names(const std::vector<Span>& names) {
        uint32_t start = static_cast<uint32_t>(use_names.size());
        use_names.insert(use_names.end(), names.begin(), names.end());
        return start;
    }
};

std::string dump_ast(const AstArena& ast, const SourceFile& src);

} // namespace rime
