#ifndef PEERIA_COMMON_RETENTION_H
#define PEERIA_COMMON_RETENTION_H

#include "json.h"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace peeria {
namespace catalog {

enum class RetentionRelation {
    Own,
    EndorsedContact,
    RegularContact,
    SharedByEndorsed,
    SharedByRegular,
    Unknown,
};

const char *retentionRelationName(RetentionRelation relation);
bool retentionRelationFromName(const std::string &name,
                               RetentionRelation &out);

struct RetentionTierPolicy {
    uint64_t ttl_seconds = 0; /* 0 = retain indefinitely while allowed */
    int priority = 0;         /* higher survives quota pressure longer */
    bool protected_tier = false; /* own/endorsed: availability floor applies */
    bool auto_fetch = false;  /* proactively fetch complete media */
    uint64_t min_complete_replicas = 0; /* observed complete swarm copies */
};

struct RetentionPolicy {
    RetentionTierPolicy own;
    RetentionTierPolicy endorsed_contact;
    RetentionTierPolicy regular_contact;
    RetentionTierPolicy shared_by_endorsed;
    RetentionTierPolicy shared_by_regular;
    RetentionTierPolicy unknown;

    uint64_t shared_retention_seconds = 0;
    uint64_t commented_retention_seconds = 0;
    uint64_t comment_attachment_retention_seconds = 0;
    uint64_t positive_reaction_retention_seconds = 0;
    uint64_t positive_assessment_retention_seconds = 0;
    uint64_t negative_assessment_retention_seconds = 0;

    int shared_priority = 0;
    int commented_priority = 0;
    int comment_attachment_priority = 0;
    int positive_reaction_priority = 0;
    int positive_assessment_priority = 0;
    int negative_assessment_priority = 0;

    bool auto_fetch_on_share = true;
    bool auto_fetch_on_comment = true;
    bool auto_fetch_on_positive_reaction = true;
    bool negative_content_reaction_neutral = true;

    /* Locally observed provider hints older than this are ignored. */
    uint64_t availability_freshness_seconds = 0;
    /* Keep protected content for this long after recently being below floor. */
    uint64_t availability_hysteresis_seconds = 0;
    /* Deterministic per-node +/- percent jitter on required replica floor. */
    int availability_jitter_percent = 0;
    bool peer_review_in_retention = false;
    int peer_review_negative_threshold = 2;
};

struct RetentionOverride {
    bool set = false;
    bool pin = false;
    bool stop_seeding = false;
    bool has_priority = false;
    int priority = 0;
    bool has_auto_fetch = false;
    bool auto_fetch = false;
    bool has_ttl = false;
    uint64_t ttl_seconds = 0;
    bool has_expires_at = false;
    int64_t expires_at = 0;
};

struct RetentionConflict {
    std::string scope; /* post | author */
    std::string id;
    std::string field; /* override */
    std::string local_value;
    std::string remote_value;
    uint64_t local_updated_at = 0;
    uint64_t remote_updated_at = 0;
    bool kept_remote = false;
    uint64_t detected_at = 0;
};

struct RetentionSettings {
    int version = 1;
    uint64_t updated_at = 0;
    RetentionPolicy policy;
    std::map<std::string, RetentionOverride> author_overrides;
    std::map<std::string, RetentionOverride> post_overrides;
    std::vector<RetentionConflict> conflicts;
};

struct RetentionPostSignals {
    RetentionRelation author_relation = RetentionRelation::Unknown;
    RetentionRelation share_relation = RetentionRelation::Unknown;
    bool shared_by_user = false;
    bool commented_by_user = false;
    /* Collection is referenced only by signed comment attachments and is
       evaluated as an explicit-load comment media cache, never auto-fetched. */
    bool comment_attachment = false;
    bool positive_content_reaction = false;
    bool negative_content_reaction = false;
    bool positive_post_assessment = false;
    bool negative_post_assessment = false;
    int64_t post_ts = 0;
    int64_t shared_by_user_ts = 0;
    int64_t commented_ts = 0;
    int64_t comment_attachment_ts = 0;
    int64_t positive_reaction_ts = 0;
    int64_t positive_assessment_ts = 0;
    int64_t negative_assessment_ts = 0;
    int64_t now = 0;
    uint64_t observed_complete_replicas = 0;
    uint64_t availability_grace_until = 0;
    int availability_jitter_offset = 0;
};

struct RetentionDecision {
    bool keep = true;
    bool evict_allowed = false;
    bool protected_item = false;
    bool availability_hold = false;
    uint64_t availability_hold_until = 0;
    bool auto_fetch = false;
    bool stop_seeding = false;
    uint64_t retain_until = 0; /* 0 = no time expiry */
    int priority = 0;
    uint64_t min_complete_replicas = 0;
    std::vector<std::string> reasons;
};

RetentionPolicy defaultRetentionPolicy();
RetentionSettings defaultRetentionSettings();
std::string retentionPolicyToJson(const RetentionPolicy &policy);
std::string retentionSettingsToJson(const RetentionSettings &settings);
std::string retentionOverrideToJson(const RetentionOverride &override);
bool retentionOverrideIsEmpty(const RetentionOverride &override);
bool applyRetentionPolicyJson(const json::Value &root, RetentionPolicy &policy,
                              std::string &error);
bool applyRetentionOverrideJson(const json::Value &root,
                                RetentionOverride &override, bool &cleared,
                                std::string &error);
bool parseRetentionSettingsValue(const json::Value &root,
                                 RetentionSettings &out, std::string &error);
bool parseRetentionSettingsJson(const std::string &raw,
                                RetentionSettings &out, std::string &error);
/* Merge a synced snapshot into local retention settings. Newer snapshots win;
   equal timestamps with different policy/overrides use deterministic
   resolution. Conflicts are recorded in local.conflicts when concurrent local
   edits are overwritten or tie, and `conflicts_added` reports new entries. */
bool mergeRetentionSettingsSync(RetentionSettings &local,
                                const RetentionSettings &remote,
                                bool local_dirty, uint64_t now,
                                bool &changed, bool &conflicts_added);
RetentionDecision evaluateRetention(
    const RetentionPolicy &policy, const RetentionPostSignals &post_signals,
    const RetentionOverride *post_override = nullptr,
    const RetentionOverride *author_override = nullptr);

bool isPositiveContentReaction(const std::string &reaction);
bool isNegativeContentReaction(const std::string &reaction);
bool isPositivePostAssessment(const std::string &value);
bool isNegativePostAssessment(const std::string &value);

} // namespace catalog
} // namespace peeria

#endif
