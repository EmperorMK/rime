#pragma once

#include <sstream>

namespace rime {

// Emits the AArch64 native runtime helpers used by generated functions.
void emit_aarch64_runtime(std::ostringstream& text, bool uses_tls);

} // namespace rime
