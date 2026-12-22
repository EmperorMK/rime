#pragma once

#include "compiler/backend/backend.hpp"

namespace rime {

class C99Backend final : public Backend {
public:
    // Library mode exports `pub` functions with external linkage and omits the C `main` wrapper.
    bool library_mode = false;
    const char* name() const override { return "c99-bootstrap"; }
    CodegenOutput emit(const SourceFile& src,
                       const AstArena& ast,
                       const SemanticInfo& sem,
                       OptProfile profile) override;
};

} // namespace rime
