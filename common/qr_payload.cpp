#include "qr_payload.h"

#include <algorithm>
#include <cctype>
#include <sstream>
#include <vector>

namespace peeria {
namespace qr {

namespace {

bool isHexChar(char c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
           (c >= 'A' && c <= 'F');
}

std::vector<std::string> splitQuery(const std::string &query)
{
    std::vector<std::string> parts;
    size_t pos = 0;
    while (pos <= query.size()) {
        const size_t amp = query.find('&', pos);
        const std::string part = query.substr(
            pos, amp == std::string::npos ? std::string::npos : amp - pos);
        if (!part.empty())
            parts.push_back(part);
        if (amp == std::string::npos)
            break;
        pos = amp + 1;
    }
    return parts;
}

bool isSafeHttpServer(const std::string &url)
{
    if (url.size() < 8 || url.size() > 512)
        return false;
    const std::string lower = lowerAscii(url);
    size_t offset = 0;
    if (lower.rfind("https://", 0) == 0) {
        offset = 8;
    } else if (lower.rfind("http://", 0) == 0) {
        offset = 7;
    } else {
        return false;
    }
    if (offset >= url.size())
        return false;
    const std::string rest = url.substr(offset);
    const size_t slash = rest.find_first_of("/?#");
    const std::string authority = rest.substr(0, slash);
    if (authority.empty() || authority.find('@') != std::string::npos ||
        authority.find_first_of(" \t\r\n") != std::string::npos)
        return false;
    for (unsigned char c : authority) {
        if (c < 0x20 || c == 0x7f)
            return false;
    }
    return true;
}

} // namespace

std::string trimmed(const std::string &text)
{
    size_t a = 0;
    size_t b = text.size();
    while (a < b && std::isspace(static_cast<unsigned char>(text[a])))
        ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(text[b - 1])))
        --b;
    return text.substr(a, b - a);
}

std::string lowerAscii(const std::string &text)
{
    std::string out = text;
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

bool isHex(const std::string &value, size_t expectedLength)
{
    if (value.size() != expectedLength)
        return false;
    for (char c : value)
        if (!isHexChar(c))
            return false;
    return true;
}

std::string urlEncodeComponent(const std::string &value)
{
    static const char *hex = "0123456789ABCDEF";
    std::string out;
    out.reserve(value.size() * 3);
    for (unsigned char c : value) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' ||
            c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 0x0f]);
        }
    }
    return out;
}

bool urlDecode(const std::string &value, std::string &out)
{
    out.clear();
    out.reserve(value.size());
    auto hexVal = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < value.size(); ++i) {
        const char c = value[i];
        if (c == '+') {
            out.push_back(' ');
        } else if (c == '%') {
            if (i + 2 >= value.size())
                return false;
            const int hi = hexVal(value[i + 1]);
            const int lo = hexVal(value[i + 2]);
            if (hi < 0 || lo < 0)
                return false;
            out.push_back(static_cast<char>((hi << 4) | lo));
            i += 2;
        } else {
            out.push_back(c);
        }
    }
    return true;
}

std::string makeContactUri(const std::string &identityId)
{
    return "peeria://contact/v1/" + lowerAscii(trimmed(identityId));
}

std::string makePairUri(const std::string &code,
                        const std::string &identityId,
                        const std::string &secret,
                        const std::string &serverUrl)
{
    std::string out = "peeria-pair:" + lowerAscii(trimmed(code)) +
        "?identity=" + lowerAscii(trimmed(identityId)) +
        "&secret=" + lowerAscii(trimmed(secret));
    if (!trimmed(serverUrl).empty())
        out += "&server=" + urlEncodeComponent(trimmed(serverUrl));
    return out;
}

std::string makePostUri(const std::string &authorId,
                        const std::string &postId)
{
    return "peeria://post/v1/" + lowerAscii(trimmed(authorId)) + "/" +
           lowerAscii(trimmed(postId));
}

