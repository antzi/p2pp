#ifndef PEERIA_COMMON_POST_UPDATE_H
#define PEERIA_COMMON_POST_UPDATE_H

#include "peer_policy.h"

#include <cstdint>
#include <string>
#include <vector>

namespace peeria {
namespace post {

constexpr const char *kUpdateEnvelopeKind = "peeria-post-update-v1";
constexpr const char *kRetractEnvelopeKind = "peeria-post-retract-v1";

/* Author-signed metadata update or retraction for an immutable feed entry.
   The entry itself stays byte-for-byte intact; the overlay overrides
   effective hashtags/discoverability/comment policy or retracts the post from
   feeds, search and channels. An update must carry the complete effective
   metadata snapshot (hashtags + discoverable + optional comment policy). */
struct PostOverlayRecord {
    std::string action; /* update | retract */
    std::string post_id;
    std::string author;
    uint64_t seq = 0;
    uint64_t issued_at = 0;
    std::vector<std::string> hashtags;
    bool discoverable = false;
    bool has_comment_policy = false;
    peer::AudiencePolicy comment_policy = peer::defaultCommentPolicy();
    std::string reason;
};

const char *postOverlayEnvelopeKind(const std::string &action);
std::string postOverlayPayloadJson(const PostOverlayRecord &record);
bool parsePostOverlayPayload(const std::string &kind, const std::string &payload,
                             PostOverlayRecord &out, std::string &error);
bool verifyPostOverlayEnvelope(const std::string &raw_envelope, uint64_t now,
                               uint64_t skew_seconds, PostOverlayRecord &out,
                               std::string &error);

} // namespace post
} // namespace peeria

#endif
