#pragma once

#include "compiler/backend/mir_backend.hpp"

namespace rime {

// Native AArch64 (AAPCS64, Linux ELF) backend: lowers a subset of MIR
// directly to GNU as assembly text. Unsupported constructs fail with a
// diagnostic so the driver can fall back to the portable C99 backend.
class AArch64Backend : public MirBackend {
public:
    const char* name() const override { return "aarch64"; }
    CodegenOutput emit_mir(const MirProgram& mir, const SemanticInfo& sem,
                             OptProfile profile) override;
    CodegenOutput emit_mir_for_target(const MirProgram& mir,
                                      const SemanticInfo& sem,
                                      OptProfile profile,
                                      NativeTargetOS target_os) override;
};

} // namespace rime
