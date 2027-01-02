#include "compiler/ownership/ownership.hpp"

#include <algorithm>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace rime {
namespace {

enum class VarState : uint8_t {
    Live,
    Moved,
    PartialMoved,
};

struct PlacePath {
    std::string root;
    std::vector<std::string> fields; // empty for whole variable

    bool valid() const { return !root.empty(); }

    std::string str() const {
        std::string s = root;
        for (const auto& f : fields) {
            s.push_back('.');
            s += f;
        }
        return s;
    }

    // Two paths overlap iff one is a prefix of the other (including identical paths).
    bool overlaps(const PlacePath& other) const {
        if (root != other.root) return false;
        size_t n = std::min(fields.size(), other.fields.size());
        for (size_t i = 0; i < n; ++i) {
            if (fields[i] != other.fields[i]) return false;
        }
        return true;
    }
};

struct Binding {
    std::string name;
    TypeId type_id = 0;
    bool is_param = false;
    ParamMode param_mode = ParamMode::Default;
    bool is_mut = false;
    bool has_drop = false;
    int decl_region_depth = 0;
    int scope_idx = 0;
    Span decl_span;
    VarState state = VarState::Live;
    Span move_span;
    std::unordered_map<std::string, Span> moved_fields; // field path suffix -> move span
    // Canonical source bindings for this handle's allocation: Vec aliases share roots.
    std::vector<NodeId> vec_roots;
    // Source Vec bindings this slice may view: (canonical root, name).
    std::vector<std::pair<NodeId, std::string>> slice_sources;
};

struct ScopeFrame {
    std::vector<std::string> names; // declaration order
    bool is_loop_boundary = false;
    NodeId region_node = kInvalidId;
};

struct ArgAccess {
    PlacePath path;
    bool is_inout = false;
    Span span;
};

class FnAnalyzer {
public:
    FnAnalyzer(const SourceFile& src,
               const AstArena& ast,
               SemanticInfo& sem,
               Diagnostics& diags,
               uint32_t fn_idx)
        : src_(src), ast_(ast), sem_(sem), diags_(diags), fn_idx_(fn_idx) {}

    void run() {
        auto& sig = sem_.functions[fn_idx_];
        direct_effects_ = EFF_NONE;
        if (sig.is_unsafe) direct_effects_ |= EFF_UNSAFE;
        if (sig.is_async) direct_effects_ |= EFF_ASYNC;

        const auto& n = ast_.nodes[sig.decl_node];
        if (n.b == kInvalidId) {
            sig.effects |= direct_effects_;
            return;
        }

        scopes_.clear();
        bindings_.clear();
        name_stacks_.clear();
        region_depths_.clear();
        region_stack_.clear();
        loop_depth_ = 0;
        loop_starts_.clear();
        unsafe_depth_ = sig.is_unsafe ? 1 : 0;
        build_last_uses();

        push_scope(false, kInvalidId);
        for (size_t i = 0; i < sig.param_names.size(); ++i) {
            Binding b;
            b.name = sig.param_names[i];
            b.type_id = sig.param_types[i];
            b.is_param = true;
            b.param_mode = sig.param_modes[i];
            b.is_mut = (b.param_mode == ParamMode::Inout);
            b.has_drop = (b.param_mode == ParamMode::Move) && (sem_.lookup_drop(b.type_id) != kInvalidId);
            b.decl_region_depth = 0;
            b.scope_idx = static_cast<int>(scopes_.size()) - 1;
            b.decl_span = ast_.params[n.aux_start + i].name;
            define_binding(std::move(b));
        }

        analyze_block_body(n.b, /*emit_drops=*/true, /*drop_key=*/n.b);
        pop_scope();

        sig.effects |= direct_effects_;
    }

private:
    const SourceFile& src_;
    const AstArena& ast_;
    SemanticInfo& sem_;
    Diagnostics& diags_;
    uint32_t fn_idx_;

    std::vector<ScopeFrame> scopes_;
    // Name -> stack of shadowed binding indices inside bindings_
    std::vector<Binding> bindings_;
    std::unordered_map<std::string, std::vector<size_t>> name_stacks_;

    // Active lexical regions
    std::unordered_map<NodeId, int> region_depths_;
    std::vector<NodeId> region_stack_;

    // Active structured concurrency scopes & captured borrows (for static data-race checks)
    struct ConcScopeFrame {
        NodeId scope_node = kInvalidId;
        int entry_region_depth = 0;
        std::vector<ArgAccess> spawned_borrows;
    };
    std::vector<ConcScopeFrame> conc_scopes_;

    int loop_depth_ = 0;
    std::vector<int> loop_scope_floors_;
    std::vector<uint32_t> loop_starts_;
    std::unordered_map<uint32_t, uint32_t> last_use_pos_;
    int unsafe_depth_ = 0;
    uint8_t direct_effects_ = EFF_NONE;

    BodyMeta& meta() { return sem_.functions[fn_idx_].meta; }
    const BodyMeta& meta() const { return sem_.functions[fn_idx_].meta; }

    TypeId node_type(NodeId id) const {
        auto it = meta().node_types.find(id);
        return (it != meta().node_types.end()) ? it->second : 0;
    }

    void push_scope(bool is_loop, NodeId region_node) {
        if (is_loop) loop_scope_floors_.push_back(static_cast<int>(scopes_.size()));
        scopes_.push_back({{}, is_loop, region_node});
    }

    void pop_scope() {
        auto& frame = scopes_.back();
        for (auto it = frame.names.rbegin(); it != frame.names.rend(); ++it) {
            auto sit = name_stacks_.find(*it);
            if (sit != name_stacks_.end() && !sit->second.empty()) {
                sit->second.pop_back();
            }
        }
        if (frame.is_loop_boundary && !loop_scope_floors_.empty()) {
            loop_scope_floors_.pop_back();
        }
        scopes_.pop_back();
    }

    void define_binding(Binding b) {
        if (b.vec_roots.empty() && is_vec_type(b.type_id)) {
            b.vec_roots.push_back(b.decl_span.start);
        }
        size_t idx = bindings_.size();
        std::string nm = b.name;
        scopes_.back().names.push_back(nm);
        bindings_.push_back(std::move(b));
        name_stacks_[nm].push_back(idx);
    }

    Binding* lookup(const std::string& name) {
        auto it = name_stacks_.find(name);
        if (it == name_stacks_.end() || it->second.empty()) return nullptr;
        return &bindings_[it->second.back()];
    }

    const Binding* lookup(const std::string& name) const {
        auto it = name_stacks_.find(name);
        if (it == name_stacks_.end() || it->second.empty()) return nullptr;
        return &bindings_[it->second.back()];
    }

    std::string field_suffix(const PlacePath& p) const {
        std::string s;
        for (size_t i = 0; i < p.fields.size(); ++i) {
            if (i > 0) s.push_back('.');
            s += p.fields[i];
        }
        return s;
    }

    // Extract a variable/field place path from an expression if it denotes a local/param place.
    PlacePath extract_place(NodeId id) const {
        PlacePath p;
        if (id == kInvalidId) return p;
        std::vector<std::string> rev;
        NodeId cur = id;
        while (cur != kInvalidId) {
            const auto& n = ast_.nodes[cur];
            if (n.kind == NodeKind::Ident) {
                std::string name(src_.slice(n.name));
                if (name == "None" || sem_.const_by_name.count(name)) return PlacePath{};
                if (!lookup(name)) return PlacePath{};
                p.root = std::move(name);
                break;
            }
            if (n.kind == NodeKind::FieldAccess) {
                if (meta().variant_refs.count(cur)) return PlacePath{};
                rev.emplace_back(src_.slice(n.name));
                cur = n.a;
                continue;
            }
            return PlacePath{};
        }
        if (p.root.empty()) return PlacePath{};
        p.fields.assign(rev.rbegin(), rev.rend());
        return p;
    }

    // Collect all RegionExpr NodeIds referenced anywhere inside a type.
    void collect_regions(TypeId t, std::vector<NodeId>& out, std::unordered_set<TypeId>& seen) const {
        if (t == 0 || t >= sem_.types.size() || !seen.insert(t).second) return;
        const auto& ti = sem_.types[t];
        switch (ti.kind) {
            case TypeKind::RegionRef:
                out.push_back(ti.decl_id);
                collect_regions(ti.elem_type, out, seen);
                break;
            case TypeKind::Option:
                collect_regions(ti.elem_type, out, seen);
                break;
            case TypeKind::Result:
                collect_regions(ti.elem_type, out, seen);
                collect_regions(ti.err_type, out, seen);
                break;
            case TypeKind::Struct:
                for (const auto& f : sem_.structs[ti.decl_id].fields) {
                    collect_regions(f.type_id, out, seen);
                }
                break;
            case TypeKind::Enum:
                for (const auto& v : sem_.enums[ti.decl_id].variants) {
                    if (v.payload_type != kInvalidId) collect_regions(v.payload_type, out, seen);
                }
                break;
            default:
                break;
        }
    }

    std::vector<NodeId> regions_in_type(TypeId t) const {
        std::vector<NodeId> out;
        std::unordered_set<TypeId> seen;
        collect_regions(t, out, seen);
        return out;
    }

    int region_depth_of(NodeId rnode) const {
        auto it = region_depths_.find(rnode);
        return (it != region_depths_.end()) ? it->second : 0;
    }

    bool is_borrowed_param(const Binding& b) const {
        return b.is_param && (b.param_mode == ParamMode::Default ||
                              b.param_mode == ParamMode::Read ||
                              b.param_mode == ParamMode::Inout);
    }

    bool is_slice_type(TypeId t) const {
        return t != 0 && t < sem_.types.size() && sem_.types[t].kind == TypeKind::Slice;
    }

    bool is_vec_type(TypeId t) const {
        return t != 0 && t < sem_.types.size() && sem_.types[t].kind == TypeKind::Vec;
    }