Payload parsePayload(const std::string &text)
{
    Payload out;
    const std::string clean = trimmed(text);
    if (clean.empty()) {
        out.error = "QR code is empty";
        return out;
    }
    if (clean.size() > 2048) {
        out.error = "QR code payload is too large";
        return out;
    }
    if (isHex(clean, 64)) {
        out.type = Payload::Type::Contact;
        out.identity_id = lowerAscii(clean);
        return out;
    }
    if (clean.rfind("peeria-pair:", 0) == 0) {
        out.type = Payload::Type::Pair;
        const size_t qpos = clean.find('?');
        const std::string codePart = clean.substr(
            std::string("peeria-pair:").size(),
            qpos == std::string::npos
                ? std::string::npos
                : qpos - std::string("peeria-pair:").size());
        out.code = lowerAscii(codePart);
        if (qpos == std::string::npos) {
            out.error = "Pairing QR is missing identity and secret";
            return out;
        }
        const std::string query = clean.substr(qpos + 1);
        bool sawServer = false;
        bool sawIdentity = false;
        bool sawSecret = false;
        for (const std::string &part : splitQuery(query)) {
            const size_t eq = part.find('=');
            if (eq == std::string::npos || eq == 0) {
                out.error = "Pairing QR contains an invalid parameter";
                return out;
            }
            const std::string key = lowerAscii(part.substr(0, eq));
            std::string value;
            if (!urlDecode(part.substr(eq + 1), value)) {
                out.error = "Pairing QR contains invalid escaping";
                return out;
            }
            if (key == "identity") {
                out.identity_id = lowerAscii(trimmed(value));
                sawIdentity = true;
            } else if (key == "secret") {
                out.secret = lowerAscii(trimmed(value));
                sawSecret = true;
            } else if (key == "server") {
                out.server = trimmed(value);
                sawServer = true;
            } else {
                out.error = "Pairing QR contains an unknown parameter";
                return out;
            }
        }
        if (!isHex(out.code, 8)) {
            out.error = "Pairing QR contains an invalid pairing code";
        } else if (!sawIdentity || !isHex(out.identity_id, 64)) {
            out.error = "Pairing QR is missing a valid identity";
        } else if (!sawSecret || !isHex(out.secret, 32)) {
            out.error = "Pairing QR is missing a valid pairing secret";
        } else if (!sawServer || !isSafeHttpServer(out.server)) {
            out.error = "Pairing QR is missing a reachable server URL";
        }
        return out;
    }
    const std::string lower = lowerAscii(clean);
    const std::string postPrefix = "peeria://post/v1/";
    if (lower.rfind(postPrefix, 0) == 0) {
        const std::string rest = clean.substr(postPrefix.size());
        const size_t slash = rest.find('/');
        if (slash == std::string::npos || rest.find('/', slash + 1) != std::string::npos) {
            out.type = Payload::Type::Post;
            out.error = "Post link has an invalid format";
            return out;
        }
        const std::string author = rest.substr(0, slash);
        const std::string postId = rest.substr(slash + 1);
        out.type = Payload::Type::Post;
        if (!isHex(author, 64) || !isHex(postId, 64)) {
            out.error = "Post link has an invalid author or post ID";
            return out;
        }
        out.identity_id = lowerAscii(author);
        out.post_id = lowerAscii(postId);
        return out;
    }
    const std::string contactPrefix = "peeria://contact/v1/";
    if (lower.rfind(contactPrefix, 0) == 0) {
        const std::string id = clean.substr(contactPrefix.size());
        if (isHex(id, 64)) {
            out.type = Payload::Type::Contact;
            out.identity_id = lowerAscii(id);
            return out;
        }
        out.error = "Contact QR has an invalid identity ID";
        return out;
    }
    if (lower.rfind("peeria:", 0) == 0)
        out.error = "Unsupported Peeria QR code version";
    else
        out.error = "Not a Peeria contact or pairing QR code";
    return out;
}

} // namespace qr
} // namespace peeria
