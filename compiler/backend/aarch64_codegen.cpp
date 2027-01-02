#include "compiler/backend/aarch64_emitter.hpp"

#include <algorithm>
#include <string>
#include <vector>

namespace rime {
namespace a64 {

bool FnEmitter::assign_operand_to_argblock(TypeId t, int off, const MirOperand& op) {
    TypeKind k = kind_of(t);
    if (is_aggregate_kind(k)) {
        if (op.kind == MirOperandKind::Copy || op.kind == MirOperandKind::Move) {
            if (!emit_place_addr(op.place, "x9")) return false;
            emit_addr_dist("x11", arg_base_ - off);
            copy_bytes("x9", 0, "x11", 0, value_bytes(t));
            return true;
        }
        if (op.kind == MirOperandKind::Const &&
            op.constant.kind == MirConstKind::OptionNone) {
            emit_addr_dist("x11", arg_base_ - off);
            zero_bytes("x11", 0, value_bytes(t));
            return true;
        }
        if (op.kind == MirOperandKind::Const &&
            op.constant.kind == MirConstKind::EnumUnitTag) {
            emit_addr_dist("x11", arg_base_ - off);
            zero_bytes("x11", 0, value_bytes(t));
            const MirConst& c = op.constant;
            if (c.enum_idx >= sem_.enums.size() ||
                c.variant_idx >= sem_.enums[c.enum_idx].variants.size())
                return fail("aarch64 native backend: invalid enum constant");
            emit_mov_imm("x12", sem_.enums[c.enum_idx].variants[c.variant_idx].tag);
            text_ << "    str w12, [x11]\n";
            return true;
        }
        return fail("aarch64 native backend: unsupported aggregate operand");
    }
    if (!eval_operand(op)) return false;
    if (k != TypeKind::Str && !is_float_kind(k)) canonicalize("x0", k);
    emit_addr_dist("x11", arg_base_ - off);
    if (k == TypeKind::Str) {
        text_ << "    str x0, [x11]\n";
        text_ << "    str x1, [x11, #8]\n";
    } else if (k == TypeKind::F32) {
        text_ << "    str s0, [x11]\n";
    } else if (k == TypeKind::F64) {
        text_ << "    str d0, [x11]\n";
    } else {
        store_scalar_at("x11", 0, k);
    }
    return true;
}

bool FnEmitter::emit_constructor(const MirStmt& st) {
    TypeId lt = 0;
    if (!place_type(st.lhs, lt)) return false;
    if (!emit_place_addr(st.lhs, "x11")) return false;
    zero_bytes("x11", 0, value_bytes(lt));

    const MirRvalue& rv = st.rhs;
    if (rv.kind == MirRvalueKind::StructLit) {
        const TypeInfo& ti = sem_.types[lt];
        if (ti.kind != TypeKind::Struct)
            return fail("aarch64 native backend: struct literal with non-struct target");
        const StructInfo& si = sem_.structs[ti.decl_id];
        for (const MirFieldInit& fi : rv.fields) {
            TypeId ft = kInvalidId;
            for (const auto& f : si.fields) {
                if (f.name == fi.name) {
                    ft = f.type_id;
                    break;
                }
            }
            if (ft == kInvalidId)
                return fail("aarch64 native backend: unknown struct field");
            int foff = static_cast<int>(layouts_.field_offset(lt, fi.name));
            if (!assign_operand_to_place(ft, st.lhs, foff, fi.value)) return false;
        }
        return true;
    }
    if (rv.kind == MirRvalueKind::VariantCtor) {
        if (rv.target_id >= sem_.enums.size())
            return fail("aarch64 native backend: invalid enum constructor");
        const EnumInfo& en = sem_.enums[rv.target_id];
        if (rv.variant_idx >= en.variants.size())
            return fail("aarch64 native backend: invalid enum variant");
        const EnumInfo::Variant& v = en.variants[rv.variant_idx];
        if (!emit_place_addr(st.lhs, "x11")) return false;
        emit_mov_imm("x12", v.tag);
        text_ << "    str w12, [x11]\n";
        if (v.payload_type != kInvalidId && v.payload_type != sem_.unit_type()) {
            int poff = static_cast<int>(
                layouts_.enum_payload_offset(lt, "v_" + v.name));
            if (!assign_operand_to_place(v.payload_type, st.lhs, poff, rv.a))
                return false;
        }
        return true;
    }
    if (rv.kind == MirRvalueKind::OptionSome) {
        if (!emit_place_addr(st.lhs, "x11")) return false;
        text_ << "    mov w12, #1\n";
        text_ << "    strb w12, [x11]\n";
        TypeId et = sem_.types[lt].elem_type;
        if (et != sem_.unit_type()) {
            int voff = static_cast<int>(layouts_.option_value_offset(lt));
            if (!assign_operand_to_place(et, st.lhs, voff, rv.a)) return false;
        }
        return true;
    }
    if (rv.kind == MirRvalueKind::ResultOk || rv.kind == MirRvalueKind::ResultErr) {
        const bool is_ok = rv.kind == MirRvalueKind::ResultOk;
        if (!emit_place_addr(st.lhs, "x11")) return false;
        text_ << "    mov w12, #" << (is_ok ? 1 : 0) << "\n";
        text_ << "    strb w12, [x11]\n";
        TypeId pt = is_ok ? sem_.types[lt].elem_type : sem_.types[lt].err_type;
        if (pt != sem_.unit_type()) {
            int doff = static_cast<int>(layouts_.result_data_offset(lt));
            if (!assign_operand_to_place(pt, st.lhs, doff, rv.a)) return false;
        }
        return true;
    }
    return fail("aarch64 native backend: unsupported aggregate constructor");
}

bool FnEmitter::emit_str_intrinsic_assign(const MirStmt& st, bool& handled) {
    handled = false;
    const MirRvalue& rv = st.rhs;
    auto stage_four_str_args = [&]() -> bool {
        if (!eval_operand(rv.a)) return false;
        store_scratch(0, "x0");
        store_scratch(1, "x1");
        if (!eval_operand(rv.b)) return false;
        store_scratch(2, "x0");
        store_scratch(3, "x1");
        return true;
    };
    auto emit_find_option = [&](const char* helper) -> bool {
        if (!stage_four_str_args()) return false;
        load_scratch(0, "x0");
        load_scratch(1, "x1");
        load_scratch(2, "x2");
        load_scratch(3, "x3");
        text_ << "    bl " << helper << "\n";
        text_ << "    mov x13, x0\n";
        TypeId lt = 0;
        if (!place_type(st.lhs, lt)) return false;
        TypeId et = sem_.types[lt].elem_type;
        if (!emit_place_addr(st.lhs, "x11")) return false;
        zero_bytes("x11", 0, value_bytes(lt));
        const std::string end_lbl = new_label("opt_end");
        text_ << "    cmp x13, #0\n";
        text_ << "    b.lt " << end_lbl << "\n";
        if (!emit_place_addr(st.lhs, "x11")) return false;
        text_ << "    mov w12, #1\n";
        text_ << "    strb w12, [x11]\n";
        emit_add_imm("x11", static_cast<int>(layouts_.option_value_offset(lt)));
        text_ << "    mov x0, x13\n";
        store_scalar_at("x11", 0, kind_of(et));
        text_ << end_lbl << ":\n";
        return true;
    };

    switch (rv.kind) {
        case MirRvalueKind::StrLen: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            text_ << "    mov x0, x1\n";
            return store_place_value(st.lhs);
        }
        case MirRvalueKind::StrIsEmpty: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            text_ << "    cmp x1, #0\n";
            text_ << "    cset x0, eq\n";
            return store_place_value(st.lhs);
        }
        case MirRvalueKind::StrSlice: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            store_scratch(0, "x0");
            store_scratch(1, "x1");
            if (!eval_operand(rv.b)) return false;
            store_scratch(2, "x0");
            if (!eval_operand(rv.c)) return false;
            text_ << "    mov x3, x0\n";
            load_scratch(0, "x0");
            load_scratch(1, "x1");
            load_scratch(2, "x2");
            text_ << "    bl .Lrime_str_slice\n";
            return store_place_value(st.lhs);
        }
        case MirRvalueKind::StrFind: {
            handled = true;
            return emit_find_option(".Lrime_str_find");
        }
        case MirRvalueKind::StrRFind: {
            handled = true;
            return emit_find_option(".Lrime_str_rfind");
        }
        case MirRvalueKind::StrContains:
        case MirRvalueKind::StrStartsWith:
        case MirRvalueKind::StrEndsWith: {
            handled = true;
            if (!stage_four_str_args()) return false;
            load_scratch(0, "x0");
            load_scratch(1, "x1");
            load_scratch(2, "x2");
            load_scratch(3, "x3");
            const char* helper = ".Lrime_str_contains";
            if (rv.kind == MirRvalueKind::StrStartsWith)
                helper = ".Lrime_str_starts_with";
            else if (rv.kind == MirRvalueKind::StrEndsWith)
                helper = ".Lrime_str_ends_with";
            text_ << "    bl " << helper << "\n";
            return store_place_value(st.lhs);
        }
        case MirRvalueKind::StrTrim: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            text_ << "    bl .Lrime_str_trim\n";
            return store_place_value(st.lhs);
        }
        case MirRvalueKind::StrParseI64: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            text_ << "    bl .Lrime_str_parse_i64\n";
            text_ << "    mov x13, x0\n";
            text_ << "    mov x14, x1\n";
            TypeId lt = 0;
            if (!place_type(st.lhs, lt)) return false;
            TypeId et = sem_.types[lt].elem_type;
            if (!emit_place_addr(st.lhs, "x11")) return false;
            zero_bytes("x11", 0, value_bytes(lt));
            const std::string end_lbl = new_label("opt_end");
            text_ << "    cbz x14, " << end_lbl << "\n";
            if (!emit_place_addr(st.lhs, "x11")) return false;
            text_ << "    mov w12, #1\n";
            text_ << "    strb w12, [x11]\n";
            emit_add_imm("x11", static_cast<int>(layouts_.option_value_offset(lt)));
            text_ << "    mov x0, x13\n";
            store_scalar_at("x11", 0, kind_of(et));
            text_ << end_lbl << ":\n";
            return true;
        }
        case MirRvalueKind::StrToCStr: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            text_ << "    bl .Lrime_str_to_cstr\n";
            return store_place_value(st.lhs);
        }
        case MirRvalueKind::CStrToStr: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            text_ << "    bl .Lrime_cstr_to_str\n";
            return store_place_value(st.lhs);
        }
        default:
            return true;
    }
}

