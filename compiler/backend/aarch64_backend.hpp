#pragma once

#include "compiler/backend/mir_backend.hpp"
#include "compiler/backend/runtime_options.hpp"

namespace rime {

// Native AArch64 (AAPCS64, Linux ELF) backend: lowers a subset of MIR
// directly to GNU as assembly text. Unsupported constructs fail with a
// diagnostic so the driver can fall back to the portable C99 backend.
class AArch64Backend : public MirBackend {
public:
    SchedulerMode scheduler_mode = SchedulerMode::Pthread;
    unsigned scheduler_workers = 0;
    uint64_t scheduler_seed = 0;
    const char* name() const override { return "aarch64"; }
    CodegenOutput emit_mir(const MirProgram& mir, const SemanticInfo& sem,
                             OptProfile profile) override;
    CodegenOutput emit_mir_for_target(const MirProgram& mir,
                                      const SemanticInfo& sem,
                                      OptProfile profile,
                                      NativeTargetOS target_os) override;
};

} // namespace rime
