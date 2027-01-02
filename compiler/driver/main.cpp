#include "compiler/ast/ast.hpp"
#include "compiler/backend/c99_backend.hpp"
#include "compiler/backend/mir_c99_backend.hpp"
#include "compiler/backend/x86_64_backend.hpp"
#include "compiler/backend/aarch64_backend.hpp"
#include "compiler/backend/native_runtime.hpp"
#include "compiler/diagnostics/diagnostics.hpp"
#include "compiler/diagnostics/diagnostic_catalog.hpp"
#include "compiler/lexer/lexer.hpp"
#include "compiler/mir/analysis.hpp"
#include "compiler/mir/lower.hpp"
#include "compiler/mir/mir.hpp"
#include "compiler/mir/opt.hpp"
#include "compiler/ownership/ownership.hpp"
#include "compiler/parser/parser.hpp"
#include "compiler/semantic/modules.hpp"
#include "compiler/semantic/resolver.hpp"
#include "compiler/tooling/tooling.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

namespace fs = std::filesystem;

namespace rime {

int cmd_explain(const std::string& code) {
    if (code.empty()) {
        std::cout << "usage: rime explain <CODE>\n\n"
                  << "ranges: E00xx lexical, E01xx syntax, E02xx types, E03xx semantics, "
                  << "E04xx ownership, E05xx backend, E06xx modules, W0xxx warnings\n"
                  << "full reference: DIAGNOSTICS.md\n";
        return 1;
    }
    for (const auto& entry : kDiagnosticCatalog) {
        if (entry.first == code) {
            std::cout << code << " (" << (code[0] == 'W' ? "warning" : "error") << "): "
                      << entry.second << "\n";
            return 0;
        }
    }
    std::cerr << "error: unknown diagnostic code '" << code << "'\n";
    return 1;
}

} // namespace rime

namespace {

bool read_file(const std::string& path, std::string& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    out = ss.str();
    return true;
}

bool write_file(const std::string& path, const std::string& data) {
    std::ofstream out(path, std::ios::binary);
    if (!out) return false;
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    return static_cast<bool>(out);
}

std::string shell_quote(const std::string& s) {
    std::string out = "'";
    for (char c : s) {
        if (c == '\'') out += "'\\''";
        else out.push_back(c);
    }
    out.push_back('\'');
    return out;
}

std::string executable_path(std::string path) {
#if defined(_WIN32) || defined(__CYGWIN__) || defined(__MSYS__)
    if (path.size() < 4 || path.compare(path.size() - 4, 4, ".exe") != 0) {
        path += ".exe";
    }
#endif
    return path;
}

#if (defined(__linux__) || defined(__APPLE__) || defined(_WIN32) || defined(__CYGWIN__) || defined(__MSYS__)) && defined(__x86_64__)
constexpr bool kNativeX86_64Supported = true;
#else
constexpr bool kNativeX86_64Supported = false;
#endif

#if (defined(__linux__) || defined(__APPLE__) || defined(_WIN32) || defined(__CYGWIN__) || defined(__MSYS__)) && (defined(__aarch64__) || defined(__arm64__))
constexpr bool kNativeAArch64Supported = true;
#else
constexpr bool kNativeAArch64Supported = false;
#endif

#ifdef __linux__
constexpr bool kHostLinux = true;
#else
constexpr bool kHostLinux = false;
#endif

#if defined(_WIN32) || defined(__CYGWIN__) || defined(__MSYS__)
constexpr bool kHostWindows = true;
#else
constexpr bool kHostWindows = false;
#endif

#ifdef __APPLE__
constexpr bool kHostApple = true;
#else
constexpr bool kHostApple = false;
#endif

// One content-addressed binary cache shared across all projects.
// Location: RIME_CACHE_DIR, else $XDG_CACHE_HOME/rime, else ~/.cache/rime.
// Hard size limit: RIME_CACHE_LIMIT_MB (default 200 MB); oldest entries are
// removed automatically after each store until the cache fits.
std::string shared_cache_dir() {
    const char* env = std::getenv("RIME_CACHE_DIR");
    if (env && *env) return env;
    const char* xdg = std::getenv("XDG_CACHE_HOME");
    if (xdg && *xdg) return (fs::path(xdg) / "rime").string();
    const char* home = std::getenv("HOME");
    if (home && *home) return (fs::path(home) / ".cache" / "rime").string();
    return {};
}

uint64_t shared_cache_limit_bytes() {
    const char* env = std::getenv("RIME_CACHE_LIMIT_MB");
    if (env && *env) {
        char* end = nullptr;
        double mb = std::strtod(env, &end);
        if (end && *end == '\0' && mb >= 0.0)
            return static_cast<uint64_t>(mb * 1024.0 * 1024.0);
    }
    return 200ULL * 1024ULL * 1024ULL;
}

// Invalidates the shared cache whenever the compiler binary changes.
std::string compiler_fingerprint(const char* argv0) {
    std::error_code ec;
    fs::path exe = fs::read_symlink("/proc/self/exe", ec);
    if (ec) exe = argv0 ? fs::path(argv0) : fs::path();
    if (exe.empty()) return "unknown";
    auto sz = fs::file_size(exe, ec);
    if (ec) return "unknown";
    auto mt = fs::last_write_time(exe, ec);
    if (ec) return "unknown";
    return std::to_string(sz) + ":" +
           std::to_string(static_cast<long long>(mt.time_since_epoch().count()));
}

void shared_cache_prune(const std::string& dir) {
    if (dir.empty()) return;
    const uint64_t limit = shared_cache_limit_bytes();
    std::error_code ec;
    fs::path bin_dir = fs::path(dir) / "bin";
    if (!fs::is_directory(bin_dir, ec)) return;
    struct Entry { fs::path path; uint64_t size; };
    std::vector<Entry> entries;
    uint64_t total = 0;
    for (const auto& de : fs::directory_iterator(bin_dir, ec)) {
        if (ec) break;
        std::error_code fec;
        if (!de.is_regular_file(fec) || fec) continue;
        const std::string fname = de.path().filename().string();
        if (!fname.empty() && fname[0] == '.') continue; // in-progress temp file
        auto sz = de.file_size(fec);
        if (fec) continue;
        total += sz;
        entries.push_back({de.path(), static_cast<uint64_t>(sz)});
    }
    if (total <= limit) return;
    std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
        std::error_code e1, e2;
        auto ta = fs::last_write_time(a.path, e1);
        auto tb = fs::last_write_time(b.path, e2);
        if (e1 || e2) return false;
        return ta < tb;
    });
    for (const auto& e : entries) {
        if (total <= limit) break;
        std::error_code rec;
        if (fs::remove(e.path, rec) && !rec) total -= e.size;
    }
}

