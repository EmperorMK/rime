#pragma once

#include "compiler/ast/ast.hpp"
#include "compiler/diagnostics/diagnostics.hpp"
#include "compiler/mir/mir.hpp"
#include "compiler/semantic/resolver.hpp"

namespace rime {

// Lowers reachable concrete AST functions + OwnershipAnalyzer drop plans into flat-indexed MIR.
MirProgram lower_to_mir(const SourceFile& src,
                        const AstArena& ast,
                        const SemanticInfo& sem,
                        bool direct_awaits = false);

} // namespace rime
