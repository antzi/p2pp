#include "qr_payload.h"

#include <cassert>
#include <cstdio>
#include <string>

using namespace peeria::qr;

static const char *kId =
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

int main()
{
    /* Contact URI generation and parsing. */
    const std::string contact = makeContactUri(kId);
    assert(contact == std::string("peeria://contact/v1/") + kId);
    Payload p = parsePayload(contact);
    assert(p.type == Payload::Type::Contact);
    assert(p.identity_id == kId);
    assert(p.error.empty());

    p = parsePayload("  " + std::string(kId) + " \n");
    assert(p.type == Payload::Type::Contact);
    assert(p.identity_id == kId);

    p = parsePayload("peeria://contact/v1/0123456789ABCDEF0123456789abcdef0123456789abcdef0123456789ABCDEF");
    assert(p.type == Payload::Type::Contact);
    assert(p.identity_id == kId);

    p = parsePayload("peeria://contact/v2/" + std::string(kId));
    assert(p.type == Payload::Type::Invalid);

    p = parsePayload("peeria://contact/v1/nothex");
    assert(p.type == Payload::Type::Invalid);

    /* Pairing URI generation/parsing including server percent-encoding. */
    const std::string secret =
        "abcdef0123456789abcdef0123456789";
    const std::string server = "https://peeria.example.com:8787/base";
    const std::string pair = makePairUri("1A2B3C4D", kId, secret, server);
    assert(pair.rfind("peeria-pair:1a2b3c4d?identity=", 0) == 0);
    p = parsePayload(pair);
    assert(p.type == Payload::Type::Pair);
    assert(p.error.empty());
    assert(p.code == "1a2b3c4d");
    assert(p.identity_id == kId);
    assert(p.secret == secret);
    assert(p.server == server);

    /* Query order should not matter. */
    p = parsePayload("peeria-pair:1a2b3c4d?server=" +
                     urlEncodeComponent(server) + "&secret=" + secret +
                     "&identity=" + std::string(kId));
    assert(p.type == Payload::Type::Pair);
    assert(p.error.empty());
    assert(p.server == server);

    /* Old/partial pairing URIs parse as Pair with an actionable error. */
    p = parsePayload("peeria-pair:1a2b3c4d?identity=" + std::string(kId));
    assert(p.type == Payload::Type::Pair);
    assert(!p.error.empty());
    assert(p.code == "1a2b3c4d");

    /* Reject non-HTTP servers, userinfo, unknown query params and bad hex. */
    p = parsePayload(makePairUri("1a2b3c4d", kId, secret, "file:///etc/passwd"));
    assert(p.type == Payload::Type::Pair && !p.error.empty());
    p = parsePayload(makePairUri("1a2b3c4d", kId, secret, "https://user@example.com"));
    assert(p.type == Payload::Type::Pair && !p.error.empty());
    p = parsePayload(pair + "&unexpected=1");
    assert(p.type == Payload::Type::Pair && !p.error.empty());
    p = parsePayload("peeria-pair:xyz?identity=" + std::string(kId));
    assert(p.type == Payload::Type::Pair && !p.error.empty());

    /* Post deep link generation/parsing. */
    const std::string postId =
        "fedcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210";
    const std::string post = makePostUri(kId, postId);
    assert(post == std::string("peeria://post/v1/") + kId + "/" + postId);
    p = parsePayload(post);
    assert(p.type == Payload::Type::Post);
    assert(p.identity_id == kId);
    assert(p.post_id == postId);
    assert(p.error.empty());
    p = parsePayload("peeria://post/v1/" + std::string(kId) + "/bad");
    assert(p.type == Payload::Type::Post && !p.error.empty());
    p = parsePayload("peeria://post/v2/" + std::string(kId) + "/" + postId);
    assert(p.type == Payload::Type::Invalid && !p.error.empty());

    /* Unknown/plain payloads. */
    p = parsePayload("https://example.com/hello");
    assert(p.type == Payload::Type::Invalid);
    assert(!p.error.empty());
    p = parsePayload("peeria://pair/v1/1a2b3c4d");
    assert(p.type == Payload::Type::Invalid);

    std::printf("test_qr_payload: all checks passed\n");
    return 0;
}
