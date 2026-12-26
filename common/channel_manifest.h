#ifndef PEERIA_COMMON_CHANNEL_MANIFEST_H
#define PEERIA_COMMON_CHANNEL_MANIFEST_H

#include <cstdint>
#include <string>
#include <vector>

namespace peeria {
namespace channel {

constexpr const char *kManifestEnvelopeKind = "peeria-channel-manifest-v1";
constexpr const char *kActionEnvelopeKind = "peeria-channel-action-v1";

/* Owner-signed curated/owned channel manifest for a canonical hashtag.
   Moderators are delegated identities listed by the owner (the owner is
   always implicitly authorized). seq is monotonic per (tag, owner). */
struct ChannelManifest {
    std::string owner;
    std::string tag;
    std::string title;
    std::string description;
    std::string rules;
    std::vector<std::string> moderators;
    uint64_t seq = 0;
    uint64_t issued_at = 0;
};

std::string manifestPayloadJson(const ChannelManifest &manifest);
bool parseManifestPayload(const std::string &payload, ChannelManifest &out,
                          std::string &error);
bool verifyManifestEnvelope(const std::string &raw_envelope, uint64_t now,
                            uint64_t skew_seconds, ChannelManifest &out,
                            std::string &error);
bool manifestModeratorAuthorized(const ChannelManifest &manifest,
                                 const std::string &actor);

/* Channel-scoped moderation action signed by the channel owner or by a
   moderator listed in an embedded/latest owner-signed manifest. Actions hide
   posts or ban authors from the channel's listings only; they do not retract
   the underlying feed entry or comments. */
struct ChannelAction {
    std::string action; /* hide_post | unhide_post | ban_author | unban_author */
    std::string channel_tag;
    std::string owner;
    std::string actor;
    std::string post_id;
    std::string target_author;
    std::string manifest; /* raw signed manifest proof for moderator actions */
    uint64_t issued_at = 0;
    uint64_t seq = 0;
};

bool validActionName(const std::string &action);
std::string actionPayloadJson(const ChannelAction &action);
bool parseActionPayload(const std::string &payload, ChannelAction &out,
                        std::string &error);
bool verifyActionEnvelope(const std::string &raw_envelope, uint64_t now,
                          uint64_t skew_seconds, ChannelAction &out,
                          ChannelManifest *manifest_out, std::string &error);

} // namespace channel
} // namespace peeria

#endif
