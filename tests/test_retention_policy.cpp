#include "retention.h"

#include <algorithm>
#include <cstdio>
#include <string>

using namespace peeria::catalog;

static int failures = 0;

#define CHECK(cond, msg)                                                       \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::fprintf(stderr, "FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); \
            ++failures;                                                        \
        }                                                                      \
    } while (0)

int main()
{
    const uint64_t day = 86400;
    const int64_t t0 = 1700000000;
    RetentionPolicy policy = defaultRetentionPolicy();
    RetentionPostSignals base;
    base.post_ts = t0;
    base.now = t0 + 100;

    // Defaults and JSON round-trip.
    CHECK(policy.own.ttl_seconds == 0 && policy.own.protected_tier &&
              policy.own.min_complete_replicas == 3,
          "own tier defaults to protected indefinite retention");
    CHECK(policy.endorsed_contact.ttl_seconds == 90 * day &&
              policy.endorsed_contact.protected_tier &&
              policy.endorsed_contact.min_complete_replicas == 3,
          "endorsed tier defaults to 90-day protected retention");
    CHECK(policy.regular_contact.ttl_seconds == 30 * day &&
              policy.shared_by_regular.ttl_seconds == 14 * day &&
              policy.unknown.ttl_seconds == 7 * day,
          "contact/share/unknown baseline durations");
    CHECK(policy.availability_freshness_seconds == 1800 &&
              policy.availability_hysteresis_seconds == 6 * 3600 &&
              policy.availability_jitter_percent == 10 &&
              policy.peer_review_in_retention == false &&
              policy.peer_review_negative_threshold == 2,
          "availability/peer-review defaults");
    CHECK(policy.comment_attachment_retention_seconds == 30 * day &&
              policy.comment_attachment_priority == 8,
          "comment attachment cache defaults");
    RetentionSettings settings = defaultRetentionSettings();
    settings.post_overrides["0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"] =
        RetentionOverride();
    RetentionOverride &ov = settings.post_overrides.begin()->second;
    ov.set = true;
    ov.pin = true;
    const std::string settings_json = retentionSettingsToJson(settings);
    RetentionSettings parsed;
    std::string err;
    CHECK(parseRetentionSettingsJson(settings_json, parsed, err),
          "settings JSON round-trip parses");
    CHECK(parsed.policy.regular_contact.ttl_seconds == 30 * day &&
              parsed.post_overrides.size() == 1 &&
              parsed.post_overrides.begin()->second.pin,
          "settings JSON preserves policy and overrides");

    // Structured override helpers (explicit false auto_fetch must be kept).
    RetentionOverride replace_ov;
    CHECK(retentionOverrideIsEmpty(replace_ov),
          "empty override helper detects no fields");
    replace_ov.set = true;
    replace_ov.has_auto_fetch = true;
    replace_ov.auto_fetch = false;
    CHECK(!retentionOverrideIsEmpty(replace_ov) &&
              retentionOverrideToJson(replace_ov) ==
                  "{\"auto_fetch\":false}",
          "override JSON preserves explicit false auto_fetch");

    // Cross-device override conflict merge and serialization.
    const std::string conflict_id(64, 'c');
    RetentionSettings local = defaultRetentionSettings();
    local.updated_at = 100;
    RetentionOverride local_ov;
    local_ov.set = true;
    local_ov.pin = true;
    local.post_overrides[conflict_id] = local_ov;
    RetentionSettings remote = defaultRetentionSettings();
    remote.updated_at = 105;
    RetentionOverride remote_ov;
    remote_ov.set = true;
    remote_ov.stop_seeding = true;
    remote.post_overrides[conflict_id] = remote_ov;
    bool changed = false;
    bool conflicts_added = false;
    CHECK(mergeRetentionSettingsSync(local, remote, false, 1000, changed,
                                     conflicts_added) &&
              changed && !conflicts_added &&
              local.post_overrides[conflict_id].stop_seeding &&
              local.conflicts.empty(),
          "newer clean sync adopts remote override without false conflict");
    RetentionSettings local_dirty = defaultRetentionSettings();
    local_dirty.updated_at = 200;
    local_dirty.post_overrides[conflict_id] = local_ov;
    RetentionSettings remote_dirty = defaultRetentionSettings();
    remote_dirty.updated_at = 205;
    remote_dirty.post_overrides[conflict_id] = remote_ov;
    changed = conflicts_added = false;
    CHECK(mergeRetentionSettingsSync(local_dirty, remote_dirty, true, 2000,
                                     changed, conflicts_added) &&
              changed && conflicts_added &&
              local_dirty.updated_at == 206 &&
              local_dirty.post_overrides[conflict_id].stop_seeding &&
              local_dirty.conflicts.size() == 1 &&
              local_dirty.conflicts[0].kept_remote &&
              local_dirty.conflicts[0].local_value == "{\"pin\":true}" &&
              local_dirty.conflicts[0].remote_value ==
                  "{\"stop_seeding\":true}",
          "dirty local override overwritten by newer device records conflict");
    RetentionSettings conflict_parsed;
    CHECK(parseRetentionSettingsJson(retentionSettingsToJson(local_dirty),
                                     conflict_parsed, err) &&
              conflict_parsed.conflicts.size() == 1 &&
              conflict_parsed.conflicts[0].id == conflict_id &&
              conflict_parsed.conflicts[0].remote_updated_at == 205 &&
              conflict_parsed.post_overrides[conflict_id].stop_seeding,
          "retention conflict round-trips through settings JSON");
    RetentionSettings tie_a = defaultRetentionSettings();
    tie_a.updated_at = 300;
    tie_a.post_overrides[conflict_id] = local_ov;
    RetentionSettings tie_b = defaultRetentionSettings();
    tie_b.updated_at = 300;
    RetentionOverride tie_other;
    tie_other.set = true;
    tie_other.has_priority = true;
    tie_other.priority = 7;
    tie_b.post_overrides[conflict_id] = tie_other;
    changed = conflicts_added = false;
    CHECK(mergeRetentionSettingsSync(tie_a, tie_b, true, 3000, changed,
                                     conflicts_added) &&
              changed && conflicts_added && tie_a.updated_at == 301 &&
              tie_a.conflicts.size() == 1 &&
              tie_a.post_overrides[conflict_id].priority == 7,
          "equal-timestamp override tie resolves deterministically and records conflict");
    changed = conflicts_added = false;
    CHECK(mergeRetentionSettingsSync(tie_b, tie_a, true, 3000, changed,
                                     conflicts_added) &&
              changed && tie_b.updated_at == 301 &&
              tie_b.post_overrides[conflict_id].priority == 7 &&
              !tie_b.conflicts.empty(),
          "tie winner propagates deterministically to other device");

    // Own posts are indefinite and auto-fetched.
    RetentionPostSignals sig = base;
    sig.author_relation = RetentionRelation::Own;
    RetentionDecision d = evaluateRetention(policy, sig);
    CHECK(d.keep && !d.evict_allowed && d.retain_until == 0 &&
              d.protected_item && d.auto_fetch && d.min_complete_replicas == 3,
          "own post retained indefinitely with auto-fetch protection");

    // Regular contact expires after 30 days; availability floor does not apply.
    sig = base;
    sig.author_relation = RetentionRelation::RegularContact;
    sig.now = t0 + 31 * day;
    sig.observed_complete_replicas = 0;
    d = evaluateRetention(policy, sig);
    CHECK(d.evict_allowed && !d.keep && !d.protected_item &&
              !d.auto_fetch,
          "regular contact post expires after baseline TTL");

    // Endorsed post at expiry is held when observed complete replicas are low.
    sig = base;
    sig.author_relation = RetentionRelation::EndorsedContact;
    sig.now = t0 + 91 * day;
    sig.observed_complete_replicas = 1;
    d = evaluateRetention(policy, sig);
    CHECK(d.availability_hold && !d.evict_allowed && d.keep &&
              d.protected_item && d.min_complete_replicas == 3,
          "endorsed post is protected by availability floor when expired");
    sig.observed_complete_replicas = 3;
    d = evaluateRetention(policy, sig);
    CHECK(!d.availability_hold && d.evict_allowed && !d.keep,
          "endorsed post may expire once complete replica floor is met");
    // Hysteresis keeps protected content during the grace period after the
    // floor recovers, and drops it once the grace period has elapsed.
    sig.availability_grace_until = static_cast<uint64_t>(sig.now + 3600);
    d = evaluateRetention(policy, sig);
    CHECK(d.availability_hold && !d.evict_allowed &&
              d.availability_hold_until ==
                  static_cast<uint64_t>(sig.now + 3600) &&
              "availability_hysteresis" == d.reasons.back(),
          "availability hysteresis keeps protected content during grace");
    sig.availability_grace_until = static_cast<uint64_t>(sig.now - 1);
    d = evaluateRetention(policy, sig);
    CHECK(!d.availability_hold && d.evict_allowed,
          "availability hysteresis releases content after grace expires");
    sig.availability_grace_until = 0;
    // Deterministic jitter shifts the effective protected floor per node.
    sig.observed_complete_replicas = 2;
    sig.availability_jitter_offset = -1;
    d = evaluateRetention(policy, sig);
    CHECK(!d.availability_hold && d.evict_allowed,
          "negative availability jitter lowers effective floor");
    sig.availability_jitter_offset = 1;
    d = evaluateRetention(policy, sig);
    CHECK(d.availability_hold && !d.evict_allowed,
          "positive availability jitter raises effective floor");
    sig.availability_jitter_offset = 0;
    sig.observed_complete_replicas = 1;
    d = evaluateRetention(policy, sig);
    CHECK(d.availability_hold && d.availability_hold_until ==
              static_cast<uint64_t>(sig.now + policy.availability_hysteresis_seconds),
          "floor violation records hysteresis grace deadline");

    // Share propagation tiers: a share by an endorsed contact outranks a
    // shared-by-regular path and extends a regular author's post.
    sig = base;
    sig.author_relation = RetentionRelation::Unknown;
    sig.share_relation = RetentionRelation::SharedByEndorsed;
    sig.now = t0 + 50 * day;
    d = evaluateRetention(policy, sig);
    CHECK(d.keep && !d.evict_allowed && d.priority == 60,
          "shared-by-endorsed post gets 60-day retention and priority");
    sig.share_relation = RetentionRelation::SharedByRegular;
    sig.now = t0 + 15 * day;
    d = evaluateRetention(policy, sig);
    CHECK(d.evict_allowed, "shared-by-regular expires after 14 days");

    // Engagement: share/comment/positive reaction extend and fetch; negative
    // content reaction is neutral.
    sig = base;
    sig.author_relation = RetentionRelation::RegularContact;
    sig.now = t0 + 40 * day;
    d = evaluateRetention(policy, sig);
    CHECK(d.evict_allowed, "baseline regular post expired before reaction");
    sig.negative_content_reaction = true;
    RetentionDecision neg_content = evaluateRetention(policy, sig);
    CHECK(neg_content.retain_until == d.retain_until &&
              neg_content.priority == d.priority && !neg_content.auto_fetch,
          "negative content reaction is neutral for retention");
    sig = base;
    sig.author_relation = RetentionRelation::RegularContact;
    sig.positive_content_reaction = true;
    sig.positive_reaction_ts = t0 + 20 * day;
    sig.now = t0 + 45 * day;
    d = evaluateRetention(policy, sig);
    CHECK(d.keep && d.auto_fetch && d.priority >= 55 &&
              d.retain_until == static_cast<uint64_t>(t0 + 20 * day + 30 * day),
          "positive content reaction extends and auto-fetches media");
    sig = base;
    sig.author_relation = RetentionRelation::Unknown;
    sig.commented_by_user = true;
    sig.commented_ts = t0 + 10 * day;
    sig.now = t0 + 65 * day;
    d = evaluateRetention(policy, sig);
    CHECK(d.keep && d.auto_fetch && d.priority >= 60 &&
              d.retain_until == static_cast<uint64_t>(t0 + 10 * day + 60 * day),
          "commented post extends retention from comment time");
    sig.shared_by_user = true;
    sig.shared_by_user_ts = t0 + 12 * day;
    sig.now = t0 + 170 * day;
    d = evaluateRetention(policy, sig);
    CHECK(d.keep && static_cast<uint64_t>(t0 + 12 * day + 180 * day) == d.retain_until,
          "user share extends retention independently");

    // Negative post assessment shortens unprotected posts but never own or
    // endorsed ones; it also disables auto-fetch.
    sig = base;
    sig.author_relation = RetentionRelation::RegularContact;
    sig.negative_post_assessment = true;
    sig.negative_assessment_ts = t0 + 2 * day;
    sig.now = t0 + 3 * day;
    d = evaluateRetention(policy, sig);
    CHECK(d.evict_allowed && d.priority == policy.negative_assessment_priority &&
              !d.auto_fetch &&
              d.retain_until == static_cast<uint64_t>(t0 + 3 * day),
          "negative post assessment shortens unprotected post and stops fetch");
    sig = base;
    sig.author_relation = RetentionRelation::EndorsedContact;
    sig.negative_post_assessment = true;
    sig.negative_assessment_ts = t0 + 2 * day;
    sig.now = t0 + 3 * day;
    d = evaluateRetention(policy, sig);
    CHECK(!d.evict_allowed && d.retain_until == static_cast<uint64_t>(t0 + 90 * day),
          "negative assessment does not shorten endorsed contact retention");
    sig = base;
    sig.author_relation = RetentionRelation::RegularContact;
    sig.commented_by_user = true;
    sig.commented_ts = t0 + 5 * day;
    sig.negative_post_assessment = true;
    sig.negative_assessment_ts = t0 + 6 * day;
    sig.now = t0 + 7 * day;
    d = evaluateRetention(policy, sig);
    CHECK(d.keep && d.auto_fetch &&
              d.retain_until == static_cast<uint64_t>(t0 + 5 * day + 60 * day),
          "active user comment overrides negative assessment shortening");

    // Policy opt-out and overrides.
    RetentionPolicy opt_out = policy;
    opt_out.auto_fetch_on_comment = false;
    sig = base;
    sig.author_relation = RetentionRelation::RegularContact;
    sig.commented_by_user = true;
    sig.commented_ts = t0 + 10 * day;
    sig.now = t0 + 20 * day;
    d = evaluateRetention(opt_out, sig);
    CHECK(!d.auto_fetch, "auto_fetch_on_comment opt-out prevents media fetch");

    RetentionOverride post_ov;
    post_ov.set = true;
    post_ov.stop_seeding = true;
    sig = base;
    sig.author_relation = RetentionRelation::EndorsedContact;
    sig.now = t0 + 1 * day;
    d = evaluateRetention(policy, sig, &post_ov, nullptr);
    CHECK(d.stop_seeding && !d.keep && d.evict_allowed && !d.auto_fetch,
          "post stop_seeding override overrides tier protection");
    RetentionOverride pin_ov;
    pin_ov.set = true;
    pin_ov.pin = true;
    sig = base;
    sig.author_relation = RetentionRelation::Unknown;
    sig.negative_post_assessment = true;
    sig.negative_assessment_ts = t0 + 1 * day;
    sig.now = t0 + 50 * day;
    d = evaluateRetention(policy, sig, &pin_ov, nullptr);
    CHECK(!d.evict_allowed && d.keep && d.retain_until == 0 &&
              d.protected_item && d.auto_fetch,
          "post pin override beats negative assessment and expiry");
    RetentionOverride author_ov;
    author_ov.set = true;
    author_ov.has_priority = true;
    author_ov.priority = 77;
    author_ov.has_auto_fetch = true;
    author_ov.auto_fetch = false;
    author_ov.has_expires_at = true;
    author_ov.expires_at = t0 + 5 * day;
    sig = base;
    sig.author_relation = RetentionRelation::Unknown;
    sig.now = t0 + 2 * day;
    d = evaluateRetention(policy, sig, nullptr, &author_ov);
    CHECK(d.priority == 77 && !d.auto_fetch && d.keep &&
              d.retain_until == static_cast<uint64_t>(t0 + 5 * day),
          "author override adjusts priority/auto-fetch/expiry");
    RetentionOverride post_priority;
    post_priority.set = true;
    post_priority.has_priority = true;
    post_priority.priority = 99;
    d = evaluateRetention(policy, sig, &post_priority, &author_ov);
    CHECK(d.priority == 99 && d.retain_until == static_cast<uint64_t>(t0 + 5 * day),
          "post override overrides author priority");

    // Partial policy JSON update and override clear/parse.
    peeria::json::Value patch;
    CHECK(peeria::json::parse(
              "{\"tiers\":{\"regular_contact\":{\"ttl_seconds\":12345}},"
              "\"auto_fetch_on_share\":false}",
              patch),
          "policy patch parses");
    RetentionPolicy patched = policy;
    CHECK(applyRetentionPolicyJson(patch, patched, err) &&
              patched.regular_contact.ttl_seconds == 12345 &&
              patched.endorsed_contact.ttl_seconds == 90 * day &&
              !patched.auto_fetch_on_share,
          "partial policy JSON update preserves unspecified defaults");
    peeria::json::Value clear_json;
    CHECK(peeria::json::parse("{\"clear\":true}", clear_json),
          "clear override JSON parses");
    RetentionOverride cleared_ov;
    bool cleared = false;
    CHECK(applyRetentionOverrideJson(clear_json, cleared_ov, cleared, err) &&
              cleared && !cleared_ov.set,
          "override clear directive resets override");
    peeria::json::Value bad_patch;
    CHECK(peeria::json::parse(
              "{\"tiers\":{\"own\":{\"ttl_seconds\":-5}}}", bad_patch) &&
              !applyRetentionPolicyJson(bad_patch, patched, err),
          "negative ttl rejected in policy JSON");
    peeria::json::Value availability_patch;
    CHECK(peeria::json::parse(
              "{\"availability_freshness_seconds\":600,"
              "\"availability_hysteresis_seconds\":300,"
              "\"availability_jitter_percent\":20}",
              availability_patch) &&
              applyRetentionPolicyJson(availability_patch, patched, err) &&
              patched.availability_freshness_seconds == 600 &&
              patched.availability_hysteresis_seconds == 300 &&
              patched.availability_jitter_percent == 20,
          "availability policy fields update from JSON");
    peeria::json::Value bad_jitter;
    CHECK(peeria::json::parse(
              "{\"availability_jitter_percent\":90}", bad_jitter) &&
              !applyRetentionPolicyJson(bad_jitter, patched, err),
          "availability jitter outside 0-50 rejected");
    peeria::json::Value peer_patch;
    CHECK(peeria::json::parse(
              "{\"peer_review_in_retention\":true,"
              "\"peer_review_negative_threshold\":3}", peer_patch) &&
              applyRetentionPolicyJson(peer_patch, patched, err) &&
              patched.peer_review_in_retention &&
              patched.peer_review_negative_threshold == 3,
          "peer-review retention policy fields update");
    peeria::json::Value bad_peer_policy;
    CHECK(peeria::json::parse(
              "{\"peer_review_negative_threshold\":0}", bad_peer_policy) &&
              !applyRetentionPolicyJson(bad_peer_policy, patched, err),
          "peer-review threshold validates range");

    // Comment-only attachment collections: owned copies stay protected while
    // remote cached copies expire on the explicit-load cache TTL and are never
    // auto-fetched, even if ordinary comment engagement would auto-fetch.
    sig = base;
    sig.author_relation = RetentionRelation::Own;
    sig.comment_attachment = true;
    sig.comment_attachment_ts = t0;
    sig.now = t0 + 100;
    d = evaluateRetention(policy, sig);
    CHECK(d.keep && !d.evict_allowed && d.retain_until == 0 &&
              d.protected_item && !d.auto_fetch &&
              d.min_complete_replicas == 0 &&
              std::find(d.reasons.begin(), d.reasons.end(),
                        "comment_attachment") != d.reasons.end(),
          "owned comment attachment is protected without auto-fetch");
    sig = base;
    sig.author_relation = RetentionRelation::Unknown;
    sig.comment_attachment = true;
    sig.comment_attachment_ts = t0;
    sig.now = t0 + 10 * day;
    d = evaluateRetention(policy, sig);
    CHECK(d.keep && !d.evict_allowed && !d.auto_fetch &&
              d.priority == policy.comment_attachment_priority &&
              d.retain_until ==
                  static_cast<uint64_t>(t0 +
                                        policy.comment_attachment_retention_seconds) &&
              std::find(d.reasons.begin(), d.reasons.end(),
                        "comment_attachment:explicit_load_only") !=
                  d.reasons.end(),
          "cached remote comment attachment follows explicit-load TTL and priority");
    sig.now = t0 + 31 * day;
    d = evaluateRetention(policy, sig);
    CHECK(d.evict_allowed && !d.keep && !d.auto_fetch &&
              d.min_complete_replicas == 0,
          "cached remote comment attachment expires after cache TTL");
    sig = base;
    sig.author_relation = RetentionRelation::RegularContact;
    sig.comment_attachment = true;
    sig.comment_attachment_ts = t0 + 5 * day;
    sig.commented_by_user = true;
    sig.commented_ts = t0 + 5 * day;
    sig.now = t0 + 20 * day;
    d = evaluateRetention(policy, sig);
    CHECK(d.keep && d.priority >= policy.commented_priority && !d.auto_fetch &&
              d.retain_until ==
                  static_cast<uint64_t>(t0 + 5 * day +
                                        policy.commented_retention_seconds),
          "own comment referencing shared media retains it without auto-fetch");
    RetentionOverride attachment_pin;
    attachment_pin.set = true;
    attachment_pin.pin = true;
    sig = base;
    sig.author_relation = RetentionRelation::Unknown;
    sig.comment_attachment = true;
    sig.comment_attachment_ts = t0;
    sig.now = t0 + 90 * day;
    d = evaluateRetention(policy, sig, nullptr, &attachment_pin);
    CHECK(d.keep && !d.evict_allowed && d.retain_until == 0 && d.auto_fetch,
          "explicit pin override can protect a comment attachment");
    peeria::json::Value comment_patch;
    CHECK(peeria::json::parse(
              "{\"comment_attachment_retention_seconds\":1234,"
              "\"comment_attachment_priority\":-3}",
              comment_patch) &&
              applyRetentionPolicyJson(comment_patch, patched, err) &&
              patched.comment_attachment_retention_seconds == 1234 &&
              patched.comment_attachment_priority == -3,
          "comment attachment policy fields update from JSON");

    // Reaction/assessment classifiers.
    CHECK(isPositiveContentReaction("❤️") &&
              isPositiveContentReaction("like") &&
              isNegativeContentReaction("👎") &&
              !isPositiveContentReaction("😢"),
          "content reaction classification");
    CHECK(isPositivePostAssessment("trust") &&
              isNegativePostAssessment("doubt") &&
              isNegativePostAssessment("spam") &&
              !isPositivePostAssessment("spam"),
          "post assessment classification");

    if (failures == 0)
        std::printf("test_retention_policy: all checks passed\n");
    return failures ? 1 : 0;
}
