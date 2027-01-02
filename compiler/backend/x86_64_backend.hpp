#pragma once

#include "compiler/backend/mir_backend.hpp"
#include "compiler/backend/runtime_options.hpp"

namespace rime {

// Native x86-64 (System V AMD64) backend: lowers MIR directly to GNU as
// assembly text. The scalar subset is implemented first; unsupported
// constructs fail with a diagnostic instead of miscompiling.
class X86_64Backend : public MirBackend {
public:
    SchedulerMode scheduler_mode = SchedulerMode::Pthread;
    unsigned scheduler_workers = 0;
    uint64_t scheduler_seed = 0;
    const char* name() const override { return "x86_64"; }
    CodegenOutput emit_mir(const MirProgram& mir, const SemanticInfo& sem,
                           OptProfile profile) override;
    CodegenOutput emit_mir_for_target(const MirProgram& mir,
                                      const SemanticInfo& sem,
                                      OptProfile profile,
                                      NativeTargetOS target_os) override;
};

} // namespace rime