bool FnEmitter::emit_container_intrinsic_assign(const MirStmt& st, bool& handled) {
    handled = false;
    const MirRvalue& rv = st.rhs;
    auto store_handle = [&]() -> bool {
        return store_place_value(st.lhs);
    };
    auto build_option_from_retblock = [&](TypeId lt) -> bool {
        TypeId et = sem_.types[lt].elem_type;
        text_ << "    mov x13, x0\n";
        if (!emit_place_addr(st.lhs, "x11")) return false;
        zero_bytes("x11", 0, value_bytes(lt));
        const std::string end_lbl = new_label("cont_opt_end");
        text_ << "    cbz x13, " << end_lbl << "\n";
        if (!emit_place_addr(st.lhs, "x11")) return false;
        text_ << "    mov w12, #1\n";
        text_ << "    strb w12, [x11]\n";
        emit_addr_dist("x9", ret_base_);
        if (!emit_place_addr(st.lhs, "x11")) return false;
        emit_add_imm("x11", static_cast<int>(layouts_.option_value_offset(lt)));
        copy_bytes("x9", 0, "x11", 0, value_bytes(et));
        text_ << end_lbl << ":\n";
        return true;
    };
    auto load_elem_from_ptr = [&](TypeId et) -> bool {
        TypeKind ek = kind_of(et);
        if (is_aggregate_kind(ek)) {
            text_ << "    mov x9, x0\n";
            if (!emit_place_addr(st.lhs, "x11")) return false;
            copy_bytes("x9", 0, "x11", 0, value_bytes(et));
            return true;
        }
        text_ << "    mov x11, x0\n";
        if (ek == TypeKind::Str) {
            text_ << "    ldr x0, [x11]\n";
            text_ << "    ldr x1, [x11, #8]\n";
        } else if (ek == TypeKind::F32) {
            text_ << "    ldr s0, [x11]\n";
        } else if (ek == TypeKind::F64) {
            text_ << "    ldr d0, [x11]\n";
        } else {
            load_scalar_at("x11", 0, ek);
        }
        return store_place_value(st.lhs);
    };

    switch (rv.kind) {
        case MirRvalueKind::ScopeNew: {
            handled = true;
            emit_addr_dist("x9", slot_[st.lhs.local]);
            zero_bytes("x9", 0, 32);
            return true;
        }
        case MirRvalueKind::ScopeIsCancelled: {
            handled = true;
            if (rv.arena_local == kInvalidMirId)
                return fail("aarch64 native backend: invalid scope local");
            emit_addr_dist("x9", slot_[rv.arena_local]);
            text_ << "    ldr x0, [x9, #24]\n";
            canonicalize("x0", TypeKind::Bool);
            return store_place_value(st.lhs);
        }
        case MirRvalueKind::TaskJoin: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            text_ << "    bl " << (sched_ != SchedulerMode::Pthread ? "rime_task_join" : ".Lrime_task_join") << "\n";
            TypeKind tk = kind_of(rv.type_id);
            if (tk == TypeKind::Unit) {
                text_ << "    mov x0, #0\n";
                return store_place_value(st.lhs);
            }
            if (is_aggregate_kind(tk)) {
                text_ << "    mov x9, x0\n";
                if (!emit_place_addr(st.lhs, "x11")) return false;
                copy_bytes("x9", 0, "x11", 0, value_bytes(rv.type_id));
                return true;
            }
            text_ << "    mov x11, x0\n";
            if (tk == TypeKind::Str) {
                text_ << "    ldr x0, [x11]\n";
                text_ << "    ldr x1, [x11, #8]\n";
            } else if (tk == TypeKind::F32) {
                text_ << "    ldr s0, [x11]\n";
            } else if (tk == TypeKind::F64) {
                text_ << "    ldr d0, [x11]\n";
            } else {
                load_scalar_at("x11", 0, tk);
            }
            return store_place_value(st.lhs);
        }
        case MirRvalueKind::ChanNew: {
            handled = true;
            int elem_size = 1;
            if (rv.elem_type != kInvalidId && rv.elem_type < sem_.types.size() &&
                rv.elem_type != sem_.unit_type()) {
                elem_size = kind_of(rv.elem_type) == TypeKind::Str
                    ? 16
                    : static_cast<int>(layouts_.of(rv.elem_type).size);
                if (elem_size < 1) elem_size = 1;
            }
            if (!eval_operand(rv.a)) return false;
            text_ << "    mov x1, x0\n";
            emit_mov_imm("x0", static_cast<uint64_t>(elem_size));
            text_ << "    bl " << (sched_ != SchedulerMode::Pthread ? "rime_chan_new" : ".Lrime_chan_new") << "\n";
            return store_handle();
        }
        case MirRvalueKind::ChanSend: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            store_scratch(0, "x0");
            if (!assign_operand_to_argblock(rv.b.type_id, 0, rv.b)) return false;
            load_scratch(0, "x0");
            emit_addr_dist("x1", arg_base_);
            text_ << "    bl " << (sched_ != SchedulerMode::Pthread ? "rime_chan_send" : ".Lrime_chan_send") << "\n";
            return store_handle();
        }
        case MirRvalueKind::ChanRecv: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            store_scratch(0, "x0");
            TypeId lt = 0;
            if (!place_type(st.lhs, lt)) return false;
            if (!emit_place_addr(st.lhs, "x11")) return false;
            zero_bytes("x11", 0, value_bytes(lt));
            if (!emit_place_addr(st.lhs, "x11")) return false;
            emit_add_imm("x11", static_cast<int>(layouts_.option_value_offset(lt)));
            text_ << "    mov x1, x11\n";
            load_scratch(0, "x0");
            text_ << "    bl " << (sched_ != SchedulerMode::Pthread ? "rime_chan_recv" : ".Lrime_chan_recv") << "\n";
            const std::string end_lbl = new_label("chanrecv_end");
            text_ << "    cbz x0, " << end_lbl << "\n";
            if (!emit_place_addr(st.lhs, "x11")) return false;
            text_ << "    mov w12, #1\n";
            text_ << "    strb w12, [x11]\n";
            text_ << end_lbl << ":\n";
            return true;
        }
        case MirRvalueKind::AtomicNew: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            text_ << "    bl .Lrime_atomic_new\n";
            return store_handle();
        }
        case MirRvalueKind::AtomicLoad: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            text_ << "    ldr x0, [x0]\n";
            return store_handle();
        }
        case MirRvalueKind::AtomicAdd: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            store_scratch(0, "x0");
            if (!eval_operand(rv.b)) return false;
            text_ << "    mov x1, x0\n";
            load_scratch(0, "x0");
            text_ << "    bl .Lrime_atomic_add\n";
            return store_handle();
        }
        case MirRvalueKind::StringNew: {
            handled = true;
            text_ << "    bl .Lrime_string_new\n";
            return store_handle();
        }
        case MirRvalueKind::StringFrom: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            text_ << "    bl .Lrime_string_from\n";
            return store_handle();
        }
        case MirRvalueKind::StringLen: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            text_ << "    bl .Lrime_string_len\n";
            return store_handle();
        }
        case MirRvalueKind::StringIsEmpty: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            text_ << "    bl .Lrime_string_is_empty\n";
            return store_handle();
        }
        case MirRvalueKind::StringAsStr: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            text_ << "    bl .Lrime_string_as_str\n";
            return store_handle();
        }
        case MirRvalueKind::VecNew: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            text_ << "    mov x1, x0\n";
            emit_mov_imm("x0", static_cast<uint64_t>(
                param_slot_size(rv.elem_type, layouts_, sem_)));
            if (sem_.has_elem_destructor(rv.elem_type)) {
                text_ << "    adrp x2, .Lrime_elem_dtor_" << rv.elem_type << "\n";
                text_ << "    add x2, x2, :lo12:.Lrime_elem_dtor_" << rv.elem_type << "\n";
            } else {
                text_ << "    mov x2, #0\n";
            }
            text_ << "    bl .Lrime_vec_new\n";
            return store_handle();
        }
        case MirRvalueKind::VecLen: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            text_ << "    bl .Lrime_vec_len\n";
            return store_handle();
        }
        case MirRvalueKind::VecCapacity: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            text_ << "    bl .Lrime_vec_capacity\n";
            return store_handle();
        }
        case MirRvalueKind::VecIsEmpty: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            text_ << "    bl .Lrime_vec_is_empty\n";
            return store_handle();
        }
        case MirRvalueKind::VecIndex: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            store_scratch(0, "x0");
            if (!eval_operand(rv.b)) return false;
            text_ << "    mov x1, x0\n";
            load_scratch(0, "x0");
            text_ << "    bl .Lrime_vec_index\n";
            return load_elem_from_ptr(rv.type_id);
        }
        case MirRvalueKind::VecSet: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            store_scratch(0, "x0");
            if (!eval_operand(rv.b)) return false;
            store_scratch(1, "x0");
            if (!assign_operand_to_argblock(rv.c.type_id, 0, rv.c)) return false;
            load_scratch(0, "x0");
            load_scratch(1, "x1");
            emit_addr_dist("x2", arg_base_);
            text_ << "    bl .Lrime_vec_set\n";
            return store_handle();
        }
        case MirRvalueKind::VecAsSlice: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            text_ << "    bl .Lrime_slice_from_vec\n";
            return store_handle();
        }
        case MirRvalueKind::VecSlice: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            store_scratch(0, "x0");
            if (!eval_operand(rv.b)) return false;
            store_scratch(1, "x0");
            if (!eval_operand(rv.c)) return false;
            text_ << "    mov x2, x0\n";
            load_scratch(0, "x0");
            load_scratch(1, "x1");
            text_ << "    bl .Lrime_slice_sub\n";
            return store_handle();
        }
        case MirRvalueKind::SliceLen: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            text_ << "    bl .Lrime_slice_len\n";
            return store_handle();
        }
        case MirRvalueKind::SliceIsEmpty: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            text_ << "    bl .Lrime_slice_is_empty\n";
            return store_handle();
        }
        case MirRvalueKind::VecGet: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            store_scratch(0, "x0");
            if (!eval_operand(rv.b)) return false;
            text_ << "    mov x1, x0\n";
            load_scratch(0, "x0");
            emit_addr_dist("x2", ret_base_);
            text_ << "    bl .Lrime_vec_get\n";
            { TypeId lt = 0; if (!place_type(st.lhs, lt)) return false; return build_option_from_retblock(lt); }
        }
        case MirRvalueKind::VecPop: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            emit_addr_dist("x1", ret_base_);
            text_ << "    bl .Lrime_vec_pop\n";
            { TypeId lt = 0; if (!place_type(st.lhs, lt)) return false; return build_option_from_retblock(lt); }
        }
        case MirRvalueKind::SliceGet: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            store_scratch(0, "x0");
            if (!eval_operand(rv.b)) return false;
            text_ << "    mov x1, x0\n";
            load_scratch(0, "x0");
            emit_addr_dist("x2", ret_base_);
            text_ << "    bl .Lrime_slice_get\n";
            { TypeId lt = 0; if (!place_type(st.lhs, lt)) return false; return build_option_from_retblock(lt); }
        }
        case MirRvalueKind::MapNew: {
            handled = true;
            const TypeInfo& ti = sem_.types[rv.type_id];
            if (!eval_operand(rv.a)) return false;
            text_ << "    mov x3, x0\n";
            emit_mov_imm("x0", layouts_.of(ti.key_type).size);
            emit_mov_imm("x1", layouts_.of(ti.elem_type).size);
            emit_mov_imm("x2", kind_of(ti.key_type) == TypeKind::Str ? 1 : 0);
            if (sem_.has_elem_destructor(ti.key_type)) {
                text_ << "    adrp x4, .Lrime_elem_dtor_" << ti.key_type << "\n";
                text_ << "    add x4, x4, :lo12:.Lrime_elem_dtor_" << ti.key_type << "\n";
            } else {
                text_ << "    mov x4, #0\n";
            }
            if (sem_.has_elem_destructor(ti.elem_type)) {
                text_ << "    adrp x5, .Lrime_elem_dtor_" << ti.elem_type << "\n";
                text_ << "    add x5, x5, :lo12:.Lrime_elem_dtor_" << ti.elem_type << "\n";
            } else {
                text_ << "    mov x5, #0\n";
            }
            text_ << "    bl .Lrime_map_new\n";
            return store_handle();
        }
        case MirRvalueKind::MapLen: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            text_ << "    bl .Lrime_map_len\n";
            return store_handle();
        }
        case MirRvalueKind::MapIsEmpty: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            text_ << "    bl .Lrime_map_is_empty\n";
            return store_handle();
        }
        case MirRvalueKind::MapKeys: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            text_ << "    bl .Lrime_map_keys\n";
            return store_handle();
        }
        case MirRvalueKind::MapContains:
        case MirRvalueKind::MapRemove: {
            handled = true;
            const TypeId kt = sem_.types[rv.a.type_id].key_type;
            if (!eval_operand(rv.a)) return false;
            store_scratch(0, "x0");
            if (!assign_operand_to_argblock(kt, 0, rv.b)) return false;
            load_scratch(0, "x0");
            emit_addr_dist("x1", arg_base_);
            text_ << "    bl "
                  << (rv.kind == MirRvalueKind::MapContains
                          ? ".Lrime_map_contains"
                          : ".Lrime_map_remove")
                  << "\n";
            return store_handle();
        }
        case MirRvalueKind::MapGet: {
            handled = true;
            const TypeId kt = sem_.types[rv.a.type_id].key_type;
            if (!eval_operand(rv.a)) return false;
            store_scratch(0, "x0");
            if (!assign_operand_to_argblock(kt, 0, rv.b)) return false;
            load_scratch(0, "x0");
            emit_addr_dist("x1", arg_base_);
            emit_addr_dist("x2", ret_base_);
            text_ << "    bl .Lrime_map_get\n";
            { TypeId lt = 0; if (!place_type(st.lhs, lt)) return false; return build_option_from_retblock(lt); }
        }
        case MirRvalueKind::TlsConnect:
        case MirRvalueKind::TlsConnectInsecure: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            store_scratch(0, "x0");
            store_scratch(1, "x1");
            if (!eval_operand(rv.b)) return false;
            store_scratch(2, "x0");
            load_scratch(0, "x0");
            load_scratch(1, "x1");
            load_scratch(2, "x2");
            emit_mov_imm("x3", rv.kind == MirRvalueKind::TlsConnectInsecure ? 1 : 0);
            text_ << "    bl .Lrime_tls_connect\n";
            return store_handle();
        }
        case MirRvalueKind::TlsIsOpen:
        case MirRvalueKind::TlsListenerIsOpen:
        case MirRvalueKind::TlsListenerPort:
        case MirRvalueKind::TlsListenerAccept: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            const char* helper = ".Lrime_tls_is_open";
            if (rv.kind == MirRvalueKind::TlsListenerIsOpen)
                helper = ".Lrime_tls_listener_is_open";
            else if (rv.kind == MirRvalueKind::TlsListenerPort)
                helper = ".Lrime_tls_listener_port";
            else if (rv.kind == MirRvalueKind::TlsListenerAccept)
                helper = ".Lrime_tls_listener_accept";
            text_ << "    bl " << helper << "\n";
            return store_handle();
        }
        case MirRvalueKind::TlsListen: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            store_scratch(0, "x0");
            store_scratch(1, "x1");
            if (!eval_operand(rv.b)) return false;
            store_scratch(2, "x0");
            if (!eval_operand(rv.c)) return false;
            store_scratch(3, "x0");
            store_scratch(4, "x1");
            if (rv.fields.empty()) return fail("aarch64 native backend: tls_listen missing key path");
            if (!eval_operand(rv.fields[0].value)) return false;
            store_scratch(5, "x0");
            store_scratch(6, "x1");
            for (int i = 0; i <= 6; ++i) load_scratch(i, "x" + std::to_string(i));
            text_ << "    bl .Lrime_tls_listen\n";
            return store_handle();
        }
        case MirRvalueKind::TlsSend: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            store_scratch(0, "x0");
            if (!eval_operand(rv.b)) return false;
            text_ << "    mov x2, x1\n";
            text_ << "    mov x1, x0\n";
            load_scratch(0, "x0");
            text_ << "    bl .Lrime_tls_send\n";
            return store_handle();
        }
        case MirRvalueKind::TlsRecv: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            store_scratch(0, "x0");
            if (!eval_operand(rv.b)) return false;
            store_scratch(1, "x0");
            TypeId lt = 0;
            if (!place_type(st.lhs, lt)) return false;
            if (!emit_place_addr(st.lhs, "x11")) return false;
            zero_bytes("x11", 0, value_bytes(lt));
            if (!emit_place_addr(st.lhs, "x11")) return false;
            emit_add_imm("x11", static_cast<int>(layouts_.option_value_offset(lt)));
            text_ << "    mov x2, x11\n";
            load_scratch(0, "x0");
            load_scratch(1, "x1");
            text_ << "    bl .Lrime_tls_recv\n";
            const std::string end_lbl = new_label("tlsrecv_end");
            text_ << "    cbz x0, " << end_lbl << "\n";
            if (!emit_place_addr(st.lhs, "x11")) return false;
            text_ << "    mov w12, #1\n";
            text_ << "    strb w12, [x11]\n";
            text_ << end_lbl << ":\n";
            return true;
        }
        case MirRvalueKind::TcpConnect:
        case MirRvalueKind::TcpListen: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            store_scratch(0, "x0");
            store_scratch(1, "x1");
            if (!eval_operand(rv.b)) return false;
            text_ << "    mov x2, x0\n";
            load_scratch(0, "x0");
            load_scratch(1, "x1");
            text_ << "    bl "
                  << (rv.kind == MirRvalueKind::TcpConnect
                          ? ".Lrime_tcp_connect"
                          : ".Lrime_tcp_listen")
                  << "\n";
            return store_handle();
        }
        case MirRvalueKind::TcpIsOpen:
        case MirRvalueKind::TcpListenerIsOpen:
        case MirRvalueKind::TcpListenerPort:
        case MirRvalueKind::TcpAccept: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            const char* helper = ".Lrime_tcp_is_open";
            if (rv.kind == MirRvalueKind::TcpListenerIsOpen)
                helper = ".Lrime_tcp_listener_is_open";
            else if (rv.kind == MirRvalueKind::TcpListenerPort)
                helper = ".Lrime_tcp_listener_port";
            else if (rv.kind == MirRvalueKind::TcpAccept)
                helper = ".Lrime_tcp_accept";
            text_ << "    bl " << helper << "\n";
            return store_handle();
        }
        case MirRvalueKind::TcpSend: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            store_scratch(0, "x0");
            if (!eval_operand(rv.b)) return false;
            text_ << "    mov x2, x1\n";
            text_ << "    mov x1, x0\n";
            load_scratch(0, "x0");
            text_ << "    bl .Lrime_tcp_send\n";
            return store_handle();
        }
        case MirRvalueKind::TcpRecv: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            store_scratch(0, "x0");
            if (!eval_operand(rv.b)) return false;
            store_scratch(1, "x0");
            TypeId lt = 0;
            if (!place_type(st.lhs, lt)) return false;
            if (!emit_place_addr(st.lhs, "x11")) return false;
            zero_bytes("x11", 0, value_bytes(lt));
            if (!emit_place_addr(st.lhs, "x11")) return false;
            emit_add_imm("x11", static_cast<int>(layouts_.option_value_offset(lt)));
            text_ << "    mov x2, x11\n";
            load_scratch(0, "x0");
            load_scratch(1, "x1");
            text_ << "    bl .Lrime_tcp_recv\n";
            const std::string end_lbl = new_label("tcprecv_end");
            text_ << "    cbz x0, " << end_lbl << "\n";
            if (!emit_place_addr(st.lhs, "x11")) return false;
            text_ << "    mov w12, #1\n";
            text_ << "    strb w12, [x11]\n";
            text_ << end_lbl << ":\n";
            return true;
        }
        case MirRvalueKind::UdpBind:
        case MirRvalueKind::UdpConnect: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            store_scratch(0, "x0");
            store_scratch(1, "x1");
            if (!eval_operand(rv.b)) return false;
            text_ << "    mov x2, x0\n";
            load_scratch(0, "x0");
            load_scratch(1, "x1");
            text_ << "    bl "
                  << (rv.kind == MirRvalueKind::UdpBind ? ".Lrime_udp_bind"
                                                       : ".Lrime_udp_connect")
                  << "\n";
            return store_handle();
        }
        case MirRvalueKind::UdpIsOpen:
        case MirRvalueKind::UdpPort: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            text_ << "    bl "
                  << (rv.kind == MirRvalueKind::UdpIsOpen ? ".Lrime_udp_is_open"
                                                          : ".Lrime_udp_port")
                  << "\n";
            return store_handle();
        }
        case MirRvalueKind::UdpSend: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            store_scratch(0, "x0");
            if (!eval_operand(rv.b)) return false;
            text_ << "    mov x2, x1\n";
            text_ << "    mov x1, x0\n";
            load_scratch(0, "x0");
            text_ << "    bl .Lrime_udp_send\n";
            return store_handle();
        }
        case MirRvalueKind::UdpSendTo: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            store_scratch(0, "x0");
            if (!eval_operand(rv.b)) return false;
            store_scratch(1, "x0");
            store_scratch(2, "x1");
            if (!eval_operand(rv.c)) return false;
            store_scratch(3, "x0");
            if (!eval_operand(rv.fields.empty() ? rv.a : rv.fields[0].value)) return false;
            store_scratch(4, "x0");
            store_scratch(5, "x1");
            for (int i = 0; i < 6; ++i) load_scratch(i, "x" + std::to_string(i));
            text_ << "    bl .Lrime_udp_send_to\n";
            return store_handle();
        }
        case MirRvalueKind::UdpRecv: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            store_scratch(0, "x0");
            if (!eval_operand(rv.b)) return false;
            store_scratch(1, "x0");
            TypeId lt = 0;
            if (!place_type(st.lhs, lt)) return false;
            if (!emit_place_addr(st.lhs, "x11")) return false;
            zero_bytes("x11", 0, value_bytes(lt));
            if (!emit_place_addr(st.lhs, "x11")) return false;
            emit_add_imm("x11", static_cast<int>(layouts_.option_value_offset(lt)));
            text_ << "    mov x2, x11\n";
            load_scratch(0, "x0");
            load_scratch(1, "x1");
            text_ << "    bl .Lrime_udp_recv\n";
            const std::string end_lbl = new_label("udprecv_end");
            text_ << "    cbz x0, " << end_lbl << "\n";
            if (!emit_place_addr(st.lhs, "x11")) return false;
            text_ << "    mov w12, #1\n";
            text_ << "    strb w12, [x11]\n";
            text_ << end_lbl << ":\n";
            return true;
        }
        case MirRvalueKind::FileOpen: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            store_scratch(0, "x0");
            store_scratch(1, "x1");
            if (!eval_operand(rv.b)) return false;
            store_scratch(2, "x0");
            store_scratch(3, "x1");
            load_scratch(0, "x0");
            load_scratch(1, "x1");
            load_scratch(2, "x2");
            load_scratch(3, "x3");
            text_ << "    bl .Lrime_file_open\n";
            return store_handle();
        }
        case MirRvalueKind::FileIsOpen: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            text_ << "    bl .Lrime_file_is_open\n";
            return store_handle();
        }
        case MirRvalueKind::FileReadLine:
        case MirRvalueKind::StdinReadLine: {
            handled = true;
            if (rv.kind == MirRvalueKind::FileReadLine) {
                if (!eval_operand(rv.a)) return false;
                store_scratch(0, "x0");
            }
            TypeId lt = 0;
            if (!place_type(st.lhs, lt)) return false;
            if (!emit_place_addr(st.lhs, "x11")) return false;
            zero_bytes("x11", 0, value_bytes(lt));
            if (!emit_place_addr(st.lhs, "x11")) return false;
            emit_add_imm("x11", static_cast<int>(layouts_.option_value_offset(lt)));
            if (rv.kind == MirRvalueKind::FileReadLine) {
                text_ << "    mov x1, x11\n";
                load_scratch(0, "x0");
                text_ << "    bl .Lrime_file_read_line\n";
            } else {
                text_ << "    mov x0, x11\n";
                text_ << "    bl .Lrime_stdin_read_line\n";
            }
            const std::string end_lbl = new_label("readline_end");
            text_ << "    cbz x0, " << end_lbl << "\n";
            if (!emit_place_addr(st.lhs, "x11")) return false;
            text_ << "    mov w12, #1\n";
            text_ << "    strb w12, [x11]\n";
            text_ << end_lbl << ":\n";
            return true;
        }
        case MirRvalueKind::FileReadAll: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            text_ << "    bl .Lrime_file_read_all\n";
            return store_handle();
        }
        case MirRvalueKind::StdinReadAll: {
            handled = true;
            text_ << "    bl .Lrime_stdin_read_all\n";
            return store_handle();
        }
        case MirRvalueKind::FileWrite: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            store_scratch(0, "x0");
            if (!eval_operand(rv.b)) return false;
            text_ << "    mov x2, x1\n";
            text_ << "    mov x1, x0\n";
            load_scratch(0, "x0");
            text_ << "    bl .Lrime_file_write\n";
            return store_handle();
        }
        case MirRvalueKind::FileSeek: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            store_scratch(0, "x0");
            if (!eval_operand(rv.b)) return false;
            store_scratch(1, "x0");
            if (!eval_operand(rv.c)) return false;
            text_ << "    mov x2, x0\n";
            load_scratch(1, "x1");
            load_scratch(0, "x0");
            text_ << "    bl .Lrime_file_seek\n";
            return store_handle();
        }
        case MirRvalueKind::FileTell: {
            handled = true;
            if (!eval_operand(rv.a)) return false;
            text_ << "    bl .Lrime_file_tell\n";
            return store_handle();
        }
        default:
            return true;
    }
}