    bool type_contains_slice(TypeId t, std::unordered_set<TypeId>& seen) const {
        if (t == 0 || t >= sem_.types.size() || !seen.insert(t).second) return false;
        const auto& ti = sem_.types[t];
        if (ti.kind == TypeKind::Slice) return true;
        if (ti.kind == TypeKind::Option || ti.kind == TypeKind::Result) {
            if (type_contains_slice(ti.elem_type, seen)) return true;
            return ti.kind == TypeKind::Result && type_contains_slice(ti.err_type, seen);
        }
        if (ti.kind == TypeKind::Struct && ti.decl_id < sem_.structs.size()) {
            for (const auto& f : sem_.structs[ti.decl_id].fields) {
                if (type_contains_slice(f.type_id, seen)) return true;
            }
        }
        if (ti.kind == TypeKind::Enum && ti.decl_id < sem_.enums.size()) {
            for (const auto& v : sem_.enums[ti.decl_id].variants) {
                if (v.payload_type != kInvalidId && type_contains_slice(v.payload_type, seen)) return true;
            }
        }
        return false;
    }

    bool type_contains_slice(TypeId t) const {
        std::unordered_set<TypeId> seen;
        return type_contains_slice(t, seen);
    }

    void build_last_uses() {
        last_use_pos_.clear();
        for (const auto& [ident_id, decl_key] : meta().ident_bindings) {
            uint32_t end = ast_.nodes[ident_id].span.end;
            auto it = last_use_pos_.find(decl_key);
            if (it == last_use_pos_.end() || end > it->second) last_use_pos_[decl_key] = end;
        }
    }

    const Binding* lookup_by_decl_key(uint32_t key) const {
        for (const auto& [nm, stack] : name_stacks_) {
            (void)nm;
            if (stack.empty()) continue;
            const Binding& b = bindings_[stack.back()];
            if (b.decl_span.start == key) return &b;
        }
        return nullptr;
    }

    bool slice_live_at(const Binding& sb, uint32_t pos) const {
        uint32_t last = sb.decl_span.start;
        auto it = last_use_pos_.find(sb.decl_span.start);
        if (it != last_use_pos_.end()) last = it->second;
        if (last > pos) return true;
        // A slice declared outside a loop and used inside it must stay borrowed
        // across every iteration, even if its last textual use precedes a mutation.
        if (loop_depth_ > 0 && !loop_scope_floors_.empty() && !loop_starts_.empty() &&
            sb.scope_idx < loop_scope_floors_.back() && last > loop_starts_.back()) {
            return true;
        }
        return false;
    }

    void slice_source_from_expr(NodeId id, std::vector<std::pair<NodeId, std::string>>& out) const {
        NodeId cur = id;
        while (cur != kInvalidId &&
               (ast_.nodes[cur].kind == NodeKind::Cast || ast_.nodes[cur].kind == NodeKind::ModeArg)) {
            cur = ast_.nodes[cur].a;
        }
        if (cur == kInvalidId) return;
        const auto& en = ast_.nodes[cur];
        if (en.kind == NodeKind::Call) {
            auto cit = meta().calls.find(cur);
            if (cit != meta().calls.end() &&
                (cit->second.kind == CallKind::VecAsSlice || cit->second.kind == CallKind::VecSlice)) {
                const auto& callee = ast_.nodes[en.a];
                PlacePath rp = extract_place(callee.a);
                if (rp.valid() && rp.fields.empty()) {
                    if (const Binding* vb = lookup(rp.root); vb && is_vec_type(vb->type_id)) {
                        if (vb->vec_roots.empty()) out.push_back({vb->decl_span.start, vb->name});
                        for (NodeId root : vb->vec_roots) out.push_back({root, vb->name});
                    }
                }
            }
            return;
        }
        if (is_slice_type(node_type(cur))) {
            PlacePath p = extract_place(cur);
            if (p.valid() && p.fields.empty()) {
                if (const Binding* sb = lookup(p.root); sb && is_slice_type(sb->type_id)) {
                    for (const auto& src : sb->slice_sources) out.push_back(src);
                }
            }
        }
    }

    void check_vec_slice_conflict(const Binding& vb, uint32_t pos, const std::string& action, Span span) {
        if (!is_vec_type(vb.type_id)) return;
        for (auto& [nm, stack] : name_stacks_) {
            (void)nm;
            if (stack.empty()) continue;
            const Binding& sb = bindings_[stack.back()];
            if (sb.decl_span.start == vb.decl_span.start) continue;
            if (!is_slice_type(sb.type_id)) continue;
            if (sb.state == VarState::Moved) continue;
            bool sourced = false;
            for (const auto& src : sb.slice_sources) {
                bool matches = false;
                if (vb.vec_roots.empty()) {
                    matches = (src.first == vb.decl_span.start);
                } else {
                    for (NodeId root : vb.vec_roots) {
                        if (root == src.first) {
                            matches = true;
                            break;
                        }
                    }
                }
                if (matches) {
                    sourced = true;
                    break;
                }
            }
            if (!sourced || !slice_live_at(sb, pos)) continue;
            diags_.error("E0440",
                         "cannot use Vec '" + vb.name + "' while slice '" + sb.name +
                             "' borrows it: " + action,
                         span,
                         "use the slice before mutating the Vec, or copy the elements you need");
            diags_.note("slice borrowed here", sb.decl_span);
            return;
        }
    }

    void check_slice_sources_scope(const std::string& dest_name, TypeId dest_t, int dest_scope,
                                    const std::vector<std::pair<NodeId, std::string>>& sources, Span span) {
        if (!is_slice_type(dest_t)) return;
        for (const auto& [key, name] : sources) {
            (void)name;
            const Binding* src = lookup_by_decl_key(key);
            if (!src) continue;
            if (src->scope_idx > dest_scope) {
                diags_.error("E0442",
                             "slice '" + dest_name + "' would outlive its source Vec '" + src->name + "'",
                             span,
                             "keep the slice in the same or an inner scope as the Vec it views");
                return;
            }
        }
    }

    void check_call_slice_conflicts(const std::vector<NodeId>& args, Span span) {
        std::vector<std::pair<NodeId, std::string>> vec_args;
        for (NodeId arg : args) {
            if (!is_vec_type(node_type(arg))) continue;
            PlacePath p = extract_place(arg);
            if (!p.valid() || !p.fields.empty()) continue;
            if (const Binding* vb = lookup(p.root)) {
                if (vb->vec_roots.empty()) {
                    vec_args.push_back({vb->decl_span.start, vb->name});
                } else {
                    for (NodeId root : vb->vec_roots) vec_args.push_back({root, vb->name});
                }
                check_vec_slice_conflict(*vb, span.start, "pass", span);
            }
        }
        if (vec_args.empty()) return;
        for (NodeId arg : args) {
            if (!is_slice_type(node_type(arg))) continue;
            PlacePath p = extract_place(arg);
            if (p.valid() && p.fields.empty()) {
                if (const Binding* sb = lookup(p.root); sb && is_slice_type(sb->type_id)) continue;
            }
            std::vector<std::pair<NodeId, std::string>> srcs;
            slice_source_from_expr(arg, srcs);
            for (const auto& [skey, sname] : srcs) {
                (void)sname;
                for (const auto& [vkey, vname] : vec_args) {
                    if (skey == vkey) {
                        diags_.error("E0443",
                                     "cannot pass Vec '" + vname +
                                         "' and a slice of it to the same call",
                                     span,
                                     "copy the slice's elements or pass a distinct Vec");
                        return;
                    }
                }
            }
        }
    }

    // Heap handles are Copy in the front end: assigning one to another only aliases
    // the underlying allocation, it does not transfer ownership. An alias that
    // outlives the source binding's cleanup scope therefore dangles.
    static bool is_heap_handle(TypeId t, const SemanticInfo& sem) {
        if (t == 0 || t >= sem.types.size()) return false;
        switch (sem.types[t].kind) {
            case TypeKind::Vec:
            case TypeKind::String:
            case TypeKind::Map:
            case TypeKind::Slice:
            case TypeKind::File:
                return true;
            default:
                return false;
        }
    }

    // Reject `dest = src` (or `var dest = src`) when src is a bare local whose
    // declaration scope is inner to dest's, so dest outlives src's cleanup.
    void check_alias_outlives(const std::string& dest_name, TypeId dest_t, int dest_scope,
                              const PlacePath& srcp, Span sp) {
        if (!is_heap_handle(dest_t, sem_)) return;
        if (!srcp.valid() || !srcp.fields.empty()) return;
        if (srcp.root == dest_name) return;
        const Binding* sb = lookup(srcp.root);
        if (!sb) return;
        if (sb->scope_idx <= dest_scope) return;
        diags_.error("E0406",
                     "alias '" + dest_name + "' outlives its source '" + sb->name +
                         "', leaving a dangling handle",
                     sp,
                     "keep '" + dest_name + "' in the same or an inner scope as '" + sb->name +
                         "', or move the value instead of aliasing it");
    }

    void check_field_conflict_read(const Binding& b, const PlacePath& p, Span use_span) {
        std::string suf = field_suffix(p);
        if (p.fields.empty()) {
            if (b.state == VarState::Moved) {
                diags_.error("E0401", "use of moved value '" + b.name + "'", use_span,
                             "value was previously moved; re-initialize it or borrow instead");
                if (b.move_span.end > b.move_span.start) {
                    diags_.note("value moved here", b.move_span);
                }
            } else if (b.state == VarState::PartialMoved) {
                std::string moved_field = b.moved_fields.empty() ? "<field>" : b.moved_fields.begin()->first;
                diags_.error("E0404",
                             "cannot use '" + b.name + "' because field '" + b.name + "." + moved_field +
                                 "' has been moved",
                             use_span, "re-initialize the moved field or access only still-live fields");
                if (!b.moved_fields.empty()) {
                    diags_.note("field moved here", b.moved_fields.begin()->second);
                }
            }
            return;
        }
        if (b.state == VarState::Moved) {
            diags_.error("E0401", "use of moved value '" + b.name + "'", use_span);
            if (b.move_span.end > b.move_span.start) {
                diags_.note("value moved here", b.move_span);
            }
            return;
        }
        for (const auto& [mf, msp] : b.moved_fields) {
            if (mf == suf || mf.rfind(suf + ".", 0) == 0 || suf.rfind(mf + ".", 0) == 0) {
                diags_.error("E0401", "use of moved value '" + p.str() + "'", use_span);
                if (msp.end > msp.start) diags_.note("field moved here", msp);
                return;
            }
        }
    }

