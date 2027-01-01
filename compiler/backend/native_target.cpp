#include "compiler/backend/native_target.hpp"

#include <map>
#include <set>
#include <vector>

namespace rime {

const char* native_target_os_name(NativeTargetOS os) {
    switch (os) {
        case NativeTargetOS::Linux: return "linux";
        case NativeTargetOS::MacOS: return "macos";
        case NativeTargetOS::Windows: return "windows";
    }
    return "linux";
}

bool parse_native_target_os(const std::string& text, NativeTargetOS& out) {
    if (text == "linux") {
        out = NativeTargetOS::Linux;
        return true;
    }
    if (text == "macos" || text == "darwin" || text == "mac") {
        out = NativeTargetOS::MacOS;
        return true;
    }
    if (text == "windows" || text == "win") {
        out = NativeTargetOS::Windows;
        return true;
    }
    return false;
}

NativeTargetOS host_native_target_os() {
#if defined(__APPLE__)
    return NativeTargetOS::MacOS;
#elif defined(_WIN32) || defined(__CYGWIN__) || defined(__MSYS__)
    return NativeTargetOS::Windows;
#else
    return NativeTargetOS::Linux;
#endif
}

namespace {

std::vector<std::string> split_lines(const std::string& text) {
    std::vector<std::string> lines;
    size_t start = 0;
    while (start < text.size()) {
        size_t nl = text.find('\n', start);
        if (nl == std::string::npos) {
            lines.push_back(text.substr(start));
            break;
        }
        lines.push_back(text.substr(start, nl - start));
        start = nl + 1;
    }
    return lines;
}

std::string join_lines(const std::vector<std::string>& lines) {
    std::string out;
    for (const std::string& l : lines) {
        out += l;
        out += '\n';
    }
    return out;
}

std::string trim_left(const std::string& s) {
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) ++i;
    return s.substr(i);
}

std::string trim_right(const std::string& s) {
    size_t n = s.size();
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t')) --n;
    return s.substr(0, n);
}

std::string trim(const std::string& s) {
    return trim_right(trim_left(s));
}

bool is_symbol_char(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '$';
}

bool valid_symbol(const std::string& s) {
    if (s.empty()) return false;
    char c0 = s[0];
    if (!((c0 >= 'A' && c0 <= 'Z') || (c0 >= 'a' && c0 <= 'z') ||
          c0 == '_' || c0 == '.' || c0 == '$')) {
        return false;
    }
    for (char c : s) {
        if (!is_symbol_char(c)) return false;
    }
    return true;
}

std::set<std::string> collect_defined_symbols(const std::vector<std::string>& lines) {
    std::set<std::string> defined;
    for (const std::string& l : lines) {
        std::string t = trim(l);
        size_t colon = t.find(':');
        if (colon == std::string::npos) continue;
        std::string name = t.substr(0, colon);
        if (valid_symbol(name)) {
            defined.insert(name);
        }
    }
    return defined;
}

std::string macho_symbol(const std::string& name,
                          const std::set<std::string>& defined) {
    if (name == "stdout") return "___stdoutp";
    if (name == "stdin") return "___stdinp";
    if (name == "stderr") return "___stderrp";
    if (name == "main") return "_main";
    if (defined.count(name)) return name;
    return "_" + name;
}

std::string map_sections(std::string line) {
    const auto replace_all = [](std::string& s, const std::string& from,
                                 const std::string& to) {
        size_t pos = 0;
        while ((pos = s.find(from, pos)) != std::string::npos) {
            s.replace(pos, from.size(), to);
            pos += to.size();
        }
    };
    replace_all(line, ".section .rodata", ".section __TEXT,__const");
    replace_all(line, ".section .bss", ".section __DATA,__bss");
    replace_all(line, ".section .data", ".section __DATA,__data");
    replace_all(line, ".section .text", ".section __TEXT,__text");
    return line;
}

std::string replace_symbol_before(std::string line, const std::string& marker,
                                   const std::string& suffix,
                                   const std::set<std::string>& defined) {
    size_t pos = 0;
    while ((pos = line.find(marker, pos)) != std::string::npos) {
        size_t start = pos;
        while (start > 0 && is_symbol_char(line[start - 1])) --start;
        std::string sym = line.substr(start, pos - start);
        if (sym.empty()) {
            pos += marker.size();
            continue;
        }
        std::string mapped = macho_symbol(sym, defined);
        line.replace(start, pos - start + marker.size(), mapped + suffix);
        pos = start + mapped.size() + suffix.size();
    }
    return line;
}

bool directive_removed(const std::string& trimmed) {
    return trimmed.rfind(".type ", 0) == 0 ||
           trimmed.rfind(".size ", 0) == 0 ||
           trimmed.find(".note.GNU-stack") != std::string::npos;
}

std::string rewrite_aarch64_macho(const std::string& asm_text) {
    std::vector<std::string> lines = split_lines(asm_text);
    const std::set<std::string> defined = collect_defined_symbols(lines);
    std::vector<std::string> out;
    out.reserve(lines.size());

    for (const std::string& raw : lines) {
        std::string trimmed = trim(raw);
        if (directive_removed(trimmed)) continue;
        std::string line = map_sections(raw);
        trimmed = trim(line);

        if (trimmed == ".globl main") {
            out.push_back("    .globl _main");
            continue;
        }
        if (trimmed == "main:") {
            out.push_back("_main:");
            continue;
        }

        // adrp xN, [:got:]symbol
        if (trimmed.rfind("adrp ", 0) == 0) {
            size_t comma = trimmed.find(',');
            if (comma != std::string::npos) {
                std::string reg = trim(trimmed.substr(5, comma - 5));
                std::string sym = trim(trimmed.substr(comma + 1));
                bool got = false;
                if (sym.rfind(":got:", 0) == 0) {
                    got = true;
                    sym = sym.substr(5);
                }
                if (valid_symbol(sym)) {
                    out.push_back("    adrp " + reg + ", " +
                                   macho_symbol(sym, defined) +
                                   (got ? "@GOTPAGE" : "@PAGE"));
                    continue;
                }
            }
        }

        // ldr xN, [xM, :got_lo12:symbol]
        size_t got_pos = line.find(":got_lo12:");
        if (got_pos != std::string::npos) {
            size_t sym_start = got_pos + 10;
            size_t sym_end = sym_start;
            while (sym_end < line.size() && is_symbol_char(line[sym_end])) ++sym_end;
            std::string sym = line.substr(sym_start, sym_end - sym_start);
            if (valid_symbol(sym)) {
                line.replace(got_pos, sym_end - got_pos,
                             macho_symbol(sym, defined) + "@GOTPAGEOFF");
                out.push_back(line);
                continue;
            }
        }

        // add/ldr ..., :lo12:symbol
        size_t lo_pos = line.find(":lo12:");
        if (lo_pos != std::string::npos) {
            size_t sym_start = lo_pos + 6;
            size_t sym_end = sym_start;
            while (sym_end < line.size() && is_symbol_char(line[sym_end])) ++sym_end;
            std::string sym = line.substr(sym_start, sym_end - sym_start);
            if (valid_symbol(sym)) {
                line.replace(lo_pos, sym_end - lo_pos,
                             macho_symbol(sym, defined) + "@PAGEOFF");
                out.push_back(line);
                continue;
            }
        }

        // bl/b symbol
        if (trimmed.rfind("bl ", 0) == 0 || trimmed.rfind("b ", 0) == 0) {
            size_t prefix_len = trimmed.rfind("bl ", 0) == 0 ? 3 : 2;
            std::string op = trimmed.substr(0, prefix_len - 1);
            std::string sym = trim(trimmed.substr(prefix_len));
            if (valid_symbol(sym) && sym[0] != '.') {
                out.push_back("    " + op + " " + macho_symbol(sym, defined));
                continue;
            }
        }
        out.push_back(line);
    }
    return join_lines(out);
}

std::string rewrite_x86_64_macho(const std::string& asm_text) {
    std::vector<std::string> lines = split_lines(asm_text);
    const std::set<std::string> defined = collect_defined_symbols(lines);
    std::vector<std::string> out;
    out.reserve(lines.size());

    for (const std::string& raw : lines) {
        std::string trimmed = trim(raw);
        if (directive_removed(trimmed)) continue;
        std::string line = map_sections(raw);
        trimmed = trim(line);

        if (trimmed == ".globl main") {
            out.push_back("    .globl _main");
            continue;
        }
        if (trimmed == "main:") {
            out.push_back("_main:");
            continue;
        }

        line = replace_symbol_before(line, "@PLT", "", defined);
        line = replace_symbol_before(line, "@GOTPCREL", "@GOTPCREL", defined);
        trimmed = trim(line);

        // Direct internal/external calls without @PLT.
        size_t prefix_len = 0;
        if (trimmed.rfind("call ", 0) == 0) prefix_len = 5;
        else if (trimmed.rfind("jmp ", 0) == 0) prefix_len = 4;
        if (prefix_len != 0) {
            std::string op = trimmed.substr(0, prefix_len - 1);
            std::string sym = trim(trimmed.substr(prefix_len));
            if (valid_symbol(sym) && sym[0] != '_') {
                out.push_back("    " + op + " " + macho_symbol(sym, defined));
                continue;
            }
        }
        out.push_back(line);
    }
    return join_lines(out);
}

int windows_ext_int_argc(const std::string& sym) {
    static const std::map<std::string, int> kArgs = {
        {"abort", 0}, {"malloc", 1}, {"free", 1}, {"realloc", 2}, {"calloc", 2},
        {"memcpy", 3}, {"memcmp", 3}, {"memset", 3}, {"putchar", 1},
        {"fmod", 0}, {"fmodf", 0},
        {"snprintf", 4}, {"fprintf", 2}, {"fwrite", 4},
        {"fopen", 2}, {"fclose", 1}, {"fflush", 1}, {"getline", 3}, {"getdelim", 4},
        {"socket", 3}, {"setsockopt", 5}, {"bind", 3}, {"listen", 2},
        {"getsockname", 3}, {"connect", 3}, {"accept", 3}, {"recv", 4},
        {"send", 4}, {"sendto", 6}, {"getaddrinfo", 4}, {"freeaddrinfo", 1}, {"close", 1},
        {"rime_native_io_slot_addr", 1}, {"rime_native_io_reserve", 2},
        {"pthread_mutex_init", 2}, {"pthread_mutex_lock", 1},
        {"pthread_mutex_unlock", 1}, {"pthread_mutex_destroy", 1},
        {"pthread_cond_init", 2}, {"pthread_cond_wait", 2},
        {"pthread_cond_signal", 1}, {"pthread_cond_broadcast", 1},
        {"pthread_cond_destroy", 1}, {"pthread_create", 4}, {"pthread_join", 2},
        {"OPENSSL_init_ssl", 2}, {"OPENSSL_init_crypto", 2},
        {"TLS_client_method", 0}, {"TLS_server_method", 0},
        {"SSL_CTX_new", 1},
        {"SSL_CTX_set_default_verify_paths", 1}, {"SSL_CTX_set_verify", 3},
        {"SSL_CTX_use_certificate_file", 3}, {"SSL_CTX_use_PrivateKey_file", 3},
        {"SSL_CTX_free", 1},
        {"SSL_new", 1}, {"SSL_set_fd", 2}, {"SSL_ctrl", 4},
        {"SSL_set1_host", 2}, {"SSL_set_verify", 2}, {"SSL_connect", 1},
        {"SSL_accept", 1}, {"SSL_write", 3}, {"SSL_read", 3},
        {"SSL_shutdown", 1}, {"SSL_free", 1},
    };
    auto it = kArgs.find(sym);
    return it == kArgs.end() ? 4 : it->second;
}

void emit_windows_thunk(std::vector<std::string>& out, const std::string& sym) {
    out.push_back("    .p2align 4");
    out.push_back(".Lrime_win_" + sym + ":");
    if (sym == "printf") {
        // Runtime printf calls take a format plus one integer (al=0) or one
        // double (al=1, xmm0). Windows x64 uses positional rcx/rdx/xmm1 with
        // GP duplication for variadic floats.
        out.push_back("    testl %eax, %eax");
        out.push_back("    jne .Lrime_win_printf_fp");
        out.push_back("    movq %rdi, %rcx");
        out.push_back("    movq %rsi, %rdx");
        out.push_back("    xorl %eax, %eax");
        out.push_back("    subq $40, %rsp");
        out.push_back("    call printf");
        out.push_back("    addq $40, %rsp");
        out.push_back("    ret");
        out.push_back(".Lrime_win_printf_fp:");
        out.push_back("    movq %rdi, %rcx");
        out.push_back("    movapd %xmm0, %xmm1");
        out.push_back("    movq %xmm0, %rdx");
        out.push_back("    xorl %eax, %eax");
        out.push_back("    subq $40, %rsp");
        out.push_back("    call printf");
        out.push_back("    addq $40, %rsp");
        out.push_back("    ret");
        return;
    }
    const int n = windows_ext_int_argc(sym);
    const int frame = n >= 6 ? 56 : 40;
    out.push_back("    subq $" + std::to_string(frame) + ", %rsp");
    if (n >= 6) out.push_back("    movq %r9, 40(%rsp)");
    if (n >= 3) out.push_back("    movq %rdx, %r11");
    if (n >= 4) out.push_back("    movq %rcx, %r10");
    if (n >= 5) out.push_back("    movq %r8, %rax");
    if (n >= 1) out.push_back("    movq %rdi, %rcx");
    if (n >= 2) out.push_back("    movq %rsi, %rdx");
    if (n >= 3) out.push_back("    movq %r11, %r8");
    if (n >= 4) out.push_back("    movq %r10, %r9");
    if (n >= 5) out.push_back("    movq %rax, 32(%rsp)");
    out.push_back("    call " + sym);
    out.push_back("    addq $" + std::to_string(frame) + ", %rsp");
    out.push_back("    ret");
}

std::string rewrite_aarch64_windows(const std::string& asm_text) {
    const std::vector<std::string> lines = split_lines(asm_text);
    std::vector<std::string> out;
    out.reserve(lines.size());
    for (const std::string& raw : lines) {
        const std::string t = trim(raw);
        if (t.rfind(".type ", 0) == 0 || t.rfind(".size ", 0) == 0) continue;
        if (t.find(".note.GNU-stack") != std::string::npos) continue;
        if (t.rfind(".section .rodata", 0) == 0) {
            out.push_back("    .section .rdata,\"dr\"");
            continue;
        }
        if (t.rfind(".section .data", 0) == 0) {
            out.push_back("    .section .data,\"dw\"");
            continue;
        }
        if (t.rfind(".section .bss", 0) == 0) {
            out.push_back("    .section .bss,\"bw\"");
            continue;
        }
        if (t == ".section .text") {
            out.push_back("    .text");
            continue;
        }
        std::string line = raw;
        size_t pos = 0;
        while ((pos = line.find(":got_lo12:", pos)) != std::string::npos) {
            size_t sym_start = pos + 10;
            size_t sym_end = sym_start;
            while (sym_end < line.size() && is_symbol_char(line[sym_end])) ++sym_end;
            std::string sym = line.substr(sym_start, sym_end - sym_start);
            if (!sym.empty() && valid_symbol(sym)) {
                line.replace(pos, sym_end - pos, ":lo12:__imp_" + sym);
                pos += 12;
            } else {
                pos += 10;
            }
        }
        pos = 0;
        while ((pos = line.find(":got:", pos)) != std::string::npos) {
            size_t sym_start = pos + 5;
            size_t sym_end = sym_start;
            while (sym_end < line.size() && is_symbol_char(line[sym_end])) ++sym_end;
            std::string sym = line.substr(sym_start, sym_end - sym_start);
            if (!sym.empty() && valid_symbol(sym)) {
                line.replace(pos, sym_end - pos, "__imp_" + sym);
                pos += 6;
            } else {
                pos += 5;
            }
        }
        out.push_back(line);
    }
    return join_lines(out);
}

std::string rewrite_assembly_for_windows(const std::string& asm_text) {
    const std::vector<std::string> lines = split_lines(asm_text);
    std::set<std::string> needed;
    std::vector<std::string> out;
    for (const std::string& line : lines) {
        const std::string t = trim(line);
        if (t.rfind(".type ", 0) == 0 || t.rfind(".size ", 0) == 0) continue;
        if (t.find(".note.GNU-stack") != std::string::npos) continue;
        if (t.rfind(".section .rodata", 0) == 0) {
            out.push_back("    .section .rdata,\"dr\"");
            continue;
        }
        if (t.rfind(".section .bss", 0) == 0) {
            out.push_back("    .section .bss,\"bw\"");
            continue;
        }
        if (t == ".section .text") {
            out.push_back("    .text");
            continue;
        }
        std::string rewritten = line;
        std::string op;
        if (t.rfind("call ", 0) == 0) op = "call";
        else if (t.rfind("jmp ", 0) == 0) op = "jmp";
        if (!op.empty()) {
            const std::string rest = trim(t.substr(op.size()));
            const std::string suffix = "@PLT";
            if (rest.size() > suffix.size() &&
                rest.substr(rest.size() - suffix.size()) == suffix) {
                const std::string sym = rest.substr(0, rest.size() - suffix.size());
                if (valid_symbol(sym)) {
                    needed.insert(sym);
                    rewritten = "    " + op + " .Lrime_win_" + sym;
                }
            }
        }
        const std::string got = "@GOTPCREL(%rip)";
        size_t pos = 0;
        while ((pos = rewritten.find(got, pos)) != std::string::npos) {
            size_t start = pos;
            while (start > 0 && is_symbol_char(rewritten[start - 1])) --start;
            const std::string sym = rewritten.substr(start, pos - start);
            if (valid_symbol(sym)) {
                rewritten.replace(start, pos - start + got.size(),
                                 "__imp_" + sym + "(%rip)");
                pos = start + 4 + sym.size() + 6;
            } else {
                pos += got.size();
            }
        }
        out.push_back(rewritten);
    }
    if (!needed.empty()) {
        out.push_back("    .text");
        for (const std::string& sym : needed) emit_windows_thunk(out, sym);
    }
    return join_lines(out);
}

} // namespace

std::string asm_quoted_string(const std::string& s) {
    std::string out = "\"";
    for (char c : s) {
        if (c == '\\' || c == '"') out += '\\';
        out += c;
    }
    out += '"';
    return out;
}

std::string rewrite_assembly_for_macho(const std::string& asm_text,
                                        bool is_aarch64) {
    if (is_aarch64) return rewrite_aarch64_macho(asm_text);
    return rewrite_x86_64_macho(asm_text);
}

std::string rewrite_assembly_for_target(const std::string& asm_text,
                                         bool is_aarch64,
                                         NativeTargetOS target_os) {
    if (target_os == NativeTargetOS::MacOS) {
        return rewrite_assembly_for_macho(asm_text, is_aarch64);
    }
    if (target_os == NativeTargetOS::Windows) {
        return is_aarch64 ? rewrite_aarch64_windows(asm_text)
                           : rewrite_assembly_for_windows(asm_text);
    }
    return asm_text;
}

} // namespace rime
