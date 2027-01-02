#include "compiler/backend/aarch64_backend.hpp"
#include "compiler/backend/aarch64_emitter.hpp"
#include "compiler/backend/aarch64_runtime.hpp"
#include "compiler/backend/native_debug.hpp"

#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace rime {

CodegenOutput AArch64Backend::emit_mir(const MirProgram& mir,
                                        const SemanticInfo& sem,
                                        OptProfile profile) {
    return emit_mir_for_target(mir, sem, profile, NativeTargetOS::Linux);
}

CodegenOutput AArch64Backend::emit_mir_for_target(const MirProgram& mir,
                                                  const SemanticInfo& sem,
                                                  OptProfile,
                                                  NativeTargetOS target_os) {
    CodegenOutput out;
    std::ostringstream text;
    std::ostringstream rodata;
    std::map<std::string, std::string> str_labels;
    size_t str_counter = 0;
    a64::Layouts layouts(sem);
    std::vector<NativeDebugFn> debug_fns;

    text << "    .file 1 " << asm_quoted_string(mir.source_path.empty() ? "main.rime" : mir.source_path) << "\n";
    text << "    .text\n";
    for (const MirFn& fn : mir.functions) {
        if (fn.is_extern) continue;
        a64::FnEmitter emitter(fn, sem, layouts, text, rodata, str_labels,
                                str_counter, mir, target_os, scheduler_mode);
        emitter.emit();
        if (!emitter.ok()) {
            out.ok = false;
            out.error = emitter.error();
            return out;
        }
        if (mir.debug_info) {
            debug_fns.push_back(emitter.debug_entry());
        }
    }

    std::set<TypeId> dtor_types;
    for (const MirFn& fn : mir.functions) {
        for (const MirBasicBlock& bb : fn.blocks) {
            if (!bb.alive) continue;
            for (const MirStmt& st : bb.stmts) {
                if (st.kind != MirStmtKind::Assign) continue;
                if (st.rhs.kind == MirRvalueKind::VecNew) {
                    if (sem.has_elem_destructor(st.rhs.elem_type))
                        dtor_types.insert(st.rhs.elem_type);
                } else if (st.rhs.kind == MirRvalueKind::MapNew) {
                    if (st.rhs.type_id >= sem.types.size()) continue;
                    const TypeInfo& ti = sem.types[st.rhs.type_id];
                    if (sem.has_elem_destructor(ti.key_type))
                        dtor_types.insert(ti.key_type);
                    if (sem.has_elem_destructor(ti.elem_type))
                        dtor_types.insert(ti.elem_type);
                }
            }
        }
    }
    for (TypeId t : dtor_types) {
        text << "    .p2align 2\n";
        text << ".Lrime_elem_dtor_" << t << ":\n";
        TypeKind tk = t < sem.types.size() ? sem.types[t].kind : TypeKind::Error;
        switch (tk) {
            case TypeKind::String:
                text << "    ldr x0, [x0]\n";
                text << "    b .Lrime_string_free\n";
                break;
            case TypeKind::Vec:
                text << "    ldr x0, [x0]\n";
                text << "    b .Lrime_vec_free\n";
                break;
            case TypeKind::Map:
                text << "    ldr x0, [x0]\n";
                text << "    b .Lrime_map_free\n";
                break;
            case TypeKind::File:
                text << "    ldr x0, [x0]\n";
                text << "    b .Lrime_file_free\n";
                break;
            case TypeKind::TlsStream:
                if (mir.uses_tls) {
                    text << "    ldr x0, [x0]\n";
                    text << "    b .Lrime_tls_free\n";
                } else {
                    text << "    ret\n";
                }
                break;
            case TypeKind::TlsListener:
                if (mir.uses_tls) {
                    text << "    ldr x0, [x0]\n";
                    text << "    b .Lrime_tls_listener_free\n";
                } else {
                    text << "    ret\n";
                }
                break;
            case TypeKind::TcpStream:
                text << "    ldr x0, [x0]\n";
                text << "    b .Lrime_tcp_free\n";
                break;
            case TypeKind::TcpListener:
                text << "    ldr x0, [x0]\n";
                text << "    b .Lrime_tcp_listener_free\n";
                break;
            case TypeKind::UdpSocket:
                text << "    ldr x0, [x0]\n";
                text << "    b .Lrime_udp_free\n";
                break;
            case TypeKind::Channel:
                text << "    ldr x0, [x0]\n";
                text << "    b " << (scheduler_mode != SchedulerMode::Pthread ? "rime_chan_free" : ".Lrime_chan_free") << "\n";
                break;
            case TypeKind::AtomicI64:
                text << "    ldr x0, [x0]\n";
                text << "    b free\n";
                break;
            case TypeKind::Struct:
            case TypeKind::Enum: {
                uint32_t dfi = sem.lookup_drop(t);
                if (dfi != kInvalidId && dfi < sem.functions.size()) {
                    text << "    stp x29, x30, [sp, #-16]!\n";
                    text << "    mov x29, sp\n";
                    text << "    sub sp, sp, #16\n";
                    text << "    str x0, [sp]\n";
                    text << "    mov x0, sp\n";
                    text << "    add x1, sp, #8\n";
                    text << "    bl " << sem.functions[dfi].c_name << "\n";
                    text << "    mov sp, x29\n";
                    text << "    ldp x29, x30, [sp], #16\n";
                    text << "    ret\n";
                } else {
                    text << "    ret\n";
                }
                break;
            }
            default:
                text << "    ret\n";
                break;
        }
    }

    if (mir.entry_fn_idx != kInvalidMirId) {
        const FnSig& main_sig = sem.functions[mir.entry_fn_idx];
        bool takes_args = false;
        if (main_sig.param_types.size() == 1) {
            TypeId pt = main_sig.param_types[0];
            if (pt >= sem.types.size() ||
                sem.types[pt].kind != TypeKind::Args) {
                out.ok = false;
                out.error = "aarch64 native backend: unsupported main parameters";
                return out;
            }
            takes_args = true;
        } else if (!main_sig.param_types.empty()) {
            out.ok = false;
            out.error = "aarch64 native backend: unsupported main parameters";
            return out;
        }

        const bool unit_main = (main_sig.ret_type == sem.unit_type() ||
                                  main_sig.ret_type == 0);
        if (scheduler_mode != SchedulerMode::Pthread) {
            auto emit_imm = [&](const char* reg, uint64_t value) {
                bool first = true;
                for (int shift = 0; shift < 64; shift += 16) {
                    uint16_t part = static_cast<uint16_t>((value >> shift) & 0xFFFFULL);
                    if (part == 0) continue;
                    text << (first ? "    movz " : "    movk ") << reg << ", #" << part;
                    if (shift != 0) text << ", lsl #" << shift;
                    text << "\n";
                    first = false;
                }
                if (first) text << "    mov " << reg << ", #0\n";
            };
            text << "    .p2align 2\n";
            text << ".Lrime_sched_root:\n";
            text << "    stp x29, x30, [sp, #-16]!\n";
            text << "    mov x29, sp\n";
            text << "    sub sp, sp, #32\n";
            text << "    adrp x9, .Lrime_args\n";
            text << "    add x9, x9, :lo12:.Lrime_args\n";
            text << "    str xzr, [sp]\n";
            text << "    str xzr, [sp, #8]\n";
            text << "    str xzr, [sp, #16]\n";
            if (takes_args) text << "    str x9, [sp]\n";
            text << "    mov x0, sp\n";
            text << "    add x1, sp, #16\n";
            text << "    bl " << main_sig.c_name << "\n";
            if (unit_main) text << "    mov x0, #0\n";
            text << "    add sp, sp, #32\n";
            text << "    mov sp, x29\n";
            text << "    ldp x29, x30, [sp], #16\n";
            text << "    ret\n";

            text << "    .p2align 2\n";
            text << "    .globl main\n";
            text << "    .type main, @function\n";
            text << "main:\n";
            text << "    stp x29, x30, [sp, #-16]!\n";
            text << "    mov x29, sp\n";
            text << "    adrp x9, .Lrime_args\n";
            text << "    add x9, x9, :lo12:.Lrime_args\n";
            text << "    sxtw x10, w0\n";
            text << "    str x10, [x9]\n";
            text << "    str x1, [x9, #8]\n";
            const uint64_t mode_value = scheduler_mode == SchedulerMode::Cooperative ? 1ULL : 2ULL;
            const uint64_t workers = scheduler_workers == 0 ? 2ULL : scheduler_workers;
            emit_imm("x0", mode_value);
            emit_imm("x1", workers);
            emit_imm("x2", scheduler_seed);
            text << "    bl rime_sched_init\n";
            text << "    adrp x0, .Lrime_sched_root\n";
            text << "    add x0, x0, :lo12:.Lrime_sched_root\n";
            text << "    bl rime_sched_run\n";
            text << "    ldp x29, x30, [sp], #16\n";
            text << "    ret\n";
        } else {
        text << "    .p2align 2\n";
        text << "    .globl main\n";
        text << "    .type main, @function\n";
        text << "main:\n";
        text << "    stp x29, x30, [sp, #-16]!\n";
        text << "    mov x29, sp\n";
        text << "    sub sp, sp, #32\n";
        text << "    adrp x9, .Lrime_args\n";
        text << "    add x9, x9, :lo12:.Lrime_args\n";
        text << "    sxtw x10, w0\n";
        text << "    str x10, [x9]\n";
        text << "    str x1, [x9, #8]\n";
        if (takes_args) text << "    str x9, [sp]\n";
        text << "    mov x0, sp\n";
        text << "    add x1, sp, #16\n";
        text << "    bl " << main_sig.c_name << "\n";
        if (unit_main) {
            text << "    mov x0, #0\n";
        }
        text << "    add sp, sp, #32\n";
        text << "    mov sp, x29\n";
        text << "    ldp x29, x30, [sp], #16\n";
        text << "    ret\n";
        }
    }

    text << "    .section .rodata\n";
    text << ".Lfmt_i64: .string \"%lld\"\n";
    text << ".Lfmt_i64_nl: .string \"%lld\\n\"\n";
    text << ".Lfmt_u64: .string \"%llu\"\n";
    text << ".Lfmt_u64_nl: .string \"%llu\\n\"\n";
    text << ".Lfmt_s: .string \"%s\"\n";
    text << ".Lfmt_s_nl: .string \"%s\\n\"\n";
    text << ".Lfmt_c: .string \"%c\"\n";
    text << ".Lfmt_c_nl: .string \"%c\\n\"\n";
    text << ".Lfmt_g: .string \"%g\"\n";
    text << ".Lfmt_g_nl: .string \"%g\\n\"\n";
    text << ".Ltrue: .string \"true\"\n";
    text << ".Lfalse: .string \"false\"\n";
    text << rodata.str();

    emit_aarch64_runtime(text, mir.uses_tls, target_os);

    out.ok = true;
    std::string final_asm = text.str();
    if (mir.debug_info) {
        auto dbg_types = collect_native_debug_types(sem, debug_fns, [&](TypeId t) {
            return static_cast<uint32_t>(layouts.of(t).size);
        });
        final_asm += emit_native_dwarf_info(mir, debug_fns, dbg_types, true, target_os);
    }
    out.source = rewrite_assembly_for_target(final_asm, true, target_os);
    return out;
}

} // namespace rime
