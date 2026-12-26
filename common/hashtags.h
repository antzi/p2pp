#ifndef PEERIA_COMMON_HASHTAGS_H
#define PEERIA_COMMON_HASHTAGS_H

#include <cstddef>
#include <string>
#include <vector>

namespace peeria {
namespace hashtags {

struct Token {
    size_t start = 0;      /* byte offset of '#' */
    size_t length = 0;     /* byte length including '#' */
    std::string display;   /* original token including '#' */
    std::string canonical; /* normalized tag without '#' */
};

/* Unicode NFC-ish/case-folded canonical form for a tag (without '#'). */
std::string canonicalize(const std::string &raw);

/* Validate a canonical tag: 1..64 code points, at least one letter. */
bool isValidCanonical(const std::string &tag);

/* Find hashtags in arbitrary UTF-8 text, skipping URLs. Tokens preserve
   original spelling; canonical tags are normalized, deduplicated and capped. */
std::vector<Token> findTokens(const std::string &text, size_t max_tokens = 32);
std::vector<std::string> extractCanonical(const std::string &text,
                                          size_t max_tags = 32);

} // namespace hashtags
} // namespace peeria

#endif
