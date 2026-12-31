#pragma once

#include "compiler/backend/native_target.hpp"
#include "compiler/mir/mir.hpp"
#include "compiler/semantic/resolver.hpp"

#include <algorithm>
#include <functional>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace rime {

struct NativeDebugLocal {
    std::string name;
    TypeId type_id = 0;
    int fbreg = 0; // offset from frame base (x86 rbp or AArch64 x29)
};

struct NativeDebugFn {
    std::string name;
    std::string label;
    std::string end_label;
    std::vector<NativeDebugLocal> locals;
};

struct NativeDebugTypeInfo {
    TypeId type_id = 0;
    std::string name;
    uint32_t size = 8;
    int encoding = -1; // >= 0: DW_TAG_base_type encoding; <0: DW_TAG_structure_type
};

inline std::string dwarf_asm_string(const std::string& s) {
    std::string out;
    for (char c : s) {
        if (c == '\\' || c == '"') out.push_back('\\');
        if (c == '\n' || c == '\r') {
            out.push_back(' ');
            continue;
        }
        out.push_back(c);
    }
    return out;
}

inline std::vector<NativeDebugTypeInfo> collect_native_debug_types(
    const SemanticInfo& sem,
    const std::vector<NativeDebugFn>& fns,
    const std::function<uint32_t(TypeId)>& size_of) {
    std::set<TypeId> used;
    for (const auto& fn : fns) {
        for (const auto& loc : fn.locals) used.insert(loc.type_id);
    }
    std::vector<NativeDebugTypeInfo> types;
    for (TypeId tid : used) {
        if (tid == 0 || tid >= sem.types.size()) continue;
        const TypeInfo& ti = sem.types[tid];
        NativeDebugTypeInfo info;
        info.type_id = tid;
        info.name = ti.name.empty() ? sem.type_name(tid) : ti.name;
        uint32_t sz = size_of(tid);
        if (ti.kind == TypeKind::Str) sz = 16;
        if (sz == 0) sz = 1;
        info.size = sz;
        switch (ti.kind) {
            case TypeKind::Bool: info.encoding = 0x02; break;
            case TypeKind::F32:
            case TypeKind::F64: info.encoding = 0x04; break;
            case TypeKind::Char: info.encoding = 0x08; break;
            case TypeKind::I8:
            case TypeKind::I16:
            case TypeKind::I32:
            case TypeKind::I64:
            case TypeKind::Isize: info.encoding = 0x05; break;
            case TypeKind::U8:
            case TypeKind::U16:
            case TypeKind::U32:
            case TypeKind::U64:
            case TypeKind::Usize: info.encoding = 0x07; break;
            default: info.encoding = -1; break;
        }
        types.push_back(std::move(info));
    }
    return types;
}

inline std::string dwarf_section_directive(const std::string& name, NativeTargetOS target_os) {
    std::string bare = (!name.empty() && name[0] == '.') ? name.substr(1) : name;
    if (target_os == NativeTargetOS::MacOS) {
        return ".section __DWARF,__" + bare + ",regular,debug\n";
    }
    if (target_os == NativeTargetOS::Windows) {
        return ".section ." + bare + ",\"dr\"\n";
    }
    return ".section ." + bare + ",\"\",@progbits\n";
}

