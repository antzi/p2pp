#ifndef PEERIA_COMMON_FEED_H
#define PEERIA_COMMON_FEED_H

#include "catalog_protocol.h"
#include "peer_policy.h"

#include <cstdint>
#include <string>
#include <vector>

namespace peeria {
namespace catalog {

struct FeedMediaRef {
    std::string collection; /* collection id, 64 hex */
    std::string path;       /* path inside collection */
    std::string name;
    uint64_t size = 0;
    std::string mime;
    std::string kind;
};

struct FeedEntry {
    int version = 1;
    std::string kind;   /* post | reaction | reshare | profile | ... */
    std::string id;     /* sha256 of canonical payload */
    std::string author; /* identity_id, 64 hex */
    uint64_t seq = 0;
    uint64_t ts = 0;
    std::string text;
    std::vector<FeedMediaRef> media;
    std::string repost_of;
    std::string extra;  /* JSON/text payload for future event kinds */
    AuthFields auth;
};

/* Contact/profile sharing payload stored in a `contact_share` feed entry's
   extra JSON. The subject's signed `profile` entry remains the authoritative
   contact card; this only records who shared whom and optional provenance. */
struct ContactShareInfo {
    std::string subject;
    std::string referenced_author;
    std::string profile_entry_id;
    std::string note;
    std::string via;
    /* Optional root-signed device-directory snapshot for the subject; it is
       advisory and must be verified against the subject identity before use. */
    std::string device_directory;
};

struct PostMetadata {
    std::vector<std::string> hashtags;
    bool has_discoverable = false;
    bool discoverable = false;
    bool has_comment_policy = false;
    peer::AudiencePolicy comment_policy = peer::defaultCommentPolicy();
};

struct FeedSegment {
    int version = 1;
    std::string id;
    std::string author;
    uint64_t first_seq = 0;
    uint64_t last_seq = 0;
    std::string prev_hash; /* 64 hex, zeros for genesis */
    uint64_t created_at = 0;
    std::vector<std::string> entries_raw; /* canonical signed entry JSON */
    AuthFields auth;
};

const char *feedEntryCapability(const std::string &kind);
std::string genesisFeedHash();

/* Parse/validate `contact_share` extra metadata and profile-entry name extra.
   The helpers are used by feed publication, verification and UI/API readers. */
bool parseContactShareExtra(const std::string &extra, ContactShareInfo &out,
                            std::string &error);
std::string buildContactShareExtra(const ContactShareInfo &info);
/* Private/direct contact-share payload carried inside a signed envelope.
   Optional profile_entry_raw is the subject's signed profile feed entry JSON. */
std::string buildContactSharePayload(const ContactShareInfo &info,
                                     uint64_t issued_at,
                                     const std::string &profile_entry_raw);
bool parseContactSharePayload(const std::string &payload,
                              ContactShareInfo &info, uint64_t &issued_at,
                              std::string &profile_entry_raw,
                              std::string &error);
bool parseProfileEntryName(const std::string &extra, std::string &name,
                           std::string &error);
/* Post/repost JSON extra helpers: canonical signed hashtags and the effective
   channel-discoverability flag. */
bool parsePostMetadataExtra(const std::string &extra, PostMetadata &out,
                            std::string &error);
std::string mergePostMetadataExtra(const std::string &extra,
                                   const std::vector<std::string> &hashtags,
                                   bool has_discoverable, bool discoverable,
                                   std::string &error,
                                   const std::string &comment_policy = std::string());

std::string feedEntryPayload(const FeedEntry &entry);
std::string computeFeedEntryId(const FeedEntry &entry);
/* Validate, assign id and produce canonical envelope signing bytes without
   signing (for callers that sign with the daemon/device key API). */
bool prepareFeedEntry(FeedEntry &entry, std::string &signing_bytes,
                      std::string &error);
bool buildFeedEntry(FeedEntry &entry, const uint8_t signing_sk[64],
                    std::string &error);
std::string buildFeedEntryJson(const FeedEntry &entry);
bool parseFeedEntryJson(const std::string &raw, FeedEntry &out,
                        std::string &error);
bool verifyFeedEntry(const FeedEntry &entry, uint64_t now,
                     uint64_t skew_seconds, std::string &error);

std::string feedSegmentPayload(const std::string &author, uint64_t first_seq,
                               uint64_t last_seq, const std::string &prev_hash,
                               uint64_t created_at,
                               const std::vector<std::string> &entries_raw);
bool prepareFeedSegment(const std::string &author,
                        const std::vector<std::string> &entries_raw,
                        const std::string &prev_hash, uint64_t created_at,
                        const AuthFields &auth, uint64_t now, FeedSegment &out,
                        std::string &signing_bytes, std::string &error);
bool buildFeedSegment(const std::string &author,
                      const std::vector<std::string> &entries_raw,
                      const std::string &prev_hash, uint64_t created_at,
                      const AuthFields &auth, const uint8_t signing_sk[64],
                      uint64_t now, FeedSegment &out, std::string &error);
std::string buildFeedSegmentJson(const FeedSegment &segment);
bool parseFeedSegmentJson(const std::string &raw, FeedSegment &out,
                          std::string &error);
bool verifyFeedSegment(const FeedSegment &segment, uint64_t now,
                       uint64_t skew_seconds, std::string &error);

} // namespace catalog
} // namespace peeria

#endif
