#ifndef PEERIA_COMMON_MEDIA_SANITIZE_H
#define PEERIA_COMMON_MEDIA_SANITIZE_H

#include <cstdint>
#include <string>
#include <vector>

namespace peeria {
namespace catalog {

/* Strip common image metadata (EXIF/GPS/XMP/IPTC/text chunks/comments) from
   JPEG, PNG and WebP bytes while preserving encoded image data. Unsupported
   formats return false with a clear error. */
bool stripImageMetadata(const std::vector<uint8_t> &input,
                        const std::string &mime,
                        std::vector<uint8_t> &output,
                        std::string &error);

bool stripImageMetadataFile(const std::string &input_path,
                            const std::string &mime,
                            const std::string &output_path,
                            std::string &error);

} // namespace catalog
} // namespace peeria

#endif
