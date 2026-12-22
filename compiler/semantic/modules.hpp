#pragma once

#include "compiler/ast/ast.hpp"
#include "compiler/diagnostics/diagnostics.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace rime {

// Resolves a dotted module path (e.g. "std.io") to a source file, searching the
// importing file's directory and its ancestors for `<path>.rime` and `<dir>/stdlib/<path>.rime`.
std::string resolve_module_file(const std::string& from_file, std::string_view module_path);

// Reads `path`, parses it, loads every module it imports via `use`, and builds one
// AstArena whose Program contains the exported (`pub`) items of the imported modules
// followed by the main file's items (UseDecl nodes are removed).
// `module_files`, when given, receives the resolved paths of all loaded modules.
// On failure returns false; diagnostics for the main file are in `diags` and
// diagnostics for module files are printed to stderr.
bool load_program(const std::string& path, SourceFile& main_src, AstArena& ast,
                   Diagnostics& diags, std::vector<std::string>* module_files = nullptr);

} // namespace rime