    // Read/borrow access to a place.
    void access_borrow(const PlacePath& p, Span use_span) {
        if (!p.valid()) return;
        Binding* b = lookup(p.root);
        if (!b) return;
        check_field_conflict_read(*b, p, use_span);
    }

    // Consume (move) a place when transferring ownership of a non-Copy value.
    void access_move(const PlacePath& p, TypeId t, Span move_span) {
        if (!p.valid() || sem_.is_copy(t)) return;
        Binding* b = lookup(p.root);
        if (!b) return;

        if (p.fields.empty() && is_vec_type(t)) {
            check_vec_slice_conflict(*b, move_span.start, "move", move_span);
        }

        // Cannot move out of a borrowed parameter (default / read / inout)
        if (is_borrowed_param(*b)) {
            diags_.error("E0405",
                         "cannot move out of borrowed parameter '" + p.str() + "'",
                         move_span,
                         "mark parameter as 'move' to take ownership or borrow the value instead");
            return;
        }

        // Check if moving an outer non-Copy variable inside a loop
        if (loop_depth_ > 0 && !loop_scope_floors_.empty() && b->scope_idx < loop_scope_floors_.back()) {
            // Only flag if already live (avoids cascade with double move)
            if (b->state == VarState::Live) {
                diags_.error("E0403",
                             "cannot move '" + p.str() + "' inside loop because it may be used in a later iteration",
                             move_span,
                             "borrow the value instead or re-initialize it in each iteration");
                return;
            }
        }

        std::string suf = field_suffix(p);
        if (p.fields.empty()) {
            if (b->state == VarState::Moved) {
                diags_.error("E0402", "cannot move '" + b->name + "' more than once", move_span,
                             "value was already moved earlier");
                if (b->move_span.end > b->move_span.start) {
                    diags_.note("previous move occurred here", b->move_span);
                }
                return;
            }
            if (b->state == VarState::PartialMoved) {
                std::string moved_field = b->moved_fields.empty() ? "<field>" : b->moved_fields.begin()->first;
                diags_.error("E0404",
                             "cannot move '" + b->name + "' because field '" + b->name + "." + moved_field +
                                 "' has already been moved",
                             move_span);
                if (!b->moved_fields.empty()) {
                    diags_.note("field moved here", b->moved_fields.begin()->second);
                }
                return;
            }
            b->state = VarState::Moved;
            b->move_span = move_span;
            b->moved_fields.clear();
        } else {
            if (b->state == VarState::Moved) {
                diags_.error("E0402", "cannot move field '" + p.str() + "' of already moved value '" + b->name + "'",
                             move_span);
                if (b->move_span.end > b->move_span.start) {
                    diags_.note("value moved here", b->move_span);
                }
                return;
            }
            for (const auto& [mf, msp] : b->moved_fields) {
                if (mf == suf) {
                    diags_.error("E0402", "cannot move '" + p.str() + "' more than once", move_span);
                    if (msp.end > msp.start) diags_.note("previous move occurred here", msp);
                    return;
                }
                if (mf.rfind(suf + ".", 0) == 0 || suf.rfind(mf + ".", 0) == 0) {
                    diags_.error("E0404", "partial move conflict on '" + p.str() + "'", move_span);
                    if (msp.end > msp.start) diags_.note("conflicting move occurred here", msp);
                    return;
                }
            }
            b->state = VarState::PartialMoved;
            b->moved_fields[suf] = move_span;
        }
    }

    // Re-initialize a place via plain `=` assignment.
    void access_reinit(const PlacePath& p, NodeId assign_node, bool is_plain_assign) {
        if (!p.valid()) return;
        Binding* b = lookup(p.root);
        if (!b) return;
        if (p.fields.empty()) {
            if (is_plain_assign && b->has_drop && b->state == VarState::Live) {
                meta().drop_before_assign[assign_node] = b->name;
            }
            if (is_plain_assign) {
                b->state = VarState::Live;
                b->moved_fields.clear();
            } else {
                check_field_conflict_read(*b, p, ast_.nodes[assign_node].span);
            }
        } else {
            if (is_plain_assign && b->state == VarState::PartialMoved) {
                std::string suf = field_suffix(p);
                b->moved_fields.erase(suf);
                if (b->moved_fields.empty()) b->state = VarState::Live;
            } else if (!is_plain_assign) {
                check_field_conflict_read(*b, p, ast_.nodes[assign_node].span);
            }
        }
    }

    // Save/restore binding ownership states for conservative branch merging.
    struct SavedState {
        VarState state;
        Span move_span;
        std::unordered_map<std::string, Span> moved_fields;
        std::vector<NodeId> vec_roots;
        std::vector<std::pair<NodeId, std::string>> slice_sources;
    };

    std::vector<SavedState> snapshot() const {
        std::vector<SavedState> s;
        s.reserve(bindings_.size());
        for (const auto& b : bindings_) {
            s.push_back({b.state, b.move_span, b.moved_fields, b.vec_roots, b.slice_sources});
        }
        return s;
    }

    void restore(const std::vector<SavedState>& s) {
        for (size_t i = 0; i < s.size() && i < bindings_.size(); ++i) {
            bindings_[i].state = s[i].state;
            bindings_[i].move_span = s[i].move_span;
            bindings_[i].moved_fields = s[i].moved_fields;
            bindings_[i].vec_roots = s[i].vec_roots;
            bindings_[i].slice_sources = s[i].slice_sources;
        }
    }

    // Conservative join: if a binding is moved on ANY branch, treat it as moved after the join.
    void merge_into(std::vector<SavedState>& acc, const std::vector<SavedState>& other) const {
        size_t n = std::min(acc.size(), other.size());
        for (size_t i = 0; i < n; ++i) {
            if (other[i].state == VarState::Moved) {
                acc[i].state = VarState::Moved;
                acc[i].move_span = other[i].move_span;
                acc[i].moved_fields.clear();
            } else if (other[i].state == VarState::PartialMoved && acc[i].state != VarState::Moved) {
                acc[i].state = VarState::PartialMoved;
                for (const auto& [k, v] : other[i].moved_fields) {
                    if (!acc[i].moved_fields.count(k)) acc[i].moved_fields[k] = v;
                }
            }
            for (NodeId root : other[i].vec_roots) {
                bool seen = false;
                for (NodeId cur : acc[i].vec_roots) {
                    if (cur == root) {
                        seen = true;
                        break;
                    }
                }
                if (!seen) acc[i].vec_roots.push_back(root);
            }
            for (const auto& src : other[i].slice_sources) {
                bool seen = false;
                for (const auto& cur : acc[i].slice_sources) {
                    if (cur.first == src.first) {
                        seen = true;
                        break;
                    }
                }
                if (!seen) acc[i].slice_sources.push_back(src);
            }
        }
    }

    // Collect droppable live bindings from top `depth_from` scope up to current top scope, LIFO.
    std::vector<std::string> collect_drops_from(size_t scope_floor, const std::string& exclude = "") const {
        std::vector<std::string> out;
        for (size_t si = scopes_.size(); si > scope_floor; --si) {
            const auto& frame = scopes_[si - 1];
            for (auto it = frame.names.rbegin(); it != frame.names.rend(); ++it) {
                if (!exclude.empty() && *it == exclude && si == scopes_.size()) continue;
                const Binding* b = lookup(*it);
                if (!b || !b->has_drop) continue;
                if (b->state == VarState::Live) {
                    // Only include if this binding belongs to this exact scope
                    if (b->scope_idx == static_cast<int>(si - 1)) {
                        if (exclude.empty() || *it != exclude || b != lookup(exclude)) {
                            out.push_back(*it);
                        }
                    }
                }
            }
        }
        return out;
    }

    void analyze_block_body(NodeId block_id, bool emit_drops, NodeId drop_key) {
        if (block_id == kInvalidId) return;
        const auto& b = ast_.nodes[block_id];
        bool terminated = false;
        for (uint32_t i = 0; i < b.list_len; ++i) {
            NodeId sid = ast_.node_ids[b.list_start + i];
            analyze_stmt(sid);
            auto k = ast_.nodes[sid].kind;
            if (k == NodeKind::ReturnStmt || k == NodeKind::BreakStmt || k == NodeKind::ContinueStmt) {
                terminated = true;
            }
        }
        if (emit_drops && !terminated) {
            size_t cur_floor = scopes_.size() - 1;
            auto drops = collect_drops_from(cur_floor);
            if (!drops.empty()) {
                meta().drops_after_block[drop_key] = std::move(drops);
            }
        }
    }

