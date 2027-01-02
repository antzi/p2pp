#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>
#include "media_sanitize.h"

static int failures = 0;
#define CHECK(cond, msg) do { \
    if (!(cond)) { std::printf("  [FAIL] %s\n", msg); failures++; } \
    else { std::printf("  [PASS] %s\n", msg); } \
} while (0)

static void append(std::vector<uint8_t> &out, std::initializer_list<int> bytes)
{
    for (int b : bytes)
        out.push_back(static_cast<uint8_t>(b));
}

static void appendStr(std::vector<uint8_t> &out, const std::string &s)
{
    out.insert(out.end(), s.begin(), s.end());
}

static void appendBe16(std::vector<uint8_t> &out, uint16_t v)
{
    out.push_back(static_cast<uint8_t>(v >> 8));
    out.push_back(static_cast<uint8_t>(v & 0xff));
}

static void appendBe32(std::vector<uint8_t> &out, uint32_t v)
{
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xff));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xff));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xff));
    out.push_back(static_cast<uint8_t>(v & 0xff));
}

static void appendLe32(std::vector<uint8_t> &out, uint32_t v)
{
    out.push_back(static_cast<uint8_t>(v & 0xff));
    out.push_back(static_cast<uint8_t>((v >> 8) & 0xff));
    out.push_back(static_cast<uint8_t>((v >> 16) & 0xff));
    out.push_back(static_cast<uint8_t>((v >> 24) & 0xff));
}

static bool contains(const std::vector<uint8_t> &data, const std::string &needle)
{
    return std::search(data.begin(), data.end(), needle.begin(), needle.end()) !=
           data.end();
}

