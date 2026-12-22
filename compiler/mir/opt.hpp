#pragma once

#include "compiler/backend/backend.hpp"
#include "compiler/mir/mir.hpp"
#include "compiler/semantic/resolver.hpp"

#include <string>

namespace rime {

// Structural integrity check for MIR CFG, terminators, and local references.
bool verify_mir(const MirProgram& prog, const SemanticInfo& sem, std::string& error);

// Runs profile-appropriate optimization passes and returns before/after metrics.
MirOptStats optimize_mir(MirProgram& prog, const SemanticInfo& sem, OptProfile profile);

} // namespace rime