bool shared_cache_fetch(const std::string& dir, const std::string& hash,
                         const std::string& dest_path) {
    if (dir.empty() || hash.empty()) return false;
    std::error_code ec;
    fs::path src = fs::path(dir) / "bin" / hash;
    if (!fs::is_regular_file(src, ec) || ec) return false;
    fs::path dest(dest_path);
    if (dest.has_parent_path()) fs::create_directories(dest.parent_path(), ec);
    ec.clear();
    fs::path tmp = fs::path(dest_path + ".rime_cache_tmp." + std::to_string(static_cast<long>(getpid())));
    fs::copy_file(src, tmp, fs::copy_options::overwrite_existing, ec);
    if (ec) {
        fs::remove(tmp, ec);
        return false;
    }
    auto perms = fs::status(src, ec).permissions();
    if (!ec) fs::permissions(tmp, perms, fs::perm_options::replace, ec);
    fs::rename(tmp, dest, ec);
    if (ec) {
        fs::remove(tmp, ec);
        return false;
    }
    ec.clear();
    fs::last_write_time(src, fs::file_time_type::clock::now(), ec);
    return true;
}

bool shared_cache_store(const std::string& dir, const std::string& hash,
                         const std::string& src_path) {
    if (dir.empty() || hash.empty()) return false;
    std::error_code ec;
    fs::path bin_dir = fs::path(dir) / "bin";
    fs::create_directories(bin_dir, ec);
    if (ec) return false;
    fs::path dest = bin_dir / hash;
    fs::path tmp = bin_dir / ("." + hash + ".tmp." + std::to_string(static_cast<long>(getpid())));
    fs::copy_file(src_path, tmp, fs::copy_options::overwrite_existing, ec);
    if (ec) {
        fs::remove(tmp, ec);
        return false;
    }
    auto perms = fs::status(src_path, ec).permissions();
    if (!ec) fs::permissions(tmp, perms, fs::perm_options::replace, ec);
    fs::rename(tmp, dest, ec);
    if (ec) {
        fs::remove(tmp, ec);
        return false;
    }
    ec.clear();
    fs::last_write_time(dest, fs::file_time_type::clock::now(), ec);
    shared_cache_prune(dir);
    return true;
}

constexpr const char* kRimeVersion = "0.1.0-stable";
constexpr const char* kCacheKeyVersion = "0.8.0";

void print_usage() {
    std::cerr << "rime " << kRimeVersion << " (modules + C ABI interop + tooling + MIR + ISO C99 backend)\n"
              << "Usage:\n"
              << "  rime init  [dir]\n"
              << "  rime build [file.rime|dir] [-o <output>] [--dev|--release] [--debug-info] [--reproducible] [--profile] [--stats] [--legacy-c99] [--native] [--arch x86_64|aarch64] [--os linux|macos|windows]\n"
              << "             [--lib|--shared] [--cc <compiler>] [--link <lib>] [--scheduler=pthread|coop|workers] [--workers=N] [--scheduler-seed=N]\n"
              << "  rime run   [file.rime|dir] [--dev|--release] [--debug-info] [--reproducible] [--profile] [--stats] [--legacy-c99] [--native] [--arch x86_64|aarch64] [--os linux|macos|windows] [--link <lib>]\n"
              << "             [--scheduler=pthread|coop|workers] [--workers=N] [--scheduler-seed=N]\n"
              << "  rime check [file.rime|dir] [--stats]\n"
              << "  rime fmt   <file.rime|dir>... [--check|--write]\n"
              << "  rime lint  <file.rime|dir>...\n"
              << "  rime doc   <file.rime|dir>... [-o <out.md>]\n"
              << "  rime test  [file.rime|dir]\n"
              << "  rime debug [file.rime|dir] [--release] [--native|--no-native] [--debugger <cmd>] [-- <args>]\n"
              << "  rime profile [file.rime|dir] [--release] [--native|--no-native] [-- <args>]\n"
              << "  rime publish [dir] [--registry <url|dir>] [--token <token>]  (or RIME_REGISTRY_TOKEN)\n"
              << "  rime lsp\n"
              << "  rime doctor                            check compiler, tools, cache, and registry setup\n"
              << "  rime --version|version                 print compiler version and default backend\n"
              << "  rime --tokens  <file.rime>\n"
              << "  rime --ast     <file.rime>\n"
              << "  rime --mir-raw <file.rime>\n"
              << "  rime --mir     <file.rime> [--dev|--release]\n"
              << "  rime --emit-c  <file.rime> [--dev|--release] [--legacy-c99] [--lib|--shared] [--scheduler=pthread|coop|workers] [--workers=N] [--scheduler-seed=N]\n"
              << "  rime --emit-asm <file.rime> [--dev|--release] [--arch x86_64|aarch64] [--os linux|macos|windows]\n"
              << "  rime --emit-native-runtime           print the C runtime linked with --emit-asm output\n"
              << "  rime --emit-h  <file.rime> [-o <header.h>]\n"
              << "  rime emit c|h|asm [file.rime] [flags]  alias for --emit-c/--emit-h/--emit-asm\n"
              << "  rime explain <CODE>                    diagnostic code reference\n";
}

void print_version() {
    std::cout << "rime " << kRimeVersion << "\n";
    std::cout << "default-debug-backend: "
              << (kNativeX86_64Supported
                      ? "native-x86-64"
                      : (kNativeAArch64Supported ? "native-aarch64" : "c99"))
              << "\n";
}

const char* default_c_compiler() {
#if defined(__APPLE__)
    return "clang";
#else
    return "gcc";
#endif
}

bool tool_available(const std::string& tool) {
    std::string cmd = shell_quote(tool) + " --version >/dev/null 2>&1";
    return std::system(cmd.c_str()) == 0;
}

int run_doctor() {
    const char* env_cc = std::getenv("CC");
    std::string cc = (env_cc && *env_cc) ? env_cc : default_c_compiler();
    bool cc_ok = tool_available(cc);
    std::cout << "rime " << kRimeVersion << "\n";
    std::cout << "native backend: "
              << (kNativeX86_64Supported
                      ? (kHostApple ? "available (macos-x86-64, default in Debug)"
                                     : (kHostWindows ? "available (windows-x86-64, default in Debug)"
                                                      : "available (linux-x86-64, default in Debug)"))
                      : (kNativeAArch64Supported
                             ? (kHostApple ? "available (macos-aarch64, default in Debug)"
                                            : (kHostWindows ? "available (windows-aarch64, default in Debug)"
                                                             : "available (linux-aarch64, default in Debug)"))
                             : "unavailable (portable C99 default)"))
              << "\n";
    std::cout << "c compiler: " << cc << " (" << (cc_ok ? "ok" : "missing") << ")\n";
    const char* tools[] = {"clang", "curl", "tar", "openssl", "python3", "sha256sum"};
    for (const char* tool : tools) {
        std::cout << "tool " << tool << ": " << (tool_available(tool) ? "ok" : "missing") << "\n";
    }
    std::string cache = shared_cache_dir();
    std::cout << "cache dir: " << (cache.empty() ? "(unavailable)" : cache) << "\n";
    std::cout << "cache limit: " << (shared_cache_limit_bytes() / (1024ULL * 1024ULL)) << " MB\n";
    const char* reg = std::getenv("RIME_REGISTRY");
    std::cout << "registry: " << ((reg && *reg) ? reg : "(unset)") << "\n";
    const char* reg_cache = std::getenv("RIME_REGISTRY_CACHE");
    std::cout << "registry cache: " << ((reg_cache && *reg_cache) ? reg_cache : "(default)") << "\n";
    return cc_ok ? 0 : 1;
}

