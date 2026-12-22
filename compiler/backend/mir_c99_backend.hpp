#pragma once

#include "compiler/backend/mir_backend.hpp"

#include <string>
#include <vector>

namespace rime {

// One function-granular translation unit for incremental compilation.
struct MirC99Unit {
    std::string label;  // function C name, or "main" for the entry wrapper
    std::string source; // complete C translation unit (prelude + unit body)
};

struct MirC99Split {
    std::string prelude;            // includes, runtime, types, forward declarations
    std::vector<MirC99Unit> units;  // one per function plus the entry wrapper
};

// Strict ISO C99 backend consuming verified, optimized MIR.
class MirC99Backend final : public MirBackend {
public:
    // Library mode exports `pub` functions with external linkage and omits the C `main` wrapper.
    bool library_mode = false;
    const char* name() const override { return "mir-c99"; }
    CodegenOutput emit_mir(const MirProgram& mir,
                           const SemanticInfo& sem,
                           OptProfile profile) override;

    // Function-granular emission used by the incremental object cache.
    MirC99Split emit_split(const MirProgram& mir, const SemanticInfo& sem);
};

} // namespace rime
