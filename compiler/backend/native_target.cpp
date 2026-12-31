#include "compiler/backend/native_target.hpp"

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
#elif defined(_WIN32)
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
        if (t.empty() || t.back() != ':') continue;
        std::string name = t.substr(0, t.size() - 1);
        if (valid_symbol(name) && name.find(':') == std::string::npos) {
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
            std::string op = trimmed.substr(0, prefix_len);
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

} // namespace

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
    return asm_text;
}

} // namespace rime