double ms_since(std::chrono::steady_clock::time_point a, std::chrono::steady_clock::time_point b) {
    return std::chrono::duration<double, std::milli>(b - a).count();
}

std::string generate_c_header(const rime::SemanticInfo& sem) {
    std::ostringstream h;
    h << "/* Generated by rime (C ABI header) */\n";
    h << "#ifndef RIME_GENERATED_H\n";
    h << "#define RIME_GENERATED_H\n\n";
    h << "#include <stdbool.h>\n";
    h << "#include <stddef.h>\n";
    h << "#include <stdint.h>\n\n";
    h << "typedef struct { const char* ptr; size_t len; } rime_str;\n\n";
    for (const auto& sig : sem.functions) {
        if (!sig.is_pub || sig.is_extern) continue;
        h << sem.types[sig.ret_type].c_name << " " << sig.c_name << "(";
        if (sig.param_types.empty()) {
            h << "void";
        } else {
            for (size_t i = 0; i < sig.param_types.size(); ++i) {
                if (i > 0) h << ", ";
                h << sem.types[sig.param_types[i]].c_name;
                if (sig.param_modes[i] == rime::ParamMode::Inout) h << "*";
                h << " " << sig.param_names[i];
            }
        }
        h << ");\n";
    }
    h << "\n#endif\n";
    return h.str();
}

