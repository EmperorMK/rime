#pragma once

#include "compiler/ast/ast.hpp"
#include "compiler/diagnostics/diagnostics.hpp"
#include "compiler/semantic/resolver.hpp"

#include <string>
#include <vector>

namespace rime {

struct ManifestDependency {
    std::string name;
    std::string path;
    std::string entry = "src/main.rime";
    std::string version;
    std::string constraint;
    std::string source = "path";
    std::string checksum;
};

struct Manifest {
    bool found = false;
    std::string name = "app";
    std::string version = "0.1.0";
    std::string entry = "src/main.rime";
    std::string profile = "debug";
    std::string dir;
    std::vector<ManifestDependency> dependencies;
};

// Manifest & incremental cache helpers
bool load_manifest(const std::string& dir_or_file, Manifest& out, std::string& error);
uint64_t hash_bytes(const std::string& data);
std::string hash_hex(uint64_t h);

// Phase 7 CLI subcommands
int cmd_init(const std::string& dir);
std::string format_rime_source(const std::string& source, const std::string& path = "<fmt>");
int cmd_fmt(const std::vector<std::string>& targets, bool check_only, bool write_in_place);
void run_lint_checks(const SourceFile& src, const AstArena& ast, const SemanticInfo& sem, Diagnostics& diags);
int cmd_lint(const std::vector<std::string>& targets);
std::string generate_docs_markdown(const std::vector<std::string>& files);
int cmd_doc(const std::vector<std::string>& targets, const std::string& out_path);
int cmd_test(const std::string& target, const std::string& rime_exe);
int cmd_publish(const std::string& dir, const std::string& registry_override,
                 const std::string& token_override);
int cmd_lsp();

} // namespace rime