    void analyze_stmt(NodeId id) {
        if (id == kInvalidId) return;
        const auto& n = ast_.nodes[id];
        switch (n.kind) {
            case NodeKind::Block:
                push_scope(false, kInvalidId);
                analyze_block_body(id, /*emit_drops=*/true, /*drop_key=*/id);
                pop_scope();
                break;

            case NodeKind::LetStmt:
            case NodeKind::VarStmt: {
                TypeId t = node_type(id);
                analyze_expr(n.a, /*is_move_ctx=*/true);
                // `var a = v` where v is a bare local handle: a aliases v, so v's
                // cleanup at the end of its scope would leave a dangling.
                check_alias_outlives(std::string(src_.slice(n.name)), t,
                                     static_cast<int>(scopes_.size()) - 1,
                                     extract_place(n.a), n.name);
                std::vector<std::pair<NodeId, std::string>> slice_sources;
                if (is_slice_type(t)) {
                    slice_source_from_expr(n.a, slice_sources);
                    check_slice_sources_scope(std::string(src_.slice(n.name)), t,
                                               static_cast<int>(scopes_.size()) - 1,
                                               slice_sources, n.name);
                }
                Binding b;
                b.name = std::string(src_.slice(n.name));
                b.type_id = t;
                b.is_param = false;
                b.is_mut = (n.kind == NodeKind::VarStmt);
                b.has_drop = (sem_.lookup_drop(t) != kInvalidId);
                b.decl_region_depth = static_cast<int>(region_stack_.size());
                b.scope_idx = static_cast<int>(scopes_.size()) - 1;
                b.decl_span = n.name;
                if (is_vec_type(t)) {
                    PlacePath ap = extract_place(n.a);
                    if (ap.valid() && ap.fields.empty()) {
                        if (const Binding* src = lookup(ap.root); src && is_vec_type(src->type_id)) {
                            b.vec_roots = src->vec_roots;
                        }
                    }
                }
                b.slice_sources = std::move(slice_sources);
                define_binding(std::move(b));
                break;
            }

            case NodeKind::ReturnStmt: {
                std::string moved_ret_var;
                if (n.a != kInvalidId) {
                    TypeId rt = node_type(n.a);
                    if (rt != 0 && type_contains_slice(rt)) {
                        diags_.error("E0441",
                                     "cannot return '" + sem_.type_name(rt) +
                                         "' from a function: a slice borrows a Vec that is dropped when the function returns",
                                     ast_.nodes[n.a].span,
                                     "consume the slice before returning, or return an owned Vec<T>");
                    }
                    // Region escape check: returning a handle bound to any lexical region
                    auto rnodes = regions_in_type(rt);
                    if (!rnodes.empty()) {
                        std::string rname = sem_.region_names.count(rnodes[0]) ? sem_.region_names[rnodes[0]] : "r";
                        diags_.error("E0420",
                                     "region handle '" + sem_.type_name(rt) + "' cannot escape owning region '" +
                                         rname + "' via return",
                                     ast_.nodes[n.a].span,
                                     "return an owned value or read the data before exiting the region");
                    }
                    // Task escape check: returning a Task<s, T> handle out of its scope
                    if (rt != 0 && sem_.types[rt].kind == TypeKind::Task) {
                        if (sem_.types[rt].decl_id == kInvalidId) {
                            diags_.error("E0502",
                                         "task handle '" + sem_.type_name(rt) + "' cannot escape via return",
                                         ast_.nodes[n.a].span,
                                         "await or join the task before returning");
                        } else {
                            std::string sname = sem_.scope_names.count(sem_.types[rt].decl_id)
                                                    ? sem_.scope_names[sem_.types[rt].decl_id]
                                                    : "s";
                            diags_.error("E0502",
                                         "task handle '" + sem_.type_name(rt) + "' cannot escape owning scope '" +
                                             sname + "' via return",
                                         ast_.nodes[n.a].span,
                                         "call '.join()' on the task before exiting the scope");
                        }
                    }
                    // If returning a local droppable variable directly, transfer ownership instead of dropping it
                    PlacePath rp = extract_place(n.a);
                    if (rp.valid() && rp.fields.empty()) {
                        if (const Binding* rb = lookup(rp.root); rb && !rb->is_param && rb->has_drop) {
                            moved_ret_var = rp.root;
                        }
                    }
                    analyze_expr(n.a, /*is_move_ctx=*/true);
                }
                auto drops = collect_drops_from(0, moved_ret_var);
                if (!drops.empty()) {
                    meta().drops_before_return[id] = std::move(drops);
                }
                break;
            }

            case NodeKind::IfStmt: {
                analyze_expr(n.a, /*is_move_ctx=*/false);
                auto base = snapshot();

                push_scope(false, kInvalidId);
                analyze_block_body(n.b, true, n.b);
                pop_scope();
                auto then_state = snapshot();

                if (n.c != kInvalidId) {
                    restore(base);
                    if (ast_.nodes[n.c].kind == NodeKind::IfStmt) {
                        analyze_stmt(n.c);
                    } else {
                        push_scope(false, kInvalidId);
                        analyze_block_body(n.c, true, n.c);
                        pop_scope();
                    }
                    auto else_state = snapshot();
                    merge_into(then_state, else_state);
                } else {
                    merge_into(then_state, base);
                }
                restore(then_state);
                break;
            }

            case NodeKind::WhileStmt: {
                analyze_expr(n.a, /*is_move_ctx=*/false);
                auto base = snapshot();
                ++loop_depth_;
                loop_starts_.push_back(ast_.nodes[n.b].span.start);
                push_scope(true, kInvalidId);
                analyze_block_body(n.b, true, n.b);
                pop_scope();
                loop_starts_.pop_back();
                --loop_depth_;
                auto after = snapshot();
                merge_into(after, base);
                restore(after);
                break;
            }

            case NodeKind::LoopStmt: {
                auto base = snapshot();
                ++loop_depth_;
                loop_starts_.push_back(ast_.nodes[n.b].span.start);
                push_scope(true, kInvalidId);
                analyze_block_body(n.b, true, n.b);
                pop_scope();
                loop_starts_.pop_back();
                --loop_depth_;
                auto after = snapshot();
                merge_into(after, base);
                restore(after);
                break;
            }

            case NodeKind::BreakStmt:
            case NodeKind::ContinueStmt: {
                if (!loop_scope_floors_.empty()) {
                    size_t floor = static_cast<size_t>(loop_scope_floors_.back());
                    auto drops = collect_drops_from(floor);
                    if (!drops.empty()) {
                        meta().drops_before_jump[id] = std::move(drops);
                    }
                }
                break;
            }

            case NodeKind::ExprStmt:
                analyze_expr(n.a, /*is_move_ctx=*/false);
                break;

            case NodeKind::RegionExpr:
            case NodeKind::ScopeExpr:
            case NodeKind::UnsafeExpr:
                analyze_expr(id, /*is_move_ctx=*/false);
                break;

            default:
                break;
        }
    }

    void check_region_store_escape(TypeId val_t, int dest_region_depth, NodeId dest_region_node, Span sp) {
        auto rnodes = regions_in_type(val_t);
        for (NodeId rn : rnodes) {
            int rd = region_depth_of(rn);
            if (rd > dest_region_depth || (dest_region_node != kInvalidId && rn != dest_region_node && rd >= dest_region_depth)) {
                std::string rname = sem_.region_names.count(rn) ? sem_.region_names[rn] : "r";
                diags_.error("E0421",
                             "cannot store region handle '" + sem_.type_name(val_t) +
                                 "' from inner region '" + rname + "' into an outer binding",
                             sp,
                             "handles are only valid inside their owning 'region " + rname + "' block");
                return;
            }
        }
    }