// Emits DWARF 4 info for Rime functions and named locals.
inline std::string emit_native_dwarf_info(const MirProgram& prog,
                                           const std::vector<NativeDebugFn>& fns,
                                           const std::vector<NativeDebugTypeInfo>& types,
                                           bool frame_is_x29,
                                           NativeTargetOS target_os) {
    std::ostringstream out;
    out << dwarf_section_directive(".debug_abbrev", target_os);
    out << ".Lrime_dbg_abbrev_start:\n";
    out << ".Lrime_dbg_abbrev:\n";
    // 1: compile unit
    out << "    .byte 1, 0x11, 1\n";
    out << "    .byte 0x25, 0x08\n";
    out << "    .byte 0x13, 0x05\n";
    out << "    .byte 0x03, 0x08\n";
    out << "    .byte 0x1b, 0x08\n";
    out << "    .byte 0x10, 0x17\n";
    out << "    .byte 0, 0\n";
    // 2: base type
    out << "    .byte 2, 0x24, 0\n";
    out << "    .byte 0x03, 0x08\n";
    out << "    .byte 0x3e, 0x0b\n";
    out << "    .byte 0x0b, 0x0b\n";
    out << "    .byte 0, 0\n";
    // 3: subprogram
    out << "    .byte 3, 0x2e, 1\n";
    out << "    .byte 0x03, 0x08\n";
    out << "    .byte 0x11, 0x01\n";
    out << "    .byte 0x12, 0x07\n";
    out << "    .byte 0x40, 0x18\n";
    out << "    .byte 0, 0\n";
    // 4: variable
    out << "    .byte 4, 0x34, 0\n";
    out << "    .byte 0x03, 0x08\n";
    out << "    .byte 0x49, 0x13\n";
    out << "    .byte 0x02, 0x18\n";
    out << "    .byte 0, 0\n";
    // 5: structure type
    out << "    .byte 5, 0x13, 0\n";
    out << "    .byte 0x03, 0x08\n";
    out << "    .byte 0x0b, 0x0b\n";
    out << "    .byte 0, 0\n";
    out << "    .byte 0\n";

    out << dwarf_section_directive(".debug_info", target_os);
    out << ".Lrime_dbg_cu_start:\n";
    out << "    .long .Lrime_dbg_cu_end - .Lrime_dbg_cu_body\n";
    out << ".Lrime_dbg_cu_body:\n";
    out << "    .short 4\n";
    out << "    .long .Lrime_dbg_abbrev - .Lrime_dbg_abbrev_start\n";
    out << "    .byte 8\n";
    // CU DIE
    out << "    .byte 1\n";
    out << "    .string \"rime\"\n";
    out << "    .short 0x000c\n";
    out << "    .string \"" << dwarf_asm_string(prog.source_path.empty() ? "main.rime" : prog.source_path) << "\"\n";
    out << "    .string \".\"\n";
    out << "    .long 0\n";
    // Type DIEs
    for (size_t i = 0; i < types.size(); ++i) {
        const auto& t = types[i];
        out << ".Lrime_dbg_type_" << i << ":\n";
        if (t.encoding >= 0) {
            out << "    .byte 2\n";
            out << "    .string \"" << dwarf_asm_string(t.name) << "\"\n";
            out << "    .byte " << t.encoding << "\n";
            out << "    .byte " << (t.size > 255 ? 255 : t.size) << "\n";
        } else {
            out << "    .byte 5\n";
            out << "    .string \"" << dwarf_asm_string(t.name) << "\"\n";
            out << "    .byte " << (t.size > 255 ? 255 : t.size) << "\n";
        }
    }
    std::map<TypeId, size_t> type_index;
    for (size_t i = 0; i < types.size(); ++i) type_index[types[i].type_id] = i;
    // Subprogram and variable DIEs
    for (const auto& fn : fns) {
        out << "    .byte 3\n";
        out << "    .string \"" << dwarf_asm_string(fn.name.empty() ? fn.label : fn.name) << "\"\n";
        out << "    .quad " << fn.label << "\n";
        out << "    .quad " << fn.end_label << " - " << fn.label << "\n";
        out << "    .uleb128 1\n";
        out << "    .byte 0x" << (frame_is_x29 ? "6d" : "56") << "\n";
        for (const auto& loc : fn.locals) {
            auto it = type_index.find(loc.type_id);
            if (it == type_index.end()) continue;
            out << "    .byte 4\n";
            out << "    .string \"" << dwarf_asm_string(loc.name) << "\"\n";
            out << "    .long .Lrime_dbg_type_" << it->second << " - .Lrime_dbg_cu_start\n";
            out << "    .uleb128 2\n";
            out << "    .byte 0x91\n";
            // DW_OP_fbreg followed by signed LEB128 offset.
            out << "    .sleb128 " << loc.fbreg << "\n";
        }
        out << "    .byte 0\n";
    }
    out << "    .byte 0\n";
    out << ".Lrime_dbg_cu_end:\n";
    return out.str();
}

} // namespace rime
