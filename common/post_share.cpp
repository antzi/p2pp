#include "post_share.h"
#include "qr_payload.h"

#include <algorithm>
#include <cctype>

namespace peeria {
namespace share {

namespace {

std::string trim(const std::string &s)
{
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

std::string limitUtf8(const std::string &text, size_t maxBytes)
{
    if (text.size() <= maxBytes) return text;
    size_t cut = maxBytes;
    while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80)
        --cut;
    std::string out = text.substr(0, cut);
    while (!out.empty() && std::isspace(static_cast<unsigned char>(out.back())))
        out.pop_back();
    return out + "...";
}

} // namespace

bool isPostExternallyShareable(const std::string &commentPolicy)
{
    return qr::lowerAscii(trim(commentPolicy)) == "anyone";
}

std::string buildPostShareText(const std::string &authorName,
                               const std::string &authorPkHex,
                               const std::string &postText,
                               const std::string &timestampText,
                               const std::string &postId,
                               const std::string &downloadUrl)
{
    const std::string cleanAuthorPk = qr::lowerAscii(trim(authorPkHex));
    const std::string cleanPostId = qr::lowerAscii(trim(postId));
    std::string displayAuthor = trim(authorName);
    if (displayAuthor.empty())
        displayAuthor = cleanAuthorPk.substr(0, 8) + "...";
    const std::string cleanText = trim(postText);
    const std::string cleanTimestamp = trim(timestampText);
    const std::string link = qr::makePostUri(cleanAuthorPk, cleanPostId);
    const std::string appUrl = trim(downloadUrl).empty()
        ? std::string(kPeeriaDownloadUrl) : trim(downloadUrl);

    std::string out = "Shared from Peeria\n";
    out += displayAuthor;
    if (!cleanTimestamp.empty())
        out += " · " + cleanTimestamp;
    out += "\n";
    if (!cleanText.empty())
        out += limitUtf8(cleanText, 1200) + "\n";
    out += "\nOpen in Peeria: " + link + "\n";
    out += "Download Peeria: " + appUrl;
    return out;
}

} // namespace share
} // namespace peeria