    void analyze_expr(NodeId id, bool is_move_ctx) {
        if (id == kInvalidId) return;
        const auto& n = ast_.nodes[id];
        TypeId t = node_type(id);
        switch (n.kind) {
            case NodeKind::IntLit:
            case NodeKind::FloatLit:
            case NodeKind::StringLit:
            case NodeKind::CharLit:
            case NodeKind::BoolLit:
            case NodeKind::UnitLit:
            case NodeKind::ComptimeExpr:
                break;

            case NodeKind::Ident: {
                PlacePath p = extract_place(id);
                if (!p.valid()) break;
                if (is_move_ctx && !sem_.is_copy(t)) {
                    access_move(p, t, n.span);
                } else {
                    access_borrow(p, n.span);
                }
                break;
            }

            case NodeKind::FieldAccess: {
                if (meta().variant_refs.count(id)) break;
                PlacePath p = extract_place(id);
                if (p.valid()) {
                    if (is_move_ctx && !sem_.is_copy(t)) {
                        access_move(p, t, n.span);
                    } else {
                        access_borrow(p, n.span);
                    }
                } else {
                    analyze_expr(n.a, /*is_move_ctx=*/false);
                }
                break;
            }

            case NodeKind::Unary:
                analyze_expr(n.a, false);
                break;

            case NodeKind::Binary: {
                bool is_plain_assign = (n.bin_op == BinOp::Assign);
                bool is_compound = (n.bin_op == BinOp::AddAssign || n.bin_op == BinOp::SubAssign ||
                                    n.bin_op == BinOp::MulAssign || n.bin_op == BinOp::DivAssign ||
                                    n.bin_op == BinOp::ModAssign);
                if (is_plain_assign || is_compound) {
                    direct_effects_ |= EFF_MUT;
                    analyze_expr(n.b, is_plain_assign);
                    PlacePath lp = extract_place(n.a);
                    if (lp.valid()) {
                        if (is_plain_assign) {
                            if (Binding* lb = lookup(lp.root)) {
                                NodeId dest_rn = kInvalidId;
                                TypeId lt = node_type(n.a);
                                if (lt != 0 && sem_.types[lt].kind == TypeKind::RegionRef) {
                                    dest_rn = sem_.types[lt].decl_id;
                                }
                                check_region_store_escape(node_type(n.b), lb->decl_region_depth, dest_rn,
                                                          n.b != kInvalidId ? ast_.nodes[n.b].span : n.span);
                                check_alias_outlives(lb->name, lb->type_id, lb->scope_idx,
                                                     extract_place(n.b), n.span);
                                if (is_vec_type(lb->type_id)) {
                                    check_vec_slice_conflict(*lb, n.span.start, "assign to",
                                                              ast_.nodes[n.a].span);
                                    std::vector<NodeId> new_roots;
                                    PlacePath ap = extract_place(n.b);
                                    if (ap.valid() && ap.fields.empty()) {
                                        if (const Binding* src = lookup(ap.root);
                                            src && is_vec_type(src->type_id)) {
                                            new_roots = src->vec_roots;
                                        }
                                    }
                                    if (new_roots.empty()) new_roots.push_back(lb->decl_span.start);
                                    lb->vec_roots = std::move(new_roots);
                                }
                                if (is_slice_type(lb->type_id)) {
                                    std::vector<std::pair<NodeId, std::string>> sources;
                                    slice_source_from_expr(n.b, sources);
                                    check_slice_sources_scope(lb->name, lb->type_id, lb->scope_idx,
                                                               sources, n.span);
                                    lb->slice_sources = std::move(sources);
                                }
                            }
                        }
                        access_reinit(lp, id, is_plain_assign);
                    } else {
                        analyze_expr(n.a, false);
                    }
                } else {
                    analyze_expr(n.a, false);
                    analyze_expr(n.b, false);
                }
                break;
            }

            case NodeKind::StructLit: {
                for (uint32_t i = 0; i < n.aux_len; ++i) {
                    NodeId val = ast_.field_inits[n.aux_start + i].value;
                    if (type_contains_slice(node_type(val))) {
                        diags_.error("E0444",
                                     "cannot store slice '" + sem_.type_name(node_type(val)) +
                                         "' in a struct field; a slice borrows a Vec and must stay a local view",
                                     ast_.nodes[val].span,
                                     "copy the elements into an owned container or consume the slice first");
                    }
                    analyze_expr(val, /*is_move_ctx=*/true);
                }
                break;
            }

            case NodeKind::ArrayLit: {
                for (uint32_t i = 0; i < n.list_len; ++i) {
                    NodeId val = ast_.node_ids[n.list_start + i];
                    if (type_contains_slice(node_type(val))) {
                        diags_.error("E0444",
                                     "cannot store slice '" + sem_.type_name(node_type(val)) +
                                         "' in an array element; a slice borrows a Vec and must stay a local view",
                                     ast_.nodes[val].span,
                                     "copy the elements into an owned container or consume the slice first");
                    }
                    analyze_expr(val, /*is_move_ctx=*/true);
                }
                break;
            }

            case NodeKind::Cast:
            case NodeKind::TryExpr:
                analyze_expr(n.a, false);
                break;

            case NodeKind::AwaitExpr:
                direct_effects_ |= EFF_ASYNC;
                analyze_expr(n.a, true);
                break;

            case NodeKind::Call:
                analyze_call(id);
                break;

            case NodeKind::MatchExpr: {
                analyze_expr(n.a, /*is_move_ctx=*/false);
                auto base = snapshot();
                std::vector<SavedState> joined;
                bool has_joined = false;
                for (uint32_t i = 0; i < n.list_len; ++i) {
                    restore(base);
                    const auto& arm = ast_.match_arms[n.list_start + i];
                    push_scope(false, kInvalidId);
                    bind_pattern_vars(arm.pattern, node_type(n.a));
                    if (arm.guard != kInvalidId) analyze_expr(arm.guard, false);
                    if (ast_.nodes[arm.body].kind == NodeKind::Block) {
                        analyze_block_body(arm.body, true, arm.body);
                    } else {
                        analyze_expr(arm.body, is_move_ctx);
                    }
                    pop_scope();
                    auto arm_state = snapshot();
                    if (!has_joined) {
                        joined = std::move(arm_state);
                        has_joined = true;
                    } else {
                        merge_into(joined, arm_state);
                    }
                }
                if (has_joined) restore(joined);
                break;
            }

            case NodeKind::RegionExpr: {
                direct_effects_ |= EFF_ALLOC;
                int new_depth = static_cast<int>(region_stack_.size()) + 1;
                region_stack_.push_back(id);
                region_depths_[id] = new_depth;
                push_scope(false, id);
                if (n.b != kInvalidId) {
                    const auto& blk = ast_.nodes[n.b];
                    for (uint32_t i = 0; i < blk.list_len; ++i) {
                        NodeId sid = ast_.node_ids[blk.list_start + i];
                        if (i + 1 == blk.list_len && ast_.nodes[sid].kind == NodeKind::ExprStmt) {
                            NodeId tail_expr = ast_.nodes[sid].a;
                            TypeId tail_t = node_type(tail_expr);
                            auto rnodes = regions_in_type(tail_t);
                            for (NodeId rn : rnodes) {
                                if (region_depth_of(rn) >= new_depth) {
                                    std::string rname = sem_.region_names.count(rn) ? sem_.region_names[rn] : "r";
                                    diags_.error("E0420",
                                                 "region handle '" + sem_.type_name(tail_t) +
                                                     "' cannot escape owning region '" + rname + "'",
                                                 ast_.nodes[tail_expr].span,
                                                 "read or copy the value out before the region ends");
                                    break;
                                }
                            }
                            analyze_expr(tail_expr, true);
                        } else {
                            analyze_stmt(sid);
                        }
                    }
                    size_t floor = scopes_.size() - 1;
                    auto drops = collect_drops_from(floor);
                    if (!drops.empty()) meta().drops_after_block[id] = std::move(drops);
                }
                pop_scope();
                region_stack_.pop_back();
                break;
            }

            case NodeKind::ScopeExpr: {
                direct_effects_ |= EFF_ASYNC;
                conc_scopes_.push_back({id, static_cast<int>(region_stack_.size()), {}});
                push_scope(false, kInvalidId);
                if (n.b != kInvalidId) {
                    const auto& blk = ast_.nodes[n.b];
                    for (uint32_t i = 0; i < blk.list_len; ++i) {
                        NodeId sid = ast_.node_ids[blk.list_start + i];
                        if (i + 1 == blk.list_len && ast_.nodes[sid].kind == NodeKind::ExprStmt) {
                            NodeId tail_expr = ast_.nodes[sid].a;
                            TypeId tail_t = node_type(tail_expr);
                            if (is_move_ctx && tail_t != 0 && sem_.types[tail_t].kind == TypeKind::Task &&
                                sem_.types[tail_t].decl_id == id) {
                                std::string sname = sem_.scope_names.count(id) ? sem_.scope_names[id] : "s";
                                diags_.error("E0502",
                                             "task handle '" + sem_.type_name(tail_t) +
                                                 "' cannot escape owning scope '" + sname + "'",
                                             ast_.nodes[tail_expr].span,
                                             "call '.join()' before the scope ends");
                            }
                            analyze_expr(tail_expr, is_move_ctx);
                        } else {
                            analyze_stmt(sid);
                        }
                    }
                    size_t floor = scopes_.size() - 1;
                    auto drops = collect_drops_from(floor);
                    if (!drops.empty()) meta().drops_after_block[id] = std::move(drops);
                }
                pop_scope();
                conc_scopes_.pop_back();
                break;
            }

            case NodeKind::UnsafeExpr: {
                direct_effects_ |= EFF_UNSAFE;
                ++unsafe_depth_;
                push_scope(false, kInvalidId);
                if (n.b != kInvalidId) {
                    const auto& blk = ast_.nodes[n.b];
                    for (uint32_t i = 0; i < blk.list_len; ++i) {
                        NodeId sid = ast_.node_ids[blk.list_start + i];
                        if (i + 1 == blk.list_len && ast_.nodes[sid].kind == NodeKind::ExprStmt) {
                            analyze_expr(ast_.nodes[sid].a, is_move_ctx);
                        } else {
                            analyze_stmt(sid);
                        }
                    }
                    size_t floor = scopes_.size() - 1;
                    auto drops = collect_drops_from(floor);
                    if (!drops.empty()) meta().drops_after_block[id] = std::move(drops);
                }
                pop_scope();
                --unsafe_depth_;
                break;
            }

            case NodeKind::ModeArg:
                analyze_expr(n.a, n.mode == ParamMode::Move);
                break;

            default:
                break;
        }
    }

    void bind_pattern_vars(PatternId pid, TypeId scrut_t) {
        if (pid == kInvalidId) return;
        const auto& p = ast_.patterns[pid];
        if (p.kind == PatternKind::Ident) {
            auto bt = meta().pat_bind_types.find(pid);
            TypeId vt = (bt != meta().pat_bind_types.end()) ? bt->second : scrut_t;
            Binding b;
            b.name = std::string(src_.slice(p.base_name));
            b.type_id = vt;
            b.has_drop = false; // borrowed view inside match pattern
            b.decl_region_depth = static_cast<int>(region_stack_.size());
            b.scope_idx = static_cast<int>(scopes_.size()) - 1;
            b.decl_span = p.span;
            define_binding(std::move(b));
        } else if (p.kind == PatternKind::Variant && p.inner != kInvalidId) {
            bind_pattern_vars(p.inner, scrut_t);
        } else if (p.kind == PatternKind::Or) {
            if (p.list_len > 0) {
                bind_pattern_vars(ast_.pattern_ids[p.list_start], scrut_t);
            }
        }
    }

    void check_aliasing(const std::vector<ArgAccess>& accesses) {
        for (size_t i = 0; i < accesses.size(); ++i) {
            if (!accesses[i].path.valid()) continue;
            for (size_t j = i + 1; j < accesses.size(); ++j) {
                if (!accesses[j].path.valid()) continue;
                if (!accesses[i].path.overlaps(accesses[j].path)) continue;
                if (accesses[i].is_inout && accesses[j].is_inout) {
                    diags_.error("E0410",
                                 "aliasing violation: overlapping exclusive 'inout' borrows of '" +
                                     accesses[i].path.str() + "' and '" + accesses[j].path.str() + "'",
                                 accesses[j].span,
                                 "pass disjoint struct fields or copy the value before the call");
                } else if (accesses[i].is_inout || accesses[j].is_inout) {
                    diags_.error("E0411",
                                 "aliasing violation: cannot borrow '" + accesses[j].path.str() +
                                     "' while '" + accesses[i].path.str() + "' is mutably borrowed as 'inout'",
                                 accesses[j].span,
                                 "read disjoint fields or clone the value before calling");
                }
            }
        }
    }

