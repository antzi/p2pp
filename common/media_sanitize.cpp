#include "media_sanitize.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <limits>

namespace peeria {
namespace catalog {

namespace {

uint16_t be16(const uint8_t *p)
{
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

uint32_t be32(const uint8_t *p)
{
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) | p[3];
}

uint32_t le32(const uint8_t *p)
{
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

void putLe32(std::vector<uint8_t> &out, size_t pos, uint32_t value)
{
    out[pos] = static_cast<uint8_t>(value & 0xff);
    out[pos + 1] = static_cast<uint8_t>((value >> 8) & 0xff);
    out[pos + 2] = static_cast<uint8_t>((value >> 16) & 0xff);
    out[pos + 3] = static_cast<uint8_t>((value >> 24) & 0xff);
}

bool isJpegMime(const std::string &mime)
{
    return mime == "image/jpeg" || mime == "image/jpg";
}

bool isPngMime(const std::string &mime)
{
    return mime == "image/png";
}

bool isWebpMime(const std::string &mime)
{
    return mime == "image/webp";
}

bool stripJpeg(const std::vector<uint8_t> &in, std::vector<uint8_t> &out,
               std::string &error)
{
    if (in.size() < 4 || in[0] != 0xff || in[1] != 0xd8) {
        error = "invalid JPEG image";
        return false;
    }
    out.clear();
    out.reserve(in.size());
    out.push_back(0xff);
    out.push_back(0xd8);
    size_t pos = 2;
    bool saw_scan = false;
    while (pos < in.size()) {
        size_t marker_start = pos;
        if (in[pos] != 0xff) {
            error = "invalid JPEG marker stream";
            return false;
        }
        while (pos < in.size() && in[pos] == 0xff)
            ++pos;
        if (pos >= in.size()) {
            error = "truncated JPEG marker";
            return false;
        }
        const uint8_t marker = in[pos++];
        if (marker == 0x00 || marker == 0xd8) {
            error = "invalid JPEG marker stream";
            return false;
        }
        if (marker == 0xd9) {
            out.push_back(0xff);
            out.push_back(marker);
            break;
        }
        if ((marker >= 0xd0 && marker <= 0xd7) || marker == 0x01) {
            out.push_back(0xff);
            out.push_back(marker);
            continue;
        }
        if (pos + 2 > in.size()) {
            error = "truncated JPEG segment length";
            return false;
        }
        const uint16_t seg_len = be16(in.data() + pos);
        if (seg_len < 2 || pos + seg_len > in.size()) {
            error = "invalid JPEG segment length";
            return false;
        }
        const size_t seg_end = pos + seg_len;
        if (marker == 0xda) {
            /* Start of scan: copy entropy-coded data through EOI unchanged. */
            out.insert(out.end(), in.begin() + marker_start, in.end());
            saw_scan = true;
            break;
        }
        const bool strip =
            marker == 0xe1 ||             /* APP1: EXIF / XMP */
            marker == 0xed ||             /* APP13: IPTC / Photoshop */
            marker == 0xec ||             /* APP12: picture info */
            marker == 0xef ||             /* APP15 */
            marker == 0xfe ||             /* COM comment */
            (marker >= 0xe3 && marker <= 0xeb && marker != 0xe2 &&
             marker != 0xe0 && marker != 0xee); /* other APP metadata */
        if (!strip) {
            out.push_back(0xff);
            out.push_back(marker);
            out.insert(out.end(), in.begin() + pos, in.begin() + seg_end);
        }
        pos = seg_end;
    }
    if (out.size() < 2) {
        error = "empty JPEG output";
        return false;
    }
    (void)saw_scan;
    return true;
}

bool stripPng(const std::vector<uint8_t> &in, std::vector<uint8_t> &out,
              std::string &error)
{
    static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};
    if (in.size() < 8 || std::memcmp(in.data(), sig, 8) != 0) {
        error = "invalid PNG image";
        return false;
    }
    out.clear();
    out.reserve(in.size());
    out.insert(out.end(), sig, sig + 8);
    size_t pos = 8;
    bool saw_ihdr = false;
    bool saw_iend = false;
    while (pos < in.size()) {
        if (pos + 12 > in.size()) {
            error = "truncated PNG chunk";
            return false;
        }
        const uint32_t len = be32(in.data() + pos);
        if (len > in.size() - pos - 12) {
            error = "invalid PNG chunk length";
            return false;
        }
        const uint8_t *type = in.data() + pos + 4;
        const size_t total = 12 + static_cast<size_t>(len);
        const bool strip =
            (std::memcmp(type, "tEXt", 4) == 0) ||
            (std::memcmp(type, "zTXt", 4) == 0) ||
            (std::memcmp(type, "iTXt", 4) == 0) ||
            (std::memcmp(type, "eXIf", 4) == 0) ||
            (std::memcmp(type, "tIME", 4) == 0) ||
            (std::memcmp(type, "pCAL", 4) == 0) ||
            (std::memcmp(type, "sCAL", 4) == 0);
        if (std::memcmp(type, "IHDR", 4) == 0)
            saw_ihdr = true;
        if (std::memcmp(type, "IEND", 4) == 0)
            saw_iend = true;
        if (!strip)
            out.insert(out.end(), in.begin() + pos, in.begin() + pos + total);
        pos += total;
        if (saw_iend)
            break;
    }
    if (!saw_ihdr || !saw_iend) {
        error = "incomplete PNG image";
        return false;
    }
    return true;
}

bool stripWebp(const std::vector<uint8_t> &in, std::vector<uint8_t> &out,
               std::string &error)
{
    if (in.size() < 12 || std::memcmp(in.data(), "RIFF", 4) != 0 ||
        std::memcmp(in.data() + 8, "WEBP", 4) != 0) {
        error = "invalid WebP image";
        return false;
    }
    const uint32_t declared = le32(in.data() + 4);
    if (static_cast<uint64_t>(declared) + 8 > in.size()) {
        error = "truncated WebP image";
        return false;
    }
    const size_t limit = std::min<size_t>(in.size(), declared + 8);
    out.clear();
    out.reserve(limit);
    out.insert(out.end(), in.begin(), in.begin() + 12);
    size_t pos = 12;
    bool saw_image = false;
    while (pos + 8 <= limit) {
        const uint8_t *fourcc = in.data() + pos;
        const uint32_t len = le32(in.data() + pos + 4);
        const size_t padded = static_cast<size_t>(len) + (len & 1u);
        if (len > limit - pos - 8 || padded > limit - pos - 8) {
            error = "invalid WebP chunk length";
            return false;
        }
        const bool strip =
            (std::memcmp(fourcc, "EXIF", 4) == 0) ||
            (std::memcmp(fourcc, "XMP ", 4) == 0);
        if (!strip) {
            const size_t old_start = out.size();
            out.insert(out.end(), in.begin() + pos,
                       in.begin() + pos + 8 + padded);
            if (std::memcmp(fourcc, "VP8X", 4) == 0 && len >= 1) {
                /* Clear the EXIF (0x08) and XMP (0x04) feature flags. */
                out[old_start + 8] = static_cast<uint8_t>(
                    out[old_start + 8] & ~(0x08u | 0x04u));
            }
            if (std::memcmp(fourcc, "VP8 ", 4) == 0 ||
                std::memcmp(fourcc, "VP8L", 4) == 0 ||
                std::memcmp(fourcc, "ANMF", 4) == 0)
                saw_image = true;
        }
        pos += 8 + padded;
    }
    if (!saw_image) {
        error = "WebP image has no image bitstream";
        return false;
    }
    if (out.size() < 12) {
        error = "empty WebP output";
        return false;
    }
    putLe32(out, 4, static_cast<uint32_t>(out.size() - 8));
    return true;
}

} // namespace

bool stripImageMetadata(const std::vector<uint8_t> &input,
                        const std::string &mime,
                        std::vector<uint8_t> &output,
                        std::string &error)
{
    error.clear();
    output.clear();
    if (input.empty()) {
        error = "empty image";
        return false;
    }
    if (isJpegMime(mime))
        return stripJpeg(input, output, error);
    if (isPngMime(mime))
        return stripPng(input, output, error);
    if (isWebpMime(mime))
        return stripWebp(input, output, error);
    error = "metadata stripping supports JPEG, PNG and WebP images only";
    return false;
}

bool stripImageMetadataFile(const std::string &input_path,
                            const std::string &mime,
                            const std::string &output_path,
                            std::string &error)
{
    error.clear();
    std::ifstream in(input_path, std::ios::binary);
    if (!in) {
        error = "cannot open image for metadata stripping";
        return false;
    }
    in.seekg(0, std::ios::end);
    const std::streamoff size = in.tellg();
    if (size <= 0 || size > 100LL * 1024 * 1024) {
        error = "image size is invalid for metadata stripping";
        return false;
    }
    in.seekg(0, std::ios::beg);
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    if (!in.read(reinterpret_cast<char *>(bytes.data()), size)) {
        error = "cannot read image for metadata stripping";
        return false;
    }
    std::vector<uint8_t> stripped;
    if (!stripImageMetadata(bytes, mime, stripped, error))
        return false;
    std::ofstream out(output_path, std::ios::binary | std::ios::trunc);
    if (!out) {
        error = "cannot create sanitized image output";
        return false;
    }
    out.write(reinterpret_cast<const char *>(stripped.data()),
              static_cast<std::streamsize>(stripped.size()));
    if (!out.good()) {
        error = "cannot write sanitized image output";
        return false;
    }
    return true;
}

} // namespace catalog
} // namespace peeria
