#ifndef PEERIA_COMMON_MODERATION_H
#define PEERIA_COMMON_MODERATION_H

#include <cstdint>
#include <string>

namespace peeria {
namespace moderation {

constexpr const char *kGrantEnvelopeKind = "peeria-moderation-grant-v1";
constexpr const char *kRevokeEnvelopeKind = "peeria-moderation-revoke-v1";
constexpr const char *kActionEnvelopeKind = "peeria-moderation-action-v1";
constexpr const char *kUserBanEnvelopeKind = "peeria-user-ban-v1";

struct VerifiedEnvelope {
    std::string kind;
    std::string author;
    std::string payload;
    std::string raw;
};

/* Verify a self-contained signed envelope (`peeria_envelope` v1) with the
   "message" device capability (available on all delegated devices). */
bool verifySignedEnvelopeJson(const std::string &raw_envelope,
                              const char *expected_kind, uint64_t now,
                              uint64_t skew_seconds, VerifiedEnvelope &out,
                              std::string &error);

/* Author-signed delegation enabling `moderator` to moderate `delegator`'s
   posts. scope is "all" (all delegator posts) or "post" (post_id required). */
struct ModerationGrant {
    std::string id;
    std::string delegator;
    std::string moderator;
    std::string scope = "all";
    std::string post_id;
    uint64_t issued_at = 0;
    uint64_t expires_at = 0; /* 0 = no expiry */
    uint64_t seq = 0;
};

std::string computeModerationGrantId(const ModerationGrant &grant);
std::string moderationGrantPayloadJson(const ModerationGrant &grant);
bool parseModerationGrantPayload(const std::string &payload,
                                 ModerationGrant &out, std::string &error);
bool verifyModerationGrantEnvelope(const std::string &raw_envelope,
                                   uint64_t now, uint64_t skew_seconds,
                                   ModerationGrant &out, std::string &error);

/* Delegator-signed revocation of a previously issued grant. */
struct ModerationRevoke {
    std::string grant_id;
    std::string delegator;
    uint64_t issued_at = 0;
    uint64_t seq = 0;
};

std::string computeModerationRevokeId(const ModerationRevoke &revoke);
std::string moderationRevokePayloadJson(const ModerationRevoke &revoke);
bool parseModerationRevokePayload(const std::string &payload,
                                  ModerationRevoke &out, std::string &error);
bool verifyModerationRevokeEnvelope(const std::string &raw_envelope,
                                    uint64_t now, uint64_t skew_seconds,
                                    ModerationRevoke &out, std::string &error);

/* Signed moderation action. The OP author may act directly (actor == author)
   or delegate with an embedded signed grant envelope (`delegation`). */
struct ModerationAction {
    std::string id;
    std::string action; /* hide_comment|unhide_comment|ban_author|unban_author */
    std::string author; /* owner / OP whose post(s) are moderated */
    std::string actor;  /* envelope signer: author or delegated moderator */
    std::string post_id; /* required for hide/unhide; optional for ban/unban */
    std::string activity_id; /* required for hide/unhide */
    std::string target_author; /* required for ban/unban */
    uint64_t issued_at = 0;
    uint64_t seq = 0;
    /* Raw signed grant envelope JSON when actor != author. */
    std::string delegation;
};

std::string computeModerationActionId(const ModerationAction &action);
std::string moderationActionPayloadJson(const ModerationAction &action);
bool parseModerationActionPayload(const std::string &payload,
                                  ModerationAction &out, std::string &error);
bool verifyModerationActionEnvelope(const std::string &raw_envelope,
                                    uint64_t now, uint64_t skew_seconds,
                                    ModerationAction &out,
                                    ModerationGrant *delegation_out,
                                    std::string &error);

/* User-level signed ban/blocklist record. scope: all|comments|messages. */
struct UserBanRecord {
    std::string id;
    std::string owner;
    std::string target;
    std::string action; /* ban | unban */
    std::string scope = "all";
    uint64_t issued_at = 0;
    uint64_t seq = 0;
};

std::string computeUserBanId(const UserBanRecord &record);
std::string userBanPayloadJson(const UserBanRecord &record);
bool parseUserBanPayload(const std::string &payload, UserBanRecord &out,
                         std::string &error);
bool verifyUserBanEnvelope(const std::string &raw_envelope, uint64_t now,
                           uint64_t skew_seconds, UserBanRecord &out,
                           std::string &error);

bool validModerationActionName(const std::string &action);
bool parseModerationEnvelopeKind(const std::string &raw_envelope,
                                 std::string &kind, std::string &error);

} // namespace moderation
} // namespace peeria

#endif