bool FnEmitter::emit_stmt(const MirStmt& st) {
    switch (st.kind) {
        case MirStmtKind::Nop:
            return true;
        case MirStmtKind::Print:
            return emit_print(st);
        case MirStmtKind::Drop: {
            if (st.drop_fn_idx == kInvalidMirId ||
                st.drop_fn_idx >= sem_.functions.size())
                return true;
            MirPlace self;
            self.local = st.local;
            if (!emit_place_addr(self, "x9")) return false;
            emit_addr_dist("x11", arg_base_);
            text_ << "    str x9, [x11]\n";
            emit_addr_dist("x0", arg_base_);
            emit_addr_dist("x1", ret_base_);
            text_ << "    bl " << sem_.functions[st.drop_fn_idx].c_name << "\n";
            return true;
        }
        case MirStmtKind::Assign: {
            bool handled = false;
            if (!emit_str_intrinsic_assign(st, handled)) return false;
            if (handled) return true;
            if (!emit_container_intrinsic_assign(st, handled)) return false;
            if (handled) return true;

            const MirRvalue& rv = st.rhs;
            if (rv.kind == MirRvalueKind::RegionNew) {
                emit_addr_dist("x11", slot_[st.lhs.local]);
                text_ << "    str xzr, [x11]\n";
                return true;
            }
            if (rv.kind == MirRvalueKind::RegionAlloc) {
                if (rv.arena_local == kInvalidMirId)
                    return fail("aarch64 native backend: invalid region local");
                const TypeKind vk = kind_of(rv.a.type_id);
                const int size = std::max(1, static_cast<int>(layouts_.of(rv.a.type_id).size));
                emit_addr_dist("x9", slot_[rv.arena_local]);
                text_ << "    ldr x0, [x9]\n";
                emit_mov_imm("x1", static_cast<uint64_t>(size));
                text_ << "    bl .Lrime_region_alloc\n";
                emit_addr_dist("x11", slot_[rv.arena_local]);
                text_ << "    str x0, [x11]\n";
                store_scratch(0, "x1");
                if (is_aggregate_kind(vk)) {
                    if (rv.a.kind == MirOperandKind::Copy || rv.a.kind == MirOperandKind::Move) {
                        if (!emit_place_addr(rv.a.place, "x9")) return false;
                        load_scratch(0, "x11");
                        copy_bytes("x9", 0, "x11", 0, size);
                    } else if (rv.a.kind == MirOperandKind::Const &&
                               rv.a.constant.kind == MirConstKind::OptionNone) {
                        load_scratch(0, "x11");
                        zero_bytes("x11", 0, size);
                    } else if (rv.a.kind == MirOperandKind::Const &&
                               rv.a.constant.kind == MirConstKind::EnumUnitTag) {
                        load_scratch(0, "x11");
                        zero_bytes("x11", 0, size);
                        const MirConst& c = rv.a.constant;
                        if (c.enum_idx >= sem_.enums.size() ||
                            c.variant_idx >= sem_.enums[c.enum_idx].variants.size())
                            return fail("aarch64 native backend: invalid enum constant");
                        emit_mov_imm("x12", sem_.enums[c.enum_idx].variants[c.variant_idx].tag);
                        text_ << "    str w12, [x11]\n";
                    } else {
                        return fail("aarch64 native backend: unsupported region alloc operand");
                    }
                } else {
                    if (!eval_operand(rv.a)) return false;
                    load_scratch(0, "x11");
                    if (vk == TypeKind::Str) {
                        text_ << "    str x0, [x11]\n";
                        text_ << "    str x1, [x11, #8]\n";
                    } else if (vk == TypeKind::F32) {
                        text_ << "    str s0, [x11]\n";
                    } else if (vk == TypeKind::F64) {
                        text_ << "    str d0, [x11]\n";
                    } else {
                        canonicalize("x0", vk);
                        store_scalar_at("x11", 0, vk);
                    }
                }
                load_scratch(0, "x0");
                if (!emit_place_addr(st.lhs, "x11")) return false;
                text_ << "    str x0, [x11]\n";
                return true;
            }
            if (rv.kind == MirRvalueKind::RegionRead) {
                if (!eval_operand(rv.a)) return false;
                text_ << "    mov x11, x0\n";
                const TypeKind tk = kind_of(rv.type_id);
                if (is_aggregate_kind(tk)) {
                    if (!emit_place_addr(st.lhs, "x10")) return false;
                    copy_bytes("x11", 0, "x10", 0, value_bytes(rv.type_id));
                    return true;
                }
                if (tk == TypeKind::Str) {
                    text_ << "    ldr x0, [x11]\n";
                    text_ << "    ldr x1, [x11, #8]\n";
                } else if (tk == TypeKind::F32) {
                    text_ << "    ldr s0, [x11]\n";
                } else if (tk == TypeKind::F64) {
                    text_ << "    ldr d0, [x11]\n";
                } else {
                    load_scalar_at("x11", 0, tk);
                }
                return store_place_value(st.lhs);
            }

            TypeId lt = 0;
            if (!place_type(st.lhs, lt)) return false;
            TypeKind lk = kind_of(lt);
            switch (rv.kind) {
                case MirRvalueKind::Use: {
                    if (is_aggregate_kind(lk)) {
                        return assign_operand_to_place(lt, st.lhs, 0, rv.a);
                    }
                    if (rv.a.kind == MirOperandKind::Const &&
                        (rv.a.constant.kind == MirConstKind::OptionNone ||
                         rv.a.constant.kind == MirConstKind::EnumUnitTag)) {
                        return assign_operand_to_place(lt, st.lhs, 0, rv.a);
                    }
                    if (!eval_operand(rv.a)) return false;
                    return store_place_value(st.lhs);
                }
                case MirRvalueKind::Binary: {
                    const TypeKind opk = kind_of(rv.a.type_id);
                    if (opk == TypeKind::Str) {
                        if (rv.bin_op != BinOp::Eq && rv.bin_op != BinOp::Ne &&
                            rv.bin_op != BinOp::Lt && rv.bin_op != BinOp::Le &&
                            rv.bin_op != BinOp::Gt && rv.bin_op != BinOp::Ge)
                            return fail("aarch64 native backend: unsupported str comparison");
                        if (!eval_operand(rv.a)) return false;
                        store_scratch(0, "x0");
                        store_scratch(1, "x1");
                        if (!eval_operand(rv.b)) return false;
                        text_ << "    mov x2, x0\n";
                        text_ << "    mov x3, x1\n";
                        load_scratch(0, "x0");
                        load_scratch(1, "x1");
                        text_ << "    bl .Lrime_str_cmp\n";
                        const char* cc = "eq";
                        switch (rv.bin_op) {
                            case BinOp::Eq: cc = "eq"; break;
                            case BinOp::Ne: cc = "ne"; break;
                            case BinOp::Lt: cc = "lt"; break;
                            case BinOp::Le: cc = "le"; break;
                            case BinOp::Gt: cc = "gt"; break;
                            case BinOp::Ge: cc = "ge"; break;
                            default: break;
                        }
                        text_ << "    cmp x0, #0\n";
                        text_ << "    cset x0, " << cc << "\n";
                        return store_place_value(st.lhs);
                    }
                    if (is_float_kind(opk)) {
                        if (!eval_operand(rv.a)) return false;
                        store_scratch_float(0, opk);
                        if (!eval_operand(rv.b)) return false;
                        load_scratch_float(0, opk, opk == TypeKind::F32 ? "s1" : "d1");
                        if (!emit_binary_float(rv.bin_op, opk)) return false;
                        return store_place_value(st.lhs);
                    }
                    if (!is_integer_kind(opk) && opk != TypeKind::Enum)
                        return fail("aarch64 native backend: unsupported binary operand type");
                    if (!eval_operand(rv.a)) return false;
                    store_scratch(0, "x0");
                    if (!eval_operand(rv.b)) return false;
                    load_scratch(0, "x1");
                    if (!emit_binary_int(rv.bin_op, opk)) return false;
                    return store_place_value(st.lhs);
                }
                case MirRvalueKind::Unary: {
                    if (!eval_operand(rv.a)) return false;
                    if (!emit_unary(rv.un_op, kind_of(rv.a.type_id))) return false;
                    return store_place_value(st.lhs);
                }
                case MirRvalueKind::Cast: {
                    if (!eval_operand(rv.a)) return false;
                    if (!emit_cast(kind_of(rv.a.type_id), kind_of(rv.type_id)))
                        return false;
                    return store_place_value(st.lhs);
                }
                case MirRvalueKind::StructLit:
                case MirRvalueKind::VariantCtor:
                case MirRvalueKind::OptionSome:
                case MirRvalueKind::ResultOk:
                case MirRvalueKind::ResultErr:
                    return emit_constructor(st);
                case MirRvalueKind::EnumTag: {
                    if (!emit_place_addr(rv.a.place, "x11")) return false;
                    text_ << "    ldr w0, [x11]\n";
                    return store_place_value(st.lhs);
                }
                case MirRvalueKind::OptionIsSome:
                case MirRvalueKind::ResultIsOk: {
                    if (!emit_place_addr(rv.a.place, "x11")) return false;
                    text_ << "    ldrb w0, [x11]\n";
                    text_ << "    cmp x0, #0\n";
                    text_ << "    cset x0, ne\n";
                    return store_place_value(st.lhs);
                }
                case MirRvalueKind::ArgsLen: {
                    if (!eval_operand(rv.a)) return false;
                    text_ << "    bl .Lrime_args_len\n";
                    return store_place_value(st.lhs);
                }
                case MirRvalueKind::ArgsIndex: {
                    if (!eval_operand(rv.a)) return false;
                    store_scratch(0, "x0");
                    if (!eval_operand(rv.b)) return false;
                    text_ << "    mov x1, x0\n";
                    load_scratch(0, "x0");
                    text_ << "    bl .Lrime_args_index\n";
                    return store_place_value(st.lhs);
                }
                case MirRvalueKind::ArgsGet: {
                    TypeId ot = lt;
                    if (!eval_operand(rv.a)) return false;
                    store_scratch(0, "x0");
                    if (!eval_operand(rv.b)) return false;
                    store_scratch(1, "x0");
                    if (!emit_place_addr(st.lhs, "x11")) return false;
                    zero_bytes("x11", 0, value_bytes(ot));
                    if (!emit_place_addr(st.lhs, "x11")) return false;
                    emit_add_imm("x11", static_cast<int>(layouts_.option_value_offset(ot)));
                    text_ << "    mov x2, x11\n";
                    load_scratch(0, "x0");
                    load_scratch(1, "x1");
                    text_ << "    bl .Lrime_args_get\n";
                    const std::string end_lbl = new_label("argsget_end");
                    text_ << "    cbz x0, " << end_lbl << "\n";
                    if (!emit_place_addr(st.lhs, "x11")) return false;
                    text_ << "    mov w12, #1\n";
                    text_ << "    strb w12, [x11]\n";
                    text_ << end_lbl << ":\n";
                    return true;
                }
                default:
                    return fail("aarch64 native backend: unsupported rvalue");
            }
        }
        case MirStmtKind::CompoundAssign: {
            TypeId lt = 0;
            if (!place_type(st.lhs, lt)) return false;
            TypeKind lk = kind_of(lt);
            BinOp op = st.compound_op;
            switch (op) {
                case BinOp::AddAssign: op = BinOp::Add; break;
                case BinOp::SubAssign: op = BinOp::Sub; break;
                case BinOp::MulAssign: op = BinOp::Mul; break;
                case BinOp::DivAssign: op = BinOp::Div; break;
                case BinOp::ModAssign: op = BinOp::Mod; break;
                default:
                    return fail("aarch64 native backend: unsupported compound operator");
            }
            if (is_float_kind(lk)) {
                load_place_value(st.lhs);
                store_scratch_float(0, lk);
                if (!eval_operand(st.op)) return false;
                load_scratch_float(0, lk, lk == TypeKind::F32 ? "s1" : "d1");
                if (!emit_binary_float(op, lk)) return false;
                return store_place_value(st.lhs);
            }
            if (!is_integer_kind(lk))
                return fail("aarch64 native backend: compound assignment requires an integer/bool/float target");
            load_place_value(st.lhs);
            store_scratch(0, "x0");
            if (!eval_operand(st.op)) return false;
            load_scratch(0, "x1");
            if (!emit_binary_int(op, lk)) return false;
            return store_place_value(st.lhs);
        }
        case MirStmtKind::StringPush: {
            if (!eval_operand(st.rhs.a)) return false;
            store_scratch(0, "x0");
            if (!eval_operand(st.rhs.b)) return false;
            text_ << "    mov x2, x1\n";
            text_ << "    mov x1, x0\n";
            load_scratch(0, "x0");
            text_ << "    bl .Lrime_string_push\n";
            return true;
        }
        case MirStmtKind::StringPushChar: {
            if (!eval_operand(st.rhs.a)) return false;
            store_scratch(0, "x0");
            if (!eval_operand(st.rhs.b)) return false;
            text_ << "    mov x1, x0\n";
            load_scratch(0, "x0");
            text_ << "    bl .Lrime_string_push_char\n";
            return true;
        }
        case MirStmtKind::StringClear: {
            if (!eval_operand(st.op)) return false;
            text_ << "    bl .Lrime_string_clear\n";
            return true;
        }
        case MirStmtKind::StringFree: {
            emit_addr_dist("x9", slot_[st.local]);
            text_ << "    ldr x0, [x9]\n";
            text_ << "    bl .Lrime_string_free\n";
            return true;
        }
        case MirStmtKind::VecPush: {
            if (!eval_operand(st.rhs.a)) return false;
            store_scratch(0, "x0");
            if (!assign_operand_to_argblock(st.rhs.b.type_id, 0, st.rhs.b)) return false;
            load_scratch(0, "x0");
            emit_addr_dist("x1", arg_base_);
            text_ << "    bl .Lrime_vec_push\n";
            return true;
        }
        case MirStmtKind::VecClear: {
            if (!eval_operand(st.op)) return false;
            text_ << "    bl .Lrime_vec_clear\n";
            return true;
        }
        case MirStmtKind::VecFree: {
            emit_addr_dist("x9", slot_[st.local]);
            text_ << "    ldr x0, [x9]\n";
            text_ << "    bl .Lrime_vec_free\n";
            return true;
        }
        case MirStmtKind::SliceFree: {
            emit_addr_dist("x9", slot_[st.local]);
            text_ << "    ldr x0, [x9]\n";
            text_ << "    bl .Lrime_slice_free\n";
            return true;
        }
        case MirStmtKind::MapInsert: {
            const TypeId mt = st.rhs.a.type_id;
            if (mt >= sem_.types.size())
                return fail("aarch64 native backend: invalid map type");
            const TypeId kt = sem_.types[mt].key_type;
            const int val_off = param_slot_size(kt, layouts_, sem_);
            if (!eval_operand(st.rhs.a)) return false;
            store_scratch(0, "x0");
            if (!assign_operand_to_argblock(kt, 0, st.rhs.b)) return false;
            if (!assign_operand_to_argblock(sem_.types[mt].elem_type, val_off, st.rhs.c)) return false;
            load_scratch(0, "x0");
            emit_addr_dist("x1", arg_base_);
            emit_addr_dist("x2", arg_base_ - val_off);
            text_ << "    bl .Lrime_map_insert\n";
            return true;
        }
        case MirStmtKind::MapClear: {
            if (!eval_operand(st.op)) return false;
            text_ << "    bl .Lrime_map_clear\n";
            return true;
        }
        case MirStmtKind::MapFree: {
            emit_addr_dist("x9", slot_[st.local]);
            text_ << "    ldr x0, [x9]\n";
            text_ << "    bl .Lrime_map_free\n";
            return true;
        }
        case MirStmtKind::ScopeSpawn: {
            if (st.spawn_fn_idx >= sem_.functions.size())
                return fail("aarch64 native backend: invalid spawn target");
            const FnSig& csig = sem_.functions[st.spawn_fn_idx];
            std::vector<int> poffs = param_offsets(csig, layouts_, sem_);
            int arg_total = 0;
            for (TypeId pt : csig.param_types)
                arg_total += param_slot_size(pt, layouts_, sem_);
            if (arg_total < 8) arg_total = 8;
            emit_addr_dist("x9", arg_base_);
            zero_bytes("x9", 0, arg_total);
            for (size_t k = 0; k < st.spawn_args.size(); ++k) {
                const MirOperand& arg = st.spawn_args[k];
                const int off = k < poffs.size() ? poffs[k] : 0;
                if (arg.kind == MirOperandKind::AddrOf) {
                    if (!emit_place_addr(arg.place, "x9")) return false;
                    emit_addr_dist("x11", arg_base_ - off);
                    text_ << "    str x9, [x11]\n";
                    continue;
                }
                if (!assign_operand_to_argblock(arg.type_id, off, arg)) return false;
            }
            const TypeKind rtk = kind_of(st.spawn_ret_type);
            int ret_size = 0;
            int ret_kind = 0;
            if (rtk == TypeKind::Unit) {
                ret_size = 0;
            } else if (is_aggregate_kind(rtk)) {
                ret_size = std::max(8, align_up(
                    static_cast<int>(layouts_.of(st.spawn_ret_type).size), 8));
            } else if (rtk == TypeKind::Str) {
                ret_size = 16;
                ret_kind = 2;
            } else if (rtk == TypeKind::F32) {
                ret_size = 8;
                ret_kind = 3;
            } else if (rtk == TypeKind::F64) {
                ret_size = 8;
                ret_kind = 4;
            } else {
                ret_size = 8;
                ret_kind = 1;
            }
            emit_addr_dist("x0", slot_[st.spawn_scope_local]);
            emit_mov_imm("x1", static_cast<uint64_t>(ret_size));
            text_ << "    bl " << (sched_ != SchedulerMode::Pthread ? "rime_scope_register" : ".Lrime_scope_register") << "\n";
            store_scratch(0, "x0");
            emit_mov_imm("x0", 1);
            emit_mov_imm("x1", static_cast<uint64_t>(arg_total));
            text_ << "    bl calloc\n";
            // Store argblock pointer in task->argblock (offset 24).
            load_scratch(0, "x11");
            text_ << "    str x0, [x11, #24]\n";
            emit_addr_dist("x1", arg_base_);
            emit_mov_imm("x2", static_cast<uint64_t>(arg_total));
            text_ << "    bl memcpy\n";
            load_scratch(0, "x11");
            text_ << "    adrp x12, " << csig.c_name << "\n";
            text_ << "    add x12, x12, :lo12:" << csig.c_name << "\n";
            text_ << "    str x12, [x11, #32]\n";
            emit_mov_imm("x12", static_cast<uint64_t>(ret_kind));
            text_ << "    str x12, [x11, #40]\n";
            load_scratch(0, "x0");
            if (sched_ != SchedulerMode::Pthread) {
                text_ << "    mov x1, #" << (st.spawn_lazy ? 1 : 0) << "\n";
                text_ << "    adrp x2, .Lrime_thread_start\n";
                text_ << "    add x2, x2, :lo12:.Lrime_thread_start\n";
                text_ << "    bl rime_sched_aarch64_task\n";
            } else {
                text_ << "    mov x3, x0\n";
                if (!st.spawn_lazy) {
                    text_ << "    mov x1, #0\n";
                    text_ << "    adrp x2, .Lrime_thread_start\n";
                    text_ << "    add x2, x2, :lo12:.Lrime_thread_start\n";
                    text_ << "    bl pthread_create\n";
                    const std::string ok_lbl = new_label("spawn_ok");
                    text_ << "    cbz w0, " << ok_lbl << "\n";
                    text_ << "    bl abort\n";
                    text_ << ok_lbl << ":\n";
                    load_scratch(0, "x11");
                    text_ << "    mov x12, #1\n";
                    text_ << "    str x12, [x11, #48]\n";
                }
            }
            if (st.spawn_dest != kInvalidMirId) {
                load_scratch(0, "x0");
                emit_addr_dist("x11", slot_[st.spawn_dest]);
                text_ << "    str x0, [x11]\n";
            }
            return true;
        }
        case MirStmtKind::ScopeCancel: {
            emit_addr_dist("x9", slot_[st.local]);
            text_ << "    mov x10, #1\n";
            text_ << "    str x10, [x9, #24]\n";
            return true;
        }
        case MirStmtKind::ScopeFree: {
            emit_addr_dist("x0", slot_[st.local]);
            text_ << "    bl " << (sched_ != SchedulerMode::Pthread ? "rime_scope_free" : ".Lrime_scope_free") << "\n";
            return true;
        }
        case MirStmtKind::ChanClose: {
            if (!eval_operand(st.op)) return false;
            text_ << "    bl " << (sched_ != SchedulerMode::Pthread ? "rime_chan_close" : ".Lrime_chan_close") << "\n";
            return true;
        }
        case MirStmtKind::ChanFree: {
            emit_addr_dist("x9", slot_[st.local]);
            text_ << "    ldr x0, [x9]\n";
            text_ << "    bl " << (sched_ != SchedulerMode::Pthread ? "rime_chan_free" : ".Lrime_chan_free") << "\n";
            return true;
        }
        case MirStmtKind::AtomicStore: {
            if (!eval_operand(st.rhs.a)) return false;
            store_scratch(0, "x0");
            if (!eval_operand(st.rhs.b)) return false;
            text_ << "    mov x1, x0\n";
            load_scratch(0, "x0");
            text_ << "    bl .Lrime_atomic_store\n";
            return true;
        }
        case MirStmtKind::AtomicFree: {
            emit_addr_dist("x9", slot_[st.local]);
            text_ << "    ldr x0, [x9]\n";
            text_ << "    bl free\n";
            return true;
        }
        case MirStmtKind::FileFlush: {
            if (!eval_operand(st.op)) return false;
            text_ << "    bl .Lrime_file_flush\n";
            return true;
        }
        case MirStmtKind::FileClose: {
            if (!eval_operand(st.op)) return false;
            text_ << "    bl .Lrime_file_close\n";
            return true;
        }
        case MirStmtKind::FileFree: {
            emit_addr_dist("x9", slot_[st.local]);
            text_ << "    ldr x0, [x9]\n";
            text_ << "    bl .Lrime_file_free\n";
            return true;
        }
        case MirStmtKind::TlsClose: {
            if (!eval_operand(st.op)) return false;
            text_ << "    bl .Lrime_tls_close\n";
            return true;
        }
        case MirStmtKind::TlsFree: {
            emit_addr_dist("x9", slot_[st.local]);
            text_ << "    ldr x0, [x9]\n";
            text_ << "    bl .Lrime_tls_free\n";
            return true;
        }
        case MirStmtKind::TlsListenerClose: {
            if (!eval_operand(st.op)) return false;
            text_ << "    bl .Lrime_tls_listener_close\n";
            return true;
        }
        case MirStmtKind::TlsListenerFree: {
            emit_addr_dist("x9", slot_[st.local]);
            text_ << "    ldr x0, [x9]\n";
            text_ << "    bl .Lrime_tls_listener_free\n";
            return true;
        }
        case MirStmtKind::TcpClose: {
            if (!eval_operand(st.op)) return false;
            text_ << "    bl .Lrime_tcp_close\n";
            return true;
        }
        case MirStmtKind::TcpFree: {
            emit_addr_dist("x9", slot_[st.local]);
            text_ << "    ldr x0, [x9]\n";
            text_ << "    bl .Lrime_tcp_free\n";
            return true;
        }
        case MirStmtKind::TcpListenerClose: {
            if (!eval_operand(st.op)) return false;
            text_ << "    bl .Lrime_tcp_listener_close\n";
            return true;
        }
        case MirStmtKind::TcpListenerFree: {
            emit_addr_dist("x9", slot_[st.local]);
            text_ << "    ldr x0, [x9]\n";
            text_ << "    bl .Lrime_tcp_listener_free\n";
            return true;
        }
        case MirStmtKind::UdpClose: {
            if (!eval_operand(st.op)) return false;
            text_ << "    bl .Lrime_udp_close\n";
            return true;
        }
        case MirStmtKind::UdpFree: {
            emit_addr_dist("x9", slot_[st.local]);
            text_ << "    ldr x0, [x9]\n";
            text_ << "    bl .Lrime_udp_free\n";
            return true;
        }
        case MirStmtKind::RegionWrite: {
            TypeKind vk = kind_of(st.rhs.b.type_id);
            int size = (vk == TypeKind::Str) ? 16 : static_cast<int>(layouts_.of(st.rhs.b.type_id).size);
            if (size < 1) size = 1;
            if (!eval_operand(st.rhs.a)) return false;
            store_scratch(0, "x0");
            if (is_aggregate_kind(vk)) {
                if (st.rhs.b.kind == MirOperandKind::Const &&
                    st.rhs.b.constant.kind == MirConstKind::OptionNone) {
                    load_scratch(0, "x11");
                    zero_bytes("x11", 0, size);
                    return true;
                }
                if (st.rhs.b.kind == MirOperandKind::Const &&
                    st.rhs.b.constant.kind == MirConstKind::EnumUnitTag) {
                    load_scratch(0, "x11");
                    zero_bytes("x11", 0, size);
                    const MirConst& c = st.rhs.b.constant;
                    if (c.enum_idx >= sem_.enums.size() ||
                        c.variant_idx >= sem_.enums[c.enum_idx].variants.size())
                        return fail("aarch64 native backend: invalid enum constant");
                    emit_mov_imm("x12", sem_.enums[c.enum_idx].variants[c.variant_idx].tag);
                    text_ << "    str w12, [x11]\n";
                    return true;
                }
                if (st.rhs.b.kind != MirOperandKind::Copy &&
                    st.rhs.b.kind != MirOperandKind::Move)
                    return fail("aarch64 native backend: unsupported region write operand");
                if (!emit_place_addr(st.rhs.b.place, "x9")) return false;
                load_scratch(0, "x11");
                copy_bytes("x9", 0, "x11", 0, size);
                return true;
            }
            if (!eval_operand(st.rhs.b)) return false;
            load_scratch(0, "x11");
            if (vk == TypeKind::Str) {
                text_ << "    str x0, [x11]\n";
                text_ << "    str x1, [x11, #8]\n";
            } else if (vk == TypeKind::F32) {
                text_ << "    str s0, [x11]\n";
            } else if (vk == TypeKind::F64) {
                text_ << "    str d0, [x11]\n";
            } else {
                canonicalize("x0", vk);
                store_scalar_at("x11", 0, vk);
            }
            return true;
        }
        case MirStmtKind::RegionFree: {
            emit_addr_dist("x11", slot_[st.local]);
            text_ << "    ldr x0, [x11]\n";
            text_ << "    bl .Lrime_region_free\n";
            emit_addr_dist("x11", slot_[st.local]);
            text_ << "    str xzr, [x11]\n";
            return true;
        }
        default:
            return fail("aarch64 native backend: unsupported statement");
    }
}