int main()
{
    using namespace peeria::catalog;
    std::string err;

    /* JPEG with JFIF APP0, EXIF APP1 (GPS), COM comment and SOS data. */
    std::vector<uint8_t> jpeg;
    append(jpeg, {0xFF, 0xD8});
    append(jpeg, {0xFF, 0xE0});
    appendBe16(jpeg, 16);
    append(jpeg, {'J', 'F', 'I', 'F', 0});
    append(jpeg, {0x01, 0x01, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00, 0x00});
    append(jpeg, {0xFF, 0xE1});
    const std::string exif = std::string("Exif\0\0", 6) + "GPS_SECRET_COORDINATES";
    appendBe16(jpeg, static_cast<uint16_t>(2 + exif.size()));
    appendStr(jpeg, exif);
    append(jpeg, {0xFF, 0xFE});
    const std::string comment = "hidden camera comment";
    appendBe16(jpeg, static_cast<uint16_t>(2 + comment.size()));
    appendStr(jpeg, comment);
    append(jpeg, {0xFF, 0xDA, 0x00, 0x08, 0x01, 0x01, 0x00, 0x00, 0x3F, 0x00});
    append(jpeg, {0x12, 0x34, 0xFF, 0x00, 0x56, 0xFF, 0xD9});
    std::vector<uint8_t> out;
    CHECK(stripImageMetadata(jpeg, "image/jpeg", out, err) && !out.empty(),
          "JPEG metadata strip succeeds");
    CHECK(!contains(out, "GPS_SECRET_COORDINATES") &&
              !contains(out, "hidden camera comment") &&
              contains(out, "JFIF"),
          "JPEG removes EXIF and comments but keeps JFIF segment");
    CHECK(out.size() >= 2 && out[0] == 0xFF && out[1] == 0xD8 &&
              out[out.size() - 2] == 0xFF && out[out.size() - 1] == 0xD9,
          "JPEG output remains a complete SOI..EOI image");

    /* PNG with textual/EXIF/time metadata and IDAT image data. */
    std::vector<uint8_t> png = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
    auto addChunk = [&](const std::string &type, const std::vector<uint8_t> &data) {
        appendBe32(png, static_cast<uint32_t>(data.size()));
        appendStr(png, type);
        png.insert(png.end(), data.begin(), data.end());
        appendBe32(png, 0); /* CRC value is preserved/copied without validating */
    };
    addChunk("IHDR", std::vector<uint8_t>(13, 0));
    addChunk("tEXt", std::vector<uint8_t>{'C','o','m','m','e','n','t',0,'S','E','C','R','E','T'});
    addChunk("eXIf", std::vector<uint8_t>{'G','P','S'});
    addChunk("IDAT", std::vector<uint8_t>{0x11, 0x22, 0x33, 0x44});
    addChunk("IEND", {});
    CHECK(stripImageMetadata(png, "image/png", out, err) &&
              !contains(out, "SECRET") && !contains(out, "eXIf") &&
              contains(out, "IHDR") && contains(out, "IDAT") &&
              contains(out, "IEND"),
          "PNG removes tEXt/eXIf chunks and keeps image chunks");

    /* WebP with EXIF/XMP chunks and VP8X feature flags. */
    std::vector<uint8_t> webp;
    appendStr(webp, "RIFF");
    appendLe32(webp, 0);
    appendStr(webp, "WEBP");
    appendStr(webp, "VP8X");
    appendLe32(webp, 10);
    append(webp, {0x0C, 0, 0, 0, 0x0F, 0, 0, 0, 0x0F, 0});
    appendStr(webp, "VP8 ");
    appendLe32(webp, 4);
    append(webp, {0x01, 0x02, 0x03, 0x04});
    appendStr(webp, "EXIF");
    appendLe32(webp, 6);
    appendStr(webp, "EXIF!!");
    appendStr(webp, "XMP ");
    appendLe32(webp, 4);
    appendStr(webp, "XMP!");
    uint32_t riffSize = static_cast<uint32_t>(webp.size() - 8);
    webp[4] = static_cast<uint8_t>(riffSize & 0xff);
    webp[5] = static_cast<uint8_t>((riffSize >> 8) & 0xff);
    webp[6] = static_cast<uint8_t>((riffSize >> 16) & 0xff);
    webp[7] = static_cast<uint8_t>((riffSize >> 24) & 0xff);
    CHECK(stripImageMetadata(webp, "image/webp", out, err) &&
              !contains(out, "EXIF!!") && !contains(out, "XMP!") &&
              contains(out, "VP8 "),
          "WebP removes EXIF/XMP chunks and keeps VP8 bitstream");
    if (out.size() >= 21) {
        const uint32_t newSize = static_cast<uint32_t>(out[4]) |
                                 (static_cast<uint32_t>(out[5]) << 8) |
                                 (static_cast<uint32_t>(out[6]) << 16) |
                                 (static_cast<uint32_t>(out[7]) << 24);
        CHECK(newSize == out.size() - 8,
              "WebP RIFF size is updated after stripping");
        CHECK((out[20] & 0x0C) == 0,
              "WebP VP8X EXIF/XMP feature flags are cleared");
    }

    CHECK(!stripImageMetadata({1, 2, 3}, "image/gif", out, err) &&
              err.find("supports") != std::string::npos,
          "unsupported image format rejected clearly");
    CHECK(!stripImageMetadata({0xFF, 0xD8, 0xFF}, "image/jpeg", out, err),
          "truncated JPEG rejected");

    /* Robustness: every truncated prefix of the valid samples must be handled
       without crashing or reading out of bounds. */
    bool prefixes_safe = true;
    for (size_t n = 0; n < jpeg.size(); ++n) {
        std::vector<uint8_t> prefix(jpeg.begin(), jpeg.begin() + n);
        (void)stripImageMetadata(prefix, "image/jpeg", out, err);
    }
    for (size_t n = 0; n < png.size(); ++n) {
        std::vector<uint8_t> prefix(png.begin(), png.begin() + n);
        (void)stripImageMetadata(prefix, "image/png", out, err);
    }
    for (size_t n = 0; n < webp.size(); ++n) {
        std::vector<uint8_t> prefix(webp.begin(), webp.begin() + n);
        (void)stripImageMetadata(prefix, "image/webp", out, err);
    }
    uint32_t rng = 0x12345678u;
    for (int i = 0; i < 2000; ++i) {
        rng = rng * 1664525u + 1013904223u;
        const size_t n = rng % 96;
        std::vector<uint8_t> data(n);
        for (size_t j = 0; j < n; ++j) {
            rng = rng * 1664525u + 1013904223u;
            data[j] = static_cast<uint8_t>(rng >> 24);
        }
        const char *mimes[] = {"image/jpeg", "image/png", "image/webp"};
        (void)stripImageMetadata(data, mimes[i % 3], out, err);
        if (!out.empty())
            prefixes_safe = false;
    }
    CHECK(prefixes_safe, "truncated and random inputs are rejected safely without crashes");

    std::printf("media sanitize tests: %s\n", failures ? "FAILED" : "PASSED");
    return failures ? 1 : 0;
}
