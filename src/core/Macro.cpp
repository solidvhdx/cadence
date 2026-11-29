#include "core/Macro.hpp"

#include <format>
#include <unordered_set>

namespace cadence::macro {

namespace {

size_t CountActionsAt(const std::vector<Action>& actions, int depth) noexcept {
    size_t n = actions.size();
    if (depth > kMaxGroupDepth) return n;
    for (const auto& a : actions) {
        if (const auto* g = std::get_if<GroupAction>(&a.data)) {
            n += CountActionsAt(g->actions, depth + 1);
        }
    }
    return n;
}

int GroupDepthAt(const std::vector<Action>& actions, int depth) noexcept {
    int deepest = depth;
    if (depth > kMaxGroupDepth) return deepest;
    for (const auto& a : actions) {
        if (const auto* g = std::get_if<GroupAction>(&a.data)) {
            const int d = GroupDepthAt(g->actions, depth + 1);
            if (d > deepest) deepest = d;
        }
    }
    return deepest;
}

void AppendUtf8(std::string& out, char32_t cp) {
    if (cp < 0x80) {
        out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

// Decodes one UTF-8 character at text[pos]; returns U+FFFD and consumes one byte when invalid
char32_t DecodeUtf8(std::string_view text, size_t& pos) noexcept {
    const auto b0 = static_cast<unsigned char>(text[pos]);
    if (b0 < 0x80) {
        ++pos;
        return b0;
    }
    size_t   len = 0;
    char32_t cp  = 0;
    char32_t min = 0;
    if ((b0 & 0xE0) == 0xC0)      { len = 2; cp = b0 & 0x1Fu; min = 0x80; }
    else if ((b0 & 0xF0) == 0xE0) { len = 3; cp = b0 & 0x0Fu; min = 0x800; }
    else if ((b0 & 0xF8) == 0xF0) { len = 4; cp = b0 & 0x07u; min = 0x10000; }
    else {
        ++pos;
        return 0xFFFD;
    }
    if (pos + len > text.size()) {
        ++pos;
        return 0xFFFD;
    }
    for (size_t i = 1; i < len; ++i) {
        const auto b = static_cast<unsigned char>(text[pos + i]);
        if ((b & 0xC0) != 0x80) {
            ++pos;
            return 0xFFFD;
        }
        cp = (cp << 6) | (b & 0x3Fu);
    }
    if (cp < min || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
        ++pos;
        return 0xFFFD;
    }
    pos += len;
    return cp;
}

bool IsDroppedCodePoint(char32_t cp, bool allowNewlines) noexcept {
    if (cp == U'\n' || cp == U'\t') return !allowNewlines;
    if (cp < 0x20 || cp == 0x7F) return true;                 // C0 controls and DEL (also drops \r)
    if (cp >= 0x80 && cp <= 0x9F) return true;                // C1 controls
    if (cp >= 0x202A && cp <= 0x202E) return true;            // bidi embeddings / overrides
    if (cp >= 0x2066 && cp <= 0x2069) return true;            // bidi isolates
    if (cp == 0x200E || cp == 0x200F || cp == 0xFEFF) return true;
    return false;
}

uint32_t Fnv1a(std::string_view s, uint32_t seed) noexcept {
    uint32_t h = 2166136261u ^ seed;
    for (const char c : s) {
        h ^= static_cast<unsigned char>(c);
        h *= 16777619u;
    }
    return h;
}

std::string CleanId(std::string_view id) {
    std::string out;
    for (const char c : id) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
        if (ok) out.push_back(c);
        if (out.size() >= 40) break;
    }
    return out;
}

} // namespace

size_t CountActions(const std::vector<Action>& actions) noexcept {
    return CountActionsAt(actions, 1);
}

int GroupDepth(const std::vector<Action>& actions) noexcept {
    return GroupDepthAt(actions, 0);
}

std::string SanitizeText(std::string_view text, size_t maxBytes, bool allowNewlines) {
    std::string out;
    out.reserve(text.size() < maxBytes ? text.size() : maxBytes);
    size_t pos = 0;
    while (pos < text.size()) {
        const char32_t cp = DecodeUtf8(text, pos);
        if (IsDroppedCodePoint(cp, allowNewlines)) continue;
        std::string encoded;
        AppendUtf8(encoded, cp);
        if (out.size() + encoded.size() > maxBytes) break;
        out += encoded;
    }
    return out;
}

void EnsureUniqueIds(MacroProject& project) {
    std::unordered_set<std::string> used;
    for (size_t i = 0; i < project.macros.size(); ++i) {
        auto& m = project.macros[i];
        std::string id = CleanId(m.id);
        for (uint32_t attempt = 0; id.empty() || used.contains(id); ++attempt) {
            id = std::format("m-{:08x}", Fnv1a(m.name, static_cast<uint32_t>(i) * 7919u + attempt));
        }
        used.insert(id);
        m.id = std::move(id);
    }
}

} // namespace cadence::macro
