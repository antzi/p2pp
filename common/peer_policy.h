#ifndef PEERIA_COMMON_PEER_POLICY_H
#define PEERIA_COMMON_PEER_POLICY_H

#include <cstddef>
#include <cstdint>
#include <set>
#include <string>
#include <vector>

namespace peeria {
namespace json {
struct Value;
}
namespace peer {

/* Audience selector shared by message and comment policies.
   Presets:
     anyone, nobody, followers, following, friends, followers+following
   Friends is exclusive with followers/following. */
struct AudiencePolicy {
    bool anyone = false;
    bool nobody = false;
    bool followers = false;
    bool following = false;
    bool friends = false;

    bool valid(std::string &error) const;
    bool restricted() const { return !anyone; }
};

AudiencePolicy policyAnyone();
AudiencePolicy policyNobody();
AudiencePolicy policyFollowers();
AudiencePolicy policyFollowing();
AudiencePolicy policyFriends();
AudiencePolicy policyFollowersFollowing();
AudiencePolicy defaultMessagePolicy(); /* Following */
AudiencePolicy defaultCommentPolicy(); /* Anyone */

std::string audiencePolicyName(const AudiencePolicy &policy);
bool parseAudiencePolicyName(const std::string &name, AudiencePolicy &out,
                             std::string &error);
bool parseAudiencePolicyValue(const json::Value &value, AudiencePolicy &out,
                              std::string &error);
bool parseAudiencePolicyJson(const std::string &raw, AudiencePolicy &out,
                             std::string &error);
/* Serialize as a compact JSON string (e.g. "\"followers+following\""). */
std::string audiencePolicyToJson(const AudiencePolicy &policy);

struct RelationState {
    bool follower = false; /* peer follows me */
    bool following = false; /* I follow peer */
    bool friend_ = false;  /* mutual */
};

bool isFriend(const RelationState &state);
bool audienceAllows(const AudiencePolicy &policy, const RelationState &state,
                    bool allowlisted = false);
bool directMessageAllowed(const AudiencePolicy &policy,
                          const RelationState &state, bool allowlisted,
                          bool blocked);
bool commentAllowed(const AudiencePolicy &policy, const RelationState &state);

/* Signed follow/unfollow records are carried as signed envelopes
   (`peeria-follow-v1` / `peeria-unfollow-v1`, capability "message").
   The signed envelope payload is the JSON produced by
   followRecordPayloadJson(). */
struct FollowRecord {
    std::string action; /* follow | unfollow */
    std::string follower;
    std::string followee;
    uint64_t seq = 0;
    uint64_t issued_at = 0;
};

bool validateFollowRecord(const FollowRecord &record, std::string &error);
std::string followRecordEnvelopeKind(const FollowRecord &record);
std::string followRecordPayloadJson(const FollowRecord &record);
bool parseFollowRecordPayloadJson(const std::string &payload,
                                  FollowRecord &out, std::string &error);

struct VerifiedFollowRecord {
    FollowRecord record;
    std::string raw_envelope;
};

/* Verify a self-contained signed envelope JSON carrying a follow record.
   Enforces the follower identity, capability, signature and issued_at skew. */
bool verifyFollowEnvelopeJson(const std::string &raw_envelope, uint64_t now,
                              uint64_t skew_seconds, VerifiedFollowRecord &out,
                              std::string &error);

/* Comment activity extras may carry up to 4 signed relation proof envelopes
   in a `relation_proofs` string array. */
constexpr size_t kMaxCommentProofs = 4;
std::string mergeCommentProofsExtra(const std::string &extra,
                                    const std::vector<std::string> &proofs,
                                    std::string &error);
bool parseCommentProofs(const std::string &extra,
                        std::vector<std::string> &proofs, std::string &error);
bool validateCommentProofsExtra(const std::string &extra, std::string &error);

/* Verify whether commenter is allowed to comment on a post with the given
   policy. proofs are verified signed follow envelopes; latestState is an
   optional lookup for the latest known follow state of a pair (revocations).
   Future author-side moderation, delegation and ban overlays plug in around
   this immediate proof check: callers apply signed hidden-comment
   id/delegated-moderator/author-ban state as a filter before display/relay. */
/* Reserved author-side moderation/delegation/ban overlay hooks. Signed
   moderation records (future layer) populate these sets; callers apply them
   immediately after proof verification and before display/relay. */
struct ModerationHooks {
    std::set<std::string> hidden_activity_ids;
    std::set<std::string> banned_authors;
    std::set<std::string> delegated_moderators;
    bool active() const {
        return !hidden_activity_ids.empty() || !banned_authors.empty() ||
               !delegated_moderators.empty();
    }
};
bool parseModerationHooksJson(const std::string &raw, ModerationHooks &out,
                              std::string &error);
std::string moderationHooksToJson(const ModerationHooks &hooks);
bool moderationAllowsComment(const ModerationHooks &hooks,
                             const std::string &activity_id,
                             const std::string &author);
bool isDelegatedModerator(const ModerationHooks &hooks,
                          const std::string &moderator);

using FollowStateLookup = bool (*)(void *ctx, const std::string &follower,
                                   const std::string &followee,
                                   FollowRecord &latest, bool &found);

bool verifyCommentPolicy(const AudiencePolicy &policy,
                         bool legacy_without_policy, const std::string &op,
                         const std::string &commenter,
                         const std::vector<std::string> &proof_envelopes,
                         uint64_t now, uint64_t skew_seconds,
                         FollowStateLookup lookup, void *lookup_ctx,
                         std::string &error);

} // namespace peer
} // namespace peeria

#endif
