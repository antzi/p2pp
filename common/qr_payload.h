#ifndef PEERIA_QR_PAYLOAD_H
#define PEERIA_QR_PAYLOAD_H

#include <string>

namespace peeria {
namespace qr {

/* Versioned payload formats:
 *   Contact: peeria://contact/v1/<64-hex-identity-id>
 *   Pair:    peeria-pair:<8-hex-code>?identity=<64-hex>&secret=<32-hex>&server=<urlencoded http(s) URL>
 *   Post:    peeria://post/v1/<64-hex-author-id>/<64-hex-post-id>
 *
 * A raw 64-hex identity is also accepted by parsePayload() for scanner
 * convenience, but generated contact QRs always use the versioned URI.
 */
struct Payload {
    enum class Type {
        Invalid,
        Contact,
        Pair,
        Post,
    };

    Type type = Type::Invalid;
    std::string identity_id;
    std::string code;
    std::string secret;
    std::string server;
    std::string post_id;
    std::string error;
};

bool isHex(const std::string &value, size_t expectedLength);

std::string makeContactUri(const std::string &identityId);
std::string makePairUri(const std::string &code,
                        const std::string &identityId,
                        const std::string &secret,
                        const std::string &serverUrl);
std::string makePostUri(const std::string &authorId,
                        const std::string &postId);

/* Strict parser shared by in-app scanning, external intents and tests.
 * Input is trimmed; hex values are normalized to lowercase; percent-encoded
 * query values are decoded. Pair payloads missing a field still return
 * Type::Pair with a non-empty error so callers can explain that a new pairing
 * code must be created. */
Payload parsePayload(const std::string &text);

std::string trimmed(const std::string &text);
std::string lowerAscii(const std::string &text);
std::string urlEncodeComponent(const std::string &value);
bool urlDecode(const std::string &value, std::string &out);

} // namespace qr
} // namespace peeria

#endif