    void analyze_call(NodeId id) {
        const auto& n = ast_.nodes[id];
        auto cit = meta().calls.find(id);
        if (cit == meta().calls.end()) {
            for (uint32_t i = 0; i < n.list_len; ++i) analyze_expr(ast_.node_ids[n.list_start + i], false);
            return;
        }
        const auto& rc = cit->second;

        if (rc.kind == CallKind::BuiltinPrint || rc.kind == CallKind::BuiltinPrintln) {
            direct_effects_ |= EFF_IO;
            for (uint32_t i = 0; i < n.list_len; ++i) analyze_expr(ast_.node_ids[n.list_start + i], false);
            return;
        }

        if (rc.kind == CallKind::ArrayLen) {
            const auto& fa = ast_.nodes[n.a];
            analyze_expr(fa.a, false);
            return;
        }

        if (rc.kind == CallKind::ArrayAsSlice || rc.kind == CallKind::ArraySlice) {
            const auto& fa = ast_.nodes[n.a];
            analyze_expr(fa.a, false);
            for (uint32_t i = 0; i < n.list_len; ++i) analyze_expr(ast_.node_ids[n.list_start + i], false);
            return;
        }

        if (rc.kind == CallKind::ArrayIndex) {
            analyze_expr(n.a, false);
            analyze_expr(n.b, false);
            return;
        }

        if (rc.kind == CallKind::ArgsLen || rc.kind == CallKind::ArgsGet) {
            const auto& fa = ast_.nodes[n.a];
            analyze_expr(fa.a, false);
            for (uint32_t i = 0; i < n.list_len; ++i) analyze_expr(ast_.node_ids[n.list_start + i], false);
            return;
        }

        if (rc.kind == CallKind::BuiltinReadLine || rc.kind == CallKind::BuiltinReadAll) {
            direct_effects_ |= EFF_IO;
            return;
        }

        if (rc.kind == CallKind::FileOpen) {
            direct_effects_ |= static_cast<uint8_t>(EFF_IO | EFF_ALLOC);
            for (uint32_t i = 0; i < n.list_len; ++i) analyze_expr(ast_.node_ids[n.list_start + i], false);
            return;
        }

        if (rc.kind == CallKind::FileReadLine || rc.kind == CallKind::FileReadAll ||
            rc.kind == CallKind::FileIsOpen ||
            rc.kind == CallKind::FileWrite || rc.kind == CallKind::FileSeek ||
            rc.kind == CallKind::FileTell || rc.kind == CallKind::FileFlush ||
            rc.kind == CallKind::FileClose) {
            direct_effects_ |= EFF_IO;
            const auto& fa = ast_.nodes[n.a];
            analyze_expr(fa.a, false);
            for (uint32_t i = 0; i < n.list_len; ++i) analyze_expr(ast_.node_ids[n.list_start + i], false);
            return;
        }

        if (rc.kind == CallKind::TcpConnect) {
            direct_effects_ |= static_cast<uint8_t>(EFF_IO | EFF_ALLOC);
            for (uint32_t i = 0; i < n.list_len; ++i) analyze_expr(ast_.node_ids[n.list_start + i], false);
            return;
        }

        if (rc.kind == CallKind::TcpIsOpen || rc.kind == CallKind::TcpSend ||
            rc.kind == CallKind::TcpRecv || rc.kind == CallKind::TcpClose) {
            direct_effects_ |= EFF_IO;
            const auto& fa = ast_.nodes[n.a];
            analyze_expr(fa.a, false);
            for (uint32_t i = 0; i < n.list_len; ++i) analyze_expr(ast_.node_ids[n.list_start + i], false);
            return;
        }

        if (rc.kind == CallKind::TcpListen || rc.kind == CallKind::TcpAccept) {
            direct_effects_ |= static_cast<uint8_t>(EFF_IO | EFF_ALLOC);
            const auto& fa = ast_.nodes[n.a];
            analyze_expr(fa.a, false);
            for (uint32_t i = 0; i < n.list_len; ++i) analyze_expr(ast_.node_ids[n.list_start + i], false);
            return;
        }

        if (rc.kind == CallKind::TcpListenerIsOpen || rc.kind == CallKind::TcpListenerPort ||
            rc.kind == CallKind::TcpListenerClose) {
            direct_effects_ |= EFF_IO;
            const auto& fa = ast_.nodes[n.a];
            analyze_expr(fa.a, false);
            return;
        }

        if (rc.kind == CallKind::UdpBind || rc.kind == CallKind::UdpConnect) {
            direct_effects_ |= static_cast<uint8_t>(EFF_IO | EFF_ALLOC);
            for (uint32_t i = 0; i < n.list_len; ++i) analyze_expr(ast_.node_ids[n.list_start + i], false);
            return;
        }

        if (rc.kind == CallKind::UdpIsOpen || rc.kind == CallKind::UdpPort ||
            rc.kind == CallKind::UdpSend || rc.kind == CallKind::UdpSendTo ||
            rc.kind == CallKind::UdpRecv || rc.kind == CallKind::UdpClose) {
            direct_effects_ |= EFF_IO;
            const auto& fa = ast_.nodes[n.a];
            analyze_expr(fa.a, false);
            for (uint32_t i = 0; i < n.list_len; ++i) analyze_expr(ast_.node_ids[n.list_start + i], false);
            return;
        }

        if (rc.kind == CallKind::TlsConnect || rc.kind == CallKind::TlsConnectInsecure) {
            direct_effects_ |= static_cast<uint8_t>(EFF_IO | EFF_ALLOC);
            for (uint32_t i = 0; i < n.list_len; ++i) analyze_expr(ast_.node_ids[n.list_start + i], false);
            return;
        }

        if (rc.kind == CallKind::TlsListen) {
            direct_effects_ |= static_cast<uint8_t>(EFF_IO | EFF_ALLOC);
            for (uint32_t i = 0; i < n.list_len; ++i) analyze_expr(ast_.node_ids[n.list_start + i], false);
            return;
        }

        if (rc.kind == CallKind::TlsListenerAccept) {
            direct_effects_ |= static_cast<uint8_t>(EFF_IO | EFF_ALLOC);
            const auto& fa = ast_.nodes[n.a];
            analyze_expr(fa.a, false);
            return;
        }

        if (rc.kind == CallKind::TlsListenerIsOpen || rc.kind == CallKind::TlsListenerPort ||
            rc.kind == CallKind::TlsListenerClose) {
            direct_effects_ |= EFF_IO;
            const auto& fa = ast_.nodes[n.a];
            analyze_expr(fa.a, false);
            return;
        }

        if (rc.kind == CallKind::TlsIsOpen || rc.kind == CallKind::TlsSend ||
            rc.kind == CallKind::TlsRecv || rc.kind == CallKind::TlsClose) {
            direct_effects_ |= EFF_IO;
            const auto& fa = ast_.nodes[n.a];
            analyze_expr(fa.a, false);
            for (uint32_t i = 0; i < n.list_len; ++i) analyze_expr(ast_.node_ids[n.list_start + i], false);
            return;
        }

        if (rc.kind == CallKind::StringNew || rc.kind == CallKind::StringFrom) {
            direct_effects_ |= EFF_ALLOC;
            for (uint32_t i = 0; i < n.list_len; ++i) analyze_expr(ast_.node_ids[n.list_start + i], false);
            return;
        }

        if (rc.kind == CallKind::VecNew) {
            direct_effects_ |= EFF_ALLOC;
            for (uint32_t i = 0; i < n.list_len; ++i) analyze_expr(ast_.node_ids[n.list_start + i], false);
            return;
        }

        if (rc.kind == CallKind::StringPush || rc.kind == CallKind::StringPushChar ||
            rc.kind == CallKind::StringClear) {
            direct_effects_ |= EFF_ALLOC;
            const auto& fa = ast_.nodes[n.a];
            analyze_expr(fa.a, false);
            for (uint32_t i = 0; i < n.list_len; ++i) analyze_expr(ast_.node_ids[n.list_start + i], false);
            return;
        }

        if (rc.kind == CallKind::StringLen || rc.kind == CallKind::StringIsEmpty ||
            rc.kind == CallKind::StringAsStr) {
            const auto& fa = ast_.nodes[n.a];
            analyze_expr(fa.a, false);
            return;
        }

        if (rc.kind == CallKind::VecLen || rc.kind == CallKind::VecCapacity ||
            rc.kind == CallKind::VecIsEmpty) {
            const auto& fa = ast_.nodes[n.a];
            analyze_expr(fa.a, false);
            return;
        }

        if (rc.kind == CallKind::VecGet || rc.kind == CallKind::VecPop) {
            const auto& fa = ast_.nodes[n.a];
            if (rc.kind == CallKind::VecPop) {
                PlacePath rp = extract_place(fa.a);
                if (rp.valid() && rp.fields.empty()) {
                    if (const Binding* vb = lookup(rp.root)) {
                        check_vec_slice_conflict(*vb, ast_.nodes[id].span.start, "mutate",
                                                  ast_.nodes[id].span);
                    }
                }
            }
            analyze_expr(fa.a, false);
            for (uint32_t i = 0; i < n.list_len; ++i) analyze_expr(ast_.node_ids[n.list_start + i], false);
            return;
        }

        if (rc.kind == CallKind::VecIndex) {
            const auto& fa = ast_.nodes[n.a];
            analyze_expr(fa.a, false);
            analyze_expr(n.b, false);
            return;
        }

        if (rc.kind == CallKind::ArgsIndex) {
            const auto& fa = ast_.nodes[n.a];
            analyze_expr(fa.a, false);
            analyze_expr(n.b, false);
            return;
        }

        if (rc.kind == CallKind::VecPush || rc.kind == CallKind::VecClear ||
            rc.kind == CallKind::VecSet) {
            direct_effects_ |= EFF_ALLOC;
            const auto& fa = ast_.nodes[n.a];
            PlacePath rp = extract_place(fa.a);
            if (rp.valid() && rp.fields.empty()) {
                if (const Binding* vb = lookup(rp.root)) {
                    check_vec_slice_conflict(*vb, ast_.nodes[id].span.start, "mutate",
                                              ast_.nodes[id].span);
                }
            }
            analyze_expr(fa.a, false);
            for (uint32_t i = 0; i < n.list_len; ++i) {
                NodeId arg = ast_.node_ids[n.list_start + i];
                if ((rc.kind == CallKind::VecPush) ||
                    (rc.kind == CallKind::VecSet && i == 1 && n.list_len > 1)) {
                    TypeId at = node_type(arg);
                    if (type_contains_slice(at)) {
                        diags_.error("E0444",
                                     "cannot store slice '" + sem_.type_name(at) +
                                         "' in a Vec; a slice borrows a Vec and must stay a local view",
                                     ast_.nodes[arg].span,
                                     "copy the elements into an owned container or consume the slice first");
                    }
                }
                bool consume = (rc.kind == CallKind::VecPush && i == 0) ||
                               (rc.kind == CallKind::VecSet && i == 1);
                analyze_expr(arg, consume);
            }
            return;
        }

        if (rc.kind == CallKind::VecAsSlice || rc.kind == CallKind::VecSlice) {
            direct_effects_ |= EFF_ALLOC;
            const auto& fa = ast_.nodes[n.a];
            PlacePath rp = extract_place(fa.a);
            const Binding* src_b = (rp.valid() && rp.fields.empty()) ? lookup(rp.root) : nullptr;
            if (!src_b || !is_vec_type(src_b->type_id)) {
                diags_.error("E0445",
                             "cannot create a slice of a temporary or non-local Vec; bind the Vec to a variable first",
                             ast_.nodes[fa.a].span,
                             "let v = vec<T>(cap); let s = v.as_slice()");
            }
            analyze_expr(fa.a, false);
            for (uint32_t i = 0; i < n.list_len; ++i) analyze_expr(ast_.node_ids[n.list_start + i], false);
            return;
        }

        if (rc.kind == CallKind::SliceLen || rc.kind == CallKind::SliceIsEmpty ||
            rc.kind == CallKind::SliceGet) {
            const auto& fa = ast_.nodes[n.a];
            analyze_expr(fa.a, false);
            for (uint32_t i = 0; i < n.list_len; ++i) analyze_expr(ast_.node_ids[n.list_start + i], false);
            return;
        }

        if (rc.kind == CallKind::StrSlice) {
            const auto& fa = ast_.nodes[n.a];
            analyze_expr(fa.a, false);
            for (uint32_t i = 0; i < n.list_len; ++i) analyze_expr(ast_.node_ids[n.list_start + i], false);
            return;
        }

        if (rc.kind == CallKind::StrLen || rc.kind == CallKind::StrIsEmpty) {
            const auto& fa = ast_.nodes[n.a];
            analyze_expr(fa.a, false);
            return;
        }

        if (rc.kind == CallKind::StrFind || rc.kind == CallKind::StrRFind ||
            rc.kind == CallKind::StrContains) {
            const auto& fa = ast_.nodes[n.a];
            analyze_expr(fa.a, false);
            for (uint32_t i = 0; i < n.list_len; ++i) analyze_expr(ast_.node_ids[n.list_start + i], false);
            return;
        }

        if (rc.kind == CallKind::StrStartsWith || rc.kind == CallKind::StrEndsWith) {
            const auto& fa = ast_.nodes[n.a];
            analyze_expr(fa.a, false);
            for (uint32_t i = 0; i < n.list_len; ++i) analyze_expr(ast_.node_ids[n.list_start + i], false);
            return;
        }

        if (rc.kind == CallKind::StrTrim || rc.kind == CallKind::StrParseI64) {
            const auto& fa = ast_.nodes[n.a];
            analyze_expr(fa.a, false);
            return;
        }

        if (rc.kind == CallKind::StrToCStr) {
            direct_effects_ |= EFF_ALLOC;
            for (uint32_t i = 0; i < n.list_len; ++i) analyze_expr(ast_.node_ids[n.list_start + i], false);
            return;
        }

        if (rc.kind == CallKind::CStrToStr) {
            for (uint32_t i = 0; i < n.list_len; ++i) analyze_expr(ast_.node_ids[n.list_start + i], false);
            return;
        }

        if (rc.kind == CallKind::MapNew) {
            direct_effects_ |= EFF_ALLOC;
            for (uint32_t i = 0; i < n.list_len; ++i) analyze_expr(ast_.node_ids[n.list_start + i], false);
            return;
        }

        if (rc.kind == CallKind::MapLen || rc.kind == CallKind::MapIsEmpty) {
            const auto& fa = ast_.nodes[n.a];
            analyze_expr(fa.a, false);
            return;
        }

        if (rc.kind == CallKind::MapGet || rc.kind == CallKind::MapContains ||
            rc.kind == CallKind::MapRemove) {
            const auto& fa = ast_.nodes[n.a];
            analyze_expr(fa.a, false);
            for (uint32_t i = 0; i < n.list_len; ++i) analyze_expr(ast_.node_ids[n.list_start + i], false);
            return;
        }

        if (rc.kind == CallKind::MapInsert || rc.kind == CallKind::MapClear) {
            direct_effects_ |= EFF_ALLOC;
            const auto& fa = ast_.nodes[n.a];
            analyze_expr(fa.a, false);
            for (uint32_t i = 0; i < n.list_len; ++i) {
                NodeId arg = ast_.node_ids[n.list_start + i];
                if (rc.kind == CallKind::MapInsert) {
                    TypeId at = node_type(arg);
                    if (type_contains_slice(at)) {
                        diags_.error("E0444",
                                     "cannot store slice '" + sem_.type_name(at) +
                                         "' in a Map; a slice borrows a Vec and must stay a local view",
                                     ast_.nodes[arg].span,
                                     "copy the elements into an owned container or consume the slice first");
                    }
                }
                analyze_expr(arg, rc.kind == CallKind::MapInsert);
            }
            return;
        }

        if (rc.kind == CallKind::MapKeys) {
            direct_effects_ |= EFF_ALLOC;
            const auto& fa = ast_.nodes[n.a];
            analyze_expr(fa.a, false);
            return;
        }

        if (rc.kind == CallKind::RegionAlloc) {
            direct_effects_ |= EFF_ALLOC;
            for (uint32_t i = 0; i < n.list_len; ++i) analyze_expr(ast_.node_ids[n.list_start + i], true);
            return;
        }

        if (rc.kind == CallKind::RegionRead) {
            const auto& fa = ast_.nodes[n.a];
            analyze_expr(fa.a, false);
            return;
        }

        if (rc.kind == CallKind::RegionWrite) {
            direct_effects_ |= EFF_MUT;
            const auto& fa = ast_.nodes[n.a];
            analyze_expr(fa.a, false);
            TypeId ref_t = node_type(fa.a);
            if (ref_t != 0 && sem_.types[ref_t].kind == TypeKind::RegionRef) {
                NodeId dest_rn = sem_.types[ref_t].decl_id;
                int dest_rd = region_depth_of(dest_rn);
                if (n.list_len > 0) {
                    NodeId vnode = ast_.node_ids[n.list_start];
                    check_region_store_escape(node_type(vnode), dest_rd, dest_rn, ast_.nodes[vnode].span);
                    analyze_expr(vnode, true);
                }
            } else {
                for (uint32_t i = 0; i < n.list_len; ++i) analyze_expr(ast_.node_ids[n.list_start + i], true);
            }
            return;
        }

        if (rc.kind == CallKind::ScopeSpawn) {
            direct_effects_ |= EFF_ASYNC;
            NodeId inner_id = ast_.node_ids[n.list_start];
            const auto& inner_n = ast_.nodes[inner_id];
            auto icit = meta().calls.find(inner_id);
            if (icit != meta().calls.end() && icit->second.kind == CallKind::NormalFn) {
                const auto& callee_sig = sem_.functions[icit->second.target_id];
                if (callee_sig.is_unsafe && unsafe_depth_ == 0) {
                    diags_.error("E0430",
                                 "spawning unsafe function '" + callee_sig.name +
                                     "' requires an 'unsafe' block or 'unsafe fn'",
                                 inner_n.span);
                }
                ConcScopeFrame* cframe = nullptr;
                for (auto it = conc_scopes_.rbegin(); it != conc_scopes_.rend(); ++it) {
                    if (it->scope_node == rc.target_id) { cframe = &(*it); break; }
                }
                std::vector<ArgAccess> task_accesses;
                for (uint32_t i = 0; i < inner_n.list_len; ++i) {
                    NodeId raw = ast_.node_ids[inner_n.list_start + i];
                    const auto& an = ast_.nodes[raw];
                    NodeId arg_expr = (an.kind == NodeKind::ModeArg) ? an.a : raw;
                    TypeId at = node_type(arg_expr);
                    if (type_contains_slice(at)) {
                        diags_.error("E0444",
                                     "cannot send slice '" + sem_.type_name(at) +
                                         "' into spawned task; a slice borrows a Vec and must stay a local view",
                                     ast_.nodes[arg_expr].span,
                                     "copy the elements into an owned container before spawning");
                    }
                    // Non-Send check (E0503): Task handles or inner-region Ref handles cannot be spawned.
                    if (at != 0 && sem_.types[at].kind == TypeKind::Task) {
                        diags_.error("E0503",
                                     "cannot send non-Send task handle '" + sem_.type_name(at) + "' into spawned task",
                                     ast_.nodes[arg_expr].span);
                    }
                    if (cframe) {
                        for (NodeId rn : regions_in_type(at)) {
                            if (region_depth_of(rn) > cframe->entry_region_depth) {
                                std::string rname = sem_.region_names.count(rn) ? sem_.region_names[rn] : "r";
                                diags_.error("E0503",
                                             "cannot send region handle '" + sem_.type_name(at) +
                                                 "' from inner region '" + rname + "' into spawned task",
                                             ast_.nodes[arg_expr].span,
                                             "allocate in a region declared outside the enclosing scope");
                                break;
                            }
                        }
                    }
                    ParamMode pm = (i < callee_sig.param_modes.size()) ? callee_sig.param_modes[i] : ParamMode::Default;
                    bool is_inout = (pm == ParamMode::Inout) || (an.kind == NodeKind::ModeArg && an.mode == ParamMode::Inout);
                    bool is_move = (pm == ParamMode::Move) || (an.kind == NodeKind::ModeArg && an.mode == ParamMode::Move);
                    if (is_inout) direct_effects_ |= EFF_MUT;
                    PlacePath ap = extract_place(arg_expr);
                    if (ap.valid()) task_accesses.push_back({ap, is_inout, ast_.nodes[arg_expr].span});
                    analyze_expr(arg_expr, is_move);
                }
                check_aliasing(task_accesses);
                // Static data-race check against previously spawned tasks in the same scope!
                if (cframe) {
                    for (const auto& cur_a : task_accesses) {
                        for (const auto& prev_a : cframe->spawned_borrows) {
                            if (cur_a.path.overlaps(prev_a.path) && (cur_a.is_inout || prev_a.is_inout)) {
                                diags_.error("E0501",
                                             "data race prevented: spawned tasks have conflicting access to '" +
                                                 cur_a.path.str() + "' and '" + prev_a.path.str() + "'",
                                             cur_a.span,
                                             "pass disjoint struct fields, use Channel<T>, or use AtomicI64");
                                diags_.note("conflicting borrow captured by earlier task here", prev_a.span);
                            }
                        }
                    }
                    for (const auto& cur_a : task_accesses) {
                        cframe->spawned_borrows.push_back(cur_a);
                    }
                }
            } else {
                analyze_expr(inner_id, false);
            }
            return;
        }

        if (rc.kind == CallKind::ScopeCancel || rc.kind == CallKind::ScopeIsCancelled) {
            direct_effects_ |= EFF_ASYNC;
            return;
        }

        if (rc.kind == CallKind::TaskJoin) {
            direct_effects_ |= EFF_ASYNC;
            const auto& fa = ast_.nodes[n.a];
            analyze_expr(fa.a, /*is_move_ctx=*/true);
            return;
        }

        if (rc.kind == CallKind::ChanNew || rc.kind == CallKind::AtomicNew) {
            direct_effects_ |= static_cast<uint8_t>(EFF_ASYNC | EFF_ALLOC);
            for (uint32_t i = 0; i < n.list_len; ++i) analyze_expr(ast_.node_ids[n.list_start + i], false);
            return;
        }

        if (rc.kind == CallKind::ChanSend || rc.kind == CallKind::ChanRecv || rc.kind == CallKind::ChanClose ||
            rc.kind == CallKind::AtomicLoad || rc.kind == CallKind::AtomicStore || rc.kind == CallKind::AtomicAdd) {
            direct_effects_ |= EFF_ASYNC;
            const auto& fa = ast_.nodes[n.a];
            analyze_expr(fa.a, false);
            for (uint32_t i = 0; i < n.list_len; ++i) {
                NodeId arg = ast_.node_ids[n.list_start + i];
                if (rc.kind == CallKind::ChanSend) {
                    TypeId at = node_type(arg);
                    if (type_contains_slice(at)) {
                        diags_.error("E0444",
                                     "cannot send slice '" + sem_.type_name(at) +
                                         "' through a channel; a slice borrows a Vec and must stay a local view",
                                     ast_.nodes[arg].span,
                                     "copy the elements into an owned container before sending");
                    }
                }
                analyze_expr(arg, false);
            }
            return;
        }

        if (rc.kind == CallKind::OptionSome || rc.kind == CallKind::ResultOk ||
            rc.kind == CallKind::ResultErr || rc.kind == CallKind::EnumVariantCtor) {
            for (uint32_t i = 0; i < n.list_len; ++i) {
                NodeId arg = ast_.node_ids[n.list_start + i];
                TypeId at = node_type(arg);
                if (type_contains_slice(at)) {
                    diags_.error("E0444",
                                 "cannot store slice '" + sem_.type_name(at) +
                                     "' in an Option, Result, or enum value; a slice borrows a Vec and must stay a local view",
                                 ast_.nodes[arg].span,
                                 "copy the elements into an owned container or consume the slice first");
                }
                analyze_expr(arg, /*is_move_ctx=*/true);
            }
            return;
        }

        // Normal function or method call
        const auto& callee_sig = sem_.functions[rc.target_id];
        if (callee_sig.is_unsafe && unsafe_depth_ == 0) {
            diags_.error("E0430",
                         "call to unsafe function '" + callee_sig.name +
                             "' requires an 'unsafe' block or 'unsafe fn'",
                         n.span,
                         "wrap the call in 'unsafe { ... }' after verifying its invariants");
        }

        {
            std::vector<NodeId> call_args;
            for (uint32_t i = 0; i < n.list_len; ++i) {
                NodeId raw = ast_.node_ids[n.list_start + i];
                const auto& an = ast_.nodes[raw];
                call_args.push_back(an.kind == NodeKind::ModeArg ? an.a : raw);
            }
            check_call_slice_conflicts(call_args, n.span);
        }

        std::vector<ArgAccess> accesses;
        if (callee_sig.is_method) {
            const auto& fa = ast_.nodes[n.a];
            ParamMode sm = callee_sig.param_modes[0];
            bool recv_inout = (sm == ParamMode::Inout);
            bool recv_move = (sm == ParamMode::Move);
            if (recv_inout) direct_effects_ |= EFF_MUT;
            PlacePath rp = extract_place(fa.a);
            if (rp.valid()) {
                accesses.push_back({rp, recv_inout, ast_.nodes[fa.a].span});
            }
            analyze_expr(fa.a, recv_move);
            for (uint32_t i = 0; i < n.list_len; ++i) {
                NodeId raw = ast_.node_ids[n.list_start + i];
                const auto& an = ast_.nodes[raw];
                NodeId inner = (an.kind == NodeKind::ModeArg) ? an.a : raw;
                ParamMode pm = (i + 1 < callee_sig.param_modes.size()) ? callee_sig.param_modes[i + 1] : ParamMode::Default;
                bool is_inout = (pm == ParamMode::Inout) || (an.kind == NodeKind::ModeArg && an.mode == ParamMode::Inout);
                bool is_move = (pm == ParamMode::Move) || (an.kind == NodeKind::ModeArg && an.mode == ParamMode::Move);
                if (is_inout) direct_effects_ |= EFF_MUT;
                PlacePath ap = extract_place(inner);
                if (ap.valid()) accesses.push_back({ap, is_inout, ast_.nodes[inner].span});
                analyze_expr(inner, is_move);
            }
        } else {
            for (uint32_t i = 0; i < n.list_len; ++i) {
                NodeId raw = ast_.node_ids[n.list_start + i];
                const auto& an = ast_.nodes[raw];
                NodeId inner = (an.kind == NodeKind::ModeArg) ? an.a : raw;
                ParamMode pm = (i < callee_sig.param_modes.size()) ? callee_sig.param_modes[i] : ParamMode::Default;
                bool is_inout = (pm == ParamMode::Inout) || (an.kind == NodeKind::ModeArg && an.mode == ParamMode::Inout);
                bool is_move = (pm == ParamMode::Move) || (an.kind == NodeKind::ModeArg && an.mode == ParamMode::Move);
                if (is_inout) direct_effects_ |= EFF_MUT;
                PlacePath ap = extract_place(inner);
                if (ap.valid()) accesses.push_back({ap, is_inout, ast_.nodes[inner].span});
                analyze_expr(inner, is_move);
            }
        }

        check_aliasing(accesses);
    }
};

std::string effect_list_str(uint8_t mask) {
    std::string out;
    auto add = [&](const char* name) {
        if (!out.empty()) out += ", ";
        out += name;
    };
    if (mask & EFF_MUT) add("mut");
    if (mask & EFF_ALLOC) add("alloc");
    if (mask & EFF_IO) add("io");
    if (mask & EFF_ASYNC) add("async");
    if (mask & EFF_UNSAFE) add("unsafe");
    return out;
}

} // namespace

