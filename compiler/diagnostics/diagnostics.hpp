#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace rime {

struct Span {
    uint32_t start = 0;
    uint32_t end = 0;

    uint32_t len() const { return end >= start ? (end - start) : 0; }
};

struct LineCol {
    uint32_t line = 1;
    uint32_t col = 1;
};

struct SourceFile {
    std::string path;
    std::string text;
    std::vector<uint32_t> line_starts;
    // Parser-generated text (hidden `for` bindings, literal fragments). Spans at
    // or above kSyntheticBase address this pool instead of `text`.
    mutable std::string synthetic;
    static constexpr uint32_t kSyntheticBase = 0x80000000u;

    SourceFile() = default;
    SourceFile(std::string p, std::string t);

    std::string_view slice(Span s) const;
    // Appends parser-only text and returns a span addressing it.
    Span add_synthetic(std::string_view s) const;
    LineCol locate(uint32_t offset) const;
    std::string_view line_text(uint32_t line_1based) const;
};

enum class Severity : uint8_t {
    Error,
    Warning,
    Note,
};

struct Diagnostic {
    Severity severity = Severity::Error;
    std::string code;
    std::string message;
    Span span;
    std::string hint;
};

class Diagnostics {
public:
    void error(std::string code, std::string message, Span span, std::string hint = "");
    void warn(std::string code, std::string message, Span span, std::string hint = "");
    void note(std::string message, Span span);

    bool has_errors() const { return error_count_ > 0; }
    uint32_t error_count() const { return error_count_; }
    const std::vector<Diagnostic>& all() const { return items_; }

    std::string render(const SourceFile& src) const;

private:
    std::vector<Diagnostic> items_;
    uint32_t error_count_ = 0;
};

} // namespace rime
