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
struct PostActivity {
    int version = 1;
    std::string kind;      /* comment | reaction | assessment */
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

} // namespace catalog
} // namespace peeria

#endif
