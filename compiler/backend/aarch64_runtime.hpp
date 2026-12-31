#pragma once

#include "compiler/backend/native_target.hpp"

#include <sstream>

namespace rime {

// Emits the AArch64 native runtime helpers used by generated functions.
void emit_aarch64_runtime(std::ostringstream& text, bool uses_tls,
                           NativeTargetOS target_os);

} // namespace rime
