#ifndef PEERIA_COMMON_POST_ACTIVITY_H
#define PEERIA_COMMON_POST_ACTIVITY_H

#include "catalog_protocol.h"
#include "feed.h"

#include <cstdint>
#include <string>
#include <vector>

namespace peeria {
namespace catalog {

/* Signed post-swarm activity records (comments, content reactions and
   post-quality assessments). They live outside author feed segments so they
   are only exchanged between peers that already hold the referenced post. */
/* Bounds for the commenter-owned attachment model: comment activities are
   replicated on the post swarm/author, so the signed index is kept small while
   attachment bytes stay in commenter-owned catalog collections. */
constexpr size_t kMaxCommentMediaRefs = 4;
constexpr size_t kMaxCommentTextBytes = 16 * 1024;
constexpr uint64_t kMaxCommentMediaFileBytes = 25ULL * 1024 * 1024;
constexpr uint64_t kMaxCommentMediaTotalBytes = 25ULL * 1024 * 1024;
constexpr size_t kMaxCommentMediaAltBytes = 512;
constexpr size_t kMaxCommentRetractReasonBytes = 512;

struct PostActivity {
    int version = 1;
    std::string kind;      /* comment | comment_retract | reaction | assessment */
    std::string id;        /* sha256 of canonical payload */
    std::string post_id;   /* canonical target post id, 64 hex */
    std::string parent_id; /* comment parent activity id, empty or 64 hex */
    std::string author;    /* identity_id, 64 hex */
    uint64_t ts = 0;
    std::string text;
    std::vector<FeedMediaRef> media;
    std::string extra; /* JSON metadata for reactions/assessments */
    AuthFields auth;
};

const char *postActivityCapability(const std::string &kind);

std::string postActivityPayload(const PostActivity &activity);
std::string computePostActivityId(const PostActivity &activity);
bool preparePostActivity(PostActivity &activity, std::string &signing_bytes,
                         std::string &error);
bool buildPostActivity(PostActivity &activity, const uint8_t signing_sk[64],
                       std::string &error);
std::string buildPostActivityJson(const PostActivity &activity);
bool parsePostActivityJson(const std::string &raw, PostActivity &out,
                           std::string &error);
bool verifyPostActivity(const PostActivity &activity, uint64_t now,
                        uint64_t skew_seconds, std::string &error);

/* Build/parse comment extra metadata (post/parent ids, optional per-attachment
   alt text and signed audience proofs). */
std::string buildCommentExtra(const std::string &post_id,
                              const std::string &parent_id,
                              const std::vector<std::string> &media_alt);
bool parseCommentMediaAlt(const std::string &extra,
                          std::vector<std::string> &out,
                          std::string &error);
bool parseCommentRetractExtra(const std::string &extra,
                              std::string &target_id, std::string &reason,
                              std::string &error);
/* Format optional explicit AI context metadata for comment attachments:
   names, kind/MIME/size and user-provided alt text only, never file bytes.
   Returns an empty string when there are no attachments. */
std::string commentAttachmentContext(const std::vector<FeedMediaRef> &media,
                                     const std::string &extra);

} // namespace catalog
} // namespace peeria

#endif