int run_debug_profile_command(int argc, char** argv, const char* rime_exe, bool profile_mode) {
    std::string input = ".";
    bool input_set = false;
    std::vector<std::string> build_flags;
    std::vector<std::string> program_args;
    std::string debugger;
    bool args_separator = false;
    for (int i = 2; i < argc; ++i) {
        std::string a = argv[i];
        if (args_separator) {
            program_args.push_back(a);
            continue;
        }
        if (a == "--") {
            args_separator = true;
            continue;
        }
        if (a == "--release" || a == "--dev" || a == "--native" || a == "--no-native") {
            build_flags.push_back(a);
            continue;
        }
        if ((a == "--arch" || a == "--os" || a == "--target-os") && i + 1 < argc) {
            build_flags.push_back(a);
            build_flags.push_back(argv[++i]);
            continue;
        }
        if (a == "--debugger" && i + 1 < argc && !profile_mode) {
            debugger = argv[++i];
            continue;
        }
        if (!a.empty() && a[0] == '-') {
            std::cerr << "error: unknown " << (profile_mode ? "profile" : "debug")
                      << " option '" << a << "'\n";
            return 1;
        }
        if (input_set) {
            std::cerr << "error: unexpected argument '" << a << "'\n";
            return 1;
        }
        input = a;
        input_set = true;
    }

    std::error_code tec;
    fs::path temp_root = fs::temp_directory_path(tec);
    if (tec || temp_root.empty()) temp_root = "/tmp";
    std::string tmpl = (temp_root / "rime_debug_XXXXXX").string();
    std::vector<char> tbuf(tmpl.begin(), tmpl.end());
    tbuf.push_back('\0');
    char* td = mkdtemp(tbuf.data());
    if (!td) {
        std::cerr << "error: could not create temporary directory for "
                  << (profile_mode ? "profiling" : "debugging") << "\n";
        return 1;
    }
    fs::path tmp_dir(td);
    fs::path out_path = tmp_dir / (profile_mode ? "profile_bin" : "debug_bin");
    const std::string actual_bin = executable_path(out_path.string());

    std::string build_cmd = shell_quote(rime_exe) + " build " + shell_quote(input) +
                             " --debug-info -o " + shell_quote(out_path.string());
    if (profile_mode) build_cmd += " --profile";
    for (const std::string& f : build_flags) build_cmd += " " + shell_quote(f);
    int build_rc = std::system(build_cmd.c_str());
    if (build_rc == -1 || !WIFEXITED(build_rc) || WEXITSTATUS(build_rc) != 0) {
        std::error_code ec;
        fs::remove_all(tmp_dir, ec);
        return 1;
    }

    std::string args_suffix;
    for (const std::string& pa : program_args) args_suffix += " " + shell_quote(pa);

    if (profile_mode) {
        std::string run_cmd = shell_quote(actual_bin) + args_suffix;
        int run_rc = std::system(run_cmd.c_str());
        int code = (run_rc != -1 && WIFEXITED(run_rc)) ? WEXITSTATUS(run_rc) : 1;
        std::error_code ec;
        if (fs::exists("gmon.out", ec)) {
            std::cerr << "profile: wrote gmon.out; inspect with: gprof " << shell_quote(actual_bin)
                      << " gmon.out\n";
            std::cerr << "profile: profiling binary kept at " << actual_bin << "\n";
        } else {
            std::cerr << "profile: gmon.out was not produced; removing " << tmp_dir.string() << "\n";
            fs::remove_all(tmp_dir, ec);
        }
        return code;
    }

    if (debugger.empty()) {
        const char* env_dbg = std::getenv("RIME_DEBUGGER");
        if (env_dbg && *env_dbg) debugger = env_dbg;
    }
    if (debugger.empty()) {
        if (tool_available("gdb")) {
            debugger = "gdb";
        } else if (tool_available("lldb")) {
            debugger = "lldb";
        } else {
            std::cerr << "error: no debugger found (install gdb or lldb, or pass --debugger <cmd>)\n";
            std::error_code ec;
            fs::remove_all(tmp_dir, ec);
            return 1;
        }
    }
    const bool is_lldb = fs::path(debugger).filename().string().find("lldb") != std::string::npos;
    std::string debug_cmd = shell_quote(debugger) + (is_lldb ? " -- " : " --args ") +
                             shell_quote(actual_bin) + args_suffix;
    std::cerr << "debug: launching " << debugger << " on " << actual_bin << "\n";
    int debug_rc = std::system(debug_cmd.c_str());
    int code = (debug_rc != -1 && WIFEXITED(debug_rc)) ? WEXITSTATUS(debug_rc) : 1;
    std::error_code ec;
    fs::remove_all(tmp_dir, ec);
    return code;
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        print_usage();
        return 1;
    }

    std::string cmd = argv[1];

    // 'rime emit c|h|asm' aliases the --emit-* flags: drop the two words from argv.
    if (cmd == "emit" && argc >= 3) {
        const char* repl = nullptr;
        if (std::string(argv[2]) == "c") repl = "--emit-c";
        else if (std::string(argv[2]) == "h") repl = "--emit-h";
        else if (std::string(argv[2]) == "asm") repl = "--emit-asm";
        if (!repl) {
            std::cerr << "error: 'rime emit' takes one of: c, h, asm\n";
            return 1;
        }
        for (int i = 3; argv[i] != nullptr; ++i) argv[i - 1] = argv[i];
        argv[argc - 1] = nullptr;
        argv[1] = const_cast<char*>(repl);
        argc -= 1;
        cmd = repl;
    }

    if (cmd == "explain") {
        return rime::cmd_explain(argc >= 3 ? argv[2] : "");
    }
    if (cmd == "--version" || cmd == "version") {
        print_version();
        return 0;
    }
    if (cmd == "--emit-native-runtime") {
        std::cout << rime::native_runtime_c_source(false);
        return 0;
    }
    if (cmd == "doctor" || cmd == "--doctor") {
        return run_doctor();
    }

    // Phase 7 tooling commands
    if (cmd == "lsp") {
        return rime::cmd_lsp();
    }
    if (cmd == "init") {
        std::string dir = (argc >= 3) ? argv[2] : ".";
        return rime::cmd_init(dir);
    }
    if (cmd == "publish") {
        std::string dir = ".";
        std::string registry;
        std::string token;
        for (int i = 2; i < argc; ++i) {
            std::string a = argv[i];
            if (a == "--registry" && i + 1 < argc) {
                registry = argv[++i];
            } else if (a == "--token" && i + 1 < argc) {
                token = argv[++i];
            } else if (!a.empty() && a[0] == '-') {
                std::cerr << "error: unknown publish option '" << a << "'\n";
                return 1;
            } else {
                dir = a;
            }
        }
        return rime::cmd_publish(dir, registry, token);
    }
    if (cmd == "fmt") {
        std::vector<std::string> targets;
        bool check_only = false;
        bool write_in_place = false;
        for (int i = 2; i < argc; ++i) {
            std::string a = argv[i];
            if (a == "--check") check_only = true;
            else if (a == "--write" || a == "-w") write_in_place = true;
            else targets.push_back(a);
        }
        if (targets.empty()) targets.push_back(".");
        return rime::cmd_fmt(targets, check_only, write_in_place);
    }
    if (cmd == "lint") {
        std::vector<std::string> targets;
        for (int i = 2; i < argc; ++i) targets.push_back(argv[i]);
        if (targets.empty()) targets.push_back(".");
        return rime::cmd_lint(targets);
    }
    if (cmd == "doc") {
        std::vector<std::string> targets;
        std::string doc_out;
        for (int i = 2; i < argc; ++i) {
            std::string a = argv[i];
            if (a == "-o" && i + 1 < argc) doc_out = argv[++i];
            else targets.push_back(a);
        }
        if (targets.empty()) targets.push_back(".");
        return rime::cmd_doc(targets, doc_out);
    }
    if (cmd == "test") {
        std::string target = (argc >= 3) ? argv[2] : "tests";
        return rime::cmd_test(target, argv[0]);
    }
    if (cmd == "debug") {
        return run_debug_profile_command(argc, argv, argv[0], false);
    }
    if (cmd == "profile") {
        return run_debug_profile_command(argc, argv, argv[0], true);
    }

    std::string input_path;
    std::string out_path;
    rime::OptProfile profile = rime::OptProfile::Debug;
    bool profile_explicit = false;
    bool debug_info = false;
    bool reproducible = false;
    bool profile_build = false;
    bool show_stats = false;
    bool legacy_c99 = false;
    bool native_backend = false;
    bool native_explicit = false;
    bool no_native = false;
    std::string native_arch;
    std::string native_os;
    bool library_static = false;
    bool library_shared = false;
    std::string scheduler_mode = "pthread";
    unsigned scheduler_workers = 0;
    uint64_t scheduler_seed = 0;
    const char* env_cc = std::getenv("CC");
    std::string cc = (env_cc && *env_cc) ? env_cc : default_c_compiler();
    bool cc_explicit = (env_cc && *env_cc);
    std::vector<std::string> link_libs;

    int arg_start = 2;
    if (argc >= 3 && argv[2][0] != '-') {
        input_path = argv[2];
        arg_start = 3;
    } else if (cmd == "build" || cmd == "run" || cmd == "check") {
        input_path = ".";
        arg_start = 2;
    } else {
        print_usage();
        return 1;
    }

    std::vector<std::string> program_args;
    bool args_separator = false;
    auto parse_u64 = [](const std::string& s, uint64_t& out) -> bool {
        if (s.empty()) return false;
        uint64_t v = 0;
        for (char ch : s) {
            if (ch < '0' || ch > '9') return false;
            uint64_t d = (uint64_t)(ch - '0');
            if (v > (UINT64_MAX - d) / 10) return false;
            v = v * 10 + d;
        }
        out = v;
        return true;
    };
    for (int i = arg_start; i < argc; ++i) {
        std::string a = argv[i];
        if (args_separator) {
            program_args.push_back(a);
            continue;
        }
        if (a == "--") {
            args_separator = true;
        } else if (a == "-o" && i + 1 < argc) {
            out_path = argv[++i];
        } else if (a == "--release") {
            profile = rime::OptProfile::Release;
            profile_explicit = true;
        } else if (a == "--dev") {
            profile = rime::OptProfile::Dev;
            profile_explicit = true;
        } else if (a == "--debug-info") {
            debug_info = true;
        } else if (a == "--reproducible") {
            reproducible = true;
        } else if (a == "--profile") {
            profile_build = true;
        } else if (a == "--stats") {
            show_stats = true;
        } else if (a == "--legacy-c99") {
            legacy_c99 = true;
        } else if (a == "--native") {
            native_backend = true;
            native_explicit = true;
        } else if (a == "--arch" && i + 1 < argc) {
            native_arch = argv[++i];
        } else if ((a == "--os" || a == "--target-os") && i + 1 < argc) {
            native_os = argv[++i];
        } else if (a == "--no-native") {
            no_native = true;
        } else if (a == "--lib") {
            library_static = true;
        } else if (a == "--shared") {
            library_shared = true;
        } else if (a == "--cc" && i + 1 < argc) {
            cc = argv[++i];
            cc_explicit = true;
        } else if (a == "--link" && i + 1 < argc) {
            link_libs.push_back(argv[++i]);
        } else if (a.rfind("--scheduler=", 0) == 0) {
            scheduler_mode = a.substr(std::string("--scheduler=").size());
        } else if (a.rfind("--workers=", 0) == 0) {
            uint64_t v = 0;
            if (!parse_u64(a.substr(std::string("--workers=").size()), v) || v == 0 || v > 256) {
                std::cerr << "error: --workers must be an integer between 1 and 256\n";
                return 1;
            }
            scheduler_workers = (unsigned)v;
        } else if (a.rfind("--scheduler-seed=", 0) == 0) {
            if (!parse_u64(a.substr(std::string("--scheduler-seed=").size()), scheduler_seed)) {
                std::cerr << "error: --scheduler-seed must be an unsigned 64-bit integer\n";
                return 1;
            }
        } else {
            std::cerr << "error: unknown option '" << a << "'\n";
            return 1;
        }
    }

    if (library_static && library_shared) {
        std::cerr << "error: --lib and --shared are mutually exclusive\n";
        return 1;
    }
    if (!program_args.empty() && cmd != "run") {
        std::cerr << "error: program arguments after '--' require 'rime run'\n";
        return 1;
    }
    std::string program_args_suffix;
    for (const auto& pa : program_args) program_args_suffix += " " + shell_quote(pa);
    auto run_binary = [&](const std::string& bin) -> int {
        int run_rc = std::system((shell_quote(bin) + program_args_suffix).c_str());
        if (run_rc == -1) return 1;
        return WIFEXITED(run_rc) ? WEXITSTATUS(run_rc) : 1;
    };
    rime::NativeTargetOS host_os = rime::host_native_target_os();
    rime::NativeTargetOS target_os = host_os;
    if (!native_os.empty() && !rime::parse_native_target_os(native_os, target_os)) {
        std::cerr << "error: unknown --os '" << native_os
                  << "' (supported: linux, macos, windows)\n";
        return 1;
    }
    if (scheduler_mode != "pthread" && scheduler_mode != "coop" && scheduler_mode != "workers") {
        std::cerr << "error: unknown --scheduler '" << scheduler_mode
                  << "' (supported: pthread, coop, workers)\n";
        return 1;
    }
    const bool custom_scheduler = scheduler_mode != "pthread";
    if (scheduler_workers != 0 && scheduler_mode != "workers") {
        std::cerr << "error: --workers requires --scheduler=workers\n";
        return 1;
    }
    if (custom_scheduler && (legacy_c99 || library_static || library_shared || cmd == "--emit-asm")) {
        std::cerr << "error: --scheduler=" << scheduler_mode
                  << " is not yet supported with --emit-asm, --legacy-c99, --lib or --shared\n";
        return 1;
    }
    if ((library_static || library_shared) && cmd != "build" && cmd != "--emit-c") {
        std::cerr << "error: --lib/--shared require 'rime build' or 'rime --emit-c'\n";
        return 1;
    }
    if (native_backend && (legacy_c99 || library_static || library_shared)) {
        std::cerr << "error: --native cannot be combined with --legacy-c99, --lib or --shared\n";
        return 1;
    }
    if (native_backend && cmd != "build" && cmd != "run" && cmd != "--emit-asm") {
        std::cerr << "error: --native is only valid with build, run or --emit-asm\n";
        return 1;
    }
    if (!native_arch.empty() && native_arch != "x86_64" && native_arch != "aarch64") {
        std::cerr << "error: unknown --arch '" << native_arch << "' (supported: x86_64, aarch64)\n";
        return 1;
    }
    if (!native_arch.empty() && !native_backend && cmd != "--emit-asm") {
        std::cerr << "error: --arch requires --native or --emit-asm\n";
        return 1;
    }
    if (native_explicit && native_arch.empty() &&
        !kNativeX86_64Supported && !kNativeAArch64Supported) {
        std::cerr << "error: --native is only supported on Linux, macOS, and Windows hosts; use the portable C99 backend\n";
        return 1;
    }
    if (native_explicit && !native_arch.empty() && !kHostLinux && !kHostApple &&
        !(kHostWindows && (native_arch == "x86_64" || native_arch == "aarch64"))) {
        std::cerr << "error: --native cross-architecture assembly output requires a Linux, macOS, or Windows host; use the portable C99 backend\n";
        return 1;
    }
    bool use_aarch64_native = false;
    if (native_arch == "aarch64") {
        use_aarch64_native = true;
    } else if (native_arch == "x86_64") {
        use_aarch64_native = false;
    } else if ((native_backend || cmd == "--emit-asm") &&
               !kNativeX86_64Supported && kNativeAArch64Supported) {
        use_aarch64_native = true;
    }

    // Resolve rime.toml manifest when given a directory or manifest path
    rime::Manifest manifest;
    std::string merr;
    if (!rime::load_manifest(input_path, manifest, merr)) {
        std::cerr << "error: " << merr << "\n";
        return 1;
    }
    std::string cache_bin;
    std::string cache_hash_file;
    std::string cache_dir;
    if (manifest.found) {
        fs::path mdir(manifest.dir);
        input_path = (mdir / manifest.entry).string();
        if (!profile_explicit) {
            if (manifest.profile == "release") profile = rime::OptProfile::Release;
            else if (manifest.profile == "dev") profile = rime::OptProfile::Dev;
        }
        fs::path target_dir = mdir / "target";
        cache_bin = (target_dir / manifest.name).string();
        cache_hash_file = (target_dir / (manifest.name + ".hash")).string();
        cache_dir = (target_dir / (manifest.name + ".objs")).string();
        if (out_path.empty()) out_path = cache_bin;
    } else if (out_path.empty()) {
        if (library_static) out_path = "librime.a";
        else if (library_shared) out_path = "librime.so";
        else out_path = "a.out";
    }
    if ((cmd == "build" || cmd == "run") && !library_static && !library_shared) {
        out_path = executable_path(out_path);
    }

    // Debug and Release builds on supported hosts use the native backend by
    // default; it falls back to C99 automatically for constructs it does not
    // support yet. Other hosts use the portable C99 backend by default. An
    // explicit --cc/CC selects the portable C99 path, --no-native selects it
    // for a single build, --legacy-c99 forces C99, and custom schedulers or
    // library builds use the C99 runtime.
    if ((kNativeX86_64Supported || kNativeAArch64Supported) &&
        !native_backend && !no_native && !legacy_c99 &&
        !library_static && !library_shared && !cc_explicit &&
        (cmd == "build" || cmd == "run")) {
        native_backend = true;
    }
    if (native_backend && native_arch.empty() &&
        !kNativeX86_64Supported && kNativeAArch64Supported) {
        use_aarch64_native = true;
    }
    if (target_os != host_os && cmd != "--emit-asm" &&
        (native_backend || native_explicit)) {
        std::cerr << "error: cross-OS native builds require --emit-asm; use the portable C99 backend\n";
        return 1;
    }

    std::string text;
    if (!read_file(input_path, text)) {
        std::cerr << "error: could not open '" << input_path << "'\n";
        return 1;
    }

    using Clock = std::chrono::steady_clock;
    auto t0 = Clock::now();
    rime::SourceFile src(input_path, std::move(text));
    rime::Diagnostics diags;
    rime::Lexer lexer(src, diags);
    auto tokens = lexer.tokenize();
    auto t1 = Clock::now();

    if (cmd == "--tokens") {
        for (const auto& t : tokens) {
            auto lc = src.locate(t.span.start);
            std::cout << lc.line << ":" << lc.col << " " << rime::token_kind_name(t.kind)
                      << " '" << src.slice(t.span) << "'\n";
        }
        return diags.has_errors() ? 1 : 0;
    }

    if (cmd == "--ast") {
        rime::Parser parser(src, tokens, diags);
        rime::AstArena ast = parser.parse();
        std::cout << rime::dump_ast(ast, src);
        if (diags.has_errors()) {
            std::cerr << diags.render(src);
            return 1;
        }
        return 0;
    }

    // Load the main file plus every `use`d module into one AST arena.
    const std::string main_source_key = src.text;
    rime::AstArena ast;
    std::vector<std::string> module_files;
    std::vector<rime::ModuleDependency> module_deps;
    for (const auto& dep : manifest.dependencies) {
        module_deps.push_back(rime::ModuleDependency{dep.name, dep.path, dep.entry});
    }
    if (!rime::load_program(input_path, src, ast, diags, &module_files, module_deps)) {
        if (diags.has_errors()) std::cerr << diags.render(src);
        return 1;
    }
    auto t2 = Clock::now();

    // Content-hashed build cache (includes imported modules). Manifest
    // projects keep a local target/<name>.hash fast path; ordinary builds
    // also share one content-addressed binary cache across projects
    // (RIME_CACHE_DIR or $XDG_CACHE_HOME/rime or ~/.cache/rime) with a hard
    // size limit (RIME_CACHE_LIMIT_MB, default 200 MB) and LRU cleanup.
    std::string build_hash;
    std::string shared_dir;
    if ((cmd == "build" || cmd == "run") && !legacy_c99 &&
        !library_static && !library_shared) {
        std::string key = main_source_key + "|p=" + std::to_string(static_cast<int>(profile)) + "|cc=" + cc +
                            "|native=" + std::string(native_backend ? "1" : "0") +
                            "|arch=" + std::string(use_aarch64_native ? "aarch64" : "x86_64") +
                            "|dbg=" + std::string(debug_info ? "1" : "0") +
                            "|repro=" + std::string(reproducible ? "1" : "0") +
                            "|prof=" + std::string(profile_build ? "1" : "0") +
                            "|sched=" + scheduler_mode + ":" + std::to_string(scheduler_workers) +
                            ":" + std::to_string(scheduler_seed) +
                            "|v=" + kCacheKeyVersion + "|exe=" + compiler_fingerprint(argv[0]);
        for (const std::string& lib : link_libs) key += "|l=" + lib;
        for (const auto& dep : manifest.dependencies) {
            key += "|dep=" + dep.name + ":" + dep.path + ":" + dep.entry + ":" + dep.version +
                   ":" + dep.constraint + ":" + dep.source + ":" + dep.checksum;
        }
        for (const std::string& mf : module_files) {
            std::string mtext;
            if (read_file(mf, mtext)) key += "|m=" + mtext;
        }
        build_hash = rime::hash_hex(rime::hash_bytes(key));
        if (manifest.found) {
            std::string cached_hash;
            if (fs::exists(out_path) && read_file(cache_hash_file, cached_hash) && cached_hash == build_hash) {
                if (show_stats) std::cerr << "cache: hit (" << build_hash << ")\n";
                if (cmd == "run") {
                    return run_binary(out_path);
                }
                return 0;
            }
        }
        // Shared cache is skipped under --stats so measurements always compile.
        if (!show_stats) {
            shared_dir = shared_cache_dir();
            if (!shared_dir.empty()) {
                const std::string entry = (fs::path(shared_dir) / "bin" / build_hash).string();
                std::error_code ec;
                if (fs::is_regular_file(entry, ec)) {
                    if (cmd == "run" && !manifest.found) {
                        fs::last_write_time(entry, fs::file_time_type::clock::now(), ec);
                        return run_binary(entry);
                    }
                    if (shared_cache_fetch(shared_dir, build_hash, out_path)) {
                        if (manifest.found) {
                            fs::path hpath(cache_hash_file);
                            if (hpath.has_parent_path()) {
                                std::error_code ec2;
                                fs::create_directories(hpath.parent_path(), ec2);
                            }
                            write_file(cache_hash_file, build_hash);
                        }
                        if (cmd == "run") {
                            return run_binary(out_path);
                        }
                        return 0;
                    }
                }
            }
        }
    }

    if (diags.has_errors()) {
        std::cerr << diags.render(src);
        return 1;
    }

    rime::Resolver resolver(src, ast, diags);
    rime::SemanticInfo sem = resolver.analyze();
    auto t3 = Clock::now();

    if (diags.has_errors()) {
        std::cerr << diags.render(src);
        return 1;
    }

    rime::OwnershipAnalyzer ownership(src, ast, sem, diags);
    ownership.analyze();
    auto t4 = Clock::now();

    if (diags.has_errors()) {
        std::cerr << diags.render(src);
        return 1;
    }

    if (cmd == "--emit-h") {
        std::string header = generate_c_header(sem);
        if (!write_file(out_path, header)) {
            std::cerr << "error: could not write header '" << out_path << "'\n";
            return 1;
        }
        return 0;
    }

    if (cmd == "check") {
        if (show_stats) {
            struct rusage ru {};
            getrusage(RUSAGE_SELF, &ru);
            std::cerr << std::fixed << std::setprecision(2)
                      << "stats: lex=" << ms_since(t0, t1) << "ms"
                      << " parse=" << ms_since(t1, t2) << "ms"
                      << " resolve=" << ms_since(t2, t3) << "ms"
                      << " own=" << ms_since(t3, t4) << "ms"
                      << " rss=" << ru.ru_maxrss << "KB\n";
        }
        return 0;
    }

    // Phase 5: AST -> MIR -> Verify -> Optimize
    rime::MirProgram mir = rime::lower_to_mir(src, ast, sem);
    mir.debug_info = debug_info;
    if (reproducible) {
        mir.source_path = fs::path(mir.source_path).filename().string();
    }
    auto t5 = Clock::now();

    std::string mir_err;
    if (!rime::verify_mir(mir, sem, mir_err)) {
        std::cerr << "internal compiler error: " << mir_err << "\n";
        return 1;
    }

    if (cmd == "--mir-raw") {
        std::cout << rime::dump_mir(mir, sem);
        return 0;
    }

    rime::MirOptStats mstats = rime::optimize_mir(mir, sem, profile);
    auto t6 = Clock::now();

    if (!rime::verify_mir(mir, sem, mir_err)) {
        std::cerr << "internal compiler error (post-opt): " << mir_err << "\n";
        return 1;
    }

    if (cmd == "--mir") {
        std::cout << rime::dump_mir(mir, sem);
        if (show_stats) {
            std::cerr << "mir: blocks " << mstats.blocks_before << "->" << mstats.blocks_after
                      << " stmts " << mstats.stmts_before << "->" << mstats.stmts_after
                      << " folds=" << mstats.const_folds
                      << " branch_folds=" << mstats.branches_folded
                      << " copies=" << mstats.copies_propagated
                      << " dead=" << mstats.dead_assigns_removed
                      << " pruned_bb=" << mstats.blocks_pruned << "\n";
        }
        return 0;
    }

    const bool emit_asm = (cmd == "--emit-asm");
    if (custom_scheduler && native_backend && rime::mir_program_uses_blocking_io(mir)) {
        if (native_explicit) {
            std::cerr << "note: --scheduler=" << scheduler_mode
                      << " with blocking I/O uses the portable C99 runtime; --native codegen is disabled\n";
        }
        native_backend = false;
    }
    // Manifest builds can be compiled function-by-function so unchanged functions
    // reuse cached object files (link-only incremental rebuilds). Opt-in via
    // RIME_FN_CACHE=1: measured on this host it does not yet pay off for small
    // programs (per-unit compiler startup and link time dominate) and cold builds
    // are much slower; see BENCHMARKS.md.
    const char* fn_cache_env = std::getenv("RIME_FN_CACHE");
    const bool fn_cache_on = fn_cache_env && std::string(fn_cache_env) == "1";
    const bool use_split = manifest.found && !legacy_c99 && !native_backend && !library_static &&
                             !library_shared && (cmd == "build" || cmd == "run") && !emit_asm &&
                             !custom_scheduler && fn_cache_on;
    rime::CodegenOutput cg;
    rime::MirC99Split split;
    bool gen_native = native_backend;
    auto apply_native_scheduler = [&](auto& backend) {
        if (scheduler_mode == "coop") backend.scheduler_mode = rime::SchedulerMode::Cooperative;
        else if (scheduler_mode == "workers") backend.scheduler_mode = rime::SchedulerMode::Workers;
        backend.scheduler_workers = scheduler_workers;
        backend.scheduler_seed = scheduler_seed;
    };
    if (emit_asm) {
        if (use_aarch64_native) {
            rime::AArch64Backend backend;
            apply_native_scheduler(backend);
            cg = backend.emit_mir_for_target(mir, sem, profile, target_os);
        } else {
            rime::X86_64Backend backend;
            apply_native_scheduler(backend);
            cg = backend.emit_mir_for_target(mir, sem, profile, target_os);
        }
    } else if (native_backend) {
        if (use_aarch64_native) {
            rime::AArch64Backend backend;
            apply_native_scheduler(backend);
            cg = backend.emit_mir_for_target(mir, sem, profile, target_os);
        } else {
            rime::X86_64Backend backend;
            apply_native_scheduler(backend);
            cg = backend.emit_mir_for_target(mir, sem, profile, target_os);
        }
        if (!cg.ok) {
            // Automatic fallback: the native backend covers a subset of the
            // language, so unsupported constructs fall back to the C backend.
            if (native_explicit) {
                std::cerr << "note: native backend declined (" << cg.error
                          << "); falling back to C99 backend\n";
            }
            rime::MirC99Backend fallback;
            if (scheduler_mode == "coop") fallback.scheduler_mode = rime::SchedulerMode::Cooperative;
            else if (scheduler_mode == "workers") fallback.scheduler_mode = rime::SchedulerMode::Workers;
            fallback.scheduler_workers = scheduler_workers;
            fallback.scheduler_seed = scheduler_seed;
            cg = fallback.emit_mir(mir, sem, profile);
            gen_native = false;
        }
    } else if (legacy_c99) {
        rime::C99Backend backend;
        backend.library_mode = library_static || library_shared;
        cg = backend.emit(src, ast, sem, profile);
    } else {
        rime::MirC99Backend backend;
        backend.library_mode = library_static || library_shared;
        if (scheduler_mode == "coop") backend.scheduler_mode = rime::SchedulerMode::Cooperative;
        else if (scheduler_mode == "workers") backend.scheduler_mode = rime::SchedulerMode::Workers;
        backend.scheduler_workers = scheduler_workers;
        backend.scheduler_seed = scheduler_seed;
        if (use_split) {
            split = backend.emit_split(mir, sem);
            cg.ok = true;
        } else {
            cg = backend.emit_mir(mir, sem, profile);
        }
    }
    auto t7 = Clock::now();

    if (!cg.ok) {
        std::cerr << "codegen error: " << cg.error << "\n";
        return 1;
    }

    if (cmd == "--emit-c" || emit_asm) {
        std::cout << cg.source;
        return 0;
    }

    if (cmd != "build" && cmd != "run") {
        print_usage();
        return 1;
    }

    // Private per-process work directory (mode 0700) so no other user can
    // pre-create or swap the intermediate C file / run binary via predictable names.
    fs::path tmp_dir = fs::temp_directory_path();
    std::string work_tmpl = (tmp_dir / "rime_work_XXXXXX").string();
    std::vector<char> work_buf(work_tmpl.begin(), work_tmpl.end());
    work_buf.push_back('\0');
    if (mkdtemp(work_buf.data()) == nullptr) {
        std::cerr << "error: could not create a private temporary directory\n";
        return 1;
    }
    fs::path work_dir(work_buf.data());
    fs::path c_path = work_dir / (gen_native ? "out.s" : "out.c");
    fs::path native_rt_path = work_dir / "native_runtime.c";
    fs::path bin_path = (cmd == "run" && !manifest.found) ? (work_dir / "rime_bin") : fs::path(out_path);
    if (bin_path.has_parent_path()) {
        std::error_code ec;
        fs::create_directories(bin_path.parent_path(), ec);
    }

    if (!write_file(c_path.string(), cg.source)) {
        std::cerr << "error: failed to write intermediate file\n";
        return 1;
    }
    if (gen_native && !write_file(native_rt_path.string(), rime::native_runtime_c_source(custom_scheduler))) {
        std::cerr << "error: failed to write native runtime file\n";
        return 1;
    }

    std::string opt_flag = "-O0 -g";
    if (profile == rime::OptProfile::Dev) opt_flag = "-O1 -g";
    else if (profile == rime::OptProfile::Release) opt_flag = debug_info ? "-O3 -g" : "-O3";
    std::string repro_flag;
    if (reproducible) {
        std::error_code rec;
        fs::path cwd = fs::current_path(rec);
        if (!rec) repro_flag = " -fdebug-prefix-map=" + shell_quote(cwd.string()) + "=. " +
                               "-fdebug-prefix-map=" + shell_quote(work_dir.string()) + "=. ";
    }
    std::string prof_flag = profile_build ? " -pg " : "";
    opt_flag += prof_flag;

    std::string pthread_flag = (sem.uses_concurrency || custom_scheduler || gen_native) ? " -pthread" : "";
    std::string tls_include_flag;
    std::string link_flags;
    for (const auto& lib : link_libs) link_flags += " -l" + shell_quote(lib);
    if (mir.uses_tls) {
        if (target_os == rime::NativeTargetOS::MacOS) {
            const char* openssl_dirs[] = {
                "/opt/homebrew/opt/openssl@3/lib",
                "/usr/local/opt/openssl@3/lib",
                "/opt/homebrew/lib",
                "/usr/local/lib",
            };
            for (const char* d : openssl_dirs) {
                std::error_code ec;
                if (fs::exists(fs::path(d) / "libssl.dylib", ec) ||
                    fs::exists(fs::path(d) / "libssl.a", ec)) {
                    link_flags += " -L" + shell_quote(d);
                    fs::path inc = fs::path(d).parent_path() / "include";
                    if (fs::exists(inc / "openssl" / "ssl.h", ec)) {
                        tls_include_flag = " -I" + shell_quote(inc.string());
                    }
                    break;
                }
            }
        }
        link_flags += " -lssl -lcrypto";
    }
    link_flags += " -lm";

    int rc = 0;
    if (library_static) {
        fs::path obj_path = work_dir / "out.o";
        std::string cc_cmd = shell_quote(cc) + " -std=c99 -w " + opt_flag + repro_flag + tls_include_flag +
                             " -fPIC -c " + shell_quote(c_path.string()) + " -o " +
                             shell_quote(obj_path.string());
        rc = std::system(cc_cmd.c_str());
        if (rc == 0) {
            std::string ar_cmd = "ar rcs " + shell_quote(bin_path.string()) + " " +
                                  shell_quote(obj_path.string());
            rc = std::system(ar_cmd.c_str());
        }
        fs::remove(obj_path);
    } else if (library_shared) {
        std::string cc_cmd = shell_quote(cc) + " -std=c99 -w " + opt_flag + repro_flag + tls_include_flag +
                             " -fPIC -shared " + shell_quote(c_path.string()) + " -o " +
                             shell_quote(bin_path.string()) + pthread_flag + link_flags;
        rc = std::system(cc_cmd.c_str());
    } else if (use_split && !split.units.empty()) {
        std::error_code ec;
        fs::create_directories(cache_dir, ec);
        const std::string unit_key = "|cc=" + cc + "|opt=" + opt_flag + "|pthread=" + pthread_flag;
        std::vector<std::string> objs;
        int hits = 0;
        int misses = 0;
        for (size_t i = 0; i < split.units.size(); ++i) {
            const std::string& unit_src = split.units[i].source;
            std::string unit_hash = rime::hash_hex(rime::hash_bytes(unit_src + unit_key));
            fs::path obj_path = fs::path(cache_dir) / (unit_hash + ".o");
            objs.push_back(obj_path.string());
            if (fs::exists(obj_path)) {
                ++hits;
                continue;
            }
            ++misses;
            fs::path unit_c = work_dir / ("unit_" + std::to_string(i) + ".c");
            if (!write_file(unit_c.string(), unit_src)) {
                std::cerr << "error: failed to write intermediate C file\n";
                rc = 1;
                break;
            }
            std::string cc_cmd = shell_quote(cc) + " -std=c99 -w " + opt_flag + repro_flag + tls_include_flag +
                                  " -c " + shell_quote(unit_c.string()) + " -o " +
                                  shell_quote(obj_path.string());
            rc = std::system(cc_cmd.c_str());
            if (rc != 0) break;
        }
        if (rc == 0) {
            std::string link_cmd = shell_quote(cc) + " " + opt_flag + " -o " +
                                    shell_quote(bin_path.string());
            for (const auto& o : objs) link_cmd += " " + shell_quote(o);
            link_cmd += pthread_flag + link_flags;
            rc = std::system(link_cmd.c_str());
        }
        if (rc == 0) {
            for (const auto& entry : fs::directory_iterator(cache_dir, ec)) {
                if (entry.path().extension() != ".o") continue;
                bool used = false;
                for (const auto& o : objs) {
                    if (entry.path().string() == o) { used = true; break; }
                }
                if (!used) fs::remove(entry.path(), ec);
            }
        }
        if (show_stats) {
            std::cerr << "cache: functions " << hits << " hit, " << misses << " miss\n";
        }
    } else if (gen_native) {
        // The native backend already emitted assembly; assemble and link with
        // the per-thread I/O runtime.
        if (reproducible) {
            fs::path obj_path = work_dir / "out.o";
            fs::path rt_obj_path = work_dir / "native_runtime.o";
            std::string asm_cmd = shell_quote(cc) + " " + repro_flag + prof_flag +
                                   (debug_info ? "-g " : "") +
                                   "-c " + shell_quote(c_path.string()) + " -o " +
                                   shell_quote(obj_path.string());
            rc = std::system(asm_cmd.c_str());
            if (rc == 0) {
                std::string rt_cmd = shell_quote(cc) + " " + repro_flag + prof_flag +
                                      (debug_info ? "-g " : "") +
                                      "-c " + shell_quote(native_rt_path.string()) + " -o " +
                                      shell_quote(rt_obj_path.string());
                rc = std::system(rt_cmd.c_str());
            }
            if (rc == 0) {
                std::string link_cmd = shell_quote(cc) + " " + repro_flag + prof_flag +
                                        (debug_info ? "-g " : "") + "-o " +
                                        shell_quote(bin_path.string()) + " " +
                                        shell_quote(obj_path.string()) + " " +
                                        shell_quote(rt_obj_path.string()) + pthread_flag + link_flags;
                rc = std::system(link_cmd.c_str());
            }
            std::error_code oec;
            fs::remove(obj_path, oec);
            fs::remove(rt_obj_path, oec);
        } else {
            std::string cc_cmd = shell_quote(cc) + " " + repro_flag + prof_flag + (debug_info ? "-g " : "") +
                                  shell_quote(c_path.string()) + " " +
                                  shell_quote(native_rt_path.string()) + " -o " +
                                  shell_quote(bin_path.string()) + pthread_flag + link_flags;
            rc = std::system(cc_cmd.c_str());
        }
    } else {
        std::string cc_cmd = shell_quote(cc) + " -std=c99 -w " + opt_flag + repro_flag + tls_include_flag + " " +
                             shell_quote(c_path.string()) + " -o " + shell_quote(bin_path.string()) +
                             pthread_flag + link_flags;
        rc = std::system(cc_cmd.c_str());
    }
    auto t8 = Clock::now();
    fs::remove(c_path);
    if (rc != 0) {
        std::cerr << "error: " << (gen_native ? "native backend" : "C99 backend")
                  << " compilation failed\n";
        return 1;
    }

    if (!build_hash.empty() && !library_static && !library_shared && !legacy_c99) {
        if (shared_dir.empty()) shared_dir = shared_cache_dir();
        shared_cache_store(shared_dir, build_hash, bin_path.string());
    }

    if (manifest.found && !build_hash.empty() && !legacy_c99) {
        fs::path hpath(cache_hash_file);
        if (hpath.has_parent_path()) {
            std::error_code ec;
            fs::create_directories(hpath.parent_path(), ec);
        }
        write_file(cache_hash_file, build_hash);
    }

    if (show_stats) {
        struct rusage ru {};
        getrusage(RUSAGE_SELF, &ru);
        std::cerr << std::fixed << std::setprecision(2)
                  << "stats: lex=" << ms_since(t0, t1) << "ms"
                  << " parse=" << ms_since(t1, t2) << "ms"
                  << " resolve=" << ms_since(t2, t3) << "ms"
                  << " own=" << ms_since(t3, t4) << "ms"
                  << " mir_lower=" << ms_since(t4, t5) << "ms"
                  << " mir_opt=" << ms_since(t5, t6) << "ms"
                  << " codegen=" << ms_since(t6, t7) << "ms"
                  << " cc=" << ms_since(t7, t8) << "ms"
                  << " rss=" << ru.ru_maxrss << "KB\n"
                  << "mir: blocks " << mstats.blocks_before << "->" << mstats.blocks_after
                  << " stmts " << mstats.stmts_before << "->" << mstats.stmts_after
                  << " folds=" << mstats.const_folds
                  << " branch_folds=" << mstats.branches_folded
                  << " copies=" << mstats.copies_propagated
                  << " dead=" << mstats.dead_assigns_removed
                  << " pruned_bb=" << mstats.blocks_pruned << "\n";
    }

    if (cmd == "run") {
        int rc = run_binary(bin_path.string());
        if (!manifest.found) fs::remove_all(work_dir);
        return rc;
    }

    fs::remove_all(work_dir);
    return 0;
}
