#include "retention.h"
#include "catalog_protocol.h"

#include <algorithm>
#include <cctype>
#include <sstream>

namespace peeria {
namespace catalog {

namespace {

constexpr uint64_t kDay = 86400;
constexpr uint64_t kHour = 3600;

std::string lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

void appendTierJson(std::ostringstream &out, const char *name,
                    const RetentionTierPolicy &tier)
{
    out << json::quote(name) << ":{\"ttl_seconds\":" << tier.ttl_seconds
        << ",\"priority\":" << tier.priority
        << ",\"protected_tier\":" << (tier.protected_tier ? "true" : "false")
        << ",\"auto_fetch\":" << (tier.auto_fetch ? "true" : "false")
        << ",\"min_complete_replicas\":" << tier.min_complete_replicas
        << "}";
}

void appendOverrideJson(std::ostringstream &out, const RetentionOverride &ov)
{
    out << "{";
    bool first = true;
    auto sep = [&]() {
        if (!first) out << ",";
        first = false;
    };
    if (ov.pin) {
        sep();
        out << "\"pin\":true";
    }
    if (ov.stop_seeding) {
        sep();
        out << "\"stop_seeding\":true";
    }
    if (ov.has_priority) {
        sep();
        out << "\"priority\":" << ov.priority;
    }
    if (ov.has_auto_fetch) {
        sep();
        out << "\"auto_fetch\":" << (ov.auto_fetch ? "true" : "false");
    }
    if (ov.has_ttl) {
        sep();
        out << "\"ttl_seconds\":" << ov.ttl_seconds;
    }
    if (ov.has_expires_at) {
        sep();
        out << "\"expires_at\":" << ov.expires_at;
    }
    out << "}";
}

void appendConflictJson(std::ostringstream &out, const RetentionConflict &c)
{
    out << "{\"scope\":" << json::quote(c.scope)
        << ",\"id\":" << json::quote(c.id)
        << ",\"field\":" << json::quote(c.field)
        << ",\"local_value\":" << json::quote(c.local_value)
        << ",\"remote_value\":" << json::quote(c.remote_value)
        << ",\"local_updated_at\":" << c.local_updated_at
        << ",\"remote_updated_at\":" << c.remote_updated_at
        << ",\"kept_remote\":" << (c.kept_remote ? "true" : "false")
        << ",\"detected_at\":" << c.detected_at << "}";
}

bool sameConflict(const RetentionConflict &a, const RetentionConflict &b)
{
    return a.scope == b.scope && a.id == b.id && a.field == b.field &&
           a.local_value == b.local_value &&
           a.remote_value == b.remote_value &&
           a.kept_remote == b.kept_remote;
}

void appendConflictIfNew(std::vector<RetentionConflict> &list,
                         const RetentionConflict &conflict, bool &added)
{
    for (const RetentionConflict &existing : list) {
        if (sameConflict(existing, conflict))
            return;
    }
    list.push_back(conflict);
    added = true;
    if (list.size() > 50)
        list.erase(list.begin(), list.begin() + (list.size() - 50));
}

std::string retentionCoreFingerprint(const RetentionSettings &settings)
{
    std::ostringstream out;
    out << retentionPolicyToJson(settings.policy) << "|author:{";
    bool first = true;
    for (const auto &kv : settings.author_overrides) {
        if (!first) out << ",";
        first = false;
        out << json::quote(kv.first) << ":";
        appendOverrideJson(out, kv.second);
    }
    out << "}|post:{";
    first = true;
    for (const auto &kv : settings.post_overrides) {
        if (!first) out << ",";
        first = false;
        out << json::quote(kv.first) << ":";
        appendOverrideJson(out, kv.second);
    }
    out << "}";
    return out.str();
}

void collectOverrideConflicts(
    const RetentionSettings &local, const RetentionSettings &remote,
    bool kept_remote, bool include_local_only, bool include_remote_only,
    uint64_t now, std::vector<RetentionConflict> &out)
{
    auto collectScope = [&](const char *scope,
                            const std::map<std::string, RetentionOverride> &lm,
                            const std::map<std::string, RetentionOverride> &rm) {
        std::vector<std::string> keys;
        for (const auto &kv : lm) keys.push_back(kv.first);
        for (const auto &kv : rm) {
            if (lm.find(kv.first) == lm.end())
                keys.push_back(kv.first);
        }
        std::sort(keys.begin(), keys.end());
        for (const std::string &key : keys) {
            const auto lit = lm.find(key);
            const auto rit = rm.find(key);
            const std::string lv = lit == lm.end()
                                       ? std::string()
                                       : retentionOverrideToJson(lit->second);
            const std::string rv = rit == rm.end()
                                       ? std::string()
                                       : retentionOverrideToJson(rit->second);
            if (lv == rv)
                continue;
            if (lit == lm.end() && !include_remote_only)
                continue;
            if (rit == rm.end() && !include_local_only)
                continue;
            RetentionConflict c;
            c.scope = scope;
            c.id = key;
            c.field = "override";
            c.local_value = lv;
            c.remote_value = rv;
            c.local_updated_at = local.updated_at;
            c.remote_updated_at = remote.updated_at;
            c.kept_remote = kept_remote;
            c.detected_at = now;
            out.push_back(std::move(c));
        }
    };
    collectScope("post", local.post_overrides, remote.post_overrides);
    collectScope("author", local.author_overrides, remote.author_overrides);
}

bool applyTierJson(const json::Value &root, RetentionTierPolicy &tier,
                   const std::string &label, std::string &error)
{
    if (!root.isObject()) {
        error = label + " must be an object";
        return false;
    }
    if (root.has("ttl_seconds")) {
        const long long v = root.getInt("ttl_seconds", -1);
        if (v < 0) {
            error = label + ".ttl_seconds must be >= 0";
            return false;
        }
        tier.ttl_seconds = static_cast<uint64_t>(v);
    }
    if (root.has("priority"))
        tier.priority = static_cast<int>(root.getInt("priority", tier.priority));
    if (root.has("protected_tier"))
        tier.protected_tier = root.getBool("protected_tier", tier.protected_tier);
    if (root.has("auto_fetch"))
        tier.auto_fetch = root.getBool("auto_fetch", tier.auto_fetch);
    if (root.has("min_complete_replicas")) {
        const long long v = root.getInt("min_complete_replicas", -1);
        if (v < 0) {
            error = label + ".min_complete_replicas must be >= 0";
            return false;
        }
        tier.min_complete_replicas = static_cast<uint64_t>(v);
    }
    return true;
}

const RetentionTierPolicy *tierFor(const RetentionPolicy &policy,
                                   RetentionRelation relation)
{
    switch (relation) {
    case RetentionRelation::Own: return &policy.own;
    case RetentionRelation::EndorsedContact: return &policy.endorsed_contact;
    case RetentionRelation::RegularContact: return &policy.regular_contact;
    case RetentionRelation::SharedByEndorsed: return &policy.shared_by_endorsed;
    case RetentionRelation::SharedByRegular: return &policy.shared_by_regular;
    case RetentionRelation::Unknown: return &policy.unknown;
    }
    return &policy.unknown;
}

int tierScore(const RetentionTierPolicy &tier)
{
    if (tier.protected_tier)
        return 1000000 + tier.priority;
    return tier.priority;
}

bool tierBetter(const RetentionTierPolicy &a, const RetentionTierPolicy &b)
{
    const int sa = tierScore(a);
    const int sb = tierScore(b);
    if (sa != sb)
        return sa > sb;
    if (a.ttl_seconds == 0 && b.ttl_seconds != 0)
        return true;
    if (a.ttl_seconds != b.ttl_seconds)
        return a.ttl_seconds > b.ttl_seconds;
    return false;
}

void extendUntil(RetentionDecision &decision, uint64_t until)
{
    if (until == 0) {
        decision.retain_until = 0;
        return;
    }
    if (decision.retain_until == 0)
        return;
    if (until > decision.retain_until)
        decision.retain_until = until;
}

void shortenUntil(RetentionDecision &decision, uint64_t until)
{
    if (decision.retain_until == 0) {
        decision.retain_until = until;
        return;
    }
    if (until != 0 && until < decision.retain_until)
        decision.retain_until = until;
}

int64_t eventTimestamp(int64_t ts, int64_t post_ts, int64_t now)
{
    if (ts > 0)
        return ts;
    if (post_ts > 0)
        return post_ts;
    return now;
}

uint64_t durationUntil(int64_t ts, uint64_t duration)
{
    if (duration == 0)
        return 0; /* indefinite */
    if (ts <= 0)
        return 0;
    return static_cast<uint64_t>(ts) + duration;
}

void applyOverride(const RetentionOverride &ov, const std::string &label,
                   RetentionDecision &decision, int64_t post_ts)
{
    if (!ov.set)
        return;
    if (ov.pin) {
        decision.retain_until = 0;
        decision.protected_item = true;
        decision.stop_seeding = false;
        decision.auto_fetch = true;
        decision.reasons.push_back(label + ":pin");
    }
    if (ov.stop_seeding) {
        decision.stop_seeding = true;
        decision.auto_fetch = false;
        decision.protected_item = false;
        decision.reasons.push_back(label + ":stop_seeding");
    }
    if (ov.has_ttl) {
        if (ov.ttl_seconds == 0)
            decision.retain_until = 0;
        else
            decision.retain_until =
                static_cast<uint64_t>(std::max<int64_t>(0, post_ts)) +
                ov.ttl_seconds;
        decision.reasons.push_back(label + ":ttl_override");
    }
    if (ov.has_expires_at) {
        decision.retain_until =
            ov.expires_at <= 0 ? 0 : static_cast<uint64_t>(ov.expires_at);
        decision.reasons.push_back(label + ":expires_override");
    }
    if (ov.has_priority) {
        decision.priority = ov.priority;
        decision.reasons.push_back(label + ":priority_override");
    }
    if (ov.has_auto_fetch) {
        decision.auto_fetch = ov.auto_fetch;
        decision.reasons.push_back(label + ":auto_fetch_override");
    }
}

} // namespace

const char *retentionRelationName(RetentionRelation relation)
{
    switch (relation) {
    case RetentionRelation::Own: return "own";
    case RetentionRelation::EndorsedContact: return "endorsed_contact";
    case RetentionRelation::RegularContact: return "regular_contact";
    case RetentionRelation::SharedByEndorsed: return "shared_by_endorsed";
    case RetentionRelation::SharedByRegular: return "shared_by_regular";
    case RetentionRelation::Unknown: return "unknown";
    }
    return "unknown";
}

bool retentionRelationFromName(const std::string &name, RetentionRelation &out)
{
    const std::string n = lower(name);
    if (n == "own") out = RetentionRelation::Own;
    else if (n == "endorsed_contact" || n == "endorsed")
        out = RetentionRelation::EndorsedContact;
    else if (n == "regular_contact" || n == "regular" || n == "contact")
        out = RetentionRelation::RegularContact;
    else if (n == "shared_by_endorsed")
        out = RetentionRelation::SharedByEndorsed;
    else if (n == "shared_by_regular")
        out = RetentionRelation::SharedByRegular;
    else if (n == "unknown") out = RetentionRelation::Unknown;
    else return false;
    return true;
}

RetentionPolicy defaultRetentionPolicy()
{
    RetentionPolicy p;
    p.own = {0, 100, true, true, 3};
    p.endorsed_contact = {90 * kDay, 80, true, true, 3};
    p.regular_contact = {30 * kDay, 50, false, false, 0};
    p.shared_by_endorsed = {60 * kDay, 60, false, false, 0};
    p.shared_by_regular = {14 * kDay, 30, false, false, 0};
    p.unknown = {7 * kDay, 10, false, false, 0};

    p.shared_retention_seconds = 180 * kDay;
    p.commented_retention_seconds = 60 * kDay;
    p.comment_attachment_retention_seconds = 30 * kDay;
    p.positive_reaction_retention_seconds = 30 * kDay;
    p.positive_assessment_retention_seconds = 30 * kDay;
    p.negative_assessment_retention_seconds = 1 * kDay;

    p.shared_priority = 70;
    p.commented_priority = 60;
    p.comment_attachment_priority = 8;
    p.positive_reaction_priority = 55;
    p.positive_assessment_priority = 45;
    p.negative_assessment_priority = 5;

    p.auto_fetch_on_share = true;
    p.auto_fetch_on_comment = true;
    p.auto_fetch_on_positive_reaction = true;
    p.negative_content_reaction_neutral = true;
    p.availability_freshness_seconds = 30 * 60;
    p.availability_hysteresis_seconds = 6 * kHour;
    p.availability_jitter_percent = 10;
    p.peer_review_in_retention = false;
    p.peer_review_negative_threshold = 2;
    return p;
}

RetentionSettings defaultRetentionSettings()
{
    RetentionSettings s;
    s.version = 1;
    s.policy = defaultRetentionPolicy();
    return s;
}

std::string retentionPolicyToJson(const RetentionPolicy &policy)
{
    std::ostringstream out;
    out << "{\"tiers\":{";
    appendTierJson(out, "own", policy.own);
    out << ",";
    appendTierJson(out, "endorsed_contact", policy.endorsed_contact);
    out << ",";
    appendTierJson(out, "regular_contact", policy.regular_contact);
    out << ",";
    appendTierJson(out, "shared_by_endorsed", policy.shared_by_endorsed);
    out << ",";
    appendTierJson(out, "shared_by_regular", policy.shared_by_regular);
    out << ",";
    appendTierJson(out, "unknown", policy.unknown);
    out << "},\"shared_retention_seconds\":"
        << policy.shared_retention_seconds
        << ",\"commented_retention_seconds\":"
        << policy.commented_retention_seconds
        << ",\"comment_attachment_retention_seconds\":"
        << policy.comment_attachment_retention_seconds
        << ",\"positive_reaction_retention_seconds\":"
        << policy.positive_reaction_retention_seconds
        << ",\"positive_assessment_retention_seconds\":"
        << policy.positive_assessment_retention_seconds
        << ",\"negative_assessment_retention_seconds\":"
        << policy.negative_assessment_retention_seconds
        << ",\"shared_priority\":" << policy.shared_priority
        << ",\"commented_priority\":" << policy.commented_priority
        << ",\"comment_attachment_priority\":"
        << policy.comment_attachment_priority
        << ",\"positive_reaction_priority\":"
        << policy.positive_reaction_priority
        << ",\"positive_assessment_priority\":"
        << policy.positive_assessment_priority
        << ",\"negative_assessment_priority\":"
        << policy.negative_assessment_priority
        << ",\"auto_fetch_on_share\":"
        << (policy.auto_fetch_on_share ? "true" : "false")
        << ",\"auto_fetch_on_comment\":"
        << (policy.auto_fetch_on_comment ? "true" : "false")
        << ",\"auto_fetch_on_positive_reaction\":"
        << (policy.auto_fetch_on_positive_reaction ? "true" : "false")
        << ",\"negative_content_reaction_neutral\":"
        << (policy.negative_content_reaction_neutral ? "true" : "false")
        << ",\"availability_freshness_seconds\":"
        << policy.availability_freshness_seconds
        << ",\"availability_hysteresis_seconds\":"
        << policy.availability_hysteresis_seconds
        << ",\"availability_jitter_percent\":"
        << policy.availability_jitter_percent
        << ",\"peer_review_in_retention\":"
        << (policy.peer_review_in_retention ? "true" : "false")
        << ",\"peer_review_negative_threshold\":"
        << policy.peer_review_negative_threshold
        << "}";
    return out.str();
}

std::string retentionSettingsToJson(const RetentionSettings &settings)
{
    std::ostringstream out;
    out << "{\"v\":" << settings.version
        << ",\"updated_at\":" << settings.updated_at << ",\"policy\":"
        << retentionPolicyToJson(settings.policy) << ",\"author_overrides\":{";
    bool first = true;
    for (const auto &kv : settings.author_overrides) {
        if (!first) out << ",";
        first = false;
        out << json::quote(kv.first) << ":";
        appendOverrideJson(out, kv.second);
    }
    out << "},\"post_overrides\":{";
    first = true;
    for (const auto &kv : settings.post_overrides) {
        if (!first) out << ",";
        first = false;
        out << json::quote(kv.first) << ":";
        appendOverrideJson(out, kv.second);
    }
    out << "},\"conflicts\":[";
    first = true;
    for (const RetentionConflict &c : settings.conflicts) {
        if (!first) out << ",";
        first = false;
        appendConflictJson(out, c);
    }
    out << "]}";
    return out.str();
}

std::string retentionOverrideToJson(const RetentionOverride &override)
{
    std::ostringstream out;
    appendOverrideJson(out, override);
    return out.str();
}

bool retentionOverrideIsEmpty(const RetentionOverride &override)
{
    return !override.pin && !override.stop_seeding &&
           !override.has_priority && !override.has_auto_fetch &&
           !override.has_ttl && !override.has_expires_at;
}

bool applyRetentionPolicyJson(const json::Value &root, RetentionPolicy &policy,
                              std::string &error)
{
    if (!root.isObject()) {
        error = "retention policy must be a JSON object";
        return false;
    }
    if (const json::Value *tiers = root.get("tiers")) {
        if (!tiers->isObject()) {
            error = "policy.tiers must be an object";
            return false;
        }
        for (const auto &kv : tiers->object) {
            RetentionRelation rel;
            if (!retentionRelationFromName(kv.first, rel)) {
                error = "unknown retention tier: " + kv.first;
                return false;
            }
            RetentionTierPolicy *tier = nullptr;
            switch (rel) {
            case RetentionRelation::Own: tier = &policy.own; break;
            case RetentionRelation::EndorsedContact:
                tier = &policy.endorsed_contact; break;
            case RetentionRelation::RegularContact:
                tier = &policy.regular_contact; break;
            case RetentionRelation::SharedByEndorsed:
                tier = &policy.shared_by_endorsed; break;
            case RetentionRelation::SharedByRegular:
                tier = &policy.shared_by_regular; break;
            case RetentionRelation::Unknown: tier = &policy.unknown; break;
            }
            if (!applyTierJson(kv.second, *tier, "policy.tiers." + kv.first,
                               error))
                return false;
        }
    }
    auto applyU64 = [&](const char *key, uint64_t &out) -> bool {
        if (!root.has(key))
            return true;
        const long long v = root.getInt(key, -1);
        if (v < 0) {
            error = std::string("policy.") + key + " must be >= 0";
            return false;
        }
        out = static_cast<uint64_t>(v);
        return true;
    };
    auto applyInt = [&](const char *key, int &out) {
        if (root.has(key))
            out = static_cast<int>(root.getInt(key, out));
    };
    auto applyBool = [&](const char *key, bool &out) {
        if (root.has(key))
            out = root.getBool(key, out);
    };
    if (!applyU64("shared_retention_seconds", policy.shared_retention_seconds) ||
        !applyU64("commented_retention_seconds",
                  policy.commented_retention_seconds) ||
        !applyU64("comment_attachment_retention_seconds",
                  policy.comment_attachment_retention_seconds) ||
        !applyU64("positive_reaction_retention_seconds",
                  policy.positive_reaction_retention_seconds) ||
        !applyU64("positive_assessment_retention_seconds",
                  policy.positive_assessment_retention_seconds) ||
        !applyU64("negative_assessment_retention_seconds",
                  policy.negative_assessment_retention_seconds) ||
        !applyU64("availability_freshness_seconds",
                  policy.availability_freshness_seconds) ||
        !applyU64("availability_hysteresis_seconds",
                  policy.availability_hysteresis_seconds))
        return false;
    applyInt("shared_priority", policy.shared_priority);
    applyInt("commented_priority", policy.commented_priority);
    applyInt("comment_attachment_priority",
             policy.comment_attachment_priority);
    applyInt("positive_reaction_priority", policy.positive_reaction_priority);
    applyInt("positive_assessment_priority",
             policy.positive_assessment_priority);
    applyInt("negative_assessment_priority", policy.negative_assessment_priority);
    applyBool("auto_fetch_on_share", policy.auto_fetch_on_share);
    applyBool("auto_fetch_on_comment", policy.auto_fetch_on_comment);
    applyBool("auto_fetch_on_positive_reaction",
              policy.auto_fetch_on_positive_reaction);
    applyBool("negative_content_reaction_neutral",
              policy.negative_content_reaction_neutral);
    if (root.has("availability_jitter_percent")) {
        const long long j = root.getInt("availability_jitter_percent", 0);
        if (j < 0 || j > 50) {
            error = "policy.availability_jitter_percent must be between 0 and 50";
            return false;
        }
        policy.availability_jitter_percent = static_cast<int>(j);
    }
    applyBool("peer_review_in_retention", policy.peer_review_in_retention);
    if (root.has("peer_review_negative_threshold")) {
        const long long th = root.getInt("peer_review_negative_threshold", 2);
        if (th < 1 || th > 100) {
            error = "policy.peer_review_negative_threshold must be between 1 and 100";
            return false;
        }
        policy.peer_review_negative_threshold = static_cast<int>(th);
    }
    return true;
}

bool applyRetentionOverrideJson(const json::Value &root,
                                RetentionOverride &override, bool &cleared,
                                std::string &error)
{
    cleared = false;
    if (!root.isObject()) {
        error = "retention override must be a JSON object";
        return false;
    }
    if (root.getBool("clear", false)) {
        cleared = true;
        override = RetentionOverride();
        return true;
    }
    override.set = true;
    if (root.has("pin"))
        override.pin = root.getBool("pin", override.pin);
    if (root.has("stop_seeding"))
        override.stop_seeding = root.getBool("stop_seeding", override.stop_seeding);
    if (root.has("priority")) {
        override.priority = static_cast<int>(root.getInt("priority", 0));
        override.has_priority = true;
    }
    if (root.has("auto_fetch")) {
        override.auto_fetch = root.getBool("auto_fetch", false);
        override.has_auto_fetch = true;
    }
    if (root.has("ttl_seconds")) {
        const long long v = root.getInt("ttl_seconds", -1);
        if (v < 0) {
            error = "ttl_seconds must be >= 0";
            return false;
        }
        override.ttl_seconds = static_cast<uint64_t>(v);
        override.has_ttl = true;
    }
    if (root.has("expires_at")) {
        override.expires_at = root.getInt("expires_at", 0);
        override.has_expires_at = true;
    }
    return true;
}

bool parseRetentionSettingsValue(const json::Value &root,
                                 RetentionSettings &out, std::string &error)
{
    error.clear();
    RetentionSettings parsed = defaultRetentionSettings();
    if (!root.isObject()) {
        error = "retention settings must be a JSON object";
        return false;
    }
    parsed.version = static_cast<int>(root.getInt("v", 1));
    const long long updated = root.getInt("updated_at", 0);
    parsed.updated_at = updated > 0 ? static_cast<uint64_t>(updated) : 0;
    if (const json::Value *policy = root.get("policy")) {
        if (!applyRetentionPolicyJson(*policy, parsed.policy, error))
            return false;
    }
    auto parseOverrides = [&](const char *key,
                              std::map<std::string, RetentionOverride> &dest)
        -> bool {
        const json::Value *obj = root.get(key);
        if (!obj)
            return true;
        if (!obj->isObject()) {
            error = std::string(key) + " must be an object";
            return false;
        }
        dest.clear();
        for (const auto &kv : obj->object) {
            const std::string id = lower(kv.first);
            if (!isHex(id, 64)) {
                error = std::string(key) + " keys must be 64 hex";
                return false;
            }
            RetentionOverride ov;
            bool cleared = false;
            if (!applyRetentionOverrideJson(kv.second, ov, cleared, error))
                return false;
            if (!cleared)
                dest[id] = ov;
        }
        return true;
    };
    if (!parseOverrides("author_overrides", parsed.author_overrides) ||
        !parseOverrides("post_overrides", parsed.post_overrides))
        return false;
    parsed.conflicts.clear();
    if (const json::Value *conflicts = root.get("conflicts")) {
        if (!conflicts->isArray()) {
            error = "conflicts must be an array";
            return false;
        }
        for (const json::Value &item : conflicts->array) {
            if (!item.isObject())
                continue;
            RetentionConflict c;
            c.scope = lower(item.getString("scope", ""));
            if (c.scope != "post" && c.scope != "author")
                continue;
            c.id = lower(item.getString("id", ""));
            if (!isHex(c.id, 64))
                continue;
            c.field = item.getString("field", "override");
            c.local_value = item.getString("local_value", "");
            c.remote_value = item.getString("remote_value", "");
            const long long lu = item.getInt("local_updated_at", 0);
            const long long ru = item.getInt("remote_updated_at", 0);
            const long long da = item.getInt("detected_at", 0);
            c.local_updated_at = lu > 0 ? static_cast<uint64_t>(lu) : 0;
            c.remote_updated_at = ru > 0 ? static_cast<uint64_t>(ru) : 0;
            c.kept_remote = item.getBool("kept_remote", false);
            c.detected_at = da > 0 ? static_cast<uint64_t>(da) : 0;
            bool added = false;
            appendConflictIfNew(parsed.conflicts, c, added);
        }
    }
    out = std::move(parsed);
    return true;
}

bool mergeRetentionSettingsSync(RetentionSettings &local,
                                const RetentionSettings &remote,
                                bool local_dirty, uint64_t now,
                                bool &changed, bool &conflicts_added)
{
    changed = false;
    conflicts_added = false;
    const std::string localFp = retentionCoreFingerprint(local);
    const std::string remoteFp = retentionCoreFingerprint(remote);
    const bool coreEqual = localFp == remoteFp;

    if (remote.updated_at > local.updated_at) {
        std::vector<RetentionConflict> merged = remote.conflicts;
        bool propagate = false;
        if (local_dirty && !coreEqual) {
            std::vector<RetentionConflict> fresh;
            collectOverrideConflicts(local, remote, true, true, false, now,
                                     fresh);
            for (const RetentionConflict &c : fresh) {
                bool one = false;
                appendConflictIfNew(merged, c, one);
                if (one)
                    propagate = true;
            }
        }
        RetentionSettings next = remote;
        next.conflicts = std::move(merged);
        if (propagate) {
            conflicts_added = true;
            next.updated_at = std::max(local.updated_at, remote.updated_at) + 1;
        }
        local = std::move(next);
        changed = true;
        return true;
    }

    if (remote.updated_at == local.updated_at) {
        if (coreEqual) {
            bool added = false;
            for (const RetentionConflict &c : remote.conflicts) {
                bool one = false;
                appendConflictIfNew(local.conflicts, c, one);
                if (one)
                    added = true;
            }
            if (added) {
                changed = true;
                conflicts_added = true;
            }
            return true;
        }
        const bool remoteWins = remoteFp > localFp;
        std::vector<RetentionConflict> fresh;
        collectOverrideConflicts(local, remote, remoteWins, true, true, now,
                                 fresh);
        if (remoteWins) {
            std::vector<RetentionConflict> merged = local.conflicts;
            bool added = false;
            for (const RetentionConflict &c : fresh) {
                bool one = false;
                appendConflictIfNew(merged, c, one);
                if (one)
                    added = true;
            }
            for (const RetentionConflict &c : remote.conflicts) {
                bool one = false;
                appendConflictIfNew(merged, c, one);
                if (one)
                    added = true;
            }
            RetentionSettings next = remote;
            next.conflicts = std::move(merged);
            next.updated_at =
                std::max(local.updated_at, remote.updated_at) + 1;
            local = std::move(next);
            changed = true;
            conflicts_added = added;
            return true;
        }
        bool added = false;
        for (const RetentionConflict &c : fresh) {
            bool one = false;
            appendConflictIfNew(local.conflicts, c, one);
            if (one)
                added = true;
        }
        for (const RetentionConflict &c : remote.conflicts) {
            bool one = false;
            appendConflictIfNew(local.conflicts, c, one);
            if (one)
                added = true;
        }
        local.updated_at = std::max(local.updated_at, remote.updated_at) + 1;
        changed = true;
        conflicts_added = added;
        return true;
    }
    return true;
}

bool parseRetentionSettingsJson(const std::string &raw,
                                RetentionSettings &out, std::string &error)
{
    error.clear();
    if (raw.empty()) {
        out = defaultRetentionSettings();
        return true;
    }
    json::Value root;
    if (!json::parse(raw, root, &error)) {
        if (error.empty())
            error = "invalid retention settings JSON";
        return false;
    }
    return parseRetentionSettingsValue(root, out, error);
}

RetentionDecision evaluateRetention(
    const RetentionPolicy &policy, const RetentionPostSignals &post_signals,
    const RetentionOverride *post_override,
    const RetentionOverride *author_override)
{
    RetentionDecision decision;
    const RetentionTierPolicy *author_tier =
        tierFor(policy, post_signals.author_relation);
    const RetentionTierPolicy *share_tier =
        tierFor(policy, post_signals.share_relation);
    const bool share_has_meaning = post_signals.share_relation !=
        RetentionRelation::Unknown;
    const RetentionTierPolicy *chosen = author_tier;
    if (share_has_meaning && tierBetter(*share_tier, *author_tier))
        chosen = share_tier;
    decision.retain_until =
        chosen->ttl_seconds == 0
            ? 0
            : static_cast<uint64_t>(std::max<int64_t>(0, post_signals.post_ts)) +
                  chosen->ttl_seconds;
    decision.priority = chosen->priority;
    decision.protected_item = chosen->protected_tier;
    decision.auto_fetch = chosen->auto_fetch;
    decision.min_complete_replicas = chosen->min_complete_replicas;
    decision.reasons.push_back(std::string("author:") +
                               retentionRelationName(post_signals.author_relation));
    if (share_has_meaning)
        decision.reasons.push_back(std::string("share:") +
                                   retentionRelationName(post_signals.share_relation));

    const int64_t now = post_signals.now;
    const int64_t post_ts = post_signals.post_ts;
    if (post_signals.shared_by_user) {
        const int64_t ts = eventTimestamp(post_signals.shared_by_user_ts, post_ts,
                                          now);
        extendUntil(decision,
                    durationUntil(ts, policy.shared_retention_seconds));
        decision.priority = std::max(decision.priority, policy.shared_priority);
        decision.auto_fetch = decision.auto_fetch || policy.auto_fetch_on_share;
        decision.reasons.push_back("shared_by_user");
    }
    if (post_signals.commented_by_user) {
        const int64_t ts = eventTimestamp(post_signals.commented_ts, post_ts, now);
        extendUntil(decision,
                    durationUntil(ts, policy.commented_retention_seconds));
        decision.priority =
            std::max(decision.priority, policy.commented_priority);
        decision.auto_fetch =
            decision.auto_fetch || policy.auto_fetch_on_comment;
        decision.reasons.push_back("commented_by_user");
    }
    if (post_signals.positive_content_reaction) {
        const int64_t ts = eventTimestamp(post_signals.positive_reaction_ts,
                                          post_ts, now);
        extendUntil(decision, durationUntil(
                                  ts, policy.positive_reaction_retention_seconds));
        decision.priority =
            std::max(decision.priority, policy.positive_reaction_priority);
        decision.auto_fetch =
            decision.auto_fetch || policy.auto_fetch_on_positive_reaction;
        decision.reasons.push_back("positive_content_reaction");
    }
    if (post_signals.negative_content_reaction) {
        /* Neutral by default: disliking the news must not suppress reach. */
        decision.reasons.push_back("negative_content_reaction:neutral");
    }
    if (post_signals.positive_post_assessment) {
        const int64_t ts = eventTimestamp(post_signals.positive_assessment_ts,
                                          post_ts, now);
        extendUntil(decision, durationUntil(
                                  ts, policy.positive_assessment_retention_seconds));
        decision.priority =
            std::max(decision.priority, policy.positive_assessment_priority);
        decision.reasons.push_back("positive_post_assessment");
    }
    if (post_signals.comment_attachment) {
        /* Comment attachments are explicit-load content: readers never
           auto-fetch them, and cached remote copies decay below ordinary
           content unless the user directly engaged with a referencing post
           or comment. Commenter-owned copies keep the author tier. */
        const int64_t ts = eventTimestamp(post_signals.comment_attachment_ts,
                                          post_ts, now);
        extendUntil(decision,
                    durationUntil(ts,
                                  policy.comment_attachment_retention_seconds));
        decision.priority =
            std::max(decision.priority, policy.comment_attachment_priority);
        const bool local_engagement =
            post_signals.shared_by_user || post_signals.commented_by_user ||
            post_signals.positive_content_reaction ||
            post_signals.positive_post_assessment;
        if (!local_engagement &&
            post_signals.author_relation != RetentionRelation::Own) {
            decision.priority =
                std::min(decision.priority, policy.comment_attachment_priority);
        }
        decision.auto_fetch = false;
        decision.min_complete_replicas = 0;
        decision.reasons.push_back("comment_attachment");
        decision.reasons.push_back("comment_attachment:explicit_load_only");
    }
    if (post_signals.negative_post_assessment) {
        const bool protected_author =
            chosen->protected_tier ||
            post_signals.author_relation == RetentionRelation::Own ||
            post_signals.author_relation == RetentionRelation::EndorsedContact;
        const bool active_user_contribution =
            post_signals.shared_by_user || post_signals.commented_by_user;
        if (!protected_author && !active_user_contribution) {
            const int64_t ts = eventTimestamp(post_signals.negative_assessment_ts,
                                              post_ts, now);
            if (policy.negative_assessment_retention_seconds == 0) {
                decision.evict_allowed = true;
                decision.retain_until = static_cast<uint64_t>(std::max<int64_t>(ts, now));
            } else {
                const uint64_t until = static_cast<uint64_t>(ts) +
                    policy.negative_assessment_retention_seconds;
                shortenUntil(decision, until);
            }
            decision.priority = std::min(
                decision.priority, policy.negative_assessment_priority);
            decision.auto_fetch = false;
            decision.reasons.push_back("negative_post_assessment");
        } else {
            decision.reasons.push_back(
                "negative_post_assessment:overridden_by_protection");
        }
    }

    if (author_override)
        applyOverride(*author_override, "author_override", decision, post_ts);
    if (post_override)
        applyOverride(*post_override, "post_override", decision, post_ts);

    if (decision.stop_seeding) {
        decision.keep = false;
        decision.evict_allowed = true;
        decision.availability_hold = false;
        decision.availability_hold_until = 0;
    } else {
        const uint64_t now_u =
            static_cast<uint64_t>(std::max<int64_t>(0, now));
        const bool expired =
            decision.retain_until != 0 && now_u >= decision.retain_until;
        const int64_t effective_floor =
            std::max<int64_t>(
                0, static_cast<int64_t>(decision.min_complete_replicas) +
                       post_signals.availability_jitter_offset);
        const bool floor_unmet =
            effective_floor > 0 &&
            post_signals.observed_complete_replicas <
                static_cast<uint64_t>(effective_floor);
        const bool in_grace =
            post_signals.availability_grace_until > now_u;
        if (expired && decision.protected_item &&
            (floor_unmet || in_grace)) {
            decision.availability_hold = true;
            if (floor_unmet) {
                decision.availability_hold_until =
                    policy.availability_hysteresis_seconds > 0
                        ? now_u + policy.availability_hysteresis_seconds
                        : 0;
            } else {
                decision.availability_hold_until =
                    post_signals.availability_grace_until;
            }
            decision.reasons.push_back(
                floor_unmet ? "availability_hold" : "availability_hysteresis");
        }
        decision.evict_allowed = expired && !decision.availability_hold;
        decision.keep = !decision.evict_allowed;
    }
    if (decision.priority < -1000)
        decision.priority = -1000;
    if (decision.priority > 1000)
        decision.priority = 1000;
    return decision;
}

bool isPositiveContentReaction(const std::string &reaction)
{
    static const std::vector<std::string> positive = {
        "👍", "❤️", "❤", "🔥", "😍", "😂", "🎉", "👏", "💯", "✅",
        "like", "love", "fire", "laugh", "celebrate", "up",
    };
    const std::string r = lower(reaction);
    return std::find(positive.begin(), positive.end(), r) != positive.end();
}

bool isNegativeContentReaction(const std::string &reaction)
{
    static const std::vector<std::string> negative = {
        "👎", "😢", "😭", "😠", "😡", "💔", "🤮", "😞", "😒", "❌",
        "dislike", "sad", "angry", "down",
    };
    const std::string r = lower(reaction);
    return std::find(negative.begin(), negative.end(), r) != negative.end();
}

bool isPositivePostAssessment(const std::string &value)
{
    const std::string v = lower(value);
    return v == "trust" || v == "trusted" || v == "informative" ||
           v == "verified" || v == "useful" || v == "helpful" ||
           v == "credible" || v == "accurate";
}

bool isNegativePostAssessment(const std::string &value)
{
    const std::string v = lower(value);
    return v == "doubt" || v == "doubtful" || v == "spam" || v == "scam" ||
           v == "misleading" || v == "off_topic" || v == "off-topic" ||
           v == "hide" || v == "show_less" || v == "show-less" ||
           v == "low_quality" || v == "low-quality" || v == "untrusted";
}

} // namespace catalog
} // namespace peeria
