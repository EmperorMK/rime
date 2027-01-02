#include "compiler/backend/x86_64_backend.hpp"
#include "compiler/backend/native_debug.hpp"
#include "compiler/mir/analysis.hpp"
#include "compiler/mir/opt.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <queue>
#include <set>
#include <sstream>
#include <string>
#include <unordered_set>
#include <vector>

namespace rime {
namespace {

constexpr const char* kArgRegs64[] = {"%rdi", "%rsi", "%rdx", "%rcx", "%r8", "%r9"};
constexpr const char* kWinArgRegs64[] = {"%rcx", "%rdx", "%r8", "%r9"};
constexpr const char* kArgRegs32[] = {"%edi", "%esi", "%edx", "%ecx", "%r8d", "%r9d"};

bool is_integer(TypeKind k) {
    switch (k) {
        case TypeKind::I8: case TypeKind::I16: case TypeKind::I32:
        case TypeKind::I64: case TypeKind::Isize:
        case TypeKind::U8: case TypeKind::U16: case TypeKind::U32:
        case TypeKind::U64: case TypeKind::Usize:
        case TypeKind::Bool: case TypeKind::Char:
            return true;
        default:
            return false;
    }
}

bool is_signed(TypeKind k) {
    switch (k) {
        case TypeKind::I8: case TypeKind::I16: case TypeKind::I32:
        case TypeKind::I64: case TypeKind::Isize:
            return true;
        default:
            return false;
    }
}

bool is_float(TypeKind k) { return k == TypeKind::F32 || k == TypeKind::F64; }

struct Layout {
    uint32_t size = 0;
    uint32_t align = 1;
};

uint32_t align_up(uint32_t v, uint32_t a) { return a ? (v + a - 1) / a * a : v; }

// Parses "movq %reg, off(%rbp)" (store) or "movq off(%rbp), %reg" (load).
bool parse_movq_slot(const std::string& line, bool& is_store, std::string& reg, long& off) {
    size_t i = line.find_first_not_of(" \t");
    if (i == std::string::npos) return false;
    std::string t = line.substr(i);
    auto parse_off = [](const std::string& s, long& o) {
        size_t j = 0;
        bool neg = false;
        if (j < s.size() && (s[j] == '-' || s[j] == '+')) { neg = s[j] == '-'; j++; }
        long v = 0;
        bool any = false;
        while (j < s.size() && s[j] >= '0' && s[j] <= '9') { v = v * 10 + (s[j] - '0'); j++; any = true; }
        if (!any) return false;
        o = neg ? -v : v;
        return true;
    };
    if (t.compare(0, 6, "movq %") == 0) {
        size_t comma = t.find(", ");
        if (comma == std::string::npos) return false;
        std::string tail = t.substr(comma + 2);
        if (tail.size() < 7 || tail.compare(tail.size() - 6, 6, "(%rbp)") != 0) return false;
        if (!parse_off(tail.substr(0, tail.size() - 6), off)) return false;
        is_store = true;
        reg = t.substr(6, comma - 6);
        return true;
    }
    if (t.compare(0, 5, "movq ") == 0) {
        size_t comma = t.find(", %");
        if (comma == std::string::npos) return false;
        std::string offstr = t.substr(5, comma - 5);
        if (offstr.size() < 7 || offstr.compare(offstr.size() - 6, 6, "(%rbp)") != 0) return false;
        if (!parse_off(offstr.substr(0, offstr.size() - 6), off)) return false;
        is_store = false;
        reg = t.substr(comma + 3);
        return true;
    }
    return false;
}

// Parses "movq %reg, %reg" (register-to-register move only).
bool parse_movq_reg(const std::string& line, std::string& dst, std::string& src) {
    const std::string prefix = "    movq %";
    if (line.compare(0, prefix.size(), prefix) != 0) return false;
    size_t comma = line.find(", %", prefix.size());
    if (comma == std::string::npos) return false;
    src = "%" + line.substr(prefix.size(), comma - prefix.size());
    dst = "%" + line.substr(comma + 3);
    auto is_reg = [](const std::string& r) {
        if (r.size() < 2 || r[0] != '%') return false;
        for (size_t i = 1; i < r.size(); ++i)
            if (!((r[i] >= 'a' && r[i] <= 'z') || (r[i] >= '0' && r[i] <= '9'))) return false;
        return true;
    };
    return is_reg(src) && is_reg(dst);
}

// True for an xmm register name like "%xmm0" or "%xmm15".
bool is_xmm_reg(const std::string& r) {
    if (r.compare(0, 4, "%xmm") != 0 || r.size() <= 4) return false;
    for (size_t i = 4; i < r.size(); ++i)
        if (r[i] < '0' || r[i] > '9') return false;
    return true;
}

// Parses "    movsd %xmmA, %xmmB" / "movss %xmmA, %xmmB" (register moves only).
bool parse_movs_reg(const std::string& line, std::string& dst, std::string& src,
                     std::string& op) {
    if (line.compare(0, 10, "    movsd ") == 0) op = "movsd";
    else if (line.compare(0, 10, "    movss ") == 0) op = "movss";
    else return false;
    size_t comma = line.find(", ", 10);
    if (comma == std::string::npos) return false;
    src = line.substr(10, comma - 10);
    dst = line.substr(comma + 2);
    return is_xmm_reg(src) && is_xmm_reg(dst);
}

// Parses a register copy out of the scratch register: "movsd/movss %xmm0, %xmmN"
// or "movaps/movapd %xmm0, %xmmN". Returns the destination xmm register.
bool parse_xmm_copy_from_xmm0(const std::string& line, std::string& dst) {
    std::string src, op;
    if (parse_movs_reg(line, dst, src, op)) {
        return src == "%xmm0" && is_xmm_reg(dst);
    }
    if (line.compare(0, 11, "    movaps ") == 0 ||
        line.compare(0, 11, "    movapd ") == 0) {
        size_t comma = line.find(", ", 11);
        if (comma == std::string::npos) return false;
        src = line.substr(11, comma - 11);
        dst = line.substr(comma + 2);
        return src == "%xmm0" && is_xmm_reg(dst);
    }
    return false;
}

bool fits_int32(long long v) { return v >= -2147483648LL && v <= 2147483647LL; }

// Parses "    movq $<imm>, %reg" or "    movabsq $<imm>, %reg" (decimal).
bool parse_movq_imm(const std::string& line, std::string& reg, long long& imm) {
    static const std::string kMovq = "    movq $";
    static const std::string kMovabsq = "    movabsq $";
    size_t start = 0;
    if (line.compare(0, kMovq.size(), kMovq) == 0) start = kMovq.size();
    else if (line.compare(0, kMovabsq.size(), kMovabsq) == 0) start = kMovabsq.size();
    else return false;
    size_t comma = line.find(", %", start);
    if (comma == std::string::npos) return false;
    std::string num = line.substr(start, comma - start);
    size_t j = 0;
    bool neg = false;
    if (j < num.size() && (num[j] == '-' || num[j] == '+')) { neg = num[j] == '-'; j++; }
    if (j == num.size()) return false;
    long long v = 0;
    for (; j < num.size(); ++j) {
        if (num[j] < '0' || num[j] > '9') return false;
        v = v * 10 + (num[j] - '0');
    }
    imm = neg ? -v : v;
    reg = "%" + line.substr(comma + 3);
    return true;
}

// Parses "<off>(%rbp)" into off.
bool parse_stack_slot(const std::string& s, long& off) {
    if (s.size() < 7 || s.compare(s.size() - 6, 6, "(%rbp)") != 0) return false;
    std::string o = s.substr(0, s.size() - 6);
    size_t j = 0;
    bool neg = false;
    if (j < o.size() && (o[j] == '-' || o[j] == '+')) { neg = o[j] == '-'; j++; }
    if (j == o.size()) return false;
    long v = 0;
    for (; j < o.size(); ++j) {
        if (o[j] < '0' || o[j] > '9') return false;
        v = v * 10 + (o[j] - '0');
    }
    off = neg ? -v : v;
    return true;
}

// Parses "    movb %reg8, off(%rbp)" (byte store to a stack slot).
bool parse_movb_slot(const std::string& line, std::string& reg, long& off) {
    const std::string prefix = "    movb %";
    if (line.compare(0, prefix.size(), prefix) != 0) return false;
    size_t comma = line.find(", ", prefix.size());
    if (comma == std::string::npos) return false;
    reg = "%" + line.substr(prefix.size(), comma - prefix.size());
    return parse_stack_slot(line.substr(comma + 2), off);
}

// Parses "    movsd off(%rbp), %reg" (zero-extending byte load from a slot).
bool parse_movzbq_slot(const std::string& line, std::string& reg, long& off) {
    const std::string prefix = "    movzbq ";
    if (line.compare(0, prefix.size(), prefix) != 0) return false;
    size_t comma = line.find(", %", prefix.size());
    if (comma == std::string::npos) return false;
    if (!parse_stack_slot(line.substr(prefix.size(), comma - prefix.size()), off)) return false;
    reg = "%" + line.substr(comma + 3);
    return true;
}

// Parses "    movsd %xmmN, off(%rbp)" / "    movsd off(%rbp), %xmmN"
// (and movss). `op` receives the mnemonic so store/reload widths must match.
bool parse_movs_slot(const std::string& line, bool& is_store, std::string& reg,
                      long& off, std::string& op) {
    if (line.compare(0, 10, "    movsd ") == 0) op = "movsd";
    else if (line.compare(0, 10, "    movss ") == 0) op = "movss";
    else return false;
    auto is_xmm = [](const std::string& r) {
        if (r.compare(0, 4, "%xmm") != 0 || r.size() <= 4) return false;
        for (size_t i = 4; i < r.size(); ++i)
            if (r[i] < '0' || r[i] > '9') return false;
        return true;
    };
    size_t comma = line.find(", ", 10);
    if (comma == std::string::npos) return false;
    std::string lhs = line.substr(10, comma - 10);
    std::string rhs = line.substr(comma + 2);
    if (is_xmm(lhs)) {
        if (!parse_stack_slot(rhs, off)) return false;
        reg = lhs;
        is_store = true;
        return true;
    }
    if (!is_xmm(rhs)) return false;
    if (!parse_stack_slot(lhs, off)) return false;
    reg = rhs;
    is_store = false;
    return true;
}

// Parses "    movsd <src>, %xmmN" / "    movss <src>, %xmmN" where <src> is an
// xmm register, a stack slot or a rip-relative constant label.
bool parse_movs_any(const std::string& line, std::string& dst, std::string& src,
                     std::string& op) {
    if (line.compare(0, 10, "    movsd ") == 0) op = "movsd";
    else if (line.compare(0, 10, "    movss ") == 0) op = "movss";
    else return false;
    auto is_xmm = [](const std::string& r) {
        if (r.compare(0, 4, "%xmm") != 0 || r.size() <= 4) return false;
        for (size_t i = 4; i < r.size(); ++i)
            if (r[i] < '0' || r[i] > '9') return false;
        return true;
    };
    size_t comma = line.find(", ", 10);
    if (comma == std::string::npos) return false;
    src = line.substr(10, comma - 10);
    dst = line.substr(comma + 2);
    if (src.empty() || !is_xmm(dst)) return false;
    long off = 0;
    if (is_xmm(src) || parse_stack_slot(src, off)) return true;
    return src.size() > 6 &&
           src.compare(src.size() - 6, 6, "(%rip)") == 0;
}

// Parses a scalar float arithmetic line such as "    addsd %xmmA, %xmmB".
bool parse_float_binop(const std::string& line, std::string& mn,
                        std::string& src, std::string& dst) {
    static const char* const kOps[] = {
        "addss", "addsd", "mulss", "mulsd",
        "subss", "subsd", "divss", "divsd"};
    for (const char* cand : kOps) {
        std::string prefix = std::string("    ") + cand + " ";
        if (line.compare(0, prefix.size(), prefix) != 0) continue;
        size_t comma = line.find(", ", prefix.size());
        if (comma == std::string::npos) return false;
        mn = cand;
        src = line.substr(prefix.size(), comma - prefix.size());
        dst = line.substr(comma + 2);
        return !src.empty() && !dst.empty();
    }
    return false;
}

// Parses "    ucomiss <src>, <dst>" / "    ucomisd <src>, <dst>".
bool parse_ucomi(const std::string& line, std::string& op,
                  std::string& src, std::string& dst) {
    std::string prefix;
    if (line.compare(0, 12, "    ucomiss ") == 0) {
        op = "ucomiss";
        prefix = "    ucomiss ";
    } else if (line.compare(0, 12, "    ucomisd ") == 0) {
        op = "ucomisd";
        prefix = "    ucomisd ";
    } else {
        return false;
    }
    size_t comma = line.find(", ", prefix.size());
    if (comma == std::string::npos) return false;
    src = line.substr(prefix.size(), comma - prefix.size());
    dst = line.substr(comma + 2);
    return !src.empty() && !dst.empty();
}

// Parses "    movl %reg32, off(%rbp)" / "    movl off(%rbp), %reg32".
bool parse_movl_slot(const std::string& line, bool& is_store, std::string& reg, long& off) {
    const std::string prefix = "    movl ";
    if (line.compare(0, prefix.size(), prefix) != 0) return false;
    auto is_reg32 = [](const std::string& r) {
        if (r.size() < 2 || r[0] != '%') return false;
        for (size_t i = 1; i < r.size(); ++i)
            if (!((r[i] >= 'a' && r[i] <= 'z') || (r[i] >= '0' && r[i] <= '9'))) return false;
        return true;
    };
    size_t comma = line.find(", ", prefix.size());
    if (comma == std::string::npos) return false;
    std::string lhs = line.substr(prefix.size(), comma - prefix.size());
    std::string rhs = line.substr(comma + 2);
    if (is_reg32(lhs)) {
        if (!parse_stack_slot(rhs, off)) return false;
        reg = lhs;
        is_store = true;
        return true;
    }
    if (!is_reg32(rhs)) return false;
    if (!parse_stack_slot(lhs, off)) return false;
    reg = rhs;
    is_store = false;
    return true;
}

// Parses "    movslq %reg32, %reg64" or "    movslq off(%rbp), %reg64".
bool parse_movslq(const std::string& line, bool& from_slot, std::string& src,
                   long& off, std::string& dst) {
    const std::string prefix = "    movslq ";
    if (line.compare(0, prefix.size(), prefix) != 0) return false;
    size_t comma = line.find(", ", prefix.size());
    if (comma == std::string::npos) return false;
    std::string lhs = line.substr(prefix.size(), comma - prefix.size());
    dst = line.substr(comma + 2);
    if (dst.empty() || dst[0] != '%') return false;
    if (parse_stack_slot(lhs, off)) {
        from_slot = true;
        return true;
    }
    if (lhs.size() < 2 || lhs[0] != '%') return false;
    src = lhs;
    from_slot = false;
    return true;
}

// Maps a 32-bit general register name ("%eax", "%r12d", ...) to its 64-bit name.
bool reg32_to_64(const std::string& r32, std::string& r64) {
    static const char* const kMap[][2] = {
        {"%eax", "%rax"}, {"%ecx", "%rcx"}, {"%edx", "%rdx"}, {"%ebx", "%rbx"},
        {"%esi", "%rsi"}, {"%edi", "%rdi"}, {"%ebp", "%rbp"}, {"%esp", "%rsp"},
        {"%r8d", "%r8"},  {"%r9d", "%r9"},  {"%r10d", "%r10"}, {"%r11d", "%r11"},
        {"%r12d", "%r12"}, {"%r13d", "%r13"}, {"%r14d", "%r14"}, {"%r15d", "%r15"},
    };
    for (const auto& pair : kMap) {
        if (r32 == pair[0]) { r64 = pair[1]; return true; }
    }
    return false;
}

// Parses "    set<cc> %al" (sets the low byte of %rax without touching flags).
bool parse_setcc_al(const std::string& line, std::string& cc) {
    const std::string prefix = "    set";
    if (line.compare(0, prefix.size(), prefix) != 0) return false;
    size_t sp = line.find(' ', prefix.size());
    if (sp == std::string::npos) return false;
    cc = line.substr(prefix.size(), sp - prefix.size());
    if (cc.empty() || line.substr(sp) != " %al") return false;
    for (char ch : cc)
        if (ch < 'a' || ch > 'z') return false;
    return true;
}

// Parses "    j<cc> <target>" where cc is a conditional jump suffix.
bool parse_jcc_line(const std::string& line, std::string& cc, std::string& target) {
    const std::string prefix = "    j";
    if (line.compare(0, prefix.size(), prefix) != 0) return false;
    size_t sp = line.find(' ', prefix.size());
    if (sp == std::string::npos) return false;
    cc = line.substr(prefix.size(), sp - prefix.size());
    if (cc.empty() || cc == "mp") return false;
    for (char ch : cc)
        if (ch < 'a' || ch > 'z') return false;
    target = line.substr(sp + 1);
    return !target.empty() && target.find(' ') == std::string::npos;
}

bool invert_jcc(const std::string& cc, std::string& out) {
    static const char* const kPairs[][2] = {
        {"e", "ne"}, {"ne", "e"}, {"l", "ge"}, {"ge", "l"}, {"le", "g"},
        {"g", "le"}, {"b", "ae"}, {"ae", "b"}, {"be", "a"}, {"a", "be"},
        {"s", "ns"}, {"ns", "s"}, {"o", "no"}, {"no", "o"}, {"p", "np"}, {"np", "p"},
    };
    for (const auto& pair : kPairs) {
        if (cc == pair[0]) { out = pair[1]; return true; }
    }
    return false;
}

// Counts references to the stack slot "<off>(%rbp)" in the whole assembly
// text, ignoring matches embedded in a longer offset (e.g. "10(%rbp)" for 0).
int count_slot_uses(const std::string& text, long off) {
    const std::string token = std::to_string(off) + "(%rbp)";
    int count = 0;
    size_t pos = 0;
    while ((pos = text.find(token, pos)) != std::string::npos) {
        char before = pos > 0 ? text[pos - 1] : '\0';
        bool ok_before = !(before >= '0' && before <= '9') && before != '-' && before != '+';
        char after = pos + token.size() < text.size() ? text[pos + token.size()] : '\0';
        bool ok_after = !(after >= '0' && after <= '9');
        if (ok_before && ok_after) count++;
        pos += token.size();
    }
    return count;
}

// True when the line zero-extends %al into %rax/eax.
bool is_zero_extend_al(const std::string& line) {
    return line == "    movzbq %al, %rax" || line == "    movzbl %al, %eax";
}

// True for a plain register operand like "%rax" or "%xmm0".
bool is_reg_operand(const std::string& s) {
    if (s.size() < 2 || s[0] != '%') return false;
    for (size_t i = 1; i < s.size(); ++i)
        if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= '0' && s[i] <= '9')))
            return false;
    return true;
}

bool is_stack_operand(const std::string& s) {
    long off = 0;
    return parse_stack_slot(s, off);
}

bool is_gp_target_reg(const std::string& s) {
    return is_reg_operand(s) && s != "%rax" && s != "%rsp" && s != "%rbp";
}

// Appends every spelling of a 64-bit GP register (e.g. %rbx, %ebx, %bx,
// %bl, %bh) so text scans catch partial-register uses too.
void gp_reg_aliases(const std::string& reg,
                     std::vector<std::string>& aliases) {
    aliases.clear();
    aliases.push_back(reg);
    if (reg == "%rax") {
        aliases.insert(aliases.end(), {"%eax", "%ax", "%al", "%ah"});
    } else if (reg == "%rbx") {
        aliases.insert(aliases.end(), {"%ebx", "%bx", "%bl", "%bh"});
    } else if (reg == "%rcx") {
        aliases.insert(aliases.end(), {"%ecx", "%cx", "%cl", "%ch"});
    } else if (reg == "%rdx") {
        aliases.insert(aliases.end(), {"%edx", "%dx", "%dl", "%dh"});
    } else if (reg == "%rsi") {
        aliases.insert(aliases.end(), {"%esi", "%si", "%sil"});
    } else if (reg == "%rdi") {
        aliases.insert(aliases.end(), {"%edi", "%di", "%dil"});
    } else if (reg == "%rbp") {
        aliases.insert(aliases.end(), {"%ebp", "%bp", "%bpl"});
    } else if (reg == "%rsp") {
        aliases.insert(aliases.end(), {"%esp", "%sp", "%spl"});
    } else if (reg.size() >= 3 && reg[0] == '%' && reg[1] == 'r' &&
               reg[2] >= '0' && reg[2] <= '9') {
        aliases.push_back(reg + "d");
        aliases.push_back(reg + "w");
        aliases.push_back(reg + "b");
    }
}

bool mentions_gp_reg(const std::string& text, const std::string& reg) {
    std::vector<std::string> aliases;
    gp_reg_aliases(reg, aliases);
    for (const std::string& a : aliases)
        if (text.find(a) != std::string::npos) return true;
    return false;
}

// Parses "    movq <src>, %<reg>" where src is an int32 immediate, a register
// or a stack slot. Returns the source in assembly syntax and the destination
// register including '%'.
bool parse_movq_to_reg(const std::string& line, std::string& src,
                        std::string& dst) {
    std::string reg;
    long long imm = 0;
    if (parse_movq_imm(line, reg, imm)) {
        if (!fits_int32(imm)) return false;
        src = "$" + std::to_string(imm);
        dst = reg;
        return true;
    }
    bool is_store = false;
    long off = 0;
    if (parse_movq_slot(line, is_store, reg, off)) {
        if (is_store) return false;
        src = std::to_string(off) + "(%rbp)";
        dst = "%" + reg;
        return true;
    }
    return parse_movq_reg(line, dst, src);
}

// Parses "    movslq <src>, %<reg>".
bool parse_movslq_to_reg(const std::string& line, std::string& src,
                          std::string& dst) {
    bool from_slot = false;
    std::string s;
    long off = 0;
    if (!parse_movslq(line, from_slot, s, off, dst)) return false;
    src = from_slot ? (std::to_string(off) + "(%rbp)") : s;
    return true;
}

// Parses "    cmpq <src>, <dst>".
bool parse_cmpq_line(const std::string& line, std::string& src,
                      std::string& dst) {
    const std::string prefix = "    cmpq ";
    if (line.compare(0, prefix.size(), prefix) != 0) return false;
    size_t comma = line.find(", ", prefix.size());
    if (comma == std::string::npos) return false;
    src = line.substr(prefix.size(), comma - prefix.size());
    dst = line.substr(comma + 2);
    return !src.empty() && !dst.empty();
}

// True when the line consumes the flags set by a preceding compare.
bool line_consumes_flags(const std::string& line) {
    if (line.compare(0, 7, "    set") == 0) return true;
    std::string cc, target;
    return parse_jcc_line(line, cc, target);
}

// Parses a two-operand ALU instruction on %rax: "    <op> <src>, %rax".
bool parse_alu_rax(const std::string& line, std::string& op,
                    std::string& src) {
    static const char* const kOps[] = {"addq",  "subq", "andq", "orq",  "xorq",
                                         "imulq", "shlq", "sarq", "shrq"};
    for (const char* cand : kOps) {
        std::string prefix = std::string("    ") + cand + " ";
        if (line.compare(0, prefix.size(), prefix) == 0 && line.size() > 6 &&
            line.compare(line.size() - 6, 6, ", %rax") == 0) {
            op = cand;
            src = line.substr(prefix.size(), line.size() - prefix.size() - 6);
            if (src.empty() || src.find("%rax") != std::string::npos ||
                src.find("%al") != std::string::npos)
                return false;
            return true;
        }
    }
    return false;
}

// True when a line mentions %rax or one of its sub-registers.
bool mentions_rax(const std::string& s) {
    return s.find("%rax") != std::string::npos ||
           s.find("%eax") != std::string::npos ||
           s.find("%ax") != std::string::npos ||
           s.find("%al") != std::string::npos ||
           s.find("%ah") != std::string::npos;
}

// Conservative forward liveness check for %rax. Scans straight-line code from
// lines[from] until %rax is fully overwritten, a call clobbers it, or a block
// boundary is reached. Any read of %rax (or %eax/%ax/%al/%ah) first makes it
// live. Control flow is treated conservatively; only the synthetic return
// label/return jump carries a live %rax.
bool rax_dead_from(const std::vector<std::string>& lines, size_t from) {
    for (size_t k = from; k < lines.size(); ++k) {
        const std::string& raw = lines[k];
        size_t p = raw.find_first_not_of(" \t");
        if (p == std::string::npos) continue;
        const std::string t = raw.substr(p);
        if (t.back() == ':') {
            return t.compare(0, 5, ".Lret") != 0;
        }
        if (t[0] == '.') return false;
        size_t sp = t.find_first_of(" \t");
        const std::string mn = sp == std::string::npos ? t : t.substr(0, sp);
        const std::string rest =
            sp == std::string::npos ? std::string() : t.substr(sp + 1);
        if (mn == "call") return true;
        if (mn == "jmp" || mn == "jmpq") {
            return rest.find(".Lret") == std::string::npos;
        }
        if (mn == "ret" || mn == "retq" || mn == "leave") return false;
        if (!mn.empty() && mn[0] == 'j') return true;
        if (mn == "cqto" || mn == "cdq" || mn == "cltq" ||
            mn == "cwtl" || mn == "idivq" || mn == "divq" ||
            mn == "idivl" || mn == "divl" || mn == "mulq" ||
            mn == "mul" || mn == "syscall")
            return false;
        if (!mentions_rax(t)) continue;
        size_t comma = rest.rfind(", ");
        if (comma == std::string::npos) return false;
        const std::string src = rest.substr(0, comma);
        const std::string dst = rest.substr(comma + 2);
        if ((mn == "movq" || mn == "movabsq" || mn == "movslq" ||
             mn == "movzbq" || mn == "movzwq" || mn == "movsbq" ||
             mn == "movswq" || mn == "leaq" || mn == "popq") &&
            dst == "%rax" && !mentions_rax(src))
            return true;
        if ((mn == "movl" || mn == "movzbl" || mn == "movsbl") &&
            dst == "%eax" && !mentions_rax(src))
            return true;
        if ((mn == "xorq" && src == "%rax" && dst == "%rax") ||
            (mn == "xorl" && src == "%eax" && dst == "%eax"))
            return true;
        return false;
    }
    return true;
}

// True when a line mentions the given xmm register as a whole register name
// (so %xmm1 does not match %xmm10..%xmm15).
bool mentions_xmm(const std::string& s, const std::string& reg) {
    size_t pos = 0;
    while ((pos = s.find(reg, pos)) != std::string::npos) {
        size_t after = pos + reg.size();
        if (after >= s.size() || s[after] < '0' || s[after] > '9') return true;
        pos = after;
    }
    return false;
}

// Conservative forward liveness check for an xmm scratch register (%xmm0 or
// %xmm1). Scans straight-line code from lines[from] until the register is
// fully overwritten, a call clobbers it (xmm registers are caller-saved),
// or a block boundary is reached. Any read first makes it live.
bool xmm_dead_from(const std::vector<std::string>& lines, size_t from,
                    const std::string& reg) {
    for (size_t k = from; k < lines.size(); ++k) {
        const std::string& raw = lines[k];
        size_t p = raw.find_first_not_of(" \t");
        if (p == std::string::npos) continue;
        const std::string t = raw.substr(p);
        if (t.back() == ':') {
            if (t.compare(0, 5, ".Lret") == 0) return reg != "%xmm0";
            return true;
        }
        if (t[0] == '.') return false;
        size_t sp = t.find_first_of(" \t");
        const std::string mn = sp == std::string::npos ? t : t.substr(0, sp);
        const std::string rest =
            sp == std::string::npos ? std::string() : t.substr(sp + 1);
        if (mn == "call") return true;
        if (mn == "jmp" || mn == "jmpq") {
            if (rest.find(".Lret") != std::string::npos) return reg != "%xmm0";
            return true;
        }
        if (mn == "ret" || mn == "retq" || mn == "leave")
            return reg != "%xmm0";
        if (!mn.empty() && mn[0] == 'j') return true;
        if (!mentions_xmm(t, reg)) continue;
        size_t comma = rest.rfind(", ");
        if (comma == std::string::npos) return false;
        const std::string src = rest.substr(0, comma);
        const std::string dst = rest.substr(comma + 2);
        if (dst == reg && !mentions_xmm(src, reg) &&
            (mn == "movsd" || mn == "movss" || mn == "movaps" ||
             mn == "movapd" || mn == "movq" || mn == "movd" ||
             mn == "cvtsi2sdq" || mn == "cvtsi2ssq" ||
             mn == "cvtsd2ss" || mn == "cvtss2sd"))
            return true;
        return false;
    }
    return true;
}

// Conservative forward liveness check for a 64-bit GP scratch register (e.g.
// %r10 or %rcx) used by division staging. Scans straight-line code from
// lines[from] until the register is fully overwritten, a call clobbers it
// (caller-saved), or a block boundary is reached. Any read first, including
// partial-register spellings, makes it live.
bool gp_reg_dead_from(const std::vector<std::string>& lines, size_t from,
                       const std::string& reg) {
    std::vector<std::string> aliases{reg};
    if (reg.size() >= 4 && reg[0] == '%' && reg[1] == 'r') {
        aliases.push_back(reg + "d");
        aliases.push_back(reg + "w");
        aliases.push_back(reg + "b");
    } else if (reg == "%rcx") {
        aliases.push_back("%ecx");
        aliases.push_back("%cx");
        aliases.push_back("%cl");
    } else if (reg == "%rdx") {
        aliases.push_back("%edx");
        aliases.push_back("%dx");
        aliases.push_back("%dl");
    } else if (reg == "%rax") {
        aliases.push_back("%eax");
        aliases.push_back("%ax");
        aliases.push_back("%al");
    }
    auto mentioned = [&](const std::string& s) {
        for (const std::string& a : aliases)
            if (s.find(a) != std::string::npos) return true;
        return false;
    };
    for (size_t k = from; k < lines.size(); ++k) {
        const std::string& raw = lines[k];
        size_t p = raw.find_first_not_of(" \t");
        if (p == std::string::npos) continue;
        const std::string t = raw.substr(p);
        if (t.back() == ':') return true;
        if (t[0] == '.') return false;
        size_t sp = t.find_first_of(" \t");
        const std::string mn = sp == std::string::npos ? t : t.substr(0, sp);
        const std::string rest =
            sp == std::string::npos ? std::string() : t.substr(sp + 1);
        if (mn == "call") return true;
        if (mn == "jmp" || mn == "jmpq") return true;
        if (mn == "ret" || mn == "retq" || mn == "leave") return false;
        if (!mn.empty() && mn[0] == 'j') return true;
        if (!mentioned(t)) continue;
        size_t comma = rest.rfind(", ");
        if (comma == std::string::npos) return false;
        const std::string src = rest.substr(0, comma);
        const std::string dst = rest.substr(comma + 2);
        if (dst == reg && !mentioned(src) &&
            (mn == "movq" || mn == "movabsq" || mn == "movslq" ||
             mn == "movzbq" || mn == "movzwq" || mn == "movsbq" ||
             mn == "movswq" || mn == "leaq" || mn == "popq" ||
             mn == "xorq"))
            return true;
        return false;
    }
    return true;
}

// Drops a reload that immediately follows a store of the same register to the
// same stack slot, redundant adjacent register moves, fallthrough jumps,
// inverted branch sequences and small movabsq constants. Adjacent lines only,
// so no branch can target a removed instruction, and labels are never removed.
// When `function_text` is true the input is a single MIR-emitted function
// body, so %rax is scratch at statement boundaries and extra compare/ALU
// forwarding rules are safe.
std::string peephole_text(const std::string& in, bool function_text = false) {
    std::vector<std::string> lines;
    const bool trailing_nl = !in.empty() && in.back() == '\n';
    size_t start = 0;
    while (start < in.size()) {
        size_t nl = in.find('\n', start);
        if (nl == std::string::npos) {
            lines.push_back(in.substr(start));
            break;
        }
        lines.push_back(in.substr(start, nl - start));
        start = nl + 1;
    }
    if (lines.empty()) return in;

    // Rewrites only ever inspect adjacent lines and never drop a label, so a
    // branch can never target a removed instruction. Repeat until stable so
    // chained patterns (store/reload, then duplicate zero-extension) are
    // caught; the pass count is capped to guarantee termination.
    for (size_t pass = 0; pass < 4; ++pass) {
        bool changed = false;
        std::vector<std::string> next;
        next.reserve(lines.size());
        for (size_t i = 0; i < lines.size(); ++i) {
            const std::string& line = lines[i];

            // movabsq $imm, %reg -> movq $imm, %reg when imm fits in int32
            // (movq sign-extends the 32-bit immediate, same 64-bit value).
            {
                std::string reg;
                long long imm = 0;
                static const std::string kMovabsq = "    movabsq $";
                if (line.compare(0, kMovabsq.size(), kMovabsq) == 0 &&
                    parse_movq_imm(line, reg, imm) && fits_int32(imm)) {
                    next.push_back("    movq $" + std::to_string(imm) + ", " + reg);
                    changed = true;
                    continue;
                }
            }

            // Fallthrough jump: "jmp .Lx" directly before ".Lx:".
            if (line.compare(0, 8, "    jmp ") == 0 && i + 1 < lines.size() &&
                lines[i + 1] == line.substr(8) + ":") {
                changed = true;
                continue;
            }

            // Conditional branch over an unconditional jump:
            //   jCC L1 / jmp L2 / L1:  ->  j!CC L2 / L1:
            {
                std::string cc, target, inv;
                if (parse_jcc_line(line, cc, target) && i + 2 < lines.size() &&
                    lines[i + 1].compare(0, 8, "    jmp ") == 0 &&
                    lines[i + 2] == target + ":" && invert_jcc(cc, inv)) {
                    next.push_back("    j" + inv + " " + lines[i + 1].substr(8));
                    changed = true;
                    ++i;  // skip the unconditional jump
                    continue;
                }
            }

            // Materialized bool compared by a branch:
            //   cmp/test/ucomi flags; setCC %al; movzbq %al, %rax;
            //   testq %rax, %rax; jne L
            // -> cmp/test/ucomi flags; jCC L   (je L -> j!CC L)
            // setcc and movzbq do not touch flags, so the flags are still
            // live; %rax is scratch across MIR statements.
            if (i + 4 < lines.size()) {
                std::string uop, usrc, udst;
                const bool flags =
                    lines[i].compare(0, 9, "    cmpq ") == 0 ||
                    lines[i].compare(0, 9, "    cmpl ") == 0 ||
                    lines[i].compare(0, 10, "    testq ") == 0 ||
                    lines[i].compare(0, 10, "    testl ") == 0 ||
                    parse_ucomi(lines[i], uop, usrc, udst);
                std::string cc, jcc, target;
                if (flags && parse_setcc_al(lines[i + 1], cc) &&
                    (lines[i + 2] == "    movzbq %al, %rax" ||
                     lines[i + 2] == "    movzbl %al, %eax") &&
                    (lines[i + 3] == "    testq %rax, %rax" ||
                     lines[i + 3] == "    testl %eax, %eax") &&
                    parse_jcc_line(lines[i + 4], jcc, target) &&
                    (jcc == "e" || jcc == "ne")) {
                    std::string want;
                    if (jcc == "ne") {
                        want = cc;
                    } else if (!invert_jcc(cc, want)) {
                        want.clear();
                    }
                    if (!want.empty()) {
                        next.push_back(lines[i]);
                        next.push_back("    j" + want + " " + target);
                        changed = true;
                        i += 4;
                        continue;
                    }
                }
            }

            if (function_text) {
                // Compare through %rax: fold the load into the compare. The
                // line after the compare must consume the flags, and %rax is
                // scratch at MIR statement boundaries.
                std::string x, d0, csrc, cdst;
                // Four-line register compare:
                //   movq X, %rax; movq %rax, %r10; movq Y, %rax;
                //   cmpq %rax, %r10
                // -> cmpq Y, X (or two lines when both are memory)
                if (i + 4 < lines.size() &&
                    line_consumes_flags(lines[i + 4])) {
                    std::string y, d1;
                    if (parse_movq_to_reg(line, x, d0) && d0 == "%rax" &&
                        lines[i + 1] == "    movq %rax, %r10" &&
                        parse_movq_to_reg(lines[i + 2], y, d1) &&
                        d1 == "%rax" &&
                        parse_cmpq_line(lines[i + 3], csrc, cdst) &&
                        csrc == "%rax" && cdst == "%r10" &&
                        (is_reg_operand(x) || is_stack_operand(x))) {
                        if (is_reg_operand(x) || !is_stack_operand(y)) {
                            next.push_back("    cmpq " + y + ", " + x);
                        } else {
                            next.push_back("    movq " + y + ", %rax");
                            next.push_back("    cmpq %rax, " + x);
                        }
                        changed = true;
                        i += 3;
                        continue;
                    }
                }
                // Two-line compare through %rax:
                //   movq X, %rax; cmpq Y, %rax   -> cmpq Y, X
                //   movq X, %rax; cmpq %rax, %rD -> cmpq X, %rD
                if (i + 2 < lines.size() &&
                    line_consumes_flags(lines[i + 2]) &&
                    parse_movq_to_reg(line, x, d0) && d0 == "%rax" &&
                    parse_cmpq_line(lines[i + 1], csrc, cdst)) {
                    if (cdst == "%rax" && csrc != "%rax" &&
                        (is_reg_operand(x) ||
                         (is_stack_operand(x) &&
                          !is_stack_operand(csrc)))) {
                        next.push_back("    cmpq " + csrc + ", " + x);
                        changed = true;
                        ++i;
                        continue;
                    }
                    if (csrc == "%rax" && cdst != "%rax" &&
                        is_reg_operand(cdst) &&
                        (is_reg_operand(x) || is_stack_operand(x) ||
                         x[0] == '$')) {
                        next.push_back("    cmpq " + x + ", " + cdst);
                        changed = true;
                        ++i;
                        continue;
                    }
                }
                // movslq X, %rax; cmpq $imm, %rax -> cmpl $imm, X
                if (i + 2 < lines.size() &&
                    line_consumes_flags(lines[i + 2])) {
                    std::string msrc, mdst, tmp_reg;
                    long long tmp_imm = 0;
                    if (parse_movslq_to_reg(line, msrc, mdst) &&
                        mdst == "%rax" &&
                        parse_cmpq_line(lines[i + 1], csrc, cdst) &&
                        cdst == "%rax" && !csrc.empty() && csrc[0] == '$' &&
                        parse_movq_imm("    movq " + csrc + ", %rax", tmp_reg,
                                        tmp_imm) &&
                        fits_int32(tmp_imm) &&
                        (is_reg_operand(msrc) || is_stack_operand(msrc))) {
                        next.push_back("    cmpl " + csrc + ", " + msrc);
                        changed = true;
                        ++i;
                        continue;
                    }
                }
                // Binary operation with a duplicated load:
                //   movq X, %rax; movq %rax, %r10; movq Y, %rax;
                //   <op> %r10, %rax
                // -> movq X, %rax; <op> Y, %rax (or movq Y; subq X for subq)
                if (i + 4 < lines.size() &&
                    lines[i + 4].find("%r10") == std::string::npos) {
                    std::string x, d0, y, d1, op, alu_src;
                    if (parse_movq_to_reg(line, x, d0) && d0 == "%rax" &&
                        lines[i + 1] == "    movq %rax, %r10" &&
                        parse_movq_to_reg(lines[i + 2], y, d1) &&
                        d1 == "%rax" && y != "%r10" && y != "%rax" &&
                        parse_alu_rax(lines[i + 3], op, alu_src) &&
                        alu_src == "%r10") {
                        if (op == "subq") {
                            next.push_back("    movq " + y + ", %rax");
                            next.push_back("    subq " + x + ", %rax");
                            changed = true;
                            i += 3;
                            continue;
                        }
                        if (op == "addq" || op == "andq" || op == "orq" ||
                            op == "xorq" || op == "imulq") {
                            next.push_back("    movq " + x + ", %rax");
                            next.push_back("    " + op + " " + y +
                                            ", %rax");
                            changed = true;
                            i += 3;
                            continue;
                        }
                    }
                }
                // In-place update of a register:
                //   movq X, %rax; <alu> ..., %rax; movq %rax, %rY
                // -> movq X, %rY; <alu> ..., %rY
                {
                    std::string src, dst;
                    if (parse_movq_to_reg(line, src, dst) &&
                        dst == "%rax" && src != "%rax") {
                        size_t j = i + 1;
                        std::vector<std::string> body;
                        std::string target;
                        while (j < lines.size()) {
                            std::string op, alu_src;
                            if (parse_alu_rax(lines[j], op, alu_src)) {
                                body.push_back(lines[j]);
                                ++j;
                                continue;
                            }
                            std::string tdst, tsrc;
                            if (!body.empty() &&
                                parse_movq_reg(lines[j], tdst, tsrc) &&
                                tsrc == "%rax" &&
                                is_gp_target_reg(tdst)) {
                                target = tdst;
                            }
                            break;
                        }
                        if (!target.empty()) {
                            bool clobbers_target = false;
                            for (const std::string& b : body) {
                                std::string op, alu_src;
                                if (parse_alu_rax(b, op, alu_src) &&
                                    alu_src.find(target) !=
                                        std::string::npos) {
                                    clobbers_target = true;
                                    break;
                                }
                            }
                            const bool next_reads_rax =
                                !rax_dead_from(lines, j + 1);
                            if (!clobbers_target && !next_reads_rax) {
                                if (src != target)
                                    next.push_back("    movq " + src +
                                                    ", " + target);
                                for (const std::string& b : body) {
                                    std::string rewritten = b;
                                    rewritten.replace(rewritten.size() - 6,
                                                       6, ", " + target);
                                    next.push_back(rewritten);
                                }
                                changed = true;
                                i = j;
                                continue;
                            }
                        }
                    }
                }
                // Zero test of a signed power-of-two remainder:
                //   movq X, %rax
                //   movq %rax, %rcx
                //   shrq $63, %rcx             (k == 1)
                //   addq %rcx, %rax
                //   andq $M, %rax
                //   subq %rcx, %rax
                //   cmpq $0, %rax  (or testq %rax, %rax)
                //   jcc L
                // -> testq $M, X; jcc L
                // where M = 2^k - 1. For two's-complement x,
                // x % 2^k == 0 iff (x & M) == 0, so the sign fixup is not
                // needed for an equality test against zero. The k > 1 form
                // masks the sign bits into %rcx with andq $M, %rcx first.
                // Only je/jne are folded; ordering comparisons on the
                // remainder are not equivalent to a bit test.
                if (i + 8 < lines.size()) {
                    auto parse_andq_imm_reg = [](const std::string& l,
                                                  const std::string& reg,
                                                  long long& imm) {
                        const std::string prefix = "    andq $";
                        const std::string suffix = ", " + reg;
                        if (l.compare(0, prefix.size(), prefix) != 0 ||
                            l.size() <= prefix.size() + suffix.size() ||
                            l.compare(l.size() - suffix.size(), suffix.size(),
                                       suffix) != 0)
                            return false;
                        const std::string num =
                            l.substr(prefix.size(),
                                     l.size() - prefix.size() - suffix.size());
                        if (num.empty()) return false;
                        size_t pos = 0;
                        if (num[0] == '-') pos = 1;
                        if (pos >= num.size()) return false;
                        for (size_t k = pos; k < num.size(); ++k)
                            if (num[k] < '0' || num[k] > '9') return false;
                        imm = std::stoll(num);
                        return true;
                    };
                    std::string x, d0, cc, target;
                    long long mask = 0;
                    if (parse_movq_to_reg(line, x, d0) && d0 == "%rax" &&
                        x != "%rax" &&
                        (is_reg_operand(x) || is_stack_operand(x)) &&
                        lines[i + 1] == "    movq %rax, %rcx") {
                        size_t j = i + 2;
                        bool matched_mask = false;
                        if (lines[j] == "    shrq $63, %rcx") {
                            mask = 1;
                            ++j;
                            matched_mask = true;
                        } else if (lines[j] == "    sarq $63, %rcx" &&
                                   parse_andq_imm_reg(lines[j + 1], "%rcx",
                                                       mask)) {
                            j += 2;
                            matched_mask = true;
                        }
                        long long mask2 = 0;
                        if (matched_mask && mask > 0 &&
                            j + 4 < lines.size() &&
                            lines[j] == "    addq %rcx, %rax" &&
                            parse_andq_imm_reg(lines[j + 1], "%rax", mask2) &&
                            mask2 == mask &&
                            lines[j + 2] == "    subq %rcx, %rax" &&
                            (lines[j + 3] == "    cmpq $0, %rax" ||
                             lines[j + 3] == "    testq %rax, %rax") &&
                            parse_jcc_line(lines[j + 4], cc, target) &&
                            (cc == "e" || cc == "ne")) {
                            const size_t after = j + 5;
                            const bool rax_ok =
                                is_stack_operand(x) ||
                                rax_dead_from(lines, after);
                            if (rax_ok &&
                                gp_reg_dead_from(lines, after, "%rcx")) {
                                if (is_stack_operand(x)) {
                                    next.push_back("    movq " + x + ", %rax");
                                    next.push_back("    testq $" +
                                                    std::to_string(mask) +
                                                    ", %rax");
                                } else {
                                    next.push_back("    testq $" +
                                                    std::to_string(mask) +
                                                    ", " + x);
                                }
                                next.push_back(lines[j + 4]);
                                changed = true;
                                i = j + 4;
                                continue;
                            }
                        }
                    }
                }
                // Signed division by two on a value already known even:
                //   testq $1, X
                //   je L
                //   ...
                // L:
                //   movq X, %rax
                //   movq %rax, %rcx
                //   shrq $63, %rcx
                //   addq %rcx, %rax
                //   sarq $1, %rax
                // -> movq X, %rax; sarq $1, %rax
                // For even x, x / 2 equals the arithmetic shift exactly, so the
                // sign fixup is a no-op. Only fires when L is referenced solely
                // by that je and cannot be entered by fallthrough.
                if (!line.empty() && line.back() == ':' && i > 0 &&
                    line.compare(0, 2, ".L") == 0 &&
                    i + 5 < lines.size()) {
                    const std::string label = line.substr(0, line.size() - 1);
                    size_t ref = std::string::npos;
                    int refs = 0;
                    for (size_t k = 0; k < lines.size(); ++k) {
                        if (k == i) continue;
                        const std::string& l = lines[k];
                        if (l.size() > label.size() + 1 &&
                            l.compare(l.size() - label.size(),
                                       label.size(), label) == 0 &&
                            l[l.size() - label.size() - 1] == ' ') {
                            ++refs;
                            ref = k;
                        }
                    }
                    if (refs == 1 && ref > 0 &&
                        lines[ref] == "    je " + label &&
                        (lines[i - 1].compare(0, 8, "    jmp ") == 0 ||
                         lines[i - 1] == "    ret") &&
                        lines[ref - 1].compare(0, 14,
                                                 "    testq $1, ") == 0) {
                        const std::string test_op =
                            lines[ref - 1].substr(14);
                        bool even_branch = false;
                        if (is_reg_operand(test_op) &&
                            test_op != "%rax") {
                            even_branch =
                                lines[i + 1] == "    movq " + test_op +
                                                      ", %rax";
                        } else if (test_op == "%rax" && ref >= 2) {
                            std::string src, dst;
                            even_branch =
                                parse_movq_to_reg(lines[ref - 2], src,
                                                   dst) &&
                                dst == "%rax" &&
                                is_stack_operand(src) &&
                                lines[i + 1] == "    movq " + src +
                                                      ", %rax";
                        }
                        if (even_branch &&
                            lines[i + 2] == "    movq %rax, %rcx" &&
                            lines[i + 3] == "    shrq $63, %rcx" &&
                            lines[i + 4] == "    addq %rcx, %rax" &&
                            lines[i + 5] == "    sarq $1, %rax" &&
                            gp_reg_dead_from(lines, i + 6, "%rcx")) {
                            next.push_back(line);
                            next.push_back(lines[i + 1]);
                            next.push_back("    sarq $1, %rax");
                            changed = true;
                            i += 5;
                            continue;
                        }
                    }
                }
                // Load followed by store into a register or stack slot:
                //   movq X, %rax; movq %rax, %rY -> movq X, %rY
                //   movq X, %rax; movq %rax, off(%rbp)
                //     -> movq X, off(%rbp)  (X register or int32 immediate)
                if (i + 2 < lines.size() && rax_dead_from(lines, i + 2)) {
                    std::string x, d0, d1, st;
                    if (parse_movq_to_reg(line, x, d0) && d0 == "%rax") {
                        if (parse_movq_reg(lines[i + 1], st, d1) &&
                            d1 == "%rax" && is_gp_target_reg(st)) {
                            if (x != st)
                                next.push_back("    movq " + x + ", " + st);
                            changed = true;
                            ++i;
                            continue;
                        }
                        bool is_store = false;
                        std::string sreg;
                        long soff = 0;
                        if (parse_movq_slot(lines[i + 1], is_store, sreg,
                                             soff) &&
                            is_store && sreg == "rax" &&
                            (is_reg_operand(x) || x[0] == '$')) {
                            // Skip when the next line reloads this slot: the
                            // store-to-reload rule below forwards the value
                            // through the register and can drop the store.
                            bool next_reloads = false;
                            if (i + 2 < lines.size()) {
                                bool ns = false;
                                std::string nr;
                                long no = 0;
                                if (parse_movq_slot(lines[i + 2], ns, nr, no) &&
                                    !ns && no == soff)
                                    next_reloads = true;
                            }
                            if (!next_reloads) {
                                next.push_back("    movq " + x + ", " +
                                                std::to_string(soff) +
                                                "(%rbp)");
                                changed = true;
                                ++i;
                                continue;
                            }
                        }
                    }
                }
                // Dead full-register store: a 64-bit write to a GP register
                // that is overwritten before any read in the same straight-line
                // run:
                //   movq X, %rD
                //   ... (no mention of %rD) ...
                //   movq Y, %rD      (Y does not mention %rD)
                // -> drop the first store. Stops at labels, directives and
                // control transfers, so the overwrite is unconditional.
                {
                    std::string src, dst;
                    if (parse_movq_to_reg(line, src, dst) &&
                        is_gp_target_reg(dst) && src != dst &&
                        !mentions_gp_reg(src, dst)) {
                        bool drop = false;
                        for (size_t j = i + 1;
                             j < lines.size() && j <= i + 8; ++j) {
                            const std::string& l = lines[j];
                            size_t p = l.find_first_not_of(" \t");
                            if (p == std::string::npos) continue;
                            const std::string t = l.substr(p);
                            if (t.back() == ':' || t[0] == '.') break;
                            size_t sp = t.find_first_of(" \t");
                            const std::string mn =
                                sp == std::string::npos ? t : t.substr(0, sp);
                            if (mn == "call" || mn == "ret" ||
                                mn == "retq" || mn == "leave" ||
                                (!mn.empty() && mn[0] == 'j'))
                                break;
                            if (!mentions_gp_reg(t, dst)) continue;
                            std::string s2, d2;
                            if (parse_movq_to_reg(l, s2, d2) && d2 == dst &&
                                !mentions_gp_reg(s2, dst))
                                drop = true;
                            break;
                        }
                        if (drop) {
                            changed = true;
                            continue;
                        }
                    }
                }
            }

            // Store followed by reload of the same slot: forward the stored
            // value through the register instead of reloading from memory.
            if (i + 1 < lines.size()) {
                bool p_store = false, c_store = false;
                std::string p_reg, c_reg;
                long p_off = 0, c_off = 0;
                if (parse_movq_slot(line, p_store, p_reg, p_off) &&
                    parse_movq_slot(lines[i + 1], c_store, c_reg, c_off) &&
                    p_store && !c_store && p_off == c_off) {
                    // The slot has exactly these two references: forward the
                    // register and drop the store as well.
                    const bool single_use = count_slot_uses(in, p_off) == 2;
                    if (p_reg == c_reg) {
                        if (!single_use) next.push_back(line);
                    } else if (single_use) {
                        next.push_back("    movq %" + p_reg + ", %" + c_reg);
                    } else {
                        next.push_back(line);
                        next.push_back("    movq %" + p_reg + ", %" + c_reg);
                    }
                    changed = true;
                    ++i;
                    continue;
                }
                std::string b_reg, z_reg;
                long b_off = 0, z_off = 0;
                if (parse_movb_slot(line, b_reg, b_off) &&
                    parse_movzbq_slot(lines[i + 1], z_reg, z_off) && b_off == z_off) {
                    if (count_slot_uses(in, b_off) != 2) next.push_back(line);
                    next.push_back("    movzbq " + b_reg + ", " + z_reg);
                    changed = true;
                    ++i;
                    continue;
                }
                bool xs_store = false, ys_store = false;
                std::string xs_reg, ys_reg, xs_op, ys_op;
                long xs_off = 0, ys_off = 0;
                if (parse_movs_slot(line, xs_store, xs_reg, xs_off, xs_op) &&
                    parse_movs_slot(lines[i + 1], ys_store, ys_reg, ys_off, ys_op) &&
                    xs_store && !ys_store && xs_off == ys_off && xs_op == ys_op) {
                    const bool single_use = count_slot_uses(in, xs_off) == 2;
                    if (xs_reg == ys_reg) {
                        if (!single_use) next.push_back(line);
                    } else if (single_use) {
                        next.push_back("    movaps " + xs_reg + ", " + ys_reg);
                    } else {
                        next.push_back(line);
                        next.push_back("    movaps " + xs_reg + ", " + ys_reg);
                    }
                    changed = true;
                    ++i;
                    continue;
                }
                // 32-bit store followed by sign-extending reload:
                //   movl %eax, off(%rbp); movslq off(%rbp), %rax -> movslq %eax, %rax
                bool l_store = false, s_from_slot = false;
                std::string l_reg, s_src, s_dst;
                long l_off = 0, s_off = 0;
                if (parse_movl_slot(line, l_store, l_reg, l_off) && l_store &&
                    parse_movslq(lines[i + 1], s_from_slot, s_src, s_off, s_dst) &&
                    s_from_slot && l_off == s_off && reg32_to_64(l_reg, s_src)) {
                    if (count_slot_uses(in, l_off) != 2) next.push_back(line);
                    next.push_back("    movslq " + l_reg + ", " + s_dst);
                    changed = true;
                    ++i;
                    continue;
                }
                // 32-bit load followed by sign-extension of the same register:
                //   movl off(%rbp), %eax; movslq %eax, %rax -> movslq off(%rbp), %rax
                if (parse_movl_slot(line, l_store, l_reg, l_off) && !l_store &&
                    parse_movslq(lines[i + 1], s_from_slot, s_src, s_off, s_dst) &&
                    !s_from_slot && l_reg == s_src) {
                    next.push_back("    movslq " + std::to_string(l_off) + "(%rbp), " + s_dst);
                    changed = true;
                    ++i;
                    continue;
                }
            }

            // Reload of a slot into %rax/%xmm0 that is already there: the
            // previous line moves the register to a scratch register and the
            // line before it loaded the same slot, with no store in between
            // (e.g. x * x or x + x).
            if (i >= 2) {
                std::string p_reg, q_reg;
                long p_off = 0, q_off = 0;
                bool p_store = false, q_store = false;
                bool dup = false;
                if (parse_movq_slot(line, p_store, p_reg, p_off) && !p_store &&
                    p_reg == "rax" && lines[i - 1] == "    movq %rax, %r10" &&
                    parse_movq_slot(lines[i - 2], q_store, q_reg, q_off) &&
                    !q_store && q_reg == "rax" && p_off == q_off) {
                    dup = true;
                }
                bool xs_store = false, ys_store = false;
                std::string xs_reg, ys_reg, xs_op, ys_op;
                long xs_off = 0, ys_off = 0;
                if (!dup && parse_movs_slot(line, xs_store, xs_reg, xs_off, xs_op) &&
                    !xs_store && xs_reg == "%xmm0" &&
                    lines[i - 1] == "    movaps %xmm0, %xmm1" &&
                    parse_movs_slot(lines[i - 2], ys_store, ys_reg, ys_off, ys_op) &&
                    !ys_store && ys_reg == "%xmm0" && xs_off == ys_off && xs_op == ys_op) {
                    dup = true;
                }
                if (!dup) {
                    std::string d1, s1, d2, s2, op1, op2;
                    if (parse_movq_reg(line, d1, s1) && d1 == "%rax" &&
                        lines[i - 1] == "    movq %rax, %r10" &&
                        parse_movq_reg(lines[i - 2], d2, s2) && d2 == "%rax" && s1 == s2) {
                        dup = true;
                    } else if (parse_movs_reg(line, d1, s1, op1) && d1 == "%xmm0" &&
                               lines[i - 1] == "    movaps %xmm0, %xmm1" &&
                               parse_movs_reg(lines[i - 2], d2, s2, op2) &&
                               d2 == "%xmm0" && s1 == s2 && op1 == op2) {
                        dup = true;
                    }
                }
                if (dup) {
                    changed = true;
                    continue;
                }
            }

            // Redundant adjacent register moves:
            //   mov X,X  or  mov A,B; mov B,A  -> drop the second move
            //   mov A,B; mov C,B (C != B)     -> drop the first move
            if (i + 1 < lines.size()) {
                std::string d1, s1, d2, s2;
                bool pair = false;
                if (parse_movq_reg(line, d1, s1) && parse_movq_reg(lines[i + 1], d2, s2)) {
                    pair = true;
                } else {
                    std::string op1, op2;
                    if (parse_movs_reg(line, d1, s1, op1) &&
                        parse_movs_reg(lines[i + 1], d2, s2, op2) && op1 == op2) {
                        pair = true;
                    }
                }
                if (pair) {
                    if (d2 == s2 || (d2 == s1 && s2 == d1)) {
                        next.push_back(line);
                        changed = true;
                        ++i;
                        continue;
                    }
                    if (d2 == d1 && s2 != d2) {
                        next.push_back(lines[i + 1]);
                        changed = true;
                        ++i;
                        continue;
                    }
                }
            }

            // Collapse a value copied through %rax/%xmm0 when the third line
            // overwrites it:
            //   mov A, %rax; movq %rax, %r10; mov B, %rax -> mov A, %r10; mov B, %rax
            //   mov A, %xmm0; movaps %xmm0, %xmm1; mov B, %xmm0 -> mov A, %xmm1; mov B, %xmm0
            if (i + 2 < lines.size()) {
                std::string d1, s1, d2, s2;
                if (parse_movq_reg(line, d1, s1) && d1 == "%rax" &&
                    lines[i + 1] == "    movq %rax, %r10" &&
                    parse_movq_reg(lines[i + 2], d2, s2) && d2 == "%rax") {
                    next.push_back("    movq " + s1 + ", %r10");
                    next.push_back(lines[i + 2]);
                    changed = true;
                    i += 2;
                    continue;
                }
                std::string op1, op2;
                if (parse_movs_any(line, d1, s1, op1) && d1 == "%xmm0" &&
                    lines[i + 1] == "    movaps %xmm0, %xmm1" &&
                    parse_movs_any(lines[i + 2], d2, s2, op2) && d2 == "%xmm0") {
                    next.push_back("    " + op1 + " " + s1 + ", %xmm1");
                    next.push_back(lines[i + 2]);
                    changed = true;
                    i += 2;
                    continue;
                }
            }

            // Float binary op with both operands loaded: fold one copy.
            //   movs A, %xmm1; movs B, %xmm0; add/mul %xmm1, %xmm0
            //     -> movs A, %xmm0; add/mul B, %xmm0
            if (i + 2 < lines.size()) {
                std::string d1, s1, op1, d2, s2, op2, bop, bsrc, bdst;
                if (parse_movs_any(line, d1, s1, op1) && d1 == "%xmm1" &&
                    parse_movs_any(lines[i + 1], d2, s2, op2) &&
                    d2 == "%xmm0" && op1 == op2 &&
                    parse_float_binop(lines[i + 2], bop, bsrc, bdst) &&
                    bsrc == "%xmm1" && bdst == "%xmm0" &&
                    (bop == "addss" || bop == "addsd" ||
                     bop == "mulss" || bop == "mulsd") &&
                    bop.substr(3) == op1.substr(3) &&
                    xmm_dead_from(lines, i + 3, "%xmm1")) {
                    next.push_back("    " + op1 + " " + s1 + ", %xmm0");
                    next.push_back("    " + bop + " " + s2 + ", %xmm0");
                    changed = true;
                    i += 2;
                    continue;
                }
            }

            //   movs A, %xmm1; movs B, %xmm0; sub/div %xmm0, %xmm1;
            //   movaps %xmm1, %xmm0
            //     -> movs A, %xmm0; sub/div B, %xmm0
            if (i + 3 < lines.size()) {
                std::string d1, s1, op1, d2, s2, op2, bop, bsrc, bdst;
                if (parse_movs_any(line, d1, s1, op1) && d1 == "%xmm1" &&
                    parse_movs_any(lines[i + 1], d2, s2, op2) &&
                    d2 == "%xmm0" && op1 == op2 &&
                    parse_float_binop(lines[i + 2], bop, bsrc, bdst) &&
                    bsrc == "%xmm0" && bdst == "%xmm1" &&
                    (bop == "subss" || bop == "subsd" ||
                     bop == "divss" || bop == "divsd") &&
                    bop.substr(3) == op1.substr(3) &&
                    lines[i + 3] == "    movaps %xmm1, %xmm0" &&
                    xmm_dead_from(lines, i + 4, "%xmm1")) {
                    next.push_back("    " + op1 + " " + s1 + ", %xmm0");
                    next.push_back("    " + bop + " " + s2 + ", %xmm0");
                    changed = true;
                    i += 3;
                    continue;
                }
            }

            // Float compare with the right operand loaded into %xmm0:
            //   movaps %xmm0, %xmm1; movs C, %xmm0; ucomi %xmm0, %xmm1
            //     -> ucomi C, %xmm0
            //   movs A, %xmm1; movs C, %xmm0; ucomi %xmm0, %xmm1
            //     -> movs A, %xmm1; ucomi C, %xmm1
            if (i + 2 < lines.size()) {
                std::string d1, s1, op1, d2, s2, op2, uop, usrc, udst;
                if (parse_ucomi(lines[i + 2], uop, usrc, udst) &&
                    usrc == "%xmm0" && udst == "%xmm1" &&
                    parse_movs_any(lines[i + 1], d2, s2, op2) &&
                    d2 == "%xmm0" &&
                    ((op2 == "movss" && uop == "ucomiss") ||
                     (op2 == "movsd" && uop == "ucomisd"))) {
                    if (lines[i] == "    movaps %xmm0, %xmm1" &&
                        xmm_dead_from(lines, i + 3, "%xmm0") &&
                        xmm_dead_from(lines, i + 3, "%xmm1")) {
                        next.push_back("    " + uop + " " + s2 + ", %xmm0");
                        changed = true;
                        i += 2;
                        continue;
                    }
                    if (parse_movs_any(line, d1, s1, op1) && d1 == "%xmm1" &&
                        op1 == op2 &&
                        xmm_dead_from(lines, i + 3, "%xmm0")) {
                        next.push_back(line);
                        next.push_back("    " + uop + " " + s2 + ", %xmm1");
                        changed = true;
                        i += 2;
                        continue;
                    }
                }
            }

            // Dest-directed in-place float update:
            //   movs A, %xmm0; <fop> B, %xmm0; movs/movaps %xmm0, C
            //     -> movs A, C; <fop> B, C   (when %xmm0 is dead afterwards)
            // When A == C the load is dropped; when B == C and the operation
            // is commutative (add/mul) the operation directly updates C.
            if (i + 2 < lines.size() &&
                xmm_dead_from(lines, i + 3, "%xmm0")) {
                std::string a_dst, a_src, a_op, b_op, b_src, b_dst, c_dst;
                if (parse_movs_any(line, a_dst, a_src, a_op) &&
                    a_dst == "%xmm0" && a_src != "%xmm0" &&
                    parse_float_binop(lines[i + 1], b_op, b_src, b_dst) &&
                    b_dst == "%xmm0" && b_src != "%xmm0" &&
                    a_op.substr(3) == b_op.substr(3) &&
                    parse_xmm_copy_from_xmm0(lines[i + 2], c_dst) &&
                    c_dst != "%xmm0") {
                    const bool commutative =
                        b_op == "addss" || b_op == "addsd" ||
                        b_op == "mulss" || b_op == "mulsd";
                    if (b_src == c_dst) {
                        if (commutative) {
                            next.push_back("    " + b_op + " " + a_src + ", " +
                                            c_dst);
                            changed = true;
                            i += 2;
                            continue;
                        }
                    } else {
                        if (a_src != c_dst)
                            next.push_back("    " + a_op + " " + a_src + ", " +
                                            c_dst);
                        next.push_back("    " + b_op + " " + b_src + ", " +
                                        c_dst);
                        changed = true;
                        i += 2;
                        continue;
                    }
                }
            }

            // Division/modulo staging: the left operand is parked in %r10 and
            // the right operand in %rcx before moving the left back to %rax:
            //   movq X, %r10; movq Y, %rcx; movq %r10, %rax
            //     -> movq X, %rax; movq Y, %rcx
            if (i + 2 < lines.size()) {
                std::string x, d0, y, d1, s2, d2;
                if (parse_movq_to_reg(line, x, d0) && d0 == "%r10" &&
                    x != "%rax" && x != "%r10" &&
                    parse_movq_to_reg(lines[i + 1], y, d1) && d1 == "%rcx" &&
                    y != "%rax" && y != "%r10" &&
                    parse_movq_reg(lines[i + 2], d2, s2) &&
                    d2 == "%rax" && s2 == "%r10" &&
                    gp_reg_dead_from(lines, i + 3, "%r10")) {
                    next.push_back("    movq " + x + ", %rax");
                    next.push_back(lines[i + 1]);
                    changed = true;
                    i += 2;
                    continue;
                }
            }

            // Division/modulo divisor copy directly into the divide:
            //   movq Y, %rcx; cqto; idivq %rcx -> cqto; idivq Y
            //   movq Y, %rcx; xorl %edx, %edx; divq %rcx -> xorl %edx, %edx; divq Y
            // when Y is a register or stack operand other than %rdx and %rcx
            // is dead afterwards.
            if (i + 2 < lines.size()) {
                std::string y, d0;
                if (parse_movq_to_reg(line, y, d0) && d0 == "%rcx" &&
                    !y.empty() && y[0] != '$' && y != "%rdx" &&
                    ((lines[i + 1] == "    cqto" &&
                      lines[i + 2] == "    idivq %rcx") ||
                     (lines[i + 1] == "    xorl %edx, %edx" &&
                      lines[i + 2] == "    divq %rcx")) &&
                    gp_reg_dead_from(lines, i + 3, "%rcx")) {
                    const std::string op =
                        lines[i + 2] == "    idivq %rcx" ? "idivq" : "divq";
                    next.push_back(lines[i + 1]);
                    next.push_back("    " + op + " " + y);
                    changed = true;
                    i += 2;
                    continue;
                }
            }

            // Integer-to-float conversion directly from a register or stack
            // slot: movq X, %rax; cvtsi2sdq %rax, %xmm0 -> cvtsi2sdq X, %xmm0
            // (and the same for cvtsi2ssq), when %rax is dead afterwards.
            if (i + 1 < lines.size()) {
                std::string x, d0;
                if (parse_movq_to_reg(line, x, d0) && d0 == "%rax" &&
                    !x.empty() && x[0] != '$' &&
                    (lines[i + 1] == "    cvtsi2sdq %rax, %xmm0" ||
                     lines[i + 1] == "    cvtsi2ssq %rax, %xmm0") &&
                    rax_dead_from(lines, i + 2)) {
                    const std::string& conv = lines[i + 1];
                    size_t sp = conv.find(' ', 4);
                    const std::string op = conv.substr(4, sp - 4);
                    next.push_back("    " + op + " " + x + ", %xmm0");
                    changed = true;
                    ++i;
                    continue;
                }
            }

            // Redundant zero-extension of %al when %rax already holds the
            // zero-extended %al and only byte stores of %al happened since.
            if (is_zero_extend_al(line)) {
                size_t j = i;
                bool dup = false;
                while (j > 0) {
                    const std::string& p = lines[j - 1];
                    if (p.compare(0, 14, "    movb %al, ") == 0) { --j; continue; }
                    if (is_zero_extend_al(p)) dup = true;
                    break;
                }
                if (dup) {
                    changed = true;
                    continue;
                }
            }

            next.push_back(line);
        }
        lines.swap(next);
        if (!changed) break;
    }

    std::string out;
    for (size_t i = 0; i < lines.size(); ++i) {
        out += lines[i];
        if (i + 1 < lines.size() || trailing_nl) out += '\n';
    }
    return out;
}

// Splits assembly text into lines, preserving a trailing newline flag.
std::vector<std::string> split_asm_lines(const std::string& in, bool& trailing_nl) {
    std::vector<std::string> lines;
    trailing_nl = !in.empty() && in.back() == '\n';
    size_t start = 0;
    while (start < in.size()) {
        size_t nl = in.find('\n', start);
        if (nl == std::string::npos) {
            lines.push_back(in.substr(start));
            break;
        }
        lines.push_back(in.substr(start, nl - start));
        start = nl + 1;
    }
    return lines;
}

std::string join_asm_lines(const std::vector<std::string>& lines, bool trailing_nl) {
    std::string out;
    for (size_t i = 0; i < lines.size(); ++i) {
        out += lines[i];
        if (i + 1 < lines.size() || trailing_nl) out += '\n';
    }
    return out;
}

// Collects every `<off>(%rbp)` stack slot referenced in one instruction line.
void collect_stack_slots(const std::string& line, std::vector<long>& out) {
    const std::string suffix = "(%rbp)";
    size_t pos = 0;
    while ((pos = line.find(suffix, pos)) != std::string::npos) {
        size_t end = pos;
        size_t begin = end;
        while (begin > 0 && line[begin - 1] >= '0' && line[begin - 1] <= '9') --begin;
        if (begin < end && begin > 0 &&
            (line[begin - 1] == '-' || line[begin - 1] == '+')) --begin;
        if (begin == end) {
            pos = end + suffix.size();
            continue;
        }
        long v = 0;
        bool neg = false;
        size_t j = begin;
        if (line[j] == '-' || line[j] == '+') { neg = line[j] == '-'; ++j; }
        for (; j < end; ++j) v = v * 10 + (line[j] - '0');
        out.push_back(neg ? -v : v);
        pos = end + suffix.size();
    }
}

enum class StackRefKind { None, Store, Read, Unsupported };

// Classifies one assembly line's stack-slot reference. Unsupported lines
// (address-taking, unknown mnemonics) make the caller disable the pass for
// that function rather than risk removing a live store.
StackRefKind classify_stack_line(const std::string& line, long& off, int& width) {
    std::vector<long> slots;
    collect_stack_slots(line, slots);
    if (slots.empty()) return StackRefKind::None;
    if (slots.size() != 1) return StackRefKind::Unsupported;
    off = slots[0];
    // Positive offsets are incoming/outgoing call stack arguments, not frame
    // slots; never treat them as removable stores.
    if (off >= 0) {
        width = 8;
        return StackRefKind::Read;
    }
    size_t p = line.find_first_not_of(' ');
    if (p == std::string::npos) return StackRefKind::Unsupported;
    size_t e = line.find(' ', p);
    std::string mnem = line.substr(p, e == std::string::npos ? std::string::npos : e - p);
    int w = 0;
    bool is_mov = false;
    if (mnem == "movb" || mnem == "movw" || mnem == "movl" || mnem == "movq" ||
        mnem == "movss" || mnem == "movsd") {
        is_mov = true;
        if (mnem == "movb") w = 1;
        else if (mnem == "movw") w = 2;
        else if (mnem == "movl" || mnem == "movss") w = 4;
        else w = 8;
    } else if (mnem == "movsbq" || mnem == "movzbq" || mnem == "movzbl") {
        w = 1;
    } else if (mnem == "movswq" || mnem == "movzwq") {
        w = 2;
    } else if (mnem == "movslq") {
        w = 4;
    } else if (mnem == "cmpb" || mnem == "addb" || mnem == "subb" || mnem == "andb" ||
               mnem == "orb" || mnem == "xorb") {
        w = 1;
    } else if (mnem == "cmpw" || mnem == "addw" || mnem == "subw" || mnem == "andw" ||
               mnem == "orw" || mnem == "xorw") {
        w = 2;
    } else if (mnem == "cmpl" || mnem == "addl" || mnem == "subl" || mnem == "andl" ||
               mnem == "orl" || mnem == "xorl" || mnem == "imull" || mnem == "incl" ||
               mnem == "decl" || mnem == "negl" || mnem == "notl" || mnem == "shll" ||
               mnem == "sarl" || mnem == "shrl") {
        w = 4;
    } else if (mnem == "cmpq" || mnem == "addq" || mnem == "subq" || mnem == "andq" ||
               mnem == "orq" || mnem == "xorq" || mnem == "imulq" || mnem == "incq" ||
               mnem == "decq" || mnem == "negq" || mnem == "notq" || mnem == "shlq" ||
               mnem == "sarq" || mnem == "shrq") {
        w = 8;
    } else {
        // leaq / push / unknown: pointer may escape, keep every store.
        return StackRefKind::Unsupported;
    }
    width = w;
    if (!is_mov) {
        // Loads, comparisons and read-modify-write all count as reads.
        return StackRefKind::Read;
    }
    size_t comma = line.find(',');
    if (comma == std::string::npos) return StackRefKind::Unsupported;
    const std::string token = std::to_string(off) + "(%rbp)";
    size_t pos = std::string::npos;
    size_t scan = 0;
    while ((scan = line.find(token, scan)) != std::string::npos) {
        char before = scan > 0 ? line[scan - 1] : '\0';
        char after = scan + token.size() < line.size() ? line[scan + token.size()] : '\0';
        bool ok_before = !(before >= '0' && before <= '9') && before != '-' && before != '+';
        bool ok_after = !(after >= '0' && after <= '9');
        if (ok_before && ok_after) {
            pos = scan;
            break;
        }
        scan += token.size();
    }
    if (pos == std::string::npos) return StackRefKind::Unsupported;
    return pos > comma ? StackRefKind::Store : StackRefKind::Read;
}

// Removes pure stack stores whose byte range is never read anywhere in the
// given function text (e.g. stores left behind after forwarding, or writes
// to temporaries used only as call arguments). Width- and range-aware so
// overlapping accesses to struct fields keep their stores; functions with
// address-taken frame slots are left untouched. Must run on a single
// function because stack offsets repeat across functions.
std::string eliminate_dead_stack_stores(const std::string& in) {
    bool trailing_nl = false;
    std::vector<std::string> lines = split_asm_lines(in, trailing_nl);
    struct Range { long off; int width; };
    std::vector<bool> is_store(lines.size(), false);
    std::vector<Range> stores(lines.size(), {0, 0});
    std::vector<Range> reads;
    for (size_t i = 0; i < lines.size(); ++i) {
        long off = 0;
        int width = 0;
        StackRefKind k = classify_stack_line(lines[i], off, width);
        if (k == StackRefKind::Unsupported) return in;
        if (k == StackRefKind::None) continue;
        if (k == StackRefKind::Store && off < 0) {
            is_store[i] = true;
            stores[i] = {off, width};
        } else {
            reads.push_back({off, width});
        }
    }
    std::vector<std::string> kept;
    kept.reserve(lines.size());
    for (size_t i = 0; i < lines.size(); ++i) {
        if (is_store[i]) {
            const long s0 = stores[i].off;
            const long s1 = s0 + stores[i].width;
            bool overlap = false;
            for (const Range& r : reads) {
                const long r0 = r.off;
                const long r1 = r0 + r.width;
                if (s0 < r1 && r0 < s1) {
                    overlap = true;
                    break;
                }
            }
            if (!overlap) continue;
        }
        kept.push_back(lines[i]);
    }
    return join_asm_lines(kept, trailing_nl);
}

// Parses "    movq $<imm>, <off>(%rbp)".
bool parse_movq_imm_store(const std::string& line, long long& imm, long& off) {
    const std::string prefix = "    movq $";
    if (line.compare(0, prefix.size(), prefix) != 0) return false;
    size_t comma = line.find(", ", prefix.size());
    if (comma == std::string::npos) return false;
    std::string num = line.substr(prefix.size(), comma - prefix.size());
    if (num.empty()) return false;
    size_t j = 0;
    bool neg = false;
    if (num[0] == '-' || num[0] == '+') {
        neg = num[0] == '-';
        j = 1;
    }
    if (j == num.size()) return false;
    long long v = 0;
    for (; j < num.size(); ++j) {
        if (num[j] < '0' || num[j] > '9') return false;
        v = v * 10 + (num[j] - '0');
    }
    imm = neg ? -v : v;
    return parse_stack_slot(line.substr(comma + 2), off);
}

// Parses "    movb/movw/movl $<imm>, <off>(%rbp)".
bool parse_narrow_imm_store(const std::string& line, int& width,
                             long long& imm, long& off) {
    static const char* const kOps[] = {"movb", "movw", "movl"};
    static const int kWidths[] = {1, 2, 4};
    for (int k = 0; k < 3; ++k) {
        std::string prefix = std::string("    ") + kOps[k] + " $";
        if (line.compare(0, prefix.size(), prefix) != 0) continue;
        size_t comma = line.find(", ", prefix.size());
        if (comma == std::string::npos) return false;
        std::string num = line.substr(prefix.size(), comma - prefix.size());
        if (num.empty()) return false;
        size_t j = 0;
        bool neg = false;
        if (num[0] == '-' || num[0] == '+') {
            neg = num[0] == '-';
            j = 1;
        }
        if (j == num.size()) return false;
        long long v = 0;
        for (; j < num.size(); ++j) {
            if (num[j] < '0' || num[j] > '9') return false;
            v = v * 10 + (num[j] - '0');
        }
        width = kWidths[k];
        imm = neg ? -v : v;
        return parse_stack_slot(line.substr(comma + 2), off);
    }
    return false;
}

// Forwards straight-line stack stores into later loads of the same slot (for
// example enum/temporary construction followed by argument loads). Narrow
// immediate stores are merged into a preceding 8-byte immediate store when
// the combined value fits in a signed 32-bit immediate. Dead stores left
// behind are removed by eliminate_dead_stack_stores. Functions containing
// unsupported frame references are left unchanged.
std::string forward_stack_stores(const std::string& in) {
    bool trailing_nl = false;
    std::vector<std::string> lines = split_asm_lines(in, trailing_nl);
    for (const std::string& line : lines) {
        long off = 0;
        int width = 0;
        if (classify_stack_line(line, off, width) == StackRefKind::Unsupported)
            return in;
    }
    struct Pending {
        long off;
        bool is_imm;
        long long imm;
        std::string reg;  // includes '%'
        size_t line_idx;
    };
    std::vector<Pending> pending;
    std::vector<bool> remove(lines.size(), false);
    auto drop_overlapping = [&](long off, int width) {
        for (size_t k = 0; k < pending.size();) {
            if (pending[k].off < off + width && off < pending[k].off + 8)
                pending.erase(pending.begin() + k);
            else
                ++k;
        }
    };
    for (size_t i = 0; i < lines.size(); ++i) {
        const std::string& line = lines[i];
        const bool control =
            (!line.empty() && line.back() == ':') ||
            line.compare(0, 5, "    j") == 0 ||
            line.compare(0, 7, "    call") == 0 ||
            line.compare(0, 5, "    ret") == 0 ||
            line.compare(0, 8, "    leave") == 0 ||
            line.compare(0, 6, ".p2align") == 0;
        if (control) {
            pending.clear();
            continue;
        }
        long long imm = 0;
        long off = 0;
        if (parse_movq_imm_store(line, imm, off)) {
            drop_overlapping(off, 8);
            pending.push_back({off, true, imm, "", i});
            continue;
        }
        bool is_store = false;
        std::string reg;
        long st_off = 0;
        if (parse_movq_slot(line, is_store, reg, st_off) && is_store) {
            drop_overlapping(st_off, 8);
            pending.push_back({st_off, false, 0, "%" + reg, i});
            continue;
        }
        int nwidth = 0;
        long n_off = 0;
        long long n_imm = 0;
        if (parse_narrow_imm_store(line, nwidth, n_imm, n_off)) {
            bool handled = false;
            for (Pending& p : pending) {
                if (p.off != n_off) continue;
                if (p.is_imm && fits_int32(p.imm)) {
                    const unsigned long long mask =
                        nwidth == 1 ? 0xffULL
                        : nwidth == 2 ? 0xffffULL : 0xffffffffULL;
                    const unsigned long long combined =
                        (static_cast<unsigned long long>(p.imm) & ~mask) |
                        (static_cast<unsigned long long>(n_imm) & mask);
                    if (combined <= 0x7fffffffULL) {
                        if (static_cast<long long>(combined) == p.imm) {
                            remove[i] = true;
                        } else {
                            lines[p.line_idx] =
                                "    movq $" +
                                std::to_string(static_cast<long long>(combined)) +
                                ", " + std::to_string(p.off) + "(%rbp)";
                            p.imm = static_cast<long long>(combined);
                            remove[i] = true;
                        }
                        handled = true;
                        break;
                    }
                }
            }
            if (handled) continue;
            drop_overlapping(n_off, nwidth);
            continue;
        }
        bool is_load = false;
        long ld_off = 0;
        std::string ld_reg;
        if (parse_movq_slot(line, is_load, ld_reg, ld_off) && !is_load) {
            bool forwarded = false;
            for (const Pending& p : pending) {
                if (p.off != ld_off) continue;
                if (p.is_imm) {
                    if (fits_int32(p.imm)) {
                        lines[i] = "    movq $" + std::to_string(p.imm) +
                                   ", %" + ld_reg;
                        forwarded = true;
                    }
                } else {
                    if (p.reg == "%" + ld_reg) {
                        remove[i] = true;
                    } else {
                        lines[i] = "    movq " + p.reg + ", %" + ld_reg;
                    }
                    forwarded = true;
                }
                break;
            }
            // The load writes its destination register, so pending register
            // sources with that name are stale. A same-register forwarded load
            // preserves the value, so those entries stay valid.
            const std::string clobbered = "%" + ld_reg;
            bool preserved = false;
            if (forwarded) {
                for (const Pending& p : pending) {
                    if (p.off == ld_off && !p.is_imm && p.reg == clobbered)
                        preserved = true;
                }
            }
            if (!preserved) {
                for (size_t k = 0; k < pending.size();) {
                    if (!pending[k].is_imm && pending[k].reg == clobbered)
                        pending.erase(pending.begin() + k);
                    else
                        ++k;
                }
            }
            if (forwarded) continue;
            drop_overlapping(ld_off, 8);
            continue;
        }
        // Any other line: invalidate pending stores it may touch. Register
        // values are dropped conservatively; immediate stores survive unless
        // the line references their slot.
        std::vector<long> slots;
        collect_stack_slots(line, slots);
        for (long s : slots) {
            for (size_t k = 0; k < pending.size();) {
                if (s >= pending[k].off && s < pending[k].off + 8)
                    pending.erase(pending.begin() + k);
                else
                    ++k;
            }
        }
        for (size_t k = 0; k < pending.size();) {
            if (!pending[k].is_imm)
                pending.erase(pending.begin() + k);
            else
                ++k;
        }
    }
    std::vector<std::string> kept;
    kept.reserve(lines.size());
    for (size_t i = 0; i < lines.size(); ++i)
        if (!remove[i]) kept.push_back(lines[i]);
    return join_asm_lines(kept, trailing_nl);
}

bool is_pointer_local_kind(TypeKind k) {
    return k == TypeKind::RegionRef || k == TypeKind::Error ||
           k == TypeKind::Channel || k == TypeKind::AtomicI64 || k == TypeKind::Task ||
           k == TypeKind::Args || k == TypeKind::File || k == TypeKind::String ||
           k == TypeKind::Vec || k == TypeKind::Slice || k == TypeKind::Map ||
           k == TypeKind::TcpStream || k == TypeKind::TcpListener ||
           k == TypeKind::TlsStream || k == TypeKind::UdpSocket || k == TypeKind::TlsListener || k == TypeKind::CStr ||
           k == TypeKind::Function;
}

bool is_aggregate_type_kind(TypeKind k) {
    return k == TypeKind::Struct || k == TypeKind::Enum ||
           k == TypeKind::Option || k == TypeKind::Result;
}

// Emits the pthread-based runtime used by native concurrency operations.
// Layouts mirror the C99 backend runtime on x86-64 Linux/glibc:
//   rime_task  (40): 0 pthread_t thread, 8 int started, 12 int joined, 16 void* ret_ptr,
//                     24 void* (*fn)(void*), 32 void* arg
//   rime_scope (32): 0 rime_task** tasks, 8 size_t len, 16 size_t cap, 24 int cancelled
//   rime_chan (192): 0 u8* buf, 8 elem_size, 16 cap, 24 head, 32 tail, 40 count,
//                     48 int closed, 56 pthread_mutex_t(40), 96 cond(48), 144 cond(48)
void emit_concurrency_runtime(std::ostringstream& text) {
    // scope_register(scope* s, size_t ret_size) -> task*
    text << "    .p2align 4\n";
    text << ".Lrime_scope_register:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    pushq %r12\n";
    text << "    pushq %r13\n";
    text << "    subq $8, %rsp\n";
    text << "    movq %rdi, %rbx\n";
    text << "    movq %rsi, %r12\n";
    text << "    movl $1, %edi\n";
    text << "    movl $40, %esi\n";
    text << "    call calloc@PLT\n";
    text << "    testq %rax, %rax\n";
    text << "    jne .Lsr_t_ok\n";
    text << "    call abort@PLT\n";
    text << ".Lsr_t_ok:\n";
    text << "    movq %rax, %r13\n";
    text << "    testq %r12, %r12\n";
    text << "    je .Lsr_no_ret\n";
    text << "    movl $1, %edi\n";
    text << "    movq %r12, %rsi\n";
    text << "    call calloc@PLT\n";
    text << "    testq %rax, %rax\n";
    text << "    jne .Lsr_ret_ok\n";
    text << "    call abort@PLT\n";
    text << ".Lsr_ret_ok:\n";
    text << "    movq %rax, 16(%r13)\n";
    text << ".Lsr_no_ret:\n";
    text << "    movq 8(%rbx), %rax\n";
    text << "    cmpq 16(%rbx), %rax\n";
    text << "    jne .Lsr_cap_ok\n";
    text << "    movq 16(%rbx), %r12\n";
    text << "    testq %r12, %r12\n";
    text << "    jne .Lsr_double\n";
    text << "    movq $4, %r12\n";
    text << "    jmp .Lsr_cap_set\n";
    text << ".Lsr_double:\n";
    text << "    addq %r12, %r12\n";
    text << ".Lsr_cap_set:\n";
    text << "    movq 0(%rbx), %rdi\n";
    text << "    leaq 0(,%r12,8), %rsi\n";
    text << "    call realloc@PLT\n";
    text << "    testq %rax, %rax\n";
    text << "    jne .Lsr_realloc_ok\n";
    text << "    call abort@PLT\n";
    text << ".Lsr_realloc_ok:\n";
    text << "    movq %rax, 0(%rbx)\n";
    text << "    movq %r12, 16(%rbx)\n";
    text << ".Lsr_cap_ok:\n";
    text << "    movq 8(%rbx), %rax\n";
    text << "    movq 0(%rbx), %rcx\n";
    text << "    movq %r13, 0(%rcx,%rax,8)\n";
    text << "    incq %rax\n";
    text << "    movq %rax, 8(%rbx)\n";
    text << "    movq %r13, %rax\n";
    text << "    addq $8, %rsp\n";
    text << "    popq %r13\n";
    text << "    popq %r12\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";

    // task_join(task* t) -> void* (ret_ptr)
    text << "    .p2align 4\n";
    text << ".Lrime_task_join:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    subq $8, %rsp\n";
    text << "    movq %rdi, %rbx\n";
    text << "    testq %rbx, %rbx\n";
    text << "    je .Ltj_null\n";
    text << "    cmpl $0, 8(%rbx)\n";
    text << "    jne .Ltj_started\n";
    text << "    cmpq $0, 24(%rbx)\n";
    text << "    je .Ltj_started\n";
    text << "    movq %rbx, %rdi\n";
    text << "    xorl %esi, %esi\n";
    text << "    movq 24(%rbx), %rdx\n";
    text << "    movq 32(%rbx), %rcx\n";
    text << "    call pthread_create@PLT\n";
    text << "    testl %eax, %eax\n";
    text << "    je .Ltj_created\n";
    text << "    call abort@PLT\n";
    text << ".Ltj_created:\n";
    text << "    movl $1, 8(%rbx)\n";
    text << ".Ltj_started:\n";
    text << "    cmpl $0, 12(%rbx)\n";
    text << "    jne .Ltj_ret\n";
    text << "    movq 0(%rbx), %rdi\n";
    text << "    xorl %esi, %esi\n";
    text << "    call pthread_join@PLT\n";
    text << "    movl $1, 12(%rbx)\n";
    text << ".Ltj_ret:\n";
    text << "    movq 16(%rbx), %rax\n";
    text << "    jmp .Ltj_done\n";
    text << ".Ltj_null:\n";
    text << "    xorl %eax, %eax\n";
    text << ".Ltj_done:\n";
    text << "    addq $8, %rsp\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";

    // scope_free(scope* s)
    text << "    .p2align 4\n";
    text << ".Lrime_scope_free:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    pushq %r12\n";
    text << "    pushq %r13\n";
    text << "    subq $8, %rsp\n";
    text << "    movq %rdi, %rbx\n";
    text << "    xorl %r12d, %r12d\n";
    text << ".Lsf_loop:\n";
    text << "    cmpq 8(%rbx), %r12\n";
    text << "    jae .Lsf_done\n";
    text << "    movq 0(%rbx), %rax\n";
    text << "    movq 0(%rax,%r12,8), %r13\n";
    text << "    cmpl $0, 8(%r13)\n";
    text << "    jne .Lsf_do_join\n";
    text << "    cmpq $0, 24(%r13)\n";
    text << "    je .Lsf_do_join\n";
    text << "    movq 32(%r13), %rdi\n";
    text << "    testq %rdi, %rdi\n";
    text << "    je .Lsf_after_join\n";
    text << "    call free@PLT\n";
    text << "    jmp .Lsf_after_join\n";
    text << ".Lsf_do_join:\n";
    text << "    movq %r13, %rdi\n";
    text << "    call .Lrime_task_join\n";
    text << ".Lsf_after_join:\n";
    text << "    movq 16(%r13), %rdi\n";
    text << "    call free@PLT\n";
    text << "    movq %r13, %rdi\n";
    text << "    call free@PLT\n";
    text << "    incq %r12\n";
    text << "    jmp .Lsf_loop\n";
    text << ".Lsf_done:\n";
    text << "    movq 0(%rbx), %rdi\n";
    text << "    call free@PLT\n";
    text << "    movq $0, 0(%rbx)\n";
    text << "    movq $0, 8(%rbx)\n";
    text << "    movq $0, 16(%rbx)\n";
    text << "    addq $8, %rsp\n";
    text << "    popq %r13\n";
    text << "    popq %r12\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";

    // chan_new(elem_size, cap) -> chan*
    text << "    .p2align 4\n";
    text << ".Lrime_chan_new:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    pushq %r12\n";
    text << "    pushq %r13\n";
    text << "    subq $8, %rsp\n";
    text << "    movq %rdi, %rbx\n";
    text << "    movq %rsi, %r12\n";
    text << "    testq %r12, %r12\n";
    text << "    jne .Lcn_cap_ok\n";
    text << "    movq $1, %r12\n";
    text << ".Lcn_cap_ok:\n";
    text << "    testq %rbx, %rbx\n";
    text << "    jne .Lcn_elem_ok\n";
    text << "    movq $1, %rbx\n";
    text << ".Lcn_elem_ok:\n";
    text << "    movl $1, %edi\n";
    text << "    movl $192, %esi\n";
    text << "    call calloc@PLT\n";
    text << "    testq %rax, %rax\n";
    text << "    jne .Lcn_c_ok\n";
    text << "    call abort@PLT\n";
    text << ".Lcn_c_ok:\n";
    text << "    movq %rax, %r13\n";
    text << "    movq %r12, %rdi\n";
    text << "    movq %rbx, %rsi\n";
    text << "    call calloc@PLT\n";
    text << "    testq %rax, %rax\n";
    text << "    jne .Lcn_buf_ok\n";
    text << "    call abort@PLT\n";
    text << ".Lcn_buf_ok:\n";
    text << "    movq %rax, 0(%r13)\n";
    text << "    movq %rbx, 8(%r13)\n";
    text << "    movq %r12, 16(%r13)\n";
    text << "    leaq 56(%r13), %rdi\n";
    text << "    xorl %esi, %esi\n";
    text << "    call pthread_mutex_init@PLT\n";
    text << "    leaq 96(%r13), %rdi\n";
    text << "    xorl %esi, %esi\n";
    text << "    call pthread_cond_init@PLT\n";
    text << "    leaq 144(%r13), %rdi\n";
    text << "    xorl %esi, %esi\n";
    text << "    call pthread_cond_init@PLT\n";
    text << "    movq %r13, %rax\n";
    text << "    addq $8, %rsp\n";
    text << "    popq %r13\n";
    text << "    popq %r12\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";

    // chan_send(chan* c, const void* val) -> bool
    text << "    .p2align 4\n";
    text << ".Lrime_chan_send:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    pushq %r12\n";
    text << "    movq %rdi, %rbx\n";
    text << "    movq %rsi, %r12\n";
    text << "    leaq 56(%rbx), %rdi\n";
    text << "    call pthread_mutex_lock@PLT\n";
    text << ".Lcs_wait:\n";
    text << "    movq 40(%rbx), %rax\n";
    text << "    cmpq 16(%rbx), %rax\n";
    text << "    jne .Lcs_room\n";
    text << "    cmpl $0, 48(%rbx)\n";
    text << "    jne .Lcs_room\n";
    text << "    leaq 144(%rbx), %rdi\n";
    text << "    leaq 56(%rbx), %rsi\n";
    text << "    call pthread_cond_wait@PLT\n";
    text << "    jmp .Lcs_wait\n";
    text << ".Lcs_room:\n";
    text << "    cmpl $0, 48(%rbx)\n";
    text << "    je .Lcs_open\n";
    text << "    leaq 56(%rbx), %rdi\n";
    text << "    call pthread_mutex_unlock@PLT\n";
    text << "    xorl %eax, %eax\n";
    text << "    jmp .Lcs_done\n";
    text << ".Lcs_open:\n";
    text << "    movq 32(%rbx), %rax\n";
    text << "    imulq 8(%rbx), %rax\n";
    text << "    addq 0(%rbx), %rax\n";
    text << "    movq %rax, %rdi\n";
    text << "    movq %r12, %rsi\n";
    text << "    movq 8(%rbx), %rdx\n";
    text << "    call memcpy@PLT\n";
    text << "    movq 32(%rbx), %rax\n";
    text << "    incq %rax\n";
    text << "    xorl %edx, %edx\n";
    text << "    divq 16(%rbx)\n";
    text << "    movq %rdx, 32(%rbx)\n";
    text << "    incq 40(%rbx)\n";
    text << "    leaq 96(%rbx), %rdi\n";
    text << "    call pthread_cond_signal@PLT\n";
    text << "    leaq 56(%rbx), %rdi\n";
    text << "    call pthread_mutex_unlock@PLT\n";
    text << "    movl $1, %eax\n";
    text << ".Lcs_done:\n";
    text << "    popq %r12\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";

    // chan_recv(chan* c, void* out) -> bool
    text << "    .p2align 4\n";
    text << ".Lrime_chan_recv:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    pushq %r12\n";
    text << "    movq %rdi, %rbx\n";
    text << "    movq %rsi, %r12\n";
    text << "    leaq 56(%rbx), %rdi\n";
    text << "    call pthread_mutex_lock@PLT\n";
    text << ".Lcr_wait:\n";
    text << "    movq 40(%rbx), %rax\n";
    text << "    testq %rax, %rax\n";
    text << "    jne .Lcr_avail\n";
    text << "    cmpl $0, 48(%rbx)\n";
    text << "    jne .Lcr_avail\n";
    text << "    leaq 96(%rbx), %rdi\n";
    text << "    leaq 56(%rbx), %rsi\n";
    text << "    call pthread_cond_wait@PLT\n";
    text << "    jmp .Lcr_wait\n";
    text << ".Lcr_avail:\n";
    text << "    cmpq $0, 40(%rbx)\n";
    text << "    jne .Lcr_data\n";
    text << "    leaq 56(%rbx), %rdi\n";
    text << "    call pthread_mutex_unlock@PLT\n";
    text << "    xorl %eax, %eax\n";
    text << "    jmp .Lcr_done\n";
    text << ".Lcr_data:\n";
    text << "    movq 24(%rbx), %rax\n";
    text << "    imulq 8(%rbx), %rax\n";
    text << "    addq 0(%rbx), %rax\n";
    text << "    movq %r12, %rdi\n";
    text << "    movq %rax, %rsi\n";
    text << "    movq 8(%rbx), %rdx\n";
    text << "    call memcpy@PLT\n";
    text << "    movq 24(%rbx), %rax\n";
    text << "    incq %rax\n";
    text << "    xorl %edx, %edx\n";
    text << "    divq 16(%rbx)\n";
    text << "    movq %rdx, 24(%rbx)\n";
    text << "    decq 40(%rbx)\n";
    text << "    leaq 144(%rbx), %rdi\n";
    text << "    call pthread_cond_signal@PLT\n";
    text << "    leaq 56(%rbx), %rdi\n";
    text << "    call pthread_mutex_unlock@PLT\n";
    text << "    movl $1, %eax\n";
    text << ".Lcr_done:\n";
    text << "    popq %r12\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";

    // chan_close(chan* c)
    text << "    .p2align 4\n";
    text << ".Lrime_chan_close:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    subq $8, %rsp\n";
    text << "    movq %rdi, %rbx\n";
    text << "    leaq 56(%rbx), %rdi\n";
    text << "    call pthread_mutex_lock@PLT\n";
    text << "    movl $1, 48(%rbx)\n";
    text << "    leaq 96(%rbx), %rdi\n";
    text << "    call pthread_cond_broadcast@PLT\n";
    text << "    leaq 144(%rbx), %rdi\n";
    text << "    call pthread_cond_broadcast@PLT\n";
    text << "    leaq 56(%rbx), %rdi\n";
    text << "    call pthread_mutex_unlock@PLT\n";
    text << "    addq $8, %rsp\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";

    // chan_free(chan* c)
    text << "    .p2align 4\n";
    text << ".Lrime_chan_free:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    subq $8, %rsp\n";
    text << "    movq %rdi, %rbx\n";
    text << "    testq %rbx, %rbx\n";
    text << "    je .Lcf_done\n";
    text << "    leaq 144(%rbx), %rdi\n";
    text << "    call pthread_cond_destroy@PLT\n";
    text << "    leaq 96(%rbx), %rdi\n";
    text << "    call pthread_cond_destroy@PLT\n";
    text << "    leaq 56(%rbx), %rdi\n";
    text << "    call pthread_mutex_destroy@PLT\n";
    text << "    movq 0(%rbx), %rdi\n";
    text << "    call free@PLT\n";
    text << "    movq %rbx, %rdi\n";
    text << "    call free@PLT\n";
    text << ".Lcf_done:\n";
    text << "    addq $8, %rsp\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";

    // atomic_new(int64 init) -> atomic*
    text << "    .p2align 4\n";
    text << ".Lrime_atomic_new:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    subq $8, %rsp\n";
    text << "    movq %rdi, %rbx\n";
    text << "    movq $8, %rdi\n";
    text << "    call malloc@PLT\n";
    text << "    testq %rax, %rax\n";
    text << "    jne .Lan_ok\n";
    text << "    call abort@PLT\n";
    text << ".Lan_ok:\n";
    text << "    movq %rbx, 0(%rax)\n";
    text << "    addq $8, %rsp\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";
}

// Mirrors the C layout of the C99 backend: structs pack their fields in
// declaration order with natural alignment; enums are `{ int tag; union {...} }`;
// Option is `{ bool is_some; T value; }` and Result is `{ bool is_ok; union {...} }`.
class Layouts {
public:
    explicit Layouts(const SemanticInfo& sem) : sem_(sem) {}

    Layout of(TypeId t) {
        auto it = memo_.find(t);
        if (it != memo_.end()) return it->second;
        Layout l = compute(t);
        memo_[t] = l;
        return l;
    }

    uint32_t field_offset(TypeId t, const std::string& name) {
        of(t);
        auto it = field_offsets_.find(t);
        if (it == field_offsets_.end()) return 0;
        auto f = it->second.find(name);
        return f == it->second.end() ? 0 : f->second;
    }

    uint32_t enum_payload_offset(TypeId t, const std::string& field_name) {
        of(t);
        const auto& ti = sem_.types[t];
        if (ti.kind != TypeKind::Enum) return 0;
        const auto& en = sem_.enums[ti.decl_id];
        std::string want = field_name;
        if (want.rfind("v_", 0) == 0) want = want.substr(2);
        for (size_t i = 0; i < en.variants.size(); ++i) {
            if (en.variants[i].name == want) return enum_union_offsets_[t];
        }
        return enum_union_offsets_[t];
    }

    uint32_t option_value_offset(TypeId t) { of(t); return option_value_[t]; }
    uint32_t result_data_offset(TypeId t) { of(t); return result_data_[t]; }

private:
    Layout compute(TypeId t) {
        if (t >= sem_.types.size()) return {};
        const auto& ti = sem_.types[t];
        switch (ti.kind) {
            case TypeKind::Unit: return {0, 1};
            case TypeKind::Bool: case TypeKind::I8: case TypeKind::U8: return {1, 1};
            case TypeKind::I16: case TypeKind::U16: return {2, 2};
            case TypeKind::I32: case TypeKind::U32: case TypeKind::F32:
            case TypeKind::Char: return {4, 4};
            case TypeKind::I64: case TypeKind::U64: case TypeKind::Isize:
            case TypeKind::Usize: case TypeKind::F64: return {8, 8};
            case TypeKind::Str: return {16, 8};
            case TypeKind::Struct: {
                const auto& st = sem_.structs[ti.decl_id];
                if (st.fields.empty()) return {1, 1};
                uint32_t off = 0, align = 1;
                auto& offsets = field_offsets_[t];
                for (const auto& f : st.fields) {
                    Layout fl = of(f.type_id);
                    off = align_up(off, fl.align);
                    offsets[f.name] = off;
                    off += fl.size;
                    align = std::max(align, fl.align);
                }
                return {align_up(off, align), align};
            }
            case TypeKind::Enum: {
                const auto& en = sem_.enums[ti.decl_id];
                if (!en.has_payload) return {4, 4};
                uint32_t align = 4;
                for (const auto& v : en.variants) {
                    if (v.payload_type != kInvalidId) align = std::max(align, of(v.payload_type).align);
                }
                uint32_t union_off = align_up(4, align);
                enum_union_offsets_[t] = union_off;
                uint32_t max_size = 0;
                for (const auto& v : en.variants) {
                    if (v.payload_type != kInvalidId) max_size = std::max(max_size, of(v.payload_type).size);
                }
                return {align_up(union_off + max_size, align), align};
            }
            case TypeKind::Option: {
                bool has_value = (ti.elem_type != sem_.unit_type());
                Layout el = of(ti.elem_type);
                uint32_t off = 1, align = std::max<uint32_t>(1, el.align);
                if (has_value) {
                    off = align_up(1, el.align);
                    option_value_[t] = off;
                }
                return {align_up(off + (has_value ? el.size : 0), align), align};
            }
            case TypeKind::Result: {
                Layout el = of(ti.elem_type);
                Layout er = of(ti.err_type);
                uint32_t align = std::max({1u, el.align, er.align});
                uint32_t off = align_up(1, align);
                result_data_[t] = off;
                return {align_up(off + std::max(el.size, er.size), align), align};
            }
            default:
                return {8, 8};
        }
    }

    const SemanticInfo& sem_;
    std::map<TypeId, Layout> memo_;
    std::map<TypeId, std::map<std::string, uint32_t>> field_offsets_;
    std::map<TypeId, uint32_t> enum_union_offsets_;
    std::map<TypeId, uint32_t> option_value_;
    std::map<TypeId, uint32_t> result_data_;
};

struct AbiPart {
    bool sse = false;
    int offset = 0;
};

// System V classification of small aggregates (<= 16 bytes): each eightbyte
// is passed in a general-purpose register (INTEGER) or an xmm register (SSE).
bool collect_leaf_classes_abi(const SemanticInfo& sem, Layouts& layouts, TypeId t,
                               int base, std::vector<bool>& has_int,
                               std::vector<bool>& has_sse, int depth) {
    if (depth > 32) return false;
    const auto& ti = sem.types[t];
    auto mark_int = [&](int off) {
        int eb = off / 8;
        if (eb < 0 || eb >= static_cast<int>(has_int.size())) return false;
        has_int[static_cast<size_t>(eb)] = true;
        return true;
    };
    auto mark_sse = [&](int off) {
        int eb = off / 8;
        if (eb < 0 || eb >= static_cast<int>(has_sse.size())) return false;
        has_sse[static_cast<size_t>(eb)] = true;
        return true;
    };
    switch (ti.kind) {
        case TypeKind::F32: case TypeKind::F64:
            return mark_sse(base);
        case TypeKind::Bool: case TypeKind::I8: case TypeKind::I16: case TypeKind::I32:
        case TypeKind::I64: case TypeKind::Isize: case TypeKind::U8: case TypeKind::U16:
        case TypeKind::U32: case TypeKind::U64: case TypeKind::Usize: case TypeKind::Char:
            return mark_int(base);
        case TypeKind::Str:
            return mark_int(base) && mark_int(base + 8);
        case TypeKind::CStr:
        case TypeKind::String:
        case TypeKind::Function:
        case TypeKind::Args:
        case TypeKind::File:
        case TypeKind::Vec:
        case TypeKind::Slice:
        case TypeKind::Map:
        case TypeKind::TcpStream:
        case TypeKind::TcpListener:
        case TypeKind::TlsStream:
        case TypeKind::UdpSocket:
        case TypeKind::TlsListener:
        case TypeKind::Channel:
        case TypeKind::AtomicI64:
        case TypeKind::Task:
        case TypeKind::RegionRef:
            return mark_int(base);
        case TypeKind::Struct: {
            const auto& st = sem.structs[ti.decl_id];
            for (const auto& f : st.fields) {
                if (!collect_leaf_classes_abi(sem, layouts, f.type_id,
                                               base + static_cast<int>(layouts.field_offset(t, f.name)),
                                               has_int, has_sse, depth + 1))
                    return false;
            }
            return true;
        }
        case TypeKind::Enum: {
            const auto& en = sem.enums[ti.decl_id];
            if (!mark_int(base)) return false;
            if (!en.has_payload) return true;
            int uoff = static_cast<int>(layouts.enum_payload_offset(t, ""));
            for (const auto& v : en.variants) {
                if (v.payload_type == kInvalidId || v.payload_type == sem.unit_type()) continue;
                if (!collect_leaf_classes_abi(sem, layouts, v.payload_type, base + uoff,
                                               has_int, has_sse, depth + 1))
                    return false;
            }
            return true;
        }
        case TypeKind::Option: {
            if (!mark_int(base)) return false;
            if (ti.elem_type != sem.unit_type())
                return collect_leaf_classes_abi(sem, layouts, ti.elem_type,
                                                 base + static_cast<int>(layouts.option_value_offset(t)),
                                                 has_int, has_sse, depth + 1);
            return true;
        }
        case TypeKind::Result: {
            if (!mark_int(base)) return false;
            int doff = base + static_cast<int>(layouts.result_data_offset(t));
            if (ti.elem_type != sem.unit_type() &&
                !collect_leaf_classes_abi(sem, layouts, ti.elem_type, doff, has_int, has_sse, depth + 1))
                return false;
            if (ti.err_type != sem.unit_type() &&
                !collect_leaf_classes_abi(sem, layouts, ti.err_type, doff, has_int, has_sse, depth + 1))
                return false;
            return true;
        }
        default:
            return false;
    }
}

bool classify_aggregate_abi(const SemanticInfo& sem, Layouts& layouts, TypeId t,
                              std::vector<AbiPart>& parts) {
    parts.clear();
    uint32_t size = layouts.of(t).size;
    if (size > 16) return false;
    int n = static_cast<int>((size + 7) / 8);
    if (n == 0) n = 1;
    std::vector<bool> has_int(static_cast<size_t>(n), false);
    std::vector<bool> has_sse(static_cast<size_t>(n), false);
    if (!collect_leaf_classes_abi(sem, layouts, t, 0, has_int, has_sse, 0)) return false;
    for (int i = 0; i < n; ++i) {
        const bool sse = has_sse[static_cast<size_t>(i)] && !has_int[static_cast<size_t>(i)];
        parts.push_back({sse, i * 8});
    }
    return true;
}

bool is_memory_aggregate_abi(const SemanticInfo& sem, Layouts& layouts, TypeId t) {
    return t < sem.types.size() && is_aggregate_type_kind(sem.types[t].kind) &&
           layouts.of(t).size > 16;
}

// Bytes reserved for one spawn argument in the native spawn argument block.
int spawn_arg_bytes(const SemanticInfo& sem, Layouts& layouts, const MirOperand& arg) {
    if (arg.kind == MirOperandKind::AddrOf) return 8;
    if (arg.type_id >= sem.types.size()) return 8;
    TypeKind k = sem.types[arg.type_id].kind;
    if (k == TypeKind::Str) return 16;
    if (is_aggregate_type_kind(k)) {
        const uint32_t size = layouts.of(arg.type_id).size;
        return std::max(8, static_cast<int>(align_up(std::max<uint32_t>(size, 1), 8)));
    }
    return 8;
}

// Emits the pthread start routine for one spawn site. The argument block is
// `{ rime_task* task; args... }` with 8-byte aligned slots.
bool emit_spawn_trampoline(std::ostringstream& text, const SemanticInfo& sem,
                             Layouts& layouts, const MirStmt& st, uint32_t sid,
                             NativeTargetOS target_os, std::string& err) {
    const FnSig& csig = sem.functions[st.spawn_fn_idx];
    const bool has_ret = csig.ret_type != sem.unit_type() && csig.ret_type != kInvalidId;
    TypeKind rk = TypeKind::Unit;
    bool ret_agg = false;
    bool ret_mem = false;
    std::vector<AbiPart> ret_parts;
    if (has_ret) {
        if (csig.ret_type >= sem.types.size()) {
            err = "native backend: invalid spawn return type";
            return false;
        }
        rk = sem.types[csig.ret_type].kind;
        if (is_aggregate_type_kind(rk)) {
            ret_agg = true;
            ret_mem = is_memory_aggregate_abi(sem, layouts, csig.ret_type);
            if (!ret_mem && !classify_aggregate_abi(sem, layouts, csig.ret_type, ret_parts)) {
                err = "native backend: unsupported aggregate spawn return values";
                return false;
            }
        }
    }
    struct SpawnStackItem { int size; int src; };
    std::vector<SpawnStackItem> stack_items;
    text << "    .p2align 4\n";
    text << ".Lrime_spawn_fn_" << sid << ":\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    if (target_os == NativeTargetOS::Windows) {
        text << "    pushq %rsi\n";
        text << "    pushq %rdi\n";
        text << "    subq $160, %rsp\n";
        for (int i = 6; i <= 15; ++i) {
            text << "    movdqu %xmm" << i << ", " << ((i - 6) * 16) << "(%rsp)\n";
        }
        text << "    movq %rcx, %rdi\n";
    }
    text << "    subq $8, %rsp\n";
    text << "    movq %rdi, %rbx\n";
    size_t gpr = ret_mem ? 1 : 0;
    size_t xmm = 0;
    int off = 8;
    for (const MirOperand& arg : st.spawn_args) {
        const int bytes = spawn_arg_bytes(sem, layouts, arg);
        TypeKind ak = arg.type_id < sem.types.size() ? sem.types[arg.type_id].kind : TypeKind::I64;
        if (arg.kind == MirOperandKind::AddrOf ||
            (ak != TypeKind::Str && !is_float(ak) && !is_aggregate_type_kind(ak))) {
            if (gpr < 6) {
                text << "    movq " << off << "(%rbx), " << kArgRegs64[gpr] << "\n";
                ++gpr;
            } else {
                stack_items.push_back({8, off});
            }
        } else if (ak == TypeKind::Str) {
            for (int h = 0; h < 2; ++h) {
                if (gpr < 6) {
                    text << "    movq " << (off + h * 8) << "(%rbx), " << kArgRegs64[gpr] << "\n";
                    ++gpr;
                } else {
                    stack_items.push_back({8, off + h * 8});
                }
            }
        } else if (is_float(ak)) {
            if (xmm < 8) {
                text << "    mov" << (ak == TypeKind::F32 ? "ss" : "sd") << " " << off
                     << "(%rbx), %xmm" << xmm << "\n";
                ++xmm;
            } else {
                stack_items.push_back({8, off});
            }
        } else {
            std::vector<AbiPart> parts;
            int n_int = 0, n_sse = 0;
            const bool classified = classify_aggregate_abi(sem, layouts, arg.type_id, parts);
            for (const AbiPart& p : parts) {
                if (p.sse) ++n_sse;
                else ++n_int;
            }
            const bool in_regs = classified && gpr + static_cast<size_t>(n_int) <= 6 &&
                                  xmm + static_cast<size_t>(n_sse) <= 8;
            if (in_regs) {
                for (const AbiPart& p : parts) {
                    if (p.sse) {
                        text << "    movsd " << (off + p.offset) << "(%rbx), %xmm" << xmm << "\n";
                        ++xmm;
                    } else {
                        text << "    movq " << (off + p.offset) << "(%rbx), " << kArgRegs64[gpr] << "\n";
                        ++gpr;
                    }
                }
            } else {
                stack_items.push_back({bytes, off});
            }
        }
        off += bytes;
    }
    int total_bytes = 0;
    for (const SpawnStackItem& it : stack_items) total_bytes += it.size;
    const int pad = (16 - (total_bytes % 16)) % 16;
    if (total_bytes > 0) {
        text << "    subq $" << (total_bytes + pad) << ", %rsp\n";
        int cursor = 0;
        for (const SpawnStackItem& it : stack_items) {
            for (int i = 0; i + 8 <= it.size; i += 8) {
                text << "    movq " << (it.src + i) << "(%rbx), %rax\n";
                text << "    movq %rax, " << (cursor + i) << "(%rsp)\n";
            }
            for (int i = (it.size / 8) * 8; i < it.size; ++i) {
                text << "    movb " << (it.src + i) << "(%rbx), %al\n";
                text << "    movb %al, " << (cursor + i) << "(%rsp)\n";
            }
            cursor += it.size;
        }
    }
    if (ret_mem) {
        text << "    movq 0(%rbx), %r11\n";
        text << "    movq 16(%r11), %rdi\n";
    }
    if (csig.is_extern) text << "    movl $" << xmm << ", %eax\n";
    text << "    call " << csig.c_name << (csig.is_extern ? "@PLT" : "") << "\n";
    if (total_bytes > 0) text << "    addq $" << (total_bytes + pad) << ", %rsp\n";
    if (has_ret) {
        if (ret_agg) {
            if (!ret_mem) {
                text << "    movq 0(%rbx), %rcx\n";
                text << "    movq 16(%rcx), %rcx\n";
                int int_idx = 0;
                int sse_idx = 0;
                for (const AbiPart& p : ret_parts) {
                    if (p.sse) {
                        text << "    movsd %xmm" << sse_idx << ", " << p.offset << "(%rcx)\n";
                        ++sse_idx;
                    } else if (int_idx == 0) {
                        text << "    movq %rax, " << p.offset << "(%rcx)\n";
                        ++int_idx;
                    } else {
                        text << "    movq %rdx, " << p.offset << "(%rcx)\n";
                        ++int_idx;
                    }
                }
            }
        } else {
            text << "    movq 0(%rbx), %rcx\n";
            text << "    movq 16(%rcx), %rcx\n";
            switch (rk) {
                case TypeKind::I8: case TypeKind::U8: case TypeKind::Bool:
                    text << "    movb %al, 0(%rcx)\n"; break;
                case TypeKind::I16: case TypeKind::U16:
                    text << "    movw %ax, 0(%rcx)\n"; break;
                case TypeKind::I32: case TypeKind::U32: case TypeKind::Char:
                    text << "    movl %eax, 0(%rcx)\n"; break;
                case TypeKind::F32:
                    text << "    movss %xmm0, 0(%rcx)\n"; break;
                case TypeKind::F64:
                    text << "    movsd %xmm0, 0(%rcx)\n"; break;
                case TypeKind::Str:
                    text << "    movq %rax, 0(%rcx)\n";
                    text << "    movq %rdx, 8(%rcx)\n"; break;
                default:
                    text << "    movq %rax, 0(%rcx)\n"; break;
            }
        }
    }
    text << "    movq %rbx, %rdi\n";
    text << "    call free@PLT\n";
    text << "    xorl %eax, %eax\n";
    text << "    addq $8, %rsp\n";
    if (target_os == NativeTargetOS::Windows) {
        for (int i = 6; i <= 15; ++i) {
            text << "    movdqu " << ((i - 6) * 16) << "(%rsp), %xmm" << i << "\n";
        }
        text << "    addq $160, %rsp\n";
        text << "    popq %rdi\n";
        text << "    popq %rsi\n";
    }
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";
    return true;
}

std::string elem_dtor_label(TypeId t) {
    return ".Lrime_elem_dtor_" + std::to_string(t);
}

// Collects container element types that need a destructor thunk, in stable order.
std::vector<TypeId> collect_elem_dtor_types(const MirProgram& mir, const SemanticInfo& sem) {
    std::vector<TypeId> out;
    auto add = [&](TypeId t) {
        if (!sem.has_elem_destructor(t)) return;
        for (TypeId e : out)
            if (e == t) return;
        out.push_back(t);
    };
    for (const MirFn& fn : mir.functions) {
        for (const MirBasicBlock& bb : fn.blocks) {
            if (!bb.alive) continue;
            for (const MirStmt& st : bb.stmts) {
                if (st.kind != MirStmtKind::Assign) continue;
                if (st.rhs.kind == MirRvalueKind::VecNew) {
                    add(st.rhs.elem_type);
                } else if (st.rhs.kind == MirRvalueKind::MapNew && st.rhs.type_id < sem.types.size()) {
                    add(sem.types[st.rhs.type_id].key_type);
                    add(sem.types[st.rhs.type_id].elem_type);
                }
            }
        }
    }
    std::sort(out.begin(), out.end());
    return out;
}

// Emits a per-type element destructor taking a pointer to the element slot in
// %rdi. Tail-jumps so the callee sees normal call stack alignment.
void emit_elem_dtor_thunks(std::ostringstream& text, const MirProgram& mir,
                           const SemanticInfo& sem, const std::vector<TypeId>& types,
                           SchedulerMode scheduler_mode) {
    for (TypeId t : types) {
        const auto& ti = sem.types[t];
        text << "    .p2align 4\n";
        text << elem_dtor_label(t) << ":\n";
        switch (ti.kind) {
            case TypeKind::String:
                text << "    movq (%rdi), %rdi\n    jmp .Lrime_string_free\n";
                break;
            case TypeKind::File:
                text << "    movq (%rdi), %rdi\n    jmp .Lrime_file_free\n";
                break;
            case TypeKind::TcpStream:
                if (mir.uses_sockets) text << "    movq (%rdi), %rdi\n    jmp .Lrime_tcp_free\n";
                else text << "    ret\n";
                break;
            case TypeKind::TcpListener:
                if (mir.uses_sockets) text << "    movq (%rdi), %rdi\n    jmp .Lrime_tcp_listener_free\n";
                else text << "    ret\n";
                break;
            case TypeKind::TlsStream:
                if (mir.uses_tls) text << "    movq (%rdi), %rdi\n    jmp .Lrime_tls_free\n";
                else text << "    ret\n";
                break;
            case TypeKind::UdpSocket:
                if (mir.uses_sockets) text << "    movq (%rdi), %rdi\n    jmp .Lrime_udp_free\n";
                else text << "    ret\n";
                break;
            case TypeKind::TlsListener:
                if (mir.uses_tls) text << "    movq (%rdi), %rdi\n    jmp .Lrime_tls_listener_free\n";
                else text << "    ret\n";
                break;
            case TypeKind::Vec:
                text << "    movq (%rdi), %rdi\n    jmp .Lrime_vec_free\n";
                break;
            case TypeKind::Map:
                text << "    movq (%rdi), %rdi\n    jmp .Lrime_map_free\n";
                break;
            case TypeKind::Channel:
                text << "    movq (%rdi), %rdi\n    jmp "
                     << (scheduler_mode != SchedulerMode::Pthread ? "rime_chan_free" : ".Lrime_chan_free")
                     << "\n";
                break;
            case TypeKind::AtomicI64:
                text << "    movq (%rdi), %rdi\n    jmp free@PLT\n";
                break;
            case TypeKind::Struct:
            case TypeKind::Enum: {
                uint32_t dfi = sem.lookup_drop(t);
                if (dfi != kInvalidId && dfi < sem.functions.size()) {
                    text << "    jmp " << sem.functions[dfi].c_name << "\n";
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
}

// Emits one Rime function as System V AMD64 assembly (GNU as, AT&T syntax).
// Values live in 8-byte stack slots (16 for `str`); %rax is the accumulator
// and %r10/%rcx are scratch. Correctness first: no register allocation yet.
class FnEmitter {
public:
    FnEmitter(const MirFn& fn, const SemanticInfo& sem,
              Layouts& layouts,
              std::ostringstream& text, std::ostringstream& rodata,
              std::map<std::string, std::string>& str_labels,
              size_t& str_counter, size_t& local_label,
              const std::map<const MirStmt*, uint32_t>& spawn_ids,
              const MirProgram& prog,
              NativeTargetOS target_os,
              SchedulerMode scheduler_mode = SchedulerMode::Pthread)
        : fn_(fn), sem_(sem), layouts_(layouts), text_(text),
          rodata_(rodata), str_labels_(str_labels), str_counter_(str_counter),
          local_label_(local_label), spawn_ids_(spawn_ids), prog_(prog),
          target_os_(target_os), sched_(scheduler_mode) {}

    bool ok() const { return ok_; }
    const std::string& error() const { return error_; }

    NativeDebugFn debug_entry() const {
        NativeDebugFn d;
        d.name = fn_.name;
        d.label = fn_.c_name;
        d.end_label = ".Lrime_fn_end_" + std::to_string(fn_.fn_idx);
        for (const MirLocal& loc : fn_.locals) {
            if (loc.name.empty() || loc.type_id == 0) continue;
            if (loc.is_conc_scope || loc.is_arena) continue;
            if (loc.id >= slot_.size() || slot_[loc.id] == 0) continue;
            d.locals.push_back({loc.name, loc.type_id, slot_[loc.id]});
        }
        return d;
    }

    void emit() {
        if (fn_.is_extern) return;
        compute_block_order();
        select_promotions();
        const int max_attempts = static_cast<int>(promoted_.size() + promoted_floats_.size());
        for (int attempt = 0;; ++attempt) {
            promo_conflict_local_ = -1;
            float_labels_.clear();
            last_loc_line_ = 0;
            last_loc_col_ = 0;
            const size_t text_mark = static_cast<size_t>(text_.tellp());
            const size_t rodata_mark = static_cast<size_t>(rodata_.tellp());
            const std::map<std::string, std::string> labels_mark = str_labels_;
            const size_t str_mark = str_counter_;
            const size_t label_mark = local_label_;
            allocate_slots();
            if (!ok_) return;
            emit_prologue();
            if (!ok_) return;
            for (BlockId bid : block_order_) {
                const MirBasicBlock& bb = fn_.blocks[bid];
                if (!bb.alive) continue;
                text_ << bb_label(bb.id) << ":\n";
                for (const MirStmt& st : bb.stmts) {
                    emit_source_loc(st.span);
                    emit_stmt(st);
                    if (!ok_) return;
                }
                emit_term(bb.term);
                if (!ok_) return;
            }
            text_ << ret_label() << ":\n";
            for (LocalId lid : promoted_) {
                const int ri = local_reg_[lid];
                if (ri < kCalleePromoted)
                    text_ << "    movq " << mem(save_slot_[ri]) << ", " << kPromRegs[ri] << "\n";
            }
            text_ << "    leave\n";
            text_ << "    ret\n";
            text_ << ".Lrime_fn_end_" << fn_.fn_idx << ":\n";
            if (promo_conflict_local_ < 0 || attempt >= max_attempts) {
                if (promo_conflict_local_ < 0) {
                    if (!promoted_floats_.empty() || has_caller_gp_promoted())
                        save_promotions_around_calls(text_mark);
                    optimize_function_text(text_mark);
                }
                return;
            }
            // A raw slot use hit a promoted local: roll the output back and
            // retry with that local demoted.
            std::string t = text_.str();
            t.resize(text_mark);
            text_.str(t);
            text_.seekp(0, std::ios::end);
            std::string r = rodata_.str();
            r.resize(rodata_mark);
            rodata_.str(r);
            rodata_.seekp(0, std::ios::end);
            str_labels_ = labels_mark;
            str_counter_ = str_mark;
            local_label_ = label_mark;
            demote(promo_conflict_local_);
        }
    }

private:
    std::vector<int> compute_loop_depth() const {
        const size_t nb = fn_.blocks.size();
        std::vector<int> loop_depth(nb, 0);
        std::vector<std::vector<BlockId>> succ(nb), pred(nb);
        for (const MirBasicBlock& bb : fn_.blocks) {
            if (!bb.alive) continue;
            auto add = [&](BlockId t) {
                if (t != kInvalidMirId && t < nb && fn_.blocks[t].alive) {
                    succ[bb.id].push_back(t);
                    pred[t].push_back(bb.id);
                }
            };
            add(bb.term.target);
            add(bb.term.else_target);
        }
        BlockId entry = (fn_.entry != kInvalidMirId && fn_.entry < nb &&
                          fn_.blocks[fn_.entry].alive)
                             ? fn_.entry
                             : kInvalidMirId;
        if (entry == kInvalidMirId) {
            for (const MirBasicBlock& bb : fn_.blocks) {
                if (bb.alive) {
                    entry = bb.id;
                    break;
                }
            }
        }
        if (entry == kInvalidMirId) return loop_depth;
        // Dominator sets by iterative intersection over alive blocks.
        std::vector<std::vector<bool>> dom(nb, std::vector<bool>(nb, false));
        for (const MirBasicBlock& bb : fn_.blocks) {
            if (!bb.alive) continue;
            if (bb.id == entry) {
                dom[bb.id][bb.id] = true;
            } else {
                for (const MirBasicBlock& o : fn_.blocks)
                    if (o.alive) dom[bb.id][o.id] = true;
            }
        }
        bool changed = true;
        while (changed) {
            changed = false;
            for (const MirBasicBlock& bb : fn_.blocks) {
                if (!bb.alive || bb.id == entry) continue;
                std::vector<bool> nd(nb, true);
                if (pred[bb.id].empty()) {
                    std::fill(nd.begin(), nd.end(), false);
                } else {
                    for (BlockId p : pred[bb.id]) {
                        for (size_t k = 0; k < nb; ++k)
                            nd[k] = nd[k] && dom[p][k];
                    }
                }
                nd[bb.id] = true;
                if (nd != dom[bb.id]) {
                    dom[bb.id] = nd;
                    changed = true;
                }
            }
        }
        // Natural loops: for each header, the union of every back edge's body
        // (blocks that reach a back-edge source without passing through the
        // header).
        std::map<BlockId, std::vector<BlockId>> back_edges;
        for (const MirBasicBlock& bb : fn_.blocks) {
            if (!bb.alive) continue;
            for (BlockId t : succ[bb.id])
                if (dom[bb.id][t]) back_edges[t].push_back(bb.id);
        }
        for (const auto& kv : back_edges) {
            const BlockId h = kv.first;
            std::vector<bool> body(nb, false);
            body[h] = true;
            std::vector<BlockId> stack;
            for (BlockId src : kv.second) {
                if (!body[src]) {
                    body[src] = true;
                    stack.push_back(src);
                }
            }
            while (!stack.empty()) {
                BlockId cur = stack.back();
                stack.pop_back();
                for (BlockId p : pred[cur]) {
                    if (!body[p]) {
                        body[p] = true;
                        stack.push_back(p);
                    }
                }
            }
            for (size_t b = 0; b < nb; ++b)
                if (body[b]) ++loop_depth[b];
        }
        return loop_depth;
    }

    // Orders blocks so each block is immediately followed by a successor when
    // possible. For a Branch, prefer the successor in the deeper loop (else
    // target on ties): emit_term emits the conditional jump to target followed
    // by an unconditional jump to else_target, so matching the hot path lets
    // the peephole drop the unconditional jump or the extra branch.
    void compute_block_order() {
        block_order_.clear();
        const size_t nb = fn_.blocks.size();
        const std::vector<int> loop_depth = compute_loop_depth();
        std::vector<bool> placed(nb, false);
        auto alive = [&](BlockId id) {
            return id != kInvalidMirId && id < nb && fn_.blocks[id].alive;
        };
        auto next_succ = [&](BlockId id) -> BlockId {
            const MirTerminator& t = fn_.blocks[id].term;
            switch (t.kind) {
                case MirTermKind::Goto:
                    if (alive(t.target) && !placed[t.target]) return t.target;
                    break;
                case MirTermKind::Branch: {
                    BlockId best = kInvalidMirId;
                    int best_depth = -1;
                    for (BlockId c : {t.else_target, t.target}) {
                        if (!alive(c) || placed[c]) continue;
                        const int d = c < loop_depth.size() ? loop_depth[c] : 0;
                        if (best == kInvalidMirId || d > best_depth) {
                            best = c;
                            best_depth = d;
                        }
                    }
                    return best;
                }
                case MirTermKind::Call:
                    if (alive(t.target) && !placed[t.target]) return t.target;
                    break;
                default:
                    break;
            }
            return kInvalidMirId;
        };
        BlockId start = alive(fn_.entry) ? fn_.entry : kInvalidMirId;
        if (start == kInvalidMirId) {
            for (size_t i = 0; i < nb; ++i) {
                if (fn_.blocks[i].alive) {
                    start = static_cast<BlockId>(i);
                    break;
                }
            }
        }
        while (start != kInvalidMirId) {
            BlockId cur = start;
            while (cur != kInvalidMirId && !placed[cur]) {
                placed[cur] = true;
                block_order_.push_back(cur);
                cur = next_succ(cur);
            }
            start = kInvalidMirId;
            for (size_t i = 0; i < nb; ++i) {
                if (fn_.blocks[i].alive && !placed[i]) {
                    start = static_cast<BlockId>(i);
                    break;
                }
            }
        }
    }
    TypeKind kind(TypeId t) const { return sem_.types[t].kind; }
    const std::string& type_name_of(TypeId t) const { return sem_.types[t].name; }
    std::string mem(int off) const {
        note_conflict(off);
        return std::to_string(off) + "(%rbp)";
    }
    // Records that a promoted local was reached through a raw stack-slot use;
    // the function is then re-emitted with that local demoted.
    void note_conflict(int off) const {
        auto it = promoted_slot_.find(off);
        if (it != promoted_slot_.end() && promo_conflict_local_ < 0)
            promo_conflict_local_ = it->second;
        auto fit = promoted_float_slot_.find(off);
        if (fit != promoted_float_slot_.end() && promo_conflict_local_ < 0)
            promo_conflict_local_ = fit->second;
    }
    // XMM registers and the caller-saved GP registers %r8/%r9 are clobbered by
    // calls, so promoted locals living in them are saved to frame slots before
    // every call in the function and restored after it. The function body is
    // already in text_, so rewrite its lines.
    bool has_caller_gp_promoted() const {
        for (LocalId lid : promoted_)
            if (local_reg_[lid] >= kCalleePromoted) return true;
        return false;
    }
    void save_promotions_around_calls(size_t text_mark) {
        const std::string full = text_.str();
        if (text_mark > full.size()) return;
        const std::string body = full.substr(text_mark);
        std::string out;
        out.reserve(body.size() + 512);
        size_t pos = 0;
        while (pos < body.size()) {
            size_t nl = body.find('\n', pos);
            std::string line = body.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
            const bool is_call = line.compare(0, 9, "    call ") == 0;
            if (is_call) {
                for (LocalId lid : promoted_) {
                    const int ri = local_reg_[lid];
                    if (ri >= kCalleePromoted)
                        out += "    movq " + std::string(kPromRegs[ri]) + ", " +
                               std::to_string(save_slot_[ri]) + "(%rbp)\n";
                }
                for (size_t i = 0; i < promoted_floats_.size(); ++i)
                    out += "    movsd " + std::string(kFloatPromRegs[i]) + ", " +
                           std::to_string(float_save_slot_[i]) + "(%rbp)\n";
            }
            out += line;
            if (nl != std::string::npos) out += '\n';
            if (is_call) {
                for (size_t i = 0; i < promoted_floats_.size(); ++i)
                    out += "    movsd " + std::to_string(float_save_slot_[i]) + "(%rbp), " +
                           std::string(kFloatPromRegs[i]) + "\n";
                for (LocalId lid : promoted_) {
                    const int ri = local_reg_[lid];
                    if (ri >= kCalleePromoted)
                        out += "    movq " + std::to_string(save_slot_[ri]) + "(%rbp), " +
                               std::string(kPromRegs[ri]) + "\n";
                }
            }
            if (nl == std::string::npos) break;
            pos = nl + 1;
        }
        text_.str(full.substr(0, text_mark) + out);
        text_.seekp(0, std::ios::end);
    }
    // Runs the text peephole and dead stack-store elimination on this
    // function's own emitted slice, so slot-use counts are per function.
    void optimize_function_text(size_t text_mark) {
        const std::string full = text_.str();
        if (text_mark > full.size()) return;
        std::string body = peephole_text(full.substr(text_mark), true);
        body = forward_stack_stores(body);
        body = eliminate_dead_stack_stores(body);
        body = peephole_text(body, true);
        text_.str(full.substr(0, text_mark) + body);
        text_.seekp(0, std::ios::end);
    }
    std::string bb_label(BlockId id) const {
        return ".L" + std::to_string(fn_.fn_idx) + "_" + std::to_string(id);
    }
    std::string ret_label() const { return ".Lret" + std::to_string(fn_.fn_idx); }
    bool fail(const std::string& msg) {
        ok_ = false;
        error_ = msg;
        return false;
    }

    static bool scalar_kind(TypeKind k) {
        return k == TypeKind::Unit || k == TypeKind::Str || is_integer(k);
    }

    static bool is_aggregate_kind(TypeKind k) {
        return k == TypeKind::Struct || k == TypeKind::Enum ||
               k == TypeKind::Option || k == TypeKind::Result;
    }

    // System V classification of small aggregates (<= 16 bytes): each eightbyte
    // is passed in a general-purpose register (INTEGER) or an xmm register (SSE).
    bool classify_aggregate(TypeId t, std::vector<AbiPart>& parts) {
        return classify_aggregate_abi(sem_, layouts_, t, parts);
    }

    bool is_memory_aggregate(TypeId t) {
        return is_memory_aggregate_abi(sem_, layouts_, t);
    }

    // Chooses the most-referenced promotable locals. Anything that later turns
    // out to be reachable through its stack slot is demoted and re-emitted.
    void select_promotions() {
        local_reg_.assign(fn_.locals.size(), -1);
        float_local_reg_.assign(fn_.locals.size(), -1);
        promoted_.clear();
        promoted_floats_.clear();
        if (prog_.debug_info) return;
        // Shared MIR analysis marks every local whose address is taken, including
        // spawn captures and inout call arguments, so promotion never aliases one.
        MirFnAnalysis fn_analysis = analyze_mir(fn_);
        // Natural loop nesting depth of each block: blocks in a CFG cycle have
        // depth >= 1 and nested loops get higher depth. Accesses in deeper
        // loops are weighted more when choosing promoted locals, because a
        // counter inside an inner loop executes far more often than a local
        // used once per outer iteration.
        std::vector<int> loop_depth = compute_loop_depth();
        auto block_weight = [&](BlockId id) -> int {
            int d = (id < loop_depth.size()) ? loop_depth[id] : 0;
            if (d > 4) d = 4;
            return 1 << d;
        };
        std::vector<int> cnt(fn_.locals.size(), 0);
        // Loop-depth weighted access count used to rank promotion candidates.
        std::vector<int> weighted(fn_.locals.size(), 0);
        // Number of distinct basic blocks each local is referenced in, and
        // whether it is referenced from a block inside a loop.
        std::vector<int> bb_cnt(fn_.locals.size(), 0);
        std::vector<bool> loop_use(fn_.locals.size(), false);
        // Separate read/write counts so single-use temporaries can be told
        // apart from loop-carried locals.
        std::vector<int> reads(fn_.locals.size(), 0);
        std::vector<int> writes(fn_.locals.size(), 0);
        // Deepest loop depth of any read/write. A local whose reads are all
        // deeper than its writes is loop-invariant: the inner loop reloads it
        // on every iteration, so promoting it removes a load per iteration.
        std::vector<int> read_depth(fn_.locals.size(), -1);
        std::vector<int> write_depth(fn_.locals.size(), -1);
        std::vector<BlockId> last_bb(fn_.locals.size(), kInvalidMirId);
        auto note_local = [&](LocalId lid, BlockId bb_id) {
            if (lid >= cnt.size()) return;
            ++cnt[lid];
            weighted[lid] += block_weight(bb_id);
            if (bb_id < loop_depth.size() && loop_depth[bb_id] > 0) loop_use[lid] = true;
            if (last_bb[lid] != bb_id) {
                last_bb[lid] = bb_id;
                ++bb_cnt[lid];
            }
        };
        auto note_depth = [&](BlockId bb_id) -> int {
            return (bb_id < loop_depth.size()) ? loop_depth[bb_id] : 0;
        };
        auto note_read = [&](LocalId lid, BlockId bb_id) {
            if (lid >= reads.size()) return;
            ++reads[lid];
            int d = note_depth(bb_id);
            if (d > read_depth[lid]) read_depth[lid] = d;
        };
        auto note_write = [&](LocalId lid, BlockId bb_id) {
            if (lid >= writes.size()) return;
            ++writes[lid];
            int d = note_depth(bb_id);
            if (d > write_depth[lid]) write_depth[lid] = d;
        };
        auto note_place = [&](const MirPlace& p, BlockId bb_id) {
            note_local(p.local, bb_id);
        };
        auto note_op = [&](const MirOperand& op, BlockId bb_id) {
            if (op.kind != MirOperandKind::Const && op.type_id != 0) {
                note_place(op.place, bb_id);
                note_read(op.place.local, bb_id);
            }
        };
        for (const MirBasicBlock& bb : fn_.blocks) {
            if (!bb.alive) continue;
            for (const MirStmt& st : bb.stmts) {
                switch (st.kind) {
                    case MirStmtKind::Assign:
                        note_place(st.lhs, bb.id);
                        note_write(st.lhs.local, bb.id);
                        break;
                    case MirStmtKind::CompoundAssign:
                        note_place(st.lhs, bb.id);
                        note_read(st.lhs.local, bb.id);
                        note_write(st.lhs.local, bb.id);
                        break;
                    case MirStmtKind::RegionWrite:
                        note_place(st.lhs, bb.id);
                        note_write(st.lhs.local, bb.id);
                        break;
                    default:
                        break;
                }
                note_op(st.rhs.a, bb.id);
                note_op(st.rhs.b, bb.id);
                note_op(st.rhs.c, bb.id);
                for (const MirFieldInit& fi : st.rhs.fields) note_op(fi.value, bb.id);
                note_op(st.op, bb.id);
                if (st.local != kInvalidMirId) {
                    note_local(st.local, bb.id);
                    note_read(st.local, bb.id);
                }
                if (st.spawn_scope_local != kInvalidMirId) {
                    note_local(st.spawn_scope_local, bb.id);
                    note_read(st.spawn_scope_local, bb.id);
                }
                if (st.spawn_dest != kInvalidMirId) {
                    note_local(st.spawn_dest, bb.id);
                    note_write(st.spawn_dest, bb.id);
                }
                for (const MirOperand& a : st.spawn_args) note_op(a, bb.id);
            }
            note_op(bb.term.cond, bb.id);
            note_op(bb.term.ret_val, bb.id);
            for (const MirOperand& a : bb.term.args) note_op(a, bb.id);
            if (bb.term.has_call_dest) {
                note_place(bb.term.call_dest, bb.id);
                note_write(bb.term.call_dest.local, bb.id);
            }
        }
        // Caller-saved %r8/%r9 are only safe as promoted registers when the
        // function's own parameters and every call it makes leave those two
        // argument registers untouched. They are saved around calls below.
        bool caller_gp_safe = true;
        {
            int gp = is_memory_aggregate(fn_.ret_type) ? 1 : 0;
            auto add_gp = [&](int n) {
                gp += n;
                if (gp > 4) caller_gp_safe = false;
            };
            for (LocalId lid : fn_.param_locals) {
                TypeKind k = kind(fn_.locals[lid].type_id);
                if (is_float(k)) continue;
                if (fn_.locals[lid].is_inout) {
                    add_gp(1);
                    continue;
                }
                if (k == TypeKind::Str) {
                    add_gp(2);
                    continue;
                }
                if (!is_integer(k) && k != TypeKind::Unit && !is_pointer_local_kind(k)) {
                    std::vector<AbiPart> parts;
                    if (classify_aggregate(fn_.locals[lid].type_id, parts)) {
                        int n = 0;
                        for (const AbiPart& part : parts) if (!part.sse) ++n;
                        add_gp(n);
                    } else if (!is_memory_aggregate(fn_.locals[lid].type_id)) {
                        add_gp(2);
                    }
                    continue;
                }
                add_gp(1);
            }
            for (const MirBasicBlock& bb : fn_.blocks) {
                if (!bb.alive || bb.term.kind != MirTermKind::Call) continue;
                const FnSig& sig = sem_.functions[bb.term.fn_idx];
                gp = is_memory_aggregate(sig.ret_type) ? 1 : 0;
                for (const MirOperand& arg : bb.term.args) {
                    TypeKind ak = kind(arg.type_id);
                    if (arg.kind == MirOperandKind::AddrOf) {
                        add_gp(1);
                    } else if (is_float(ak)) {
                        continue;
                    } else if (ak == TypeKind::Str) {
                        add_gp(2);
                    } else if (is_aggregate_kind(ak)) {
                        std::vector<AbiPart> parts;
                        if (classify_aggregate(arg.type_id, parts)) {
                            int n = 0;
                            for (const AbiPart& part : parts) if (!part.sse) ++n;
                            add_gp(n);
                        } else {
                            add_gp(2);
                        }
                    } else {
                        add_gp(1);
                    }
                }
            }
        }
        // Loop-weighted cost of the calls in this function. Caller-saved
        // promoted locals are saved and restored around every call, so they
        // only pay off when their accesses clearly outnumber that overhead.
        int call_weight = 0;
        {
            auto rvalue_calls = [&](MirRvalueKind rk) -> int {
                switch (rk) {
                    case MirRvalueKind::RegionAlloc:
                        return 2; // arena_alloc plus optional memcpy
                    case MirRvalueKind::StdinReadLine:
                    case MirRvalueKind::FileOpen:
                    case MirRvalueKind::FileReadLine:
                    case MirRvalueKind::ArgsGet:
                    case MirRvalueKind::ChanRecv:
                    case MirRvalueKind::VecGet:
                    case MirRvalueKind::VecPop:
                    case MirRvalueKind::TaskJoin:
                    case MirRvalueKind::ChanNew:
                    case MirRvalueKind::ChanSend:
                    case MirRvalueKind::AtomicNew:
                    case MirRvalueKind::StdinReadAll:
                    case MirRvalueKind::FileIsOpen:
                    case MirRvalueKind::FileReadAll:
                    case MirRvalueKind::FileWrite:
                    case MirRvalueKind::FileSeek:
                    case MirRvalueKind::FileTell:
                    case MirRvalueKind::StringNew:
                    case MirRvalueKind::StringFrom:
                    case MirRvalueKind::StringLen:
                    case MirRvalueKind::StringIsEmpty:
                    case MirRvalueKind::StringAsStr:
                    case MirRvalueKind::VecNew:
                    case MirRvalueKind::VecLen:
                    case MirRvalueKind::VecCapacity:
                    case MirRvalueKind::VecIsEmpty:
                    case MirRvalueKind::StrSlice:
                    case MirRvalueKind::StrFind:
                    case MirRvalueKind::StrRFind:
                    case MirRvalueKind::StrContains:
                    case MirRvalueKind::StrStartsWith:
                    case MirRvalueKind::StrEndsWith:
                    case MirRvalueKind::StrTrim:
                    case MirRvalueKind::StrParseI64:
                    case MirRvalueKind::StrToCStr:
                    case MirRvalueKind::CStrToStr:
                    case MirRvalueKind::ArgsIndex:
                    case MirRvalueKind::VecIndex:
                    case MirRvalueKind::VecSet:
                    case MirRvalueKind::VecAsSlice:
                    case MirRvalueKind::VecSlice:
                    case MirRvalueKind::SliceLen:
                    case MirRvalueKind::SliceIsEmpty:
                    case MirRvalueKind::SliceGet:
                    case MirRvalueKind::MapNew:
                    case MirRvalueKind::MapLen:
                    case MirRvalueKind::MapIsEmpty:
                    case MirRvalueKind::MapKeys:
                    case MirRvalueKind::MapGet:
                    case MirRvalueKind::MapContains:
                    case MirRvalueKind::MapRemove:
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
                    case MirRvalueKind::TlsConnect:
                    case MirRvalueKind::TlsConnectInsecure:
                    case MirRvalueKind::TlsIsOpen:
                    case MirRvalueKind::TlsSend:
                    case MirRvalueKind::TlsRecv:
                    case MirRvalueKind::TlsListen:
                    case MirRvalueKind::TlsListenerAccept:
                    case MirRvalueKind::TlsListenerPort:
                    case MirRvalueKind::TlsListenerIsOpen:
                        return 1;
                    default:
                        return 0;
                }
            };
            for (const MirBasicBlock& bb : fn_.blocks) {
                if (!bb.alive) continue;
                int calls = (bb.term.kind == MirTermKind::Call) ? 1 : 0;
                for (const MirStmt& st : bb.stmts) {
                    switch (st.kind) {
                        case MirStmtKind::Nop:
                        case MirStmtKind::CompoundAssign:
                        case MirStmtKind::RegionWrite:
                        case MirStmtKind::ScopeCancel:
                        case MirStmtKind::AtomicStore:
                            break;
                        case MirStmtKind::ScopeSpawn:
                            calls += 4; // scope_register, malloc, abort, pthread_create
                            break;
                        case MirStmtKind::Assign:
                            if (st.rhs.kind == MirRvalueKind::Binary &&
                                kind(st.rhs.a.type_id) == TypeKind::Str)
                                ++calls; // memcmp
                            else
                                calls += rvalue_calls(st.rhs.kind);
                            break;
                        default:
                            ++calls;
                            break;
                    }
                }
                if (calls > 0) call_weight += calls * block_weight(bb.id);
            }
        }
        for (int pick = 0; pick < kMaxPromoted; ++pick) {
            if (pick >= kCalleePromoted && !caller_gp_safe) break;
            LocalId best = kInvalidMirId;
            for (const MirLocal& loc : fn_.locals) {
                if (local_reg_[loc.id] != -1) continue;
                if (loc.is_inout || loc.is_arena || loc.is_conc_scope) continue;
                if (fn_analysis.address_taken.test(loc.id)) continue;
                TypeKind k = kind(loc.type_id);
                if (k != TypeKind::I64 && k != TypeKind::U64 &&
                    k != TypeKind::Isize && k != TypeKind::Usize) continue;
                // Promotion saves a load/store per access but costs a callee-saved
                // save/restore per call. Promote locals that span multiple basic
                // blocks, or that are referenced inside a loop; single-block,
                // non-loop temporaries are cheaper on the stack, where the
                // store/reload peephole already removes the load.
                if (cnt[loc.id] < 2) continue;
                if (bb_cnt[loc.id] < 2 && !loop_use[loc.id]) continue;
                // A local written once and read once is usually just a
                // temporary: promoting it burns a callee-saved register and
                // its save/restore for a single access pair. The exception is
                // a loop-invariant value (every read sits in a deeper loop than
                // every write), which is reloaded on each inner iteration.
                if (reads[loc.id] < 2 && writes[loc.id] < 2 &&
                    !(read_depth[loc.id] > write_depth[loc.id])) continue;
                // Parameters already arrive in argument registers; promoting
                // one adds a callee-saved save/restore, so require real reuse.
                if (loc.is_param && !loop_use[loc.id] &&
                    reads[loc.id] < 3 && writes[loc.id] < 2) continue;
                // Caller-saved registers need a save and restore per call, so
                // only pick them when weighted accesses clearly outweigh it.
                if (pick >= kCalleePromoted &&
                    weighted[loc.id] <= 2 * call_weight) continue;
                if (best == kInvalidMirId || weighted[loc.id] > weighted[best]) best = loc.id;
            }
            if (best == kInvalidMirId) break;
            local_reg_[best] = pick;
            promoted_.push_back(best);
        }
        // Float locals (f32/f64) are promoted into caller-saved xmm8-xmm15.
        // xmm2-xmm7 are also usable when no call in the function passes more
        // than two SSE arguments, so call argument setup never clobbers them
        // before the around-call save is inserted. Promoted float parameters
        // stay in xmm8-xmm15, which are not argument registers.
        bool extra_float_safe = true;
        for (const MirBasicBlock& bb : fn_.blocks) {
            if (!bb.alive || bb.term.kind != MirTermKind::Call) continue;
            int sse = 0;
            for (const MirOperand& arg : bb.term.args) {
                TypeKind ak = kind(arg.type_id);
                if (is_float(ak)) {
                    ++sse;
                } else if (is_aggregate_kind(ak)) {
                    std::vector<AbiPart> parts;
                    if (classify_aggregate(arg.type_id, parts)) {
                        for (const AbiPart& part : parts) if (part.sse) ++sse;
                    }
                }
            }
            if (sse > 2) {
                extra_float_safe = false;
                break;
            }
        }
        for (int pick = 0; pick < kMaxFloatPromoted; ++pick) {
            LocalId best = kInvalidMirId;
            for (const MirLocal& loc : fn_.locals) {
                if (float_local_reg_[loc.id] != -1) continue;
                if (loc.is_inout || loc.is_arena || loc.is_conc_scope) continue;
                if (fn_analysis.address_taken.test(loc.id)) continue;
                TypeKind k = kind(loc.type_id);
                if (k != TypeKind::F32 && k != TypeKind::F64) continue;
                if (cnt[loc.id] < 2) continue;
                if (bb_cnt[loc.id] < 2 && !loop_use[loc.id]) continue;
                // A local written once and read once is usually just a
                // temporary: promoting it burns a caller-saved register and its
                // store for a single access pair, matching the integer rule
                // above. Loop-invariant values (reads deeper than writes) are
                // still worth a register because the inner loop reloads them.
                if (reads[loc.id] < 2 && writes[loc.id] < 2 &&
                    !(read_depth[loc.id] > write_depth[loc.id])) continue;
                // Float parameters are saved/restored around every call, so
                // require the same real reuse as integer parameters.
                if (loc.is_param && !loop_use[loc.id] &&
                    reads[loc.id] < 3 && writes[loc.id] < 2) continue;
                if (pick >= 8) {
                    if (!extra_float_safe || loc.is_param) continue;
                    if (!loop_use[loc.id] && cnt[loc.id] < 3) continue;
                }
                if (best == kInvalidMirId || cnt[loc.id] > cnt[best]) best = loc.id;
            }
            if (best == kInvalidMirId) break;
            float_local_reg_[best] = pick;
            promoted_floats_.push_back(best);
        }
    }

    void demote(LocalId lid) {
        std::vector<LocalId> keep;
        for (LocalId p : promoted_) if (p != lid) keep.push_back(p);
        promoted_ = keep;
        local_reg_[lid] = -1;
        std::vector<LocalId> keep_f;
        for (LocalId p : promoted_floats_) if (p != lid) keep_f.push_back(p);
        promoted_floats_ = keep_f;
        float_local_reg_[lid] = -1;
        for (size_t i = 0; i < promoted_floats_.size(); ++i)
            float_local_reg_[promoted_floats_[i]] = static_cast<int>(i);
    }

    void allocate_slots() {
        slot_.assign(fn_.locals.size(), 0);
        int off = 0;
        for (const MirLocal& loc : fn_.locals) {
            TypeKind k = kind(loc.type_id);
            if (k == TypeKind::RegionRef || k == TypeKind::Task || k == TypeKind::Channel ||
                k == TypeKind::AtomicI64 || k == TypeKind::Args || k == TypeKind::File ||
                k == TypeKind::String || k == TypeKind::Vec || k == TypeKind::Slice ||
                k == TypeKind::Map || k == TypeKind::TcpStream ||
                k == TypeKind::TcpListener || k == TypeKind::TlsStream ||
                k == TypeKind::UdpSocket ||
                k == TypeKind::TlsListener ||
                (k == TypeKind::Error && (loc.is_arena || loc.is_conc_scope))) {
                // Region reference / arena handle / concurrency handle: a pointer
                // (or a rime_scope value for concurrent scopes).
            } else {
                switch (k) {
                    case TypeKind::RegionRef: case TypeKind::Task: case TypeKind::Channel:
                    case TypeKind::AtomicI64: case TypeKind::Args: case TypeKind::File:
                    case TypeKind::String: case TypeKind::TypeParam:
                    case TypeKind::Error:
                        fail("native backend: unsupported local type '" + type_name_of(loc.type_id) + "'");
                        return;
                    default:
                        break;
                }
            }
            int sz = static_cast<int>(layouts_.of(loc.type_id).size);
            if (k == TypeKind::Str) sz = 16;
            if (loc.is_conc_scope) sz = 32;
            sz = std::max(8, static_cast<int>(align_up(static_cast<uint32_t>(std::max(sz, 0)), 8)));
            off -= sz;
            slot_[loc.id] = off;
        }
        promoted_slot_.clear();
        for (LocalId lid : promoted_) promoted_slot_[slot_[lid]] = lid;
        promoted_float_slot_.clear();
        for (LocalId lid : promoted_floats_) promoted_float_slot_[slot_[lid]] = lid;
        if (is_memory_aggregate(fn_.ret_type)) {
            off -= 8;
            sret_slot_ = off;
        }
        // Call scratch: one 8-byte slot per staged argument (str takes two),
        // at least the 6 integer + 8 float register slots.
        size_t max_arg_slots = 14;
        for (const MirBasicBlock& bb : fn_.blocks) {
            if (!bb.alive) continue;
            if (bb.term.kind == MirTermKind::Call) {
                size_t slots = 0;
                for (const MirOperand& arg : bb.term.args) {
                    if (is_aggregate_kind(kind(arg.type_id)))
                        slots += std::max<size_t>(2, (layouts_.of(arg.type_id).size + 7) / 8);
                    else slots += (kind(arg.type_id) == TypeKind::Str) ? 2 : 1;
                }
                max_arg_slots = std::max(max_arg_slots, slots);
            }
            for (const MirStmt& st : bb.stmts) {
                if (st.kind == MirStmtKind::VecPush) {
                    max_arg_slots = std::max(max_arg_slots,
                        size_t(1) + scratch_slots_for_type(st.rhs.b.type_id));
                } else if (st.kind == MirStmtKind::MapInsert) {
                    const TypeId mt = st.rhs.a.type_id;
                    if (mt < sem_.types.size()) {
                        max_arg_slots = std::max(max_arg_slots,
                            size_t(1) + scratch_slots_for_type(sem_.types[mt].key_type) +
                            scratch_slots_for_type(sem_.types[mt].elem_type));
                    }
                } else if (st.kind == MirStmtKind::Assign) {
                    const MirRvalue& rv = st.rhs;
                    if (rv.kind == MirRvalueKind::ChanSend) {
                        max_arg_slots = std::max(max_arg_slots,
                            size_t(1) + scratch_slots_for_type(rv.b.type_id));
                    } else if (rv.kind == MirRvalueKind::VecSet) {
                        max_arg_slots = std::max(max_arg_slots,
                            size_t(2) + scratch_slots_for_type(rv.c.type_id));
                    } else if (rv.kind == MirRvalueKind::MapGet) {
                        if (rv.a.type_id < sem_.types.size())
                            max_arg_slots = std::max(max_arg_slots,
                                size_t(2) + scratch_slots_for_type(sem_.types[rv.a.type_id].key_type));
                    } else if (rv.kind == MirRvalueKind::MapContains ||
                               rv.kind == MirRvalueKind::MapRemove) {
                        if (rv.a.type_id < sem_.types.size())
                            max_arg_slots = std::max(max_arg_slots,
                                size_t(1) + scratch_slots_for_type(sem_.types[rv.a.type_id].key_type));
                    }
                }
            }
        }
        scratch_ = off - static_cast<int>(max_arg_slots * 8);
        off = scratch_;
        // Saved promotion registers live below every local and the call
        // scratch, so they can never alias a local slot.
        save_slot_.assign(kMaxPromoted, 0);
        for (LocalId lid : promoted_) {
            const int ri = local_reg_[lid];
            off -= 8;
            save_slot_[ri] = off;
        }
        float_save_slot_.assign(promoted_floats_.size(), 0);
        for (size_t i = 0; i < promoted_floats_.size(); ++i) {
            off -= 8;
            float_save_slot_[i] = off;
        }
        frame_ = ((-off) + 15) / 16 * 16;
    }

    void emit_prologue() {
        text_ << "    .p2align 4\n";
        text_ << fn_.c_name << ":\n";
        text_ << "    pushq %rbp\n";
        text_ << "    movq %rsp, %rbp\n";
        if (frame_ > 0) text_ << "    subq $" << frame_ << ", %rsp\n";
        for (LocalId lid : promoted_) {
            const int ri = local_reg_[lid];
            if (ri < kCalleePromoted)
                text_ << "    movq " << kPromRegs[ri] << ", " << mem(save_slot_[ri]) << "\n";
        }
        const bool sret = is_memory_aggregate(fn_.ret_type);
        size_t reg = 0;
        if (sret) {
            text_ << "    movq %rdi, " << mem(sret_slot_) << "\n";
            reg = 1;
        }
        size_t xreg = 0;
        size_t stack_idx = 0;
        for (LocalId lid : fn_.param_locals) {
            TypeKind k = kind(fn_.locals[lid].type_id);
            if (fn_.locals[lid].is_inout) {
                // Inout parameters arrive as a pointer (one integer register or stack slot).
                if (reg < 6) {
                    text_ << "    movq " << kArgRegs64[reg] << ", " << mem(slot_[lid]) << "\n";
                    ++reg;
                } else {
                    int soff = 16 + static_cast<int>(stack_idx) * 8;
                    text_ << "    movq " << soff << "(%rbp), %rax\n";
                    text_ << "    movq %rax, " << mem(slot_[lid]) << "\n";
                    ++stack_idx;
                }
                continue;
            }
            if (is_float(k)) {
                const char* sfx = (k == TypeKind::F32) ? "ss" : "sd";
                const int freg = float_local_reg_[lid];
                const std::string dst =
                    freg != -1 ? std::string(kFloatPromRegs[freg]) : mem(slot_[lid]);
                if (xreg < 8) {
                    text_ << "    mov" << sfx << " %xmm" << xreg << ", " << dst << "\n";
                    ++xreg;
                } else {
                    int soff = 16 + static_cast<int>(stack_idx) * 8;
                    if (freg != -1) {
                        text_ << "    mov" << sfx << " " << soff << "(%rbp), " << dst << "\n";
                    } else {
                        text_ << "    mov" << sfx << " " << soff << "(%rbp), %xmm0\n";
                        text_ << "    mov" << sfx << " %xmm0, " << dst << "\n";
                    }
                    ++stack_idx;
                }
                continue;
            }
            if (!is_integer(k) && k != TypeKind::Unit && k != TypeKind::Str &&
                !is_pointer_local_kind(k)) {
                TypeId ptid = fn_.locals[lid].type_id;
                std::vector<AbiPart> parts;
                const bool classified = classify_aggregate(ptid, parts);
                if (!classified && !is_memory_aggregate(ptid)) {
                    fail("native backend: unsupported aggregate parameter");
                    return;
                }
                int n_int = 0;
                int n_sse = 0;
                for (const AbiPart& part : parts) {
                    if (part.sse) ++n_sse;
                    else ++n_int;
                }
                const bool in_regs = classified &&
                                      reg + static_cast<size_t>(n_int) <= 6 &&
                                      xreg + static_cast<size_t>(n_sse) <= 8;
                if (!in_regs) {
                    // MEMORY class, or not enough argument registers left:
                    // the whole aggregate is passed on the stack, 8-byte aligned.
                    const int size = static_cast<int>(layouts_.of(ptid).size);
                    const int base = 16 + static_cast<int>(stack_idx) * 8;
                    text_ << "    leaq " << base << "(%rbp), %r11\n";
                    int i = 0;
                    for (; i + 8 <= size; i += 8) {
                        text_ << "    movq " << i << "(%r11), %rax\n";
                        text_ << "    movq %rax, " << mem(slot_[lid] + i) << "\n";
                    }
                    for (; i < size; ++i) {
                        text_ << "    movb " << i << "(%r11), %al\n";
                        text_ << "    movb %al, " << mem(slot_[lid] + i) << "\n";
                    }
                    stack_idx += static_cast<size_t>((size + 7) / 8);
                    continue;
                }
                for (const AbiPart& part : parts) {
                    const int dst = slot_[lid] + part.offset;
                    if (part.sse) {
                        text_ << "    movsd %xmm" << xreg << ", " << mem(dst) << "\n";
                        ++xreg;
                    } else {
                        text_ << "    movq " << kArgRegs64[reg] << ", " << mem(dst) << "\n";
                        ++reg;
                    }
                }
                continue;
            }
            if (k == TypeKind::Str) {
                const int halves[2] = {slot_[lid], slot_[lid] + 8};
                for (int h = 0; h < 2; ++h) {
                    if (reg < 6) {
                        text_ << "    movq " << kArgRegs64[reg] << ", " << mem(halves[h]) << "\n";
                        ++reg;
                    } else {
                        int soff = 16 + static_cast<int>(stack_idx) * 8;
                        text_ << "    movq " << soff << "(%rbp), %rax\n";
                        text_ << "    movq %rax, " << mem(halves[h]) << "\n";
                        ++stack_idx;
                    }
                }
                continue;
            }
            if (local_reg_[lid] != -1) {
                // Promoted scalar parameter: initialize its callee-saved register
                // directly instead of spilling it to the frame slot.
                const std::string preg = kPromRegs[local_reg_[lid]];
                if (reg < 6) {
                    text_ << "    movq " << kArgRegs64[reg] << ", " << preg << "\n";
                    ++reg;
                } else {
                    int soff = 16 + static_cast<int>(stack_idx) * 8;
                    text_ << "    movq " << soff << "(%rbp), " << preg << "\n";
                    ++stack_idx;
                }
                continue;
            }
            if (reg < 6) {
                switch (k) {
                    case TypeKind::I8: case TypeKind::I16: case TypeKind::I32:
                        text_ << "    movslq " << kArgRegs32[reg] << ", %rax\n";
                        text_ << "    movq %rax, " << mem(slot_[lid]) << "\n";
                        break;
                    case TypeKind::U8: case TypeKind::U16: case TypeKind::U32:
                    case TypeKind::Bool: case TypeKind::Char:
                        text_ << "    movl " << kArgRegs32[reg] << ", %eax\n";
                        text_ << "    movq %rax, " << mem(slot_[lid]) << "\n";
                        break;
                    default:
                        text_ << "    movq " << kArgRegs64[reg] << ", " << mem(slot_[lid]) << "\n";
                        break;
                }
                ++reg;
            } else {
                int soff = 16 + static_cast<int>(stack_idx) * 8;
                switch (k) {
                    case TypeKind::I8: case TypeKind::I16: case TypeKind::I32:
                        text_ << "    movslq " << soff << "(%rbp), %rax\n";
                        break;
                    case TypeKind::U8: case TypeKind::U16: case TypeKind::U32:
                    case TypeKind::Bool: case TypeKind::Char:
                        text_ << "    movl " << soff << "(%rbp), %eax\n";
                        break;
                    default:
                        text_ << "    movq " << soff << "(%rbp), %rax\n";
                        break;
                }
                text_ << "    movq %rax, " << mem(slot_[lid]) << "\n";
                ++stack_idx;
            }
        }
    }

    bool emit_stmt(const MirStmt& st) {
        switch (st.kind) {
            case MirStmtKind::Nop:
                return true;
            case MirStmtKind::Drop: {
                if (st.drop_fn_idx == kInvalidMirId || st.drop_fn_idx >= sem_.functions.size())
                    return true;
                text_ << "    leaq " << mem(slot_[st.local]) << ", %rdi\n";
                text_ << "    call " << sem_.functions[st.drop_fn_idx].c_name << "\n";
                return true;
            }
            case MirStmtKind::Assign: {
                if (st.rhs.kind == MirRvalueKind::Use &&
                    (st.rhs.a.kind == MirOperandKind::Copy || st.rhs.a.kind == MirOperandKind::Move)) {
                    int soff = 0; TypeId stype = 0; bool sptr = false;
                    if (!resolve_place(st.rhs.a.place, soff, stype, sptr)) return false;
                    TypeKind sk = kind(stype);
                    if (!is_integer(sk) && !is_float(sk) && sk != TypeKind::Unit && sk != TypeKind::Str) {
                        int doff = 0; TypeId dtype = 0; bool dptr = false;
                        if (!resolve_place(st.lhs, doff, dtype, dptr)) return false;
                        const int size = static_cast<int>(layouts_.of(stype).size);
                        int i = 0;
                        for (; i + 8 <= size; i += 8) {
                            text_ << "    movq " << mem_at(soff + i, sptr) << ", %rax\n";
                            text_ << "    movq %rax, " << mem_at(doff + i, dptr) << "\n";
                        }
                        for (; i < size; ++i) {
                            text_ << "    movb " << mem_at(soff + i, sptr) << ", %al\n";
                            text_ << "    movb %al, " << mem_at(doff + i, dptr) << "\n";
                        }
                        return true;
                    }
                }
                if (st.rhs.kind == MirRvalueKind::Use && st.rhs.a.kind == MirOperandKind::Const) {
                    const MirConst& c = st.rhs.a.constant;
                    if (c.kind == MirConstKind::OptionNone) {
                        int off = 0; TypeId t = 0; bool via_ptr = false;
                        if (!resolve_place(st.lhs, off, t, via_ptr)) return false;
                        zero_range(off, static_cast<int>(layouts_.of(t).size), via_ptr);
                        return true;
                    }
                    if (c.kind == MirConstKind::EnumUnitTag) {
                        int off = 0; TypeId t = 0; bool via_ptr = false;
                        if (!resolve_place(st.lhs, off, t, via_ptr)) return false;
                        text_ << "    movl $" << sem_.enums[c.enum_idx].variants[c.variant_idx].tag
                              << ", " << mem_at(off, via_ptr) << "\n";
                        return true;
                    }
                }
                if (st.rhs.kind == MirRvalueKind::EnumTag ||
                    st.rhs.kind == MirRvalueKind::OptionIsSome ||
                    st.rhs.kind == MirRvalueKind::ResultIsOk) {
                    int off = 0; TypeId t = 0; bool via_ptr = false;
                    if (!resolve_place(st.rhs.a.place, off, t, via_ptr)) return false;
                    if (st.rhs.kind == MirRvalueKind::EnumTag)
                        text_ << "    movl " << mem_at(off, via_ptr) << ", %eax\n";
                    else
                        text_ << "    movzbl " << mem_at(off, via_ptr) << ", %eax\n";
                    return store_lhs(st.lhs);
                }
                if (st.rhs.kind == MirRvalueKind::StructLit ||
                    st.rhs.kind == MirRvalueKind::VariantCtor ||
                    st.rhs.kind == MirRvalueKind::OptionSome ||
                    st.rhs.kind == MirRvalueKind::ResultOk ||
                    st.rhs.kind == MirRvalueKind::ResultErr)
                    return emit_aggregate_assign(st.lhs, st.rhs);
                if (st.rhs.kind == MirRvalueKind::ScopeNew) {
                    int off = 0; TypeId t = 0; bool via_ptr = false;
                    if (!resolve_place(st.lhs, off, t, via_ptr)) return false;
                    for (int i = 0; i < 32; i += 8)
                        text_ << "    movq $0, " << mem_at(off + i, via_ptr) << "\n";
                    return true;
                }
                if (st.rhs.kind == MirRvalueKind::StdinReadLine) {
                    int off = 0; TypeId t = 0; bool via_ptr = false;
                    if (!resolve_place(st.lhs, off, t, via_ptr)) return false;
                    const int size = static_cast<int>(layouts_.of(t).size);
                    const int voff = static_cast<int>(layouts_.option_value_offset(t));
                    if (via_ptr) {
                        text_ << "    movq %r11, " << mem(scratch_) << "\n";
                        zero_range(off, size, true);
                    } else {
                        zero_range(off, size, false);
                    }
                    if (via_ptr) {
                        text_ << "    movq " << mem(scratch_) << ", %r11\n";
                        text_ << "    leaq " << (off + voff) << "(%r11), %rdi\n";
                    } else {
                        text_ << "    leaq " << mem(off + voff) << ", %rdi\n";
                    }
                    text_ << "    call .Lrime_stdin_read_line\n";
                    if (via_ptr) {
                        text_ << "    movq " << mem(scratch_) << ", %r11\n";
                        text_ << "    movb %al, " << off << "(%r11)\n";
                    } else {
                        text_ << "    movb %al, " << mem(off) << "\n";
                    }
                    return true;
                }
                if (st.rhs.kind == MirRvalueKind::FileOpen) {
                    if (!eval_operand(st.rhs.a)) return false;
                    text_ << "    movq %rax, " << mem(scratch_ + 8) << "\n";
                    text_ << "    movq %rdx, " << mem(scratch_ + 16) << "\n";
                    if (!eval_operand(st.rhs.b)) return false;
                    text_ << "    movq %rdx, %rcx\n";
                    text_ << "    movq %rax, %rdx\n";
                    text_ << "    movq " << mem(scratch_ + 16) << ", %rsi\n";
                    text_ << "    movq " << mem(scratch_ + 8) << ", %rdi\n";
                    text_ << "    call .Lrime_file_open\n";
                    return store_lhs(st.lhs);
                }
                if (st.rhs.kind == MirRvalueKind::FileReadLine) {
                    int off = 0; TypeId t = 0; bool via_ptr = false;
                    if (!resolve_place(st.lhs, off, t, via_ptr)) return false;
                    const int size = static_cast<int>(layouts_.of(t).size);
                    const int voff = static_cast<int>(layouts_.option_value_offset(t));
                    if (via_ptr) {
                        text_ << "    movq %r11, " << mem(scratch_) << "\n";
                        zero_range(off, size, true);
                    } else {
                        zero_range(off, size, false);
                    }
                    if (!eval_operand(st.rhs.a)) return false;
                    text_ << "    movq %rax, %rdi\n";
                    if (via_ptr) {
                        text_ << "    movq " << mem(scratch_) << ", %r11\n";
                        text_ << "    leaq " << (off + voff) << "(%r11), %rsi\n";
                    } else {
                        text_ << "    leaq " << mem(off + voff) << ", %rsi\n";
                    }
                    text_ << "    call .Lrime_file_read_line\n";
                    if (via_ptr) {
                        text_ << "    movq " << mem(scratch_) << ", %r11\n";
                        text_ << "    movb %al, " << off << "(%r11)\n";
                    } else {
                        text_ << "    movb %al, " << mem(off) << "\n";
                    }
                    return true;
                }
                if (st.rhs.kind == MirRvalueKind::ArgsGet) {
                    int off = 0; TypeId t = 0; bool via_ptr = false;
                    if (!resolve_place(st.lhs, off, t, via_ptr)) return false;
                    const int size = static_cast<int>(layouts_.of(t).size);
                    const int voff = static_cast<int>(layouts_.option_value_offset(t));
                    if (via_ptr) {
                        text_ << "    movq %r11, " << mem(scratch_) << "\n";
                        zero_range(off, size, true);
                    } else {
                        zero_range(off, size, false);
                    }
                    if (!eval_operand(st.rhs.a)) return false;
                    text_ << "    movq %rax, " << mem(scratch_ + 8) << "\n";
                    if (!eval_operand(st.rhs.b)) return false;
                    text_ << "    movq %rax, %rsi\n";
                    text_ << "    movq " << mem(scratch_ + 8) << ", %rdi\n";
                    if (via_ptr) {
                        text_ << "    movq " << mem(scratch_) << ", %r11\n";
                        text_ << "    leaq " << (off + voff) << "(%r11), %rdx\n";
                    } else {
                        text_ << "    leaq " << mem(off + voff) << ", %rdx\n";
                    }
                    text_ << "    call .Lrime_args_get\n";
                    if (via_ptr) {
                        text_ << "    movq " << mem(scratch_) << ", %r11\n";
                        text_ << "    movb %al, " << off << "(%r11)\n";
                    } else {
                        text_ << "    movb %al, " << mem(off) << "\n";
                    }
                    return true;
                }
                if (st.rhs.kind == MirRvalueKind::ChanRecv) {
                    int off = 0; TypeId t = 0; bool via_ptr = false;
                    if (!resolve_place(st.lhs, off, t, via_ptr)) return false;
                    const int size = static_cast<int>(layouts_.of(t).size);
                    const int voff = static_cast<int>(layouts_.option_value_offset(t));
                    if (via_ptr) {
                        text_ << "    movq %r11, " << mem(scratch_) << "\n";
                        zero_range(off, size, true);
                    } else {
                        zero_range(off, size, false);
                    }
                    if (!eval_operand(st.rhs.a)) return false;
                    text_ << "    movq %rax, %rdi\n";
                    if (via_ptr) {
                        text_ << "    movq " << mem(scratch_) << ", %r11\n";
                        text_ << "    leaq " << (off + voff) << "(%r11), %rsi\n";
                    } else {
                        text_ << "    leaq " << mem(off + voff) << ", %rsi\n";
                    }
                    text_ << "    call " << (sched_ != SchedulerMode::Pthread ? "rime_chan_recv@PLT" : ".Lrime_chan_recv") << "\n";
                    if (via_ptr) {
                        text_ << "    movq " << mem(scratch_) << ", %r11\n";
                        text_ << "    movb %al, " << off << "(%r11)\n";
                    } else {
                        text_ << "    movb %al, " << mem(off) << "\n";
                    }
                    return true;
                }
                if (st.rhs.kind == MirRvalueKind::VecGet || st.rhs.kind == MirRvalueKind::VecPop ||
                    st.rhs.kind == MirRvalueKind::SliceGet) {
                    int off = 0; TypeId t = 0; bool via_ptr = false;
                    if (!resolve_place(st.lhs, off, t, via_ptr)) return false;
                    const int size = static_cast<int>(layouts_.of(t).size);
                    const int voff = static_cast<int>(layouts_.option_value_offset(t));
                    if (via_ptr) {
                        text_ << "    movq %r11, " << mem(scratch_ + 24) << "\n";
                        zero_range(off, size, true);
                    } else {
                        zero_range(off, size, false);
                    }
                    if (!eval_operand(st.rhs.a)) return false;
                    text_ << "    movq %rax, " << mem(scratch_) << "\n";
                    if (st.rhs.kind == MirRvalueKind::VecGet || st.rhs.kind == MirRvalueKind::SliceGet) {
                        if (!eval_operand(st.rhs.b)) return false;
                        text_ << "    movq %rax, %rsi\n";
                        text_ << "    movq " << mem(scratch_) << ", %rdi\n";
                        if (via_ptr) {
                            text_ << "    movq " << mem(scratch_ + 24) << ", %r11\n";
                            text_ << "    leaq " << (off + voff) << "(%r11), %rdx\n";
                        } else {
                            text_ << "    leaq " << mem(off + voff) << ", %rdx\n";
                        }
                        text_ << "    call "
                              << (st.rhs.kind == MirRvalueKind::SliceGet ? ".Lrime_slice_get"
                                                                         : ".Lrime_vec_get")
                              << "\n";
                    } else {
                        if (via_ptr) {
                            text_ << "    movq " << mem(scratch_ + 24) << ", %r11\n";
                            text_ << "    leaq " << (off + voff) << "(%r11), %rsi\n";
                        } else {
                            text_ << "    leaq " << mem(off + voff) << ", %rsi\n";
                        }
                        text_ << "    movq " << mem(scratch_) << ", %rdi\n";
                        text_ << "    call .Lrime_vec_pop\n";
                    }
                    if (via_ptr) {
                        text_ << "    movq " << mem(scratch_ + 24) << ", %r11\n";
                        text_ << "    movb %al, " << off << "(%r11)\n";
                    } else {
                        text_ << "    movb %al, " << mem(off) << "\n";
                    }
                    return true;
                }
                if (st.rhs.kind == MirRvalueKind::StrFind ||
                    st.rhs.kind == MirRvalueKind::StrRFind ||
                    st.rhs.kind == MirRvalueKind::StrParseI64) {
                    const bool is_parse = st.rhs.kind == MirRvalueKind::StrParseI64;
                    int off = 0; TypeId t = 0; bool via_ptr = false;
                    if (!resolve_place(st.lhs, off, t, via_ptr)) return false;
                    const int size = static_cast<int>(layouts_.of(t).size);
                    const int voff = static_cast<int>(layouts_.option_value_offset(t));
                    if (via_ptr) {
                        text_ << "    movq %r11, " << mem(scratch_) << "\n";
                        zero_range(off, size, true);
                    } else {
                        zero_range(off, size, false);
                    }
                    if (!eval_operand(st.rhs.a)) return false;
                    text_ << "    movq %rax, " << mem(scratch_ + 8) << "\n";
                    text_ << "    movq %rdx, " << mem(scratch_ + 16) << "\n";
                    if (!is_parse) {
                        if (!eval_operand(st.rhs.b)) return false;
                        text_ << "    movq %rdx, %rcx\n";
                        text_ << "    movq %rax, %rdx\n";
                    }
                    text_ << "    movq " << mem(scratch_ + 16) << ", %rsi\n";
                    text_ << "    movq " << mem(scratch_ + 8) << ", %rdi\n";
                    const char* out_reg = is_parse ? "%rdx" : "%r8";
                    if (via_ptr) {
                        text_ << "    movq " << mem(scratch_) << ", %r11\n";
                        text_ << "    leaq " << (off + voff) << "(%r11), " << out_reg << "\n";
                    } else {
                        text_ << "    leaq " << mem(off + voff) << ", " << out_reg << "\n";
                    }
                    const char* helper =
                        is_parse ? ".Lrime_str_parse_i64"
                                 : (st.rhs.kind == MirRvalueKind::StrRFind ? ".Lrime_str_rfind"
                                                                            : ".Lrime_str_find");
                    text_ << "    call " << helper << "\n";
                    if (via_ptr) {
                        text_ << "    movq " << mem(scratch_) << ", %r11\n";
                        text_ << "    movb %al, " << off << "(%r11)\n";
                    } else {
                        text_ << "    movb %al, " << mem(off) << "\n";
                    }
                    return true;
                }
                if (st.rhs.kind == MirRvalueKind::TaskJoin &&
                    is_aggregate_kind(kind(st.rhs.type_id))) {
                    if (!eval_operand(st.rhs.a)) return false;
                    text_ << "    movq %rax, %rdi\n";
                    text_ << "    call " << (sched_ != SchedulerMode::Pthread ? "rime_task_join@PLT" : ".Lrime_task_join") << "\n";
                    text_ << "    movq %rax, %r10\n";
                    int off = 0; TypeId t = 0; bool via_ptr = false;
                    if (!resolve_place(st.lhs, off, t, via_ptr)) return false;
                    const int size = static_cast<int>(layouts_.of(st.rhs.type_id).size);
                    int i = 0;
                    for (; i + 8 <= size; i += 8) {
                        text_ << "    movq " << i << "(%r10), %rax\n";
                        text_ << "    movq %rax, " << mem_at(off + i, via_ptr) << "\n";
                    }
                    for (; i < size; ++i) {
                        text_ << "    movb " << i << "(%r10), %al\n";
                        text_ << "    movb %al, " << mem_at(off + i, via_ptr) << "\n";
                    }
                    return true;
                }
                if (st.rhs.kind == MirRvalueKind::VecIndex &&
                    is_aggregate_kind(kind(st.rhs.type_id))) {
                    if (!eval_operand(st.rhs.a)) return false;
                    text_ << "    movq %rax, " << mem(scratch_) << "\n";
                    if (!eval_operand(st.rhs.b)) return false;
                    text_ << "    movq %rax, %rsi\n";
                    text_ << "    movq " << mem(scratch_) << ", %rdi\n";
                    text_ << "    call .Lrime_vec_index\n";
                    text_ << "    movq %rax, %r10\n";
                    int off = 0; TypeId t = 0; bool via_ptr = false;
                    if (!resolve_place(st.lhs, off, t, via_ptr)) return false;
                    const int size = static_cast<int>(layouts_.of(st.rhs.type_id).size);
                    int i = 0;
                    for (; i + 8 <= size; i += 8) {
                        text_ << "    movq " << i << "(%r10), %rax\n";
                        text_ << "    movq %rax, " << mem_at(off + i, via_ptr) << "\n";
                    }
                    for (; i < size; ++i) {
                        text_ << "    movb " << i << "(%r10), %al\n";
                        text_ << "    movb %al, " << mem_at(off + i, via_ptr) << "\n";
                    }
                    return true;
                }
                if (st.rhs.kind == MirRvalueKind::MapGet) {
                    const TypeId mt = st.rhs.a.type_id;
                    if (mt >= sem_.types.size()) return fail("native backend: invalid map type");
                    const TypeId kt = sem_.types[mt].key_type;
                    const int saved_off = 8 + static_cast<int>(scratch_slots_for_type(kt)) * 8;
                    int off = 0; TypeId t = 0; bool via_ptr = false;
                    if (!resolve_place(st.lhs, off, t, via_ptr)) return false;
                    const int size = static_cast<int>(layouts_.of(t).size);
                    const int voff = static_cast<int>(layouts_.option_value_offset(t));
                    if (via_ptr) {
                        text_ << "    movq %r11, " << mem(scratch_ + saved_off) << "\n";
                        zero_range(off, size, true);
                    } else {
                        zero_range(off, size, false);
                    }
                    if (!eval_operand(st.rhs.a)) return false;
                    text_ << "    movq %rax, " << mem(scratch_) << "\n";
                    if (!emit_value_into(kt, scratch_ + 8, false, st.rhs.b)) return false;
                    text_ << "    movq " << mem(scratch_) << ", %rdi\n";
                    text_ << "    leaq " << mem(scratch_ + 8) << ", %rsi\n";
                    if (via_ptr) {
                        text_ << "    movq " << mem(scratch_ + saved_off) << ", %r11\n";
                        text_ << "    leaq " << (off + voff) << "(%r11), %rdx\n";
                    } else {
                        text_ << "    leaq " << mem(off + voff) << ", %rdx\n";
                    }
                    text_ << "    call .Lrime_map_get\n";
                    if (via_ptr) {
                        text_ << "    movq " << mem(scratch_ + saved_off) << ", %r11\n";
                        text_ << "    movb %al, " << off << "(%r11)\n";
                    } else {
                        text_ << "    movb %al, " << mem(off) << "\n";
                    }
                    return true;
                }
                if (st.rhs.kind == MirRvalueKind::TcpRecv ||
                    st.rhs.kind == MirRvalueKind::TlsRecv ||
                    st.rhs.kind == MirRvalueKind::UdpRecv) {
                    int off = 0; TypeId t = 0; bool via_ptr = false;
                    if (!resolve_place(st.lhs, off, t, via_ptr)) return false;
                    const int size = static_cast<int>(layouts_.of(t).size);
                    const int voff = static_cast<int>(layouts_.option_value_offset(t));
                    if (via_ptr) {
                        text_ << "    movq %r11, " << mem(scratch_ + 24) << "\n";
                        zero_range(off, size, true);
                    } else {
                        zero_range(off, size, false);
                    }
                    if (!eval_operand(st.rhs.a)) return false;
                    text_ << "    movq %rax, " << mem(scratch_) << "\n";
                    if (!eval_operand(st.rhs.b)) return false;
                    text_ << "    movq %rax, %rsi\n";
                    text_ << "    movq " << mem(scratch_) << ", %rdi\n";
                    if (via_ptr) {
                        text_ << "    movq " << mem(scratch_ + 24) << ", %r11\n";
                        text_ << "    leaq " << (off + voff) << "(%r11), %rdx\n";
                    } else {
                        text_ << "    leaq " << mem(off + voff) << ", %rdx\n";
                    }
                    text_ << "    call "
                          << (st.rhs.kind == MirRvalueKind::TcpRecv ? ".Lrime_tcp_recv"
                                                               : (st.rhs.kind == MirRvalueKind::TlsRecv ? ".Lrime_tls_recv"
                                                                                                         : ".Lrime_udp_recv"))
                          << "\n";
                    if (via_ptr) {
                        text_ << "    movq " << mem(scratch_ + 24) << ", %r11\n";
                        text_ << "    movb %al, " << off << "(%r11)\n";
                    } else {
                        text_ << "    movb %al, " << mem(off) << "\n";
                    }
                    return true;
                }
                if (st.rhs.kind == MirRvalueKind::RegionRead &&
                    is_aggregate_kind(kind(st.rhs.type_id))) {
                    if (!emit_addr_of_reg(st.lhs, "%r10")) return false;
                    if (!load_pointer_reg(st.rhs.a, "%r11")) return false;
                    const int size = static_cast<int>(layouts_.of(st.rhs.type_id).size);
                    int i = 0;
                    for (; i + 8 <= size; i += 8) {
                        text_ << "    movq " << i << "(%r11), %rax\n";
                        text_ << "    movq %rax, " << i << "(%r10)\n";
                    }
                    for (; i < size; ++i) {
                        text_ << "    movb " << i << "(%r11), %al\n";
                        text_ << "    movb %al, " << i << "(%r10)\n";
                    }
                    return true;
                }
                if (!emit_rvalue(st.rhs)) return false;
                return store_lhs(st.lhs);
            }
            case MirStmtKind::CompoundAssign: {
                if (!load_place(st.lhs)) return false;
                BinOp op = st.compound_op;
                switch (op) {
                    case BinOp::AddAssign: op = BinOp::Add; break;
                    case BinOp::SubAssign: op = BinOp::Sub; break;
                    case BinOp::MulAssign: op = BinOp::Mul; break;
                    case BinOp::DivAssign: op = BinOp::Div; break;
                    case BinOp::ModAssign: op = BinOp::Mod; break;
                    default: break;
                }
                // Constant integer right operand: use the immediate form on %rax.
                if (!is_float(kind(st.op.type_id)) && st.op.kind == MirOperandKind::Const &&
                    (st.op.constant.kind == MirConstKind::Int ||
                     st.op.constant.kind == MirConstKind::Char) &&
                    emit_binop_imm(op, st.op.constant.int_val, kind(st.op.type_id)))
                    return store_lhs(st.lhs);
                if (is_float(kind(st.op.type_id))) text_ << "    movaps %xmm0, %xmm1\n";
                else text_ << "    movq %rax, %r10\n";
                if (!eval_operand(st.op)) return false;
                if (!emit_binop(op, kind(st.op.type_id))) return false;
                return store_lhs(st.lhs);
            }
            case MirStmtKind::Print:
                return emit_print(st);
            case MirStmtKind::RegionWrite: {
                const TypeKind vk = kind(st.rhs.b.type_id);
                const int size = (vk == TypeKind::Str) ? 16
                    : static_cast<int>(layouts_.of(st.rhs.b.type_id).size);
                if (is_aggregate_kind(vk)) {
                    if (!load_pointer_reg(st.rhs.a, "%r11")) return false;
                    if (st.rhs.b.kind == MirOperandKind::Const) {
                        const MirConst& c = st.rhs.b.constant;
                        if (c.kind == MirConstKind::OptionNone) {
                            zero_range(0, size, true);
                            return true;
                        }
                        if (c.kind == MirConstKind::EnumUnitTag) {
                            zero_range(0, size, true);
                            text_ << "    movl $" << sem_.enums[c.enum_idx].variants[c.variant_idx].tag
                                  << ", 0(%r11)\n";
                            return true;
                        }
                        return fail("native backend: unsupported region write operand");
                    }
                    if (!emit_addr_of_reg(st.rhs.b.place, "%r10")) return false;
                    int i = 0;
                    for (; i + 8 <= size; i += 8) {
                        text_ << "    movq " << i << "(%r10), %rax\n";
                        text_ << "    movq %rax, " << i << "(%r11)\n";
                    }
                    for (; i < size; ++i) {
                        text_ << "    movb " << i << "(%r10), %al\n";
                        text_ << "    movb %al, " << i << "(%r11)\n";
                    }
                    return true;
                }
                if (!eval_operand(st.rhs.b)) return false;
                store_value_at(scratch_, false, vk);
                if (!load_pointer_reg(st.rhs.a, "%r11")) return false;
                int i = 0;
                for (; i + 8 <= size; i += 8) {
                    text_ << "    movq " << mem(scratch_ + i) << ", %rax\n";
                    text_ << "    movq %rax, " << i << "(%r11)\n";
                }
                for (; i < size; ++i) {
                    text_ << "    movb " << mem(scratch_ + i) << ", %al\n";
                    text_ << "    movb %al, " << i << "(%r11)\n";
                }
                return true;
            }
            case MirStmtKind::RegionFree:
                text_ << "    leaq " << mem(slot_[st.local]) << ", %rdi\n";
                text_ << "    call .Lrime_arena_free\n";
                return true;
            case MirStmtKind::ScopeSpawn: {
                auto it = spawn_ids_.find(&st);
                if (it == spawn_ids_.end())
                    return fail("native backend: missing spawn site id");
                const uint32_t sid = it->second;
                const FnSig& csig = sem_.functions[st.spawn_fn_idx];
                const bool has_ret = csig.ret_type != sem_.unit_type() && csig.ret_type != kInvalidId;
                int ret_size = 0;
                if (has_ret) {
                    ret_size = static_cast<int>(layouts_.of(csig.ret_type).size);
                    if (is_aggregate_kind(kind(csig.ret_type)))
                        ret_size = std::max(8, static_cast<int>(align_up(
                            static_cast<uint32_t>(std::max(ret_size, 1)), 8)));
                }
                int arg_total = 8;
                for (const MirOperand& arg : st.spawn_args)
                    arg_total += spawn_arg_bytes(sem_, layouts_, arg);
                const std::string l_alloc = ".Lspawn_alloc_" + std::to_string(sid) + "_" + std::to_string(local_label_++);
                const std::string l_ok = ".Lspawn_ok_" + std::to_string(sid) + "_" + std::to_string(local_label_++);
                text_ << "    leaq " << mem(slot_[st.spawn_scope_local]) << ", %rdi\n";
                text_ << "    movq $" << ret_size << ", %rsi\n";
                text_ << "    call " << (sched_ != SchedulerMode::Pthread ? "rime_scope_register@PLT" : ".Lrime_scope_register") << "\n";
                text_ << "    movq %rax, " << mem(scratch_) << "\n";
                text_ << "    movq $" << arg_total << ", %rdi\n";
                text_ << "    call malloc@PLT\n";
                text_ << "    testq %rax, %rax\n";
                text_ << "    jne " << l_alloc << "\n";
                text_ << "    call abort@PLT\n";
                text_ << l_alloc << ":\n";
                text_ << "    movq %rax, " << mem(scratch_ + 8) << "\n";
                text_ << "    movq " << mem(scratch_) << ", %rcx\n";
                text_ << "    movq %rcx, 0(%rax)\n";
                int arg_off = 8;
                for (const MirOperand& arg : st.spawn_args) {
                    const TypeKind ak = kind(arg.type_id);
                    const int bytes = spawn_arg_bytes(sem_, layouts_, arg);
                    if (arg.kind == MirOperandKind::AddrOf) {
                        if (!emit_addr_of(arg.place)) return false;
                        text_ << "    movq %rax, " << mem(scratch_ + 16) << "\n";
                    } else if (ak == TypeKind::Str) {
                        if (!eval_operand(arg)) return false;
                        text_ << "    movq " << mem(scratch_ + 8) << ", %rcx\n";
                        text_ << "    movq %rax, " << arg_off << "(%rcx)\n";
                        text_ << "    movq %rdx, " << (arg_off + 8) << "(%rcx)\n";
                        arg_off += bytes;
                        continue;
                    } else if (is_float(ak)) {
                        if (!eval_operand(arg)) return false;
                        text_ << "    movq " << mem(scratch_ + 8) << ", %rcx\n";
                        text_ << "    mov" << (ak == TypeKind::F32 ? "ss" : "sd") << " %xmm0, "
                              << arg_off << "(%rcx)\n";
                        arg_off += bytes;
                        continue;
                    } else if (is_aggregate_kind(ak)) {
                        const int size = static_cast<int>(layouts_.of(arg.type_id).size);
                        text_ << "    movq " << mem(scratch_ + 8) << ", %r10\n";
                        for (int i = 0; i + 8 <= bytes; i += 8)
                            text_ << "    movq $0, " << (arg_off + i) << "(%r10)\n";
                        for (int i = (bytes / 8) * 8; i < bytes; ++i)
                            text_ << "    movb $0, " << (arg_off + i) << "(%r10)\n";
                        if (arg.kind == MirOperandKind::Const &&
                            (arg.constant.kind == MirConstKind::EnumUnitTag ||
                             arg.constant.kind == MirConstKind::OptionNone)) {
                            if (arg.constant.kind == MirConstKind::EnumUnitTag) {
                                const int64_t tag = sem_.enums[arg.constant.enum_idx]
                                                         .variants[arg.constant.variant_idx].tag;
                                text_ << "    movl $" << tag << ", " << arg_off << "(%r10)\n";
                            }
                        } else if (arg.kind == MirOperandKind::Copy ||
                                   arg.kind == MirOperandKind::Move) {
                            int soff = 0;
                            TypeId stype = 0;
                            bool sptr = false;
                            if (!resolve_place(arg.place, soff, stype, sptr)) return false;
                            int i = 0;
                            for (; i + 8 <= size; i += 8) {
                                text_ << "    movq " << mem_at(soff + i, sptr) << ", %rax\n";
                                text_ << "    movq %rax, " << (arg_off + i) << "(%r10)\n";
                            }
                            for (; i < size; ++i) {
                                text_ << "    movb " << mem_at(soff + i, sptr) << ", %al\n";
                                text_ << "    movb %al, " << (arg_off + i) << "(%r10)\n";
                            }
                        } else {
                            return fail("native backend: unsupported aggregate spawn argument");
                        }
                        arg_off += bytes;
                        continue;
                    } else {
                        if (!eval_operand(arg)) return false;
                        text_ << "    movq %rax, " << mem(scratch_ + 16) << "\n";
                    }
                    text_ << "    movq " << mem(scratch_ + 8) << ", %rcx\n";
                    text_ << "    movq " << mem(scratch_ + 16) << ", %rax\n";
                    text_ << "    movq %rax, " << arg_off << "(%rcx)\n";
                    arg_off += bytes;
                }
                if (sched_ != SchedulerMode::Pthread) {
                    text_ << "    movq " << mem(scratch_) << ", %rdi\n";
                    text_ << "    leaq .Lrime_spawn_fn_" << sid << "(%rip), %rsi\n";
                    text_ << "    movq " << mem(scratch_ + 8) << ", %rdx\n";
                    text_ << "    call " << (st.spawn_lazy ? "rime_scope_defer@PLT" : "rime_sched_start@PLT") << "\n";
                    text_ << "    movq " << mem(scratch_) << ", %rax\n";
                } else if (st.spawn_lazy) {
                    text_ << "    movq " << mem(scratch_) << ", %rax\n";
                    text_ << "    leaq .Lrime_spawn_fn_" << sid << "(%rip), %rcx\n";
                    text_ << "    movq %rcx, 24(%rax)\n";
                    text_ << "    movq " << mem(scratch_ + 8) << ", %rcx\n";
                    text_ << "    movq %rcx, 32(%rax)\n";
                } else {
                    text_ << "    movq " << mem(scratch_) << ", %rdi\n";
                    text_ << "    xorl %esi, %esi\n";
                    text_ << "    leaq .Lrime_spawn_fn_" << sid << "(%rip), %rdx\n";
                    text_ << "    movq " << mem(scratch_ + 8) << ", %rcx\n";
                    text_ << "    call pthread_create@PLT\n";
                    text_ << "    testl %eax, %eax\n";
                    text_ << "    je " << l_ok << "\n";
                    text_ << "    call abort@PLT\n";
                    text_ << l_ok << ":\n";
                    text_ << "    movq " << mem(scratch_) << ", %rax\n";
                    text_ << "    movl $1, 8(%rax)\n";
                }
                if (st.spawn_dest != kInvalidMirId)
                    text_ << "    movq %rax, " << mem(slot_[st.spawn_dest]) << "\n";
                return true;
            }
            case MirStmtKind::ScopeCancel:
                text_ << "    movl $1, " << mem(slot_[st.local] + 24) << "\n";
                return true;
            case MirStmtKind::ScopeFree:
                text_ << "    leaq " << mem(slot_[st.local]) << ", %rdi\n";
                text_ << "    call " << (sched_ != SchedulerMode::Pthread ? "rime_scope_free@PLT" : ".Lrime_scope_free") << "\n";
                return true;
            case MirStmtKind::ChanClose:
                if (!eval_operand(st.op)) return false;
                text_ << "    movq %rax, %rdi\n";
                text_ << "    call " << (sched_ != SchedulerMode::Pthread ? "rime_chan_close@PLT" : ".Lrime_chan_close") << "\n";
                return true;
            case MirStmtKind::ChanFree:
                text_ << "    movq " << mem(slot_[st.local]) << ", %rdi\n";
                text_ << "    call " << (sched_ != SchedulerMode::Pthread ? "rime_chan_free@PLT" : ".Lrime_chan_free") << "\n";
                return true;
            case MirStmtKind::AtomicStore:
                if (!eval_operand(st.rhs.a)) return false;
                text_ << "    movq %rax, " << mem(scratch_) << "\n";
                if (!eval_operand(st.rhs.b)) return false;
                text_ << "    movq " << mem(scratch_) << ", %rdi\n";
                text_ << "    xchgq %rax, (%rdi)\n";
                return true;
            case MirStmtKind::AtomicFree:
                text_ << "    movq " << mem(slot_[st.local]) << ", %rdi\n";
                text_ << "    call free@PLT\n";
                return true;
            case MirStmtKind::FileFlush:
                if (!eval_operand(st.op)) return false;
                text_ << "    movq %rax, %rdi\n";
                text_ << "    call .Lrime_file_flush\n";
                return true;
            case MirStmtKind::FileClose:
                if (!eval_operand(st.op)) return false;
                text_ << "    movq %rax, %rdi\n";
                text_ << "    call .Lrime_file_close\n";
                return true;
            case MirStmtKind::FileFree:
                text_ << "    movq " << mem(slot_[st.local]) << ", %rdi\n";
                text_ << "    call .Lrime_file_free\n";
                return true;
            case MirStmtKind::StringPush:
                if (!eval_operand(st.rhs.a)) return false;
                text_ << "    movq %rax, " << mem(scratch_) << "\n";
                if (!eval_operand(st.rhs.b)) return false;
                text_ << "    movq %rax, %rsi\n";
                text_ << "    movq " << mem(scratch_) << ", %rdi\n";
                text_ << "    call .Lrime_string_push\n";
                return true;
            case MirStmtKind::StringPushChar:
                if (!eval_operand(st.rhs.a)) return false;
                text_ << "    movq %rax, " << mem(scratch_) << "\n";
                if (!eval_operand(st.rhs.b)) return false;
                text_ << "    movq %rax, %rsi\n";
                text_ << "    movq " << mem(scratch_) << ", %rdi\n";
                text_ << "    call .Lrime_string_push_char\n";
                return true;
            case MirStmtKind::StringClear:
                if (!eval_operand(st.op)) return false;
                text_ << "    movq %rax, %rdi\n";
                text_ << "    call .Lrime_string_clear\n";
                return true;
            case MirStmtKind::StringFree:
                text_ << "    movq " << mem(slot_[st.local]) << ", %rdi\n";
                text_ << "    call .Lrime_string_free\n";
                return true;
            case MirStmtKind::VecPush: {
                if (!eval_operand(st.rhs.a)) return false;
                text_ << "    movq %rax, " << mem(scratch_) << "\n";
                if (!emit_value_into(st.rhs.b.type_id, scratch_ + 8, false, st.rhs.b))
                    return false;
                text_ << "    movq " << mem(scratch_) << ", %rdi\n";
                text_ << "    leaq " << mem(scratch_ + 8) << ", %rsi\n";
                text_ << "    call .Lrime_vec_push\n";
                return true;
            }
            case MirStmtKind::VecClear:
                if (!eval_operand(st.op)) return false;
                text_ << "    movq %rax, %rdi\n";
                text_ << "    call .Lrime_vec_clear\n";
                return true;
            case MirStmtKind::VecFree:
                text_ << "    movq " << mem(slot_[st.local]) << ", %rdi\n";
                text_ << "    call .Lrime_vec_free\n";
                return true;
            case MirStmtKind::SliceFree:
                text_ << "    movq " << mem(slot_[st.local]) << ", %rdi\n";
                text_ << "    call .Lrime_slice_free\n";
                return true;
            case MirStmtKind::MapInsert: {
                const TypeId mt = st.rhs.a.type_id;
                if (mt >= sem_.types.size()) return fail("native backend: invalid map type");
                const TypeId kt = sem_.types[mt].key_type;
                const TypeId vt = sem_.types[mt].elem_type;
                const int key_off = 8;
                const int val_off = key_off + static_cast<int>(scratch_slots_for_type(kt)) * 8;
                if (!eval_operand(st.rhs.a)) return false;
                text_ << "    movq %rax, " << mem(scratch_) << "\n";
                if (!emit_value_into(kt, scratch_ + key_off, false, st.rhs.b)) return false;
                if (!emit_value_into(vt, scratch_ + val_off, false, st.rhs.c)) return false;
                text_ << "    movq " << mem(scratch_) << ", %rdi\n";
                text_ << "    leaq " << mem(scratch_ + key_off) << ", %rsi\n";
                text_ << "    leaq " << mem(scratch_ + val_off) << ", %rdx\n";
                text_ << "    call .Lrime_map_insert\n";
                return true;
            }
            case MirStmtKind::MapClear:
                if (!eval_operand(st.op)) return false;
                text_ << "    movq %rax, %rdi\n";
                text_ << "    call .Lrime_map_clear\n";
                return true;
            case MirStmtKind::MapFree:
                text_ << "    movq " << mem(slot_[st.local]) << ", %rdi\n";
                text_ << "    call .Lrime_map_free\n";
                return true;
            case MirStmtKind::TcpClose:
                if (!eval_operand(st.op)) return false;
                text_ << "    movq %rax, %rdi\n";
                text_ << "    call .Lrime_tcp_close\n";
                return true;
            case MirStmtKind::TcpFree:
                text_ << "    movq " << mem(slot_[st.local]) << ", %rdi\n";
                text_ << "    call .Lrime_tcp_free\n";
                return true;
            case MirStmtKind::TcpListenerClose:
                if (!eval_operand(st.op)) return false;
                text_ << "    movq %rax, %rdi\n";
                text_ << "    call .Lrime_tcp_listener_close\n";
                return true;
            case MirStmtKind::TcpListenerFree:
                text_ << "    movq " << mem(slot_[st.local]) << ", %rdi\n";
                text_ << "    call .Lrime_tcp_listener_free\n";
                return true;
            case MirStmtKind::UdpClose:
                if (!eval_operand(st.op)) return false;
                text_ << "    movq %rax, %rdi\n";
                text_ << "    call .Lrime_udp_close\n";
                return true;
            case MirStmtKind::UdpFree:
                text_ << "    movq " << mem(slot_[st.local]) << ", %rdi\n";
                text_ << "    call .Lrime_udp_free\n";
                return true;
            case MirStmtKind::TlsClose:
                if (!eval_operand(st.op)) return false;
                text_ << "    movq %rax, %rdi\n";
                text_ << "    call .Lrime_tls_close\n";
                return true;
            case MirStmtKind::TlsFree:
                text_ << "    movq " << mem(slot_[st.local]) << ", %rdi\n";
                text_ << "    call .Lrime_tls_free\n";
                return true;
            case MirStmtKind::TlsListenerClose:
                if (!eval_operand(st.op)) return false;
                text_ << "    movq %rax, %rdi\n";
                text_ << "    call .Lrime_tls_listener_close\n";
                return true;
            case MirStmtKind::TlsListenerFree:
                text_ << "    movq " << mem(slot_[st.local]) << ", %rdi\n";
                text_ << "    call .Lrime_tls_listener_free\n";
                return true;
            default:
                return fail("native backend: unsupported statement");
        }
    }

    bool emit_rvalue(const MirRvalue& rv) {
        switch (rv.kind) {
            case MirRvalueKind::Use:
                return eval_operand(rv.a);
            case MirRvalueKind::Binary: {
                if (rv.a.type_id == sem_.str_type()) {
                    if (rv.bin_op != BinOp::Eq && rv.bin_op != BinOp::Ne &&
                        rv.bin_op != BinOp::Lt && rv.bin_op != BinOp::Le &&
                        rv.bin_op != BinOp::Gt && rv.bin_op != BinOp::Ge)
                        return fail("native backend: unsupported str comparison");
                    if (!eval_operand(rv.a)) return false;
                    text_ << "    pushq %rax\n";
                    text_ << "    pushq %rdx\n";
                    if (!eval_operand(rv.b)) return false;
                    text_ << "    movq %rax, %r8\n";
                    text_ << "    movq %rdx, %rcx\n";
                    text_ << "    popq %rsi\n";
                    text_ << "    popq %rdi\n";
                    text_ << "    movq %r8, %rdx\n";
                    text_ << "    call .Lrime_str_cmp\n";
                    const char* cc = "e";
                    switch (rv.bin_op) {
                        case BinOp::Eq: cc = "e"; break;
                        case BinOp::Ne: cc = "ne"; break;
                        case BinOp::Lt: cc = "l"; break;
                        case BinOp::Le: cc = "le"; break;
                        case BinOp::Gt: cc = "g"; break;
                        case BinOp::Ge: cc = "ge"; break;
                        default: break;
                    }
                    text_ << "    cmpq $0, %rax\n";
                    text_ << "    set" << cc << " %al\n";
                    text_ << "    movzbq %al, %rax\n";
                    return true;
                }
                const TypeKind opk = kind(rv.a.type_id);
                // Increment 37: division by a normal power-of-two float
                // constant is exact as multiply by its reciprocal, so emit a
                // memory-operand multiply instead of a slow divss/divsd.
                if (is_float(opk) && rv.bin_op == BinOp::Div &&
                    rv.b.kind == MirOperandKind::Const &&
                    rv.b.constant.kind == MirConstKind::Float) {
                    const double d = rv.b.constant.float_val;
                    if (opk == TypeKind::F32) {
                        const float f = static_cast<float>(d);
                        int exp = 0;
                        if (std::isfinite(f) && f > 0.0f &&
                            std::frexp(f, &exp) == 0.5f &&
                            exp - 1 >= -126 && exp - 1 <= 126) {
                            const float recip = std::ldexp(1.0f, -(exp - 1));
                            if (!eval_operand(rv.a)) return false;
                            uint32_t bits = 0;
                            std::memcpy(&bits, &recip, sizeof(bits));
                            text_ << "    mulss " << float_label_for(true, bits)
                                  << "(%rip), %xmm0\n";
                            return true;
                        }
                    } else {
                        int exp = 0;
                        if (std::isfinite(d) && d > 0.0 &&
                            std::frexp(d, &exp) == 0.5 &&
                            exp - 1 >= -1022 && exp - 1 <= 1022) {
                            const double recip = std::ldexp(1.0, -(exp - 1));
                            if (!eval_operand(rv.a)) return false;
                            uint64_t bits = 0;
                            std::memcpy(&bits, &recip, sizeof(bits));
                            text_ << "    mulsd " << float_label_for(false, bits)
                                  << "(%rip), %xmm0\n";
                            return true;
                        }
                    }
                }
                if (is_float(opk)) {
                    if (!eval_operand(rv.a)) return false;
                    text_ << "    movaps %xmm0, %xmm1\n";
                } else {
                    auto const_imm = [this](const MirOperand& o, int64_t& imm) {
                        if (o.kind != MirOperandKind::Const) return false;
                        if (o.constant.kind == MirConstKind::Int ||
                            o.constant.kind == MirConstKind::Char) {
                            imm = o.constant.int_val;
                            return true;
                        }
                        // Enum unit tags (e.g. `Op.Lit`) compare as their integer tag.
                        if (o.constant.kind == MirConstKind::EnumUnitTag) {
                            if (o.constant.enum_idx >= sem_.enums.size()) return false;
                            const auto& en = sem_.enums[o.constant.enum_idx];
                            if (o.constant.variant_idx >= en.variants.size()) return false;
                            imm = en.variants[o.constant.variant_idx].tag;
                            return true;
                        }
                        return false;
                    };
                    const bool commutative =
                        rv.bin_op == BinOp::Add || rv.bin_op == BinOp::Mul ||
                        rv.bin_op == BinOp::BitAnd || rv.bin_op == BinOp::And ||
                        rv.bin_op == BinOp::BitOr || rv.bin_op == BinOp::Or ||
                        rv.bin_op == BinOp::BitXor ||
                        rv.bin_op == BinOp::Eq || rv.bin_op == BinOp::Ne;
                    int64_t imm_a = 0, imm_b = 0;
                    const bool a_const = const_imm(rv.a, imm_a);
                    const bool b_const = const_imm(rv.b, imm_b);
                    // Constant left operand of a commutative op: evaluate the
                    // right operand and use the immediate form (same result).
                    if (a_const && !b_const && commutative && fits_int32(imm_a)) {
                        if (!eval_operand(rv.b)) return false;
                        if (!emit_binop_imm(rv.bin_op, imm_a, opk))
                            return fail("native backend: missing immediate form for operator");
                        return true;
                    }
                    if (!eval_operand(rv.a)) return false;
                    // Constant right operand. Division/remainder by a positive
                    // power of two strength-reduces into shifts and masks
                    // (exact for signed and unsigned), keeping %rax in place.
                    if (rv.b.kind == MirOperandKind::Const &&
                        rv.b.constant.kind == MirConstKind::Int &&
                        !is_float(opk) &&
                        (rv.bin_op == BinOp::Div || rv.bin_op == BinOp::Mod)) {
                        const int64_t d = rv.b.constant.int_val;
                        if (d > 0 && (d & (d - 1)) == 0 && fits_int32(d - 1)) {
                            int k = 0;
                            while ((static_cast<int64_t>(1) << k) < d) k++;
                            if (k == 0) {
                                // x / 1 == x; x % 1 == 0.
                                if (rv.bin_op == BinOp::Mod)
                                    text_ << "    xorl %eax, %eax\n";
                                return true;
                            }
                            if (is_signed(opk)) {
                                // q = (x + adj) >> k where adj is x's sign
                                // bits masked to d - 1; shrq $63 already
                                // yields 0/1 for k == 1. For Mod the result
                                // is (x + adj) mod d - adj, so the original
                                // x never needs saving.
                                text_ << "    movq %rax, %rcx\n";
                                if (k == 1)
                                    text_ << "    shrq $63, %rcx\n";
                                else {
                                    text_ << "    sarq $63, %rcx\n";
                                    text_ << "    andq $" << (d - 1) << ", %rcx\n";
                                }
                                text_ << "    addq %rcx, %rax\n";
                                if (rv.bin_op == BinOp::Div)
                                    text_ << "    sarq $" << k << ", %rax\n";
                                else {
                                    text_ << "    andq $" << (d - 1) << ", %rax\n";
                                    text_ << "    subq %rcx, %rax\n";
                                }
                            } else {
                                if (rv.bin_op == BinOp::Mod)
                                    text_ << "    andq $" << (d - 1) << ", %rax\n";
                                else
                                    text_ << "    shrq $" << k << ", %rax\n";
                            }
                            return true;
                        }
                    }
                    // Constant right operand: apply it as an immediate on %rax.
                    if (b_const && emit_binop_imm(rv.bin_op, imm_b, opk)) return true;
                    text_ << "    movq %rax, %r10\n";
                }
                if (!eval_operand(rv.b)) return false;
                return emit_binop(rv.bin_op, opk);
            }
            case MirRvalueKind::Unary: {
                if (!eval_operand(rv.a)) return false;
                return emit_unop(rv.un_op, kind(rv.a.type_id));
            }
            case MirRvalueKind::Cast: {
                if (!eval_operand(rv.a)) return false;
                return emit_cast(kind(rv.a.type_id), kind(rv.type_id));
            }
            case MirRvalueKind::RegionNew:
                text_ << "    xorl %eax, %eax\n";
                return true;
            case MirRvalueKind::RegionAlloc: {
                const TypeKind ek = kind(rv.a.type_id);
                const int size = static_cast<int>(layouts_.of(rv.a.type_id).size);
                // The operand staging area can hold a 16-byte str (pointer plus
                // length), so keep the allocated result pointer clear of it.
                const int dst_off = scratch_ + 16;
                if (size > 0 && !is_aggregate_kind(ek)) {
                    if (!eval_operand(rv.a)) return false;
                    store_value_at(scratch_, false, ek);
                }
                text_ << "    leaq " << mem(slot_[rv.arena_local]) << ", %rdi\n";
                text_ << "    movq $" << (size > 0 ? size : 1) << ", %rsi\n";
                text_ << "    call .Lrime_arena_alloc\n";
                text_ << "    movq %rax, " << mem(dst_off) << "\n";
                if (size > 0) {
                    if (is_aggregate_kind(ek)) {
                        if (rv.a.kind == MirOperandKind::Copy || rv.a.kind == MirOperandKind::Move) {
                            text_ << "    movq %rax, %rdi\n";
                            if (!emit_addr_of_reg(rv.a.place, "%rsi")) return false;
                        } else if (rv.a.kind == MirOperandKind::Const &&
                                   (rv.a.constant.kind == MirConstKind::OptionNone ||
                                    rv.a.constant.kind == MirConstKind::EnumUnitTag)) {
                            text_ << "    movq %rax, %r11\n";
                            zero_range(0, size, true);
                            if (rv.a.constant.kind == MirConstKind::EnumUnitTag)
                                text_ << "    movl $" << sem_.enums[rv.a.constant.enum_idx]
                                              .variants[rv.a.constant.variant_idx].tag
                                     << ", 0(%r11)\n";
                            text_ << "    movq " << mem(dst_off) << ", %rax\n";
                            return true;
                        } else {
                            return fail("native backend: unsupported region alloc operand");
                        }
                    } else {
                        text_ << "    movq %rax, %rdi\n";
                        text_ << "    leaq " << mem(scratch_) << ", %rsi\n";
                    }
                    text_ << "    movq $" << size << ", %rdx\n";
                    text_ << "    call memcpy@PLT\n";
                }
                text_ << "    movq " << mem(dst_off) << ", %rax\n";
                return true;
            }
            case MirRvalueKind::RegionRead: {
                const TypeKind tk = kind(rv.type_id);
                if (is_aggregate_kind(tk))
                    return fail("native backend: aggregate region read must be handled by assignment");
                if (!load_pointer_reg(rv.a, "%r11")) return false;
                if (tk == TypeKind::Str) {
                    text_ << "    movq 0(%r11), %rax\n";
                    text_ << "    movq 8(%r11), %rdx\n";
                    return true;
                }
                if (is_float(tk)) {
                    text_ << "    mov" << (tk == TypeKind::F32 ? "ss" : "sd") << " 0(%r11), %xmm0\n";
                    return true;
                }
                load_scalar_at(0, true, tk);
                return true;
            }
            case MirRvalueKind::ScopeIsCancelled: {
                if (rv.arena_local == kInvalidMirId || rv.arena_local >= slot_.size())
                    return fail("native backend: invalid scope local");
                text_ << "    movl " << mem(slot_[rv.arena_local] + 24) << ", %eax\n";
                return true;
            }
            case MirRvalueKind::TaskJoin: {
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, %rdi\n";
                text_ << "    call " << (sched_ != SchedulerMode::Pthread ? "rime_task_join@PLT" : ".Lrime_task_join") << "\n";
                const TypeKind tk = kind(rv.type_id);
                if (tk == TypeKind::Unit) {
                    text_ << "    xorl %eax, %eax\n";
                    return true;
                }
                if (is_aggregate_kind(tk)) {
                    std::vector<AbiPart> parts;
                    if (!classify_aggregate(rv.type_id, parts))
                        return fail("native backend: unsupported aggregate task join result");
                    text_ << "    movq %rax, %r11\n";
                    int int_idx = 0;
                    int sse_idx = 0;
                    for (const AbiPart& part : parts) {
                        if (part.sse) {
                            text_ << "    movsd " << part.offset << "(%r11), %xmm" << sse_idx << "\n";
                            ++sse_idx;
                        } else if (int_idx == 0) {
                            text_ << "    movq " << part.offset << "(%r11), %rax\n";
                            ++int_idx;
                        } else {
                            text_ << "    movq " << part.offset << "(%r11), %rdx\n";
                            ++int_idx;
                        }
                    }
                    return true;
                }
                if (tk == TypeKind::Str) {
                    text_ << "    movq %rax, %r11\n";
                    text_ << "    movq 0(%r11), %rax\n";
                    text_ << "    movq 8(%r11), %rdx\n";
                    return true;
                }
                if (is_float(tk)) {
                    text_ << "    mov" << (tk == TypeKind::F32 ? "ss" : "sd") << " 0(%rax), %xmm0\n";
                    return true;
                }
                text_ << "    movq %rax, %r11\n";
                load_scalar_at(0, true, tk);
                return true;
            }
            case MirRvalueKind::ChanNew: {
                int elem_size = 1;
                if (rv.elem_type != kInvalidId && rv.elem_type < sem_.types.size() &&
                    rv.elem_type != sem_.unit_type()) {
                    TypeKind ek = kind(rv.elem_type);
                    elem_size = (ek == TypeKind::Str)
                        ? 16 : static_cast<int>(layouts_.of(rv.elem_type).size);
                    if (elem_size < 1) elem_size = 1;
                }
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, %rsi\n";
                text_ << "    movq $" << elem_size << ", %rdi\n";
                text_ << "    call " << (sched_ != SchedulerMode::Pthread ? "rime_chan_new@PLT" : ".Lrime_chan_new") << "\n";
                return true;
            }
            case MirRvalueKind::ChanSend: {
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, " << mem(scratch_) << "\n";
                if (!emit_value_into(rv.b.type_id, scratch_ + 8, false, rv.b)) return false;
                text_ << "    movq " << mem(scratch_) << ", %rdi\n";
                text_ << "    leaq " << mem(scratch_ + 8) << ", %rsi\n";
                text_ << "    call " << (sched_ != SchedulerMode::Pthread ? "rime_chan_send@PLT" : ".Lrime_chan_send") << "\n";
                return true;
            }
            case MirRvalueKind::ChanRecv:
                return fail("native backend: channel recv must be handled by assignment");
            case MirRvalueKind::AtomicNew:
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, %rdi\n";
                text_ << "    call .Lrime_atomic_new\n";
                return true;
            case MirRvalueKind::AtomicLoad:
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq (%rax), %rax\n";
                return true;
            case MirRvalueKind::ArgsLen:
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq (%rax), %rax\n";
                return true;
            case MirRvalueKind::StdinReadAll:
                text_ << "    call .Lrime_stdin_read_all\n";
                return true;
            case MirRvalueKind::FileOpen:
            case MirRvalueKind::FileReadLine:
                return fail("native backend: file operation must be handled by assignment");
            case MirRvalueKind::FileIsOpen:
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, %rdi\n";
                text_ << "    call .Lrime_file_is_open\n";
                return true;
            case MirRvalueKind::FileReadAll:
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, %rdi\n";
                text_ << "    call .Lrime_file_read_all\n";
                return true;
            case MirRvalueKind::FileWrite:
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, " << mem(scratch_) << "\n";
                if (!eval_operand(rv.b)) return false;
                text_ << "    movq %rax, %rsi\n";
                text_ << "    movq " << mem(scratch_) << ", %rdi\n";
                text_ << "    call .Lrime_file_write\n";
                return true;
            case MirRvalueKind::FileSeek:
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, " << mem(scratch_) << "\n";
                if (!eval_operand(rv.b)) return false;
                text_ << "    movq %rax, " << mem(scratch_ + 8) << "\n";
                if (!eval_operand(rv.c)) return false;
                text_ << "    movq %rax, %rdx\n";
                text_ << "    movq " << mem(scratch_ + 8) << ", %rsi\n";
                text_ << "    movq " << mem(scratch_) << ", %rdi\n";
                text_ << "    call .Lrime_file_seek\n";
                return true;
            case MirRvalueKind::FileTell:
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, %rdi\n";
                text_ << "    call .Lrime_file_tell\n";
                return true;
            case MirRvalueKind::StringNew:
                text_ << "    call .Lrime_string_new\n";
                return true;
            case MirRvalueKind::StringFrom:
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, %rdi\n";
                text_ << "    movq %rdx, %rsi\n";
                text_ << "    call .Lrime_string_from\n";
                return true;
            case MirRvalueKind::StringLen:
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, %rdi\n";
                text_ << "    call .Lrime_string_len\n";
                return true;
            case MirRvalueKind::StringIsEmpty:
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, %rdi\n";
                text_ << "    call .Lrime_string_is_empty\n";
                return true;
            case MirRvalueKind::StringAsStr:
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, %rdi\n";
                text_ << "    call .Lrime_string_as_str\n";
                return true;
            case MirRvalueKind::VecNew:
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, %rsi\n";
                text_ << "    movq $" << layouts_.of(rv.elem_type).size << ", %rdi\n";
                if (sem_.has_elem_destructor(rv.elem_type))
                    text_ << "    leaq " << elem_dtor_label(rv.elem_type) << "(%rip), %rdx\n";
                else
                    text_ << "    xorl %edx, %edx\n";
                text_ << "    call .Lrime_vec_new\n";
                return true;
            case MirRvalueKind::VecLen:
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, %rdi\n";
                text_ << "    call .Lrime_vec_len\n";
                return true;
            case MirRvalueKind::VecCapacity:
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, %rdi\n";
                text_ << "    call .Lrime_vec_capacity\n";
                return true;
            case MirRvalueKind::VecIsEmpty:
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, %rdi\n";
                text_ << "    call .Lrime_vec_is_empty\n";
                return true;
            case MirRvalueKind::VecIndex: {
                const TypeKind ek = kind(rv.type_id);
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, " << mem(scratch_) << "\n";
                if (!eval_operand(rv.b)) return false;
                text_ << "    movq %rax, %rsi\n";
                text_ << "    movq " << mem(scratch_) << ", %rdi\n";
                text_ << "    call .Lrime_vec_index\n";
                // %rax = pointer to the element; load it according to its type.
                if (is_aggregate_kind(ek)) {
                    std::vector<AbiPart> parts;
                    if (!classify_aggregate(rv.type_id, parts))
                        return fail("native backend: unsupported aggregate vec element");
                    text_ << "    movq %rax, %r11\n";
                    int int_idx = 0;
                    int sse_idx = 0;
                    for (const AbiPart& part : parts) {
                        if (part.sse) {
                            text_ << "    movsd " << part.offset << "(%r11), %xmm" << sse_idx << "\n";
                            ++sse_idx;
                        } else if (int_idx == 0) {
                            text_ << "    movq " << part.offset << "(%r11), %rax\n";
                            ++int_idx;
                        } else {
                            text_ << "    movq " << part.offset << "(%r11), %rdx\n";
                            ++int_idx;
                        }
                    }
                    return true;
                }
                if (ek == TypeKind::Str) {
                    text_ << "    movq 8(%rax), %rdx\n";
                    text_ << "    movq 0(%rax), %rax\n";
                } else if (is_float(ek)) {
                    text_ << "    mov" << (ek == TypeKind::F32 ? "ss" : "sd")
                          << " (%rax), %xmm0\n";
                } else {
                    load_scalar_reg("(%rax)", ek);
                }
                return true;
            }
            case MirRvalueKind::VecSet: {
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, " << mem(scratch_) << "\n";
                if (!eval_operand(rv.b)) return false;
                text_ << "    movq %rax, " << mem(scratch_ + 8) << "\n";
                if (!emit_value_into(rv.c.type_id, scratch_ + 16, false, rv.c)) return false;
                text_ << "    movq " << mem(scratch_) << ", %rdi\n";
                text_ << "    movq " << mem(scratch_ + 8) << ", %rsi\n";
                text_ << "    leaq " << mem(scratch_ + 16) << ", %rdx\n";
                text_ << "    call .Lrime_vec_set\n";
                return true;
            }
            case MirRvalueKind::VecAsSlice:
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, %rdi\n";
                text_ << "    call .Lrime_slice_from_vec\n";
                return true;
            case MirRvalueKind::VecSlice:
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, " << mem(scratch_) << "\n";
                if (!eval_operand(rv.b)) return false;
                text_ << "    movq %rax, " << mem(scratch_ + 8) << "\n";
                if (!eval_operand(rv.c)) return false;
                text_ << "    movq %rax, %rdx\n";
                text_ << "    movq " << mem(scratch_ + 8) << ", %rsi\n";
                text_ << "    movq " << mem(scratch_) << ", %rdi\n";
                text_ << "    call .Lrime_slice_sub\n";
                return true;
            case MirRvalueKind::SliceLen:
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, %rdi\n";
                text_ << "    call .Lrime_slice_len\n";
                return true;
            case MirRvalueKind::SliceIsEmpty:
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, %rdi\n";
                text_ << "    call .Lrime_slice_is_empty\n";
                return true;
            case MirRvalueKind::MapNew: {
                const auto& ti = sem_.types[rv.type_id];
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, %rcx\n";
                text_ << "    movq $" << layouts_.of(ti.key_type).size << ", %rdi\n";
                text_ << "    movq $" << layouts_.of(ti.elem_type).size << ", %rsi\n";
                text_ << "    movq $" << (kind(ti.key_type) == TypeKind::Str ? 1 : 0)
                      << ", %rdx\n";
                if (sem_.has_elem_destructor(ti.key_type))
                    text_ << "    leaq " << elem_dtor_label(ti.key_type) << "(%rip), %r8\n";
                else
                    text_ << "    xorl %r8d, %r8d\n";
                if (sem_.has_elem_destructor(ti.elem_type))
                    text_ << "    leaq " << elem_dtor_label(ti.elem_type) << "(%rip), %r9\n";
                else
                    text_ << "    xorl %r9d, %r9d\n";
                text_ << "    call .Lrime_map_new\n";
                return true;
            }
            case MirRvalueKind::MapLen:
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, %rdi\n";
                text_ << "    call .Lrime_map_len\n";
                return true;
            case MirRvalueKind::MapIsEmpty:
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, %rdi\n";
                text_ << "    call .Lrime_map_is_empty\n";
                return true;
            case MirRvalueKind::MapKeys:
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, %rdi\n";
                text_ << "    call .Lrime_map_keys\n";
                return true;
            case MirRvalueKind::MapContains:
            case MirRvalueKind::MapRemove: {
                const TypeId kt = sem_.types[rv.a.type_id].key_type;
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, " << mem(scratch_) << "\n";
                if (!emit_value_into(kt, scratch_ + 8, false, rv.b)) return false;
                text_ << "    movq " << mem(scratch_) << ", %rdi\n";
                text_ << "    leaq " << mem(scratch_ + 8) << ", %rsi\n";
                text_ << "    call "
                      << (rv.kind == MirRvalueKind::MapContains ? ".Lrime_map_contains"
                                                                : ".Lrime_map_remove")
                      << "\n";
                return true;
            }
            case MirRvalueKind::ArgsIndex:
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, " << mem(scratch_) << "\n";
                if (!eval_operand(rv.b)) return false;
                text_ << "    movq %rax, %rsi\n";
                text_ << "    movq " << mem(scratch_) << ", %rdi\n";
                text_ << "    call .Lrime_args_index\n";
                return true;
            case MirRvalueKind::StrLen:
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rdx, %rax\n";
                return true;
            case MirRvalueKind::StrIsEmpty:
                if (!eval_operand(rv.a)) return false;
                text_ << "    testq %rdx, %rdx\n";
                text_ << "    sete %al\n";
                text_ << "    movzbl %al, %eax\n";
                return true;
            case MirRvalueKind::StrSlice:
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, " << mem(scratch_) << "\n";
                text_ << "    movq %rdx, " << mem(scratch_ + 8) << "\n";
                if (!eval_operand(rv.b)) return false;
                text_ << "    movq %rax, " << mem(scratch_ + 16) << "\n";
                if (!eval_operand(rv.c)) return false;
                text_ << "    movq %rax, %rcx\n";
                text_ << "    movq " << mem(scratch_ + 16) << ", %rdx\n";
                text_ << "    movq " << mem(scratch_ + 8) << ", %rsi\n";
                text_ << "    movq " << mem(scratch_) << ", %rdi\n";
                text_ << "    call .Lrime_str_slice\n";
                return true;
            case MirRvalueKind::StrContains:
            case MirRvalueKind::StrStartsWith:
            case MirRvalueKind::StrEndsWith: {
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, " << mem(scratch_) << "\n";
                text_ << "    movq %rdx, " << mem(scratch_ + 8) << "\n";
                if (!eval_operand(rv.b)) return false;
                text_ << "    movq %rdx, %rcx\n";
                text_ << "    movq %rax, %rdx\n";
                text_ << "    movq " << mem(scratch_ + 8) << ", %rsi\n";
                text_ << "    movq " << mem(scratch_) << ", %rdi\n";
                const char* helper =
                    rv.kind == MirRvalueKind::StrContains
                        ? ".Lrime_str_contains"
                        : (rv.kind == MirRvalueKind::StrStartsWith
                               ? ".Lrime_str_starts_with"
                               : ".Lrime_str_ends_with");
                text_ << "    call " << helper << "\n";
                return true;
            }
            case MirRvalueKind::StrTrim:
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, %rdi\n";
                text_ << "    movq %rdx, %rsi\n";
                text_ << "    call .Lrime_str_trim\n";
                return true;
            case MirRvalueKind::StrToCStr:
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, %rdi\n";
                text_ << "    movq %rdx, %rsi\n";
                text_ << "    call .Lrime_str_to_cstr\n";
                return true;
            case MirRvalueKind::CStrToStr:
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, %rdi\n";
                text_ << "    call .Lrime_cstr_to_str\n";
                return true;
            case MirRvalueKind::AtomicAdd:
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, " << mem(scratch_) << "\n";
                if (!eval_operand(rv.b)) return false;
                text_ << "    movq %rax, %rsi\n";
                text_ << "    movq " << mem(scratch_) << ", %rdi\n";
                text_ << "    movq %rsi, %rax\n";
                text_ << "    lock xaddq %rax, (%rdi)\n";
                text_ << "    addq %rsi, %rax\n";
                return true;
            case MirRvalueKind::TcpConnect:
            case MirRvalueKind::TcpListen: {
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, " << mem(scratch_) << "\n";
                text_ << "    movq %rdx, " << mem(scratch_ + 8) << "\n";
                if (!eval_operand(rv.b)) return false;
                text_ << "    movq %rax, %rdx\n";
                text_ << "    movq " << mem(scratch_) << ", %rdi\n";
                text_ << "    movq " << mem(scratch_ + 8) << ", %rsi\n";
                text_ << "    call "
                      << (rv.kind == MirRvalueKind::TcpConnect ? ".Lrime_tcp_connect"
                                                                : ".Lrime_tcp_listen")
                      << "\n";
                return true;
            }
            case MirRvalueKind::TcpIsOpen:
            case MirRvalueKind::TcpListenerIsOpen:
            case MirRvalueKind::TcpListenerPort:
            case MirRvalueKind::TcpAccept:
            case MirRvalueKind::TlsIsOpen:
            case MirRvalueKind::TlsListenerIsOpen:
            case MirRvalueKind::TlsListenerPort:
            case MirRvalueKind::TlsListenerAccept: {
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, %rdi\n";
                const char* helper = ".Lrime_tcp_is_open";
                if (rv.kind == MirRvalueKind::TcpListenerIsOpen) helper = ".Lrime_tcp_listener_is_open";
                else if (rv.kind == MirRvalueKind::TcpListenerPort) helper = ".Lrime_tcp_listener_port";
                else if (rv.kind == MirRvalueKind::TcpAccept) helper = ".Lrime_tcp_accept";
                else if (rv.kind == MirRvalueKind::TlsIsOpen) helper = ".Lrime_tls_is_open";
                else if (rv.kind == MirRvalueKind::TlsListenerIsOpen) helper = ".Lrime_tls_listener_is_open";
                else if (rv.kind == MirRvalueKind::TlsListenerPort) helper = ".Lrime_tls_listener_port";
                else if (rv.kind == MirRvalueKind::TlsListenerAccept) helper = ".Lrime_tls_listener_accept";
                text_ << "    call " << helper << "\n";
                return true;
            }
            case MirRvalueKind::TcpSend:
            case MirRvalueKind::TlsSend: {
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, " << mem(scratch_) << "\n";
                if (!eval_operand(rv.b)) return false;
                text_ << "    movq %rax, %rsi\n";
                text_ << "    movq " << mem(scratch_) << ", %rdi\n";
                text_ << "    call "
                      << (rv.kind == MirRvalueKind::TcpSend ? ".Lrime_tcp_send"
                                                              : ".Lrime_tls_send")
                      << "\n";
                return true;
            }
            case MirRvalueKind::TlsListen: {
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, " << mem(scratch_) << "\n";
                text_ << "    movq %rdx, " << mem(scratch_ + 8) << "\n";
                if (!eval_operand(rv.b)) return false;
                text_ << "    movq %rax, " << mem(scratch_ + 16) << "\n";
                if (!eval_operand(rv.c)) return false;
                text_ << "    movq %rax, " << mem(scratch_ + 24) << "\n";
                text_ << "    movq %rdx, " << mem(scratch_ + 32) << "\n";
                if (rv.fields.empty()) return fail("native backend: tls_listen missing key path");
                if (!eval_operand(rv.fields[0].value)) return false;
                text_ << "    movq %rax, " << mem(scratch_ + 40) << "\n";
                text_ << "    movq %rdx, " << mem(scratch_ + 48) << "\n";
                text_ << "    movq " << mem(scratch_ + 0) << ", %rdi\n";
                text_ << "    movq " << mem(scratch_ + 8) << ", %rsi\n";
                text_ << "    movq " << mem(scratch_ + 16) << ", %rdx\n";
                text_ << "    movq " << mem(scratch_ + 24) << ", %rcx\n";
                text_ << "    movq " << mem(scratch_ + 32) << ", %r8\n";
                text_ << "    movq " << mem(scratch_ + 40) << ", %r9\n";
                text_ << "    subq $16, %rsp\n";
                text_ << "    movq " << mem(scratch_ + 48) << ", %rax\n";
                text_ << "    movq %rax, (%rsp)\n";
                text_ << "    call .Lrime_tls_listen\n";
                text_ << "    addq $16, %rsp\n";
                return true;
            }
            case MirRvalueKind::TlsConnect:
            case MirRvalueKind::TlsConnectInsecure: {
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, " << mem(scratch_) << "\n";
                text_ << "    movq %rdx, " << mem(scratch_ + 8) << "\n";
                if (!eval_operand(rv.b)) return false;
                text_ << "    movq %rax, %rdx\n";
                text_ << "    movq " << mem(scratch_) << ", %rdi\n";
                text_ << "    movq " << mem(scratch_ + 8) << ", %rsi\n";
                text_ << "    movl $"
                      << (rv.kind == MirRvalueKind::TlsConnectInsecure ? 1 : 0)
                      << ", %ecx\n";
                text_ << "    call .Lrime_tls_connect\n";
                return true;
            }
            case MirRvalueKind::UdpBind:
            case MirRvalueKind::UdpConnect: {
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, " << mem(scratch_) << "\n";
                text_ << "    movq %rdx, " << mem(scratch_ + 8) << "\n";
                if (!eval_operand(rv.b)) return false;
                text_ << "    movq %rax, %rdx\n";
                text_ << "    movq " << mem(scratch_) << ", %rdi\n";
                text_ << "    movq " << mem(scratch_ + 8) << ", %rsi\n";
                text_ << "    call "
                      << (rv.kind == MirRvalueKind::UdpBind ? ".Lrime_udp_bind"
                                                              : ".Lrime_udp_connect")
                      << "\n";
                return true;
            }
            case MirRvalueKind::UdpIsOpen:
            case MirRvalueKind::UdpPort: {
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, %rdi\n";
                text_ << "    call "
                      << (rv.kind == MirRvalueKind::UdpIsOpen ? ".Lrime_udp_is_open"
                                                               : ".Lrime_udp_port")
                      << "\n";
                return true;
            }
            case MirRvalueKind::UdpSend: {
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, " << mem(scratch_) << "\n";
                if (!eval_operand(rv.b)) return false;
                text_ << "    movq %rax, %rsi\n";
                text_ << "    movq %rdx, %rdx\n";
                text_ << "    movq " << mem(scratch_) << ", %rdi\n";
                text_ << "    call .Lrime_udp_send\n";
                return true;
            }
            case MirRvalueKind::UdpSendTo: {
                if (!eval_operand(rv.a)) return false;
                text_ << "    movq %rax, " << mem(scratch_ + 40) << "\n";
                if (!eval_operand(rv.b)) return false;
                text_ << "    movq %rax, " << mem(scratch_ + 48) << "\n";
                text_ << "    movq %rdx, " << mem(scratch_ + 56) << "\n";
                if (!eval_operand(rv.c)) return false;
                text_ << "    movq %rax, " << mem(scratch_ + 64) << "\n";
                if (!eval_operand(rv.fields.empty() ? rv.a : rv.fields[0].value)) return false;
                text_ << "    movq %rax, %r8\n";
                text_ << "    movq %rdx, %r9\n";
                text_ << "    movq " << mem(scratch_ + 40) << ", %rdi\n";
                text_ << "    movq " << mem(scratch_ + 48) << ", %rsi\n";
                text_ << "    movq " << mem(scratch_ + 56) << ", %rdx\n";
                text_ << "    movq " << mem(scratch_ + 64) << ", %rcx\n";
                text_ << "    call .Lrime_udp_send_to\n";
                return true;
            }
            case MirRvalueKind::TcpRecv:
            case MirRvalueKind::TlsRecv:
            case MirRvalueKind::UdpRecv:
                return fail("native backend: socket receive must be handled by assignment");
            default:
                return fail("native backend: unsupported rvalue");
        }
    }

    bool eval_operand(const MirOperand& op) {
        switch (op.kind) {
            case MirOperandKind::Copy:
            case MirOperandKind::Move:
                return load_place(op.place);
            case MirOperandKind::Const:
                return emit_const(op.constant);
            case MirOperandKind::AddrOf:
                return emit_addr_of(op.place);
        }
        return fail("native backend: unknown operand");
    }

    bool emit_const(const MirConst& c) {
        switch (c.kind) {
            case MirConstKind::Unit:
                text_ << "    xorl %eax, %eax\n";
                return true;
            case MirConstKind::Bool:
                text_ << "    movl $" << (c.bool_val ? 1 : 0) << ", %eax\n";
                return true;
            case MirConstKind::Int:
            case MirConstKind::Char:
                if (fits_int32(c.int_val))
                    text_ << "    movq $" << c.int_val << ", %rax\n";
                else
                    text_ << "    movabsq $" << c.int_val << ", %rax\n";
                return true;
            case MirConstKind::Float: {
                if (kind(c.type_id) == TypeKind::F32) {
                    float f = static_cast<float>(c.float_val);
                    uint32_t bits = 0;
                    std::memcpy(&bits, &f, sizeof(bits));
                    std::string lbl = float_label_for(true, bits);
                    text_ << "    movss " << lbl << "(%rip), %xmm0\n";
                } else {
                    uint64_t bits = 0;
                    std::memcpy(&bits, &c.float_val, sizeof(bits));
                    std::string lbl = float_label_for(false, bits);
                    text_ << "    movsd " << lbl << "(%rip), %xmm0\n";
                }
                return true;
            }
            case MirConstKind::Str: {
                std::string lbl = str_label_for(c.text);
                text_ << "    leaq " << lbl << "(%rip), %rax\n";
                text_ << "    movq $" << lbl << "_len, %rdx\n";
                return true;
            }
            case MirConstKind::EnumUnitTag: {
                const auto tag = sem_.enums[c.enum_idx].variants[c.variant_idx].tag;
                if (fits_int32(tag))
                    text_ << "    movq $" << tag << ", %rax\n";
                else
                    text_ << "    movabsq $" << tag << ", %rax\n";
                return true;
            }
            case MirConstKind::CStr: {
                std::string lbl = str_label_for(c.text);
                text_ << "    leaq " << lbl << "(%rip), %rax\n";
                return true;
            }
            case MirConstKind::FnAddr: {
                bool is_extern = false;
                for (const auto& f : sem_.functions) {
                    if (f.c_name == c.text) {
                        is_extern = f.is_extern;
                        break;
                    }
                }
                if (is_extern)
                    text_ << "    movq " << c.text << "@GOTPCREL(%rip), %rax\n";
                else
                    text_ << "    leaq " << c.text << "(%rip), %rax\n";
                return true;
            }
            default:
                return fail("native backend: unsupported constant");
        }
    }

    // Computes the address of a place into the given register.
    bool emit_addr_of_reg(const MirPlace& p, const char* reg) {
        int off = slot_[p.local];
        TypeId t = fn_.locals[p.local].type_id;
        size_t i = 0;
        if (!p.proj.empty() && p.proj[0].kind == MirProjection::Kind::Deref) {
            text_ << "    movq " << mem(off) << ", " << reg << "\n";
            i = 1;
        } else {
            text_ << "    leaq " << mem(off) << ", " << reg << "\n";
        }
        int add = 0;
        for (; i < p.proj.size(); ++i) {
            const auto& pr = p.proj[i];
            switch (pr.kind) {
                case MirProjection::Kind::Field:
                    add += static_cast<int>(layouts_.field_offset(t, pr.field_name));
                    t = pr.field_type;
                    break;
                case MirProjection::Kind::OptionValue:
                    add += static_cast<int>(layouts_.option_value_offset(t));
                    t = sem_.types[t].elem_type;
                    break;
                case MirProjection::Kind::ResultOk:
                    add += static_cast<int>(layouts_.result_data_offset(t));
                    t = sem_.types[t].elem_type;
                    break;
                case MirProjection::Kind::ResultErr:
                    add += static_cast<int>(layouts_.result_data_offset(t));
                    t = sem_.types[t].err_type;
                    break;
                case MirProjection::Kind::EnumPayload:
                    add += static_cast<int>(layouts_.enum_payload_offset(t, pr.field_name));
                    t = pr.field_type;
                    break;
                case MirProjection::Kind::Deref:
                    return fail("native backend: multiple derefs are not supported");
            }
        }
        if (add != 0) text_ << "    addq $" << add << ", " << reg << "\n";
        return true;
    }

    // Computes the address of a place into %rax.
    bool emit_addr_of(const MirPlace& p) {
        return emit_addr_of_reg(p, "%rax");
    }

    // Loads the pointer value produced by an operand into the given register.
    bool load_pointer_reg(const MirOperand& op, const char* reg) {
        if (op.kind == MirOperandKind::Copy || op.kind == MirOperandKind::Move) {
            int off = 0; TypeId t = 0; bool via_ptr = false;
            if (!resolve_place(op.place, off, t, via_ptr)) return false;
            text_ << "    movq " << mem_at(off, via_ptr) << ", " << reg << "\n";
            return true;
        }
        if (!eval_operand(op)) return false;
        text_ << "    movq %rax, " << reg << "\n";
        return true;
    }

    bool resolve_place(const MirPlace& p, int& off, TypeId& t, bool& via_ptr) {
        off = slot_[p.local];
        t = fn_.locals[p.local].type_id;
        via_ptr = false;
        for (const auto& pr : p.proj) {
            switch (pr.kind) {
                case MirProjection::Kind::Field:
                    off += static_cast<int>(layouts_.field_offset(t, pr.field_name));
                    t = pr.field_type;
                    break;
                case MirProjection::Kind::OptionValue:
                    off += static_cast<int>(layouts_.option_value_offset(t));
                    t = sem_.types[t].elem_type;
                    break;
                case MirProjection::Kind::ResultOk:
                    off += static_cast<int>(layouts_.result_data_offset(t));
                    t = sem_.types[t].elem_type;
                    break;
                case MirProjection::Kind::ResultErr:
                    off += static_cast<int>(layouts_.result_data_offset(t));
                    t = sem_.types[t].err_type;
                    break;
                case MirProjection::Kind::EnumPayload:
                    off += static_cast<int>(layouts_.enum_payload_offset(t, pr.field_name));
                    t = pr.field_type;
                    break;
                case MirProjection::Kind::Deref:
                    if (via_ptr) return fail("native backend: multiple derefs are not supported");
                    text_ << "    movq " << mem(off) << ", %r11\n";
                    off = 0;
                    via_ptr = true;
                    break;
            }
        }
        return true;
    }

    std::string mem_at(int off, bool via_ptr) const {
        if (!via_ptr) {
            auto it = promoted_slot_.find(off);
            if (it != promoted_slot_.end()) return kPromRegs[local_reg_[it->second]];
            // A generic (non-float) access to a promoted float slot: demote it.
            if (promoted_float_slot_.find(off) != promoted_float_slot_.end()) note_conflict(off);
        }
        return std::to_string(off) + (via_ptr ? "(%r11)" : "(%rbp)");
    }

    // Slot accessor for scalar float loads/stores: may use a promoted xmm reg.
    std::string mem_at_float(int off, bool via_ptr) const {
        if (!via_ptr) {
            auto fit = promoted_float_slot_.find(off);
            if (fit != promoted_float_slot_.end())
                return kFloatPromRegs[float_local_reg_[fit->second]];
        }
        return mem_at(off, via_ptr);
    }

    // Width-aware scalar load/store: aggregate fields can be narrower than the
    // 8-byte slot, so loading or storing 8 bytes would touch neighbouring data.
    void load_scalar_at(int off, bool via_ptr, TypeKind k) {
        switch (k) {
            case TypeKind::I8: text_ << "    movsbq " << mem_at(off, via_ptr) << ", %rax\n"; break;
            case TypeKind::I16: text_ << "    movswq " << mem_at(off, via_ptr) << ", %rax\n"; break;
            case TypeKind::I32: text_ << "    movslq " << mem_at(off, via_ptr) << ", %rax\n"; break;
            case TypeKind::U8: case TypeKind::Bool:
                text_ << "    movzbq " << mem_at(off, via_ptr) << ", %rax\n"; break;
            case TypeKind::U16: text_ << "    movzwq " << mem_at(off, via_ptr) << ", %rax\n"; break;
            case TypeKind::U32: case TypeKind::Char:
                text_ << "    movl " << mem_at(off, via_ptr) << ", %eax\n"; break;
            default: text_ << "    movq " << mem_at(off, via_ptr) << ", %rax\n"; break;
        }
    }

    // Width-aware scalar load from an arbitrary base expression (e.g. "(%rax)").
    void load_scalar_reg(const std::string& base, TypeKind k) {
        switch (k) {
            case TypeKind::I8: text_ << "    movsbq " << base << ", %rax\n"; break;
            case TypeKind::I16: text_ << "    movswq " << base << ", %rax\n"; break;
            case TypeKind::I32: text_ << "    movslq " << base << ", %rax\n"; break;
            case TypeKind::U8: case TypeKind::Bool:
                text_ << "    movzbq " << base << ", %rax\n"; break;
            case TypeKind::U16: text_ << "    movzwq " << base << ", %rax\n"; break;
            case TypeKind::U32: case TypeKind::Char:
                text_ << "    movl " << base << ", %eax\n"; break;
            default: text_ << "    movq " << base << ", %rax\n"; break;
        }
    }

    void store_scalar_at(int off, bool via_ptr, TypeKind k) {
        switch (k) {
            case TypeKind::I8: case TypeKind::U8: case TypeKind::Bool:
                text_ << "    movb %al, " << mem_at(off, via_ptr) << "\n"; break;
            case TypeKind::I16: case TypeKind::U16:
                text_ << "    movw %ax, " << mem_at(off, via_ptr) << "\n"; break;
            case TypeKind::I32: case TypeKind::U32: case TypeKind::Char:
                text_ << "    movl %eax, " << mem_at(off, via_ptr) << "\n"; break;
            default: text_ << "    movq %rax, " << mem_at(off, via_ptr) << "\n"; break;
        }
    }

    // Stores the value produced by eval_operand (%rax/%rdx for str, %xmm0 for floats).
    void store_value_at(int off, bool via_ptr, TypeKind k) {
        if (k == TypeKind::Str) {
            text_ << "    movq %rax, " << mem_at(off, via_ptr) << "\n";
            text_ << "    movq %rdx, " << mem_at(off + 8, via_ptr) << "\n";
        } else if (is_float(k)) {
            text_ << "    mov" << (k == TypeKind::F32 ? "ss" : "sd") << " %xmm0, "
                  << mem_at_float(off, via_ptr) << "\n";
        } else {
            store_scalar_at(off, via_ptr, k);
        }
    }

    bool load_place(const MirPlace& p) {
        int off = 0;
        TypeId t = 0;
        bool via_ptr = false;
        if (!resolve_place(p, off, t, via_ptr)) return false;
        TypeKind k = kind(t);
        if (k == TypeKind::Str) {
            text_ << "    movq " << mem_at(off, via_ptr) << ", %rax\n";
            text_ << "    movq " << mem_at(off + 8, via_ptr) << ", %rdx\n";
            return true;
        }
        if (is_float(k)) {
            text_ << "    mov" << (k == TypeKind::F32 ? "ss" : "sd") << " "
                  << mem_at_float(off, via_ptr) << ", %xmm0\n";
            return true;
        }
        if (k == TypeKind::Enum && !sem_.enums[sem_.types[t].decl_id].has_payload) {
            text_ << "    movl " << mem_at(off, via_ptr) << ", %eax\n";
            return true;
        }
        if (is_pointer_local_kind(k)) {
            text_ << "    movq " << mem_at(off, via_ptr) << ", %rax\n";
            return true;
        }
        if (!is_integer(k) && k != TypeKind::Unit) {
            return fail("native backend: aggregate value load is not supported yet");
        }
        load_scalar_at(off, via_ptr, k);
        return true;
    }

    bool store_lhs(const MirPlace& lhs) {
        int off = 0;
        TypeId t = 0;
        bool via_ptr = false;
        if (!resolve_place(lhs, off, t, via_ptr)) return false;
        TypeKind k = kind(t);
        if (is_float(k)) {
            text_ << "    mov" << (k == TypeKind::F32 ? "ss" : "sd") << " %xmm0, "
                  << mem_at_float(off, via_ptr) << "\n";
            return true;
        }
        if (k == TypeKind::Str) {
            text_ << "    movq %rax, " << mem_at(off, via_ptr) << "\n";
            text_ << "    movq %rdx, " << mem_at(off + 8, via_ptr) << "\n";
            return true;
        }
        if (k == TypeKind::Enum && !sem_.enums[sem_.types[t].decl_id].has_payload) {
            text_ << "    movl %eax, " << mem_at(off, via_ptr) << "\n";
            return true;
        }
        if (is_pointer_local_kind(k)) {
            text_ << "    movq %rax, " << mem_at(off, via_ptr) << "\n";
            return true;
        }
        if (!is_integer(k) && k != TypeKind::Unit) {
            return fail("native backend: aggregate value store is not supported yet");
        }
        store_scalar_at(off, via_ptr, k);
        return true;
    }

    void emit_copy_places(int soff, bool sptr, int doff, bool dptr, int size) {
        int i = 0;
        for (; i + 8 <= size; i += 8) {
            text_ << "    movq " << mem_at(soff + i, sptr) << ", %rax\n";
            text_ << "    movq %rax, " << mem_at(doff + i, dptr) << "\n";
        }
        for (; i < size; ++i) {
            text_ << "    movb " << mem_at(soff + i, sptr) << ", %al\n";
            text_ << "    movb %al, " << mem_at(doff + i, dptr) << "\n";
        }
    }

    void zero_range(int off, int size, bool via_ptr) {
        if (size <= 0) size = 8;
        int i = 0;
        for (; i + 8 <= size; i += 8)
            text_ << "    movq $0, " << mem_at(off + i, via_ptr) << "\n";
        for (; i < size; ++i)
            text_ << "    movb $0, " << mem_at(off + i, via_ptr) << "\n";
    }

    // Number of 8-byte scratch slots needed to stage one value of this type.
    size_t scratch_slots_for_type(TypeId t) {
        if (t == kInvalidId || t >= sem_.types.size()) return 1;
        const uint32_t sz = layouts_.of(t).size;
        return std::max<size_t>(1, (sz + 7) / 8);
    }

    // Stores an operand value into an aggregate field/payload slot. Scalars,
    // floats and strings go through eval_operand + store_value_at; aggregate
    // values are copied byte-exact from their source place (or zeroed and
    // tagged for unit-only constants). `doff`/`dptr` describe the destination.
    bool emit_value_into(TypeId tid, int doff, bool dptr, const MirOperand& op) {
        TypeKind k = kind(tid);
        if (is_aggregate_kind(k)) {
            if (op.kind == MirOperandKind::Const) {
                const MirConst& c = op.constant;
                if (c.kind == MirConstKind::EnumUnitTag) {
                    zero_range(doff, static_cast<int>(layouts_.of(tid).size), dptr);
                    text_ << "    movl $" << sem_.enums[c.enum_idx].variants[c.variant_idx].tag
                          << ", " << mem_at(doff, dptr) << "\n";
                    return true;
                }
                if (c.kind == MirConstKind::OptionNone) {
                    zero_range(doff, static_cast<int>(layouts_.of(tid).size), dptr);
                    return true;
                }
                return fail("native backend: unsupported nested aggregate constant");
            }
            if (op.kind == MirOperandKind::Copy || op.kind == MirOperandKind::Move) {
                int soff = 0; TypeId stype = 0; bool sptr = false;
                if (!resolve_place(op.place, soff, stype, sptr)) return false;
                if (sptr && dptr)
                    return fail("native backend: nested aggregate copy through two derefs is not supported yet");
                const int size = static_cast<int>(layouts_.of(tid).size);
                int i = 0;
                for (; i + 8 <= size; i += 8) {
                    text_ << "    movq " << mem_at(soff + i, sptr) << ", %rax\n";
                    text_ << "    movq %rax, " << mem_at(doff + i, dptr) << "\n";
                }
                for (; i < size; ++i) {
                    text_ << "    movb " << mem_at(soff + i, sptr) << ", %al\n";
                    text_ << "    movb %al, " << mem_at(doff + i, dptr) << "\n";
                }
                return true;
            }
            return fail("native backend: unsupported nested aggregate operand");
        }
        if (!eval_operand(op)) return false;
        store_value_at(doff, dptr, k);
        return true;
    }

    bool emit_aggregate_assign(const MirPlace& lhs, const MirRvalue& rv) {
        int off = 0; TypeId t = 0; bool via_ptr = false;
        if (!resolve_place(lhs, off, t, via_ptr)) return false;
        zero_range(off, static_cast<int>(layouts_.of(t).size), via_ptr);
        switch (rv.kind) {
            case MirRvalueKind::StructLit: {
                const auto& ti = sem_.types[t];
                if (ti.kind != TypeKind::Struct) return fail("native backend: struct literal with non-struct place");
                const auto& st = sem_.structs[ti.decl_id];
                for (const auto& fi : rv.fields) {
                    TypeId ft = 0;
                    for (const auto& f : st.fields)
                        if (f.name == fi.name) ft = f.type_id;
                    int foff = off + static_cast<int>(layouts_.field_offset(t, fi.name));
                    if (!emit_value_into(ft, foff, via_ptr, fi.value)) return false;
                }
                return true;
            }
            case MirRvalueKind::VariantCtor: {
                const auto& en = sem_.enums[rv.target_id];
                const auto& v = en.variants[rv.variant_idx];
                text_ << "    movl $" << v.tag << ", " << mem_at(off, via_ptr) << "\n";
                if (v.payload_type != kInvalidId && v.payload_type != sem_.unit_type()) {
                    int poff = off + static_cast<int>(layouts_.enum_payload_offset(t, "v_" + v.name));
                    if (!emit_value_into(v.payload_type, poff, via_ptr, rv.a)) return false;
                }
                return true;
            }
            case MirRvalueKind::OptionSome: {
                text_ << "    movb $1, " << mem_at(off, via_ptr) << "\n";
                TypeId et = sem_.types[t].elem_type;
                if (et != sem_.unit_type()) {
                    if (!emit_value_into(et, off + static_cast<int>(layouts_.option_value_offset(t)),
                                          via_ptr, rv.a)) return false;
                }
                return true;
            }
            case MirRvalueKind::ResultOk:
            case MirRvalueKind::ResultErr: {
                const bool is_ok = rv.kind == MirRvalueKind::ResultOk;
                text_ << "    movb $" << (is_ok ? 1 : 0) << ", " << mem_at(off, via_ptr) << "\n";
                TypeId pt = is_ok ? sem_.types[t].elem_type : sem_.types[t].err_type;
                if (pt != sem_.unit_type()) {
                    if (!emit_value_into(pt, off + static_cast<int>(layouts_.result_data_offset(t)),
                                          via_ptr, rv.a)) return false;
                }
                return true;
            }
            default:
                return fail("native backend: unsupported aggregate rvalue");
        }
    }

    bool emit_float_binop(BinOp op, TypeKind k) {
        const char* sfx = (k == TypeKind::F32) ? "ss" : "sd";
        switch (op) {
            case BinOp::Add:
                text_ << "    add" << sfx << " %xmm1, %xmm0\n";
                return true;
            case BinOp::Mul:
                text_ << "    mul" << sfx << " %xmm1, %xmm0\n";
                return true;
            case BinOp::Sub:
                text_ << "    sub" << sfx << " %xmm0, %xmm1\n    movaps %xmm1, %xmm0\n";
                return true;
            case BinOp::Div:
                text_ << "    div" << sfx << " %xmm0, %xmm1\n    movaps %xmm1, %xmm0\n";
                return true;
            case BinOp::Mod:
                text_ << "    movaps %xmm0, %xmm2\n";
                text_ << "    movaps %xmm1, %xmm0\n";
                text_ << "    movaps %xmm2, %xmm1\n";
                text_ << "    call " << (k == TypeKind::F32 ? "fmodf@PLT" : "fmod@PLT") << "\n";
                return true;
            case BinOp::Eq:
                text_ << "    ucomi" << sfx << " %xmm0, %xmm1\n";
                text_ << "    sete %al\n    setnp %cl\n    andb %cl, %al\n    movzbl %al, %eax\n";
                return true;
            case BinOp::Ne:
                text_ << "    ucomi" << sfx << " %xmm0, %xmm1\n";
                text_ << "    setne %al\n    setp %cl\n    orb %cl, %al\n    movzbl %al, %eax\n";
                return true;
            case BinOp::Gt:
                text_ << "    ucomi" << sfx << " %xmm0, %xmm1\n";
                text_ << "    seta %al\n    movzbl %al, %eax\n";
                return true;
            case BinOp::Ge:
                text_ << "    ucomi" << sfx << " %xmm0, %xmm1\n";
                text_ << "    setae %al\n    movzbl %al, %eax\n";
                return true;
            case BinOp::Lt:
                text_ << "    ucomi" << sfx << " %xmm1, %xmm0\n";
                text_ << "    seta %al\n    movzbl %al, %eax\n";
                return true;
            case BinOp::Le:
                text_ << "    ucomi" << sfx << " %xmm1, %xmm0\n";
                text_ << "    setae %al\n    movzbl %al, %eax\n";
                return true;
            default:
                return fail("native backend: unsupported float binary operator");
        }
    }

    bool emit_binop(BinOp op, TypeKind k) {
        if (is_float(k)) return emit_float_binop(op, k);
        const bool sgn = is_signed(k);
        switch (op) {
            case BinOp::Add:
                text_ << "    addq %r10, %rax\n";
                return true;
            case BinOp::Sub:
                text_ << "    movq %rax, %rcx\n    movq %r10, %rax\n    subq %rcx, %rax\n";
                return true;
            case BinOp::Mul:
                text_ << "    imulq %r10, %rax\n";
                return true;
            case BinOp::Div:
            case BinOp::Mod:
                text_ << "    movq %rax, %rcx\n    movq %r10, %rax\n";
                if (sgn) text_ << "    cqto\n    idivq %rcx\n";
                else text_ << "    xorl %edx, %edx\n    divq %rcx\n";
                if (op == BinOp::Mod) text_ << "    movq %rdx, %rax\n";
                return true;
            case BinOp::BitAnd:
            case BinOp::And:
                text_ << "    andq %r10, %rax\n";
                return true;
            case BinOp::BitOr:
            case BinOp::Or:
                text_ << "    orq %r10, %rax\n";
                return true;
            case BinOp::BitXor:
                text_ << "    xorq %r10, %rax\n";
                return true;
            case BinOp::Eq:
                text_ << "    cmpq %rax, %r10\n    sete %al\n    movzbq %al, %rax\n";
                return true;
            case BinOp::Ne:
                text_ << "    cmpq %rax, %r10\n    setne %al\n    movzbq %al, %rax\n";
                return true;
            case BinOp::Lt:
                text_ << "    cmpq %rax, %r10\n    set" << (sgn ? "l" : "b") << " %al\n    movzbq %al, %rax\n";
                return true;
            case BinOp::Le:
                text_ << "    cmpq %rax, %r10\n    set" << (sgn ? "le" : "be") << " %al\n    movzbq %al, %rax\n";
                return true;
            case BinOp::Gt:
                text_ << "    cmpq %rax, %r10\n    set" << (sgn ? "g" : "a") << " %al\n    movzbq %al, %rax\n";
                return true;
            case BinOp::Ge:
                text_ << "    cmpq %rax, %r10\n    set" << (sgn ? "ge" : "ae") << " %al\n    movzbq %al, %rax\n";
                return true;
            default:
                return fail("native backend: unsupported binary operator");
        }
    }

    // Immediate right operand form of emit_binop: the left operand is in %rax.
    // Returns false when there is no immediate form (Div/Mod, non-integer
    // kinds, or an immediate outside the signed 32-bit range) so the caller
    // falls back to the general register path.
    bool emit_binop_imm(BinOp op, int64_t imm, TypeKind k) {
        if (is_float(k) || !fits_int32(imm)) return false;
        const bool sgn = is_signed(k);
        const std::string v = std::to_string(imm);
        switch (op) {
            case BinOp::Add:
                text_ << "    addq $" << v << ", %rax\n";
                return true;
            case BinOp::Sub:
                text_ << "    subq $" << v << ", %rax\n";
                return true;
            case BinOp::Mul:
                text_ << "    imulq $" << v << ", %rax\n";
                return true;
            case BinOp::BitAnd:
            case BinOp::And:
                text_ << "    andq $" << v << ", %rax\n";
                return true;
            case BinOp::BitOr:
            case BinOp::Or:
                text_ << "    orq $" << v << ", %rax\n";
                return true;
            case BinOp::BitXor:
                text_ << "    xorq $" << v << ", %rax\n";
                return true;
            case BinOp::Eq:
                text_ << "    cmpq $" << v << ", %rax\n    sete %al\n    movzbq %al, %rax\n";
                return true;
            case BinOp::Ne:
                text_ << "    cmpq $" << v << ", %rax\n    setne %al\n    movzbq %al, %rax\n";
                return true;
            case BinOp::Lt:
                text_ << "    cmpq $" << v << ", %rax\n    set" << (sgn ? "l" : "b") << " %al\n    movzbq %al, %rax\n";
                return true;
            case BinOp::Le:
                text_ << "    cmpq $" << v << ", %rax\n    set" << (sgn ? "le" : "be") << " %al\n    movzbq %al, %rax\n";
                return true;
            case BinOp::Gt:
                text_ << "    cmpq $" << v << ", %rax\n    set" << (sgn ? "g" : "a") << " %al\n    movzbq %al, %rax\n";
                return true;
            case BinOp::Ge:
                text_ << "    cmpq $" << v << ", %rax\n    set" << (sgn ? "ge" : "ae") << " %al\n    movzbq %al, %rax\n";
                return true;
            default:
                return false;
        }
    }

    bool emit_unop(UnOp op, TypeKind k) {
        if (is_float(k)) {
            if (op != UnOp::Neg) return fail("native backend: unsupported float unary operator");
            if (k == TypeKind::F32) {
                text_ << "    movl $0x80000000, %eax\n";
                text_ << "    movd %eax, %xmm1\n";
                text_ << "    xorps %xmm1, %xmm0\n";
            } else {
                text_ << "    movabsq $0x8000000000000000, %rax\n";
                text_ << "    movq %rax, %xmm1\n";
                text_ << "    xorpd %xmm1, %xmm0\n";
            }
            return true;
        }
        switch (op) {
            case UnOp::Neg:
                text_ << "    negq %rax\n";
                return true;
            case UnOp::Not:
                text_ << "    xorq $1, %rax\n";
                return true;
            case UnOp::BitNot:
                text_ << "    notq %rax\n";
                return true;
        }
        return fail("native backend: unknown unary operator");
    }

    bool emit_cast(TypeKind from, TypeKind target) {
        if (from == target && !is_integer(from) && from != TypeKind::Unit) return true;
        if (target == TypeKind::F32) {
            if (from == TypeKind::F32) return true;
            if (from == TypeKind::F64) { text_ << "    cvtsd2ss %xmm0, %xmm0\n"; return true; }
            if (is_integer(from)) { text_ << "    cvtsi2ssq %rax, %xmm0\n"; return true; }
            return fail("native backend: unsupported cast to f32");
        }
        if (target == TypeKind::F64) {
            if (from == TypeKind::F64) return true;
            if (from == TypeKind::F32) { text_ << "    cvtss2sd %xmm0, %xmm0\n"; return true; }
            if (is_integer(from)) { text_ << "    cvtsi2sdq %rax, %xmm0\n"; return true; }
            return fail("native backend: unsupported cast to f64");
        }
        if (from == TypeKind::F32) text_ << "    cvttss2siq %xmm0, %rax\n";
        else if (from == TypeKind::F64) text_ << "    cvttsd2siq %xmm0, %rax\n";
        switch (target) {
            case TypeKind::I8: text_ << "    movsbq %al, %rax\n"; return true;
            case TypeKind::I16: text_ << "    movswq %ax, %rax\n"; return true;
            case TypeKind::I32: text_ << "    movslq %eax, %rax\n"; return true;
            case TypeKind::U8: text_ << "    movzbq %al, %rax\n"; return true;
            case TypeKind::U16: text_ << "    movzwq %ax, %rax\n"; return true;
            case TypeKind::U32: text_ << "    movl %eax, %eax\n"; return true;
            case TypeKind::Bool:
                text_ << "    testq %rax, %rax\n    setne %al\n    movzbq %al, %rax\n";
                return true;
            case TypeKind::Char:
                text_ << "    movl %eax, %eax\n";
                return true;
            case TypeKind::Unit:
                text_ << "    xorl %eax, %eax\n";
                return true;
            case TypeKind::I64: case TypeKind::Isize:
            case TypeKind::U64: case TypeKind::Usize:
                return true;
            default:
                return fail("native backend: unsupported cast target");
        }
    }

    void emit_source_loc(Span span) {
        if (span.start >= 0x80000000u || prog_.line_starts.empty()) return;
        const uint32_t line = prog_.line_of(span.start);
        const uint32_t line_start = prog_.line_starts[line - 1];
        const uint32_t col = span.start >= line_start ? span.start - line_start + 1 : 1;
        if (line == last_loc_line_ && col == last_loc_col_) return;
        last_loc_line_ = line;
        last_loc_col_ = col;
        text_ << "    .loc 1 " << line << " " << col << "\n";
    }

    bool emit_print(const MirStmt& st) {
        const TypeKind k = kind(st.op.type_id);
        if (k == TypeKind::Str) {
            if (!eval_operand(st.op)) return false;
            if (target_os_ == NativeTargetOS::Windows) {
                text_ << "    pushq %rax\n";
                text_ << "    subq $8, %rsp\n";
                text_ << "    call .Lrime_win_stdout\n";
                text_ << "    addq $8, %rsp\n";
                text_ << "    popq %rdi\n";
                text_ << "    movq %rax, %rcx\n";
                text_ << "    movl $1, %esi\n";
            } else {
                text_ << "    movq %rax, %rdi\n";
                text_ << "    movl $1, %esi\n";
                text_ << "    movq stdout@GOTPCREL(%rip), %rax\n    movq (%rax), %rcx\n";
            }
            text_ << "    call fwrite@PLT\n";
            if (st.newline) text_ << "    movl $10, %edi\n    call putchar@PLT\n";
            return true;
        }
        if (is_float(k)) {
            if (!eval_operand(st.op)) return false;
            if (k == TypeKind::F32) text_ << "    cvtss2sd %xmm0, %xmm0\n";
            text_ << "    leaq " << (st.newline ? ".Lfmt_g_nl" : ".Lfmt_g") << "(%rip), %rdi\n";
            text_ << "    movl $1, %eax\n    call printf@PLT\n";
            return true;
        }
        if (!eval_operand(st.op)) return false;
        if (k == TypeKind::Bool) {
            text_ << "    leaq .Ltrue(%rip), %rsi\n";
            text_ << "    leaq .Lfalse(%rip), %rdx\n";
            text_ << "    testq %rax, %rax\n";
            text_ << "    cmoveq %rdx, %rsi\n";
            text_ << "    leaq " << (st.newline ? ".Lfmt_s_nl" : ".Lfmt_s") << "(%rip), %rdi\n";
            text_ << "    xorl %eax, %eax\n    call printf@PLT\n";
            return true;
        }
        if (k == TypeKind::Char) {
            text_ << "    movl %eax, %esi\n";
            text_ << "    leaq " << (st.newline ? ".Lfmt_c_nl" : ".Lfmt_c") << "(%rip), %rdi\n";
            text_ << "    xorl %eax, %eax\n    call printf@PLT\n";
            return true;
        }
        if (k == TypeKind::CStr) {
            const std::string l_nonnull = ".Lcstr_nn" + std::to_string(local_label_++);
            text_ << "    movq %rax, %rsi\n";
            text_ << "    testq %rax, %rax\n";
            text_ << "    jne " << l_nonnull << "\n";
            text_ << "    leaq .Lnull(%rip), %rsi\n";
            text_ << l_nonnull << ":\n";
            text_ << "    leaq " << (st.newline ? ".Lfmt_s_nl" : ".Lfmt_s") << "(%rip), %rdi\n";
            text_ << "    xorl %eax, %eax\n    call printf@PLT\n";
            return true;
        }
        if (!is_integer(k) && k != TypeKind::Enum && !is_pointer_local_kind(k))
            return fail("native backend: unsupported print type");
        const bool sgn = !is_integer(k) || is_signed(k);
        text_ << "    movq %rax, %rsi\n";
        if (sgn) text_ << "    leaq " << (st.newline ? ".Lfmt_i64_nl" : ".Lfmt_i64") << "(%rip), %rdi\n";
        else text_ << "    leaq " << (st.newline ? ".Lfmt_u64_nl" : ".Lfmt_u64") << "(%rip), %rdi\n";
        text_ << "    xorl %eax, %eax\n    call printf@PLT\n";
        return true;
    }

    bool emit_term(const MirTerminator& t) {
        switch (t.kind) {
            case MirTermKind::None:
                return true;
            case MirTermKind::Goto:
                text_ << "    jmp " << bb_label(t.target) << "\n";
                return true;
            case MirTermKind::Branch:
                if (!eval_operand(t.cond)) return false;
                text_ << "    testq %rax, %rax\n";
                text_ << "    jne " << bb_label(t.target) << "\n";
                text_ << "    jmp " << bb_label(t.else_target) << "\n";
                return true;
            case MirTermKind::Return:
                if (t.has_ret_val) {
                    if (kind(t.ret_val.type_id) == TypeKind::Str) {
                        if (t.ret_val.kind == MirOperandKind::Const && t.ret_val.constant.kind == MirConstKind::Str) {
                            std::string lbl = str_label_for(t.ret_val.constant.text);
                            text_ << "    leaq " << lbl << "(%rip), %rax\n";
                            text_ << "    movq $" << lbl << "_len, %rdx\n";
                        } else if (t.ret_val.kind == MirOperandKind::Copy || t.ret_val.kind == MirOperandKind::Move) {
                            int off = 0; TypeId pt = 0; bool via_ptr = false;
                            if (!resolve_place(t.ret_val.place, off, pt, via_ptr)) return false;
                            text_ << "    movq " << mem_at(off, via_ptr) << ", %rax\n";
                            text_ << "    movq " << mem_at(off + 8, via_ptr) << ", %rdx\n";
                        } else {
                            return fail("native backend: unsupported str return value");
                        }
                    } else if (is_aggregate_kind(kind(t.ret_val.type_id))) {
                        TypeId rt = t.ret_val.type_id;
                        std::vector<AbiPart> parts;
                        if (!classify_aggregate(rt, parts)) {
                            // MEMORY class: copy into the hidden buffer passed in %rdi.
                            if (!is_memory_aggregate(rt))
                                return fail("native backend: unsupported aggregate return value");
                            const int size = static_cast<int>(layouts_.of(rt).size);
                            if ((t.ret_val.kind == MirOperandKind::Copy || t.ret_val.kind == MirOperandKind::Move) &&
                                t.ret_val.place.proj.empty()) {
                                text_ << "    movq " << mem(sret_slot_) << ", %r11\n";
                                LocalId lid = t.ret_val.place.local;
                                for (int i = 0; i + 8 <= size; i += 8) {
                                    text_ << "    movq " << mem(slot_[lid] + i) << ", %rax\n";
                                    text_ << "    movq %rax, " << i << "(%r11)\n";
                                }
                                for (int i = (size / 8) * 8; i < size; ++i) {
                                    text_ << "    movb " << mem(slot_[lid] + i) << ", %al\n";
                                    text_ << "    movb %al, " << i << "(%r11)\n";
                                }
                            } else if (t.ret_val.kind == MirOperandKind::Copy || t.ret_val.kind == MirOperandKind::Move) {
                                // Source place may involve projections or a deref (%r11).
                                // Keep the sret pointer in %r10 so %r11 stays the source base.
                                int off = 0; TypeId pt = 0; bool via_ptr = false;
                                if (!resolve_place(t.ret_val.place, off, pt, via_ptr)) return false;
                                text_ << "    movq " << mem(sret_slot_) << ", %r10\n";
                                for (int i = 0; i + 8 <= size; i += 8) {
                                    text_ << "    movq " << mem_at(off + i, via_ptr) << ", %rax\n";
                                    text_ << "    movq %rax, " << i << "(%r10)\n";
                                }
                                for (int i = (size / 8) * 8; i < size; ++i) {
                                    text_ << "    movb " << mem_at(off + i, via_ptr) << ", %al\n";
                                    text_ << "    movb %al, " << i << "(%r10)\n";
                                }
                            } else if (t.ret_val.kind == MirOperandKind::Const &&
                                       (t.ret_val.constant.kind == MirConstKind::OptionNone ||
                                        t.ret_val.constant.kind == MirConstKind::EnumUnitTag)) {
                                text_ << "    movq " << mem(sret_slot_) << ", %r11\n";
                                for (int i = 0; i + 8 <= size; i += 8)
                                    text_ << "    movq $0, " << i << "(%r11)\n";
                                for (int i = (size / 8) * 8; i < size; ++i)
                                    text_ << "    movb $0, " << i << "(%r11)\n";
                                if (t.ret_val.constant.kind == MirConstKind::EnumUnitTag) {
                                    const MirConst& c = t.ret_val.constant;
                                    text_ << "    movl $" << sem_.enums[c.enum_idx].variants[c.variant_idx].tag
                                          << ", 0(%r11)\n";
                                }
                            } else {
                                return fail("native backend: unsupported aggregate return value");
                            }
                            text_ << "    movq " << mem(sret_slot_) << ", %rax\n";
                        } else {
                            int int_idx = 0;
                            int sse_idx = 0;
                            if (t.ret_val.kind == MirOperandKind::Const &&
                                (t.ret_val.constant.kind == MirConstKind::EnumUnitTag ||
                                 t.ret_val.constant.kind == MirConstKind::OptionNone)) {
                                const MirConst& c = t.ret_val.constant;
                                int64_t tag = 0;
                                if (c.kind == MirConstKind::EnumUnitTag)
                                    tag = sem_.enums[c.enum_idx].variants[c.variant_idx].tag;
                                text_ << "    xorl %eax, %eax\n";
                                text_ << "    xorl %edx, %edx\n";
                                text_ << "    xorpd %xmm0, %xmm0\n";
                                text_ << "    xorpd %xmm1, %xmm1\n";
                                if (tag != 0) text_ << "    movq $" << tag << ", %rax\n";
                            } else if (t.ret_val.kind == MirOperandKind::Copy || t.ret_val.kind == MirOperandKind::Move) {
                                int off = 0; TypeId pt = 0; bool via_ptr = false;
                                if (!resolve_place(t.ret_val.place, off, pt, via_ptr)) return false;
                                for (const AbiPart& part : parts) {
                                    if (part.sse) {
                                        text_ << "    movsd " << mem_at(off + part.offset, via_ptr) << ", %xmm" << sse_idx << "\n";
                                        ++sse_idx;
                                    } else {
                                        text_ << "    movq " << mem_at(off + part.offset, via_ptr) << ", "
                                              << (int_idx == 0 ? "%rax" : "%rdx") << "\n";
                                        ++int_idx;
                                    }
                                }
                            } else {
                                return fail("native backend: unsupported aggregate return value");
                            }
                        }
                    } else if (!eval_operand(t.ret_val)) return false;
                }
                text_ << "    jmp " << ret_label() << "\n";
                return true;
            case MirTermKind::Call: {
                const FnSig& sig = sem_.functions[t.fn_idx];
                struct StackItem { int size; int kind; int src; int64_t tag; };  // kind: 0 scratch, 1 local, 2 zero, 3 tag
                struct Staged { int off; int reg; int kind; bool direct; };  // kind: 0 int, 1 str, 2 f32, 3 f64, 4 sse eightbyte
                std::vector<Staged> staged;
                // True for a bare local value operand (not address-taken, not an
                // inout pointer) that can be loaded straight into an argument register.
                auto bare_value_local = [&](const MirOperand& a) {
                    if (a.kind != MirOperandKind::Copy &&
                        a.kind != MirOperandKind::Move)
                        return false;
                    if (!a.place.proj.empty()) return false;
                    const MirLocal& loc = fn_.locals[a.place.local];
                    return !loc.is_inout && !loc.is_arena && !loc.is_conc_scope;
                };
                std::vector<StackItem> stack_items;
                const bool win_ext = sig.is_extern && target_os_ == NativeTargetOS::Windows;
                bool sret = is_memory_aggregate(sig.ret_type);
                if (win_ext && is_aggregate_kind(kind(sig.ret_type)) &&
                    layouts_.of(sig.ret_type).size > 8) {
                    sret = true;
                }
                if (sret && (!t.has_call_dest || !t.call_dest.proj.empty()))
                    return fail("native backend: unsupported large aggregate call destination");
                auto count_int = [](const std::vector<AbiPart>& parts) {
                    int n = 0;
                    for (const AbiPart& p : parts) if (!p.sse) ++n;
                    return n;
                };
                auto count_sse = [](const std::vector<AbiPart>& parts) {
                    int n = 0;
                    for (const AbiPart& p : parts) if (p.sse) ++n;
                    return n;
                };
                int regs_used = sret ? 1 : 0;
                int xregs_used = 0;
                int scratch_slots = 0;
                if (win_ext) {
                    int win_slot_used = sret ? 1 : 0;
                    auto stage_gp = [&](int off, bool direct) {
                        if (win_slot_used < 4) {
                            staged.push_back({off, win_slot_used, 0, direct});
                            ++win_slot_used;
                        } else {
                            stack_items.push_back({8, 0, off, 0});
                        }
                    };
                    auto copy_agg_to_scratch = [&](const MirOperand& arg, int size, int off) -> bool {
                        const int slots = (size + 7) / 8;
                        for (int i = 0; i < slots; ++i)
                            text_ << "    movq $0, " << mem(off + i * 8) << "\n";
                        if (arg.kind == MirOperandKind::Copy || arg.kind == MirOperandKind::Move) {
                            if (arg.place.proj.empty()) {
                                const int src = slot_[arg.place.local];
                                for (int i = 0; i + 8 <= size; i += 8) {
                                    text_ << "    movq " << mem(src + i) << ", %rax\n";
                                    text_ << "    movq %rax, " << mem(off + i) << "\n";
                                }
                                for (int i = (size / 8) * 8; i < size; ++i) {
                                    text_ << "    movb " << mem(src + i) << ", %al\n";
                                    text_ << "    movb %al, " << mem(off + i) << "\n";
                                }
                            } else {
                                if (!emit_addr_of_reg(arg.place, "%r11")) return false;
                                for (int i = 0; i + 8 <= size; i += 8) {
                                    text_ << "    movq " << i << "(%r11), %rax\n";
                                    text_ << "    movq %rax, " << mem(off + i) << "\n";
                                }
                                for (int i = (size / 8) * 8; i < size; ++i) {
                                    text_ << "    movb " << i << "(%r11), %al\n";
                                    text_ << "    movb %al, " << mem(off + i) << "\n";
                                }
                            }
                        } else if (arg.kind == MirOperandKind::Const &&
                                   arg.constant.kind == MirConstKind::EnumUnitTag) {
                            const MirConst& c = arg.constant;
                            const int64_t tag = sem_.enums[c.enum_idx].variants[c.variant_idx].tag;
                            text_ << "    movl $" << tag << ", " << mem(off) << "\n";
                        } else if (arg.kind == MirOperandKind::Const &&
                                   arg.constant.kind == MirConstKind::OptionNone) {
                            // Already zero-initialized above.
                        } else {
                            return false;
                        }
                        return true;
                    };
                    for (const MirOperand& arg : t.args) {
                        TypeKind ak = kind(arg.type_id);
                        if (arg.kind == MirOperandKind::AddrOf) {
                            if (!emit_addr_of(arg.place)) return false;
                            int off = scratch_ + scratch_slots * 8;
                            ++scratch_slots;
                            text_ << "    movq %rax, " << mem(off) << "\n";
                            stage_gp(off, false);
                        } else if (is_float(ak)) {
                            if (!eval_operand(arg)) return false;
                            int off = scratch_ + scratch_slots * 8;
                            ++scratch_slots;
                            text_ << "    mov" << (ak == TypeKind::F32 ? "ss" : "sd")
                                  << " %xmm0, " << mem(off) << "\n";
                            if (win_slot_used < 4) {
                                staged.push_back({off, win_slot_used,
                                                   ak == TypeKind::F32 ? 2 : 3, false});
                                ++win_slot_used;
                            } else {
                                stack_items.push_back({8, 0, off, 0});
                            }
                        } else if (ak == TypeKind::Str) {
                            if (!eval_operand(arg)) return false;
                            int off = scratch_ + scratch_slots * 8;
                            ++scratch_slots;
                            text_ << "    movq %rax, " << mem(off) << "\n";
                            stage_gp(off, false);
                        } else if (is_aggregate_kind(ak)) {
                            int size = static_cast<int>(layouts_.of(arg.type_id).size);
                            if (size < 1) size = 1;
                            int off = scratch_ + scratch_slots * 8;
                            scratch_slots += (size + 7) / 8;
                            if (!copy_agg_to_scratch(arg, size, off))
                                return fail("native backend: unsupported aggregate call argument");
                            if (size <= 8) {
                                stage_gp(off, false);
                            } else if (win_slot_used < 4) {
                                staged.push_back({off, win_slot_used, 5, false});
                                ++win_slot_used;
                            } else {
                                int poff = scratch_ + scratch_slots * 8;
                                ++scratch_slots;
                                text_ << "    leaq " << mem(off) << ", %rax\n";
                                text_ << "    movq %rax, " << mem(poff) << "\n";
                                stack_items.push_back({8, 0, poff, 0});
                            }
                        } else {
                            if (!eval_operand(arg)) return false;
                            int off = scratch_ + scratch_slots * 8;
                            ++scratch_slots;
                            text_ << "    movq %rax, " << mem(off) << "\n";
                            stage_gp(off, false);
                        }
                    }
                } else
                for (const MirOperand& arg : t.args) {
                    TypeKind ak = kind(arg.type_id);
                    if (arg.kind == MirOperandKind::AddrOf) {
                        if (!emit_addr_of(arg.place)) return false;
                        int off = scratch_ + scratch_slots * 8;
                        ++scratch_slots;
                        text_ << "    movq %rax, " << mem(off) << "\n";
                        if (regs_used < 6) {
                            staged.push_back({off, regs_used, 0, false});
                            ++regs_used;
                        } else {
                            stack_items.push_back({8, 0, off, 0});
                        }
                    } else if (is_float(ak)) {
                        if (xregs_used < 8 && bare_value_local(arg)) {
                            staged.push_back({slot_[arg.place.local], xregs_used,
                                               ak == TypeKind::F32 ? 2 : 3, true});
                            ++xregs_used;
                        } else {
                            if (!eval_operand(arg)) return false;
                            int off = scratch_ + scratch_slots * 8;
                            ++scratch_slots;
                            text_ << "    mov" << (ak == TypeKind::F32 ? "ss" : "sd") << " %xmm0, "
                                  << mem(off) << "\n";
                            if (xregs_used < 8) {
                                staged.push_back({off, xregs_used, ak == TypeKind::F32 ? 2 : 3, false});
                                ++xregs_used;
                            } else {
                                stack_items.push_back({8, 0, off, 0});
                            }
                        }
                    } else if (ak == TypeKind::Str) {
                        if (regs_used + 2 <= 6 && bare_value_local(arg)) {
                            const int base = slot_[arg.place.local];
                            staged.push_back({base, regs_used, 1, true});
                            staged.push_back({base + 8, regs_used + 1, 1, true});
                            regs_used += 2;
                        } else {
                            int off0 = scratch_ + scratch_slots * 8;
                            int off1 = scratch_ + (scratch_slots + 1) * 8;
                            scratch_slots += 2;
                            if (!eval_operand(arg)) return false;
                            text_ << "    movq %rax, " << mem(off0) << "\n";
                            text_ << "    movq %rdx, " << mem(off1) << "\n";
                            const int halves[2] = {off0, off1};
                            for (int h = 0; h < 2; ++h) {
                                if (regs_used < 6) {
                                    staged.push_back({halves[h], regs_used, 1, false});
                                    ++regs_used;
                                } else {
                                    stack_items.push_back({8, 0, halves[h], 0});
                                }
                            }
                        }
                    } else if (is_aggregate_kind(ak)) {
                        TypeId atid = arg.type_id;
                        std::vector<AbiPart> parts;
                        const bool in_regs = classify_aggregate(atid, parts) &&
                                              regs_used + count_int(parts) <= 6 &&
                                              xregs_used + count_sse(parts) <= 8;
                        if (in_regs) {
                            if (bare_value_local(arg)) {
                                const int base = slot_[arg.place.local];
                                for (const AbiPart& part : parts) {
                                    if (part.sse) {
                                        staged.push_back({base + part.offset, xregs_used, 4, true});
                                        ++xregs_used;
                                    } else {
                                        staged.push_back({base + part.offset, regs_used, 0, true});
                                        ++regs_used;
                                    }
                                }
                            } else {
                                for (const AbiPart& part : parts) {
                                    int off = scratch_ + scratch_slots * 8;
                                    ++scratch_slots;
                                    if (arg.kind == MirOperandKind::Const &&
                                        (arg.constant.kind == MirConstKind::EnumUnitTag ||
                                         arg.constant.kind == MirConstKind::OptionNone)) {
                                        int64_t val = 0;
                                        if (arg.constant.kind == MirConstKind::EnumUnitTag && part.offset == 0)
                                            val = sem_.enums[arg.constant.enum_idx].variants[arg.constant.variant_idx].tag;
                                        text_ << "    movq $" << val << ", " << mem(off) << "\n";
                                    } else if (arg.kind == MirOperandKind::Copy || arg.kind == MirOperandKind::Move) {
                                        if (arg.place.proj.empty()) {
                                            LocalId lid = arg.place.local;
                                            text_ << "    movq " << mem(slot_[lid] + part.offset) << ", %rax\n";
                                        } else {
                                            if (!emit_addr_of_reg(arg.place, "%r11")) return false;
                                            text_ << "    movq " << part.offset << "(%r11), %rax\n";
                                        }
                                        text_ << "    movq %rax, " << mem(off) << "\n";
                                    } else {
                                        return fail("native backend: unsupported aggregate call argument");
                                    }
                                    if (part.sse) {
                                        staged.push_back({off, xregs_used, 4, false});
                                        ++xregs_used;
                                    } else {
                                        staged.push_back({off, regs_used, 0, false});
                                        ++regs_used;
                                    }
                                }
                            }
                        } else {
                            // MEMORY class (or no registers left): pass the bytes on the stack.
                            int size = static_cast<int>((layouts_.of(atid).size + 7) / 8) * 8;
                            if (size <= 0) size = 8;
                            if (arg.kind == MirOperandKind::Copy || arg.kind == MirOperandKind::Move) {
                                if (arg.place.proj.empty()) {
                                    stack_items.push_back({size, 1, slot_[arg.place.local], 0});
                                } else {
                                    if (!emit_addr_of_reg(arg.place, "%r11")) return false;
                                    int off = scratch_ + scratch_slots * 8;
                                    scratch_slots += (size + 7) / 8;
                                    for (int i = 0; i + 8 <= size; i += 8) {
                                        text_ << "    movq " << i << "(%r11), %rax\n";
                                        text_ << "    movq %rax, " << mem(off + i) << "\n";
                                    }
                                    for (int i = (size / 8) * 8; i < size; ++i) {
                                        text_ << "    movb " << i << "(%r11), %al\n";
                                        text_ << "    movb %al, " << mem(off + i) << "\n";
                                    }
                                    stack_items.push_back({size, 1, off, 0});
                                }
                            } else if (arg.kind == MirOperandKind::Const &&
                                       arg.constant.kind == MirConstKind::OptionNone) {
                                stack_items.push_back({size, 2, 0, 0});
                            } else if (arg.kind == MirOperandKind::Const &&
                                       arg.constant.kind == MirConstKind::EnumUnitTag) {
                                const MirConst& c = arg.constant;
                                stack_items.push_back({size, 3, 0,
                                    sem_.enums[c.enum_idx].variants[c.variant_idx].tag});
                            } else {
                                return fail("native backend: unsupported aggregate call argument");
                            }
                        }
                    } else {
                        const bool direct_scalar =
                            bare_value_local(arg) &&
                            (ak == TypeKind::I64 || ak == TypeKind::U64 ||
                             ak == TypeKind::Isize || ak == TypeKind::Usize ||
                             is_pointer_local_kind(ak));
                        if (regs_used < 6 && direct_scalar) {
                            staged.push_back({slot_[arg.place.local], regs_used, 0, true});
                            ++regs_used;
                        } else {
                            if (!eval_operand(arg)) return false;
                            int off = scratch_ + scratch_slots * 8;
                            ++scratch_slots;
                            text_ << "    movq %rax, " << mem(off) << "\n";
                            if (regs_used < 6) {
                                staged.push_back({off, regs_used, 0, false});
                                ++regs_used;
                            } else {
                                stack_items.push_back({8, 0, off, 0});
                            }
                        }
                    }
                }
                // Stack arguments (including MEMORY-class aggregates) are laid
                // out in order starting at 0(%rsp) on System V, or after the
                // 32-byte shadow space on Windows x64. Keep rsp 16-byte aligned.
                int total_bytes = 0;
                for (const StackItem& it : stack_items) total_bytes += it.size;
                const int alloc_bytes = win_ext ? 32 + total_bytes : total_bytes;
                const int pad = (16 - (alloc_bytes % 16)) % 16;
                if (alloc_bytes + pad > 0) {
                    text_ << "    subq $" << (alloc_bytes + pad) << ", %rsp\n";
                    int cursor = win_ext ? 32 : 0;
                    for (const StackItem& it : stack_items) {
                        if (it.kind == 0) {
                            text_ << "    movq " << mem(it.src) << ", %rax\n";
                            text_ << "    movq %rax, " << cursor << "(%rsp)\n";
                        } else if (it.kind == 1) {
                            for (int i = 0; i + 8 <= it.size; i += 8) {
                                text_ << "    movq " << mem(it.src + i) << ", %rax\n";
                                text_ << "    movq %rax, " << (cursor + i) << "(%rsp)\n";
                            }
                            for (int i = (it.size / 8) * 8; i < it.size; ++i) {
                                text_ << "    movb " << mem(it.src + i) << ", %al\n";
                                text_ << "    movb %al, " << (cursor + i) << "(%rsp)\n";
                            }
                        } else {
                            for (int i = 0; i + 8 <= it.size; i += 8)
                                text_ << "    movq $0, " << (cursor + i) << "(%rsp)\n";
                            for (int i = (it.size / 8) * 8; i < it.size; ++i)
                                text_ << "    movb $0, " << (cursor + i) << "(%rsp)\n";
                            if (it.kind == 3)
                                text_ << "    movl $" << it.tag << ", " << cursor << "(%rsp)\n";
                        }
                        cursor += it.size;
                    }
                }
                for (const Staged& a : staged) {
                    if (a.kind == 0 || a.kind == 1) {
                        text_ << "    movq "
                              << (a.direct ? mem_at(a.off, false) : mem(a.off))
                              << ", " << (win_ext ? kWinArgRegs64[a.reg] : kArgRegs64[a.reg]) << "\n";
                    } else if (a.kind == 5) {
                        text_ << "    leaq " << mem(a.off) << ", " << kWinArgRegs64[a.reg] << "\n";
                    } else if (a.kind == 4) {
                        text_ << "    movsd "
                              << (a.direct ? mem_at(a.off, false) : mem(a.off))
                              << ", %xmm" << a.reg << "\n";
                    } else {
                        text_ << "    mov" << (a.kind == 2 ? "ss" : "sd") << " "
                              << (a.direct ? mem_at_float(a.off, false) : mem(a.off))
                              << ", %xmm" << a.reg << "\n";
                    }
                }
                if (sret) text_ << "    leaq " << mem(slot_[t.call_dest.local]) << ", "
                                << (win_ext ? "%rcx" : "%rdi") << "\n";
                if (sig.is_extern) text_ << "    movl $" << xregs_used << ", %eax\n";
                text_ << "    call " << sig.c_name
                      << ((sig.is_extern && !win_ext) ? "@PLT" : "") << "\n";
                if (alloc_bytes + pad > 0)
                    text_ << "    addq $" << (alloc_bytes + pad) << ", %rsp\n";
                if (t.has_call_dest) {
                    if (!t.call_dest.proj.empty())
                        return fail("native backend: place projections are not supported yet");
                    TypeId dest_tid = fn_.locals[t.call_dest.local].type_id;
                    TypeKind rk = kind(dest_tid);
                    if (sret) {
                        // The hidden pointer destination was filled by the callee.
                    } else if (is_float(rk)) {
                        text_ << "    mov" << (rk == TypeKind::F32 ? "ss" : "sd") << " %xmm0, "
                              << mem_at_float(slot_[t.call_dest.local], false) << "\n";
                    } else if (is_aggregate_kind(rk)) {
                        std::vector<AbiPart> parts;
                        if (!classify_aggregate(dest_tid, parts))
                            return fail("native backend: aggregate return values larger than 16 bytes are not supported yet");
                        int int_idx = 0;
                        int sse_idx = 0;
                        for (const AbiPart& part : parts) {
                            if (part.sse) {
                                text_ << "    movsd %xmm" << sse_idx << ", "
                                      << mem(slot_[t.call_dest.local] + part.offset) << "\n";
                                ++sse_idx;
                            } else {
                                text_ << "    movq " << (int_idx == 0 ? "%rax" : "%rdx") << ", "
                                      << mem(slot_[t.call_dest.local] + part.offset) << "\n";
                                ++int_idx;
                            }
                        }
                    } else {
                        text_ << "    movq %rax, " << mem_at(slot_[t.call_dest.local], false) << "\n";
                        if (rk == TypeKind::Str)
                            text_ << "    movq %rdx, " << mem_at(slot_[t.call_dest.local] + 8, false) << "\n";
                    }
                }
                if (t.target != kInvalidMirId) text_ << "    jmp " << bb_label(t.target) << "\n";
                return true;
            }
            case MirTermKind::Unreachable:
                text_ << "    ud2\n";
                return true;
        }
        return fail("native backend: unknown terminator");
    }

    std::string str_label_for(const std::string& raw) {
        auto it = str_labels_.find(raw);
        if (it != str_labels_.end()) return it->second;
        std::string lbl = ".Lstr" + std::to_string(str_counter_++);
        str_labels_.emplace(raw, lbl);
        rodata_ << lbl << ": .string " << raw << "\n";
        rodata_ << ".set " << lbl << "_len, . - " << lbl << " - 1\n";
        return lbl;
    }

    // Float constants live in .rodata and are loaded with one SSE load instead
    // of materializing the bit pattern through a GPR.
    std::string float_label_for(bool is_f32, uint64_t bits) {
        std::ostringstream key;
        key << (is_f32 ? "f32:" : "f64:") << std::hex << bits;
        const std::string k = key.str();
        auto it = float_labels_.find(k);
        if (it != float_labels_.end()) return it->second;
        std::string lbl = ".Lfconst" + std::to_string(str_counter_++);
        float_labels_.emplace(k, lbl);
        rodata_ << "    .p2align 3\n";
        if (is_f32) {
            rodata_ << lbl << ": .long " << bits << "\n";
        } else {
            std::ostringstream ss;
            ss << "0x" << std::hex << bits;
            rodata_ << lbl << ": .quad " << ss.str() << "\n";
        }
        return lbl;
    }

    const MirFn& fn_;
    const SemanticInfo& sem_;
    Layouts& layouts_;
    std::ostringstream& text_;
    std::ostringstream& rodata_;
    std::map<std::string, std::string>& str_labels_;
    std::map<std::string, std::string> float_labels_;
    size_t& str_counter_;
    size_t& local_label_;
    const std::map<const MirStmt*, uint32_t>& spawn_ids_;
    const MirProgram& prog_;
    NativeTargetOS target_os_ = NativeTargetOS::Linux;
    SchedulerMode sched_ = SchedulerMode::Pthread;
    uint32_t last_loc_line_ = 0;
    uint32_t last_loc_col_ = 0;
    std::vector<int> slot_;
    // Register promotion: hot 8-byte integer locals live in callee-saved
    // registers, saved in frame slots below all locals. The last two slots are
    // caller-saved %r8/%r9; they are only used when the function's parameters
    // and calls leave those argument registers free, and are saved around each
    // call instead of in the prologue.
    static constexpr int kCalleePromoted = 5;
    static constexpr int kMaxPromoted = 7;
    static constexpr const char* kPromRegs[kMaxPromoted] = {
        "%rbx", "%r12", "%r13", "%r14", "%r15", "%r8", "%r9"};
    std::vector<BlockId> block_order_;      // emission order
    std::vector<int> local_reg_;            // local -> register slot or -1
    std::vector<LocalId> promoted_;         // promoted locals
    std::map<int, LocalId> promoted_slot_;  // slot offset -> local
    std::vector<int> save_slot_;            // register slot -> save slot
    // Float locals live in caller-saved xmm8-xmm15 (and xmm2-xmm7 when safe)
    // and are saved to frame slots around every call in the function.
    static constexpr int kMaxFloatPromoted = 14;
    static constexpr const char* kFloatPromRegs[kMaxFloatPromoted] = {
        "%xmm8", "%xmm9", "%xmm10", "%xmm11", "%xmm12", "%xmm13", "%xmm14", "%xmm15",
        "%xmm2", "%xmm3", "%xmm4", "%xmm5", "%xmm6", "%xmm7"};
    std::vector<int> float_local_reg_;              // local -> float promotion index or -1
    std::vector<LocalId> promoted_floats_;          // float promotion index -> local
    std::map<int, LocalId> promoted_float_slot_;    // slot offset -> local
    std::vector<int> float_save_slot_;              // float promotion index -> save slot
    mutable int promo_conflict_local_ = -1; // local hit by a raw slot use
    int scratch_ = 0;
    int frame_ = 0;
    int sret_slot_ = 0;
    bool ok_ = true;
    std::string error_;
};

} // namespace

namespace {

// ---------------------------------------------------------------------------
// Inlining of small leaf functions (native backend only).
//
// Every MIR Call terminator is emitted as a full stack-frame call: prologue,
// argument marshalling, promoted-register save/restore, epilogue. For small
// scalar helpers called in a loop (match_eval's `apply`, collatz's `steps`)
// that overhead dwarfs the body. This pass rewrites eligible call sites at
// the MIR level before emission: the callee's locals and blocks are cloned
// into the caller under fresh ids, parameters are bound by ordinary
// assignments, and each `return v` becomes `dest = v; goto <continuation>`.
// The callee itself is left in place for other callers and spawns. The
// rewritten program is re-validated by verify_mir; on any doubt the caller
// falls back to the original MIR and emits ordinary calls.
// ---------------------------------------------------------------------------

constexpr size_t kInlineMaxCalleeStmts = 48;
constexpr size_t kInlineMaxCalleeBlocks = 12;
constexpr size_t kInlineMaxSitesPerCaller = 4;

bool inlinable_rvalue_kind(MirRvalueKind k) {
    switch (k) {
        case MirRvalueKind::Use:
        case MirRvalueKind::Binary:
        case MirRvalueKind::Unary:
        case MirRvalueKind::Cast:
        case MirRvalueKind::VariantCtor:
        case MirRvalueKind::OptionSome:
        case MirRvalueKind::ResultOk:
        case MirRvalueKind::ResultErr:
        case MirRvalueKind::OptionIsSome:
        case MirRvalueKind::ResultIsOk:
        case MirRvalueKind::EnumTag:
            return true;
        default:
            return false; // allocations, IO, handles: keep as real calls
    }
}

bool small_leaf_ok(const MirFn& f, const SemanticInfo& sem) {
    if (f.is_extern || f.blocks.empty()) return false;
    if (f.entry >= f.blocks.size()) return false;
    if (f.blocks.size() > kInlineMaxCalleeBlocks) return false;
    if (f.ret_type >= sem.types.size()) return false;
    if (!is_integer(sem.types[f.ret_type].kind)) return false; // scalar integer result only
    size_t nstmts = 0;
    size_t nreturns = 0;
    for (const MirBasicBlock& bb : f.blocks) {
        if (!bb.alive) return false;
        nstmts += bb.stmts.size();
        if (nstmts > kInlineMaxCalleeStmts) return false;
        switch (bb.term.kind) {
            case MirTermKind::Goto:
                if (bb.term.target >= f.blocks.size()) return false;
                break;
            case MirTermKind::Branch:
                if (bb.term.target >= f.blocks.size() ||
                    bb.term.else_target >= f.blocks.size())
                    return false;
                if (bb.term.cond.kind == MirOperandKind::AddrOf) return false;
                break;
            case MirTermKind::Return:
                if (!bb.term.has_ret_val) return false;
                if (bb.term.ret_val.kind == MirOperandKind::AddrOf) return false;
                ++nreturns;
                break;
            default:
                return false; // Call / None / Unreachable: not a simple leaf
        }
        for (const MirStmt& st : bb.stmts) {
            switch (st.kind) {
                case MirStmtKind::Assign:
                case MirStmtKind::CompoundAssign:
                case MirStmtKind::Print:
                case MirStmtKind::Nop:
                    break;
                default:
                    return false;
            }
            if (!inlinable_rvalue_kind(st.rhs.kind)) return false;
            const MirOperand* ops[] = {&st.rhs.a, &st.rhs.b, &st.rhs.c, &st.op};
            for (const MirOperand* o : ops)
                if (o->kind == MirOperandKind::AddrOf) return false;
            for (const MirFieldInit& fi : st.rhs.fields)
                if (fi.value.kind == MirOperandKind::AddrOf) return false;
        }
    }
    if (nreturns == 0) return false;
    for (const MirLocal& l : f.locals)
        if (l.is_inout || l.is_arena || l.is_conc_scope) return false;
    return true;
}

bool remap_operand_place(MirOperand& op, const std::map<LocalId, LocalId>& lmap) {
    if (op.kind == MirOperandKind::Const) return true;
    auto it = lmap.find(op.place.local);
    if (it == lmap.end()) {
        // Default-constructed operand in an unused slot (e.g. rhs.b for Use):
        // only harmless when the callee has no locals at all.
        return op.place.local == 0 && op.place.proj.empty() && lmap.empty();
    }
    op.place.local = it->second;
    return true;
}

// --- Constant argument specialization -------------------------------------
// When a call site passes known constants (especially enum variants), the
// cloned body can be specialized: enum discriminants become constant tags,
// tag comparisons become constant booleans, branches collapse, payload
// projections resolve to the payload operand, unreachable cloned blocks are
// dropped, dead stores in the clone are removed and unread parameter bindings
// are skipped.

struct InlineKnown {
    enum class Kind : uint8_t { None, Int, Bool, Variant };
    Kind kind = Kind::None;
    int64_t int_val = 0;
    bool bool_val = false;
    uint32_t enum_idx = 0;
    uint32_t variant_idx = 0;
    bool has_payload = false;
    MirOperand payload;

    bool same_value(const InlineKnown& o) const {
        if (kind != o.kind) return false;
        if (kind == Kind::Int) return int_val == o.int_val;
        if (kind == Kind::Bool) return bool_val == o.bool_val;
        if (kind == Kind::Variant)
            return enum_idx == o.enum_idx && variant_idx == o.variant_idx &&
                   has_payload == o.has_payload;
        return true;
    }
};

bool enum_variant_tag(const SemanticInfo& sem, uint32_t enum_idx,
                       uint32_t variant_idx, int64_t& out) {
    if (enum_idx >= sem.enums.size()) return false;
    const EnumInfo& en = sem.enums[enum_idx];
    if (variant_idx >= en.variants.size()) return false;
    out = static_cast<int64_t>(en.variants[variant_idx].tag);
    return true;
}

bool operand_int_value(const MirOperand& op,
                         const std::map<LocalId, InlineKnown>& known,
                         const SemanticInfo& sem, int64_t& out) {
    if (op.kind == MirOperandKind::Const) {
        if (op.constant.kind == MirConstKind::Int) {
            out = op.constant.int_val;
            return true;
        }
        if (op.constant.kind == MirConstKind::EnumUnitTag)
            return enum_variant_tag(sem, op.constant.enum_idx,
                                     op.constant.variant_idx, out);
        return false;
    }
    if ((op.kind == MirOperandKind::Copy || op.kind == MirOperandKind::Move) &&
        op.place.is_bare_local()) {
        auto it = known.find(op.place.local);
        if (it == known.end()) return false;
        if (it->second.kind == InlineKnown::Kind::Int) {
            out = it->second.int_val;
            return true;
        }
        if (it->second.kind == InlineKnown::Kind::Variant)
            return enum_variant_tag(sem, it->second.enum_idx,
                                     it->second.variant_idx, out);
    }
    return false;
}

bool operand_bool_value(const MirOperand& op,
                          const std::map<LocalId, InlineKnown>& known, bool& out) {
    if (op.kind == MirOperandKind::Const) {
        if (op.constant.kind == MirConstKind::Bool) {
            out = op.constant.bool_val;
            return true;
        }
        return false;
    }
    if ((op.kind == MirOperandKind::Copy || op.kind == MirOperandKind::Move) &&
        op.place.is_bare_local()) {
        auto it = known.find(op.place.local);
        if (it != known.end() && it->second.kind == InlineKnown::Kind::Bool) {
            out = it->second.bool_val;
            return true;
        }
    }
    return false;
}

bool stmt_writes_local(const MirStmt& st, LocalId lid) {
    if (st.kind == MirStmtKind::Assign || st.kind == MirStmtKind::CompoundAssign)
        return st.lhs.local == lid;
    if (st.kind == MirStmtKind::ScopeSpawn) return st.spawn_dest == lid;
    return false;
}

bool fn_takes_address_of(const MirFn& fn, LocalId lid) {
    auto addr_of = [&](const MirOperand& op) {
        return op.kind == MirOperandKind::AddrOf && op.place.local == lid;
    };
    for (const MirBasicBlock& bb : fn.blocks) {
        if (!bb.alive) continue;
        for (const MirStmt& st : bb.stmts) {
            if (addr_of(st.rhs.a) || addr_of(st.rhs.b) || addr_of(st.rhs.c) ||
                addr_of(st.op))
                return true;
            for (const MirFieldInit& fi : st.rhs.fields)
                if (addr_of(fi.value)) return true;
        }
        if (bb.term.kind == MirTermKind::Branch && addr_of(bb.term.cond))
            return true;
        if (bb.term.kind == MirTermKind::Return && bb.term.has_ret_val &&
            addr_of(bb.term.ret_val))
            return true;
        if (bb.term.kind == MirTermKind::Call) {
            for (const MirOperand& a : bb.term.args)
                if (addr_of(a)) return true;
        }
    }
    return false;
}

InlineKnown eval_known_rvalue(const MirRvalue& rv,
                                const std::map<LocalId, InlineKnown>& known,
                                const SemanticInfo& sem) {
    InlineKnown out;
    switch (rv.kind) {
        case MirRvalueKind::Use: {
            if (rv.a.kind == MirOperandKind::Const) {
                const MirConst& c = rv.a.constant;
                if (c.kind == MirConstKind::Int) {
                    out.kind = InlineKnown::Kind::Int;
                    out.int_val = c.int_val;
                } else if (c.kind == MirConstKind::Bool) {
                    out.kind = InlineKnown::Kind::Bool;
                    out.bool_val = c.bool_val;
                } else if (c.kind == MirConstKind::EnumUnitTag &&
                           enum_variant_tag(sem, c.enum_idx, c.variant_idx, out.int_val)) {
                    out.kind = InlineKnown::Kind::Int;
                }
                return out;
            }
            if ((rv.a.kind == MirOperandKind::Copy || rv.a.kind == MirOperandKind::Move) &&
                rv.a.place.is_bare_local()) {
                auto it = known.find(rv.a.place.local);
                if (it != known.end()) return it->second;
            }
            return out;
        }
        case MirRvalueKind::EnumTag: {
            if ((rv.a.kind == MirOperandKind::Copy || rv.a.kind == MirOperandKind::Move) &&
                rv.a.place.is_bare_local()) {
                auto it = known.find(rv.a.place.local);
                if (it != known.end() && it->second.kind == InlineKnown::Kind::Variant) {
                    int64_t tag = 0;
                    if (enum_variant_tag(sem, it->second.enum_idx, it->second.variant_idx,
                                          tag)) {
                        out.kind = InlineKnown::Kind::Int;
                        out.int_val = tag;
                    }
                }
            }
            return out;
        }
        case MirRvalueKind::Binary: {
            if (rv.bin_op != BinOp::Eq && rv.bin_op != BinOp::Ne) return out;
            int64_t ai = 0, bi = 0;
            if (operand_int_value(rv.a, known, sem, ai) &&
                operand_int_value(rv.b, known, sem, bi)) {
                out.kind = InlineKnown::Kind::Bool;
                out.bool_val = (rv.bin_op == BinOp::Eq) ? (ai == bi) : (ai != bi);
                return out;
            }
            bool ab = false, bb = false;
            if (operand_bool_value(rv.a, known, ab) &&
                operand_bool_value(rv.b, known, bb)) {
                out.kind = InlineKnown::Kind::Bool;
                out.bool_val = (rv.bin_op == BinOp::Eq) ? (ab == bb) : (ab != bb);
            }
            return out;
        }
        case MirRvalueKind::VariantCtor: {
            if (rv.target_id >= sem.enums.size()) return out;
            const EnumInfo& en = sem.enums[rv.target_id];
            if (rv.variant_idx >= en.variants.size()) return out;
            out.kind = InlineKnown::Kind::Variant;
            out.enum_idx = rv.target_id;
            out.variant_idx = rv.variant_idx;
            const EnumInfo::Variant& v = en.variants[rv.variant_idx];
            if (v.payload_type != kInvalidId && v.payload_type != sem.unit_type() &&
                rv.a.kind == MirOperandKind::Const && sem.is_copy(v.payload_type)) {
                out.has_payload = true;
                out.payload = rv.a;
            }
            return out;
        }
        default:
            return out;
    }
}

bool call_arg_known(const MirFn& caller, BlockId site_block, const MirOperand& arg,
                     const SemanticInfo& sem, InlineKnown& out) {
    if (arg.kind == MirOperandKind::Const) {
        const MirConst& c = arg.constant;
        if (c.kind == MirConstKind::Int) {
            out.kind = InlineKnown::Kind::Int;
            out.int_val = c.int_val;
            return true;
        }
        if (c.kind == MirConstKind::Bool) {
            out.kind = InlineKnown::Kind::Bool;
            out.bool_val = c.bool_val;
            return true;
        }
        if (c.kind == MirConstKind::EnumUnitTag) {
            if (c.enum_idx >= sem.enums.size() ||
                c.variant_idx >= sem.enums[c.enum_idx].variants.size())
                return false;
            out.kind = InlineKnown::Kind::Variant;
            out.enum_idx = c.enum_idx;
            out.variant_idx = c.variant_idx;
            return true;
        }
        return false;
    }
    if ((arg.kind != MirOperandKind::Copy && arg.kind != MirOperandKind::Move) ||
        !arg.place.is_bare_local())
        return false;
    const LocalId lid = arg.place.local;
    if (lid >= caller.locals.size()) return false;
    if (fn_takes_address_of(caller, lid)) return false;
    const MirBasicBlock& bb = caller.blocks[site_block];
    int def_idx = -1;
    for (int i = static_cast<int>(bb.stmts.size()) - 1; i >= 0; --i) {
        if (stmt_writes_local(bb.stmts[i], lid)) {
            def_idx = i;
            break;
        }
    }
    if (def_idx < 0) return false;
    const MirStmt& def = bb.stmts[def_idx];
    if (def.kind != MirStmtKind::Assign || !def.lhs.is_bare_local()) return false;
    if (def.rhs.kind == MirRvalueKind::VariantCtor) {
        if (def.rhs.target_id >= sem.enums.size()) return false;
        const EnumInfo& en = sem.enums[def.rhs.target_id];
        if (def.rhs.variant_idx >= en.variants.size()) return false;
        out.kind = InlineKnown::Kind::Variant;
        out.enum_idx = def.rhs.target_id;
        out.variant_idx = def.rhs.variant_idx;
        const EnumInfo::Variant& v = en.variants[def.rhs.variant_idx];
        if (v.payload_type == kInvalidId || v.payload_type == sem.unit_type())
            return true;
        if (def.rhs.a.type_id == 0 || def.rhs.a.kind == MirOperandKind::AddrOf)
            return true;
        if (!sem.is_copy(v.payload_type)) return true;
        bool safe = true;
        if (def.rhs.a.kind == MirOperandKind::Copy ||
            def.rhs.a.kind == MirOperandKind::Move) {
            const LocalId src = def.rhs.a.place.local;
            if (src >= caller.locals.size() || fn_takes_address_of(caller, src)) {
                safe = false;
            } else {
                for (int i = def_idx + 1; i < static_cast<int>(bb.stmts.size()); ++i) {
                    if (stmt_writes_local(bb.stmts[i], src)) {
                        safe = false;
                        break;
                    }
                }
            }
        }
        if (safe) {
            out.has_payload = true;
            out.payload = def.rhs.a;
        }
        return true;
    }
    if (def.rhs.kind == MirRvalueKind::Use && def.rhs.a.kind == MirOperandKind::Const) {
        const MirConst& c = def.rhs.a.constant;
        if (c.kind == MirConstKind::Int) {
            out.kind = InlineKnown::Kind::Int;
            out.int_val = c.int_val;
            return true;
        }
        if (c.kind == MirConstKind::Bool) {
            out.kind = InlineKnown::Kind::Bool;
            out.bool_val = c.bool_val;
            return true;
        }
        if (c.kind == MirConstKind::EnumUnitTag) {
            if (c.enum_idx >= sem.enums.size() ||
                c.variant_idx >= sem.enums[c.enum_idx].variants.size())
                return false;
            out.kind = InlineKnown::Kind::Variant;
            out.enum_idx = c.enum_idx;
            out.variant_idx = c.variant_idx;
            return true;
        }
    }
    return false;
}

bool single_write_reaches_all_reads(const std::vector<MirBasicBlock>& blocks,
                                     BlockId entry, BlockId write_block,
                                     size_t write_stmt_idx, LocalId lid) {
    std::map<BlockId, size_t> bidx;
    for (size_t i = 0; i < blocks.size(); ++i) bidx[blocks[i].id] = i;

    std::set<BlockId> reach;
    std::vector<BlockId> stack{entry};
    while (!stack.empty()) {
        BlockId cur = stack.back();
        stack.pop_back();
        if (!reach.insert(cur).second) continue;
        auto it = bidx.find(cur);
        if (it == bidx.end()) continue;
        const MirTerminator& t = blocks[it->second].term;
        if (t.kind == MirTermKind::Goto || t.kind == MirTermKind::Call) {
            stack.push_back(t.target);
        } else if (t.kind == MirTermKind::Branch) {
            stack.push_back(t.target);
            stack.push_back(t.else_target);
        }
    }

    std::map<BlockId, std::set<BlockId>> dom;
    for (BlockId b : reach) dom[b] = reach;
    dom[entry] = {entry};
    bool changed = true;
    while (changed) {
        changed = false;
        for (BlockId b : reach) {
            if (b == entry) continue;
            std::set<BlockId> nd;
            bool first = true;
            for (BlockId p : reach) {
                auto pit = bidx.find(p);
                if (pit == bidx.end()) continue; // exits to the caller continuation
                const MirTerminator& t = blocks[pit->second].term;
                const bool pred =
                    ((t.kind == MirTermKind::Goto || t.kind == MirTermKind::Call) &&
                     t.target == b) ||
                    (t.kind == MirTermKind::Branch && (t.target == b || t.else_target == b));
                if (!pred) continue;
                if (first) {
                    nd = dom[p];
                    first = false;
                } else {
                    std::set<BlockId> inter;
                    for (BlockId d : nd)
                        if (dom[p].count(d)) inter.insert(d);
                    nd.swap(inter);
                }
            }
            if (first) continue;
            nd.insert(b);
            if (nd != dom[b]) {
                dom[b] = std::move(nd);
                changed = true;
            }
        }
    }

    auto reads_local = [&](const MirOperand& op) {
        return (op.kind == MirOperandKind::Copy || op.kind == MirOperandKind::Move ||
                op.kind == MirOperandKind::AddrOf) && op.place.local == lid;
    };
    for (BlockId b : reach) {
        auto bit = bidx.find(b);
        if (bit == bidx.end()) continue; // caller continuation outside the clone
        const MirBasicBlock& bb = blocks[bit->second];
        for (size_t i = 0; i < bb.stmts.size(); ++i) {
            const MirStmt& st = bb.stmts[i];
            bool reads = reads_local(st.rhs.a) || reads_local(st.rhs.b) ||
                         reads_local(st.rhs.c) || reads_local(st.op);
            for (const MirFieldInit& fi : st.rhs.fields)
                if (reads_local(fi.value)) reads = true;
            if (!reads) continue;
            if (!dom[b].count(write_block)) return false;
            if (b == write_block && i <= write_stmt_idx) return false;
        }
        bool term_reads =
            (bb.term.kind == MirTermKind::Branch && reads_local(bb.term.cond)) ||
            (bb.term.kind == MirTermKind::Return && bb.term.has_ret_val &&
             reads_local(bb.term.ret_val));
        if (bb.term.kind == MirTermKind::Call)
            for (const MirOperand& a : bb.term.args)
                if (reads_local(a)) term_reads = true;
        if (term_reads && !dom[b].count(write_block)) return false;
    }
    return true;
}

bool inline_call_site(MirFn& caller, const MirFn& callee, BlockId site_block,
                        const SemanticInfo& sem) {
    MirTerminator call_term = caller.blocks[site_block].term;
    if (!call_term.has_call_dest || !call_term.call_dest.is_bare_local())
        return false;
    if (call_term.call_dest.local >= caller.locals.size()) return false;
    if (call_term.target >= caller.blocks.size() ||
        !caller.blocks[call_term.target].alive)
        return false;
    if (call_term.args.size() != callee.param_locals.size()) return false;
    for (const MirOperand& a : call_term.args)
        if (a.kind == MirOperandKind::AddrOf) return false;

    // Known constant values for the arguments at this call site (caller space).
    std::vector<InlineKnown> arg_known(callee.param_locals.size());
    for (size_t k = 0; k < callee.param_locals.size(); ++k)
        call_arg_known(caller, site_block, call_term.args[k], sem, arg_known[k]);

    std::map<LocalId, LocalId> lmap;
    const LocalId lbase = static_cast<LocalId>(caller.locals.size());
    for (size_t i = 0; i < callee.locals.size(); ++i)
        lmap[callee.locals[i].id] = static_cast<LocalId>(lbase + i);

    std::map<BlockId, BlockId> bmap;
    const BlockId bbase = static_cast<BlockId>(caller.blocks.size());
    for (size_t i = 0; i < callee.blocks.size(); ++i)
        bmap[callee.blocks[i].id] = static_cast<BlockId>(bbase + i);

    // Build the cloned body first; nothing is committed to `caller` until the
    // whole clone succeeds.
    std::vector<MirBasicBlock> new_blocks;
    new_blocks.reserve(callee.blocks.size());
    for (const MirBasicBlock& src : callee.blocks) {
        if (!src.alive) continue;
        MirBasicBlock dst;
        dst.id = bmap.at(src.id);
        dst.alive = true;
        for (const MirStmt& st : src.stmts) {
            MirStmt c = st;
            if (c.kind == MirStmtKind::Assign ||
                c.kind == MirStmtKind::CompoundAssign) {
                auto it = lmap.find(c.lhs.local);
                if (it == lmap.end()) return false;
                c.lhs.local = it->second;
            }
            if (!remap_operand_place(c.rhs.a, lmap)) return false;
            if (!remap_operand_place(c.rhs.b, lmap)) return false;
            if (!remap_operand_place(c.rhs.c, lmap)) return false;
            if (!remap_operand_place(c.op, lmap)) return false;
            for (MirFieldInit& fi : c.rhs.fields)
                if (!remap_operand_place(fi.value, lmap)) return false;
            dst.stmts.push_back(std::move(c));
        }
        MirTerminator t = src.term;
        switch (t.kind) {
            case MirTermKind::Goto: {
                auto it = bmap.find(t.target);
                if (it == bmap.end()) return false;
                t.target = it->second;
                break;
            }
            case MirTermKind::Branch: {
                auto it = bmap.find(t.target);
                auto jt = bmap.find(t.else_target);
                if (it == bmap.end() || jt == bmap.end()) return false;
                t.target = it->second;
                t.else_target = jt->second;
                if (!remap_operand_place(t.cond, lmap)) return false;
                break;
            }
            case MirTermKind::Return: {
                if (!remap_operand_place(t.ret_val, lmap)) return false;
                MirStmt asg;
                asg.kind = MirStmtKind::Assign;
                asg.lhs = call_term.call_dest; // caller's place, already in caller space
                asg.rhs.kind = MirRvalueKind::Use;
                asg.rhs.type_id = callee.ret_type;
                asg.rhs.a = t.ret_val;
                dst.stmts.push_back(std::move(asg));
                t = MirTerminator();
                t.kind = MirTermKind::Goto;
                t.target = call_term.target; // call continuation block
                break;
            }
            case MirTermKind::Call: {
                for (MirOperand& a : t.args)
                    if (!remap_operand_place(a, lmap)) return false;
                if (t.has_call_dest) {
                    auto it = lmap.find(t.call_dest.local);
                    if (it == lmap.end()) return false;
                    t.call_dest.local = it->second;
                }
                auto it = bmap.find(t.target);
                if (it == bmap.end()) return false;
                t.target = it->second;
                break;
            }
            default:
                return false;
        }
        dst.term = t;
        new_blocks.push_back(std::move(dst));
    }

    // --- Specialize the cloned body with the known argument values --------
    std::set<LocalId> cloned_ids;
    for (const auto& kv : lmap) cloned_ids.insert(kv.second);
    std::set<LocalId> param_cloned;
    for (LocalId p : callee.param_locals) {
        auto it = lmap.find(p);
        if (it != lmap.end()) param_cloned.insert(it->second);
    }

    std::map<LocalId, int> write_count;
    std::map<LocalId, std::pair<BlockId, size_t>> single_write;
    for (const MirBasicBlock& bb : new_blocks) {
        for (size_t si = 0; si < bb.stmts.size(); ++si) {
            const MirStmt& st = bb.stmts[si];
            if (st.kind != MirStmtKind::Assign &&
                st.kind != MirStmtKind::CompoundAssign)
                continue;
            if (!cloned_ids.count(st.lhs.local)) continue;
            write_count[st.lhs.local] += 1;
            if (st.kind == MirStmtKind::Assign && st.lhs.is_bare_local())
                single_write[st.lhs.local] = {bb.id, si};
            else
                single_write.erase(st.lhs.local);
        }
    }

    const BlockId temp_entry = bmap.at(callee.entry);
    std::map<LocalId, InlineKnown> known;
    for (size_t k = 0; k < callee.param_locals.size(); ++k) {
        auto it = lmap.find(callee.param_locals[k]);
        if (it == lmap.end()) continue;
        if (arg_known[k].kind == InlineKnown::Kind::None) continue;
        auto wc = write_count.find(it->second);
        if (wc != write_count.end() && wc->second != 0) continue;
        known[it->second] = arg_known[k];
    }

    const int max_prop_iters =
        std::max(8, static_cast<int>(callee.locals.size()) + 2);
    for (int iter = 0; iter < max_prop_iters; ++iter) {
        bool changed = false;
        for (const auto& kv : write_count) {
            const LocalId lid = kv.first;
            if (kv.second != 1) continue;
            if (param_cloned.count(lid)) continue;
            auto sw = single_write.find(lid);
            if (sw == single_write.end()) continue;
            if (!single_write_reaches_all_reads(new_blocks, temp_entry,
                                                 sw->second.first,
                                                 sw->second.second, lid))
                continue;
            const MirBasicBlock* wb = nullptr;
            for (const MirBasicBlock& bb : new_blocks)
                if (bb.id == sw->second.first) {
                    wb = &bb;
                    break;
                }
            if (!wb || sw->second.second >= wb->stmts.size()) continue;
            InlineKnown nv =
                eval_known_rvalue(wb->stmts[sw->second.second].rhs, known, sem);
            auto cur = known.find(lid);
            if (nv.kind == InlineKnown::Kind::None) {
                if (cur != known.end()) {
                    known.erase(cur);
                    changed = true;
                }
            } else if (cur == known.end()) {
                known[lid] = nv;
                changed = true;
            } else if (!cur->second.same_value(nv)) {
                cur->second = nv;
                changed = true;
            }
        }
        if (!changed) break;
    }

    // Fold statements and branch terminators that became constant.
    for (MirBasicBlock& bb : new_blocks) {
        for (MirStmt& st : bb.stmts) {
            if (st.kind != MirStmtKind::Assign) continue;
            if (st.rhs.kind == MirRvalueKind::EnumTag) {
                if ((st.rhs.a.kind == MirOperandKind::Copy ||
                     st.rhs.a.kind == MirOperandKind::Move) &&
                    st.rhs.a.place.is_bare_local()) {
                    auto it = known.find(st.rhs.a.place.local);
                    int64_t tag = 0;
                    if (it != known.end() &&
                        it->second.kind == InlineKnown::Kind::Variant &&
                        enum_variant_tag(sem, it->second.enum_idx,
                                          it->second.variant_idx, tag)) {
                        MirConst c;
                        c.kind = MirConstKind::Int;
                        c.type_id = st.rhs.type_id;
                        c.int_val = tag;
                        st.rhs.kind = MirRvalueKind::Use;
                        st.rhs.a = MirOperand::cval(c);
                    }
                }
            } else if (st.rhs.kind == MirRvalueKind::Binary) {
                InlineKnown v = eval_known_rvalue(st.rhs, known, sem);
                if (v.kind == InlineKnown::Kind::Bool) {
                    MirConst c;
                    c.kind = MirConstKind::Bool;
                    c.type_id = st.rhs.type_id;
                    c.bool_val = v.bool_val;
                    st.rhs.kind = MirRvalueKind::Use;
                    st.rhs.a = MirOperand::cval(c);
                }
            } else if (st.rhs.kind == MirRvalueKind::Use &&
                       (st.rhs.a.kind == MirOperandKind::Copy ||
                        st.rhs.a.kind == MirOperandKind::Move) &&
                       st.rhs.a.place.proj.size() == 1 &&
                       st.rhs.a.place.proj[0].kind ==
                           MirProjection::Kind::EnumPayload) {
                auto it = known.find(st.rhs.a.place.local);
                if (it != known.end() &&
                    it->second.kind == InlineKnown::Kind::Variant &&
                    it->second.has_payload && it->second.enum_idx < sem.enums.size()) {
                    const EnumInfo& en = sem.enums[it->second.enum_idx];
                    if (it->second.variant_idx < en.variants.size()) {
                        const std::string pname =
                            "v_" + en.variants[it->second.variant_idx].name;
                        if (st.rhs.a.place.proj[0].field_name == pname)
                            st.rhs.a = it->second.payload;
                    }
                }
            }
        }
        if (bb.term.kind == MirTermKind::Branch) {
            bool bv = false;
            if (operand_bool_value(bb.term.cond, known, bv)) {
                bb.term.kind = MirTermKind::Goto;
                bb.term.target = bv ? bb.term.target : bb.term.else_target;
                bb.term.else_target = kInvalidMirId;
                bb.term.cond = MirOperand();
            }
        }
    }

    // Drop cloned blocks unreachable from the cloned entry and compact ids.
    std::set<BlockId> reach;
    {
        std::vector<BlockId> stack{temp_entry};
        while (!stack.empty()) {
            BlockId cur = stack.back();
            stack.pop_back();
            if (!reach.insert(cur).second) continue;
            const MirBasicBlock* b = nullptr;
            for (const MirBasicBlock& bb : new_blocks)
                if (bb.id == cur) {
                    b = &bb;
                    break;
                }
            if (!b) {
                if (cur == call_term.target) continue; // back to the caller
                return false;
            }
            if (b->term.kind == MirTermKind::Goto ||
                b->term.kind == MirTermKind::Call) {
                stack.push_back(b->term.target);
            } else if (b->term.kind == MirTermKind::Branch) {
                stack.push_back(b->term.target);
                stack.push_back(b->term.else_target);
            }
        }
    }
    std::map<BlockId, BlockId> final_id;
    for (const MirBasicBlock& nb : new_blocks) {
        if (!reach.count(nb.id)) continue;
        final_id[nb.id] = static_cast<BlockId>(bbase + final_id.size());
    }
    std::vector<MirBasicBlock> final_blocks;
    final_blocks.reserve(final_id.size());
    for (MirBasicBlock& nb : new_blocks) {
        if (!reach.count(nb.id)) continue;
        nb.id = final_id.at(nb.id);
        if (nb.term.kind == MirTermKind::Goto) {
            auto it = final_id.find(nb.term.target);
            if (it == final_id.end()) {
                // A return leaves the clone and jumps back into the caller.
                if (nb.term.target != call_term.target) return false;
            } else {
                nb.term.target = it->second;
            }
        } else if (nb.term.kind == MirTermKind::Branch) {
            auto it = final_id.find(nb.term.target);
            auto jt = final_id.find(nb.term.else_target);
            if (it == final_id.end() || jt == final_id.end()) return false;
            nb.term.target = it->second;
            nb.term.else_target = jt->second;
        } else if (nb.term.kind == MirTermKind::Call) {
            auto it = final_id.find(nb.term.target);
            if (it == final_id.end()) return false;
            nb.term.target = it->second;
        }
        final_blocks.push_back(std::move(nb));
    }

    // Remove dead stores to cloned locals (all allowed rvalues are pure).
    auto compute_used = [&]() {
        std::set<LocalId> used;
        auto mark = [&](const MirOperand& op) {
            if (op.kind != MirOperandKind::Const) used.insert(op.place.local);
        };
        for (const MirBasicBlock& bb : final_blocks) {
            for (const MirStmt& st : bb.stmts) {
                mark(st.rhs.a);
                mark(st.rhs.b);
                mark(st.rhs.c);
                mark(st.op);
                for (const MirFieldInit& fi : st.rhs.fields) mark(fi.value);
                if (st.kind == MirStmtKind::Assign && !st.lhs.is_bare_local())
                    used.insert(st.lhs.local);
                if (st.kind == MirStmtKind::CompoundAssign) used.insert(st.lhs.local);
            }
            if (bb.term.kind == MirTermKind::Branch) mark(bb.term.cond);
            if (bb.term.kind == MirTermKind::Return && bb.term.has_ret_val)
                mark(bb.term.ret_val);
            if (bb.term.kind == MirTermKind::Call)
                for (const MirOperand& a : bb.term.args) mark(a);
        }
        return used;
    };
    for (int iter = 0; iter < 128; ++iter) {
        const std::set<LocalId> used = compute_used();
        bool removed = false;
        for (MirBasicBlock& bb : final_blocks) {
            std::vector<MirStmt> kept;
            kept.reserve(bb.stmts.size());
            for (MirStmt& st : bb.stmts) {
                if (st.kind == MirStmtKind::Assign && st.lhs.is_bare_local() &&
                    cloned_ids.count(st.lhs.local) && !used.count(st.lhs.local)) {
                    removed = true;
                    continue;
                }
                kept.push_back(std::move(st));
            }
            bb.stmts = std::move(kept);
        }
        if (!removed) break;
    }
    const std::set<LocalId> used_final = compute_used();

    std::vector<MirStmt> binds;
    binds.reserve(callee.param_locals.size());
    for (size_t k = 0; k < callee.param_locals.size(); ++k) {
        auto it = lmap.find(callee.param_locals[k]);
        if (it == lmap.end()) return false;
        TypeId ptype = 0;
        for (const MirLocal& l : callee.locals)
            if (l.id == callee.param_locals[k]) { ptype = l.type_id; break; }
        // Skip bindings for parameters the specialized body no longer reads.
        // Types with drop glue keep their binding so ownership is untouched.
        if (!used_final.count(it->second) &&
            (call_term.args[k].kind == MirOperandKind::Const ||
             sem.lookup_drop(ptype) == kInvalidId))
            continue;
        MirStmt b;
        b.kind = MirStmtKind::Assign;
        b.lhs.local = it->second;
        b.rhs.kind = MirRvalueKind::Use;
        b.rhs.type_id = ptype;
        b.rhs.a = call_term.args[k]; // caller's operand, already in caller space
        binds.push_back(std::move(b));
    }

    // Commit: cloned locals (never parameters: the prologue must not touch
    // them; the binding assignments initialize them), cloned blocks, then the
    // call site becomes bindings followed by a jump into the cloned entry.
    for (size_t i = 0; i < callee.locals.size(); ++i) {
        MirLocal nl = callee.locals[i];
        nl.id = static_cast<LocalId>(lbase + i);
        nl.is_param = false;
        caller.locals.push_back(std::move(nl));
    }
    for (MirBasicBlock& nb : final_blocks)
        caller.blocks.push_back(std::move(nb));
    MirBasicBlock& site = caller.blocks[site_block];
    for (MirStmt& b : binds)
        site.stmts.push_back(std::move(b));
    MirTerminator nt;
    nt.kind = MirTermKind::Goto;
    nt.target = final_id.at(temp_entry);
    site.term = nt;
    return true;
}

void inline_small_leaf_calls(MirProgram& prog, const SemanticInfo& sem) {
    std::map<uint32_t, size_t> fn_pos;
    for (size_t i = 0; i < prog.functions.size(); ++i)
        fn_pos.emplace(prog.functions[i].fn_idx, i);

    for (size_t ci = 0; ci < prog.functions.size(); ++ci) {
        MirFn& caller = prog.functions[ci];
        if (caller.is_extern || caller.blocks.empty()) continue;
        const size_t nblocks = caller.blocks.size(); // cloned blocks are appended beyond this
        size_t sites = 0;
        for (size_t bi = 0; bi < nblocks && sites < kInlineMaxSitesPerCaller; ++bi) {
            if (!caller.blocks[bi].alive) continue;
            if (caller.blocks[bi].term.kind != MirTermKind::Call) continue;
            auto it = fn_pos.find(caller.blocks[bi].term.fn_idx);
            if (it == fn_pos.end()) continue;
            const size_t fi = it->second;
            if (prog.functions[fi].fn_idx == caller.fn_idx) continue; // no self-call
            const MirFn& callee = prog.functions[fi];
            if (!small_leaf_ok(callee, sem)) continue;
            if (inline_call_site(caller, callee, static_cast<BlockId>(bi), sem))
                ++sites;
        }
    }
}

// Increment 36: bounded self-inlining of small recursive functions. The tail-call
// accumulator rewrite (increment 34) leaves one self-call inside the loop; cloning
// the function into itself a few times removes most of the remaining call and
// prologue/epilogue overhead. Code size is capped by kSelfInlineMaxBlocks.
constexpr size_t kSelfInlineMaxBlocks = 40;
constexpr size_t kSelfInlineMaxStmts = 400;

bool self_inline_ok(const MirFn& f, const SemanticInfo& sem) {
    if (f.is_extern || f.blocks.empty()) return false;
    if (f.entry >= f.blocks.size() || !f.blocks[f.entry].alive) return false;
    if (f.ret_type >= sem.types.size()) return false;
    if (!is_integer(sem.types[f.ret_type].kind)) return false;
    size_t alive_blocks = 0;
    size_t nstmts = 0;
    size_t nreturns = 0;
    bool has_self_call = false;
    for (const MirBasicBlock& bb : f.blocks) {
        if (!bb.alive) continue;
        ++alive_blocks;
        nstmts += bb.stmts.size();
        if (nstmts > kSelfInlineMaxStmts) return false;
        switch (bb.term.kind) {
            case MirTermKind::Goto:
                if (bb.term.target >= f.blocks.size() ||
                    !f.blocks[bb.term.target].alive) return false;
                break;
            case MirTermKind::Branch:
                if (bb.term.target >= f.blocks.size() ||
                    bb.term.else_target >= f.blocks.size() ||
                    !f.blocks[bb.term.target].alive ||
                    !f.blocks[bb.term.else_target].alive) return false;
                if (bb.term.cond.kind == MirOperandKind::AddrOf) return false;
                break;
            case MirTermKind::Return:
                if (!bb.term.has_ret_val) return false;
                if (bb.term.ret_val.kind == MirOperandKind::AddrOf) return false;
                ++nreturns;
                break;
            case MirTermKind::Call:
                if (bb.term.fn_idx != f.fn_idx) return false;
                if (!bb.term.has_call_dest || !bb.term.call_dest.is_bare_local())
                    return false;
                if (bb.term.target >= f.blocks.size() ||
                    !f.blocks[bb.term.target].alive) return false;
                for (const MirOperand& a : bb.term.args)
                    if (a.kind == MirOperandKind::AddrOf) return false;
                has_self_call = true;
                break;
            default:
                return false;
        }
        for (const MirStmt& st : bb.stmts) {
            switch (st.kind) {
                case MirStmtKind::Assign:
                case MirStmtKind::CompoundAssign:
                case MirStmtKind::Print:
                case MirStmtKind::Nop:
                    break;
                default:
                    return false;
            }
            if (!inlinable_rvalue_kind(st.rhs.kind)) return false;
            const MirOperand* ops[] = {&st.rhs.a, &st.rhs.b, &st.rhs.c, &st.op};
            for (const MirOperand* o : ops)
                if (o->kind == MirOperandKind::AddrOf) return false;
            for (const MirFieldInit& fi : st.rhs.fields)
                if (fi.value.kind == MirOperandKind::AddrOf) return false;
        }
    }
    if (alive_blocks < 2 || alive_blocks > kSelfInlineMaxBlocks) return false;
    if (nreturns == 0 || !has_self_call) return false;
    for (const MirLocal& l : f.locals)
        if (l.is_inout || l.is_arena || l.is_conc_scope) return false;
    return true;
}

void inline_self_calls(MirProgram& prog, const SemanticInfo& sem) {
    for (MirFn& fn : prog.functions) {
        if (!self_inline_ok(fn, sem)) continue;
        for (int round = 0; round < 3; ++round) {
            const MirFn callee = fn; // snapshot before mutating fn
            size_t callee_alive = 0;
            for (const MirBasicBlock& bb : callee.blocks)
                if (bb.alive) ++callee_alive;
            if (callee_alive == 0) break;
            const size_t nblocks = fn.blocks.size();
            bool any = false;
            for (size_t bi = 0; bi < nblocks; ++bi) {
                if (!fn.blocks[bi].alive) continue;
                if (fn.blocks[bi].term.kind != MirTermKind::Call) continue;
                if (fn.blocks[bi].term.fn_idx != fn.fn_idx) continue;
                size_t alive_now = 0;
                for (const MirBasicBlock& bb : fn.blocks)
                    if (bb.alive) ++alive_now;
                if (alive_now + callee_alive > kSelfInlineMaxBlocks) break;
                if (inline_call_site(fn, callee, static_cast<BlockId>(bi), sem))
                    any = true;
            }
            if (!any) break;
        }
    }
}

// --- Post-inline MIR cleanup ---------------------------------------------
// Inlining pastes cloned blocks and locals into the caller after the shared
// MIR optimizer has already run, so the cloned bodies can still contain
// copies of copies, jump-only blocks and assignments whose results are no
// longer read. These passes clean that up on the native backend's private
// copy only; the driver's MIR and the C99 path are untouched.

bool native_rvalue_uses_a(MirRvalueKind k) {
    return k != MirRvalueKind::RegionNew &&
           k != MirRvalueKind::StructLit &&
           k != MirRvalueKind::ScopeNew &&
           k != MirRvalueKind::ScopeIsCancelled &&
           k != MirRvalueKind::StdinReadLine &&
           k != MirRvalueKind::StdinReadAll &&
           k != MirRvalueKind::StringNew;
}

bool native_rvalue_uses_b(MirRvalueKind k) {
    return k == MirRvalueKind::Binary ||
           k == MirRvalueKind::ChanSend ||
           k == MirRvalueKind::AtomicAdd ||
           k == MirRvalueKind::ArgsGet ||
           k == MirRvalueKind::ArgsIndex ||
           k == MirRvalueKind::FileOpen ||
           k == MirRvalueKind::FileWrite ||
           k == MirRvalueKind::FileSeek ||
           k == MirRvalueKind::TcpConnect ||
           k == MirRvalueKind::TcpSend ||
           k == MirRvalueKind::TcpRecv ||
           k == MirRvalueKind::TcpListen ||
           k == MirRvalueKind::UdpBind ||
           k == MirRvalueKind::UdpConnect ||
           k == MirRvalueKind::UdpSend ||
           k == MirRvalueKind::UdpSendTo ||
           k == MirRvalueKind::UdpRecv ||
           k == MirRvalueKind::TlsConnect ||
           k == MirRvalueKind::TlsConnectInsecure ||
           k == MirRvalueKind::TlsSend ||
           k == MirRvalueKind::TlsRecv ||
           k == MirRvalueKind::TlsListen ||
           k == MirRvalueKind::VecGet ||
           k == MirRvalueKind::VecIndex ||
           k == MirRvalueKind::VecSet ||
           k == MirRvalueKind::VecSlice ||
           k == MirRvalueKind::StrSlice ||
           k == MirRvalueKind::StrFind ||
           k == MirRvalueKind::StrRFind ||
           k == MirRvalueKind::StrContains ||
           k == MirRvalueKind::StrStartsWith ||
           k == MirRvalueKind::StrEndsWith ||
           k == MirRvalueKind::SliceGet ||
           k == MirRvalueKind::MapGet ||
           k == MirRvalueKind::MapContains ||
           k == MirRvalueKind::MapRemove;
}

bool native_rvalue_uses_c(MirRvalueKind k) {
    return k == MirRvalueKind::VecSet || k == MirRvalueKind::VecSlice ||
           k == MirRvalueKind::StrSlice || k == MirRvalueKind::FileSeek ||
           k == MirRvalueKind::UdpSendTo ||
           k == MirRvalueKind::TlsListen;
}

// Applies `fn` to every operand read by a statement, mirroring the shared MIR
// optimizer's for_each_stmt_read.
template <typename Stmt, typename Fn>
void native_for_each_stmt_read(Stmt& st, Fn&& fn) {
    switch (st.kind) {
        case MirStmtKind::Nop:
            return;
        case MirStmtKind::Assign:
            if (native_rvalue_uses_a(st.rhs.kind) &&
                !(st.rhs.kind == MirRvalueKind::VariantCtor && st.rhs.a.type_id == 0))
                fn(st.rhs.a);
            if (native_rvalue_uses_b(st.rhs.kind)) fn(st.rhs.b);
            if (native_rvalue_uses_c(st.rhs.kind)) fn(st.rhs.c);
            for (auto& fi : st.rhs.fields) fn(fi.value);
            return;
        case MirStmtKind::CompoundAssign:
        case MirStmtKind::Print:
        case MirStmtKind::ChanClose:
        case MirStmtKind::FileFlush:
        case MirStmtKind::FileClose:
        case MirStmtKind::StringClear:
        case MirStmtKind::VecClear:
        case MirStmtKind::MapClear:
        case MirStmtKind::TcpClose:
        case MirStmtKind::TcpListenerClose:
        case MirStmtKind::UdpClose:
        case MirStmtKind::TlsClose:
        case MirStmtKind::TlsListenerClose:
            fn(st.op);
            return;
        case MirStmtKind::RegionWrite:
        case MirStmtKind::AtomicStore:
        case MirStmtKind::StringPush:
        case MirStmtKind::StringPushChar:
        case MirStmtKind::VecPush:
            fn(st.rhs.a);
            fn(st.rhs.b);
            return;
        case MirStmtKind::MapInsert:
            fn(st.rhs.a);
            fn(st.rhs.b);
            fn(st.rhs.c);
            return;
        case MirStmtKind::ScopeSpawn:
            for (auto& a : st.spawn_args) fn(a);
            return;
        default:
            return;
    }
}

bool native_pure_rvalue(const MirRvalue& rv) {
    switch (rv.kind) {
        case MirRvalueKind::RegionNew:
        case MirRvalueKind::RegionAlloc:
        case MirRvalueKind::RegionRead:
        case MirRvalueKind::ScopeNew:
        case MirRvalueKind::ScopeIsCancelled:
        case MirRvalueKind::TaskJoin:
        case MirRvalueKind::ChanNew:
        case MirRvalueKind::ChanSend:
        case MirRvalueKind::ChanRecv:
        case MirRvalueKind::AtomicNew:
        case MirRvalueKind::AtomicLoad:
        case MirRvalueKind::AtomicAdd:
        case MirRvalueKind::StdinReadLine:
        case MirRvalueKind::StdinReadAll:
        case MirRvalueKind::FileOpen:
        case MirRvalueKind::FileReadLine:
        case MirRvalueKind::FileReadAll:
        case MirRvalueKind::FileWrite:
        case MirRvalueKind::FileSeek:
        case MirRvalueKind::FileTell:
        case MirRvalueKind::StringNew:
        case MirRvalueKind::StringFrom:
        case MirRvalueKind::StringLen:
        case MirRvalueKind::StringIsEmpty:
        case MirRvalueKind::StringAsStr:
        case MirRvalueKind::VecSet:
        case MirRvalueKind::MapRemove:
        case MirRvalueKind::TcpConnect:
        case MirRvalueKind::TcpSend:
        case MirRvalueKind::TcpRecv:
        case MirRvalueKind::TcpListen:
        case MirRvalueKind::TcpAccept:
        case MirRvalueKind::UdpBind:
        case MirRvalueKind::UdpConnect:
        case MirRvalueKind::UdpSend:
        case MirRvalueKind::UdpSendTo:
        case MirRvalueKind::UdpRecv:
        case MirRvalueKind::TlsConnect:
        case MirRvalueKind::TlsConnectInsecure:
        case MirRvalueKind::TlsSend:
        case MirRvalueKind::TlsRecv:
        case MirRvalueKind::TlsListen:
        case MirRvalueKind::TlsListenerAccept:
            return false;
        case MirRvalueKind::Binary:
            // Avoid eliminating potentially trapping integer div/mod.
            if (rv.bin_op == BinOp::Div || rv.bin_op == BinOp::Mod) return false;
            return true;
        default:
            return true;
    }
}

bool native_block_dominates(const MirFn& fn, BlockId def, BlockId target) {
    if (def == target) return true;
    if (fn.entry >= fn.blocks.size() || def >= fn.blocks.size() ||
        target >= fn.blocks.size())
        return false;
    auto reachable = [&](BlockId goal, bool stop_at_def) {
        std::vector<bool> vis(fn.blocks.size(), false);
        std::queue<BlockId> q;
        if (fn.entry >= fn.blocks.size() || !fn.blocks[fn.entry].alive) return false;
        vis[fn.entry] = true;
        q.push(fn.entry);
        while (!q.empty()) {
            BlockId cur = q.front();
            q.pop();
            if (cur == goal) return true;
            if (stop_at_def && cur == def) continue;
            const auto& t = fn.blocks[cur].term;
            auto push = [&](BlockId tgt) {
                if (tgt != kInvalidMirId && tgt < fn.blocks.size() &&
                    fn.blocks[tgt].alive && !vis[tgt]) {
                    vis[tgt] = true;
                    q.push(tgt);
                }
            };
            if (t.kind == MirTermKind::Goto || t.kind == MirTermKind::Call) push(t.target);
            else if (t.kind == MirTermKind::Branch) {
                push(t.target);
                push(t.else_target);
            }
        }
        return false;
    };
    if (!reachable(def, false) || !reachable(target, false)) return false;
    return !reachable(target, true);
}

// Propagates a one-write copy/move alias such as `_3c = copy _6c` or
// `_18 = copy _17` by rewriting every read of the destination to the source.
// The source may be a parameter (naturally single-valued) or itself have a
// single write that dominates the copy; the destination must have exactly one
// write, no address-taken/drop/aggregate writes, and its definition must
// dominate every read. Returns true after rewriting one alias.
bool native_propagate_copy_move_alias_once(MirFn& fn, const SemanticInfo& sem) {
    const size_t n = fn.locals.size();
    if (n == 0) return false;
    std::vector<int> write_cnt(n, 0);
    std::vector<int> read_cnt(n, 0);
    std::vector<int> other_cnt(n, 0);
    struct WriteLoc {
        BlockId bb = kInvalidMirId;
        size_t stmt = 0;
    };
    std::vector<WriteLoc> write_loc(n);
    struct Def {
        size_t bb;
        size_t stmt;
        LocalId dst;
        LocalId src;
    };
    std::vector<Def> defs;

    auto note_read = [&](const MirOperand& op) {
        if (op.kind == MirOperandKind::Copy || op.kind == MirOperandKind::Move) {
            if (op.place.local < n) ++read_cnt[op.place.local];
        } else if (op.kind == MirOperandKind::AddrOf) {
            if (op.place.local < n) ++other_cnt[op.place.local];
        }
    };
    auto note_write = [&](LocalId lid, BlockId bb, size_t stmt) {
        if (lid >= n) return;
        ++write_cnt[lid];
        write_loc[lid] = {bb, stmt};
    };
    for (size_t bi = 0; bi < fn.blocks.size(); ++bi) {
        const MirBasicBlock& bb = fn.blocks[bi];
        if (!bb.alive) continue;
        for (size_t si = 0; si < bb.stmts.size(); ++si) {
            const MirStmt& st = bb.stmts[si];
            if (st.kind == MirStmtKind::Nop) continue;
            if (st.kind == MirStmtKind::Assign) {
                if (st.lhs.local < n) {
                    note_write(st.lhs.local, bb.id, si);
                    if (!st.lhs.is_bare_local()) ++other_cnt[st.lhs.local];
                }
                if (st.rhs.arena_local != kInvalidMirId && st.rhs.arena_local < n)
                    ++other_cnt[st.rhs.arena_local];
                if (st.lhs.is_bare_local() && st.rhs.kind == MirRvalueKind::Use &&
                    (st.rhs.a.kind == MirOperandKind::Copy ||
                     st.rhs.a.kind == MirOperandKind::Move) &&
                    st.rhs.a.place.is_bare_local() &&
                    st.lhs.local != st.rhs.a.place.local) {
                    defs.push_back({bb.id, si, st.lhs.local, st.rhs.a.place.local});
                }
            } else if (st.kind == MirStmtKind::CompoundAssign) {
                if (st.lhs.local < n) {
                    note_write(st.lhs.local, bb.id, si);
                    ++other_cnt[st.lhs.local];
                }
            } else if (st.kind == MirStmtKind::ScopeSpawn) {
                if (st.spawn_dest < n) note_write(st.spawn_dest, bb.id, si);
                if (st.spawn_scope_local < n) ++other_cnt[st.spawn_scope_local];
            } else if (st.kind == MirStmtKind::Drop || st.kind == MirStmtKind::RegionFree ||
                       st.kind == MirStmtKind::ScopeCancel || st.kind == MirStmtKind::ScopeFree ||
                       st.kind == MirStmtKind::ChanFree || st.kind == MirStmtKind::AtomicFree ||
                       st.kind == MirStmtKind::FileFree || st.kind == MirStmtKind::StringFree ||
                       st.kind == MirStmtKind::VecFree || st.kind == MirStmtKind::SliceFree ||
                       st.kind == MirStmtKind::MapFree || st.kind == MirStmtKind::TcpFree ||
                       st.kind == MirStmtKind::TcpListenerFree || st.kind == MirStmtKind::UdpFree || st.kind == MirStmtKind::TlsFree ||
                       st.kind == MirStmtKind::TlsListenerFree) {
                if (st.local < n) ++other_cnt[st.local];
            } else if (st.kind == MirStmtKind::RegionWrite) {
                if (st.lhs.local < n) ++other_cnt[st.lhs.local];
            }
            native_for_each_stmt_read(st, note_read);
        }
        if (bb.term.kind == MirTermKind::Branch) note_read(bb.term.cond);
        else if (bb.term.kind == MirTermKind::Return && bb.term.has_ret_val)
            note_read(bb.term.ret_val);
        else if (bb.term.kind == MirTermKind::Call) {
            for (const auto& a : bb.term.args) note_read(a);
            if (bb.term.has_call_dest) note_write(bb.term.call_dest.local, bb.id, bb.stmts.size());
        }
    }

    for (const Def& d : defs) {
        if (d.dst >= n || d.src >= n) continue;
        const MirLocal& dl = fn.locals[d.dst];
        const MirLocal& sl = fn.locals[d.src];
        if (dl.is_param || dl.is_inout || dl.is_arena || dl.is_conc_scope) continue;
        if (sl.is_inout || sl.is_arena || sl.is_conc_scope) continue;
        if (write_cnt[d.dst] != 1 || other_cnt[d.dst] != 0) continue;
        if (read_cnt[d.dst] == 0) continue;
        if (other_cnt[d.src] != 0) continue;
        if (write_cnt[d.src] > 1) continue;
        if (dl.type_id == 0 || dl.type_id != sl.type_id) continue;
        if (dl.type_id >= sem.types.size()) continue;
        if (!sem.is_copy(dl.type_id)) continue;
        if (sem.lookup_drop(dl.type_id) != kInvalidId) continue;
        // A single write to the source must dominate the copy and precede it
        // when both live in the same block.
        if (write_cnt[d.src] == 1) {
            const WriteLoc& w = write_loc[d.src];
            if (!native_block_dominates(fn, w.bb, static_cast<BlockId>(d.bb))) continue;
            if (w.bb == static_cast<BlockId>(d.bb) && w.stmt >= d.stmt) continue;
        }
        // The copy must dominate every read, and same-block reads must come
        // after it.
        bool reads_ok = true;
        for (size_t bi = 0; bi < fn.blocks.size() && reads_ok; ++bi) {
            const MirBasicBlock& bb = fn.blocks[bi];
            if (!bb.alive) continue;
            bool has_read = false;
            for (size_t si = 0; si < bb.stmts.size() && !has_read; ++si) {
                if (bb.stmts[si].kind == MirStmtKind::Nop) continue;
                native_for_each_stmt_read(bb.stmts[si], [&](const MirOperand& op) {
                    if ((op.kind == MirOperandKind::Copy || op.kind == MirOperandKind::Move) &&
                        op.place.local == d.dst) {
                        has_read = true;
                        if (bb.id == static_cast<BlockId>(d.bb) && si < d.stmt)
                            reads_ok = false;
                    }
                });
            }
            bool term_reads = false;
            if (bb.term.kind == MirTermKind::Branch) {
                const MirOperand& op = bb.term.cond;
                if ((op.kind == MirOperandKind::Copy || op.kind == MirOperandKind::Move) &&
                    op.place.local == d.dst)
                    term_reads = true;
            } else if (bb.term.kind == MirTermKind::Return && bb.term.has_ret_val) {
                const MirOperand& op = bb.term.ret_val;
                if ((op.kind == MirOperandKind::Copy || op.kind == MirOperandKind::Move) &&
                    op.place.local == d.dst)
                    term_reads = true;
            } else if (bb.term.kind == MirTermKind::Call) {
                for (const auto& op : bb.term.args) {
                    if ((op.kind == MirOperandKind::Copy || op.kind == MirOperandKind::Move) &&
                        op.place.local == d.dst)
                        term_reads = true;
                }
            }
            if ((has_read || term_reads) &&
                !native_block_dominates(fn, static_cast<BlockId>(d.bb), bb.id))
                reads_ok = false;
        }
        if (!reads_ok) continue;
        auto rewrite_op = [&](MirOperand& op) {
            if ((op.kind == MirOperandKind::Copy || op.kind == MirOperandKind::Move) &&
                op.place.local == d.dst)
                op.place.local = d.src;
        };
        for (auto& bb : fn.blocks) {
            if (!bb.alive) continue;
            for (auto& st : bb.stmts) {
                if (st.kind == MirStmtKind::Nop) continue;
                native_for_each_stmt_read(st, [&](MirOperand& op) { rewrite_op(op); });
            }
            if (bb.term.kind == MirTermKind::Branch) rewrite_op(bb.term.cond);
            else if (bb.term.kind == MirTermKind::Return && bb.term.has_ret_val)
                rewrite_op(bb.term.ret_val);
            else if (bb.term.kind == MirTermKind::Call)
                for (auto& a : bb.term.args) rewrite_op(a);
        }
        fn.blocks[d.bb].stmts[d.stmt].kind = MirStmtKind::Nop;
        return true;
    }
    return false;
}

bool native_thread_empty_gotos(MirFn& fn) {
    bool changed = false;
    auto resolve = [&](BlockId start) -> BlockId {
        BlockId cur = start;
        for (int depth = 0; depth < 16; ++depth) {
            if (cur >= fn.blocks.size() || !fn.blocks[cur].alive) break;
            const auto& bb = fn.blocks[cur];
            bool empty = true;
            for (const auto& st : bb.stmts) {
                if (st.kind != MirStmtKind::Nop) {
                    empty = false;
                    break;
                }
            }
            if (empty && bb.term.kind == MirTermKind::Goto && bb.term.target != cur)
                cur = bb.term.target;
            else
                break;
        }
        return cur;
    };
    for (auto& bb : fn.blocks) {
        if (!bb.alive) continue;
        if (bb.term.kind == MirTermKind::Goto || bb.term.kind == MirTermKind::Call) {
            BlockId nt = resolve(bb.term.target);
            if (nt != bb.term.target) {
                bb.term.target = nt;
                changed = true;
            }
        } else if (bb.term.kind == MirTermKind::Branch) {
            BlockId nt = resolve(bb.term.target);
            BlockId ne = resolve(bb.term.else_target);
            if (nt != bb.term.target) {
                bb.term.target = nt;
                changed = true;
            }
            if (ne != bb.term.else_target) {
                bb.term.else_target = ne;
                changed = true;
            }
            if (bb.term.target == bb.term.else_target) {
                bb.term.kind = MirTermKind::Goto;
                bb.term.else_target = kInvalidMirId;
                changed = true;
            }
        }
    }
    return changed;
}

bool native_merge_linear_blocks(MirFn& fn) {
    const size_t n = fn.blocks.size();
    bool any = false;
    for (;;) {
        bool merged = false;
        for (size_t ai = 0; ai < n && !merged; ++ai) {
            MirBasicBlock& a = fn.blocks[ai];
            if (!a.alive || a.term.kind != MirTermKind::Goto) continue;
            const BlockId b = a.term.target;
            if (b == kInvalidMirId || b >= n || b == ai) continue;
            if (b == fn.entry || !fn.blocks[b].alive) continue;
            int preds = 0;
            for (const MirBasicBlock& p : fn.blocks) {
                if (!p.alive) continue;
                if (p.term.kind == MirTermKind::Goto ||
                    p.term.kind == MirTermKind::Call) {
                    if (p.term.target == b) ++preds;
                } else if (p.term.kind == MirTermKind::Branch) {
                    if (p.term.target == b) ++preds;
                    if (p.term.else_target == b) ++preds;
                }
            }
            if (preds != 1) continue;
            MirBasicBlock& target = fn.blocks[b];
            a.stmts.reserve(a.stmts.size() + target.stmts.size());
            for (auto& st : target.stmts) a.stmts.push_back(std::move(st));
            a.term = target.term;
            target.stmts.clear();
            target.term = MirTerminator{};
            target.alive = false;
            merged = true;
            any = true;
        }
        if (!merged) break;
    }
    return any;
}

bool native_prune_unreachable(MirFn& fn) {
    std::vector<bool> vis(fn.blocks.size(), false);
    if (fn.entry >= fn.blocks.size()) return false;
    std::queue<BlockId> q;
    vis[fn.entry] = true;
    q.push(fn.entry);
    while (!q.empty()) {
        BlockId id = q.front();
        q.pop();
        const auto& t = fn.blocks[id].term;
        auto push = [&](BlockId target) {
            if (target < fn.blocks.size() && !vis[target]) {
                vis[target] = true;
                q.push(target);
            }
        };
        if (t.kind == MirTermKind::Goto || t.kind == MirTermKind::Call) push(t.target);
        else if (t.kind == MirTermKind::Branch) {
            push(t.target);
            push(t.else_target);
        }
    }
    bool changed = false;
    for (size_t i = 0; i < fn.blocks.size(); ++i) {
        if (fn.blocks[i].alive && !vis[i]) {
            fn.blocks[i].alive = false;
            fn.blocks[i].stmts.clear();
            changed = true;
        }
    }
    return changed;
}

bool native_eliminate_dead_assigns(MirFn& fn) {
    std::unordered_set<LocalId> used;
    auto mark = [&](const MirOperand& op) {
        if (op.kind == MirOperandKind::Copy || op.kind == MirOperandKind::Move ||
            op.kind == MirOperandKind::AddrOf)
            used.insert(op.place.local);
    };
    for (const MirBasicBlock& bb : fn.blocks) {
        if (!bb.alive) continue;
        for (const MirStmt& st : bb.stmts) {
            if (st.kind == MirStmtKind::Nop) continue;
            if (st.kind == MirStmtKind::Assign) {
                if (!st.lhs.is_bare_local()) used.insert(st.lhs.local);
            } else if (st.kind == MirStmtKind::CompoundAssign) {
                used.insert(st.lhs.local);
            } else if (st.kind == MirStmtKind::Drop || st.kind == MirStmtKind::RegionFree ||
                       st.kind == MirStmtKind::ScopeCancel || st.kind == MirStmtKind::ScopeFree ||
                       st.kind == MirStmtKind::ChanFree || st.kind == MirStmtKind::AtomicFree ||
                       st.kind == MirStmtKind::FileFree || st.kind == MirStmtKind::StringFree ||
                       st.kind == MirStmtKind::VecFree || st.kind == MirStmtKind::SliceFree ||
                       st.kind == MirStmtKind::MapFree || st.kind == MirStmtKind::TcpFree ||
                       st.kind == MirStmtKind::TcpListenerFree || st.kind == MirStmtKind::UdpFree || st.kind == MirStmtKind::TlsFree) {
                used.insert(st.local);
            } else if (st.kind == MirStmtKind::ScopeSpawn) {
                used.insert(st.spawn_scope_local);
                used.insert(st.spawn_dest);
            }
            native_for_each_stmt_read(st, mark);
        }
        if (bb.term.kind == MirTermKind::Branch) mark(bb.term.cond);
        else if (bb.term.kind == MirTermKind::Return && bb.term.has_ret_val)
            mark(bb.term.ret_val);
        else if (bb.term.kind == MirTermKind::Call) {
            for (const auto& a : bb.term.args) mark(a);
            if (bb.term.has_call_dest && !bb.term.call_dest.is_bare_local())
                used.insert(bb.term.call_dest.local);
        }
    }
    bool changed = false;
    for (auto& bb : fn.blocks) {
        if (!bb.alive) continue;
        for (auto& st : bb.stmts) {
            if (st.kind == MirStmtKind::Assign && st.lhs.is_bare_local() &&
                st.lhs.local < fn.locals.size() &&
                !fn.locals[st.lhs.local].is_param &&
                !fn.locals[st.lhs.local].is_arena &&
                !fn.locals[st.lhs.local].is_conc_scope &&
                !used.count(st.lhs.local) && native_pure_rvalue(st.rhs)) {
                st.kind = MirStmtKind::Nop;
                changed = true;
            }
        }
    }
    return changed;
}

// Increment 35: forward a single-use binary temporary into its only read.
//   t = A op B ; ... ; dst = copy t
// becomes
//   ... ; dst = A op B
// when t is a compiler temp with exactly one write and one read, both in the
// same block with the read after the write, the operands are plain locals or
// integer constants, no operand local is written in between and none is
// address-taken anywhere in the function.
bool native_forward_single_use_binary_once(MirFn& fn, const SemanticInfo& sem) {
    const size_t n = fn.locals.size();
    if (n == 0) return false;
    auto is_local_stmt = [](MirStmtKind k) {
        return k == MirStmtKind::Drop || k == MirStmtKind::RegionFree ||
               k == MirStmtKind::ScopeCancel || k == MirStmtKind::ScopeFree ||
               k == MirStmtKind::ChanFree || k == MirStmtKind::AtomicFree ||
               k == MirStmtKind::FileFree || k == MirStmtKind::StringFree ||
               k == MirStmtKind::VecFree || k == MirStmtKind::SliceFree ||
               k == MirStmtKind::MapFree || k == MirStmtKind::TcpFree ||
               k == MirStmtKind::TcpListenerFree || k == MirStmtKind::UdpFree ||
               k == MirStmtKind::TlsFree || k == MirStmtKind::TlsListenerFree;
    };
    struct ReadLoc { size_t bb = 0; size_t stmt = 0; };
    std::vector<int> writes(n, 0), reads(n, 0);
    std::vector<bool> addr_taken(n, false);
    std::vector<ReadLoc> read_loc(n);
    auto note_read = [&](const MirOperand& op, size_t bi, size_t si) {
        if (op.place.local >= n) return;
        if (op.kind == MirOperandKind::Copy || op.kind == MirOperandKind::Move) {
            ++reads[op.place.local];
            read_loc[op.place.local] = {bi, si};
        } else if (op.kind == MirOperandKind::AddrOf) {
            addr_taken[op.place.local] = true;
        }
    };
    auto note_write = [&](LocalId lid) {
        if (lid < n) ++writes[lid];
    };
    for (size_t bi = 0; bi < fn.blocks.size(); ++bi) {
        const MirBasicBlock& bb = fn.blocks[bi];
        if (!bb.alive) continue;
        for (size_t si = 0; si < bb.stmts.size(); ++si) {
            const MirStmt& st = bb.stmts[si];
            if (st.kind == MirStmtKind::Nop) continue;
            if (st.kind == MirStmtKind::Assign || st.kind == MirStmtKind::CompoundAssign)
                note_write(st.lhs.local);
            else if (st.kind == MirStmtKind::ScopeSpawn)
                note_write(st.spawn_dest);
            else if (is_local_stmt(st.kind))
                note_write(st.local);
            native_for_each_stmt_read(st, [&](const MirOperand& op) {
                note_read(op, bi, si);
            });
        }
        const MirTerminator& tm = bb.term;
        if (tm.kind == MirTermKind::Branch) {
            note_read(tm.cond, bi, bb.stmts.size());
        } else if (tm.kind == MirTermKind::Return && tm.has_ret_val) {
            note_read(tm.ret_val, bi, bb.stmts.size());
        } else if (tm.kind == MirTermKind::Call) {
            for (const MirOperand& a : tm.args)
                note_read(a, bi, bb.stmts.size());
            if (tm.has_call_dest) note_write(tm.call_dest.local);
        }
    }
    for (size_t bi = 0; bi < fn.blocks.size(); ++bi) {
        MirBasicBlock& bb = fn.blocks[bi];
        if (!bb.alive) continue;
        for (size_t si = 0; si < bb.stmts.size(); ++si) {
            MirStmt& def = bb.stmts[si];
            if (def.kind != MirStmtKind::Assign || !def.lhs.is_bare_local()) continue;
            const LocalId t = def.lhs.local;
            if (t >= n) continue;
            const MirLocal& tloc = fn.locals[t];
            if (!tloc.is_temp || tloc.is_param || tloc.is_inout ||
                tloc.is_arena || tloc.is_conc_scope) continue;
            if (writes[t] != 1 || reads[t] != 1) continue;
            if (def.rhs.kind != MirRvalueKind::Binary) continue;
            if (def.rhs.type_id != tloc.type_id || tloc.type_id >= sem.types.size()) continue;
            const TypeKind tk = sem.types[tloc.type_id].kind;
            if (!is_integer(tk) || tk == TypeKind::Bool || tk == TypeKind::Char) continue;
            if (def.rhs.bin_op != BinOp::Add && def.rhs.bin_op != BinOp::Sub &&
                def.rhs.bin_op != BinOp::Mul && def.rhs.bin_op != BinOp::BitAnd &&
                def.rhs.bin_op != BinOp::BitOr && def.rhs.bin_op != BinOp::BitXor)
                continue;
            const ReadLoc rl = read_loc[t];
            if (rl.bb != bi || rl.stmt <= si || rl.stmt >= bb.stmts.size()) continue;
            MirStmt& use = bb.stmts[rl.stmt];
            if (use.kind != MirStmtKind::Assign || !use.lhs.is_bare_local()) continue;
            if (use.lhs.local >= n || use.lhs.local == t) continue;
            if (fn.locals[use.lhs.local].type_id != tloc.type_id) continue;
            if (use.rhs.kind != MirRvalueKind::Use) continue;
            if ((use.rhs.a.kind != MirOperandKind::Copy &&
                 use.rhs.a.kind != MirOperandKind::Move) ||
                !use.rhs.a.place.is_bare_local() ||
                use.rhs.a.place.local != t) continue;
            bool ops_ok = true;
            for (const MirOperand* o : {&def.rhs.a, &def.rhs.b}) {
                if (o->kind == MirOperandKind::Copy || o->kind == MirOperandKind::Move) {
                    if (!o->place.is_bare_local() || o->place.local >= n) {
                        ops_ok = false;
                        break;
                    }
                    const LocalId lid = o->place.local;
                    const MirLocal& loc = fn.locals[lid];
                    if (loc.is_inout || loc.is_arena || loc.is_conc_scope ||
                        addr_taken[lid]) {
                        ops_ok = false;
                        break;
                    }
                    for (size_t k = si + 1; k < rl.stmt && ops_ok; ++k) {
                        const MirStmt& mid = bb.stmts[k];
                        if (mid.kind == MirStmtKind::Assign ||
                            mid.kind == MirStmtKind::CompoundAssign) {
                            if (mid.lhs.local == lid) ops_ok = false;
                        } else if (mid.kind == MirStmtKind::ScopeSpawn) {
                            if (mid.spawn_dest == lid) ops_ok = false;
                        } else if (is_local_stmt(mid.kind)) {
                            if (mid.local == lid) ops_ok = false;
                        }
                    }
                    if (!ops_ok) break;
                } else if (o->kind == MirOperandKind::Const) {
                    if (o->constant.kind != MirConstKind::Int &&
                        o->constant.kind != MirConstKind::Char) {
                        ops_ok = false;
                        break;
                    }
                } else {
                    ops_ok = false;
                    break;
                }
            }
            if (!ops_ok) continue;
            use.rhs = def.rhs;
            def.kind = MirStmtKind::Nop;
            def.rhs = MirRvalue();
            return true;
        }
    }
    return false;
}

bool native_forward_single_use_binary(MirProgram& prog, const SemanticInfo& sem) {
    bool any = false;
    for (MirFn& fn : prog.functions) {
        if (fn.is_extern || fn.blocks.empty()) continue;
        for (int iter = 0; iter < 32; ++iter) {
            if (!native_forward_single_use_binary_once(fn, sem)) break;
            any = true;
        }
    }
    return any;
}

void cleanup_mir_after_inline(MirProgram& prog, const SemanticInfo& sem) {
    for (MirFn& fn : prog.functions) {
        if (fn.is_extern || fn.blocks.empty()) continue;
        for (int iter = 0; iter < 32; ++iter) {
            bool changed = false;
            for (int p = 0; p < 32; ++p) {
                if (!native_propagate_copy_move_alias_once(fn, sem)) break;
                changed = true;
            }
            changed |= native_thread_empty_gotos(fn);
            changed |= native_merge_linear_blocks(fn);
            changed |= native_eliminate_dead_assigns(fn);
            changed |= native_prune_unreachable(fn);
            if (!changed) break;
        }
        for (auto& bb : fn.blocks) {
            if (!bb.alive) continue;
            std::vector<MirStmt> kept;
            kept.reserve(bb.stmts.size());
            for (auto& st : bb.stmts) {
                if (st.kind != MirStmtKind::Nop) kept.push_back(std::move(st));
            }
            bb.stmts = std::move(kept);
        }
    }
}

// Increment 34: fold self-recursive tail calls with an associative accumulator
// into a loop. A function containing
//   ... ; res = f(args...) -> B
//   B: r = res op X ; return r
// where op has an identity is rewritten so the trailing self-call becomes a
// backward jump: the accumulator is updated with X, the parameters are
// refreshed, and control returns to the function body. Every other return
// accumulates its value first. This avoids a fresh stack frame for every
// trailing call while preserving the exact integer result.
bool optimize_self_tail_recursion(MirProgram& prog, const SemanticInfo& sem) {
    auto bare_local = [](const MirOperand& op, LocalId& lid) -> bool {
        if ((op.kind == MirOperandKind::Copy || op.kind == MirOperandKind::Move) &&
            op.place.is_bare_local()) {
            lid = op.place.local;
            return true;
        }
        return false;
    };
    auto is_param = [](const MirFn& f, LocalId lid) {
        return std::find(f.param_locals.begin(), f.param_locals.end(), lid) !=
               f.param_locals.end();
    };
    auto op_identity = [](BinOp op, int64_t& id) -> bool {
        switch (op) {
            case BinOp::Add: id = 0; return true;
            case BinOp::Mul: id = 1; return true;
            case BinOp::BitOr: id = 0; return true;
            case BinOp::BitXor: id = 0; return true;
            default: return false;
        }
    };
    bool any = false;
    for (MirFn& fn : prog.functions) {
        if (fn.is_extern || fn.blocks.empty()) continue;
        if (fn.entry >= fn.blocks.size() || !fn.blocks[fn.entry].alive) continue;
        if (fn.param_locals.empty()) continue;
        if (fn.ret_type >= sem.types.size()) continue;
        const TypeKind rk = sem.types[fn.ret_type].kind;
        if (!is_integer(rk) || rk == TypeKind::Bool || rk == TypeKind::Char) continue;
        bool params_ok = true;
        for (LocalId p : fn.param_locals) {
            if (p >= fn.locals.size() || fn.locals[p].is_inout ||
                fn.locals[p].is_arena || fn.locals[p].is_conc_scope) {
                params_ok = false;
                break;
            }
        }
        if (!params_ok) continue;

        size_t call_bi = 0;
        size_t cont_bi = 0;
        BinOp comb_op = BinOp::Add;
        int64_t comb_identity = 0;
        MirOperand x_op;
        std::vector<MirOperand> call_args;
        bool found = false;
        for (size_t bi = 0; bi < fn.blocks.size() && !found; ++bi) {
            const MirBasicBlock& cb = fn.blocks[bi];
            if (!cb.alive) continue;
            const MirTerminator& t = cb.term;
            if (t.kind != MirTermKind::Call) continue;
            if (t.fn_idx != fn.fn_idx) continue;
            if (!t.has_call_dest || !t.call_dest.is_bare_local()) continue;
            if (t.call_dest.local >= fn.locals.size()) continue;
            if (t.args.size() != fn.param_locals.size()) continue;
            if (t.target == kInvalidMirId || t.target >= fn.blocks.size()) continue;
            if (t.target == bi || t.target == fn.entry) continue;
            const MirBasicBlock& B = fn.blocks[t.target];
            if (!B.alive) continue;
            if (B.term.kind != MirTermKind::Return || !B.term.has_ret_val) continue;

            const LocalId r = t.call_dest.local;
            if (is_param(fn, r)) continue;
            if (fn.locals[r].is_inout || fn.locals[r].is_arena ||
                fn.locals[r].is_conc_scope) continue;

            bool args_ok = true;
            for (const MirOperand& a : t.args) {
                if (a.kind == MirOperandKind::Copy || a.kind == MirOperandKind::Move) {
                    if (!a.place.is_bare_local() || a.place.local >= fn.locals.size() ||
                        is_param(fn, a.place.local) ||
                        fn.locals[a.place.local].is_inout ||
                        fn.locals[a.place.local].is_arena ||
                        fn.locals[a.place.local].is_conc_scope) {
                        args_ok = false;
                        break;
                    }
                } else if (a.kind == MirOperandKind::Const) {
                    if (a.constant.kind != MirConstKind::Int) {
                        args_ok = false;
                        break;
                    }
                } else {
                    args_ok = false;
                    break;
                }
            }
            if (!args_ok) continue;

            int preds = 0;
            for (const MirBasicBlock& p : fn.blocks) {
                if (!p.alive) continue;
                if (p.term.kind == MirTermKind::Goto || p.term.kind == MirTermKind::Call) {
                    if (p.term.target == t.target) ++preds;
                } else if (p.term.kind == MirTermKind::Branch) {
                    if (p.term.target == t.target) ++preds;
                    if (p.term.else_target == t.target) ++preds;
                }
            }
            if (preds != 1) continue;
            const MirStmt* comb = nullptr;
            bool stmts_ok = true;
            for (const MirStmt& st : B.stmts) {
                if (st.kind == MirStmtKind::Nop) continue;
                if (comb != nullptr || st.kind != MirStmtKind::Assign) {
                    stmts_ok = false;
                    break;
                }
                comb = &st;
            }
            if (!stmts_ok || comb == nullptr) continue;
            if (!comb->lhs.is_bare_local() || comb->lhs.local >= fn.locals.size()) continue;
            if (comb->rhs.kind != MirRvalueKind::Binary) continue;
            if (comb->rhs.type_id != fn.ret_type) continue;

            int64_t identity = 0;
            if (!op_identity(comb->rhs.bin_op, identity)) continue;

            LocalId ret_lid = kInvalidMirId;
            if (!bare_local(B.term.ret_val, ret_lid) ||
                ret_lid != comb->lhs.local)
                continue;

            LocalId a_lid = kInvalidMirId;
            LocalId b_lid = kInvalidMirId;
            MirOperand other;
            if (bare_local(comb->rhs.a, a_lid) && a_lid == r)
                other = comb->rhs.b;
            else if (bare_local(comb->rhs.b, b_lid) && b_lid == r)
                other = comb->rhs.a;
            else
                continue;

            LocalId x_lid = kInvalidMirId;
            if (bare_local(other, x_lid)) {
                if (x_lid >= fn.locals.size() || x_lid == r ||
                    x_lid == comb->lhs.local)
                    continue;
                if (fn.locals[x_lid].is_inout || fn.locals[x_lid].is_arena ||
                    fn.locals[x_lid].is_conc_scope)
                    continue;
            } else if (other.kind == MirOperandKind::Const &&
                       other.constant.kind == MirConstKind::Int) {
                // integer constant operand
            } else {
                continue;
            }
            int writes = 0;
            int reads = 0;
            bool bad = false;
            for (const MirBasicBlock& bb : fn.blocks) {
                if (!bb.alive) continue;
                for (const MirStmt& st : bb.stmts) {
                    if (st.kind == MirStmtKind::Assign ||
                        st.kind == MirStmtKind::CompoundAssign) {
                        if (st.lhs.local == r) ++writes;
                    } else if (st.kind == MirStmtKind::ScopeSpawn) {
                        if (st.spawn_dest == r) ++writes;
                    } else if (st.kind == MirStmtKind::Drop ||
                               st.kind == MirStmtKind::RegionFree ||
                               st.kind == MirStmtKind::ScopeCancel ||
                               st.kind == MirStmtKind::ScopeFree ||
                               st.kind == MirStmtKind::ChanFree ||
                               st.kind == MirStmtKind::AtomicFree ||
                               st.kind == MirStmtKind::FileFree ||
                               st.kind == MirStmtKind::StringFree ||
                               st.kind == MirStmtKind::VecFree ||
                               st.kind == MirStmtKind::SliceFree ||
                               st.kind == MirStmtKind::MapFree ||
                               st.kind == MirStmtKind::TcpFree ||
                               st.kind == MirStmtKind::TcpListenerFree ||
                               st.kind == MirStmtKind::UdpFree ||
                               st.kind == MirStmtKind::TlsFree ||
                               st.kind == MirStmtKind::TlsListenerFree) {
                        if (st.local == r) ++writes;
                    }
                    native_for_each_stmt_read(st, [&](const MirOperand& o) {
                        if (o.kind == MirOperandKind::AddrOf &&
                            (o.place.local == r || o.place.local == x_lid))
                            bad = true;
                        if ((o.kind == MirOperandKind::Copy ||
                             o.kind == MirOperandKind::Move) &&
                            o.place.local == r)
                            ++reads;
                    });
                }
                const MirTerminator& tm = bb.term;
                if (tm.kind == MirTermKind::Branch) {
                    if (tm.cond.kind == MirOperandKind::AddrOf &&
                        (tm.cond.place.local == r || tm.cond.place.local == x_lid))
                        bad = true;
                    if ((tm.cond.kind == MirOperandKind::Copy ||
                         tm.cond.kind == MirOperandKind::Move) &&
                        tm.cond.place.local == r)
                        ++reads;
                } else if (tm.kind == MirTermKind::Return) {
                    if (!tm.has_ret_val) {
                        bad = true;
                    } else {
                        if (tm.ret_val.kind == MirOperandKind::AddrOf &&
                            (tm.ret_val.place.local == r || tm.ret_val.place.local == x_lid))
                            bad = true;
                        if ((tm.ret_val.kind == MirOperandKind::Copy ||
                             tm.ret_val.kind == MirOperandKind::Move) &&
                            tm.ret_val.place.local == r)
                            ++reads;
                    }
                } else if (tm.kind == MirTermKind::Call) {
                    if (tm.has_call_dest && tm.call_dest.local == r) ++writes;
                    for (const MirOperand& a : tm.args) {
                        if (a.kind == MirOperandKind::AddrOf &&
                            (a.place.local == r || a.place.local == x_lid))
                            bad = true;
                        if ((a.kind == MirOperandKind::Copy ||
                             a.kind == MirOperandKind::Move) &&
                            a.place.local == r)
                            ++reads;
                    }
                }
            }
            if (bad || writes != 1 || reads != 1) continue;

            call_bi = bi;
            cont_bi = t.target;
            comb_op = comb->rhs.bin_op;
            comb_identity = identity;
            call_args = t.args;
            if (other.kind == MirOperandKind::Move) other.kind = MirOperandKind::Copy;
            x_op = other;
            found = true;
        }
        if (!found) continue;
        const LocalId acc = fn.add_local("", fn.ret_type, false, false, false, true, false);
        const BlockId old_entry = fn.entry;
        const BlockId head = fn.add_block();
        fn.blocks[head].stmts = std::move(fn.blocks[old_entry].stmts);
        fn.blocks[head].term = fn.blocks[old_entry].term;
        fn.blocks[head].alive = true;
        // Back-edges to the old entry now land on the loop head so they do not
        // reset the accumulator.
        for (MirBasicBlock& bb : fn.blocks) {
            if (!bb.alive || bb.id == old_entry) continue;
            if (bb.term.kind == MirTermKind::Goto || bb.term.kind == MirTermKind::Call) {
                if (bb.term.target == old_entry) bb.term.target = head;
            } else if (bb.term.kind == MirTermKind::Branch) {
                if (bb.term.target == old_entry) bb.term.target = head;
                if (bb.term.else_target == old_entry) bb.term.else_target = head;
            }
        }

        MirPlace acc_place;
        acc_place.local = acc;
        MirConst idc;
        idc.kind = MirConstKind::Int;
        idc.type_id = fn.ret_type;
        idc.int_val = comb_identity;
        MirStmt init;
        init.kind = MirStmtKind::Assign;
        init.lhs = acc_place;
        init.rhs.kind = MirRvalueKind::Use;
        init.rhs.a = MirOperand::cval(idc);
        init.rhs.type_id = fn.ret_type;
        fn.blocks[old_entry].stmts.clear();
        fn.blocks[old_entry].stmts.push_back(std::move(init));
        fn.blocks[old_entry].term = MirTerminator();
        fn.blocks[old_entry].term.kind = MirTermKind::Goto;
        fn.blocks[old_entry].term.target = head;
        fn.blocks[old_entry].alive = true;

        const size_t real_call_bi = (call_bi == static_cast<size_t>(old_entry)) ? head : call_bi;
        MirBasicBlock& cb = fn.blocks[real_call_bi];
        MirStmt acc_stmt;
        acc_stmt.kind = MirStmtKind::Assign;
        acc_stmt.lhs = acc_place;
        acc_stmt.rhs.kind = MirRvalueKind::Binary;
        acc_stmt.rhs.bin_op = comb_op;
        acc_stmt.rhs.a = MirOperand::copy(acc_place, fn.ret_type);
        acc_stmt.rhs.b = x_op;
        acc_stmt.rhs.type_id = fn.ret_type;
        cb.stmts.push_back(std::move(acc_stmt));
        for (size_t i = 0; i < call_args.size(); ++i) {
            MirStmt assign;
            assign.kind = MirStmtKind::Assign;
            assign.lhs.local = fn.param_locals[i];
            assign.rhs.kind = MirRvalueKind::Use;
            assign.rhs.a = call_args[i];
            assign.rhs.type_id = fn.locals[fn.param_locals[i]].type_id;
            cb.stmts.push_back(std::move(assign));
        }
        cb.term = MirTerminator();
        cb.term.kind = MirTermKind::Goto;
        cb.term.target = head;

        fn.blocks[cont_bi].alive = false;
        fn.blocks[cont_bi].stmts.clear();
        fn.blocks[cont_bi].term = MirTerminator();

        // Every remaining return folds its value into the accumulator.
        for (MirBasicBlock& bb : fn.blocks) {
            if (!bb.alive) continue;
            if (bb.term.kind != MirTermKind::Return || !bb.term.has_ret_val) continue;
            MirStmt acc_ret;
            acc_ret.kind = MirStmtKind::Assign;
            acc_ret.lhs = acc_place;
            acc_ret.rhs.kind = MirRvalueKind::Binary;
            acc_ret.rhs.bin_op = comb_op;
            acc_ret.rhs.a = MirOperand::copy(acc_place, fn.ret_type);
            acc_ret.rhs.b = bb.term.ret_val;
            acc_ret.rhs.type_id = fn.ret_type;
            bb.stmts.push_back(std::move(acc_ret));
            bb.term.ret_val = MirOperand::copy(acc_place, fn.ret_type);
        }
        any = true;
    }
    return any;
}

} // namespace

CodegenOutput X86_64Backend::emit_mir(const MirProgram& mir, const SemanticInfo& sem,
                                       OptProfile profile) {
    return emit_mir_for_target(mir, sem, profile, NativeTargetOS::Linux);
}

CodegenOutput X86_64Backend::emit_mir_for_target(const MirProgram& mir,
                                                 const SemanticInfo& sem,
                                                 OptProfile,
                                                 NativeTargetOS target_os) {
    CodegenOutput out;
    std::ostringstream text;
    std::ostringstream rodata;
    std::vector<NativeDebugFn> debug_fns;
    std::map<std::string, std::string> str_labels;
    size_t str_counter = 0;
    size_t local_label = 0;
    Layouts layouts(sem);

    // Increment 14: inline small leaf functions (native only). Work on a
    // private copy so the C99 path and the driver's MIR are untouched; if the
    // rewrite fails structural verification, fall back to the original.
    MirProgram work = mir;
    if (!work.debug_info) {
        inline_small_leaf_calls(work, sem);
        cleanup_mir_after_inline(work, sem);
        // Increment 34: self-recursive tail calls with an associative accumulator.
        optimize_self_tail_recursion(work, sem);
        // Increment 36: bounded self-inlining of small recursive functions.
        inline_self_calls(work, sem);
        cleanup_mir_after_inline(work, sem);
    }
    // Increment 35: forward single-use binary temporaries into their only read.
    native_forward_single_use_binary(work, sem);
    {
        std::string verr;
        if (!verify_mir(work, sem, verr)) work = mir;
    }
    const std::vector<TypeId> elem_dtor_types = collect_elem_dtor_types(work, sem);

    // Spawn sites are numbered in declaration order so the caller-side
    // pthread_create can reference the matching trampoline.
    std::map<const MirStmt*, uint32_t> spawn_ids;
    for (const MirFn& fn : work.functions) {
        for (const MirBasicBlock& bb : fn.blocks) {
            if (!bb.alive) continue;
            for (const MirStmt& st : bb.stmts) {
                if (st.kind == MirStmtKind::ScopeSpawn)
                    spawn_ids.emplace(&st, static_cast<uint32_t>(spawn_ids.size()));
            }
        }
    }
    text << "    .file 1 " << asm_quoted_string(mir.source_path.empty() ? "main.rime" : mir.source_path) << "\n";
    text << "    .text\n";
    for (const auto& kv : spawn_ids) {
        std::string err;
        if (!emit_spawn_trampoline(text, sem, layouts, *kv.first, kv.second, target_os, err)) {
            out.ok = false;
            out.error = err;
            return out;
        }
    }
    for (const MirFn& fn : work.functions) {
        FnEmitter e(fn, sem, layouts, text, rodata, str_labels, str_counter, local_label, spawn_ids, work, target_os, scheduler_mode);
        e.emit();
        if (!e.ok()) {
            out.ok = false;
            out.error = e.error();
            return out;
        }
        if (work.debug_info) {
            debug_fns.push_back(e.debug_entry());
        }
    }

    if (work.entry_fn_idx != kInvalidMirId) {
        const FnSig& main_sig = sem.functions[work.entry_fn_idx];
        const bool takes_args = main_sig.param_types.size() == 1 &&
                                 sem.types[main_sig.param_types[0]].kind == TypeKind::Args;
        const bool unit_main = (main_sig.ret_type == sem.unit_type() || main_sig.ret_type == 0);
        if (scheduler_mode != SchedulerMode::Pthread) {
            text << "    .p2align 4\n";
            text << ".Lrime_sched_root:\n";
            if (target_os == NativeTargetOS::Windows) {
                text << "    pushq %rbp\n";
                text << "    movq %rsp, %rbp\n";
                text << "    subq $208, %rsp\n";
                for (int i = 6; i <= 15; ++i)
                    text << "    movdqu %xmm" << i << ", " << (32 + (i - 6) * 16) << "(%rsp)\n";
                text << "    movq %rdi, 192(%rsp)\n";
                text << "    movq %rsi, 200(%rsp)\n";
                if (takes_args) text << "    leaq .Lrime_args(%rip), %rdi\n";
                text << "    call " << main_sig.c_name << "\n";
                if (unit_main) text << "    xorl %eax, %eax\n";
                for (int i = 6; i <= 15; ++i)
                    text << "    movdqu " << (32 + (i - 6) * 16) << "(%rsp), %xmm" << i << "\n";
                text << "    movq 192(%rsp), %rdi\n";
                text << "    movq 200(%rsp), %rsi\n";
                text << "    addq $208, %rsp\n";
                text << "    leave\n";
                text << "    ret\n";
            } else {
                text << "    pushq %rbp\n";
                text << "    movq %rsp, %rbp\n";
                if (takes_args) text << "    leaq .Lrime_args(%rip), %rdi\n";
                text << "    call " << main_sig.c_name << "\n";
                if (unit_main) text << "    xorl %eax, %eax\n";
                text << "    movslq %eax, %rax\n";
                text << "    leave\n";
                text << "    ret\n";
            }

            text << "    .globl main\n";
            text << "    .type main, @function\n";
            text << "main:\n";
            if (target_os == NativeTargetOS::Windows) {
                text << "    pushq %rbp\n";
                text << "    movq %rsp, %rbp\n";
                text << "    subq $208, %rsp\n";
                for (int i = 6; i <= 15; ++i)
                    text << "    movdqu %xmm" << i << ", " << (32 + (i - 6) * 16) << "(%rsp)\n";
                text << "    movq %rdi, 192(%rsp)\n";
                text << "    movq %rsi, 200(%rsp)\n";
                if (takes_args) {
                    text << "    leaq .Lrime_args(%rip), %rax\n";
                    text << "    movslq %ecx, %rcx\n";
                    text << "    movq %rcx, (%rax)\n";
                    text << "    movq %rdx, 8(%rax)\n";
                }
            } else {
                text << "    pushq %rbp\n";
                text << "    movq %rsp, %rbp\n";
                if (takes_args) {
                    text << "    leaq .Lrime_args(%rip), %rax\n";
                    text << "    movslq %edi, %rcx\n";
                    text << "    movq %rcx, (%rax)\n";
                    text << "    movq %rsi, 8(%rax)\n";
                }
            }
            const int mode_value = scheduler_mode == SchedulerMode::Cooperative ? 1 : 2;
            const unsigned workers = scheduler_workers == 0 ? 2u : scheduler_workers;
            text << "    movl $" << mode_value << ", %edi\n";
            text << "    movq $" << workers << ", %rsi\n";
            text << "    movabsq $" << scheduler_seed << ", %rdx\n";
            text << "    call rime_sched_init@PLT\n";
            text << "    leaq .Lrime_sched_root(%rip), %rdi\n";
            text << "    call rime_sched_run@PLT\n";
            if (target_os == NativeTargetOS::Windows) {
                for (int i = 6; i <= 15; ++i)
                    text << "    movdqu " << (32 + (i - 6) * 16) << "(%rsp), %xmm" << i << "\n";
                text << "    movq 192(%rsp), %rdi\n";
                text << "    movq 200(%rsp), %rsi\n";
                text << "    addq $208, %rsp\n";
            }
            text << "    leave\n";
            text << "    ret\n";
        } else {
        text << "    .globl main\n";
        text << "    .type main, @function\n";
        text << "main:\n";
        if (target_os == NativeTargetOS::Windows) {
            text << "    pushq %rbp\n";
            text << "    movq %rsp, %rbp\n";
            text << "    subq $176, %rsp\n";
            for (int i = 6; i <= 15; ++i) {
                text << "    movdqu %xmm" << i << ", " << ((i - 6) * 16) << "(%rsp)\n";
            }
            text << "    movq %rdi, 160(%rsp)\n";
            text << "    movq %rsi, 168(%rsp)\n";
            if (takes_args) {
                text << "    leaq .Lrime_args(%rip), %rax\n";
                text << "    movslq %ecx, %rcx\n";
                text << "    movq %rcx, (%rax)\n";
                text << "    movq %rdx, 8(%rax)\n";
                text << "    movq %rax, %rdi\n";
            }
            text << "    call " << main_sig.c_name << "\n";
            if (unit_main) {
                text << "    xorl %eax, %eax\n";
            }
            for (int i = 6; i <= 15; ++i) {
                text << "    movdqu " << ((i - 6) * 16) << "(%rsp), %xmm" << i << "\n";
            }
            text << "    movq 160(%rsp), %rdi\n";
            text << "    movq 168(%rsp), %rsi\n";
            text << "    addq $176, %rsp\n";
            text << "    leave\n";
            text << "    ret\n";
        } else {
        text << "    pushq %rbp\n";
        text << "    movq %rsp, %rbp\n";
        if (takes_args) {
            text << "    leaq .Lrime_args(%rip), %rax\n";
            text << "    movslq %edi, %rcx\n";
            text << "    movq %rcx, (%rax)\n";
            text << "    movq %rsi, 8(%rax)\n";
            text << "    movq %rax, %rdi\n";
        }
        text << "    call " << main_sig.c_name << "\n";
        // Unit-returning mains must not leak the callee's %eax as the exit
        // status; only value-returning mains pass their result through.
        if (unit_main) {
            text << "    xorl %eax, %eax\n";
        }
        text << "    leave\n";
        text << "    ret\n";
        }
        }
    }

    if (target_os == NativeTargetOS::Windows) {
        // MSYS2/Cygwin stdio streams are macros over __getreent()->_stdin/_stdout/_stderr.
        text << "    .p2align 4\n";
        for (const auto& ent : {
                 std::pair<const char*, int>{".Lrime_win_stdout", 16},
                 std::pair<const char*, int>{".Lrime_win_stdin", 8},
                 std::pair<const char*, int>{".Lrime_win_stderr", 24}}) {
            text << ent.first << ":\n";
            text << "    subq $40, %rsp\n";
            text << "    call __getreent\n";
            text << "    addq $40, %rsp\n";
            text << "    movq " << ent.second << "(%rax), %rax\n";
            text << "    ret\n";
        }
    }

    emit_concurrency_runtime(text);

    // Arena runtime: arena = { void* head }; chunk = { void* prev; size_t cap; size_t used; u8 data[]; }.
    text << "    .p2align 4\n";
    text << ".Lrime_arena_alloc:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    pushq %r12\n";
    text << "    pushq %r13\n";
    text << "    subq $8, %rsp\n";
    text << "    movq %rdi, %rbx\n";
    text << "    leaq 15(%rsi), %r12\n";
    text << "    andq $-16, %r12\n";
    text << "    testq %r12, %r12\n";
    text << "    jne .Lrime_arena_alloc_aligned\n";
    text << "    movq $16, %r12\n";
    text << ".Lrime_arena_alloc_aligned:\n";
    text << "    movq (%rbx), %rax\n";
    text << "    testq %rax, %rax\n";
    text << "    je .Lrime_arena_alloc_grow\n";
    text << "    movq 8(%rax), %rcx\n";
    text << "    subq 16(%rax), %rcx\n";
    text << "    cmpq %r12, %rcx\n";
    text << "    jae .Lrime_arena_alloc_fit\n";
    text << ".Lrime_arena_alloc_grow:\n";
    text << "    movq $4096, %r13\n";
    text << "    cmpq %r13, %r12\n";
    text << "    jbe .Lrime_arena_alloc_cap\n";
    text << "    movq %r12, %r13\n";
    text << ".Lrime_arena_alloc_cap:\n";
    text << "    leaq 24(%r13), %rdi\n";
    text << "    call malloc@PLT\n";
    text << "    testq %rax, %rax\n";
    text << "    jne .Lrime_arena_alloc_ok\n";
    text << "    call abort@PLT\n";
    text << ".Lrime_arena_alloc_ok:\n";
    text << "    movq (%rbx), %rcx\n";
    text << "    movq %rcx, (%rax)\n";
    text << "    movq %r13, 8(%rax)\n";
    text << "    movq $0, 16(%rax)\n";
    text << "    movq %rax, (%rbx)\n";
    text << ".Lrime_arena_alloc_fit:\n";
    text << "    movq (%rbx), %rax\n";
    text << "    movq 16(%rax), %rcx\n";
    text << "    leaq 24(%rax), %rdx\n";
    text << "    addq %rcx, %rdx\n";
    text << "    addq %r12, %rcx\n";
    text << "    movq %rcx, 16(%rax)\n";
    text << "    movq %rdx, %rax\n";
    text << "    addq $8, %rsp\n";
    text << "    popq %r13\n";
    text << "    popq %r12\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";
    text << "    .p2align 4\n";
    text << ".Lrime_arena_free:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    pushq %r12\n";
    text << "    movq %rdi, %rbx\n";
    text << "    movq (%rbx), %rdi\n";
    text << "    testq %rdi, %rdi\n";
    text << "    je .Lrime_arena_free_done\n";
    text << ".Lrime_arena_free_loop:\n";
    text << "    movq (%rdi), %r12\n";
    text << "    call free@PLT\n";
    text << "    movq %r12, %rdi\n";
    text << "    testq %rdi, %rdi\n";
    text << "    jne .Lrime_arena_free_loop\n";
    text << ".Lrime_arena_free_done:\n";
    text << "    movq $0, (%rbx)\n";
    text << "    popq %r12\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";

    // Args and stdin runtime.
    text << "    .section .bss\n";
    text << "    .p2align 3\n";
    text << ".Lrime_args:\n";
    text << "    .zero 16\n";
    text << ".Lrime_tls_ctx_ptr:\n";
    text << "    .zero 8\n";
    text << "    .section .text\n";
    text << "    .p2align 4\n";
    text << ".Lrime_args_get:\n";
    text << "    testq %rdi, %rdi\n";
    text << "    je .Lrime_args_get_none\n";
    text << "    testq %rsi, %rsi\n";
    text << "    js .Lrime_args_get_none\n";
    text << "    cmpq (%rdi), %rsi\n";
    text << "    jge .Lrime_args_get_none\n";
    text << "    movq 8(%rdi), %rcx\n";
    text << "    movq (%rcx,%rsi,8), %rdi\n";
    text << "    movq %rdi, (%rdx)\n";
    text << "    xorq %rax, %rax\n";
    text << ".Lrime_args_get_len:\n";
    text << "    cmpb $0, (%rdi,%rax)\n";
    text << "    je .Lrime_args_get_done\n";
    text << "    incq %rax\n";
    text << "    jmp .Lrime_args_get_len\n";
    text << ".Lrime_args_get_done:\n";
    text << "    movq %rax, 8(%rdx)\n";
    text << "    movl $1, %eax\n";
    text << "    ret\n";
    text << ".Lrime_args_get_none:\n";
    text << "    xorl %eax, %eax\n";
    text << "    ret\n";
    text << "    .p2align 4\n";
    text << ".Lrime_stdin_read_line:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    pushq %r12\n";
    text << "    movq %rdi, %rbx\n";
    text << "    movl $2, %edi\n";
    text << "    call rime_native_io_slot_addr@PLT\n";
    text << "    movq %rax, %r12\n";
    if (target_os == NativeTargetOS::Windows) {
        text << "    call .Lrime_win_stdin\n";
        text << "    movq %rax, %rdx\n";
    } else {
        text << "    movq stdin@GOTPCREL(%rip), %rax\n";
        text << "    movq (%rax), %rdx\n";
    }
    text << "    movq %r12, %rdi\n";
    text << "    leaq 8(%r12), %rsi\n";
    text << "    call getline@PLT\n";
    text << "    testq %rax, %rax\n";
    text << "    jle .Lrime_stdin_read_line_none\n";
    text << "    movq (%r12), %rcx\n";
    text << "    cmpb $10, -1(%rcx,%rax)\n";
    text << "    jne .Lrime_stdin_read_line_cr\n";
    text << "    decq %rax\n";
    text << ".Lrime_stdin_read_line_cr:\n";
    text << "    testq %rax, %rax\n";
    text << "    jle .Lrime_stdin_read_line_store\n";
    text << "    cmpb $13, -1(%rcx,%rax)\n";
    text << "    jne .Lrime_stdin_read_line_store\n";
    text << "    decq %rax\n";
    text << ".Lrime_stdin_read_line_store:\n";
    text << "    movb $0, (%rcx,%rax)\n";
    text << "    movq %rcx, (%rbx)\n";
    text << "    movq %rax, 8(%rbx)\n";
    text << "    movl $1, %eax\n";
    text << "    jmp .Lrime_stdin_read_line_done\n";
    text << ".Lrime_stdin_read_line_none:\n";
    text << "    xorl %eax, %eax\n";
    text << ".Lrime_stdin_read_line_done:\n";
    text << "    popq %r12\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";
    text << "    .p2align 4\n";
    text << ".Lrime_stdin_read_all:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    pushq %r12\n";
    if (target_os == NativeTargetOS::Windows) {
        text << "    call .Lrime_win_stdin\n";
        text << "    movq %rax, %r12\n";
    } else {
        text << "    movq stdin@GOTPCREL(%rip), %rax\n";
        text << "    movq (%rax), %r12\n";
    }
    text << "    movl $3, %edi\n";
    text << "    call rime_native_io_slot_addr@PLT\n";
    text << "    movq %rax, %rbx\n";
    text << "    movq %rbx, %rdi\n";
    text << "    leaq 8(%rbx), %rsi\n";
    text << "    movl $-1, %edx\n";
    text << "    movq %r12, %rcx\n";
    text << "    call getdelim@PLT\n";
    text << "    testq %rax, %rax\n";
    text << "    js .Lrime_stdin_read_all_empty\n";
    text << "    movq %rax, %rdx\n";
    text << "    movq (%rbx), %rax\n";
    text << "    jmp .Lrime_stdin_read_all_done\n";
    text << ".Lrime_stdin_read_all_empty:\n";
    text << "    leaq .Lrime_empty(%rip), %rax\n";
    text << "    xorl %edx, %edx\n";
    text << ".Lrime_stdin_read_all_done:\n";
    text << "    popq %r12\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";
    text << "    .p2align 4\n";
    text << ".Lrime_str_dup:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    pushq %r12\n";
    text << "    pushq %r13\n";
    text << "    subq $8, %rsp\n";
    text << "    movq %rdi, %rbx\n";
    text << "    movq %rsi, %r12\n";
    text << "    leaq 1(%r12), %rdi\n";
    text << "    call malloc@PLT\n";
    text << "    testq %rax, %rax\n";
    text << "    je .Lrime_str_dup_done\n";
    text << "    movq %rax, %r13\n";
    text << "    movq %r13, %rdi\n";
    text << "    movq %rbx, %rsi\n";
    text << "    movq %r12, %rdx\n";
    text << "    call memcpy@PLT\n";
    text << "    movb $0, (%r13,%r12)\n";
    text << "    movq %r13, %rax\n";
    text << ".Lrime_str_dup_done:\n";
    text << "    addq $8, %rsp\n";
    text << "    popq %r13\n";
    text << "    popq %r12\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";
    text << "    .p2align 4\n";
    text << ".Lrime_file_open:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    pushq %r12\n";
    text << "    pushq %r13\n";
    text << "    pushq %r14\n";
    text << "    movq %rdi, %rbx\n";
    text << "    movq %rsi, %r12\n";
    text << "    movq %rdx, %r13\n";
    text << "    movq %rcx, %r14\n";
    text << "    movq %rbx, %rdi\n";
    text << "    movq %r12, %rsi\n";
    text << "    call .Lrime_str_dup\n";
    text << "    testq %rax, %rax\n";
    text << "    je .Lrime_file_open_fail\n";
    text << "    movq %rax, %rbx\n";
    text << "    movq %r13, %rdi\n";
    text << "    movq %r14, %rsi\n";
    text << "    call .Lrime_str_dup\n";
    text << "    testq %rax, %rax\n";
    text << "    je .Lrime_file_open_free_path\n";
    text << "    movq %rax, %r12\n";
    text << "    movq %rbx, %rdi\n";
    text << "    movq %r12, %rsi\n";
    text << "    call fopen@PLT\n";
    text << "    movq %rax, %r13\n";
    text << "    movq %rbx, %rdi\n";
    text << "    call free@PLT\n";
    text << "    movq %r12, %rdi\n";
    text << "    call free@PLT\n";
    text << "    testq %r13, %r13\n";
    text << "    je .Lrime_file_open_fail\n";
    text << "    movq $8, %rdi\n";
    text << "    call malloc@PLT\n";
    text << "    testq %rax, %rax\n";
    text << "    je .Lrime_file_open_fclose\n";
    text << "    movq %r13, (%rax)\n";
    text << "    jmp .Lrime_file_open_done\n";
    text << ".Lrime_file_open_fclose:\n";
    text << "    movq %r13, %rdi\n";
    text << "    call fclose@PLT\n";
    text << "    xorl %eax, %eax\n";
    text << "    jmp .Lrime_file_open_done\n";
    text << ".Lrime_file_open_free_path:\n";
    text << "    movq %rbx, %rdi\n";
    text << "    call free@PLT\n";
    text << ".Lrime_file_open_fail:\n";
    text << "    xorl %eax, %eax\n";
    text << ".Lrime_file_open_done:\n";
    text << "    popq %r14\n";
    text << "    popq %r13\n";
    text << "    popq %r12\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";
    text << "    .p2align 4\n";
    text << ".Lrime_file_is_open:\n";
    text << "    testq %rdi, %rdi\n";
    text << "    je .Lrime_file_is_open_no\n";
    text << "    movq (%rdi), %rax\n";
    text << "    testq %rax, %rax\n";
    text << "    setne %al\n";
    text << "    movzbl %al, %eax\n";
    text << "    ret\n";
    text << ".Lrime_file_is_open_no:\n";
    text << "    xorl %eax, %eax\n";
    text << "    ret\n";
    text << "    .p2align 4\n";
    text << ".Lrime_file_read_line:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    pushq %r12\n";
    text << "    movq %rsi, %rbx\n";
    text << "    testq %rdi, %rdi\n";
    text << "    je .Lrime_file_read_line_none\n";
    text << "    movq (%rdi), %rdx\n";
    text << "    testq %rdx, %rdx\n";
    text << "    je .Lrime_file_read_line_none\n";
    text << "    movq %rdx, %r12\n";
    text << "    movl $0, %edi\n";
    text << "    call rime_native_io_slot_addr@PLT\n";
    text << "    movq %rax, %rdi\n";
    text << "    leaq 8(%rax), %rsi\n";
    text << "    movq %r12, %rdx\n";
    text << "    call getline@PLT\n";
    text << "    testq %rax, %rax\n";
    text << "    jle .Lrime_file_read_line_none\n";
    text << "    movq %rax, %r12\n";
    text << "    movl $0, %edi\n";
    text << "    call rime_native_io_slot_addr@PLT\n";
    text << "    movq (%rax), %rcx\n";
    text << "    cmpb $10, -1(%rcx,%r12)\n";
    text << "    jne .Lrime_file_read_line_cr\n";
    text << "    decq %r12\n";
    text << ".Lrime_file_read_line_cr:\n";
    text << "    testq %r12, %r12\n";
    text << "    je .Lrime_file_read_line_store\n";
    text << "    cmpb $13, -1(%rcx,%r12)\n";
    text << "    jne .Lrime_file_read_line_store\n";
    text << "    decq %r12\n";
    text << ".Lrime_file_read_line_store:\n";
    text << "    movb $0, (%rcx,%r12)\n";
    text << "    movq %rcx, (%rbx)\n";
    text << "    movq %r12, 8(%rbx)\n";
    text << "    movl $1, %eax\n";
    text << "    jmp .Lrime_file_read_line_done\n";
    text << ".Lrime_file_read_line_none:\n";
    text << "    xorl %eax, %eax\n";
    text << ".Lrime_file_read_line_done:\n";
    text << "    popq %r12\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";
    text << "    .p2align 4\n";
    text << ".Lrime_file_read_all:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    pushq %r12\n";
    text << "    testq %rdi, %rdi\n";
    text << "    je .Lrime_file_read_all_empty\n";
    text << "    movq (%rdi), %r12\n";
    text << "    testq %r12, %r12\n";
    text << "    je .Lrime_file_read_all_empty\n";
    text << "    movl $1, %edi\n";
    text << "    call rime_native_io_slot_addr@PLT\n";
    text << "    movq %rax, %rbx\n";
    text << "    movq %rbx, %rdi\n";
    text << "    leaq 8(%rbx), %rsi\n";
    text << "    movl $-1, %edx\n";
    text << "    movq %r12, %rcx\n";
    text << "    call getdelim@PLT\n";
    text << "    testq %rax, %rax\n";
    text << "    js .Lrime_file_read_all_empty\n";
    text << "    movq %rax, %rdx\n";
    text << "    movq (%rbx), %rax\n";
    text << "    popq %r12\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";
    text << ".Lrime_file_read_all_empty:\n";
    text << "    leaq .Lrime_empty(%rip), %rax\n";
    text << "    xorl %edx, %edx\n";
    text << "    popq %r12\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";
    text << "    .p2align 4\n";
    text << ".Lrime_file_write:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    subq $8, %rsp\n";
    text << "    testq %rdi, %rdi\n";
    text << "    je .Lrime_file_write_fail\n";
    text << "    movq (%rdi), %rcx\n";
    text << "    testq %rcx, %rcx\n";
    text << "    je .Lrime_file_write_fail\n";
    text << "    testq %rdx, %rdx\n";
    text << "    je .Lrime_file_write_ok\n";
    text << "    movq %rdx, %rbx\n";
    text << "    movq %rsi, %rdi\n";
    text << "    movq $1, %rsi\n";
    text << "    movq %rbx, %rdx\n";
    text << "    call fwrite@PLT\n";
    text << "    cmpq %rbx, %rax\n";
    text << "    sete %al\n";
    text << "    movzbl %al, %eax\n";
    text << "    jmp .Lrime_file_write_done\n";
    text << ".Lrime_file_write_ok:\n";
    text << "    movl $1, %eax\n";
    text << "    jmp .Lrime_file_write_done\n";
    text << ".Lrime_file_write_fail:\n";
    text << "    xorl %eax, %eax\n";
    text << ".Lrime_file_write_done:\n";
    text << "    addq $8, %rsp\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";
    text << "    .p2align 4\n";
    text << ".Lrime_file_seek:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    subq $8, %rsp\n";
    text << "    movq %rdi, %rbx\n";
    text << "    testq %rbx, %rbx\n";
    text << "    je .Lrime_file_seek_fail\n";
    text << "    movq (%rbx), %rdi\n";
    text << "    testq %rdi, %rdi\n";
    text << "    je .Lrime_file_seek_fail\n";
    text << "    call fseek@PLT\n";
    text << "    testl %eax, %eax\n";
    text << "    jne .Lrime_file_seek_fail\n";
    text << "    movq (%rbx), %rdi\n";
    text << "    call ftell@PLT\n";
    text << "    jmp .Lrime_file_seek_done\n";
    text << ".Lrime_file_seek_fail:\n";
    text << "    movq $-1, %rax\n";
    text << ".Lrime_file_seek_done:\n";
    text << "    addq $8, %rsp\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";
    text << "    .p2align 4\n";
    text << ".Lrime_file_tell:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    testq %rdi, %rdi\n";
    text << "    je .Lrime_file_tell_fail\n";
    text << "    movq (%rdi), %rdi\n";
    text << "    testq %rdi, %rdi\n";
    text << "    je .Lrime_file_tell_fail\n";
    text << "    call ftell@PLT\n";
    text << "    jmp .Lrime_file_tell_done\n";
    text << ".Lrime_file_tell_fail:\n";
    text << "    movq $-1, %rax\n";
    text << ".Lrime_file_tell_done:\n";
    text << "    popq %rbp\n";
    text << "    ret\n";
    text << "    .p2align 4\n";
    text << ".Lrime_file_flush:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    testq %rdi, %rdi\n";
    text << "    je .Lrime_file_flush_done\n";
    text << "    movq (%rdi), %rdi\n";
    text << "    testq %rdi, %rdi\n";
    text << "    je .Lrime_file_flush_done\n";
    text << "    call fflush@PLT\n";
    text << ".Lrime_file_flush_done:\n";
    text << "    popq %rbp\n";
    text << "    ret\n";
    text << "    .p2align 4\n";
    text << ".Lrime_file_close:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    subq $8, %rsp\n";
    text << "    testq %rdi, %rdi\n";
    text << "    je .Lrime_file_close_done\n";
    text << "    movq %rdi, %rbx\n";
    text << "    movq (%rbx), %rdi\n";
    text << "    testq %rdi, %rdi\n";
    text << "    je .Lrime_file_close_done\n";
    text << "    call fclose@PLT\n";
    text << "    movq $0, (%rbx)\n";
    text << ".Lrime_file_close_done:\n";
    text << "    addq $8, %rsp\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";
    text << "    .p2align 4\n";
    text << ".Lrime_file_free:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    subq $8, %rsp\n";
    text << "    testq %rdi, %rdi\n";
    text << "    je .Lrime_file_free_done\n";
    text << "    movq %rdi, %rbx\n";
    text << "    movq (%rbx), %rdi\n";
    text << "    testq %rdi, %rdi\n";
    text << "    je .Lrime_file_free_mem\n";
    text << "    call fclose@PLT\n";
    text << ".Lrime_file_free_mem:\n";
    text << "    movq %rbx, %rdi\n";
    text << "    call free@PLT\n";
    text << ".Lrime_file_free_done:\n";
    text << "    addq $8, %rsp\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";

    text << "    .p2align 4\n";
    text << ".Lrime_string_new:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    movq $24, %rdi\n";
    text << "    call malloc@PLT\n";
    text << "    testq %rax, %rax\n";
    text << "    je .Lrime_string_new_abort\n";
    text << "    movq $0, (%rax)\n";
    text << "    movq $0, 8(%rax)\n";
    text << "    movq $0, 16(%rax)\n";
    text << "    popq %rbp\n";
    text << "    ret\n";
    text << ".Lrime_string_new_abort:\n";
    text << "    call abort@PLT\n";
    text << "    .p2align 4\n";
    text << ".Lrime_string_reserve:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    pushq %r12\n";
    text << "    testq %rdi, %rdi\n";
    text << "    je .Lrime_string_reserve_done\n";
    text << "    movq %rdi, %rbx\n";
    text << "    movq 16(%rbx), %rax\n";
    text << "    cmpq %rax, %rsi\n";
    text << "    jbe .Lrime_string_reserve_done\n";
    text << "    movq %rsi, %r12\n";
    text << "    testq %rax, %rax\n";
    text << "    jne .Lrime_string_reserve_loop\n";
    text << "    movq $16, %rax\n";
    text << ".Lrime_string_reserve_loop:\n";
    text << "    cmpq %r12, %rax\n";
    text << "    jae .Lrime_string_reserve_got\n";
    text << "    addq %rax, %rax\n";
    text << "    jmp .Lrime_string_reserve_loop\n";
    text << ".Lrime_string_reserve_got:\n";
    text << "    movq %rax, %r12\n";
    text << "    movq (%rbx), %rdi\n";
    text << "    movq %r12, %rsi\n";
    text << "    call realloc@PLT\n";
    text << "    testq %rax, %rax\n";
    text << "    je .Lrime_string_reserve_abort\n";
    text << "    movq %rax, (%rbx)\n";
    text << "    movq %r12, 16(%rbx)\n";
    text << "    jmp .Lrime_string_reserve_done\n";
    text << ".Lrime_string_reserve_abort:\n";
    text << "    call abort@PLT\n";
    text << ".Lrime_string_reserve_done:\n";
    text << "    popq %r12\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";
    text << "    .p2align 4\n";
    text << ".Lrime_string_from:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    pushq %r12\n";
    text << "    pushq %r13\n";
    text << "    subq $8, %rsp\n";
    text << "    movq %rdi, %rbx\n";
    text << "    movq %rsi, %r12\n";
    text << "    call .Lrime_string_new\n";
    text << "    movq %rax, %r13\n";
    text << "    movq %r13, %rdi\n";
    text << "    leaq 1(%r12), %rsi\n";
    text << "    call .Lrime_string_reserve\n";
    text << "    movq (%r13), %rdi\n";
    text << "    movq %rbx, %rsi\n";
    text << "    movq %r12, %rdx\n";
    text << "    call memcpy@PLT\n";
    text << "    movq %r12, 8(%r13)\n";
    text << "    movq (%r13), %rax\n";
    text << "    movb $0, (%rax,%r12)\n";
    text << "    movq %r13, %rax\n";
    text << "    addq $8, %rsp\n";
    text << "    popq %r13\n";
    text << "    popq %r12\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";
    text << "    .p2align 4\n";
    text << ".Lrime_string_len:\n";
    text << "    testq %rdi, %rdi\n";
    text << "    je .Lrime_string_len_zero\n";
    text << "    movq 8(%rdi), %rax\n";
    text << "    ret\n";
    text << ".Lrime_string_len_zero:\n";
    text << "    xorl %eax, %eax\n";
    text << "    ret\n";
    text << "    .p2align 4\n";
    text << ".Lrime_string_is_empty:\n";
    text << "    testq %rdi, %rdi\n";
    text << "    je .Lrime_string_is_empty_yes\n";
    text << "    movq 8(%rdi), %rax\n";
    text << "    testq %rax, %rax\n";
    text << "    sete %al\n";
    text << "    movzbl %al, %eax\n";
    text << "    ret\n";
    text << ".Lrime_string_is_empty_yes:\n";
    text << "    movl $1, %eax\n";
    text << "    ret\n";
    text << "    .p2align 4\n";
    text << ".Lrime_string_push:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    pushq %r12\n";
    text << "    pushq %r13\n";
    text << "    subq $8, %rsp\n";
    text << "    testq %rdi, %rdi\n";
    text << "    je .Lrime_string_push_done\n";
    text << "    movq %rdi, %rbx\n";
    text << "    movq %rsi, %r12\n";
    text << "    movq %rdx, %r13\n";
    text << "    movq 8(%rbx), %rsi\n";
    text << "    addq %r13, %rsi\n";
    text << "    addq $1, %rsi\n";
    text << "    movq %rbx, %rdi\n";
    text << "    call .Lrime_string_reserve\n";
    text << "    movq (%rbx), %rdi\n";
    text << "    addq 8(%rbx), %rdi\n";
    text << "    movq %r12, %rsi\n";
    text << "    movq %r13, %rdx\n";
    text << "    call memcpy@PLT\n";
    text << "    movq 8(%rbx), %rax\n";
    text << "    addq %r13, %rax\n";
    text << "    movq %rax, 8(%rbx)\n";
    text << "    movq (%rbx), %rcx\n";
    text << "    movb $0, (%rcx,%rax)\n";
    text << ".Lrime_string_push_done:\n";
    text << "    addq $8, %rsp\n";
    text << "    popq %r13\n";
    text << "    popq %r12\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";
    text << "    .p2align 4\n";
    text << ".Lrime_string_push_char:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    pushq %r12\n";
    text << "    testq %rdi, %rdi\n";
    text << "    je .Lrime_string_push_char_done\n";
    text << "    movq %rdi, %rbx\n";
    text << "    movq %rsi, %r12\n";
    text << "    movq 8(%rbx), %rsi\n";
    text << "    addq $2, %rsi\n";
    text << "    movq %rbx, %rdi\n";
    text << "    call .Lrime_string_reserve\n";
    text << "    movq (%rbx), %rcx\n";
    text << "    movq 8(%rbx), %rax\n";
    text << "    movb %r12b, (%rcx,%rax)\n";
    text << "    addq $1, %rax\n";
    text << "    movq %rax, 8(%rbx)\n";
    text << "    movb $0, (%rcx,%rax)\n";
    text << ".Lrime_string_push_char_done:\n";
    text << "    popq %r12\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";
    text << "    .p2align 4\n";
    text << ".Lrime_string_clear:\n";
    text << "    testq %rdi, %rdi\n";
    text << "    je .Lrime_string_clear_done\n";
    text << "    movq $0, 8(%rdi)\n";
    text << "    movq (%rdi), %rax\n";
    text << "    testq %rax, %rax\n";
    text << "    je .Lrime_string_clear_done\n";
    text << "    movb $0, (%rax)\n";
    text << ".Lrime_string_clear_done:\n";
    text << "    ret\n";
    text << "    .p2align 4\n";
    text << ".Lrime_string_as_str:\n";
    text << "    testq %rdi, %rdi\n";
    text << "    je .Lrime_string_as_str_empty\n";
    text << "    movq (%rdi), %rax\n";
    text << "    testq %rax, %rax\n";
    text << "    je .Lrime_string_as_str_empty\n";
    text << "    movq 8(%rdi), %rdx\n";
    text << "    ret\n";
    text << ".Lrime_string_as_str_empty:\n";
    text << "    leaq .Lrime_empty(%rip), %rax\n";
    text << "    xorl %edx, %edx\n";
    text << "    ret\n";
    text << "    .p2align 4\n";
    text << ".Lrime_string_free:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    pushq %r12\n";
    text << "    testq %rdi, %rdi\n";
    text << "    je .Lrime_string_free_done\n";
    text << "    movq %rdi, %rbx\n";
    text << "    movq (%rbx), %rdi\n";
    text << "    call free@PLT\n";
    text << "    movq %rbx, %rdi\n";
    text << "    call free@PLT\n";
    text << ".Lrime_string_free_done:\n";
    text << "    popq %r12\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";

    // vec_new(elem_size, cap, dtor) -> rime_vec*
    text << "    .p2align 4\n";
    text << ".Lrime_vec_new:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    pushq %r12\n";
    text << "    pushq %r13\n";
    text << "    pushq %r14\n";
    text << "    movq %rdi, %rbx\n";
    text << "    movq %rsi, %r12\n";
    text << "    movq %rdx, %r14\n";
    text << "    testq %rbx, %rbx\n";
    text << "    jne .Lvn_es_ok\n";
    text << "    movq $1, %rbx\n";
    text << ".Lvn_es_ok:\n";
    text << "    movl $40, %edi\n";
    text << "    call malloc@PLT\n";
    text << "    testq %rax, %rax\n";
    text << "    jne .Lvn_v_ok\n";
    text << "    call abort@PLT\n";
    text << ".Lvn_v_ok:\n";
    text << "    movq %rax, %r13\n";
    text << "    movq $0, 0(%r13)\n";
    text << "    movq $0, 8(%r13)\n";
    text << "    movq %r12, 16(%r13)\n";
    text << "    movq %rbx, 24(%r13)\n";
    text << "    movq %r14, 32(%r13)\n";
    text << "    testq %r12, %r12\n";
    text << "    je .Lvn_done\n";
    text << "    movq %r12, %rdi\n";
    text << "    imulq %rbx, %rdi\n";
    text << "    call malloc@PLT\n";
    text << "    testq %rax, %rax\n";
    text << "    jne .Lvn_data_ok\n";
    text << "    call abort@PLT\n";
    text << ".Lvn_data_ok:\n";
    text << "    movq %rax, 0(%r13)\n";
    text << ".Lvn_done:\n";
    text << "    movq %r13, %rax\n";
    text << "    popq %r14\n";
    text << "    popq %r13\n";
    text << "    popq %r12\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";

    // vec_reserve(v, need)
    text << "    .p2align 4\n";
    text << ".Lrime_vec_reserve:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    pushq %r12\n";
    text << "    pushq %r13\n";
    text << "    subq $8, %rsp\n";
    text << "    movq %rdi, %rbx\n";
    text << "    movq %rsi, %r12\n";
    text << "    testq %rbx, %rbx\n";
    text << "    je .Lvr_done\n";
    text << "    movq 16(%rbx), %rax\n";
    text << "    cmpq %r12, %rax\n";
    text << "    jge .Lvr_done\n";
    text << "    testq %rax, %rax\n";
    text << "    jne .Lvr_have\n";
    text << "    movq $4, %rax\n";
    text << ".Lvr_have:\n";
    text << "    cmpq %r12, %rax\n";
    text << "    jge .Lvr_loop_done\n";
    text << "    shlq $1, %rax\n";
    text << "    jmp .Lvr_have\n";
    text << ".Lvr_loop_done:\n";
    text << "    movq %rax, %r13\n";
    text << "    movq 0(%rbx), %rdi\n";
    text << "    movq %r13, %rsi\n";
    text << "    imulq 24(%rbx), %rsi\n";
    text << "    call realloc@PLT\n";
    text << "    testq %rax, %rax\n";
    text << "    jne .Lvr_ok\n";
    text << "    call abort@PLT\n";
    text << ".Lvr_ok:\n";
    text << "    movq %rax, 0(%rbx)\n";
    text << "    movq %r13, 16(%rbx)\n";
    text << ".Lvr_done:\n";
    text << "    addq $8, %rsp\n";
    text << "    popq %r13\n";
    text << "    popq %r12\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";

    // vec_push(v, const void* val)
    text << "    .p2align 4\n";
    text << ".Lrime_vec_push:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    pushq %r12\n";
    text << "    pushq %r13\n";
    text << "    subq $8, %rsp\n";
    text << "    movq %rdi, %rbx\n";
    text << "    movq %rsi, %r12\n";
    text << "    testq %rbx, %rbx\n";
    text << "    je .Lvp_done\n";
    text << "    movq 8(%rbx), %rsi\n";
    text << "    incq %rsi\n";
    text << "    movq %rbx, %rdi\n";
    text << "    call .Lrime_vec_reserve\n";
    text << "    movq 8(%rbx), %rax\n";
    text << "    imulq 24(%rbx), %rax\n";
    text << "    addq 0(%rbx), %rax\n";
    text << "    movq %rax, %rdi\n";
    text << "    movq %r12, %rsi\n";
    text << "    movq 24(%rbx), %rdx\n";
    text << "    call memcpy@PLT\n";
    text << "    incq 8(%rbx)\n";
    text << ".Lvp_done:\n";
    text << "    addq $8, %rsp\n";
    text << "    popq %r13\n";
    text << "    popq %r12\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";

    text << "    .p2align 4\n";
    text << ".Lrime_vec_len:\n";
    text << "    testq %rdi, %rdi\n";
    text << "    je .Lvl_zero\n";
    text << "    movq 8(%rdi), %rax\n";
    text << "    ret\n";
    text << ".Lvl_zero:\n";
    text << "    xorl %eax, %eax\n";
    text << "    ret\n";

    text << "    .p2align 4\n";
    text << ".Lrime_vec_capacity:\n";
    text << "    testq %rdi, %rdi\n";
    text << "    je .Lvc_zero\n";
    text << "    movq 16(%rdi), %rax\n";
    text << "    ret\n";
    text << ".Lvc_zero:\n";
    text << "    xorl %eax, %eax\n";
    text << "    ret\n";

    text << "    .p2align 4\n";
    text << ".Lrime_vec_is_empty:\n";
    text << "    testq %rdi, %rdi\n";
    text << "    je .Lve_true\n";
    text << "    cmpq $0, 8(%rdi)\n";
    text << "    sete %al\n";
    text << "    movzbl %al, %eax\n";
    text << "    ret\n";
    text << ".Lve_true:\n";
    text << "    movl $1, %eax\n";
    text << "    ret\n";

    text << "    .p2align 4\n";
    text << ".Lrime_vec_clear:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    pushq %r12\n";
    text << "    pushq %r13\n";
    text << "    subq $8, %rsp\n";
    text << "    movq %rdi, %rbx\n";
    text << "    testq %rbx, %rbx\n";
    text << "    je .Lvcl_done\n";
    text << "    movq 32(%rbx), %r12\n";
    text << "    testq %r12, %r12\n";
    text << "    je .Lvcl_zero\n";
    text << "    xorl %r13d, %r13d\n";
    text << ".Lvcl_loop:\n";
    text << "    cmpq 8(%rbx), %r13\n";
    text << "    jge .Lvcl_zero\n";
    text << "    movq %r13, %rdi\n";
    text << "    imulq 24(%rbx), %rdi\n";
    text << "    addq 0(%rbx), %rdi\n";
    text << "    call *%r12\n";
    text << "    incq %r13\n";
    text << "    jmp .Lvcl_loop\n";
    text << ".Lvcl_zero:\n";
    text << "    movq $0, 8(%rbx)\n";
    text << ".Lvcl_done:\n";
    text << "    addq $8, %rsp\n";
    text << "    popq %r13\n";
    text << "    popq %r12\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";

    text << "    .p2align 4\n";
    text << ".Lrime_vec_free:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    pushq %r12\n";
    text << "    testq %rdi, %rdi\n";
    text << "    je .Lvf_done\n";
    text << "    movq %rdi, %rbx\n";
    text << "    movq %rbx, %rdi\n";
    text << "    call .Lrime_vec_clear\n";
    text << "    movq 0(%rbx), %rdi\n";
    text << "    call free@PLT\n";
    text << "    movq %rbx, %rdi\n";
    text << "    call free@PLT\n";
    text << ".Lvf_done:\n";
    text << "    popq %r12\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";

    // slice_new(data, len, elem_size) -> slice*  {data, len, elem_size}
    text << "    .p2align 4\n";
    text << ".Lrime_slice_new:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    pushq %r12\n";
    text << "    pushq %r13\n";
    text << "    subq $8, %rsp\n";
    text << "    movq %rdi, %rbx\n";
    text << "    movq %rsi, %r12\n";
    text << "    movq %rdx, %r13\n";
    text << "    testq %r13, %r13\n";
    text << "    jne .Lsn_es_ok\n";
    text << "    movq $1, %r13\n";
    text << ".Lsn_es_ok:\n";
    text << "    movl $24, %edi\n";
    text << "    call malloc@PLT\n";
    text << "    testq %rax, %rax\n";
    text << "    jne .Lsn_ok\n";
    text << "    call abort@PLT\n";
    text << ".Lsn_ok:\n";
    text << "    movq %rbx, 0(%rax)\n";
    text << "    movq %r12, 8(%rax)\n";
    text << "    movq %r13, 16(%rax)\n";
    text << "    addq $8, %rsp\n";
    text << "    popq %r13\n";
    text << "    popq %r12\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";

    // slice_from_vec(v*) -> slice*
    text << "    .p2align 4\n";
    text << ".Lrime_slice_from_vec:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    testq %rdi, %rdi\n";
    text << "    jne .Lsfv_have\n";
    text << "    xorl %edi, %edi\n";
    text << "    xorl %esi, %esi\n";
    text << "    movl $1, %edx\n";
    text << "    call .Lrime_slice_new\n";
    text << "    popq %rbp\n";
    text << "    ret\n";
    text << ".Lsfv_have:\n";
    text << "    movq 0(%rdi), %rax\n";
    text << "    movq 8(%rdi), %rsi\n";
    text << "    movq 24(%rdi), %rdx\n";
    text << "    movq %rax, %rdi\n";
    text << "    call .Lrime_slice_new\n";
    text << "    popq %rbp\n";
    text << "    ret\n";

    // slice_sub(v*, start, end) -> slice*
    text << "    .p2align 4\n";
    text << ".Lrime_slice_sub:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    pushq %r12\n";
    text << "    pushq %r13\n";
    text << "    subq $8, %rsp\n";
    text << "    movq %rdi, %rbx\n";
    text << "    movq %rsi, %r12\n";
    text << "    movq %rdx, %r13\n";
    text << "    testq %rbx, %rbx\n";
    text << "    jne .Lssub_have\n";
    text << "    xorl %edi, %edi\n";
    text << "    xorl %esi, %esi\n";
    text << "    movl $1, %edx\n";
    text << "    call .Lrime_slice_new\n";
    text << "    jmp .Lssub_done\n";
    text << ".Lssub_have:\n";
    text << "    testq %r12, %r12\n";
    text << "    jns .Lssub_start_ok\n";
    text << "    xorq %r12, %r12\n";
    text << ".Lssub_start_ok:\n";
    text << "    cmpq 8(%rbx), %r13\n";
    text << "    jle .Lssub_end_ok\n";
    text << "    movq 8(%rbx), %r13\n";
    text << ".Lssub_end_ok:\n";
    text << "    cmpq %r13, %r12\n";
    text << "    jle .Lssub_order_ok\n";
    text << "    movq %r13, %r12\n";
    text << ".Lssub_order_ok:\n";
    text << "    movq %r12, %rax\n";
    text << "    imulq 24(%rbx), %rax\n";
    text << "    addq 0(%rbx), %rax\n";
    text << "    movq %rax, %rdi\n";
    text << "    movq %r13, %rsi\n";
    text << "    subq %r12, %rsi\n";
    text << "    movq 24(%rbx), %rdx\n";
    text << "    call .Lrime_slice_new\n";
    text << ".Lssub_done:\n";
    text << "    addq $8, %rsp\n";
    text << "    popq %r13\n";
    text << "    popq %r12\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";

    text << "    .p2align 4\n";
    text << ".Lrime_slice_len:\n";
    text << "    testq %rdi, %rdi\n";
    text << "    je .Lslen_zero\n";
    text << "    movq 8(%rdi), %rax\n";
    text << "    ret\n";
    text << ".Lslen_zero:\n";
    text << "    xorl %eax, %eax\n";
    text << "    ret\n";

    text << "    .p2align 4\n";
    text << ".Lrime_slice_is_empty:\n";
    text << "    testq %rdi, %rdi\n";
    text << "    je .Lsie_true\n";
    text << "    cmpq $0, 8(%rdi)\n";
    text << "    je .Lsie_true\n";
    text << "    xorl %eax, %eax\n";
    text << "    ret\n";
    text << ".Lsie_true:\n";
    text << "    movl $1, %eax\n";
    text << "    ret\n";

    // slice_get(s*, i, out*) -> bool
    text << "    .p2align 4\n";
    text << ".Lrime_slice_get:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    testq %rdi, %rdi\n";
    text << "    je .Lsg_false\n";
    text << "    testq %rsi, %rsi\n";
    text << "    js .Lsg_false\n";
    text << "    cmpq 8(%rdi), %rsi\n";
    text << "    jge .Lsg_false\n";
    text << "    testq %rdx, %rdx\n";
    text << "    je .Lsg_true\n";
    text << "    movq 16(%rdi), %r9\n";
    text << "    movq %rsi, %rax\n";
    text << "    imulq %r9, %rax\n";
    text << "    addq 0(%rdi), %rax\n";
    text << "    movq %rdx, %rdi\n";
    text << "    movq %rax, %rsi\n";
    text << "    movq %r9, %rdx\n";
    text << "    call memcpy@PLT\n";
    text << ".Lsg_true:\n";
    text << "    movl $1, %eax\n";
    text << "    popq %rbp\n";
    text << "    ret\n";
    text << ".Lsg_false:\n";
    text << "    xorl %eax, %eax\n";
    text << "    popq %rbp\n";
    text << "    ret\n";

    text << "    .p2align 4\n";
    text << ".Lrime_slice_free:\n";
    text << "    jmp free@PLT\n";

    // --- map runtime ----------------------------------------------------
    // map layout: keys 0, vals 8, used 16, len 24, cap 32, key_size 40,
    // val_size 48, key_is_str 56 (64 bytes total).
    // FNV-1a over the key bytes.
    text << "    .p2align 4\n";
    text << ".Lrime_map_hash_bytes:\n";
    text << "    movabsq $1469598103934665603, %rax\n";
    text << "    xorq %rcx, %rcx\n";
    text << ".Lmap_hb_loop:\n";
    text << "    cmpq %rsi, %rcx\n";
    text << "    jge .Lmap_hb_done\n";
    text << "    movzbl (%rdi,%rcx), %edx\n";
    text << "    xorq %rdx, %rax\n";
    text << "    movabsq $1099511628211, %rdx\n";
    text << "    imulq %rdx, %rax\n";
    text << "    incq %rcx\n";
    text << "    jmp .Lmap_hb_loop\n";
    text << ".Lmap_hb_done:\n";
    text << "    ret\n";

    // map_hash(m*, key*) -> uint64
    text << "    .p2align 4\n";
    text << ".Lrime_map_hash:\n";
    text << "    cmpq $0, 56(%rdi)\n";
    text << "    je .Lmap_h_bytes\n";
    text << "    movq 8(%rsi), %rdx\n";
    text << "    movq 0(%rsi), %rax\n";
    text << "    movq %rax, %rdi\n";
    text << "    movq %rdx, %rsi\n";
    text << "    jmp .Lrime_map_hash_bytes\n";
    text << ".Lmap_h_bytes:\n";
    text << "    movq 40(%rdi), %rsi\n";
    text << "    jmp .Lrime_map_hash_bytes\n";

    // map_key_eq(m*, a*, b*) -> bool
    text << "    .p2align 4\n";
    text << ".Lrime_map_key_eq:\n";
    text << "    cmpq $0, 56(%rdi)\n";
    text << "    je .Lmap_ke_raw\n";
    text << "    movq 8(%rsi), %rax\n";
    text << "    cmpq 8(%rdx), %rax\n";
    text << "    jne .Lmap_ke_false\n";
    text << "    testq %rax, %rax\n";
    text << "    je .Lmap_ke_true\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    movq 0(%rsi), %rdi\n";
    text << "    movq 0(%rdx), %rsi\n";
    text << "    movq %rax, %rdx\n";
    text << "    call memcmp@PLT\n";
    text << "    testl %eax, %eax\n";
    text << "    sete %al\n";
    text << "    movzbl %al, %eax\n";
    text << "    popq %rbp\n";
    text << "    ret\n";
    text << ".Lmap_ke_true:\n";
    text << "    movl $1, %eax\n";
    text << "    ret\n";
    text << ".Lmap_ke_false:\n";
    text << "    xorl %eax, %eax\n";
    text << "    ret\n";
    text << ".Lmap_ke_raw:\n";
    text << "    movq 40(%rdi), %rax\n";
    text << "    movq %rsi, %rdi\n";
    text << "    movq %rdx, %rsi\n";
    text << "    movq %rax, %rdx\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    call memcmp@PLT\n";
    text << "    testl %eax, %eax\n";
    text << "    sete %al\n";
    text << "    movzbl %al, %eax\n";
    text << "    popq %rbp\n";
    text << "    ret\n";

    // map_grow(m*, min_cap)
    text << "    .p2align 4\n";
    text << ".Lrime_map_grow:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    pushq %r12\n";
    text << "    pushq %r13\n";
    text << "    pushq %r14\n";
    text << "    pushq %r15\n";
    text << "    subq $24, %rsp\n";
    text << "    movq %rdi, %rbx\n";
    text << "    movq 32(%rbx), %r12\n";
    text << "    testq %r12, %r12\n";
    text << "    jne .Lmap_mg_have\n";
    text << "    movq $8, %r12\n";
    text << ".Lmap_mg_have:\n";
    text << "    cmpq %rsi, %r12\n";
    text << "    jge .Lmap_mg_cap_ok\n";
    text << "    shlq $1, %r12\n";
    text << "    jmp .Lmap_mg_have\n";
    text << ".Lmap_mg_cap_ok:\n";
    text << "    cmpq 32(%rbx), %r12\n";
    text << "    je .Lmap_mg_ret\n";
    text << "    movq %r12, %rdi\n";
    text << "    imulq 40(%rbx), %rdi\n";
    text << "    call malloc@PLT\n";
    text << "    movq %rax, %r13\n";
    text << "    movq %r12, %rdi\n";
    text << "    imulq 48(%rbx), %rdi\n";
    text << "    call malloc@PLT\n";
    text << "    movq %rax, %r14\n";
    text << "    movq %r12, %rdi\n";
    text << "    movq $1, %rsi\n";
    text << "    call calloc@PLT\n";
    text << "    movq %rax, %r15\n";
    text << "    testq %r13, %r13\n";
    text << "    je .Lmap_mg_abort\n";
    text << "    testq %r14, %r14\n";
    text << "    je .Lmap_mg_abort\n";
    text << "    testq %r15, %r15\n";
    text << "    je .Lmap_mg_abort\n";
    text << "    movq $0, 0(%rsp)\n";
    text << ".Lmap_mg_loop:\n";
    text << "    movq 0(%rsp), %rax\n";
    text << "    cmpq 32(%rbx), %rax\n";
    text << "    jge .Lmap_mg_loop_done\n";
    text << "    movq 16(%rbx), %rcx\n";
    text << "    cmpb $1, (%rcx,%rax)\n";
    text << "    jne .Lmap_mg_next\n";
    text << "    movq 0(%rbx), %rsi\n";
    text << "    imulq 40(%rbx), %rax\n";
    text << "    addq %rax, %rsi\n";
    text << "    movq %rbx, %rdi\n";
    text << "    call .Lrime_map_hash\n";
    text << "    movq %r12, %rcx\n";
    text << "    decq %rcx\n";
    text << "    andq %rax, %rcx\n";
    text << "    movq %rcx, %rax\n";
    text << ".Lmap_mg_probe:\n";
    text << "    cmpb $0, (%r15,%rax)\n";
    text << "    je .Lmap_mg_place\n";
    text << "    incq %rax\n";
    text << "    movq %r12, %rcx\n";
    text << "    decq %rcx\n";
    text << "    andq %rcx, %rax\n";
    text << "    jmp .Lmap_mg_probe\n";
    text << ".Lmap_mg_place:\n";
    text << "    movb $1, (%r15,%rax)\n";
    text << "    movq %rax, 8(%rsp)\n";
    text << "    movq %rax, %rdi\n";
    text << "    imulq 40(%rbx), %rdi\n";
    text << "    addq %r13, %rdi\n";
    text << "    movq 0(%rbx), %rsi\n";
    text << "    movq 0(%rsp), %rcx\n";
    text << "    imulq 40(%rbx), %rcx\n";
    text << "    addq %rcx, %rsi\n";
    text << "    movq 40(%rbx), %rdx\n";
    text << "    call memcpy@PLT\n";
    text << "    movq 8(%rsp), %rdi\n";
    text << "    imulq 48(%rbx), %rdi\n";
    text << "    addq %r14, %rdi\n";
    text << "    movq 8(%rbx), %rsi\n";
    text << "    movq 0(%rsp), %rcx\n";
    text << "    imulq 48(%rbx), %rcx\n";
    text << "    addq %rcx, %rsi\n";
    text << "    movq 48(%rbx), %rdx\n";
    text << "    call memcpy@PLT\n";
    text << ".Lmap_mg_next:\n";
    text << "    incq 0(%rsp)\n";
    text << "    jmp .Lmap_mg_loop\n";
    text << ".Lmap_mg_loop_done:\n";
    text << "    movq 0(%rbx), %rdi\n";
    text << "    call free@PLT\n";
    text << "    movq 8(%rbx), %rdi\n";
    text << "    call free@PLT\n";
    text << "    movq 16(%rbx), %rdi\n";
    text << "    call free@PLT\n";
    text << "    movq %r13, 0(%rbx)\n";
    text << "    movq %r14, 8(%rbx)\n";
    text << "    movq %r15, 16(%rbx)\n";
    text << "    movq %r12, 32(%rbx)\n";
    text << ".Lmap_mg_ret:\n";
    text << "    addq $24, %rsp\n";
    text << "    popq %r15\n";
    text << "    popq %r14\n";
    text << "    popq %r13\n";
    text << "    popq %r12\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";
    text << ".Lmap_mg_abort:\n";
    text << "    call abort@PLT\n";

    // map_new(key_size, val_size, key_is_str, cap, key_dtor, val_dtor) -> map*
    text << "    .p2align 4\n";
    text << ".Lrime_map_new:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    pushq %r12\n";
    text << "    pushq %r13\n";
    text << "    pushq %r14\n";
    text << "    pushq %r15\n";
    text << "    subq $24, %rsp\n";
    text << "    movq %rdi, %rbx\n";
    text << "    movq %rsi, %r12\n";
    text << "    movq %rdx, %r13\n";
    text << "    movq %rcx, %r14\n";
    text << "    movq %r8, 0(%rsp)\n";
    text << "    movq %r9, 8(%rsp)\n";
    text << "    movl $80, %edi\n";
    text << "    call malloc@PLT\n";
    text << "    testq %rax, %rax\n";
    text << "    jne .Lmap_mn_ok\n";
    text << "    call abort@PLT\n";
    text << ".Lmap_mn_ok:\n";
    text << "    movq %rax, %r15\n";
    text << "    testq %rbx, %rbx\n";
    text << "    jg .Lmap_mn_ks_ok\n";
    text << "    movq $1, %rbx\n";
    text << ".Lmap_mn_ks_ok:\n";
    text << "    testq %r12, %r12\n";
    text << "    jg .Lmap_mn_vs_ok\n";
    text << "    movq $1, %r12\n";
    text << ".Lmap_mn_vs_ok:\n";
    text << "    testq %r13, %r13\n";
    text << "    je .Lmap_mn_kis_ok\n";
    text << "    movq $1, %r13\n";
    text << ".Lmap_mn_kis_ok:\n";
    text << "    movq %rbx, 40(%r15)\n";
    text << "    movq %r12, 48(%r15)\n";
    text << "    movq %r13, 56(%r15)\n";
    text << "    movq 0(%rsp), %rax\n";
    text << "    movq %rax, 64(%r15)\n";
    text << "    movq 8(%rsp), %rax\n";
    text << "    movq %rax, 72(%r15)\n";
    text << "    movq $0, 24(%r15)\n";
    text << "    movq $0, 32(%r15)\n";
    text << "    movq $0, 0(%r15)\n";
    text << "    movq $0, 8(%r15)\n";
    text << "    movq $0, 16(%r15)\n";
    text << "    testq %r14, %r14\n";
    text << "    jg .Lmap_mn_cap_ok\n";
    text << "    movq $8, %r14\n";
    text << ".Lmap_mn_cap_ok:\n";
    text << "    movq %r15, %rdi\n";
    text << "    movq %r14, %rsi\n";
    text << "    call .Lrime_map_grow\n";
    text << "    movq %r15, %rax\n";
    text << "    addq $24, %rsp\n";
    text << "    popq %r15\n";
    text << "    popq %r14\n";
    text << "    popq %r13\n";
    text << "    popq %r12\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";

    // map_find(m*, key*, for_insert, insert_at*) -> int64 slot or -1
    text << "    .p2align 4\n";
    text << ".Lrime_map_find:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    pushq %r12\n";
    text << "    pushq %r13\n";
    text << "    pushq %r14\n";
    text << "    pushq %r15\n";
    text << "    subq $24, %rsp\n";
    text << "    movq %rdi, %rbx\n";
    text << "    movq %rsi, %r12\n";
    text << "    movq %rdx, %r13\n";
    text << "    movq %rcx, %r14\n";
    text << "    movq 32(%rbx), %rax\n";
    text << "    decq %rax\n";
    text << "    movq %rax, 8(%rsp)\n";
    text << "    movq %rbx, %rdi\n";
    text << "    movq %r12, %rsi\n";
    text << "    call .Lrime_map_hash\n";
    text << "    andq 8(%rsp), %rax\n";
    text << "    movq %rax, %r15\n";
    text << "    movq $-1, 0(%rsp)\n";
    text << ".Lmap_mf_loop:\n";
    text << "    movq 16(%rbx), %rax\n";
    text << "    movzbl (%rax,%r15), %eax\n";
    text << "    testl %eax, %eax\n";
    text << "    jne .Lmap_mf_not_empty\n";
    text << "    testq %r13, %r13\n";
    text << "    je .Lmap_mf_not_found\n";
    text << "    movq 0(%rsp), %rax\n";
    text << "    testq %rax, %rax\n";
    text << "    jns .Lmap_mf_use_tomb\n";
    text << "    movq %r15, %rax\n";
    text << ".Lmap_mf_use_tomb:\n";
    text << "    movq %rax, (%r14)\n";
    text << ".Lmap_mf_not_found:\n";
    text << "    movq $-1, %rax\n";
    text << "    jmp .Lmap_mf_ret\n";
    text << ".Lmap_mf_not_empty:\n";
    text << "    cmpl $2, %eax\n";
    text << "    jne .Lmap_mf_check_eq\n";
    text << "    cmpq $0, 0(%rsp)\n";
    text << "    jge .Lmap_mf_next\n";
    text << "    movq %r15, 0(%rsp)\n";
    text << "    jmp .Lmap_mf_next\n";
    text << ".Lmap_mf_check_eq:\n";
    text << "    movq %r15, %rsi\n";
    text << "    imulq 40(%rbx), %rsi\n";
    text << "    addq 0(%rbx), %rsi\n";
    text << "    movq %rbx, %rdi\n";
    text << "    movq %r12, %rdx\n";
    text << "    call .Lrime_map_key_eq\n";
    text << "    testl %eax, %eax\n";
    text << "    je .Lmap_mf_next\n";
    text << "    movq %r15, (%r14)\n";
    text << "    movq %r15, %rax\n";
    text << "    jmp .Lmap_mf_ret\n";
    text << ".Lmap_mf_next:\n";
    text << "    incq %r15\n";
    text << "    andq 8(%rsp), %r15\n";
    text << "    jmp .Lmap_mf_loop\n";
    text << ".Lmap_mf_ret:\n";
    text << "    addq $24, %rsp\n";
    text << "    popq %r15\n";
    text << "    popq %r14\n";
    text << "    popq %r13\n";
    text << "    popq %r12\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";

    // map_insert(m*, key*, val*) -> bool (true when a new key was added)
    text << "    .p2align 4\n";
    text << ".Lrime_map_insert:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    pushq %r12\n";
    text << "    pushq %r13\n";
    text << "    pushq %r14\n";
    text << "    pushq %r15\n";
    text << "    subq $24, %rsp\n";
    text << "    movq %rdi, %rbx\n";
    text << "    movq %rsi, %r12\n";
    text << "    movq %rdx, %r13\n";
    text << "    testq %rbx, %rbx\n";
    text << "    jne .Lmap_mi_nonnull\n";
    text << "    xorl %eax, %eax\n";
    text << "    jmp .Lmap_mi_ret\n";
    text << ".Lmap_mi_nonnull:\n";
    text << "    movq 24(%rbx), %rax\n";
    text << "    incq %rax\n";
    text << "    imulq $10, %rax, %rax\n";
    text << "    movq 32(%rbx), %rcx\n";
    text << "    imulq $7, %rcx, %rcx\n";
    text << "    cmpq %rcx, %rax\n";
    text << "    jl .Lmap_mi_cap_ok\n";
    text << "    movq %rbx, %rdi\n";
    text << "    movq 32(%rbx), %rsi\n";
    text << "    incq %rsi\n";
    text << "    call .Lrime_map_grow\n";
    text << ".Lmap_mi_cap_ok:\n";
    text << "    movq $0, 0(%rsp)\n";
    text << "    movq %rbx, %rdi\n";
    text << "    movq %r12, %rsi\n";
    text << "    movq $1, %rdx\n";
    text << "    leaq 0(%rsp), %rcx\n";
    text << "    call .Lrime_map_find\n";
    text << "    movq %rax, %r14\n";
    text << "    testq %r14, %r14\n";
    text << "    jge .Lmap_mi_existing\n";
    text << "    movq 0(%rsp), %rax\n";
    text << "    movq 16(%rbx), %rcx\n";
    text << "    movb $1, (%rcx,%rax)\n";
    text << "    movq %rax, %rdi\n";
    text << "    imulq 40(%rbx), %rdi\n";
    text << "    addq 0(%rbx), %rdi\n";
    text << "    movq %r12, %rsi\n";
    text << "    movq 40(%rbx), %rdx\n";
    text << "    call memcpy@PLT\n";
    text << "    incq 24(%rbx)\n";
    text << ".Lmap_mi_existing:\n";
    text << "    testq %r14, %r14\n";
    text << "    js .Lmap_mi_copy_val\n";
    text << "    movq 64(%rbx), %rax\n";
    text << "    testq %rax, %rax\n";
    text << "    je .Lmap_mi_drop_val\n";
    text << "    movq %r12, %rdi\n";
    text << "    call *%rax\n";
    text << ".Lmap_mi_drop_val:\n";
    text << "    movq 72(%rbx), %rax\n";
    text << "    testq %rax, %rax\n";
    text << "    je .Lmap_mi_copy_val\n";
    text << "    movq 0(%rsp), %rdi\n";
    text << "    imulq 48(%rbx), %rdi\n";
    text << "    addq 8(%rbx), %rdi\n";
    text << "    call *%rax\n";
    text << ".Lmap_mi_copy_val:\n";
    text << "    movq 0(%rsp), %rdi\n";
    text << "    imulq 48(%rbx), %rdi\n";
    text << "    addq 8(%rbx), %rdi\n";
    text << "    movq %r13, %rsi\n";
    text << "    movq 48(%rbx), %rdx\n";
    text << "    call memcpy@PLT\n";
    text << "    xorl %eax, %eax\n";
    text << "    testq %r14, %r14\n";
    text << "    setl %al\n";
    text << ".Lmap_mi_ret:\n";
    text << "    addq $24, %rsp\n";
    text << "    popq %r15\n";
    text << "    popq %r14\n";
    text << "    popq %r13\n";
    text << "    popq %r12\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";

    // map_get(m*, key*, out*) -> bool
    text << "    .p2align 4\n";
    text << ".Lrime_map_get:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    pushq %r12\n";
    text << "    pushq %r13\n";
    text << "    subq $24, %rsp\n";
    text << "    movq %rdi, %rbx\n";
    text << "    movq %rsi, %r12\n";
    text << "    movq %rdx, %r13\n";
    text << "    testq %rbx, %rbx\n";
    text << "    je .Lmap_mget_false\n";
    text << "    cmpq $0, 32(%rbx)\n";
    text << "    je .Lmap_mget_false\n";
    text << "    movq $0, 0(%rsp)\n";
    text << "    movq %rbx, %rdi\n";
    text << "    movq %r12, %rsi\n";
    text << "    xorl %edx, %edx\n";
    text << "    leaq 0(%rsp), %rcx\n";
    text << "    call .Lrime_map_find\n";
    text << "    testq %rax, %rax\n";
    text << "    js .Lmap_mget_false\n";
    text << "    testq %r13, %r13\n";
    text << "    je .Lmap_mget_true\n";
    text << "    movq %r13, %rdi\n";
    text << "    movq 0(%rsp), %rax\n";
    text << "    imulq 48(%rbx), %rax\n";
    text << "    addq 8(%rbx), %rax\n";
    text << "    movq %rax, %rsi\n";
    text << "    movq 48(%rbx), %rdx\n";
    text << "    call memcpy@PLT\n";
    text << ".Lmap_mget_true:\n";
    text << "    movl $1, %eax\n";
    text << "    jmp .Lmap_mget_ret\n";
    text << ".Lmap_mget_false:\n";
    text << "    xorl %eax, %eax\n";
    text << ".Lmap_mget_ret:\n";
    text << "    addq $24, %rsp\n";
    text << "    popq %r13\n";
    text << "    popq %r12\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";

    text << "    .p2align 4\n";
    text << ".Lrime_map_contains:\n";
    text << "    xorl %edx, %edx\n";
    text << "    jmp .Lrime_map_get\n";

    // map_remove(m*, key*) -> bool
    text << "    .p2align 4\n";
    text << ".Lrime_map_remove:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    pushq %r12\n";
    text << "    subq $16, %rsp\n";
    text << "    movq %rdi, %rbx\n";
    text << "    movq %rsi, %r12\n";
    text << "    testq %rbx, %rbx\n";
    text << "    je .Lmap_mrm_false\n";
    text << "    cmpq $0, 32(%rbx)\n";
    text << "    je .Lmap_mrm_false\n";
    text << "    movq $0, 0(%rsp)\n";
    text << "    movq %rbx, %rdi\n";
    text << "    movq %r12, %rsi\n";
    text << "    xorl %edx, %edx\n";
    text << "    leaq 0(%rsp), %rcx\n";
    text << "    call .Lrime_map_find\n";
    text << "    testq %rax, %rax\n";
    text << "    js .Lmap_mrm_false\n";
    text << "    movq 64(%rbx), %rax\n";
    text << "    testq %rax, %rax\n";
    text << "    je .Lmap_mrm_nokey\n";
    text << "    movq 0(%rsp), %rdi\n";
    text << "    imulq 40(%rbx), %rdi\n";
    text << "    addq 0(%rbx), %rdi\n";
    text << "    call *%rax\n";
    text << ".Lmap_mrm_nokey:\n";
    text << "    movq 72(%rbx), %rax\n";
    text << "    testq %rax, %rax\n";
    text << "    je .Lmap_mrm_noval\n";
    text << "    movq 0(%rsp), %rdi\n";
    text << "    imulq 48(%rbx), %rdi\n";
    text << "    addq 8(%rbx), %rdi\n";
    text << "    call *%rax\n";
    text << ".Lmap_mrm_noval:\n";
    text << "    movq 16(%rbx), %rcx\n";
    text << "    movq 0(%rsp), %rax\n";
    text << "    movb $2, (%rcx,%rax)\n";
    text << "    decq 24(%rbx)\n";
    text << "    movl $1, %eax\n";
    text << "    jmp .Lmap_mrm_ret\n";
    text << ".Lmap_mrm_false:\n";
    text << "    xorl %eax, %eax\n";
    text << ".Lmap_mrm_ret:\n";
    text << "    addq $16, %rsp\n";
    text << "    popq %r12\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";

    text << "    .p2align 4\n";
    text << ".Lrime_map_len:\n";
    text << "    testq %rdi, %rdi\n";
    text << "    je .Lmap_mlen_zero\n";
    text << "    movq 24(%rdi), %rax\n";
    text << "    ret\n";
    text << ".Lmap_mlen_zero:\n";
    text << "    xorl %eax, %eax\n";
    text << "    ret\n";

    text << "    .p2align 4\n";
    text << ".Lrime_map_is_empty:\n";
    text << "    testq %rdi, %rdi\n";
    text << "    je .Lmap_mie_true\n";
    text << "    cmpq $0, 24(%rdi)\n";
    text << "    je .Lmap_mie_true\n";
    text << "    xorl %eax, %eax\n";
    text << "    ret\n";
    text << ".Lmap_mie_true:\n";
    text << "    movl $1, %eax\n";
    text << "    ret\n";

    // map_clear(m*)
    text << "    .p2align 4\n";
    text << ".Lrime_map_clear:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    pushq %r12\n";
    text << "    pushq %r13\n";
    text << "    subq $8, %rsp\n";
    text << "    movq %rdi, %rbx\n";
    text << "    testq %rbx, %rbx\n";
    text << "    je .Lmap_mcl_done\n";
    text << "    xorl %r12d, %r12d\n";
    text << ".Lmap_mcl_loop:\n";
    text << "    cmpq 32(%rbx), %r12\n";
    text << "    jge .Lmap_mcl_len\n";
    text << "    movq 16(%rbx), %rax\n";
    text << "    testq %rax, %rax\n";
    text << "    je .Lmap_mcl_len\n";
    text << "    cmpb $1, (%rax,%r12)\n";
    text << "    jne .Lmap_mcl_next\n";
    text << "    movq 64(%rbx), %r13\n";
    text << "    testq %r13, %r13\n";
    text << "    je .Lmap_mcl_nokey\n";
    text << "    movq %r12, %rdi\n";
    text << "    imulq 40(%rbx), %rdi\n";
    text << "    addq 0(%rbx), %rdi\n";
    text << "    call *%r13\n";
    text << ".Lmap_mcl_nokey:\n";
    text << "    movq 72(%rbx), %r13\n";
    text << "    testq %r13, %r13\n";
    text << "    je .Lmap_mcl_next\n";
    text << "    movq %r12, %rdi\n";
    text << "    imulq 48(%rbx), %rdi\n";
    text << "    addq 8(%rbx), %rdi\n";
    text << "    call *%r13\n";
    text << ".Lmap_mcl_next:\n";
    text << "    incq %r12\n";
    text << "    jmp .Lmap_mcl_loop\n";
    text << ".Lmap_mcl_len:\n";
    text << "    movq 16(%rbx), %rdi\n";
    text << "    testq %rdi, %rdi\n";
    text << "    je .Lmap_mcl_zero\n";
    text << "    movq 32(%rbx), %rdx\n";
    text << "    xorl %esi, %esi\n";
    text << "    call memset@PLT\n";
    text << ".Lmap_mcl_zero:\n";
    text << "    movq $0, 24(%rbx)\n";
    text << ".Lmap_mcl_done:\n";
    text << "    addq $8, %rsp\n";
    text << "    popq %r13\n";
    text << "    popq %r12\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";

    // map_free(m*)
    text << "    .p2align 4\n";
    text << ".Lrime_map_free:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    subq $8, %rsp\n";
    text << "    movq %rdi, %rbx\n";
    text << "    testq %rbx, %rbx\n";
    text << "    je .Lmap_mfr_done\n";
    text << "    movq %rbx, %rdi\n";
    text << "    call .Lrime_map_clear\n";
    text << "    movq 0(%rbx), %rdi\n";
    text << "    call free@PLT\n";
    text << "    movq 8(%rbx), %rdi\n";
    text << "    call free@PLT\n";
    text << "    movq 16(%rbx), %rdi\n";
    text << "    call free@PLT\n";
    text << "    movq %rbx, %rdi\n";
    text << "    call free@PLT\n";
    text << ".Lmap_mfr_done:\n";
    text << "    addq $8, %rsp\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";

    // map_keys(m*) -> vec*
    text << "    .p2align 4\n";
    text << ".Lrime_map_keys:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    pushq %r12\n";
    text << "    subq $16, %rsp\n";
    text << "    movq %rdi, %rbx\n";
    text << "    movq $1, %rdi\n";
    text << "    xorl %esi, %esi\n";
    text << "    testq %rbx, %rbx\n";
    text << "    je .Lmap_mky_new\n";
    text << "    movq 40(%rbx), %rdi\n";
    text << "    movq 24(%rbx), %rsi\n";
    text << ".Lmap_mky_new:\n";
    text << "    xorl %edx, %edx\n";
    text << "    call .Lrime_vec_new\n";
    text << "    movq %rax, %r12\n";
    text << "    testq %rbx, %rbx\n";
    text << "    je .Lmap_mky_done\n";
    text << "    movq $0, 0(%rsp)\n";
    text << ".Lmap_mky_loop:\n";
    text << "    movq 0(%rsp), %rax\n";
    text << "    cmpq 32(%rbx), %rax\n";
    text << "    jge .Lmap_mky_done\n";
    text << "    movq 16(%rbx), %rcx\n";
    text << "    cmpb $1, (%rcx,%rax)\n";
    text << "    jne .Lmap_mky_next\n";
    text << "    movq %r12, %rdi\n";
    text << "    movq %rax, %rsi\n";
    text << "    imulq 40(%rbx), %rsi\n";
    text << "    addq 0(%rbx), %rsi\n";
    text << "    call .Lrime_vec_push\n";
    text << ".Lmap_mky_next:\n";
    text << "    incq 0(%rsp)\n";
    text << "    jmp .Lmap_mky_loop\n";
    text << ".Lmap_mky_done:\n";
    text << "    movq %r12, %rax\n";
    text << "    addq $16, %rsp\n";
    text << "    popq %r12\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";

    // vec_get(v, i, out) -> bool
    text << "    .p2align 4\n";
    text << ".Lrime_vec_get:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    pushq %r12\n";
    text << "    pushq %r13\n";
    text << "    subq $8, %rsp\n";
    text << "    movq %rdi, %rbx\n";
    text << "    movq %rsi, %r12\n";
    text << "    movq %rdx, %r13\n";
    text << "    testq %rbx, %rbx\n";
    text << "    je .Lvg_false\n";
    text << "    testq %r12, %r12\n";
    text << "    js .Lvg_false\n";
    text << "    cmpq 8(%rbx), %r12\n";
    text << "    jge .Lvg_false\n";
    text << "    testq %r13, %r13\n";
    text << "    je .Lvg_true\n";
    text << "    movq %r12, %rax\n";
    text << "    imulq 24(%rbx), %rax\n";
    text << "    addq 0(%rbx), %rax\n";
    text << "    movq %r13, %rdi\n";
    text << "    movq %rax, %rsi\n";
    text << "    movq 24(%rbx), %rdx\n";
    text << "    call memcpy@PLT\n";
    text << ".Lvg_true:\n";
    text << "    movl $1, %eax\n";
    text << "    jmp .Lvg_done\n";
    text << ".Lvg_false:\n";
    text << "    xorl %eax, %eax\n";
    text << ".Lvg_done:\n";
    text << "    addq $8, %rsp\n";
    text << "    popq %r13\n";
    text << "    popq %r12\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";

    // vec_pop(v, out) -> bool
    text << "    .p2align 4\n";
    text << ".Lrime_vec_pop:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    pushq %r12\n";
    text << "    pushq %r13\n";
    text << "    subq $8, %rsp\n";
    text << "    movq %rdi, %rbx\n";
    text << "    movq %rsi, %r12\n";
    text << "    testq %rbx, %rbx\n";
    text << "    je .Lvpp_false\n";
    text << "    movq 8(%rbx), %rax\n";
    text << "    testq %rax, %rax\n";
    text << "    je .Lvpp_false\n";
    text << "    decq %rax\n";
    text << "    movq %rax, 8(%rbx)\n";
    text << "    testq %r12, %r12\n";
    text << "    je .Lvpp_true\n";
    text << "    imulq 24(%rbx), %rax\n";
    text << "    addq 0(%rbx), %rax\n";
    text << "    movq %r12, %rdi\n";
    text << "    movq %rax, %rsi\n";
    text << "    movq 24(%rbx), %rdx\n";
    text << "    call memcpy@PLT\n";
    text << ".Lvpp_true:\n";
    text << "    movl $1, %eax\n";
    text << "    jmp .Lvpp_done\n";
    text << ".Lvpp_false:\n";
    text << "    xorl %eax, %eax\n";
    text << ".Lvpp_done:\n";
    text << "    addq $8, %rsp\n";
    text << "    popq %r13\n";
    text << "    popq %r12\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";

    // --- str / args / vec-index runtime helpers --------------------------
    // panic: index out of bounds (matches the C99 runtime message)
    text << "    .p2align 4\n";
    text << ".Lrime_panic_oob:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    if (target_os == NativeTargetOS::Windows) {
        text << "    call .Lrime_win_stderr\n";
        text << "    movq %rax, %rdi\n";
    } else {
        text << "    movq stderr@GOTPCREL(%rip), %rax\n";
        text << "    movq (%rax), %rdi\n";
    }
    text << "    leaq .Lrime_panic_oob_str(%rip), %rsi\n";
    text << "    xorl %eax, %eax\n";
    text << "    call fprintf@PLT\n";
    text << "    call abort@PLT\n";
    text << "    popq %rbp\n";
    text << "    ret\n";

    // args_index(args*, i) -> str (ptr %rax, len %rdx); aborts out of bounds
    text << "    .p2align 4\n";
    text << ".Lrime_args_index:\n";
    text << "    testq %rdi, %rdi\n";
    text << "    je .Lrime_panic_oob\n";
    text << "    testq %rsi, %rsi\n";
    text << "    js .Lrime_panic_oob\n";
    text << "    cmpq (%rdi), %rsi\n";
    text << "    jge .Lrime_panic_oob\n";
    text << "    movq 8(%rdi), %rcx\n";
    text << "    movq (%rcx,%rsi,8), %rax\n";
    text << "    movq %rax, %rcx\n";
    text << "    xorq %rdx, %rdx\n";
    text << ".Lrime_args_index_len:\n";
    text << "    cmpb $0, (%rcx,%rdx)\n";
    text << "    je .Lrime_args_index_done\n";
    text << "    incq %rdx\n";
    text << "    jmp .Lrime_args_index_len\n";
    text << ".Lrime_args_index_done:\n";
    text << "    ret\n";

    // str_cmp(rdi=aptr, rsi=alen, rdx=bptr, rcx=blen) -> rax -1/0/1
    text << "    .p2align 4\n";
    text << ".Lrime_str_cmp:\n";
    text << "    pushq %rbx\n";
    text << "    pushq %r12\n";
    text << "    subq $8, %rsp\n";
    text << "    movq %rsi, %rbx\n";
    text << "    movq %rcx, %r12\n";
    text << "    movq %rdx, %rsi\n";
    text << "    movq %rbx, %rdx\n";
    text << "    cmpq %r12, %rdx\n";
    text << "    jbe .Lrime_str_cmp_min_ok\n";
    text << "    movq %r12, %rdx\n";
    text << ".Lrime_str_cmp_min_ok:\n";
    text << "    testq %rdx, %rdx\n";
    text << "    je .Lrime_str_cmp_len\n";
    text << "    call memcmp@PLT\n";
    text << "    testl %eax, %eax\n";
    text << "    jne .Lrime_str_cmp_diff\n";
    text << ".Lrime_str_cmp_len:\n";
    text << "    cmpq %r12, %rbx\n";
    text << "    jb .Lrime_str_cmp_less\n";
    text << "    ja .Lrime_str_cmp_greater\n";
    text << "    xorl %eax, %eax\n";
    text << "    jmp .Lrime_str_cmp_done\n";
    text << ".Lrime_str_cmp_diff:\n";
    text << "    movslq %eax, %rax\n";
    text << "    jmp .Lrime_str_cmp_done\n";
    text << ".Lrime_str_cmp_less:\n";
    text << "    movq $-1, %rax\n";
    text << "    jmp .Lrime_str_cmp_done\n";
    text << ".Lrime_str_cmp_greater:\n";
    text << "    movq $1, %rax\n";
    text << ".Lrime_str_cmp_done:\n";
    text << "    addq $8, %rsp\n";
    text << "    popq %r12\n";
    text << "    popq %rbx\n";
    text << "    ret\n";

    // str_slice(ptr, len, start, end) -> str (ptr %rax, len %rdx)
    text << "    .p2align 4\n";
    text << ".Lrime_str_slice:\n";
    text << "    testq %rdx, %rdx\n";
    text << "    jns .Lnb_ss_start_ge\n";
    text << "    xorq %rdx, %rdx\n";
    text << ".Lnb_ss_start_ge:\n";
    text << "    cmpq %rsi, %rdx\n";
    text << "    jle .Lnb_ss_start_le\n";
    text << "    movq %rsi, %rdx\n";
    text << ".Lnb_ss_start_le:\n";
    text << "    testq %rcx, %rcx\n";
    text << "    jns .Lnb_ss_end_ge\n";
    text << "    xorq %rcx, %rcx\n";
    text << ".Lnb_ss_end_ge:\n";
    text << "    cmpq %rsi, %rcx\n";
    text << "    jle .Lnb_ss_end_le\n";
    text << "    movq %rsi, %rcx\n";
    text << ".Lnb_ss_end_le:\n";
    text << "    cmpq %rdx, %rcx\n";
    text << "    jge .Lnb_ss_ordered\n";
    text << "    movq %rdx, %rcx\n";
    text << ".Lnb_ss_ordered:\n";
    text << "    cmpq %rdx, %rcx\n";
    text << "    jle .Lnb_ss_empty\n";
    text << "    leaq (%rdi,%rdx), %rax\n";
    text << "    subq %rdx, %rcx\n";
    text << "    movq %rcx, %rdx\n";
    text << "    ret\n";
    text << ".Lnb_ss_empty:\n";
    text << "    movq %rdi, %rax\n";
    text << "    xorq %rdx, %rdx\n";
    text << "    ret\n";

    // str_find(ptr, len, nptr, nlen, out*) -> bool
    text << "    .p2align 4\n";
    text << ".Lrime_str_find:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    pushq %r12\n";
    text << "    pushq %r13\n";
    text << "    pushq %r14\n";
    text << "    pushq %r15\n";
    text << "    subq $8, %rsp\n";
    text << "    movq %rdi, %rbx\n";
    text << "    movq %rsi, %r12\n";
    text << "    movq %rdx, %r13\n";
    text << "    movq %rcx, %r14\n";
    text << "    movq %r8, %r15\n";
    text << "    testq %r14, %r14\n";
    text << "    jne .Lnb_sf_nonempty\n";
    text << "    movq $0, (%r15)\n";
    text << "    movl $1, %eax\n";
    text << "    jmp .Lnb_sf_done\n";
    text << ".Lnb_sf_nonempty:\n";
    text << "    cmpq %r12, %r14\n";
    text << "    jg .Lnb_sf_false\n";
    text << "    movq $0, (%rsp)\n";
    text << ".Lnb_sf_loop:\n";
    text << "    movq (%rsp), %rax\n";
    text << "    addq %r14, %rax\n";
    text << "    cmpq %r12, %rax\n";
    text << "    jg .Lnb_sf_false\n";
    text << "    movq %rbx, %rdi\n";
    text << "    addq (%rsp), %rdi\n";
    text << "    movq %r13, %rsi\n";
    text << "    movq %r14, %rdx\n";
    text << "    call memcmp@PLT\n";
    text << "    testl %eax, %eax\n";
    text << "    jne .Lnb_sf_next\n";
    text << "    movq (%rsp), %rax\n";
    text << "    movq %rax, (%r15)\n";
    text << "    movl $1, %eax\n";
    text << "    jmp .Lnb_sf_done\n";
    text << ".Lnb_sf_next:\n";
    text << "    incq (%rsp)\n";
    text << "    jmp .Lnb_sf_loop\n";
    text << ".Lnb_sf_false:\n";
    text << "    xorl %eax, %eax\n";
    text << ".Lnb_sf_done:\n";
    text << "    addq $8, %rsp\n";
    text << "    popq %r15\n";
    text << "    popq %r14\n";
    text << "    popq %r13\n";
    text << "    popq %r12\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";

    // str_rfind(ptr, len, nptr, nlen, out*) -> bool
    text << "    .p2align 4\n";
    text << ".Lrime_str_rfind:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    pushq %r12\n";
    text << "    pushq %r13\n";
    text << "    pushq %r14\n";
    text << "    pushq %r15\n";
    text << "    subq $8, %rsp\n";
    text << "    movq %rdi, %rbx\n";
    text << "    movq %rsi, %r12\n";
    text << "    movq %rdx, %r13\n";
    text << "    movq %rcx, %r14\n";
    text << "    movq %r8, %r15\n";
    text << "    testq %r14, %r14\n";
    text << "    jne .Lnb_srf_nonempty\n";
    text << "    movq $0, (%r15)\n";
    text << "    movl $1, %eax\n";
    text << "    jmp .Lnb_srf_done\n";
    text << ".Lnb_srf_nonempty:\n";
    text << "    cmpq %r12, %r14\n";
    text << "    jg .Lnb_srf_false\n";
    text << "    movq %r12, %rax\n";
    text << "    subq %r14, %rax\n";
    text << "    movq %rax, (%rsp)\n";
    text << ".Lnb_srf_loop:\n";
    text << "    movq (%rsp), %rax\n";
    text << "    testq %rax, %rax\n";
    text << "    js .Lnb_srf_false\n";
    text << "    movq %rbx, %rdi\n";
    text << "    addq %rax, %rdi\n";
    text << "    movq %r13, %rsi\n";
    text << "    movq %r14, %rdx\n";
    text << "    call memcmp@PLT\n";
    text << "    testl %eax, %eax\n";
    text << "    jne .Lnb_srf_next\n";
    text << "    movq (%rsp), %rax\n";
    text << "    movq %rax, (%r15)\n";
    text << "    movl $1, %eax\n";
    text << "    jmp .Lnb_srf_done\n";
    text << ".Lnb_srf_next:\n";
    text << "    decq (%rsp)\n";
    text << "    jmp .Lnb_srf_loop\n";
    text << ".Lnb_srf_false:\n";
    text << "    xorl %eax, %eax\n";
    text << ".Lnb_srf_done:\n";
    text << "    addq $8, %rsp\n";
    text << "    popq %r15\n";
    text << "    popq %r14\n";
    text << "    popq %r13\n";
    text << "    popq %r12\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";

    // str_contains(ptr, len, nptr, nlen) -> bool
    text << "    .p2align 4\n";
    text << ".Lrime_str_contains:\n";
    text << "    subq $8, %rsp\n";
    text << "    movq %rsp, %r8\n";
    text << "    call .Lrime_str_find\n";
    text << "    addq $8, %rsp\n";
    text << "    ret\n";

    // str_starts_with(ptr, len, pptr, plen) -> bool
    text << "    .p2align 4\n";
    text << ".Lrime_str_starts_with:\n";
    text << "    cmpq %rsi, %rcx\n";
    text << "    jg .Lnb_sws_false\n";
    text << "    testq %rcx, %rcx\n";
    text << "    je .Lnb_sws_true\n";
    text << "    subq $8, %rsp\n";
    text << "    movq %rdx, %rsi\n";
    text << "    movq %rcx, %rdx\n";
    text << "    call memcmp@PLT\n";
    text << "    addq $8, %rsp\n";
    text << "    testl %eax, %eax\n";
    text << "    sete %al\n";
    text << "    movzbl %al, %eax\n";
    text << "    ret\n";
    text << ".Lnb_sws_true:\n";
    text << "    movl $1, %eax\n";
    text << "    ret\n";
    text << ".Lnb_sws_false:\n";
    text << "    xorl %eax, %eax\n";
    text << "    ret\n";

    // str_ends_with(ptr, len, pptr, plen) -> bool
    text << "    .p2align 4\n";
    text << ".Lrime_str_ends_with:\n";
    text << "    cmpq %rsi, %rcx\n";
    text << "    jg .Lnb_sew_false\n";
    text << "    testq %rcx, %rcx\n";
    text << "    je .Lnb_sew_true\n";
    text << "    subq $8, %rsp\n";
    text << "    movq %rsi, %rax\n";
    text << "    subq %rcx, %rax\n";
    text << "    addq %rax, %rdi\n";
    text << "    movq %rdx, %rsi\n";
    text << "    movq %rcx, %rdx\n";
    text << "    call memcmp@PLT\n";
    text << "    addq $8, %rsp\n";
    text << "    testl %eax, %eax\n";
    text << "    sete %al\n";
    text << "    movzbl %al, %eax\n";
    text << "    ret\n";
    text << ".Lnb_sew_true:\n";
    text << "    movl $1, %eax\n";
    text << "    ret\n";
    text << ".Lnb_sew_false:\n";
    text << "    xorl %eax, %eax\n";
    text << "    ret\n";

    // str_trim(ptr, len) -> str (ptr %rax, len %rdx); trims ASCII whitespace
    text << "    .p2align 4\n";
    text << ".Lrime_str_trim:\n";
    text << "    xorq %rcx, %rcx\n";
    text << "    movq %rsi, %rdx\n";
    text << ".Lnb_tr_start:\n";
    text << "    cmpq %rdx, %rcx\n";
    text << "    jae .Lnb_tr_end\n";
    text << "    movzbl (%rdi,%rcx), %eax\n";
    text << "    cmpb $32, %al\n";
    text << "    je .Lnb_tr_start_adv\n";
    text << "    cmpb $9, %al\n";
    text << "    jl .Lnb_tr_end\n";
    text << "    cmpb $13, %al\n";
    text << "    jle .Lnb_tr_start_adv\n";
    text << "    jmp .Lnb_tr_end\n";
    text << ".Lnb_tr_start_adv:\n";
    text << "    incq %rcx\n";
    text << "    jmp .Lnb_tr_start\n";
    text << ".Lnb_tr_end:\n";
    text << "    cmpq %rcx, %rdx\n";
    text << "    jbe .Lnb_tr_done\n";
    text << "    movzbl -1(%rdi,%rdx), %eax\n";
    text << "    cmpb $32, %al\n";
    text << "    je .Lnb_tr_end_dec\n";
    text << "    cmpb $9, %al\n";
    text << "    jl .Lnb_tr_done\n";
    text << "    cmpb $13, %al\n";
    text << "    jle .Lnb_tr_end_dec\n";
    text << "    jmp .Lnb_tr_done\n";
    text << ".Lnb_tr_end_dec:\n";
    text << "    decq %rdx\n";
    text << "    jmp .Lnb_tr_end\n";
    text << ".Lnb_tr_done:\n";
    text << "    addq %rcx, %rdi\n";
    text << "    movq %rdi, %rax\n";
    text << "    subq %rcx, %rdx\n";
    text << "    ret\n";

    // str_parse_i64(ptr, len, out*) -> bool; strict i64 parse with optional sign
    text << "    .p2align 4\n";
    text << ".Lrime_str_parse_i64:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    pushq %r12\n";
    text << "    pushq %r13\n";
    text << "    pushq %r14\n";
    text << "    pushq %r15\n";
    text << "    subq $24, %rsp\n";
    text << "    movq %rdi, %rbx\n";
    text << "    movq %rsi, %r12\n";
    text << "    movq %rdx, 0(%rsp)\n";
    text << "    xorq %r13, %r13\n";
    text << "    movq $0, 8(%rsp)\n";
    text << "    testq %r12, %r12\n";
    text << "    je .Lnb_pi_fail\n";
    text << "    movzbl (%rbx), %eax\n";
    text << "    cmpb $43, %al\n";
    text << "    je .Lnb_pi_sign\n";
    text << "    cmpb $45, %al\n";
    text << "    jne .Lnb_pi_after_sign\n";
    text << "    movq $1, 8(%rsp)\n";
    text << ".Lnb_pi_sign:\n";
    text << "    incq %r13\n";
    text << ".Lnb_pi_after_sign:\n";
    text << "    cmpq %r12, %r13\n";
    text << "    jge .Lnb_pi_fail\n";
    text << "    movabsq $9223372036854775807, %r15\n";
    text << "    cmpq $0, 8(%rsp)\n";
    text << "    je .Lnb_pi_limit\n";
    text << "    incq %r15\n";
    text << ".Lnb_pi_limit:\n";
    text << "    xorq %r14, %r14\n";
    text << ".Lnb_pi_loop:\n";
    text << "    cmpq %r12, %r13\n";
    text << "    jge .Lnb_pi_done\n";
    text << "    movzbl (%rbx,%r13), %eax\n";
    text << "    cmpb $48, %al\n";
    text << "    jb .Lnb_pi_fail\n";
    text << "    cmpb $57, %al\n";
    text << "    ja .Lnb_pi_fail\n";
    text << "    subq $48, %rax\n";
    text << "    movq %rax, %r8\n";
    text << "    movq %r15, %rax\n";
    text << "    subq %r8, %rax\n";
    text << "    xorq %rdx, %rdx\n";
    text << "    movq $10, %rcx\n";
    text << "    divq %rcx\n";
    text << "    cmpq %rax, %r14\n";
    text << "    ja .Lnb_pi_fail\n";
    text << "    imulq $10, %r14, %r14\n";
    text << "    addq %r8, %r14\n";
    text << "    incq %r13\n";
    text << "    jmp .Lnb_pi_loop\n";
    text << ".Lnb_pi_done:\n";
    text << "    movq %r14, %rax\n";
    text << "    cmpq $0, 8(%rsp)\n";
    text << "    je .Lnb_pi_store\n";
    text << "    negq %rax\n";
    text << ".Lnb_pi_store:\n";
    text << "    movq 0(%rsp), %rcx\n";
    text << "    movq %rax, (%rcx)\n";
    text << "    movl $1, %eax\n";
    text << "    jmp .Lnb_pi_ret\n";
    text << ".Lnb_pi_fail:\n";
    text << "    xorl %eax, %eax\n";
    text << ".Lnb_pi_ret:\n";
    text << "    addq $24, %rsp\n";
    text << "    popq %r15\n";
    text << "    popq %r14\n";
    text << "    popq %r13\n";
    text << "    popq %r12\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";

    // str_to_cstr(ptr, len) -> char* (malloc'd NUL-terminated copy)
    text << "    .p2align 4\n";
    text << ".Lrime_str_to_cstr:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    pushq %r12\n";
    text << "    pushq %r13\n";
    text << "    subq $8, %rsp\n";
    text << "    movq %rdi, %rbx\n";
    text << "    movq %rsi, %r12\n";
    text << "    leaq 1(%r12), %rdi\n";
    text << "    call malloc@PLT\n";
    text << "    testq %rax, %rax\n";
    text << "    jne .Lnb_tc_ok\n";
    text << "    call abort@PLT\n";
    text << ".Lnb_tc_ok:\n";
    text << "    movq %rax, %r13\n";
    text << "    testq %r12, %r12\n";
    text << "    jle .Lnb_tc_term\n";
    text << "    movq %r13, %rdi\n";
    text << "    movq %rbx, %rsi\n";
    text << "    movq %r12, %rdx\n";
    text << "    call memcpy@PLT\n";
    text << ".Lnb_tc_term:\n";
    text << "    movb $0, (%r13,%r12)\n";
    text << "    movq %r13, %rax\n";
    text << "    addq $8, %rsp\n";
    text << "    popq %r13\n";
    text << "    popq %r12\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";

    // cstr_to_str(char*) -> str (ptr %rax, len %rdx); NULL -> empty
    text << "    .p2align 4\n";
    text << ".Lrime_cstr_to_str:\n";
    text << "    testq %rdi, %rdi\n";
    text << "    jne .Lnb_cts_nonnull\n";
    text << "    leaq .Lrime_empty(%rip), %rax\n";
    text << "    xorq %rdx, %rdx\n";
    text << "    ret\n";
    text << ".Lnb_cts_nonnull:\n";
    text << "    movq %rdi, %rax\n";
    text << "    xorq %rdx, %rdx\n";
    text << ".Lnb_cts_loop:\n";
    text << "    cmpb $0, (%rax,%rdx)\n";
    text << "    je .Lnb_cts_done\n";
    text << "    incq %rdx\n";
    text << "    jmp .Lnb_cts_loop\n";
    text << ".Lnb_cts_done:\n";
    text << "    ret\n";

    // vec_index(vec*, i) -> pointer to element; aborts out of bounds
    text << "    .p2align 4\n";
    text << ".Lrime_vec_index:\n";
    text << "    testq %rdi, %rdi\n";
    text << "    je .Lrime_panic_oob\n";
    text << "    testq %rsi, %rsi\n";
    text << "    js .Lrime_panic_oob\n";
    text << "    cmpq 8(%rdi), %rsi\n";
    text << "    jge .Lrime_panic_oob\n";
    text << "    movq %rsi, %rax\n";
    text << "    imulq 24(%rdi), %rax\n";
    text << "    addq 0(%rdi), %rax\n";
    text << "    ret\n";

    // vec_set(vec*, i, value*) -> bool
    text << "    .p2align 4\n";
    text << ".Lrime_vec_set:\n";
    text << "    pushq %rbp\n";
    text << "    movq %rsp, %rbp\n";
    text << "    pushq %rbx\n";
    text << "    pushq %r12\n";
    text << "    pushq %r13\n";
    text << "    subq $8, %rsp\n";
    text << "    movq %rdi, %rbx\n";
    text << "    movq %rsi, %r12\n";
    text << "    movq %rdx, %r13\n";
    text << "    testq %rbx, %rbx\n";
    text << "    je .Lnb_vs_reject\n";
    text << "    testq %r12, %r12\n";
    text << "    js .Lnb_vs_reject\n";
    text << "    cmpq 8(%rbx), %r12\n";
    text << "    jge .Lnb_vs_reject\n";
    text << "    movq 32(%rbx), %rax\n";
    text << "    testq %rax, %rax\n";
    text << "    je .Lnb_vs_copy\n";
    text << "    movq %r12, %rdi\n";
    text << "    imulq 24(%rbx), %rdi\n";
    text << "    addq 0(%rbx), %rdi\n";
    text << "    call *%rax\n";
    text << ".Lnb_vs_copy:\n";
    text << "    movq %r12, %rax\n";
    text << "    imulq 24(%rbx), %rax\n";
    text << "    addq 0(%rbx), %rax\n";
    text << "    movq %rax, %rdi\n";
    text << "    movq %r13, %rsi\n";
    text << "    movq 24(%rbx), %rdx\n";
    text << "    call memcpy@PLT\n";
    text << "    movl $1, %eax\n";
    text << "    jmp .Lnb_vs_ret\n";
    text << ".Lnb_vs_reject:\n";
    text << "    testq %rbx, %rbx\n";
    text << "    je .Lnb_vs_false\n";
    text << "    movq 32(%rbx), %rax\n";
    text << "    testq %rax, %rax\n";
    text << "    je .Lnb_vs_false\n";
    text << "    movq %r13, %rdi\n";
    text << "    call *%rax\n";
    text << ".Lnb_vs_false:\n";
    text << "    xorl %eax, %eax\n";
    text << ".Lnb_vs_ret:\n";
    text << "    addq $8, %rsp\n";
    text << "    popq %r13\n";
    text << "    popq %r12\n";
    text << "    popq %rbx\n";
    text << "    popq %rbp\n";
    text << "    ret\n";

    if (!elem_dtor_types.empty())
        emit_elem_dtor_thunks(text, mir, sem, elem_dtor_types, scheduler_mode);

    if (mir.uses_sockets) {
        // TCP stream/listener runtime.
        text << "    .p2align 4\n";
        text << ".Lrime_tcp_connect:\n";
        text << "    pushq %rbp\n";
        text << "    movq %rsp, %rbp\n";
        text << "    pushq %rbx\n";
        text << "    pushq %r12\n";
        text << "    pushq %r13\n";
        text << "    pushq %r14\n";
        text << "    pushq %r15\n";
        text << "    subq $88, %rsp\n";
        text << "    movq %rdi, %rbx\n";
        text << "    movq %rsi, %r12\n";
        text << "    movq %rdx, %r13\n";
        text << "    leaq 1(%r12), %rdi\n";
        text << "    call malloc@PLT\n";
        text << "    testq %rax, %rax\n";
        text << "    je .Lrime_tcp_connect_abort\n";
        text << "    movq %rax, %r14\n";
        text << "    testq %r12, %r12\n";
        text << "    je .Lrime_tcp_connect_nocopy\n";
        text << "    movq %r14, %rdi\n";
        text << "    movq %rbx, %rsi\n";
        text << "    movq %r12, %rdx\n";
        text << "    call memcpy@PLT\n";
        text << ".Lrime_tcp_connect_nocopy:\n";
        text << "    movb $0, (%r14,%r12)\n";
        text << "    movq %rsp, %rdi\n";
        text << "    xorl %esi, %esi\n";
        text << "    movl $48, %edx\n";
        text << "    call memset@PLT\n";
        text << "    movl $1, 8(%rsp)\n";
        text << "    leaq 48(%rsp), %rdi\n";
        text << "    movl $16, %esi\n";
        text << "    leaq .Lfmt_i64(%rip), %rdx\n";
        text << "    movq %r13, %rcx\n";
        text << "    xorl %eax, %eax\n";
        text << "    call snprintf@PLT\n";
        text << "    movq $0, 64(%rsp)\n";
        text << "    movq %r14, %rdi\n";
        text << "    leaq 48(%rsp), %rsi\n";
        text << "    movq %rsp, %rdx\n";
        text << "    leaq 64(%rsp), %rcx\n";
        text << "    call getaddrinfo@PLT\n";
        text << "    testl %eax, %eax\n";
        text << "    je .Lrime_tcp_connect_gai_ok\n";
        text << "    movq %r14, %rdi\n";
        text << "    call free@PLT\n";
        text << "    xorl %eax, %eax\n";
        text << "    jmp .Lrime_tcp_connect_ret\n";
        text << ".Lrime_tcp_connect_gai_ok:\n";
        text << "    movq %r14, %rdi\n";
        text << "    call free@PLT\n";
        text << "    movq $-1, %rax\n";
        text << "    movq %rax, 72(%rsp)\n";
        text << "    movq 64(%rsp), %r15\n";
        text << ".Lrime_tcp_connect_loop:\n";
        text << "    testq %r15, %r15\n";
        text << "    je .Lrime_tcp_connect_loop_done\n";
        text << "    movl 4(%r15), %edi\n";
        text << "    movl 8(%r15), %esi\n";
        text << "    movl 12(%r15), %edx\n";
        text << "    call socket@PLT\n";
        text << "    testl %eax, %eax\n";
        text << "    js .Lrime_tcp_connect_next\n";
        text << "    movslq %eax, %rax\n";
        text << "    movq %rax, 72(%rsp)\n";
        text << "    movl %eax, %edi\n";
        text << "    movq " << (target_os == NativeTargetOS::Linux ? 24 : 32) << "(%r15), %rsi\n";
        text << "    movl 16(%r15), %edx\n";
        text << "    call connect@PLT\n";
        text << "    testl %eax, %eax\n";
        text << "    je .Lrime_tcp_connect_loop_done\n";
        text << "    movq 72(%rsp), %rdi\n";
        text << "    call close@PLT\n";
        text << "    movq $-1, %rax\n";
        text << "    movq %rax, 72(%rsp)\n";
        text << ".Lrime_tcp_connect_next:\n";
        text << "    movq 40(%r15), %r15\n";
        text << "    jmp .Lrime_tcp_connect_loop\n";
        text << ".Lrime_tcp_connect_loop_done:\n";
        text << "    movq 64(%rsp), %rdi\n";
        text << "    call freeaddrinfo@PLT\n";
        text << "    movq 72(%rsp), %rax\n";
        text << "    testq %rax, %rax\n";
        text << "    js .Lrime_tcp_connect_fail\n";
        text << "    movl %eax, 72(%rsp)\n";
        text << "    movl $8, %edi\n";
        text << "    call malloc@PLT\n";
        text << "    testq %rax, %rax\n";
        text << "    je .Lrime_tcp_connect_malloc_fail\n";
        text << "    movl 72(%rsp), %ecx\n";
        text << "    movl %ecx, (%rax)\n";
        text << "    jmp .Lrime_tcp_connect_ret\n";
        text << ".Lrime_tcp_connect_malloc_fail:\n";
        text << "    movl 72(%rsp), %edi\n";
        text << "    call close@PLT\n";
        text << ".Lrime_tcp_connect_fail:\n";
        text << "    xorl %eax, %eax\n";
        text << ".Lrime_tcp_connect_ret:\n";
        text << "    addq $88, %rsp\n";
        text << "    popq %r15\n";
        text << "    popq %r14\n";
        text << "    popq %r13\n";
        text << "    popq %r12\n";
        text << "    popq %rbx\n";
        text << "    popq %rbp\n";
        text << "    ret\n";
        text << ".Lrime_tcp_connect_abort:\n";
        text << "    call abort@PLT\n";

        text << "    .p2align 4\n";
        text << ".Lrime_tcp_listen:\n";
        text << "    pushq %rbp\n";
        text << "    movq %rsp, %rbp\n";
        text << "    pushq %rbx\n";
        text << "    pushq %r12\n";
        text << "    pushq %r13\n";
        text << "    pushq %r14\n";
        text << "    pushq %r15\n";
        text << "    subq $88, %rsp\n";
        text << "    movq %rdi, %rbx\n";
        text << "    movq %rsi, %r12\n";
        text << "    movq %rdx, %r13\n";
        text << "    leaq 1(%r12), %rdi\n";
        text << "    call malloc@PLT\n";
        text << "    testq %rax, %rax\n";
        text << "    je .Lrime_tcp_listen_abort\n";
        text << "    movq %rax, %r14\n";
        text << "    testq %r12, %r12\n";
        text << "    je .Lrime_tcp_listen_nocopy\n";
        text << "    movq %r14, %rdi\n";
        text << "    movq %rbx, %rsi\n";
        text << "    movq %r12, %rdx\n";
        text << "    call memcpy@PLT\n";
        text << ".Lrime_tcp_listen_nocopy:\n";
        text << "    movb $0, (%r14,%r12)\n";
        text << "    movq %rsp, %rdi\n";
        text << "    xorl %esi, %esi\n";
        text << "    movl $48, %edx\n";
        text << "    call memset@PLT\n";
        text << "    movl $1, 8(%rsp)\n";
        text << "    movl $1, 0(%rsp)\n";
        text << "    leaq 48(%rsp), %rdi\n";
        text << "    movl $16, %esi\n";
        text << "    leaq .Lfmt_i64(%rip), %rdx\n";
        text << "    movq %r13, %rcx\n";
        text << "    xorl %eax, %eax\n";
        text << "    call snprintf@PLT\n";
        text << "    movq $0, 64(%rsp)\n";
        text << "    movq %r14, %rdi\n";
        text << "    leaq 48(%rsp), %rsi\n";
        text << "    movq %rsp, %rdx\n";
        text << "    leaq 64(%rsp), %rcx\n";
        text << "    call getaddrinfo@PLT\n";
        text << "    testl %eax, %eax\n";
        text << "    je .Lrime_tcp_listen_gai_ok\n";
        text << "    movq %r14, %rdi\n";
        text << "    call free@PLT\n";
        text << "    xorl %eax, %eax\n";
        text << "    jmp .Lrime_tcp_listen_ret\n";
        text << ".Lrime_tcp_listen_gai_ok:\n";
        text << "    movq %r14, %rdi\n";
        text << "    call free@PLT\n";
        text << "    movq $-1, %rax\n";
        text << "    movq %rax, 72(%rsp)\n";
        text << "    movq 64(%rsp), %r15\n";
        text << ".Lrime_tcp_listen_loop:\n";
        text << "    testq %r15, %r15\n";
        text << "    je .Lrime_tcp_listen_loop_done\n";
        text << "    movl 4(%r15), %edi\n";
        text << "    movl 8(%r15), %esi\n";
        text << "    movl 12(%r15), %edx\n";
        text << "    call socket@PLT\n";
        text << "    testl %eax, %eax\n";
        text << "    js .Lrime_tcp_listen_next\n";
        text << "    movslq %eax, %rax\n";
        text << "    movq %rax, 72(%rsp)\n";
        text << "    movl $1, 80(%rsp)\n";
        if (target_os != NativeTargetOS::Linux) {
            text << "    movl $0xffff, %esi\n";
            text << "    movl $4, %edx\n";
        } else {
            text << "    movl $1, %esi\n";
            text << "    movl $2, %edx\n";
        }
        text << "    leaq 80(%rsp), %rcx\n";
        text << "    movl $4, %r8d\n";
        text << "    call setsockopt@PLT\n";
        text << "    movl 72(%rsp), %edi\n";
        text << "    movq " << (target_os == NativeTargetOS::Linux ? 24 : 32) << "(%r15), %rsi\n";
        text << "    movl 16(%r15), %edx\n";
        text << "    call bind@PLT\n";
        text << "    testl %eax, %eax\n";
        text << "    jne .Lrime_tcp_listen_close\n";
        text << "    movl 72(%rsp), %edi\n";
        text << "    movl $16, %esi\n";
        text << "    call listen@PLT\n";
        text << "    testl %eax, %eax\n";
        text << "    je .Lrime_tcp_listen_loop_done\n";
        text << ".Lrime_tcp_listen_close:\n";
        text << "    movq 72(%rsp), %rdi\n";
        text << "    call close@PLT\n";
        text << "    movq $-1, %rax\n";
        text << "    movq %rax, 72(%rsp)\n";
        text << ".Lrime_tcp_listen_next:\n";
        text << "    movq 40(%r15), %r15\n";
        text << "    jmp .Lrime_tcp_listen_loop\n";
        text << ".Lrime_tcp_listen_loop_done:\n";
        text << "    movq 64(%rsp), %rdi\n";
        text << "    call freeaddrinfo@PLT\n";
        text << "    movq 72(%rsp), %rax\n";
        text << "    testq %rax, %rax\n";
        text << "    js .Lrime_tcp_listen_fail\n";
        text << "    movl %eax, 72(%rsp)\n";
        text << "    movl $8, %edi\n";
        text << "    call malloc@PLT\n";
        text << "    testq %rax, %rax\n";
        text << "    je .Lrime_tcp_listen_malloc_fail\n";
        text << "    movl 72(%rsp), %ecx\n";
        text << "    movl %ecx, (%rax)\n";
        text << "    jmp .Lrime_tcp_listen_ret\n";
        text << ".Lrime_tcp_listen_malloc_fail:\n";
        text << "    movl 72(%rsp), %edi\n";
        text << "    call close@PLT\n";
        text << ".Lrime_tcp_listen_fail:\n";
        text << "    xorl %eax, %eax\n";
        text << ".Lrime_tcp_listen_ret:\n";
        text << "    addq $88, %rsp\n";
        text << "    popq %r15\n";
        text << "    popq %r14\n";
        text << "    popq %r13\n";
        text << "    popq %r12\n";
        text << "    popq %rbx\n";
        text << "    popq %rbp\n";
        text << "    ret\n";
        text << ".Lrime_tcp_listen_abort:\n";
        text << "    call abort@PLT\n";

        // is_open(handle*) -> bool
        text << "    .p2align 4\n";
        text << ".Lrime_tcp_is_open:\n";
        text << ".Lrime_tcp_listener_is_open:\n";
        text << "    xorl %eax, %eax\n";
        text << "    testq %rdi, %rdi\n";
        text << "    je .Lrime_tcp_is_open_done\n";
        text << "    cmpl $0, (%rdi)\n";
        text << "    setge %al\n";
        text << ".Lrime_tcp_is_open_done:\n";
        text << "    ret\n";

        // tcp_send(stream*, data.ptr, data.len) -> i64
        text << "    .p2align 4\n";
        text << ".Lrime_tcp_send:\n";
        text << "    testq %rdi, %rdi\n";
        text << "    je .Lrime_tcp_send_err\n";
        text << "    cmpl $0, (%rdi)\n";
        text << "    jl .Lrime_tcp_send_err\n";
        text << "    pushq %rbp\n";
        text << "    movq %rsp, %rbp\n";
        text << "    pushq %rbx\n";
        text << "    pushq %r12\n";
        text << "    pushq %r13\n";
        text << "    pushq %r14\n";
        text << "    movq %rdi, %rbx\n";
        text << "    movq %rsi, %r12\n";
        text << "    movq %rdx, %r13\n";
        text << "    xorq %r14, %r14\n";
        text << ".Lrime_tcp_send_loop:\n";
        text << "    cmpq %r13, %r14\n";
        text << "    jge .Lrime_tcp_send_done\n";
        text << "    movl (%rbx), %edi\n";
        text << "    leaq (%r12,%r14), %rsi\n";
        text << "    movq %r13, %rdx\n";
        text << "    subq %r14, %rdx\n";
        text << "    movl $" << (target_os == NativeTargetOS::Linux ? 0x4000 : 0) << ", %ecx\n";
        text << "    call send@PLT\n";
        text << "    testq %rax, %rax\n";
        text << "    jle .Lrime_tcp_send_fail\n";
        text << "    addq %rax, %r14\n";
        text << "    jmp .Lrime_tcp_send_loop\n";
        text << ".Lrime_tcp_send_fail:\n";
        text << "    testq %r14, %r14\n";
        text << "    jle .Lrime_tcp_send_err_pop\n";
        text << "    movq %r14, %rax\n";
        text << "    jmp .Lrime_tcp_send_done\n";
        text << ".Lrime_tcp_send_err_pop:\n";
        text << "    movq $-1, %rax\n";
        text << ".Lrime_tcp_send_done:\n";
        text << "    popq %r14\n";
        text << "    popq %r13\n";
        text << "    popq %r12\n";
        text << "    popq %rbx\n";
        text << "    popq %rbp\n";
        text << "    ret\n";
        text << ".Lrime_tcp_send_err:\n";
        text << "    movq $-1, %rax\n";
        text << "    ret\n";

        // tcp_recv(stream*, max, out) -> bool
        text << "    .p2align 4\n";
        text << ".Lrime_tcp_recv:\n";
        text << "    testq %rdi, %rdi\n";
        text << "    je .Lrime_tcp_recv_false\n";
        text << "    cmpl $0, (%rdi)\n";
        text << "    jl .Lrime_tcp_recv_false\n";
        text << "    testq %rsi, %rsi\n";
        text << "    jle .Lrime_tcp_recv_false\n";
        text << "    pushq %rbp\n";
        text << "    movq %rsp, %rbp\n";
        text << "    pushq %rbx\n";
        text << "    pushq %r12\n";
        text << "    pushq %r13\n";
        text << "    pushq %r14\n";
        text << "    movq %rdi, %rbx\n";
        text << "    movq %rsi, %r12\n";
        text << "    movq %rdx, %r13\n";
        text << "    leaq 1(%r12), %rsi\n";
        text << "    movl $4, %edi\n";
        text << "    call rime_native_io_reserve@PLT\n";
        text << "    movq %rax, %r14\n";
        text << "    movl (%rbx), %edi\n";
        text << "    movq %r14, %rsi\n";
        text << "    movq %r12, %rdx\n";
        text << "    xorl %ecx, %ecx\n";
        text << "    call recv@PLT\n";
        text << "    testq %rax, %rax\n";
        text << "    jle .Lrime_tcp_recv_false_pop\n";
        text << "    movb $0, (%r14,%rax)\n";
        text << "    movq %r14, (%r13)\n";
        text << "    movq %rax, 8(%r13)\n";
        text << "    movl $1, %eax\n";
        text << "    jmp .Lrime_tcp_recv_ret\n";
        text << ".Lrime_tcp_recv_false_pop:\n";
        text << "    xorl %eax, %eax\n";
        text << ".Lrime_tcp_recv_ret:\n";
        text << "    popq %r14\n";
        text << "    popq %r13\n";
        text << "    popq %r12\n";
        text << "    popq %rbx\n";
        text << "    popq %rbp\n";
        text << "    ret\n";
        text << ".Lrime_tcp_recv_false:\n";
        text << "    xorl %eax, %eax\n";
        text << "    ret\n";

        // tcp_listener_port(listener*) -> i64
        text << "    .p2align 4\n";
        text << ".Lrime_tcp_listener_port:\n";
        text << "    testq %rdi, %rdi\n";
        text << "    je .Lrime_tcp_listener_port_err\n";
        text << "    cmpl $0, (%rdi)\n";
        text << "    jl .Lrime_tcp_listener_port_err\n";
        text << "    pushq %rbp\n";
        text << "    movq %rsp, %rbp\n";
        text << "    subq $32, %rsp\n";
        text << "    movl $16, 16(%rsp)\n";
        text << "    movl (%rdi), %edi\n";
        text << "    movq %rsp, %rsi\n";
        text << "    leaq 16(%rsp), %rdx\n";
        text << "    call getsockname@PLT\n";
        text << "    testl %eax, %eax\n";
        text << "    jne .Lrime_tcp_listener_port_err_pop\n";
        text << "    movzwl 2(%rsp), %eax\n";
        text << "    rolw $8, %ax\n";
        text << "    movzwl %ax, %eax\n";
        text << "    addq $32, %rsp\n";
        text << "    popq %rbp\n";
        text << "    ret\n";
        text << ".Lrime_tcp_listener_port_err_pop:\n";
        text << "    addq $32, %rsp\n";
        text << "    popq %rbp\n";
        text << ".Lrime_tcp_listener_port_err:\n";
        text << "    movq $-1, %rax\n";
        text << "    ret\n";

        // tcp_accept(listener*) -> stream*
        text << "    .p2align 4\n";
        text << ".Lrime_tcp_accept:\n";
        text << "    testq %rdi, %rdi\n";
        text << "    je .Lrime_tcp_accept_null\n";
        text << "    cmpl $0, (%rdi)\n";
        text << "    jl .Lrime_tcp_accept_null\n";
        text << "    pushq %rbp\n";
        text << "    movq %rsp, %rbp\n";
        text << "    pushq %rbx\n";
        text << "    pushq %r12\n";
        text << "    movl (%rdi), %edi\n";
        text << "    xorl %esi, %esi\n";
        text << "    xorl %edx, %edx\n";
        text << "    call accept@PLT\n";
        text << "    testl %eax, %eax\n";
        text << "    js .Lrime_tcp_accept_null_pop\n";
        text << "    movl %eax, %ebx\n";
        text << "    movl $8, %edi\n";
        text << "    call malloc@PLT\n";
        text << "    testq %rax, %rax\n";
        text << "    je .Lrime_tcp_accept_malloc_fail\n";
        text << "    movl %ebx, (%rax)\n";
        text << "    popq %r12\n";
        text << "    popq %rbx\n";
        text << "    popq %rbp\n";
        text << "    ret\n";
        text << ".Lrime_tcp_accept_malloc_fail:\n";
        text << "    movl %ebx, %edi\n";
        text << "    call close@PLT\n";
        text << ".Lrime_tcp_accept_null_pop:\n";
        text << "    xorl %eax, %eax\n";
        text << "    popq %r12\n";
        text << "    popq %rbx\n";
        text << "    popq %rbp\n";
        text << "    ret\n";
        text << ".Lrime_tcp_accept_null:\n";
        text << "    xorl %eax, %eax\n";
        text << "    ret\n";

        // close(handle*) for streams and listeners (same layout)
        text << "    .p2align 4\n";
        text << ".Lrime_tcp_close:\n";
        text << ".Lrime_tcp_listener_close:\n";
        text << "    testq %rdi, %rdi\n";
        text << "    je .Lrime_tcp_close_ret\n";
        text << "    cmpl $0, (%rdi)\n";
        text << "    jl .Lrime_tcp_close_ret\n";
        text << "    pushq %rbp\n";
        text << "    movq %rsp, %rbp\n";
        text << "    pushq %rbx\n";
        text << "    pushq %r12\n";
        text << "    movq %rdi, %rbx\n";
        text << "    movl (%rbx), %edi\n";
        text << "    call close@PLT\n";
        text << "    movl $-1, (%rbx)\n";
        text << "    popq %r12\n";
        text << "    popq %rbx\n";
        text << "    popq %rbp\n";
        text << ".Lrime_tcp_close_ret:\n";
        text << "    ret\n";

        // free(handle*) for streams and listeners (same layout)
        text << "    .p2align 4\n";
        text << ".Lrime_tcp_free:\n";
        text << ".Lrime_tcp_listener_free:\n";
        text << "    testq %rdi, %rdi\n";
        text << "    je .Lrime_tcp_free_ret\n";
        text << "    pushq %rbp\n";
        text << "    movq %rsp, %rbp\n";
        text << "    pushq %rbx\n";
        text << "    pushq %r12\n";
        text << "    movq %rdi, %rbx\n";
        text << "    cmpl $0, (%rbx)\n";
        text << "    jl .Lrime_tcp_free_skip_close\n";
        text << "    movl (%rbx), %edi\n";
        text << "    call close@PLT\n";
        text << ".Lrime_tcp_free_skip_close:\n";
        text << "    movq %rbx, %rdi\n";
        text << "    call free@PLT\n";
        text << "    popq %r12\n";
        text << "    popq %rbx\n";
        text << "    popq %rbp\n";
        text << ".Lrime_tcp_free_ret:\n";
        text << "    ret\n";

        // UDP bind(host, port) -> handle*
        text << "    .p2align 4\n";
        text << ".Lrime_udp_bind:\n";
        text << "    pushq %rbp\n";
        text << "    movq %rsp, %rbp\n";
        text << "    pushq %rbx\n";
        text << "    pushq %r12\n";
        text << "    pushq %r13\n";
        text << "    pushq %r14\n";
        text << "    pushq %r15\n";
        text << "    subq $88, %rsp\n";
        text << "    movq %rdi, %rbx\n";
        text << "    movq %rsi, %r12\n";
        text << "    movq %rdx, %r13\n";
        text << "    leaq 1(%r12), %rdi\n";
        text << "    call malloc@PLT\n";
        text << "    testq %rax, %rax\n";
        text << "    je .Lrime_udp_bind_abort\n";
        text << "    movq %rax, %r14\n";
        text << "    testq %r12, %r12\n";
        text << "    je .Lrime_udp_bind_nocopy\n";
        text << "    movq %r14, %rdi\n";
        text << "    movq %rbx, %rsi\n";
        text << "    movq %r12, %rdx\n";
        text << "    call memcpy@PLT\n";
        text << ".Lrime_udp_bind_nocopy:\n";
        text << "    movb $0, (%r14,%r12)\n";
        text << "    movq %rsp, %rdi\n";
        text << "    xorl %esi, %esi\n";
        text << "    movl $48, %edx\n";
        text << "    call memset@PLT\n";
        text << "    movl $2, 8(%rsp)\n";
        text << "    movl $1, 0(%rsp)\n";
        text << "    leaq 48(%rsp), %rdi\n";
        text << "    movl $16, %esi\n";
        text << "    leaq .Lfmt_i64(%rip), %rdx\n";
        text << "    movq %r13, %rcx\n";
        text << "    xorl %eax, %eax\n";
        text << "    call snprintf@PLT\n";
        text << "    movq $0, 64(%rsp)\n";
        text << "    movq %r14, %rdi\n";
        text << "    leaq 48(%rsp), %rsi\n";
        text << "    movq %rsp, %rdx\n";
        text << "    leaq 64(%rsp), %rcx\n";
        text << "    call getaddrinfo@PLT\n";
        text << "    testl %eax, %eax\n";
        text << "    je .Lrime_udp_bind_gai_ok\n";
        text << "    movq %r14, %rdi\n";
        text << "    call free@PLT\n";
        text << "    xorl %eax, %eax\n";
        text << "    jmp .Lrime_udp_bind_ret\n";
        text << ".Lrime_udp_bind_gai_ok:\n";
        text << "    movq %r14, %rdi\n";
        text << "    call free@PLT\n";
        text << "    movq $-1, %rax\n";
        text << "    movq %rax, 72(%rsp)\n";
        text << "    movq 64(%rsp), %r15\n";
        text << ".Lrime_udp_bind_loop:\n";
        text << "    testq %r15, %r15\n";
        text << "    je .Lrime_udp_bind_loop_done\n";
        text << "    movl 4(%r15), %edi\n";
        text << "    movl 8(%r15), %esi\n";
        text << "    movl 12(%r15), %edx\n";
        text << "    call socket@PLT\n";
        text << "    testl %eax, %eax\n";
        text << "    js .Lrime_udp_bind_next\n";
        text << "    movslq %eax, %rax\n";
        text << "    movq %rax, 72(%rsp)\n";
        text << "    movl 72(%rsp), %edi\n";
        text << "    movq " << (target_os == NativeTargetOS::Linux ? 24 : 32) << "(%r15), %rsi\n";
        text << "    movl 16(%r15), %edx\n";
        text << "    call bind@PLT\n";
        text << "    testl %eax, %eax\n";
        text << "    je .Lrime_udp_bind_loop_done\n";
        text << "    movq 72(%rsp), %rdi\n";
        text << "    call close@PLT\n";
        text << "    movq $-1, %rax\n";
        text << "    movq %rax, 72(%rsp)\n";
        text << ".Lrime_udp_bind_next:\n";
        text << "    movq 40(%r15), %r15\n";
        text << "    jmp .Lrime_udp_bind_loop\n";
        text << ".Lrime_udp_bind_loop_done:\n";
        text << "    movq 64(%rsp), %rdi\n";
        text << "    call freeaddrinfo@PLT\n";
        text << "    movq 72(%rsp), %rax\n";
        text << "    testq %rax, %rax\n";
        text << "    js .Lrime_udp_bind_fail\n";
        text << "    movl %eax, 72(%rsp)\n";
        text << "    movl $8, %edi\n";
        text << "    call malloc@PLT\n";
        text << "    testq %rax, %rax\n";
        text << "    je .Lrime_udp_bind_malloc_fail\n";
        text << "    movl 72(%rsp), %ecx\n";
        text << "    movl %ecx, (%rax)\n";
        text << "    jmp .Lrime_udp_bind_ret\n";
        text << ".Lrime_udp_bind_malloc_fail:\n";
        text << "    movl 72(%rsp), %edi\n";
        text << "    call close@PLT\n";
        text << ".Lrime_udp_bind_fail:\n";
        text << "    xorl %eax, %eax\n";
        text << ".Lrime_udp_bind_ret:\n";
        text << "    addq $88, %rsp\n";
        text << "    popq %r15\n";
        text << "    popq %r14\n";
        text << "    popq %r13\n";
        text << "    popq %r12\n";
        text << "    popq %rbx\n";
        text << "    popq %rbp\n";
        text << "    ret\n";
        text << ".Lrime_udp_bind_abort:\n";
        text << "    call abort@PLT\n";

        // UDP connect(host, port) -> handle*
        text << "    .p2align 4\n";
        text << ".Lrime_udp_connect:\n";
        text << "    pushq %rbp\n";
        text << "    movq %rsp, %rbp\n";
        text << "    pushq %rbx\n";
        text << "    pushq %r12\n";
        text << "    pushq %r13\n";
        text << "    pushq %r14\n";
        text << "    pushq %r15\n";
        text << "    subq $88, %rsp\n";
        text << "    movq %rdi, %rbx\n";
        text << "    movq %rsi, %r12\n";
        text << "    movq %rdx, %r13\n";
        text << "    leaq 1(%r12), %rdi\n";
        text << "    call malloc@PLT\n";
        text << "    testq %rax, %rax\n";
        text << "    je .Lrime_udp_connect_abort\n";
        text << "    movq %rax, %r14\n";
        text << "    testq %r12, %r12\n";
        text << "    je .Lrime_udp_connect_nocopy\n";
        text << "    movq %r14, %rdi\n";
        text << "    movq %rbx, %rsi\n";
        text << "    movq %r12, %rdx\n";
        text << "    call memcpy@PLT\n";
        text << ".Lrime_udp_connect_nocopy:\n";
        text << "    movb $0, (%r14,%r12)\n";
        text << "    movq %rsp, %rdi\n";
        text << "    xorl %esi, %esi\n";
        text << "    movl $48, %edx\n";
        text << "    call memset@PLT\n";
        text << "    movl $2, 8(%rsp)\n";
        text << "    leaq 48(%rsp), %rdi\n";
        text << "    movl $16, %esi\n";
        text << "    leaq .Lfmt_i64(%rip), %rdx\n";
        text << "    movq %r13, %rcx\n";
        text << "    xorl %eax, %eax\n";
        text << "    call snprintf@PLT\n";
        text << "    movq $0, 64(%rsp)\n";
        text << "    movq %r14, %rdi\n";
        text << "    leaq 48(%rsp), %rsi\n";
        text << "    movq %rsp, %rdx\n";
        text << "    leaq 64(%rsp), %rcx\n";
        text << "    call getaddrinfo@PLT\n";
        text << "    testl %eax, %eax\n";
        text << "    je .Lrime_udp_connect_gai_ok\n";
        text << "    movq %r14, %rdi\n";
        text << "    call free@PLT\n";
        text << "    xorl %eax, %eax\n";
        text << "    jmp .Lrime_udp_connect_ret\n";
        text << ".Lrime_udp_connect_gai_ok:\n";
        text << "    movq %r14, %rdi\n";
        text << "    call free@PLT\n";
        text << "    movq $-1, %rax\n";
        text << "    movq %rax, 72(%rsp)\n";
        text << "    movq 64(%rsp), %r15\n";
        text << ".Lrime_udp_connect_loop:\n";
        text << "    testq %r15, %r15\n";
        text << "    je .Lrime_udp_connect_loop_done\n";
        text << "    movl 4(%r15), %edi\n";
        text << "    movl 8(%r15), %esi\n";
        text << "    movl 12(%r15), %edx\n";
        text << "    call socket@PLT\n";
        text << "    testl %eax, %eax\n";
        text << "    js .Lrime_udp_connect_next\n";
        text << "    movslq %eax, %rax\n";
        text << "    movq %rax, 72(%rsp)\n";
        text << "    movl %eax, %edi\n";
        text << "    movq " << (target_os == NativeTargetOS::Linux ? 24 : 32) << "(%r15), %rsi\n";
        text << "    movl 16(%r15), %edx\n";
        text << "    call connect@PLT\n";
        text << "    testl %eax, %eax\n";
        text << "    je .Lrime_udp_connect_loop_done\n";
        text << "    movq 72(%rsp), %rdi\n";
        text << "    call close@PLT\n";
        text << "    movq $-1, %rax\n";
        text << "    movq %rax, 72(%rsp)\n";
        text << ".Lrime_udp_connect_next:\n";
        text << "    movq 40(%r15), %r15\n";
        text << "    jmp .Lrime_udp_connect_loop\n";
        text << ".Lrime_udp_connect_loop_done:\n";
        text << "    movq 64(%rsp), %rdi\n";
        text << "    call freeaddrinfo@PLT\n";
        text << "    movq 72(%rsp), %rax\n";
        text << "    testq %rax, %rax\n";
        text << "    js .Lrime_udp_connect_fail\n";
        text << "    movl %eax, 72(%rsp)\n";
        text << "    movl $8, %edi\n";
        text << "    call malloc@PLT\n";
        text << "    testq %rax, %rax\n";
        text << "    je .Lrime_udp_connect_malloc_fail\n";
        text << "    movl 72(%rsp), %ecx\n";
        text << "    movl %ecx, (%rax)\n";
        text << "    jmp .Lrime_udp_connect_ret\n";
        text << ".Lrime_udp_connect_malloc_fail:\n";
        text << "    movl 72(%rsp), %edi\n";
        text << "    call close@PLT\n";
        text << ".Lrime_udp_connect_fail:\n";
        text << "    xorl %eax, %eax\n";
        text << ".Lrime_udp_connect_ret:\n";
        text << "    addq $88, %rsp\n";
        text << "    popq %r15\n";
        text << "    popq %r14\n";
        text << "    popq %r13\n";
        text << "    popq %r12\n";
        text << "    popq %rbx\n";
        text << "    popq %rbp\n";
        text << "    ret\n";
        text << ".Lrime_udp_connect_abort:\n";
        text << "    call abort@PLT\n";

        // UDP is_open(handle*) -> bool
        text << "    .p2align 4\n";
        text << ".Lrime_udp_is_open:\n";
        text << "    xorl %eax, %eax\n";
        text << "    testq %rdi, %rdi\n";
        text << "    je .Lrime_udp_is_open_done\n";
        text << "    cmpl $0, (%rdi)\n";
        text << "    setge %al\n";
        text << ".Lrime_udp_is_open_done:\n";
        text << "    ret\n";

        // UDP port(handle*) -> i64
        text << "    .p2align 4\n";
        text << ".Lrime_udp_port:\n";
        text << "    testq %rdi, %rdi\n";
        text << "    je .Lrime_udp_port_err\n";
        text << "    cmpl $0, (%rdi)\n";
        text << "    jl .Lrime_udp_port_err\n";
        text << "    pushq %rbp\n";
        text << "    movq %rsp, %rbp\n";
        text << "    subq $32, %rsp\n";
        text << "    movl $16, 16(%rsp)\n";
        text << "    movl (%rdi), %edi\n";
        text << "    movq %rsp, %rsi\n";
        text << "    leaq 16(%rsp), %rdx\n";
        text << "    call getsockname@PLT\n";
        text << "    testl %eax, %eax\n";
        text << "    jne .Lrime_udp_port_err_pop\n";
        text << "    movzwl 2(%rsp), %eax\n";
        text << "    rolw $8, %ax\n";
        text << "    movzwl %ax, %eax\n";
        text << "    addq $32, %rsp\n";
        text << "    popq %rbp\n";
        text << "    ret\n";
        text << ".Lrime_udp_port_err_pop:\n";
        text << "    addq $32, %rsp\n";
        text << "    popq %rbp\n";
        text << ".Lrime_udp_port_err:\n";
        text << "    movq $-1, %rax\n";
        text << "    ret\n";

        // UDP send(handle*, data.ptr, data.len) -> i64 (one datagram)
        text << "    .p2align 4\n";
        text << ".Lrime_udp_send:\n";
        text << "    testq %rdi, %rdi\n";
        text << "    je .Lrime_udp_send_err\n";
        text << "    cmpl $0, (%rdi)\n";
        text << "    jl .Lrime_udp_send_err\n";
        text << "    pushq %rbp\n";
        text << "    movq %rsp, %rbp\n";
        text << "    movl (%rdi), %edi\n";
        text << "    xorl %ecx, %ecx\n";
        text << "    call send@PLT\n";
        text << "    popq %rbp\n";
        text << "    ret\n";
        text << ".Lrime_udp_send_err:\n";
        text << "    movq $-1, %rax\n";
        text << "    ret\n";

        // UDP send_to(handle*, host.ptr, host.len, port, data.ptr, data.len) -> i64
        text << "    .p2align 4\n";
        text << ".Lrime_udp_send_to:\n";
        text << "    testq %rdi, %rdi\n";
        text << "    je .Lrime_udp_send_to_err\n";
        text << "    cmpl $0, (%rdi)\n";
        text << "    jl .Lrime_udp_send_to_err\n";
        text << "    pushq %rbp\n";
        text << "    movq %rsp, %rbp\n";
        text << "    pushq %rbx\n";
        text << "    pushq %r12\n";
        text << "    pushq %r13\n";
        text << "    pushq %r14\n";
        text << "    pushq %r15\n";
        text << "    subq $104, %rsp\n";
        text << "    movq %rdi, %rbx\n";
        text << "    movq %rsi, %r12\n";
        text << "    movq %rdx, %r13\n";
        text << "    movq %rcx, %r14\n";
        text << "    movq %r8, %r15\n";
        text << "    movq %r9, 96(%rsp)\n";
        text << "    leaq 1(%r13), %rdi\n";
        text << "    call malloc@PLT\n";
        text << "    testq %rax, %rax\n";
        text << "    je .Lrime_udp_send_to_abort\n";
        text << "    movq %rax, 88(%rsp)\n";
        text << "    testq %r13, %r13\n";
        text << "    je .Lrime_udp_send_to_nocopy\n";
        text << "    movq %rax, %rdi\n";
        text << "    movq %r12, %rsi\n";
        text << "    movq %r13, %rdx\n";
        text << "    call memcpy@PLT\n";
        text << ".Lrime_udp_send_to_nocopy:\n";
        text << "    movq 88(%rsp), %rdi\n";
        text << "    movb $0, (%rdi,%r13)\n";
        text << "    movq %rsp, %rdi\n";
        text << "    xorl %esi, %esi\n";
        text << "    movl $48, %edx\n";
        text << "    call memset@PLT\n";
        text << "    movl $2, 8(%rsp)\n";
        text << "    leaq 48(%rsp), %rdi\n";
        text << "    movl $16, %esi\n";
        text << "    leaq .Lfmt_i64(%rip), %rdx\n";
        text << "    movq %r14, %rcx\n";
        text << "    xorl %eax, %eax\n";
        text << "    call snprintf@PLT\n";
        text << "    movq $0, 64(%rsp)\n";
        text << "    movq 88(%rsp), %rdi\n";
        text << "    leaq 48(%rsp), %rsi\n";
        text << "    movq %rsp, %rdx\n";
        text << "    leaq 64(%rsp), %rcx\n";
        text << "    call getaddrinfo@PLT\n";
        text << "    movl %eax, %r12d\n";
        text << "    movq 88(%rsp), %rdi\n";
        text << "    call free@PLT\n";
        text << "    testl %r12d, %r12d\n";
        text << "    je .Lrime_udp_send_to_gai_ok\n";
        text << "    movq $-1, %rax\n";
        text << "    jmp .Lrime_udp_send_to_ret\n";
        text << ".Lrime_udp_send_to_gai_ok:\n";
        text << "    movq $-1, %rax\n";
        text << "    movq %rax, 72(%rsp)\n";
        text << "    movq 64(%rsp), %r12\n";
        text << ".Lrime_udp_send_to_loop:\n";
        text << "    testq %r12, %r12\n";
        text << "    je .Lrime_udp_send_to_loop_done\n";
        text << "    movl (%rbx), %edi\n";
        text << "    movq %r15, %rsi\n";
        text << "    movq 96(%rsp), %rdx\n";
        text << "    xorl %ecx, %ecx\n";
        text << "    movq " << (target_os == NativeTargetOS::Linux ? 24 : 32) << "(%r12), %r8\n";
        text << "    movl 16(%r12), %r9d\n";
        text << "    call sendto@PLT\n";
        text << "    testq %rax, %rax\n";
        text << "    js .Lrime_udp_send_to_next\n";
        text << "    movq %rax, 72(%rsp)\n";
        text << "    jmp .Lrime_udp_send_to_loop_done\n";
        text << ".Lrime_udp_send_to_next:\n";
        text << "    movq 40(%r12), %r12\n";
        text << "    jmp .Lrime_udp_send_to_loop\n";
        text << ".Lrime_udp_send_to_loop_done:\n";
        text << "    movq 64(%rsp), %rdi\n";
        text << "    call freeaddrinfo@PLT\n";
        text << "    movq 72(%rsp), %rax\n";
        text << ".Lrime_udp_send_to_ret:\n";
        text << "    addq $104, %rsp\n";
        text << "    popq %r15\n";
        text << "    popq %r14\n";
        text << "    popq %r13\n";
        text << "    popq %r12\n";
        text << "    popq %rbx\n";
        text << "    popq %rbp\n";
        text << "    ret\n";
        text << ".Lrime_udp_send_to_err:\n";
        text << "    movq $-1, %rax\n";
        text << "    ret\n";
        text << ".Lrime_udp_send_to_abort:\n";
        text << "    call abort@PLT\n";

        // UDP recv(handle*, max, out) -> bool (empty datagram is valid)
        text << "    .p2align 4\n";
        text << ".Lrime_udp_recv:\n";
        text << "    testq %rdi, %rdi\n";
        text << "    je .Lrime_udp_recv_false\n";
        text << "    cmpl $0, (%rdi)\n";
        text << "    jl .Lrime_udp_recv_false\n";
        text << "    testq %rsi, %rsi\n";
        text << "    jle .Lrime_udp_recv_false\n";
        text << "    pushq %rbp\n";
        text << "    movq %rsp, %rbp\n";
        text << "    pushq %rbx\n";
        text << "    pushq %r12\n";
        text << "    pushq %r13\n";
        text << "    pushq %r14\n";
        text << "    movq %rdi, %rbx\n";
        text << "    movq %rsi, %r12\n";
        text << "    movq %rdx, %r13\n";
        text << "    leaq 1(%r12), %rsi\n";
        text << "    movl $5, %edi\n";
        text << "    call rime_native_io_reserve@PLT\n";
        text << "    movq %rax, %r14\n";
        text << "    movl (%rbx), %edi\n";
        text << "    movq %r14, %rsi\n";
        text << "    movq %r12, %rdx\n";
        text << "    xorl %ecx, %ecx\n";
        text << "    call recv@PLT\n";
        text << "    testq %rax, %rax\n";
        text << "    js .Lrime_udp_recv_false_pop\n";
        text << "    movb $0, (%r14,%rax)\n";
        text << "    movq %r14, (%r13)\n";
        text << "    movq %rax, 8(%r13)\n";
        text << "    movl $1, %eax\n";
        text << "    jmp .Lrime_udp_recv_ret\n";
        text << ".Lrime_udp_recv_false_pop:\n";
        text << "    xorl %eax, %eax\n";
        text << ".Lrime_udp_recv_ret:\n";
        text << "    popq %r14\n";
        text << "    popq %r13\n";
        text << "    popq %r12\n";
        text << "    popq %rbx\n";
        text << "    popq %rbp\n";
        text << "    ret\n";
        text << ".Lrime_udp_recv_false:\n";
        text << "    xorl %eax, %eax\n";
        text << "    ret\n";

        // UDP close/free handle*
        text << "    .p2align 4\n";
        text << ".Lrime_udp_close:\n";
        text << "    testq %rdi, %rdi\n";
        text << "    je .Lrime_udp_close_ret\n";
        text << "    cmpl $0, (%rdi)\n";
        text << "    jl .Lrime_udp_close_ret\n";
        text << "    pushq %rbp\n";
        text << "    movq %rsp, %rbp\n";
        text << "    pushq %rbx\n";
        text << "    pushq %r12\n";
        text << "    movq %rdi, %rbx\n";
        text << "    movl (%rbx), %edi\n";
        text << "    call close@PLT\n";
        text << "    movl $-1, (%rbx)\n";
        text << "    popq %r12\n";
        text << "    popq %rbx\n";
        text << "    popq %rbp\n";
        text << ".Lrime_udp_close_ret:\n";
        text << "    ret\n";
        text << "    .p2align 4\n";
        text << ".Lrime_udp_free:\n";
        text << "    testq %rdi, %rdi\n";
        text << "    je .Lrime_udp_free_ret\n";
        text << "    pushq %rbp\n";
        text << "    movq %rsp, %rbp\n";
        text << "    pushq %rbx\n";
        text << "    pushq %r12\n";
        text << "    movq %rdi, %rbx\n";
        text << "    cmpl $0, (%rbx)\n";
        text << "    jl .Lrime_udp_free_skip_close\n";
        text << "    movl (%rbx), %edi\n";
        text << "    call close@PLT\n";
        text << ".Lrime_udp_free_skip_close:\n";
        text << "    movq %rbx, %rdi\n";
        text << "    call free@PLT\n";
        text << "    popq %r12\n";
        text << "    popq %rbx\n";
        text << "    popq %rbp\n";
        text << ".Lrime_udp_free_ret:\n";
        text << "    ret\n";
    }

    if (mir.uses_tls) {
        // TLS runtime.
        text << "    .p2align 4\n";
        text << ".Lrime_tls_ctx:\n";
        text << "    movq .Lrime_tls_ctx_ptr(%rip), %rax\n";
        text << "    testq %rax, %rax\n";
        text << "    jne .Lrime_tls_ctx_ret\n";
        text << "    pushq %rbp\n";
        text << "    movq %rsp, %rbp\n";
        text << "    pushq %rbx\n";
        text << "    pushq %r12\n";
        text << "    xorl %edi, %edi\n";
        text << "    xorl %esi, %esi\n";
        text << "    call OPENSSL_init_ssl@PLT\n";
        text << "    movl $0x00200002, %edi\n";
        text << "    xorl %esi, %esi\n";
        text << "    call OPENSSL_init_ssl@PLT\n";
        text << "    movl $12, %edi\n";
        text << "    xorl %esi, %esi\n";
        text << "    call OPENSSL_init_crypto@PLT\n";
        text << "    call TLS_client_method@PLT\n";
        text << "    movq %rax, %rdi\n";
        text << "    call SSL_CTX_new@PLT\n";
        text << "    movq %rax, %rbx\n";
        text << "    testq %rbx, %rbx\n";
        text << "    je .Lrime_tls_ctx_store\n";
        text << "    movq %rbx, %rdi\n";
        text << "    call SSL_CTX_set_default_verify_paths@PLT\n";
        text << "    movq %rbx, %rdi\n";
        text << "    movl $1, %esi\n";
        text << "    xorl %edx, %edx\n";
        text << "    call SSL_CTX_set_verify@PLT\n";
        text << ".Lrime_tls_ctx_store:\n";
        text << "    movq %rbx, .Lrime_tls_ctx_ptr(%rip)\n";
        text << "    movq %rbx, %rax\n";
        text << "    popq %r12\n";
        text << "    popq %rbx\n";
        text << "    popq %rbp\n";
        text << ".Lrime_tls_ctx_ret:\n";
        text << "    ret\n";

        text << "    .p2align 4\n";
        text << ".Lrime_tls_connect:\n";
        text << "    pushq %rbp\n";
        text << "    movq %rsp, %rbp\n";
        text << "    pushq %rbx\n";
        text << "    pushq %r12\n";
        text << "    pushq %r13\n";
        text << "    pushq %r14\n";
        text << "    pushq %r15\n";
        text << "    subq $88, %rsp\n";
        text << "    movq %rdi, %rbx\n";
        text << "    movq %rsi, %r12\n";
        text << "    movq %rdx, %r13\n";
        text << "    movq %rcx, 80(%rsp)\n";
        text << "    leaq 1(%r12), %rdi\n";
        text << "    call malloc@PLT\n";
        text << "    testq %rax, %rax\n";
        text << "    je .Lrime_tls_connect_abort\n";
        text << "    movq %rax, %r14\n";
        text << "    testq %r12, %r12\n";
        text << "    je .Lrime_tls_connect_nocopy\n";
        text << "    movq %r14, %rdi\n";
        text << "    movq %rbx, %rsi\n";
        text << "    movq %r12, %rdx\n";
        text << "    call memcpy@PLT\n";
        text << ".Lrime_tls_connect_nocopy:\n";
        text << "    movb $0, (%r14,%r12)\n";
        text << "    movq %rsp, %rdi\n";
        text << "    xorl %esi, %esi\n";
        text << "    movl $48, %edx\n";
        text << "    call memset@PLT\n";
        text << "    movl $1, 8(%rsp)\n";
        text << "    leaq 48(%rsp), %rdi\n";
        text << "    movl $16, %esi\n";
        text << "    leaq .Lfmt_i64(%rip), %rdx\n";
        text << "    movq %r13, %rcx\n";
        text << "    xorl %eax, %eax\n";
        text << "    call snprintf@PLT\n";
        text << "    movq $0, 64(%rsp)\n";
        text << "    movq %r14, %rdi\n";
        text << "    leaq 48(%rsp), %rsi\n";
        text << "    movq %rsp, %rdx\n";
        text << "    leaq 64(%rsp), %rcx\n";
        text << "    call getaddrinfo@PLT\n";
        text << "    testl %eax, %eax\n";
        text << "    je .Lrime_tls_connect_gai_ok\n";
        text << "    movq %r14, %rdi\n";
        text << "    call free@PLT\n";
        text << "    xorl %eax, %eax\n";
        text << "    jmp .Lrime_tls_connect_ret\n";
        text << ".Lrime_tls_connect_gai_ok:\n";
        text << "    movq $-1, %rax\n";
        text << "    movq %rax, 72(%rsp)\n";
        text << "    movq 64(%rsp), %r15\n";
        text << ".Lrime_tls_connect_loop:\n";
        text << "    testq %r15, %r15\n";
        text << "    je .Lrime_tls_connect_loop_done\n";
        text << "    movl 4(%r15), %edi\n";
        text << "    movl 8(%r15), %esi\n";
        text << "    movl 12(%r15), %edx\n";
        text << "    call socket@PLT\n";
        text << "    testl %eax, %eax\n";
        text << "    js .Lrime_tls_connect_next\n";
        text << "    movslq %eax, %rax\n";
        text << "    movq %rax, 72(%rsp)\n";
        text << "    movl %eax, %edi\n";
        text << "    movq " << (target_os == NativeTargetOS::Linux ? 24 : 32) << "(%r15), %rsi\n";
        text << "    movl 16(%r15), %edx\n";
        text << "    call connect@PLT\n";
        text << "    testl %eax, %eax\n";
        text << "    je .Lrime_tls_connect_loop_done\n";
        text << "    movq 72(%rsp), %rdi\n";
        text << "    call close@PLT\n";
        text << "    movq $-1, %rax\n";
        text << "    movq %rax, 72(%rsp)\n";
        text << ".Lrime_tls_connect_next:\n";
        text << "    movq 40(%r15), %r15\n";
        text << "    jmp .Lrime_tls_connect_loop\n";
        text << ".Lrime_tls_connect_loop_done:\n";
        text << "    movq 64(%rsp), %rdi\n";
        text << "    call freeaddrinfo@PLT\n";
        text << "    movq 72(%rsp), %rax\n";
        text << "    testq %rax, %rax\n";
        text << "    js .Lrime_tls_connect_fail_h\n";
        text << "    call .Lrime_tls_ctx\n";
        text << "    movq %rax, %r12\n";
        text << "    testq %r12, %r12\n";
        text << "    je .Lrime_tls_connect_no_ssl\n";
        text << "    movq %r12, %rdi\n";
        text << "    call SSL_new@PLT\n";
        text << "    jmp .Lrime_tls_connect_have_ssl\n";
        text << ".Lrime_tls_connect_no_ssl:\n";
        text << "    xorl %eax, %eax\n";
        text << ".Lrime_tls_connect_have_ssl:\n";
        text << "    testq %rax, %rax\n";
        text << "    je .Lrime_tls_connect_fail_ssl\n";
        text << "    movq %rax, %r13\n";
        text << "    movq %r13, %rdi\n";
        text << "    movl 72(%rsp), %esi\n";
        text << "    call SSL_set_fd@PLT\n";
        text << "    cmpq $0, 80(%rsp)\n";
        text << "    jne .Lrime_tls_connect_insecure\n";
        text << "    movq %r13, %rdi\n";
        text << "    movl $55, %esi\n";
        text << "    xorl %edx, %edx\n";
        text << "    movq %r14, %rcx\n";
        text << "    call SSL_ctrl@PLT\n";
        text << "    movq %r13, %rdi\n";
        text << "    movq %r14, %rsi\n";
        text << "    call SSL_set1_host@PLT\n";
        text << "    jmp .Lrime_tls_connect_handshake\n";
        text << ".Lrime_tls_connect_insecure:\n";
        text << "    movq %r13, %rdi\n";
        text << "    xorl %esi, %esi\n";
        text << "    xorl %edx, %edx\n";
        text << "    call SSL_set_verify@PLT\n";
        text << ".Lrime_tls_connect_handshake:\n";
        text << "    movq %r13, %rdi\n";
        text << "    call SSL_connect@PLT\n";
        text << "    cmpl $1, %eax\n";
        text << "    jne .Lrime_tls_connect_handshake_fail\n";
        text << "    movq %r14, %rdi\n";
        text << "    call free@PLT\n";
        text << "    movl $16, %edi\n";
        text << "    call malloc@PLT\n";
        text << "    testq %rax, %rax\n";
        text << "    je .Lrime_tls_connect_malloc_fail\n";
        text << "    movq %r13, (%rax)\n";
        text << "    movl 72(%rsp), %ecx\n";
        text << "    movl %ecx, 8(%rax)\n";
        text << "    jmp .Lrime_tls_connect_ret\n";
        text << ".Lrime_tls_connect_malloc_fail:\n";
        text << "    movq %r13, %rdi\n";
        text << "    call SSL_free@PLT\n";
        text << "    movq 72(%rsp), %rdi\n";
        text << "    call close@PLT\n";
        text << "    xorl %eax, %eax\n";
        text << "    jmp .Lrime_tls_connect_ret\n";
        text << ".Lrime_tls_connect_handshake_fail:\n";
        text << "    movq %r13, %rdi\n";
        text << "    call SSL_free@PLT\n";
        text << "    movq 72(%rsp), %rdi\n";
        text << "    call close@PLT\n";
        text << ".Lrime_tls_connect_fail_h:\n";
        text << "    movq %r14, %rdi\n";
        text << "    call free@PLT\n";
        text << "    xorl %eax, %eax\n";
        text << "    jmp .Lrime_tls_connect_ret\n";
        text << ".Lrime_tls_connect_fail_ssl:\n";
        text << "    movq 72(%rsp), %rdi\n";
        text << "    call close@PLT\n";
        text << "    movq %r14, %rdi\n";
        text << "    call free@PLT\n";
        text << "    xorl %eax, %eax\n";
        text << ".Lrime_tls_connect_ret:\n";
        text << "    addq $88, %rsp\n";
        text << "    popq %r15\n";
        text << "    popq %r14\n";
        text << "    popq %r13\n";
        text << "    popq %r12\n";
        text << "    popq %rbx\n";
        text << "    popq %rbp\n";
        text << "    ret\n";
        text << ".Lrime_tls_connect_abort:\n";
        text << "    call abort@PLT\n";

        text << "    .p2align 4\n";
        text << ".Lrime_tls_is_open:\n";
        text << "    xorl %eax, %eax\n";
        text << "    testq %rdi, %rdi\n";
        text << "    je .Lrime_tls_is_open_done\n";
        text << "    cmpq $0, (%rdi)\n";
        text << "    setne %al\n";
        text << ".Lrime_tls_is_open_done:\n";
        text << "    ret\n";

        text << "    .p2align 4\n";
        text << ".Lrime_tls_send:\n";
        text << "    testq %rdi, %rdi\n";
        text << "    je .Lrime_tls_send_err\n";
        text << "    cmpq $0, (%rdi)\n";
        text << "    je .Lrime_tls_send_err\n";
        text << "    pushq %rbp\n";
        text << "    movq %rsp, %rbp\n";
        text << "    pushq %rbx\n";
        text << "    pushq %r12\n";
        text << "    pushq %r13\n";
        text << "    pushq %r14\n";
        text << "    movq %rdi, %rbx\n";
        text << "    movq %rsi, %r12\n";
        text << "    movq %rdx, %r13\n";
        text << "    xorq %r14, %r14\n";
        text << ".Lrime_tls_send_loop:\n";
        text << "    cmpq %r13, %r14\n";
        text << "    jge .Lrime_tls_send_done\n";
        text << "    movq (%rbx), %rdi\n";
        text << "    leaq (%r12,%r14), %rsi\n";
        text << "    movq %r13, %rdx\n";
        text << "    subq %r14, %rdx\n";
        text << "    call SSL_write@PLT\n";
        text << "    testl %eax, %eax\n";
        text << "    jle .Lrime_tls_send_fail\n";
        text << "    movslq %eax, %rax\n";
        text << "    addq %rax, %r14\n";
        text << "    jmp .Lrime_tls_send_loop\n";
        text << ".Lrime_tls_send_fail:\n";
        text << "    testq %r14, %r14\n";
        text << "    jle .Lrime_tls_send_err_pop\n";
        text << "    movq %r14, %rax\n";
        text << "    jmp .Lrime_tls_send_done\n";
        text << ".Lrime_tls_send_err_pop:\n";
        text << "    movq $-1, %rax\n";
        text << ".Lrime_tls_send_done:\n";
        text << "    popq %r14\n";
        text << "    popq %r13\n";
        text << "    popq %r12\n";
        text << "    popq %rbx\n";
        text << "    popq %rbp\n";
        text << "    ret\n";
        text << ".Lrime_tls_send_err:\n";
        text << "    movq $-1, %rax\n";
        text << "    ret\n";

        text << "    .p2align 4\n";
        text << ".Lrime_tls_recv:\n";
        text << "    testq %rdi, %rdi\n";
        text << "    je .Lrime_tls_recv_false\n";
        text << "    cmpq $0, (%rdi)\n";
        text << "    je .Lrime_tls_recv_false\n";
        text << "    testq %rsi, %rsi\n";
        text << "    jle .Lrime_tls_recv_false\n";
        text << "    pushq %rbp\n";
        text << "    movq %rsp, %rbp\n";
        text << "    pushq %rbx\n";
        text << "    pushq %r12\n";
        text << "    pushq %r13\n";
        text << "    pushq %r14\n";
        text << "    movq %rdi, %rbx\n";
        text << "    movq %rsi, %r12\n";
        text << "    movq %rdx, %r13\n";
        text << "    leaq 1(%r12), %rsi\n";
        text << "    movl $6, %edi\n";
        text << "    call rime_native_io_reserve@PLT\n";
        text << "    movq %rax, %r14\n";
        text << "    movq (%rbx), %rdi\n";
        text << "    movq %r14, %rsi\n";
        text << "    movq %r12, %rdx\n";
        text << "    call SSL_read@PLT\n";
        text << "    testl %eax, %eax\n";
        text << "    jle .Lrime_tls_recv_false_pop\n";
        text << "    movslq %eax, %rax\n";
        text << "    movb $0, (%r14,%rax)\n";
        text << "    movq %r14, (%r13)\n";
        text << "    movq %rax, 8(%r13)\n";
        text << "    movl $1, %eax\n";
        text << "    jmp .Lrime_tls_recv_ret\n";
        text << ".Lrime_tls_recv_false_pop:\n";
        text << "    xorl %eax, %eax\n";
        text << ".Lrime_tls_recv_ret:\n";
        text << "    popq %r14\n";
        text << "    popq %r13\n";
        text << "    popq %r12\n";
        text << "    popq %rbx\n";
        text << "    popq %rbp\n";
        text << "    ret\n";
        text << ".Lrime_tls_recv_false:\n";
        text << "    xorl %eax, %eax\n";
        text << "    ret\n";

        text << "    .p2align 4\n";
        text << ".Lrime_tls_close:\n";
        text << "    testq %rdi, %rdi\n";
        text << "    je .Lrime_tls_close_ret\n";
        text << "    pushq %rbp\n";
        text << "    movq %rsp, %rbp\n";
        text << "    pushq %rbx\n";
        text << "    pushq %r12\n";
        text << "    movq %rdi, %rbx\n";
        text << "    movq (%rbx), %rdi\n";
        text << "    testq %rdi, %rdi\n";
        text << "    je .Lrime_tls_close_fd\n";
        text << "    call SSL_shutdown@PLT\n";
        text << "    movq (%rbx), %rdi\n";
        text << "    call SSL_free@PLT\n";
        text << "    movq $0, (%rbx)\n";
        text << ".Lrime_tls_close_fd:\n";
        text << "    cmpl $0, 8(%rbx)\n";
        text << "    jl .Lrime_tls_close_pop\n";
        text << "    movl 8(%rbx), %edi\n";
        text << "    call close@PLT\n";
        text << "    movl $-1, 8(%rbx)\n";
        text << ".Lrime_tls_close_pop:\n";
        text << "    popq %r12\n";
        text << "    popq %rbx\n";
        text << "    popq %rbp\n";
        text << ".Lrime_tls_close_ret:\n";
        text << "    ret\n";

        text << "    .p2align 4\n";
        text << ".Lrime_tls_free:\n";
        text << "    testq %rdi, %rdi\n";
        text << "    je .Lrime_tls_free_ret\n";
        text << "    pushq %rbp\n";
        text << "    movq %rsp, %rbp\n";
        text << "    pushq %rbx\n";
        text << "    pushq %r12\n";
        text << "    movq %rdi, %rbx\n";
        text << "    movq (%rbx), %rdi\n";
        text << "    testq %rdi, %rdi\n";
        text << "    je .Lrime_tls_free_fd\n";
        text << "    call SSL_shutdown@PLT\n";
        text << "    movq (%rbx), %rdi\n";
        text << "    call SSL_free@PLT\n";
        text << ".Lrime_tls_free_fd:\n";
        text << "    cmpl $0, 8(%rbx)\n";
        text << "    jl .Lrime_tls_free_do\n";
        text << "    movl 8(%rbx), %edi\n";
        text << "    call close@PLT\n";
        text << ".Lrime_tls_free_do:\n";
        text << "    movq %rbx, %rdi\n";
        text << "    call free@PLT\n";
        text << "    popq %r12\n";
        text << "    popq %rbx\n";
        text << "    popq %rbp\n";
        text << ".Lrime_tls_free_ret:\n";
        text << "    ret\n";

        // TLS server listener: {SSL_CTX* ctx at 0, int fd at 8}.
        // listen(host ptr, host len, port, cert ptr, cert len, key ptr, key len)
        text << "    .p2align 4\n";
        text << ".Lrime_tls_listen:\n";
        text << "    pushq %rbp\n";
        text << "    movq %rsp, %rbp\n";
        text << "    pushq %rbx\n";
        text << "    pushq %r12\n";
        text << "    pushq %r13\n";
        text << "    pushq %r14\n";
        text << "    pushq %r15\n";
        text << "    subq $88, %rsp\n";
        text << "    movq %rdx, %r15\n";
        text << "    movq %rcx, %r14\n";
        text << "    movq %r9, 80(%rsp)\n";
        text << "    movq 16(%rbp), %rax\n";
        text << "    movq %rax, 72(%rsp)\n";
        text << "    movq %r8, %rbx\n";
        text << "    call .Lrime_str_to_cstr\n";
        text << "    movq %rax, %r12\n";
        text << "    movq %r14, %rdi\n";
        text << "    movq %rbx, %rsi\n";
        text << "    call .Lrime_str_to_cstr\n";
        text << "    movq %rax, %r13\n";
        text << "    movq 80(%rsp), %rdi\n";
        text << "    movq 72(%rsp), %rsi\n";
        text << "    call .Lrime_str_to_cstr\n";
        text << "    movq %rax, %r14\n";
        text << "    movq $-1, %rax\n";
        text << "    movq %rax, 72(%rsp)\n";
        text << "    call TLS_server_method@PLT\n";
        text << "    movq %rax, %rdi\n";
        text << "    call SSL_CTX_new@PLT\n";
        text << "    movq %rax, %rbx\n";
        text << "    testq %rbx, %rbx\n";
        text << "    je .Lrime_tls_listen_fail\n";
        text << "    movq %rbx, %rdi\n";
        text << "    movq %r13, %rsi\n";
        text << "    movl $1, %edx\n";
        text << "    call SSL_CTX_use_certificate_file@PLT\n";
        text << "    cmpl $1, %eax\n";
        text << "    jne .Lrime_tls_listen_fail\n";
        text << "    movq %rbx, %rdi\n";
        text << "    movq %r14, %rsi\n";
        text << "    movl $1, %edx\n";
        text << "    call SSL_CTX_use_PrivateKey_file@PLT\n";
        text << "    cmpl $1, %eax\n";
        text << "    jne .Lrime_tls_listen_fail\n";
        text << "    movq %rsp, %rdi\n";
        text << "    xorl %esi, %esi\n";
        text << "    movl $48, %edx\n";
        text << "    call memset@PLT\n";
        text << "    movl $1, 0(%rsp)\n";
        text << "    movl $1, 8(%rsp)\n";
        text << "    leaq 48(%rsp), %rdi\n";
        text << "    movl $16, %esi\n";
        text << "    leaq .Lfmt_i64(%rip), %rdx\n";
        text << "    movq %r15, %rcx\n";
        text << "    xorl %eax, %eax\n";
        text << "    call snprintf@PLT\n";
        text << "    movq $0, 64(%rsp)\n";
        text << "    movq %r12, %rdi\n";
        text << "    leaq 48(%rsp), %rsi\n";
        text << "    movq %rsp, %rdx\n";
        text << "    leaq 64(%rsp), %rcx\n";
        text << "    call getaddrinfo@PLT\n";
        text << "    testl %eax, %eax\n";
        text << "    jne .Lrime_tls_listen_fail\n";
        text << "    movq 64(%rsp), %r15\n";
        text << ".Lrime_tls_listen_loop:\n";
        text << "    testq %r15, %r15\n";
        text << "    je .Lrime_tls_listen_loop_done\n";
        text << "    movl 4(%r15), %edi\n";
        text << "    movl 8(%r15), %esi\n";
        text << "    movl 12(%r15), %edx\n";
        text << "    call socket@PLT\n";
        text << "    testl %eax, %eax\n";
        text << "    js .Lrime_tls_listen_next\n";
        text << "    movslq %eax, %rax\n";
        text << "    movq %rax, 72(%rsp)\n";
        text << "    movl $1, 80(%rsp)\n";
        if (target_os != NativeTargetOS::Linux) {
            text << "    movl $0xffff, %esi\n";
            text << "    movl $4, %edx\n";
        } else {
            text << "    movl $1, %esi\n";
            text << "    movl $2, %edx\n";
        }
        text << "    leaq 80(%rsp), %rcx\n";
        text << "    movl $4, %r8d\n";
        text << "    call setsockopt@PLT\n";
        text << "    movl 72(%rsp), %edi\n";
        text << "    movq " << (target_os == NativeTargetOS::Linux ? 24 : 32) << "(%r15), %rsi\n";
        text << "    movl 16(%r15), %edx\n";
        text << "    call bind@PLT\n";
        text << "    testl %eax, %eax\n";
        text << "    jne .Lrime_tls_listen_close\n";
        text << "    movl 72(%rsp), %edi\n";
        text << "    movl $16, %esi\n";
        text << "    call listen@PLT\n";
        text << "    testl %eax, %eax\n";
        text << "    je .Lrime_tls_listen_loop_done\n";
        text << ".Lrime_tls_listen_close:\n";
        text << "    movl 72(%rsp), %edi\n";
        text << "    call close@PLT\n";
        text << "    movq $-1, %rax\n";
        text << "    movq %rax, 72(%rsp)\n";
        text << ".Lrime_tls_listen_next:\n";
        text << "    movq 40(%r15), %r15\n";
        text << "    jmp .Lrime_tls_listen_loop\n";
        text << ".Lrime_tls_listen_loop_done:\n";
        text << "    movq 64(%rsp), %rdi\n";
        text << "    call freeaddrinfo@PLT\n";
        text << "    movq 72(%rsp), %rax\n";
        text << "    testq %rax, %rax\n";
        text << "    js .Lrime_tls_listen_fail\n";
        text << "    movl $16, %edi\n";
        text << "    call malloc@PLT\n";
        text << "    testq %rax, %rax\n";
        text << "    je .Lrime_tls_listen_malloc_fail\n";
        text << "    movq %rbx, 0(%rax)\n";
        text << "    movl 72(%rsp), %ecx\n";
        text << "    movl %ecx, 8(%rax)\n";
        text << "    movq %rax, %r15\n";
        text << "    movq %r12, %rdi\n";
        text << "    call free@PLT\n";
        text << "    movq %r13, %rdi\n";
        text << "    call free@PLT\n";
        text << "    movq %r14, %rdi\n";
        text << "    call free@PLT\n";
        text << "    movq %r15, %rax\n";
        text << "    jmp .Lrime_tls_listen_ret\n";
        text << ".Lrime_tls_listen_malloc_fail:\n";
        text << "    movl 72(%rsp), %edi\n";
        text << "    call close@PLT\n";
        text << "    movq $-1, %rax\n";
        text << "    movq %rax, 72(%rsp)\n";
        text << ".Lrime_tls_listen_fail:\n";
        text << "    movq 72(%rsp), %rax\n";
        text << "    testq %rax, %rax\n";
        text << "    js .Lrime_tls_listen_fail_ctx\n";
        text << "    movq %rax, %rdi\n";
        text << "    call close@PLT\n";
        text << ".Lrime_tls_listen_fail_ctx:\n";
        text << "    testq %rbx, %rbx\n";
        text << "    je .Lrime_tls_listen_fail_cstr\n";
        text << "    movq %rbx, %rdi\n";
        text << "    call SSL_CTX_free@PLT\n";
        text << ".Lrime_tls_listen_fail_cstr:\n";
        text << "    movq %r12, %rdi\n";
        text << "    call free@PLT\n";
        text << "    movq %r13, %rdi\n";
        text << "    call free@PLT\n";
        text << "    movq %r14, %rdi\n";
        text << "    call free@PLT\n";
        text << "    xorl %eax, %eax\n";
        text << ".Lrime_tls_listen_ret:\n";
        text << "    addq $88, %rsp\n";
        text << "    popq %r15\n";
        text << "    popq %r14\n";
        text << "    popq %r13\n";
        text << "    popq %r12\n";
        text << "    popq %rbx\n";
        text << "    popq %rbp\n";
        text << "    ret\n";

        text << "    .p2align 4\n";
        text << ".Lrime_tls_listener_is_open:\n";
        text << "    xorl %eax, %eax\n";
        text << "    testq %rdi, %rdi\n";
        text << "    je .Lrime_tls_listener_is_open_done\n";
        text << "    cmpq $0, (%rdi)\n";
        text << "    je .Lrime_tls_listener_is_open_done\n";
        text << "    cmpl $0, 8(%rdi)\n";
        text << "    jl .Lrime_tls_listener_is_open_done\n";
        text << "    movl $1, %eax\n";
        text << ".Lrime_tls_listener_is_open_done:\n";
        text << "    ret\n";

        text << "    .p2align 4\n";
        text << ".Lrime_tls_listener_port:\n";
        text << "    testq %rdi, %rdi\n";
        text << "    je .Lrime_tls_listener_port_err\n";
        text << "    cmpl $0, 8(%rdi)\n";
        text << "    jl .Lrime_tls_listener_port_err\n";
        text << "    pushq %rbp\n";
        text << "    movq %rsp, %rbp\n";
        text << "    subq $32, %rsp\n";
        text << "    movl $16, 16(%rsp)\n";
        text << "    movl 8(%rdi), %edi\n";
        text << "    movq %rsp, %rsi\n";
        text << "    leaq 16(%rsp), %rdx\n";
        text << "    call getsockname@PLT\n";
        text << "    testl %eax, %eax\n";
        text << "    jne .Lrime_tls_listener_port_err_pop\n";
        text << "    movzwl 2(%rsp), %eax\n";
        text << "    rolw $8, %ax\n";
        text << "    movzwl %ax, %eax\n";
        text << "    addq $32, %rsp\n";
        text << "    popq %rbp\n";
        text << "    ret\n";
        text << ".Lrime_tls_listener_port_err_pop:\n";
        text << "    addq $32, %rsp\n";
        text << "    popq %rbp\n";
        text << ".Lrime_tls_listener_port_err:\n";
        text << "    movq $-1, %rax\n";
        text << "    ret\n";

        text << "    .p2align 4\n";
        text << ".Lrime_tls_listener_accept:\n";
        text << "    testq %rdi, %rdi\n";
        text << "    je .Lrime_tls_listener_accept_null\n";
        text << "    cmpq $0, (%rdi)\n";
        text << "    je .Lrime_tls_listener_accept_null\n";
        text << "    cmpl $0, 8(%rdi)\n";
        text << "    jl .Lrime_tls_listener_accept_null\n";
        text << "    pushq %rbp\n";
        text << "    movq %rsp, %rbp\n";
        text << "    pushq %rbx\n";
        text << "    pushq %r12\n";
        text << "    pushq %r13\n";
        text << "    pushq %r14\n";
        text << "    movq %rdi, %rbx\n";
        text << "    xorq %r13, %r13\n";
        text << "    movl 8(%rbx), %edi\n";
        text << "    xorl %esi, %esi\n";
        text << "    xorl %edx, %edx\n";
        text << "    call accept@PLT\n";
        text << "    testl %eax, %eax\n";
        text << "    js .Lrime_tls_listener_accept_pop\n";
        text << "    movl %eax, %r12d\n";
        text << "    movq (%rbx), %rdi\n";
        text << "    call SSL_new@PLT\n";
        text << "    movq %rax, %r13\n";
        text << "    testq %r13, %r13\n";
        text << "    je .Lrime_tls_listener_accept_fail\n";
        text << "    movq %r13, %rdi\n";
        text << "    movl %r12d, %esi\n";
        text << "    call SSL_set_fd@PLT\n";
        text << "    movq %r13, %rdi\n";
        text << "    call SSL_accept@PLT\n";
        text << "    cmpl $1, %eax\n";
        text << "    jne .Lrime_tls_listener_accept_fail\n";
        text << "    movl $16, %edi\n";
        text << "    call malloc@PLT\n";
        text << "    testq %rax, %rax\n";
        text << "    je .Lrime_tls_listener_accept_fail\n";
        text << "    movq %r13, (%rax)\n";
        text << "    movl %r12d, 8(%rax)\n";
        text << "    jmp .Lrime_tls_listener_accept_pop\n";
        text << ".Lrime_tls_listener_accept_fail:\n";
        text << "    testq %r13, %r13\n";
        text << "    je .Lrime_tls_listener_accept_fail_fd\n";
        text << "    movq %r13, %rdi\n";
        text << "    call SSL_free@PLT\n";
        text << ".Lrime_tls_listener_accept_fail_fd:\n";
        text << "    movl %r12d, %edi\n";
        text << "    call close@PLT\n";
        text << "    xorl %eax, %eax\n";
        text << ".Lrime_tls_listener_accept_pop:\n";
        text << "    popq %r14\n";
        text << "    popq %r13\n";
        text << "    popq %r12\n";
        text << "    popq %rbx\n";
        text << "    popq %rbp\n";
        text << "    ret\n";
        text << ".Lrime_tls_listener_accept_null:\n";
        text << "    xorl %eax, %eax\n";
        text << "    ret\n";

        text << "    .p2align 4\n";
        text << ".Lrime_tls_listener_close:\n";
        text << "    testq %rdi, %rdi\n";
        text << "    je .Lrime_tls_listener_close_ret\n";
        text << "    pushq %rbp\n";
        text << "    movq %rsp, %rbp\n";
        text << "    pushq %rbx\n";
        text << "    pushq %r12\n";
        text << "    movq %rdi, %rbx\n";
        text << "    movq (%rbx), %rdi\n";
        text << "    testq %rdi, %rdi\n";
        text << "    je .Lrime_tls_listener_close_fd\n";
        text << "    call SSL_CTX_free@PLT\n";
        text << "    movq $0, (%rbx)\n";
        text << ".Lrime_tls_listener_close_fd:\n";
        text << "    cmpl $0, 8(%rbx)\n";
        text << "    jl .Lrime_tls_listener_close_pop\n";
        text << "    movl 8(%rbx), %edi\n";
        text << "    call close@PLT\n";
        text << "    movl $-1, 8(%rbx)\n";
        text << ".Lrime_tls_listener_close_pop:\n";
        text << "    popq %r12\n";
        text << "    popq %rbx\n";
        text << "    popq %rbp\n";
        text << ".Lrime_tls_listener_close_ret:\n";
        text << "    ret\n";

        text << "    .p2align 4\n";
        text << ".Lrime_tls_listener_free:\n";
        text << "    testq %rdi, %rdi\n";
        text << "    je .Lrime_tls_listener_free_ret\n";
        text << "    pushq %rbp\n";
        text << "    movq %rsp, %rbp\n";
        text << "    pushq %rbx\n";
        text << "    pushq %r12\n";
        text << "    movq %rdi, %rbx\n";
        text << "    call .Lrime_tls_listener_close\n";
        text << "    movq %rbx, %rdi\n";
        text << "    call free@PLT\n";
        text << "    popq %r12\n";
        text << "    popq %rbx\n";
        text << "    popq %rbp\n";
        text << ".Lrime_tls_listener_free_ret:\n";
        text << "    ret\n";
    }

    text << "    .section .rodata\n";
    text << ".Lrime_empty: .string \"\"\n";
    text << ".Lrime_panic_oob_str: .string \"panic: index out of bounds\\n\"\n";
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
    text << ".Lnull: .string \"(null)\"\n";
    text << rodata.str();
    text << "    .section .note.GNU-stack,\"\",@progbits\n";

    out.ok = true;
    std::string final_asm = peephole_text(text.str());
    if (work.debug_info) {
        auto dbg_types = collect_native_debug_types(sem, debug_fns, [&](TypeId t) {
            return static_cast<uint32_t>(layouts.of(t).size);
        });
        final_asm += emit_native_dwarf_info(work, debug_fns, dbg_types, false, target_os);
    }
    out.source = rewrite_assembly_for_target(final_asm, false, target_os);
    return out;
}

} // namespace rime
