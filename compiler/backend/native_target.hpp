#pragma once

#include <cstdint>
#include <string>

namespace rime {

// Target object format / operating system for the direct native backends.
enum class NativeTargetOS : uint8_t {
    Linux,
    MacOS,
    Windows,
};

const char* native_target_os_name(NativeTargetOS os);
bool parse_native_target_os(const std::string& text, NativeTargetOS& out);
NativeTargetOS host_native_target_os();

// Rewrites GNU-as assembly text for the requested target platform.
// Linux keeps the original ELF/GNU-as text.
std::string rewrite_assembly_for_target(const std::string& asm_text,
                                         bool is_aarch64,
                                         NativeTargetOS target_os);

// Quotes a source path for a GNU-as `.file` directive.
std::string asm_quoted_string(const std::string& s);

// Converts the ELF/GNU-as text emitted by the native backends into Mach-O
// assembly accepted by clang on macOS.
std::string rewrite_assembly_for_macho(const std::string& asm_text,
                                        bool is_aarch64);

} // namespace rime