bool FnEmitter::emit_term(const MirTerminator& t) {
    switch (t.kind) {
        case MirTermKind::None:
            text_ << "    b " << ret_label() << "\n";
            return true;
        case MirTermKind::Goto:
            text_ << "    b " << bb_label(t.target) << "\n";
            return true;
        case MirTermKind::Branch:
            if (!eval_operand(t.cond)) return false;
            text_ << "    cmp x0, #0\n";
            text_ << "    b.ne " << bb_label(t.target) << "\n";
            text_ << "    b " << bb_label(t.else_target) << "\n";
            return true;
        case MirTermKind::Return: {
            TypeId rt = fn_.ret_type;
            TypeKind rk = kind_of(rt);
            if (t.has_ret_val) {
                if (is_aggregate_kind(rk)) {
                    emit_addr_dist("x9", ret_ptr_slot_);
                    text_ << "    ldr x11, [x9]\n";
                    if (t.ret_val.kind == MirOperandKind::Copy ||
                        t.ret_val.kind == MirOperandKind::Move) {
                        if (!emit_place_addr(t.ret_val.place, "x9")) return false;
                        copy_bytes("x9", 0, "x11", 0, value_bytes(rt));
                    } else if (t.ret_val.kind == MirOperandKind::Const &&
                               t.ret_val.constant.kind == MirConstKind::OptionNone) {
                        zero_bytes("x11", 0, value_bytes(rt));
                    } else if (t.ret_val.kind == MirOperandKind::Const &&
                               t.ret_val.constant.kind == MirConstKind::EnumUnitTag) {
                        zero_bytes("x11", 0, value_bytes(rt));
                        const MirConst& c = t.ret_val.constant;
                        if (c.enum_idx >= sem_.enums.size() ||
                            c.variant_idx >= sem_.enums[c.enum_idx].variants.size())
                            return fail("aarch64 native backend: invalid enum constant");
                        emit_mov_imm("x12", sem_.enums[c.enum_idx].variants[c.variant_idx].tag);
                        text_ << "    str w12, [x11]\n";
                    } else {
                        return fail("aarch64 native backend: unsupported aggregate return value");
                    }
                } else {
                    if (!eval_operand(t.ret_val)) return false;
                    if (is_integer_kind(rk)) canonicalize("x0", rk);
                }
            } else {
                text_ << "    mov x0, #0\n";
            }
            text_ << "    b " << ret_label() << "\n";
            return true;
        }
        case MirTermKind::Call:
            return emit_call(t);
        case MirTermKind::Unreachable:
            text_ << "    brk #1\n";
            return true;
    }
    return fail("aarch64 native backend: unknown terminator");
}

