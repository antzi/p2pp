#include "post_share.h"
#include "qr_payload.h"

#include <cstdio>
#include <string>

static int g_failures = 0;
#define CHECK(cond, msg) do { if (!(cond)) { \
    std::fprintf(stderr, "FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); ++g_failures; } } while (0)

int main()
{
    using namespace peeria::share;
    const std::string author =
        "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    const std::string post =
        "fedcba9876543210fedcba9876543210fedcba9876543210fedcba9876543210";
    CHECK(isPostExternallyShareable("anyone"), "anyone post externally shareable");
    CHECK(!isPostExternallyShareable("followers") &&
          !isPostExternallyShareable("friends") &&
          !isPostExternallyShareable("nobody") &&
          !isPostExternallyShareable("account") &&
          !isPostExternallyShareable(""),
          "restricted/unknown audiences block external share");

    const std::string uri = peeria::qr::makePostUri(author, post);
    CHECK(uri == "peeria://post/v1/" + author + "/" + post, "post URI built");
    auto parsed = peeria::qr::parsePayload(uri);
    CHECK(parsed.type == peeria::qr::Payload::Type::Post &&
          parsed.identity_id == author && parsed.post_id == post &&
          parsed.error.empty(), "post URI parsed");
    parsed = peeria::qr::parsePayload("peeria://post/v1/" + author + "/nothex");
    CHECK(parsed.type == peeria::qr::Payload::Type::Post &&
          !parsed.error.empty(), "malformed post URI rejected");

    const std::string text = buildPostShareText(
        "Alice Example", author, "Hello from Peeria & friends", "2026-12-27 12:00", post);
    CHECK(text.find("Shared from Peeria") != std::string::npos &&
          text.find("Alice Example") != std::string::npos &&
          text.find("Hello from Peeria & friends") != std::string::npos &&
          text.find(uri) != std::string::npos &&
          text.find("https://peeria.social/download") != std::string::npos,
          "share text contains attribution, post, deep link and download link");
    CHECK(buildPostShareText("", author, "", "", post).find(author.substr(0, 8)) !=
              std::string::npos,
          "share text falls back to identity prefix for unnamed author");

    if (g_failures) {
        std::fprintf(stderr, "test_post_share: %d failure(s)\n", g_failures);
        return 1;
    }
    std::printf("test_post_share: all checks passed\n");
    return 0;
}
