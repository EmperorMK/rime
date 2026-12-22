#pragma once

#include "compiler/ast/ast.hpp"
#include "compiler/diagnostics/diagnostics.hpp"
#include "compiler/semantic/resolver.hpp"

#include <string>

namespace rime {

enum class OptProfile : uint8_t {
    Debug,
    Dev,
    Release,
};

struct CodegenOutput {
    bool ok = false;
    std::string source; // emitted IR / C99 source text
    std::string error;
};

class Backend {
public:
    virtual ~Backend() = default;
    virtual const char* name() const = 0;
    virtual CodegenOutput emit(const SourceFile& src,
                               const AstArena& ast,
                               const SemanticInfo& sem,
                               OptProfile profile) = 0;
};

} // namespace rime
