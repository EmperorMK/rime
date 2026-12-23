#include "compiler/diagnostics/diagnostics.hpp"

#include <algorithm>
#include <sstream>

namespace rime {

SourceFile::SourceFile(std::string p, std::string t)
    : path(std::move(p)), text(std::move(t)) {
    line_starts.push_back(0);
    for (uint32_t i = 0; i < static_cast<uint32_t>(text.size()); ++i) {
        if (text[i] == '\n') {
            line_starts.push_back(i + 1);
        }
    }
}

Span SourceFile::add_synthetic(std::string_view s) const {
    if (!synthetic.empty()) synthetic.push_back(' ');
    const uint32_t start = kSyntheticBase + static_cast<uint32_t>(synthetic.size());
    synthetic.append(s.data(), s.size());
    return Span{start, start + static_cast<uint32_t>(s.size())};
}

std::string_view SourceFile::slice(Span s) const {
    if (s.start >= kSyntheticBase) {
        const size_t off = s.start - kSyntheticBase;
        if (off >= synthetic.size()) return {};
        const size_t len = std::min<size_t>(s.len(), synthetic.size() - off);
        return std::string_view(synthetic).substr(off, len);
    }
    const size_t n = text.size();
    const size_t a = std::min<size_t>(s.start, n);
    const size_t b = std::min<size_t>(s.end, n);
    if (b < a) return {};
    return std::string_view(text.data() + a, b - a);
}

LineCol SourceFile::locate(uint32_t offset) const {
    if (line_starts.empty()) return {1, 1};
    auto it = std::upper_bound(line_starts.begin(), line_starts.end(), offset);
    if (it != line_starts.begin()) --it;
    uint32_t line_idx = static_cast<uint32_t>(it - line_starts.begin());
    uint32_t col = (offset >= *it) ? (offset - *it) : 0;
    return {line_idx + 1, col + 1};
}

std::string_view SourceFile::line_text(uint32_t line_1based) const {
    if (line_1based == 0 || line_1based > line_starts.size()) return {};
    size_t start = line_starts[line_1based - 1];
    size_t end = (line_1based < line_starts.size())
                     ? static_cast<size_t>(line_starts[line_1based])
                     : text.size();
    while (end > start && (text[end - 1] == '\n' || text[end - 1] == '\r')) {
        --end;
    }
    return std::string_view(text.data() + start, end - start);
}

void Diagnostics::error(std::string code, std::string message, Span span, std::string hint) {
    items_.push_back({Severity::Error, std::move(code), std::move(message), span, std::move(hint)});
    ++error_count_;
}

void Diagnostics::warn(std::string code, std::string message, Span span, std::string hint) {
    items_.push_back({Severity::Warning, std::move(code), std::move(message), span, std::move(hint)});
}

void Diagnostics::note(std::string message, Span span) {
    items_.push_back({Severity::Note, "", std::move(message), span, ""});
}

std::string Diagnostics::render(const SourceFile& src) const {
    std::ostringstream out;
    for (const auto& d : items_) {
        const char* sev = "note";
        if (d.severity == Severity::Error) sev = "error";
        else if (d.severity == Severity::Warning) sev = "warning";

        LineCol lc = src.locate(d.span.start);
        out << sev;
        if (!d.code.empty()) out << "[" << d.code << "]";
        out << ": " << d.message << "\n";
        out << "  --> " << src.path << ":" << lc.line << ":" << lc.col << "\n";

        std::string_view lt = src.line_text(lc.line);
        if (!lt.empty()) {
            std::string lineno = std::to_string(lc.line);
            std::string pad(lineno.size(), ' ');
            out << "   " << pad << " |\n";
            out << "   " << lineno << " | " << lt << "\n";
            out << "   " << pad << " | ";
            for (uint32_t i = 1; i < lc.col; ++i) {
                char c = (i - 1 < lt.size()) ? lt[i - 1] : ' ';
                out << (c == '\t' ? '\t' : ' ');
            }
            uint32_t caret_len = d.span.len();
            if (caret_len == 0) caret_len = 1;
            if (lc.col - 1 + caret_len > lt.size()) {
                caret_len = (lt.size() >= lc.col - 1)
                                ? static_cast<uint32_t>(lt.size() - (lc.col - 1))
                                : 1;
                if (caret_len == 0) caret_len = 1;
            }
            for (uint32_t i = 0; i < caret_len; ++i) out << '^';
            out << "\n";
        }
        if (!d.hint.empty()) {
            out << "   help: " << d.hint << "\n";
        }
    }
    return out.str();
}

} // namespace rime
