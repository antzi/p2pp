#ifndef PEERIA_COMMON_CHANNEL_BLOCK_H
#define PEERIA_COMMON_CHANNEL_BLOCK_H

#include <cstdint>
#include <string>

namespace peeria {
namespace channel {

constexpr const char *kBlockEnvelopeKind = "peeria-channel-block-v1";

/* Identity-signed private channel guard: block a canonical tag or an author
   in channel discovery/listing. These records are not published to contacts;
   they sync only across the owner's own devices (via own-device state) and
   are shared/exported only explicitly. */
struct ChannelBlockRecord {
    std::string owner;
    std::string action;      /* block | unblock */
    std::string target_type; /* tag | author */
    std::string target;      /* canonical hashtag or 64-hex identity */
    uint64_t seq = 0;
    uint64_t issued_at = 0;
};

std::string blockPayloadJson(const ChannelBlockRecord &record);
bool parseBlockPayload(const std::string &payload, ChannelBlockRecord &out,
                       std::string &error);
bool verifyBlockEnvelope(const std::string &raw_envelope, uint64_t now,
                         uint64_t skew_seconds, ChannelBlockRecord &out,
                         std::string &error);

} // namespace channel
} // namespace peeria

#endif
