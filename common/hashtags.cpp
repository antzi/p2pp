#include "hashtags.h"

#include <algorithm>
#include <cctype>
#include <cstdint>

namespace peeria {
namespace hashtags {

namespace {

bool decodeUtf8(const std::string &s, size_t &i, uint32_t &cp)
{
    if (i >= s.size())
        return false;
    unsigned char c = static_cast<unsigned char>(s[i]);
    if (c < 0x80) {
        cp = c;
        i += 1;
        return true;
    }
    int extra = 0;
    uint32_t value = 0;
    if ((c & 0xE0) == 0xC0) {
        extra = 1;
        value = c & 0x1F;
    } else if ((c & 0xF0) == 0xE0) {
        extra = 2;
        value = c & 0x0F;
    } else if ((c & 0xF8) == 0xF0) {
        extra = 3;
        value = c & 0x07;
    } else {
        cp = 0xFFFD;
        i += 1;
        return false;
    }
    if (i + static_cast<size_t>(extra) >= s.size()) {
        cp = 0xFFFD;
        i = s.size();
        return false;
    }
    for (int k = 1; k <= extra; ++k) {
        unsigned char cc = static_cast<unsigned char>(s[i + static_cast<size_t>(k)]);
        if ((cc & 0xC0) != 0x80) {
            cp = 0xFFFD;
            i += 1;
            return false;
        }
        value = (value << 6) | (cc & 0x3F);
    }
    i += static_cast<size_t>(extra) + 1;
    cp = value;
    return true;
}

void appendUtf8(std::string &out, uint32_t cp)
{
    if (cp <= 0x7F) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FF) {
        out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0xFFFF) {
        out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp <= 0x10FFFF) {
        out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
        out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
}

bool isSpaceOrControl(uint32_t cp)
{
    if (cp <= 0x20 || cp == 0x7F)
        return true;
    if (cp == 0x0085 || cp == 0x00A0 || cp == 0x1680 || cp == 0x2028 ||
        cp == 0x2029 || cp == 0x202F || cp == 0x205F || cp == 0x3000)
        return true;
    if (cp >= 0x2000 && cp <= 0x200B)
        return true;
    return false;
}

bool isUnicodePunctuationOrSymbol(uint32_t cp)
{
    if (cp == 0x00A1 || cp == 0x00A7 || cp == 0x00AB || cp == 0x00B6 ||
        cp == 0x00B7 || cp == 0x00BB || cp == 0x00BF)
        return true;
    if (cp >= 0x2000 && cp <= 0x206F) /* general punctuation */
        return true;
    if (cp >= 0x2190 && cp <= 0x2BFF) /* arrows/math/misc symbols */
        return true;
    if (cp >= 0x2E00 && cp <= 0x2E7F)
        return true;
    if (cp >= 0x3000 && cp <= 0x303F) /* CJK punctuation */
        return true;
    if (cp >= 0xFE00 && cp <= 0xFE0F) /* variation selectors */
        return true;
    if (cp >= 0xFE30 && cp <= 0xFE4F)
        return true;
    if (cp >= 0xFF00 && cp <= 0xFF0F)
        return true;
    if (cp >= 0xFF1A && cp <= 0xFF20)
        return true;
    if (cp >= 0xFF3B && cp <= 0xFF40)
        return true;
    if (cp >= 0xFF5B && cp <= 0xFF65)
        return true;
    if (cp >= 0x1F000 && cp <= 0x1FAFF) /* emoji/symbol blocks */
        return true;
    return false;
}

bool isValidTagCodepoint(uint32_t cp)
{
    if (cp < 0x80) {
        unsigned char c = static_cast<unsigned char>(cp);
        return std::isalnum(c) || c == '_';
    }
    if (isSpaceOrControl(cp) || isUnicodePunctuationOrSymbol(cp))
        return false;
    return true;
}

bool isAsciiAlnumOrUnderscore(uint32_t cp)
{
    if (cp >= 0x80)
        return false;
    unsigned char c = static_cast<unsigned char>(cp);
    return std::isalnum(c) || c == '_';
}

bool isAsciiLetter(uint32_t cp)
{
    return (cp >= 'a' && cp <= 'z') || (cp >= 'A' && cp <= 'Z');
}

bool isUnicodeLetter(uint32_t cp)
{
    if (cp < 0x80)
        return isAsciiLetter(cp);
    if (cp >= 0xC0 && cp <= 0x24F) return true;   /* Latin extended */
    if (cp >= 0x370 && cp <= 0x3FF) return true;  /* Greek */
    if (cp >= 0x400 && cp <= 0x52F) return true;  /* Cyrillic */
    if (cp >= 0x590 && cp <= 0x1FFF) return true; /* Hebrew/Arabic/Indic/etc */
    if (cp >= 0x3040 && cp <= 0x30FF) return true; /* Japanese kana */
    if (cp >= 0x3400 && cp <= 0x4DBF) return true;
    if (cp >= 0x4E00 && cp <= 0x9FFF) return true;
    if (cp >= 0xAC00 && cp <= 0xD7AF) return true;
    if (cp >= 0x10000 && cp <= 0x1EFFF) return true;
    return false;
}

uint32_t foldCodepoint(uint32_t cp)
{
    if (cp >= 'A' && cp <= 'Z')
        return cp + 32;
    if (cp >= 0x00C0 && cp <= 0x00DE && cp != 0x00D7)
        return cp + 32;
    if (cp >= 0x0100 && cp <= 0x012F && (cp % 2) == 0)
        return cp + 1;
    if (cp >= 0x0132 && cp <= 0x0137 && (cp % 2) == 0)
        return cp + 1;
    if (cp == 0x0178) return 0x00FF;
    if (cp >= 0x0139 && cp <= 0x0148 && (cp % 2) == 1)
        return cp + 1;
    if (cp >= 0x014A && cp <= 0x0177 && (cp % 2) == 0)
        return cp + 1;
    if (cp >= 0x0391 && cp <= 0x03A1)
        return cp + 32;
    if (cp >= 0x03A3 && cp <= 0x03AB)
        return cp + 32;
    if (cp >= 0x0410 && cp <= 0x042F)
        return cp + 32;
    if (cp >= 0x0400 && cp <= 0x040F)
        return cp + 80;
    return cp;
}

size_t urlSkipEnd(const std::string &text, size_t i)
{
    const bool http = text.compare(i, 7, "http://") == 0;
    const bool https = text.compare(i, 8, "https://") == 0;
    if (!http && !https)
        return i;
    size_t j = i;
    while (j < text.size()) {
        unsigned char c = static_cast<unsigned char>(text[j]);
        if (std::isspace(c) || c == '<' || c == '>' || c == '"' || c == '\'')
            break;
        ++j;
    }
    return j;
}

} // namespace

std::string canonicalize(const std::string &raw)
{
    std::string out;
    out.reserve(raw.size());
    size_t i = 0;
    while (i < raw.size()) {
        size_t start = i;
        uint32_t cp = 0;
        bool ok = decodeUtf8(raw, i, cp);
        if (!ok) {
            out.push_back('?');
            continue;
        }
        if (start == 0 && cp == '#')
            continue;
        appendUtf8(out, foldCodepoint(cp));
    }
    return out;
}

bool isValidCanonical(const std::string &tag)
{
    if (tag.empty())
        return false;
    size_t i = 0;
    size_t count = 0;
    bool has_letter = false;
    while (i < tag.size()) {
        uint32_t cp = 0;
        bool ok = decodeUtf8(tag, i, cp);
        if (!ok || !isValidTagCodepoint(cp))
            return false;
        if (isUnicodeLetter(cp))
            has_letter = true;
        ++count;
        if (count > 64)
            return false;
    }
    return count > 0 && has_letter;
}

std::vector<Token> findTokens(const std::string &text, size_t max_tokens)
{
    std::vector<Token> out;
    if (max_tokens == 0)
        return out;
    std::vector<std::string> seen;
    size_t i = 0;
    uint32_t prev = 0;
    bool have_prev = false;
    while (i < text.size()) {
        size_t url_end = urlSkipEnd(text, i);
        if (url_end > i) {
            i = url_end;
            have_prev = false;
            continue;
        }
        size_t start = i;
        uint32_t cp = 0;
        bool ok = decodeUtf8(text, i, cp);
        if (!ok) {
            prev = 0xFFFD;
            have_prev = true;
            continue;
        }
        if (cp != '#' || (have_prev && isValidTagCodepoint(prev))) {
            prev = cp;
            have_prev = true;
            continue;
        }
        size_t j = i;
        size_t cp_count = 0;
        bool has_letter = false;
        std::string raw_tag;
        while (j < text.size()) {
            size_t before = j;
            uint32_t tcp = 0;
            if (!decodeUtf8(text, j, tcp))
                break;
            if (!isValidTagCodepoint(tcp)) {
                j = before;
                break;
            }
            if (++cp_count > 64) {
                j = before;
                break;
            }
            if (isUnicodeLetter(tcp))
                has_letter = true;
            raw_tag.append(text, before, j - before);
        }
        if (cp_count == 0 || !has_letter) {
            prev = cp;
            have_prev = true;
            continue;
        }
        std::string canon = canonicalize(raw_tag);
        if (!isValidCanonical(canon)) {
            prev = cp;
            have_prev = true;
            continue;
        }
        bool dup = std::find(seen.begin(), seen.end(), canon) != seen.end();
        if (!dup) {
            seen.push_back(canon);
            Token tok;
            tok.start = start;
            tok.length = j - start;
            tok.display = text.substr(start, tok.length);
            tok.canonical = canon;
            out.push_back(std::move(tok));
            if (out.size() >= max_tokens)
                break;
        }
        i = j;
        prev = cp;
        have_prev = true;
    }
    return out;
}

std::vector<std::string> extractCanonical(const std::string &text,
                                          size_t max_tags)
{
    std::vector<std::string> out;
    for (const Token &tok : findTokens(text, max_tags))
        out.push_back(tok.canonical);
    return out;
}

} // namespace hashtags
} // namespace peeria
