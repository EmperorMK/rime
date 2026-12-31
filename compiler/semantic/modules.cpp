#include "compiler/semantic/modules.hpp"

#include "compiler/lexer/lexer.hpp"
#include "compiler/parser/parser.hpp"

#include <filesystem>
#include <functional>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

namespace rime {
namespace {

namespace fs = std::filesystem;

bool read_all(const std::string& path, std::string& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    out = ss.str();
    return true;
}

std::string canonical_path(const std::string& path) {
    std::error_code ec;
    fs::path canon = fs::weakly_canonical(fs::path(path), ec);
    return ec ? path : canon.string();
}

struct UseSpec {
    std::string path;                // dotted module path, e.g. "std.io"
    std::vector<std::string> names;  // selected names; empty means import all
    Span span;                       // span of the `use` keyword in the scanned text
};

// Lightweight token scan for top-level `use` declarations (no AST needed).
std::vector<UseSpec> scan_uses(const std::string& file_text) {
    std::vector<UseSpec> out;
    SourceFile sf("<scan>", file_text);
    Diagnostics scratch;
    Lexer lexer(sf, scratch);
    auto tokens = lexer.tokenize();
    size_t i = 0;
    int depth = 0;
    while (i < tokens.size()) {
        const Token& t = tokens[i];
        if (t.kind == TokenKind::LBrace) {
            ++depth;
            ++i;
            continue;
        }
        if (t.kind == TokenKind::RBrace) {
            if (depth > 0) --depth;
            ++i;
            continue;
        }
        if (t.kind != TokenKind::KwUse || depth != 0) {
            ++i;
            continue;
        }
        size_t j = i + 1;
        if (j >= tokens.size() || tokens[j].kind != TokenKind::Ident) {
            ++i;
            continue;
        }
        UseSpec us;
        us.span = t.span;
        us.path = std::string(sf.slice(tokens[j].span));
        ++j;
        while (j < tokens.size() && tokens[j].kind == TokenKind::Dot) {
            ++j;
            if (j >= tokens.size()) break;
            if (tokens[j].kind == TokenKind::LBrace) {
                ++j;
                while (j < tokens.size() && tokens[j].kind != TokenKind::RBrace) {
                    if (tokens[j].kind == TokenKind::Ident) {
                        us.names.emplace_back(sf.slice(tokens[j].span));
                    }
                    ++j;
                }
                if (j < tokens.size() && tokens[j].kind == TokenKind::RBrace) ++j;
                break;
            }
            if (tokens[j].kind != TokenKind::Ident) break;
            us.path += ".";
            us.path += sf.slice(tokens[j].span);
            ++j;
        }
        out.push_back(std::move(us));
        i = j;
    }
    return out;
}

struct ModuleEntry {
    std::string name;        // dotted module name
    std::string path;        // canonical file path
    uint32_t start = 0;      // offset range in the combined source text
    uint32_t end = 0;
    uint32_t text_start = 0; // offset where the module's own text begins in combined
};

// A package is the directory that holds a group of modules. `use a.b` resolves
// to <root>/a/b.rime, so modules `a.b` and `a.c` (both in <root>/a) are in the
// same package, while `a.b` and `d.e` are not. The main file counts as a module
// of its own directory. This matches the existing layout: stdlib/std/*.rime is
// one package, stdlib/alloc/*.rime another. Two modules are in the same package
// iff the directories of their resolved source files are equal.
std::string package_dir(const std::string& file) {
    std::error_code ec;
    fs::path parent = fs::path(file).parent_path();
    if (parent.empty()) parent = ".";
    fs::path canon = fs::weakly_canonical(parent, ec);
    return ec ? parent.string() : canon.string();
}

} // namespace

std::string resolve_module_file(const std::string& from_file, std::string_view module_path,
                                 const std::vector<ModuleDependency>& dependencies) {
    std::vector<std::string> segs;
    size_t start = 0;
    while (start <= module_path.size()) {
        size_t dot = module_path.find('.', start);
        if (dot == std::string_view::npos) dot = module_path.size();
        segs.emplace_back(module_path.substr(start, dot - start));
        if (dot == module_path.size()) break;
        start = dot + 1;
    }
    if (segs.empty()) return {};

    std::error_code ec;
    // A path dependency owns its top-level module prefix.
    for (const auto& dep : dependencies) {
        if (dep.name != segs[0]) continue;
        fs::path dep_dir(dep.dir);
        std::vector<fs::path> candidates;
        if (segs.size() == 1) {
            if (!dep.entry.empty()) candidates.push_back(dep_dir / dep.entry);
            candidates.push_back(dep_dir / "src" / "main.rime");
            candidates.push_back(dep_dir / (dep.name + ".rime"));
        } else {
            fs::path rel;
            for (size_t i = 1; i < segs.size(); ++i) {
                if (segs[i].empty()) return {};
                rel /= segs[i];
            }
            rel += ".rime";
            candidates.push_back(dep_dir / rel);
            candidates.push_back(dep_dir / "src" / rel);
            candidates.push_back(dep_dir / "stdlib" / rel);
        }
        for (const auto& candidate : candidates) {
            if (fs::is_regular_file(candidate, ec)) {
                return canonical_path(candidate.string());
            }
        }
        return {};
    }

    fs::path rel;
    for (const auto& seg : segs) {
        if (seg.empty()) return {};
        rel /= seg;
    }
    rel += ".rime";

    fs::path abs = fs::absolute(fs::path(from_file), ec);
    fs::path dir_start = abs.parent_path();
    std::vector<fs::path> roots;
    for (fs::path dir = dir_start; !dir.empty(); dir = dir.parent_path()) {
        roots.push_back(dir);
        if (dir == dir.root_path()) break;
    }
    fs::path cwd = fs::current_path(ec);
    if (!ec) roots.push_back(cwd);

    for (const auto& dir : roots) {
        const fs::path candidates[2] = {dir / rel, dir / "stdlib" / rel};
        for (const auto& candidate : candidates) {
            if (fs::is_regular_file(candidate, ec)) {
                return canonical_path(candidate.string());
            }
        }
    }
    return {};
}

bool load_program(const std::string& path, SourceFile& main_src, AstArena& ast,
                   Diagnostics& diags, std::vector<std::string>* module_files,
                   const std::vector<ModuleDependency>& dependencies,
                   const std::map<std::string, std::string>* virtual_files) {
    auto read_source = [&](const std::string& file_path, std::string& out) -> bool {
        if (virtual_files) {
            const std::string canon = canonical_path(file_path);
            auto it = virtual_files->find(canon);
            if (it != virtual_files->end()) {
                out = it->second;
                return true;
            }
        }
        return read_all(file_path, out);
    };
    std::string main_text;
    if (!read_source(path, main_text)) {
        diags.error("E0600", "could not open '" + path + "'", {0, 0});
        return false;
    }

    // Combined source: the main file first (its offsets and line numbers stay exact),
    // then each imported module file after a marker comment.
    std::string combined = main_text;
    if (!combined.empty() && combined.back() != '\n') combined.push_back('\n');

    std::vector<ModuleEntry> mods;
    std::map<std::string, size_t> by_path; // canonical file path -> index in mods

    // Circular imports are banned: track the active import chain (canonical
    // path + display name) and report a clear diagnostic instead of silently
    // duplicating modules or producing confusing duplicate-definition errors.
    const std::string main_canon = canonical_path(path);
    std::vector<std::pair<std::string, std::string>> active;
    active.push_back({main_canon, fs::path(main_canon).filename().string()});
    bool cycle_found = false;

    std::function<void(const std::string&, const std::string&, uint32_t)> discover =
        [&](const std::string& from_file, const std::string& text, uint32_t base) {
            for (const UseSpec& us : scan_uses(text)) {
                std::string found = resolve_module_file(from_file, us.path, dependencies);
                if (found.empty()) continue;
                bool is_active = false;
                for (const auto& entry : active) {
                    if (entry.first == found) { is_active = true; break; }
                }
                if (is_active) {
                    std::string chain;
                    for (const auto& entry : active) chain += entry.second + " -> ";
                    chain += us.path;
                    diags.error("E0602", "circular import: " + chain,
                                {base + us.span.start, base + us.span.end});
                    cycle_found = true;
                    return;
                }
                if (by_path.count(found)) continue;
                std::string mtext;
                if (!read_source(found, mtext)) continue;
                ModuleEntry e;
                e.name = us.path;
                e.path = found;
                e.start = static_cast<uint32_t>(combined.size());
                combined += "// === module " + us.path + " (" + found + ") ===\n";
                e.text_start = static_cast<uint32_t>(combined.size());
                combined += mtext;
                if (!combined.empty() && combined.back() != '\n') combined.push_back('\n');
                e.end = static_cast<uint32_t>(combined.size());
                by_path[found] = mods.size();
                mods.push_back(std::move(e));
                active.push_back({found, us.path});
                discover(found, mtext, mods.back().text_start);
                active.pop_back();
            }
        };
    discover(main_canon, main_text, 0);
    if (cycle_found) return false;

    main_src = SourceFile(path, std::move(combined));
    Lexer lexer(main_src, diags);
    auto tokens = lexer.tokenize();
    if (diags.has_errors()) return false;
    Parser parser(main_src, tokens, diags);
    ast = parser.parse();
    if (diags.has_errors()) return false;

    const Node& prog = ast.nodes[ast.root];
    ast.module_names.clear();
    ast.module_paths.clear();
    ast.module_packages.clear();
    ast.main_package = package_dir(main_canon);
    for (const auto& mod : mods) {
        ast.module_names.push_back(mod.name);
        ast.module_paths.push_back(mod.path);
        ast.module_packages.push_back(package_dir(mod.path));
    }
    ast.module_imports.clear();
    std::vector<NodeId> all_items;
    for (uint32_t i = 0; i < prog.list_len; ++i) {
        all_items.push_back(ast.node_ids[prog.list_start + i]);
    }

    // Classify top-level items by the module whose text range contains their span.
    std::vector<std::vector<NodeId>> mod_items(mods.size());
    std::vector<NodeId> main_items;
    std::map<std::string, size_t> mod_by_name;
    for (size_t m = 0; m < mods.size(); ++m) mod_by_name[mods[m].name] = m;
    for (NodeId id : all_items) {
        const Node& n = ast.nodes[id];
        int owner = -1;
        for (size_t m = 0; m < mods.size(); ++m) {
            if (n.span.start >= mods[m].start && n.span.start < mods[m].end) {
                owner = static_cast<int>(m);
                break;
            }
        }
        if (owner < 0) main_items.push_back(id);
        else mod_items[static_cast<size_t>(owner)].push_back(id);
    }

    // Collect `use` selections from every UseDecl (main and modules).
    struct Selection {
        bool all = false;
        std::vector<std::string> names;
        std::set<std::string> importers; // canonical path of each module issuing the `use`
        Span span;
        bool has_span = false;
    };
    std::map<std::string, Selection> sels;
    for (NodeId id : all_items) {
        const Node& n = ast.nodes[id];
        if (n.kind != NodeKind::UseDecl) continue;
        std::string mod_name(main_src.slice(n.name));
        Selection& sel = sels[mod_name];
        // Record who imports this module: package visibility is decided per importer.
        std::string importer = main_canon;
        uint32_t importer_module = kInvalidId;
        for (size_t m = 0; m < mods.size(); ++m) {
            if (n.span.start >= mods[m].start && n.span.start < mods[m].end) {
                importer = mods[m].path;
                importer_module = static_cast<uint32_t>(m);
                break;
            }
        }
        ModuleImportInfo import_info;
        import_info.module = mod_name;
        import_info.importer = importer_module;
        import_info.import_all = (n.list_len == 0);
        for (uint32_t i = 0; i < n.list_len; ++i) {
            import_info.names.push_back(std::string(main_src.slice(ast.use_names[n.list_start + i])));
        }
        ast.module_imports.push_back(std::move(import_info));
        sel.importers.insert(importer);
        if (!sel.has_span) {
            sel.span = n.name;
            sel.has_span = true;
        }
        if (n.list_len == 0) {
            sel.all = true;
        } else {
            for (uint32_t i = 0; i < n.list_len; ++i) {
                sel.names.push_back(std::string(main_src.slice(ast.use_names[n.list_start + i])));
            }
        }
    }
    for (const auto& [name, sel] : sels) {
        if (!mod_by_name.count(name)) {
            diags.error("E0601", "cannot find module '" + name + "' (looked for '" + name +
                                       ".rime' and stdlib/'" + name +
                                       ".rime' in the importing file's directory, its parents, "
                                       "and declared path dependencies)",
                         sel.span);
        }
    }

    // Build the merged item list: exported module items first, then main items.
    // `pub` items cross a module boundary; `pub(pkg)` items cross it only when at
    // least one importer of the module is in the same package as the defining
    // module. Impl blocks and extern "C" declarations are always kept because
    // they attach to other items. The namespace is still flat, so once a
    // `pub(pkg)` item is merged for one same-package importer it is visible to
    // every file in the program; the check below only decides whether it is
    // merged at all.
    std::vector<NodeId> merged;
    for (size_t m = 0; m < mods.size(); ++m) {
        const Selection* sel = nullptr;
        auto sit = sels.find(mods[m].name);
        if (sit != sels.end()) sel = &sit->second;
        std::set<std::string> want;
        if (sel) want.insert(sel->names.begin(), sel->names.end());
        bool same_pkg = false;
        if (sel) {
            const std::string def_pkg = package_dir(mods[m].path);
            for (const std::string& imp : sel->importers) {
                if (package_dir(imp) == def_pkg) { same_pkg = true; break; }
            }
        }
        std::set<std::string> pub_names;
        for (NodeId id : mod_items[m]) {
            const Node& n = ast.nodes[id];
            if (n.kind == NodeKind::UseDecl) continue;
            ast.nodes[id].module_idx = static_cast<uint32_t>(m);
            if (n.kind == NodeKind::ImplBlock || n.kind == NodeKind::CIncludeDecl || n.is_extern) {
                merged.push_back(id);
                continue;
            }
            // Private items stay in the merged list so same-module calls can
            // resolve them (issue #1); the resolver registers them in the
            // per-module tables instead of the flat namespace.
            if (n.visibility == Visibility::Private) {
                merged.push_back(id);
                continue;
            }
            if (n.visibility == Visibility::Package && !same_pkg) continue;
            std::string iname(main_src.slice(n.name));
            pub_names.insert(iname);
            merged.push_back(id);
        }
        if (sel) {
            for (const std::string& w : sel->names) {
                if (!pub_names.count(w)) {
                    diags.error("E0603", "module '" + mods[m].name + "' has no public item '" + w + "'",
                                sel->span);
                }
            }
        }
        if (module_files) module_files->push_back(mods[m].path);
    }
    for (NodeId id : main_items) {
        if (ast.nodes[id].kind == NodeKind::UseDecl) continue;
        merged.push_back(id);
    }

    ast.nodes[ast.root].list_start = ast.push_node_ids(merged);
    ast.nodes[ast.root].list_len = static_cast<uint32_t>(merged.size());
    return !diags.has_errors();
}

} // namespace rime