bool FnEmitter::emit_call(const MirTerminator& t) {
    if (t.fn_idx >= sem_.functions.size())
        return fail("aarch64 native backend: invalid call target");
    const FnSig& sig = sem_.functions[t.fn_idx];
    std::vector<int> poffs = param_offsets(sig, layouts_, sem_);

    if (!sig.is_extern) {
        for (size_t k = 0; k < t.args.size(); ++k) {
            const MirOperand& arg = t.args[k];
            const int off = k < poffs.size() ? poffs[k] : 0;
            if (arg.kind == MirOperandKind::AddrOf) {
                if (!emit_place_addr(arg.place, "x9")) return false;
                emit_addr_dist("x11", arg_base_ - off);
                text_ << "    str x9, [x11]\n";
                continue;
            }
            if (!assign_operand_to_argblock(arg.type_id, off, arg))
                return false;
        }
        emit_addr_dist("x0", arg_base_);
        emit_addr_dist("x1", ret_base_);
        text_ << "    bl " << sig.c_name << "\n";
        if (t.has_call_dest) {
            TypeId dt = 0;
            if (!place_type(t.call_dest, dt)) return false;
            TypeKind dk = kind_of(dt);
            if (is_aggregate_kind(dk)) {
                if (!emit_place_addr(t.call_dest, "x11")) return false;
                emit_addr_dist("x9", ret_base_);
                copy_bytes("x9", 0, "x11", 0, value_bytes(dt));
            } else {
                if (is_integer_kind(dk)) canonicalize("x0", dk);
                if (!store_place_value(t.call_dest)) return false;
            }
        }
        if (t.target != kInvalidMirId)
            text_ << "    b " << bb_label(t.target) << "\n";
        return true;
    }

    // extern "C" call: stage arguments, then load AAPCS64 register
    // arguments and place any overflow arguments on the stack.
    auto classify_hfa = [&](TypeId tid, TypeKind& ft, std::vector<int>& offsets) -> bool {
        if (tid >= sem_.types.size()) return false;
        const TypeInfo& ti = sem_.types[tid];
        if (ti.kind != TypeKind::Struct) return false;
        if (ti.decl_id >= sem_.structs.size()) return false;
        const StructInfo& st = sem_.structs[ti.decl_id];
        if (st.fields.empty() || st.fields.size() > 4) return false;
        TypeKind fk = kind_of(st.fields[0].type_id);
        if (fk != TypeKind::F32 && fk != TypeKind::F64) return false;
        offsets.clear();
        for (const StructInfo::Field& f : st.fields) {
            if (kind_of(f.type_id) != fk) return false;
            offsets.push_back(static_cast<int>(layouts_.field_offset(tid, f.name)));
        }
        ft = fk;
        return true;
    };
    int arg_total = 0;
    for (TypeId pt : sig.param_types) arg_total += param_slot_size(pt, layouts_, sem_);
    if (arg_total < 8) arg_total = 8;
    emit_addr_dist("x9", arg_base_);
    zero_bytes("x9", 0, arg_total);
    for (size_t k = 0; k < t.args.size(); ++k) {
        const MirOperand& arg = t.args[k];
        const int off = k < poffs.size() ? poffs[k] : 0;
        if (arg.kind == MirOperandKind::AddrOf) {
            if (!emit_place_addr(arg.place, "x9")) return false;
            emit_addr_dist("x11", arg_base_ - off);
            text_ << "    str x9, [x11]\n";
            continue;
        }
        if (!assign_operand_to_argblock(arg.type_id, off, arg))
            return false;
    }
    struct StackArg {
        int slot_size;
        int copy_size;
        int src_off;
        bool pass_addr;
    };
    std::vector<StackArg> stack_args;
    int iregs = 0;
    int fregs = 0;
    for (size_t k = 0; k < t.args.size(); ++k) {
        const MirOperand& arg = t.args[k];
        const TypeId at = arg.type_id;
        const TypeKind ak = kind_of(at);
        const bool is_addr_of = arg.kind == MirOperandKind::AddrOf;
        const int off = k < poffs.size() ? poffs[k] : 0;
        const int asize = is_addr_of ? 8 : std::max(1, static_cast<int>(layouts_.of(at).size));
        if (!is_addr_of && is_float_kind(ak)) {
            if (fregs < 8) {
                emit_addr_dist("x9", arg_base_ - off);
                text_ << "    ldr " << (ak == TypeKind::F32 ? "s" : "d")
                      << fregs << ", [x9]\n";
                ++fregs;
            } else {
                stack_args.push_back({8, asize, off, false});
            }
            continue;
        }
        if (!is_addr_of && ak == TypeKind::Str) {
            // External `str` parameters cross the C ABI as a `const char*`.
            if (iregs < 8) {
                emit_addr_dist("x9", arg_base_ - off);
                text_ << "    ldr x" << iregs << ", [x9]\n";
                ++iregs;
            } else {
                stack_args.push_back({8, 8, off, false});
            }
            continue;
        }
        if (!is_addr_of && is_aggregate_kind(ak)) {
            TypeKind hfa_kind = TypeKind::Error;
            std::vector<int> hfa_offs;
            if (classify_hfa(at, hfa_kind, hfa_offs)) {
                const int count = static_cast<int>(hfa_offs.size());
                if (fregs + count <= 8) {
                    emit_addr_dist("x9", arg_base_ - off);
                    for (int i = 0; i < count; ++i) {
                        text_ << "    ldr " << (hfa_kind == TypeKind::F32 ? "s" : "d")
                              << (fregs + i) << ", [x9, #" << hfa_offs[i] << "]\n";
                    }
                    fregs += count;
                } else {
                    const int slot = std::max(8, align_up(asize, 8));
                    stack_args.push_back({slot, asize, off, false});
                    fregs = 8;
                }
                continue;
            }
            if (asize > 16) {
                // AAPCS64 passes large composites by reference to a caller copy.
                if (iregs < 8) {
                    emit_addr_dist("x" + std::to_string(iregs), arg_base_ - off);
                    ++iregs;
                } else {
                    stack_args.push_back({8, 0, off, true});
                }
                continue;
            }
            const int n = std::max(1, (asize + 7) / 8);
            if (iregs + n <= 8) {
                emit_addr_dist("x9", arg_base_ - off);
                for (int i = 0; i < n; ++i) {
                    text_ << "    ldr x" << (iregs + i) << ", [x9";
                    if (i != 0) text_ << ", #" << (i * 8);
                    text_ << "]\n";
                }
                iregs += n;
            } else {
                stack_args.push_back({n * 8, asize, off, false});
                iregs = 8;
            }
            continue;
        }
        if (iregs < 8) {
            emit_addr_dist("x9", arg_base_ - off);
            text_ << "    ldr x" << iregs << ", [x9]\n";
            ++iregs;
        } else {
            stack_args.push_back({8, asize, off, false});
        }
    }
    int stack_alloc = 0;
    if (!stack_args.empty()) {
        int raw = 0;
        for (const StackArg& it : stack_args) raw += it.slot_size;
        const int pad = (16 - (raw % 16)) % 16;
        stack_alloc = raw + pad;
        if (stack_alloc <= 4095) {
            text_ << "    sub sp, sp, #" << stack_alloc << "\n";
        } else {
            emit_mov_imm("x9", static_cast<uint64_t>(stack_alloc));
            text_ << "    sub sp, sp, x9\n";
        }
        int cursor = 0;
        for (const StackArg& it : stack_args) {
            text_ << "    mov x10, sp\n";
            if (cursor != 0) emit_add_imm("x10", cursor);
            zero_bytes("x10", 0, it.slot_size);
            if (it.pass_addr) {
                emit_addr_dist("x11", arg_base_ - it.src_off);
                text_ << "    str x11, [x10]\n";
            } else if (it.copy_size > 0) {
                emit_addr_dist("x9", arg_base_ - it.src_off);
                copy_bytes("x9", 0, "x10", 0, it.copy_size);
            }
            cursor += it.slot_size;
        }
    }
    TypeId dest_tid = 0;
    if (t.has_call_dest && !place_type(t.call_dest, dest_tid)) return false;
    TypeKind hfa_ret_kind = TypeKind::Error;
    std::vector<int> hfa_ret_offs;
    const bool hfa_ret = t.has_call_dest && is_aggregate_kind(kind_of(dest_tid)) &&
        classify_hfa(dest_tid, hfa_ret_kind, hfa_ret_offs);
    const bool large_sret = t.has_call_dest && is_aggregate_kind(kind_of(dest_tid)) &&
        !hfa_ret && static_cast<int>(layouts_.of(dest_tid).size) > 16;
    if (large_sret) {
        if (!emit_place_addr(t.call_dest, "x8")) return false;
    }
    text_ << "    bl " << sig.c_name << "\n";
    if (stack_alloc > 0) {
        if (stack_alloc <= 4095) {
            text_ << "    add sp, sp, #" << stack_alloc << "\n";
        } else {
            emit_mov_imm("x9", static_cast<uint64_t>(stack_alloc));
            text_ << "    add sp, sp, x9\n";
        }
    }
    if (t.has_call_dest) {
        TypeKind dk = kind_of(dest_tid);
        if (is_aggregate_kind(dk)) {
            if (hfa_ret) {
                if (!emit_place_addr(t.call_dest, "x11")) return false;
                for (size_t i = 0; i < hfa_ret_offs.size(); ++i) {
                    text_ << "    str " << (hfa_ret_kind == TypeKind::F32 ? "s" : "d")
                          << i << ", [x11, #" << hfa_ret_offs[i] << "]\n";
                }
            } else if (!large_sret) {
                const int size = static_cast<int>(layouts_.of(dest_tid).size);
                if (!emit_place_addr(t.call_dest, "x11")) return false;
                text_ << "    str x0, [x11]\n";
                if (size > 8) text_ << "    str x1, [x11, #8]\n";
            }
        } else if (dk == TypeKind::Str) {
            if (!emit_place_addr(t.call_dest, "x11")) return false;
            text_ << "    str x0, [x11]\n";
            text_ << "    str x1, [x11, #8]\n";
        } else {
            if (is_integer_kind(dk)) canonicalize("x0", dk);
            if (!store_place_value(t.call_dest)) return false;
        }
    }
    if (t.target != kInvalidMirId)
        text_ << "    b " << bb_label(t.target) << "\n";
    return true;
}

} // namespace a64
} // namespace rime
