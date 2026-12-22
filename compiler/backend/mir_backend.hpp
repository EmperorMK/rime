#pragma once

#include "compiler/backend/backend.hpp"
#include "compiler/mir/mir.hpp"

namespace rime {

// Pluggable backend contract consuming verified, optimized MIR.
// Future Cranelift (Dev), LLVM (Release), and custom x86-64/ARM64 backends
// implement this single interface with zero frontend changes.
class MirBackend {
public:
    virtual ~MirBackend() = default;
    virtual const char* name() const = 0;
    virtual CodegenOutput emit_mir(const MirProgram& mir,
                                   const SemanticInfo& sem,
                                   OptProfile profile) = 0;
};

} // namespace rime