OwnershipAnalyzer::OwnershipAnalyzer(const SourceFile& src,
                                     const AstArena& ast,
                                     SemanticInfo& sem,
                                     Diagnostics& diags)
    : src_(src), ast_(ast), sem_(sem), diags_(diags) {}

void OwnershipAnalyzer::analyze() {
    // Pass 1: Flow-sensitive ownership, partial moves, aliasing, region escapes, drop plans, direct effects.
    for (uint32_t fi = 0; fi < static_cast<uint32_t>(sem_.functions.size()); ++fi) {
        FnAnalyzer fa(src_, ast_, sem_, diags_, fi);
        fa.run();
    }

    // Pass 2: Propagate effects transitively across call graph (and implicit drops) to a fixpoint.
    bool changed = true;
    while (changed) {
        changed = false;
        for (size_t fi = 0; fi < sem_.functions.size(); ++fi) {
            uint8_t eff = sem_.functions[fi].effects;
            for (const auto& [nid, rc] : sem_.functions[fi].meta.calls) {
                (void)nid;
                if (rc.kind == CallKind::NormalFn && rc.target_id < sem_.functions.size()) {
                    eff |= sem_.functions[rc.target_id].effects;
                }
            }
            // Also propagate effects of any implicit Drop::drop called on local bindings.
            for (const auto& [nid, tid] : sem_.functions[fi].meta.node_types) {
                auto k = ast_.nodes[nid].kind;
                if (k == NodeKind::LetStmt || k == NodeKind::VarStmt) {
                    uint32_t drop_fi = sem_.lookup_drop(tid);
                    if (drop_fi != kInvalidId && drop_fi < sem_.functions.size()) {
                        eff |= sem_.functions[drop_fi].effects;
                    }
                }
            }
            if (eff != sem_.functions[fi].effects) {
                sem_.functions[fi].effects = eff;
                changed = true;
            }
        }
    }

    // Pass 3: Enforce @noalloc, @noio, and @pure effect contracts.
    for (const auto& sig : sem_.functions) {
        if (sig.decl_node == kInvalidId) continue;
        Span sp = ast_.nodes[sig.decl_node].name;
        if ((sig.contracts & CONTRACT_NOALLOC) && (sig.effects & EFF_ALLOC)) {
            diags_.error("E0431",
                         "function '" + sig.name + "' violates '@noalloc' contract (performs allocation)",
                         sp,
                         "remove region allocations or calls to allocating functions");
        }
        if ((sig.contracts & CONTRACT_NOIO) && (sig.effects & EFF_IO)) {
            diags_.error("E0432",
                         "function '" + sig.name + "' violates '@noio' contract (performs I/O)",
                         sp,
                         "remove I/O operations or calls to I/O functions");
        }
        if (sig.contracts & CONTRACT_PURE) {
            uint8_t impure = static_cast<uint8_t>(sig.effects & (EFF_MUT | EFF_ALLOC | EFF_IO | EFF_ASYNC | EFF_UNSAFE));
            if (impure != EFF_NONE) {
                diags_.error("E0433",
                             "function '" + sig.name + "' violates '@pure' contract (effects: " +
                                 effect_list_str(impure) + ")",
                             sp,
                             "pure functions cannot perform mutation, allocation, I/O, concurrency, or unsafe operations");
            }
        }
    }
}

} // namespace rime
