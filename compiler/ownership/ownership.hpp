#pragma once

#include "compiler/ast/ast.hpp"
#include "compiler/diagnostics/diagnostics.hpp"
#include "compiler/semantic/resolver.hpp"

namespace rime {

// Phase 4: Ownership, Move, Partial-Move, Aliasing, Scoped-Region Escape,
// Deterministic LIFO Drop Planning, and Transitive Effect/Contract Analysis.
class OwnershipAnalyzer {
public:
    OwnershipAnalyzer(const SourceFile& src,
                      const AstArena& ast,
                      SemanticInfo& sem,
                      Diagnostics& diags);

    void analyze();

private:
    const SourceFile& src_;
    const AstArena& ast_;
    SemanticInfo& sem_;
    Diagnostics& diags_;
};

} // namespace rime
