#pragma once

#include "compiler/backend/mir_backend.hpp"

namespace rime {

// Strict ISO C99 backend consuming verified, optimized MIR.
class MirC99Backend final : public MirBackend {
public:
    // Library mode exports `pub` functions with external linkage and omits the C `main` wrapper.
    bool library_mode = false;
    const char* name() const override { return "mir-c99"; }
    CodegenOutput emit_mir(const MirProgram& mir,
                           const SemanticInfo& sem,
                           OptProfile profile) override;
};

} // namespace rime
