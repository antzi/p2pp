#include "node.h"

#include "collection_cleanup.h"
#include "json.h"
#include "retention.h"

#include <algorithm>
#include <cctype>
#include <climits>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <sys/stat.h>

#include "post_activity.h"

namespace {

std::string lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

} // namespace

void Node::loadRetentionSettings()
{
    peeria::catalog::RetentionSettings parsed =
        peeria::catalog::defaultRetentionSettings();
    std::ifstream f(m_cfg.data_dir + "/retention_policy.json");
    if (f) {
        std::ostringstream buf;
        buf << f.rdbuf();
        const std::string raw = buf.str();
        if (!raw.empty()) {
            std::string error;
            peeria::catalog::RetentionSettings loaded;
            if (peeria::catalog::parseRetentionSettingsJson(raw, loaded, error))
                parsed = std::move(loaded);
        }
    }
    std::string role = "archive";
    {
        std::ifstream rf(m_cfg.data_dir + "/retention_node.json");
        if (rf) {
            std::ostringstream rb;
            rb << rf.rdbuf();
            peeria::json::Value rv;
            if (peeria::json::parse(rb.str(), rv) && rv.isObject()) {
                const std::string r = lower(rv.getString("role", "archive"));
                if (r == "archive" || r == "opportunistic" || r == "limited")
                    role = r;
            }
        }
    }
    std::map<std::string, RemoteRetentionInventory> remote;
    {
        std::ifstream inf(m_cfg.data_dir + "/retention_inventories.json");
        if (inf) {
            std::ostringstream ib;
            ib << inf.rdbuf();
            peeria::json::Value iv;
            if (peeria::json::parse(ib.str(), iv) && iv.isObject()) {
                for (const auto &kv : iv.object) {
                    if (!kv.second.isObject()) continue;
                    if (!peeria::catalog::isHex(kv.first, 64)) continue;
                    RemoteRetentionInventory item;
                    item.device_pk = kv.first;
                    item.role = lower(kv.second.getString("role", "archive"));
                    item.used_bytes = static_cast<uint64_t>(
                        std::max<long long>(0, kv.second.getInt("used_bytes", 0)));
                    item.quota_bytes = static_cast<uint64_t>(
                        std::max<long long>(0, kv.second.getInt("quota_bytes", 0)));
                    item.complete_collections = static_cast<uint64_t>(
                        std::max<long long>(0, kv.second.getInt("complete_collections", 0)));
                    item.partial_collections = static_cast<uint64_t>(
                        std::max<long long>(0, kv.second.getInt("partial_collections", 0)));
                    item.protected_collections = static_cast<uint64_t>(
                        std::max<long long>(0, kv.second.getInt("protected_collections", 0)));
                    item.comment_only_collections = static_cast<uint64_t>(
                        std::max<long long>(0, kv.second.getInt("comment_only_collections", 0)));
                    item.updated_at = static_cast<uint64_t>(
                        std::max<long long>(0, kv.second.getInt("updated_at", 0)));
                    if (const peeria::json::Value *arr =
                            kv.second.get("retained_collections")) {
                        if (arr->isArray()) {
                            for (const peeria::json::Value &cid : arr->array) {
                                if (cid.isString() &&
                                    peeria::catalog::isHex(cid.string, 64))
                                    item.retained_collections.push_back(cid.string);
                            }
                        }
                    }
                    if (const peeria::json::Value *arr =
                            kv.second.get("complete_collection_ids")) {
                        if (arr->isArray()) {
                            for (const peeria::json::Value &cid : arr->array) {
                                if (cid.isString() &&
                                    peeria::catalog::isHex(cid.string, 64))
                                    item.complete_collection_ids.push_back(cid.string);
                            }
                        }
                    }
                    if (const peeria::json::Value *arr =
                            kv.second.get("comment_only_collection_ids")) {
                        if (arr->isArray()) {
                            for (const peeria::json::Value &cid : arr->array) {
                                if (cid.isString() &&
                                    peeria::catalog::isHex(cid.string, 64))
                                    item.comment_only_collection_ids.push_back(cid.string);
                            }
                        }
                    }
                    remote[kv.first] = std::move(item);
                }
            }
        }
    }
    std::lock_guard<std::mutex> lock(m_retention_mutex);
    m_retention_settings = std::move(parsed);
    m_retention_role = std::move(role);
    m_remote_retention_inventories = std::move(remote);
}

void Node::saveRetentionNodeSettingsLocked() const
{
    const std::string path = m_cfg.data_dir + "/retention_node.json";
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) return;
    f << "{\"role\":" << peeria::json::quote(m_retention_role) << "}\n";
    f.close();
    ::chmod(path.c_str(), 0600);
}

void Node::saveRemoteRetentionInventoriesLocked() const
{
    const std::string path = m_cfg.data_dir + "/retention_inventories.json";
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) return;
    f << "{";
    bool first = true;
    for (const auto &kv : m_remote_retention_inventories) {
        if (!first) f << ",";
        first = false;
        const RemoteRetentionInventory &r = kv.second;
        f << peeria::json::quote(kv.first) << ":{\"device_pk\":"
          << peeria::json::quote(r.device_pk) << ",\"role\":"
          << peeria::json::quote(r.role) << ",\"used_bytes\":" << r.used_bytes
          << ",\"quota_bytes\":" << r.quota_bytes
          << ",\"complete_collections\":" << r.complete_collections
          << ",\"partial_collections\":" << r.partial_collections
          << ",\"protected_collections\":" << r.protected_collections
          << ",\"comment_only_collections\":" << r.comment_only_collections
          << ",\"updated_at\":" << r.updated_at << ",\"retained_collections\":[";
        bool cf = true;
        for (const std::string &cid : r.retained_collections) {
            if (!cf) f << ",";
            cf = false;
            f << peeria::json::quote(cid);
        }
        f << "],\"complete_collection_ids\":[";
        cf = true;
        for (const std::string &cid : r.complete_collection_ids) {
            if (!cf) f << ",";
            cf = false;
            f << peeria::json::quote(cid);
        }
        f << "],\"comment_only_collection_ids\":[";
        cf = true;
        for (const std::string &cid : r.comment_only_collection_ids) {
            if (!cf) f << ",";
            cf = false;
            f << peeria::json::quote(cid);
        }
        f << "]}";
    }
    f << "}\n";
    f.close();
    ::chmod(path.c_str(), 0600);
}

void Node::saveRetentionSettingsLocked() const
{
    const std::string path = m_cfg.data_dir + "/retention_policy.json";
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f)
        return;
    f << peeria::catalog::retentionSettingsToJson(m_retention_settings) << "\n";
    f.close();
    ::chmod(path.c_str(), 0600);
}

std::string Node::retentionSettingsJson() const
{
    std::lock_guard<std::mutex> lock(m_retention_mutex);
    return peeria::catalog::retentionSettingsToJson(m_retention_settings) + "\n";
}

bool Node::applyRetentionPolicyRequest(const std::string &raw,
                                       std::string &response_json,
                                       std::string &error)
{
    error.clear();
    peeria::json::Value body;
    if (!peeria::json::parse(raw, body, &error) || !body.isObject()) {
        if (error.empty())
            error = "retention policy request must be a JSON object";
        return false;
    }
    peeria::catalog::RetentionSettings updated;
    {
        std::lock_guard<std::mutex> lock(m_retention_mutex);
        updated = m_retention_settings;
    }
    if (!peeria::catalog::applyRetentionPolicyJson(body, updated.policy, error))
        return false;
    updated.conflicts.clear();
    updated.updated_at = std::max<uint64_t>(static_cast<uint64_t>(std::time(nullptr)), updated.updated_at + 1);
    {
        std::lock_guard<std::mutex> lock(m_retention_mutex);
        m_retention_settings = std::move(updated);
        m_retention_dirty = true;
        saveRetentionSettingsLocked();
    }
    if (!m_cfg.companion_enabled)
        syncOwnDevices();
    response_json = retentionSettingsJson();
    return true;
}

bool Node::applyRetentionOverrideRequest(const std::string &raw,
                                         std::string &response_json,
                                         std::string &error)
{
    error.clear();
    peeria::json::Value body;
    if (!peeria::json::parse(raw, body, &error) || !body.isObject()) {
        if (error.empty())
            error = "retention override request must be a JSON object";
        return false;
    }
    const std::string scope = lower(body.getString("scope", ""));
    const std::string id = lower(body.getString("id", ""));
    if (scope != "post" && scope != "author") {
        error = "scope must be post or author";
        return false;
    }
    if (!peeria::catalog::isHex(id, 64)) {
        error = "override id must be 64 hexadecimal characters";
        return false;
    }
    peeria::catalog::RetentionSettings updated;
    {
        std::lock_guard<std::mutex> lock(m_retention_mutex);
        updated = m_retention_settings;
    }
    auto &overrides = scope == "post" ? updated.post_overrides
                                      : updated.author_overrides;
    const bool replace = body.getBool("replace", false);
    peeria::catalog::RetentionOverride ov;
    auto existing = overrides.find(id);
    if (!replace && existing != overrides.end())
        ov = existing->second;
    bool cleared = false;
    if (!peeria::catalog::applyRetentionOverrideJson(body, ov, cleared, error))
        return false;
    if (!cleared && replace && peeria::catalog::retentionOverrideIsEmpty(ov))
        cleared = true;
    if (cleared) {
        overrides.erase(id);
    } else {
        overrides[id] = ov;
    }
    updated.conflicts.clear();
    updated.updated_at = std::max<uint64_t>(static_cast<uint64_t>(std::time(nullptr)), updated.updated_at + 1);
    {
        std::lock_guard<std::mutex> lock(m_retention_mutex);
        m_retention_settings = std::move(updated);
        m_retention_dirty = true;
        saveRetentionSettingsLocked();
    }
    if (!m_cfg.companion_enabled)
        syncOwnDevices();
    response_json = retentionSettingsJson();
    return true;
}

bool Node::clearRetentionConflictsRequest(std::string &response_json,
                                          std::string &error)
{
    error.clear();
    peeria::catalog::RetentionSettings updated;
    {
        std::lock_guard<std::mutex> lock(m_retention_mutex);
        updated = m_retention_settings;
    }
    updated.conflicts.clear();
    updated.updated_at = std::max<uint64_t>(
        static_cast<uint64_t>(std::time(nullptr)), updated.updated_at + 1);
    {
        std::lock_guard<std::mutex> lock(m_retention_mutex);
        m_retention_settings = std::move(updated);
        m_retention_dirty = true;
        saveRetentionSettingsLocked();
    }
    if (!m_cfg.companion_enabled)
        syncOwnDevices();
    response_json = retentionSettingsJson();
    return true;
}

bool Node::retentionShouldAutoFetch(const std::string &post_id,
                                    const std::string &action) const
{
    std::string author;
    if (m_catalog) {
        peeria::catalog::FeedEntry target;
        std::string err;
        if (m_catalog->getEntryById(post_id, target, err))
            author = lower(target.author);
    }
    peeria::catalog::RetentionSettings settings;
    {
        std::lock_guard<std::mutex> lock(m_retention_mutex);
        settings = m_retention_settings;
    }
    const auto &policy = settings.policy;
    bool fetch = false;
    if (action == "share")
        fetch = policy.auto_fetch_on_share;
    else if (action == "comment")
        fetch = policy.auto_fetch_on_comment;
    else if (action == "positive_reaction")
        fetch = policy.auto_fetch_on_positive_reaction;
    bool stopped = false;
    auto apply = [&](const peeria::catalog::RetentionOverride &ov) {
        if (!ov.set)
            return;
        if (ov.pin)
            fetch = true;
        if (ov.stop_seeding) {
            stopped = true;
            fetch = false;
        }
        if (ov.has_auto_fetch)
            fetch = ov.auto_fetch;
    };
    if (!author.empty()) {
        auto it = settings.author_overrides.find(author);
        if (it != settings.author_overrides.end())
            apply(it->second);
    }
    auto pit = settings.post_overrides.find(lower(post_id));
    if (pit != settings.post_overrides.end())
        apply(pit->second);
    if (stopped && !(pit != settings.post_overrides.end() &&
                     pit->second.has_auto_fetch &&
                     pit->second.auto_fetch))
        return false;
    return fetch;
}

namespace {

peeria::catalog::RetentionRelation relationForAuthor(
    const std::string &author, const std::string &self,
    const std::set<std::string> &endorsed_contacts,
    const std::set<std::string> &contacts)
{
    if (author == self)
        return peeria::catalog::RetentionRelation::Own;
    if (endorsed_contacts.count(author))
        return peeria::catalog::RetentionRelation::EndorsedContact;
    if (contacts.count(author))
        return peeria::catalog::RetentionRelation::RegularContact;
    return peeria::catalog::RetentionRelation::Unknown;
}

int shareRelationRank(peeria::catalog::RetentionRelation relation)
{
    if (relation == peeria::catalog::RetentionRelation::SharedByEndorsed)
        return 2;
    if (relation == peeria::catalog::RetentionRelation::SharedByRegular)
        return 1;
    return 0;
}

bool rangesCoverAll(const std::vector<std::pair<uint64_t, uint64_t>> &ranges,
                    uint64_t block_count)
{
    if (block_count == 0)
        return false;
    uint64_t next = 0;
    for (const auto &range : ranges) {
        if (range.first > next)
            return false;
        if (range.second >= block_count - 1)
            return true;
        next = range.second + 1;
    }
    return next >= block_count;
}

uint64_t stableHash(const std::string &text)
{
    uint64_t h = 1469598103934665603ULL;
    for (unsigned char c : text) {
        h ^= c;
        h *= 1099511628211ULL;
    }
    return h;
}

void appendReasons(std::ostringstream &out,
                   const std::vector<std::string> &reasons)
{
    out << "[";
    bool first = true;
    for (const std::string &reason : reasons) {
        if (!first) out << ",";
        first = false;
        out << peeria::json::quote(reason);
    }
    out << "]";
}

} // namespace

namespace {

struct PeerReviewSummary {
    std::map<std::string, int> raw;
    std::map<std::string, int> weighted;
    std::map<std::string, int> from_contacts;
    std::map<std::string, int> from_endorsed;
    std::map<std::string, bool> self_active;
    std::map<std::string, int64_t> self_ts;
    int peer_positive_weight = 0;
    int peer_negative_weight = 0;
    int64_t peer_positive_ts = 0;
    int64_t peer_negative_ts = 0;
};

PeerReviewSummary summarizePeerAssessments(
    peeria::catalog::CatalogStore &store, const std::string &post_id,
    const std::string &self, const std::set<std::string> &contacts,
    const std::set<std::string> &endorsed_contacts)
{
    PeerReviewSummary summary;
    std::vector<peeria::catalog::StoredPostActivity> records;
    std::string err;
    if (!store.listPostActivity(post_id, 2048, records, err))
        return summary;
    std::map<std::string, std::map<std::string, int64_t>> active;
    for (const peeria::catalog::StoredPostActivity &record : records) {
        const peeria::catalog::PostActivity &a = record.activity;
        if (a.kind != "assessment" && a.kind != "reaction")
            continue;
        peeria::json::Value extra;
        if (!peeria::json::parse(a.extra, extra) || !extra.isObject())
            continue;
        const std::string value =
            extra.getString("reaction", extra.getString("assessment", ""));
        if (value.empty())
            continue;
        const std::string scope = extra.getString(
            "scope", a.kind == "assessment" ? "post" : "content");
        if (a.kind != "assessment" && scope != "post")
            continue;
        const std::string author = lower(a.author);
        if (extra.getBool("remove", false)) {
            active[author].erase(value);
        } else {
            auto &ts = active[author][value];
            ts = std::max<int64_t>(ts, static_cast<int64_t>(a.ts));
        }
    }
    for (const auto &author_kv : active) {
        const std::string author = author_kv.first;
        for (const auto &value_kv : author_kv.second) {
            const std::string &value = value_kv.first;
            const int64_t ts = value_kv.second;
            summary.raw[value] += 1;
            if (author == self) {
                summary.self_active[value] = true;
                summary.self_ts[value] = std::max(summary.self_ts[value], ts);
                continue;
            }
            const bool endorsed = endorsed_contacts.count(author) > 0;
            const bool contact = contacts.count(author) > 0;
            const int weight = endorsed ? 5 : (contact ? 2 : 1);
            summary.weighted[value] += weight;
            if (contact)
                summary.from_contacts[value] += 1;
            if (endorsed)
                summary.from_endorsed[value] += 1;
            if (weight < 2)
                continue;
            if (peeria::catalog::isNegativePostAssessment(value)) {
                summary.peer_negative_weight += weight;
                summary.peer_negative_ts =
                    std::max(summary.peer_negative_ts, ts);
            } else if (peeria::catalog::isPositivePostAssessment(value)) {
                summary.peer_positive_weight += weight;
                summary.peer_positive_ts =
                    std::max(summary.peer_positive_ts, ts);
            }
        }
    }
    return summary;
}

} // namespace

std::string Node::catalogPostPeerReviewJson(const std::string &raw_post_id)
{
    const std::string post_id = lower(raw_post_id);
    if (!peeria::catalog::isHex(post_id, 64))
        return "{\"ok\":false,\"error\":\"post_id must be 64 hexadecimal characters\"}\n";
    if (!m_catalog)
        return "{\"ok\":false,\"error\":\"catalog store unavailable\"}\n";
    NodeSnapshot snap = snapshot();
    const std::string self = lower(snap.identity_pk_hex);
    std::set<std::string> contacts;
    std::set<std::string> endorsed_contacts;
    for (const ContactItem &c : snap.contacts) {
        const std::string pk = lower(c.pk_hex);
        contacts.insert(pk);
        if (c.endorsed_by_me)
            endorsed_contacts.insert(pk);
    }
    PeerReviewSummary pr = summarizePeerAssessments(
        *m_catalog, post_id, self, contacts, endorsed_contacts);
    std::ostringstream out;
    out << "{\"ok\":true,\"post_id\":" << peeria::json::quote(post_id)
        << ",\"weights\":{\"self\":100,\"endorsed_contact\":5,"
           "\"contact\":2,\"other\":1},\"counts\":{";
    std::set<std::string> keys;
    for (const auto &kv : pr.raw) keys.insert(kv.first);
    bool first = true;
    for (const std::string &value : keys) {
        if (!first) out << ",";
        first = false;
        out << peeria::json::quote(value) << ":{\"raw\":" << pr.raw[value]
            << ",\"weighted\":" << pr.weighted[value]
            << ",\"from_contacts\":" << pr.from_contacts[value]
            << ",\"from_endorsed\":" << pr.from_endorsed[value] << "}";
    }
    out << "},\"self\":{";
    first = true;
    for (const auto &kv : pr.self_active) {
        if (!kv.second) continue;
        if (!first) out << ",";
        first = false;
        out << peeria::json::quote(kv.first) << ":true";
    }
    out << "},\"peer_positive_weight\":" << pr.peer_positive_weight
        << ",\"peer_negative_weight\":" << pr.peer_negative_weight
        << ",\"peer_positive_ts\":" << pr.peer_positive_ts
        << ",\"peer_negative_ts\":" << pr.peer_negative_ts << "}\n";
    return out.str();
}

void Node::observedReplicaCounts(const std::string &raw_collection,
                                 uint64_t block_count,
                                 uint64_t freshness_seconds,
                                 uint64_t &complete, uint64_t &partial) const
{
    complete = 0;
    partial = 0;
    if (block_count == 0)
        return;
    const std::string collection = lower(raw_collection);
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    std::lock_guard<std::mutex> lock(m_content_mutex);
    auto it = m_content_providers.find(collection);
    if (it == m_content_providers.end())
        return;
    for (const auto &kv : it->second) {
        if (kv.first == m_identity_pk_hex)
            continue;
        const ContentProviderHint &hint = kv.second;
        if (freshness_seconds > 0 && hint.last_seen > 0 &&
            now > hint.last_seen + freshness_seconds)
            continue;
        if (hint.ranges.empty())
            continue;
        if (rangesCoverAll(hint.ranges, block_count))
            ++complete;
        else
            ++partial;
    }
}

void Node::buildRetentionPlan(
    const std::string &raw_post_filter,
    std::vector<RetentionPostPlan> &posts,
    std::map<std::string, RetentionCollectionPlan> &collections)
{
    posts.clear();
    collections.clear();
    if (!m_catalog)
        return;
    const std::string post_filter = lower(raw_post_filter);
    if (!post_filter.empty() && !peeria::catalog::isHex(post_filter, 64))
        return;
    peeria::catalog::RetentionSettings settings;
    {
        std::lock_guard<std::mutex> lock(m_retention_mutex);
        settings = m_retention_settings;
    }
    std::map<std::string, uint64_t> grace_map;
    {
        std::lock_guard<std::mutex> lock(m_availability_state_mutex);
        grace_map = m_availability_hold_until;
    }
    NodeSnapshot snap = snapshot();
    const std::string self = lower(snap.identity_pk_hex);
    std::set<std::string> contacts;
    std::set<std::string> endorsed_contacts;
    for (const ContactItem &c : snap.contacts) {
        const std::string pk = lower(c.pk_hex);
        contacts.insert(pk);
        if (c.endorsed_by_me)
            endorsed_contacts.insert(pk);
    }

    std::map<std::string, peeria::catalog::FeedEntry> post_entries;
    std::map<std::string, peeria::catalog::RetentionRelation> share_relations;
    std::map<std::string, int64_t> self_share_ts;
    std::vector<peeria::catalog::FeedHead> heads;
    std::string err;
    if (m_catalog->listFeeds(1024, heads, err)) {
        for (const peeria::catalog::FeedHead &head : heads) {
            uint64_t after = 0;
            size_t total = 0;
            while (total < 4096) {
                std::vector<peeria::catalog::FeedEntry> batch;
                if (!m_catalog->entriesAfter(head.author, after, 256, batch,
                                             err) ||
                    batch.empty())
                    break;
                for (const peeria::catalog::FeedEntry &entry : batch) {
                    after = std::max(after, entry.seq);
                    ++total;
                    if (!(entry.kind == "post" || entry.kind == "repost" ||
                          entry.kind.empty()))
                        continue;
                    if (!entry.repost_of.empty() &&
                        peeria::catalog::isHex(lower(entry.repost_of), 64)) {
                        const std::string target = lower(entry.repost_of);
                        const std::string author = lower(entry.author);
                        if (author == self) {
                            auto &ts = self_share_ts[target];
                            ts = std::max<int64_t>(ts,
                                                   static_cast<int64_t>(entry.ts));
                        } else {
                            peeria::catalog::RetentionRelation rel =
                                peeria::catalog::RetentionRelation::Unknown;
                            if (endorsed_contacts.count(author))
                                rel = peeria::catalog::RetentionRelation::SharedByEndorsed;
                            else if (contacts.count(author))
                                rel = peeria::catalog::RetentionRelation::SharedByRegular;
                            if (shareRelationRank(rel) >
                                shareRelationRank(share_relations[target]))
                                share_relations[target] = rel;
                        }
                    }
                    if (!entry.repost_of.empty())
                        continue;
                    if (!post_filter.empty() && entry.id != post_filter)
                        continue;
                    post_entries[entry.id] = entry;
                }
                if (batch.size() < 256)
                    break;
            }
        }
    }

    std::map<std::string, std::vector<peeria::catalog::RetentionDecision>>
        collection_decisions;
    std::map<std::string, uint64_t> collection_observed;
    std::map<std::string, uint64_t> collection_partial;
    std::map<std::string, int> collection_jitter;
    const int64_t now_ts = static_cast<int64_t>(std::time(nullptr));
    auto jitterFor = [&](const std::string &cid) -> int {
        const int percent = settings.policy.availability_jitter_percent;
        if (percent <= 0)
            return 0;
        const int span = percent * 2 + 1;
        const uint64_t h = stableHash(self + ":" + cid);
        return static_cast<int>(h % static_cast<uint64_t>(span)) - percent;
    };

    for (const auto &pk : post_entries) {
        const peeria::catalog::FeedEntry &post = pk.second;
        const std::string author = lower(post.author);
        peeria::catalog::RetentionPostSignals signals;
        signals.author_relation =
            relationForAuthor(author, self, endorsed_contacts, contacts);
        auto sit = share_relations.find(post.id);
        if (sit != share_relations.end())
            signals.share_relation = sit->second;
        auto self_share = self_share_ts.find(post.id);
        if (self_share != self_share_ts.end()) {
            signals.shared_by_user = true;
            signals.shared_by_user_ts = self_share->second;
        }
        signals.post_ts = static_cast<int64_t>(post.ts);
        signals.now = now_ts;
        std::set<std::string> active_reactions;
        std::set<std::string> active_assessments;
        std::map<std::string, int64_t> reaction_ts;
        std::map<std::string, int64_t> assessment_ts;
        std::vector<peeria::catalog::StoredPostActivity> records;
        if (m_catalog->listPostActivity(post.id, 2048, records, err)) {
            for (const peeria::catalog::StoredPostActivity &record : records) {
                const peeria::catalog::PostActivity &a = record.activity;
                if (lower(a.author) != self)
                    continue;
                const int64_t ts = static_cast<int64_t>(a.ts);
                if (a.kind == "comment") {
                    signals.commented_by_user = true;
                    signals.commented_ts = std::max(signals.commented_ts, ts);
                    continue;
                }
                if (a.kind != "reaction" && a.kind != "assessment")
                    continue;
                peeria::json::Value extra;
                if (!peeria::json::parse(a.extra, extra) || !extra.isObject())
                    continue;
                const std::string value =
                    extra.getString("reaction", extra.getString("assessment", ""));
                if (value.empty())
                    continue;
                const bool remove = extra.getBool("remove", false);
                const std::string scope = extra.getString(
                    "scope", a.kind == "assessment" ? "post" : "content");
                const bool assessment =
                    a.kind == "assessment" || scope == "post";
                auto &active = assessment ? active_assessments : active_reactions;
                auto &timestamps = assessment ? assessment_ts : reaction_ts;
                if (remove) {
                    active.erase(value);
                    timestamps.erase(value);
                } else {
                    active.insert(value);
                    timestamps[value] = std::max<int64_t>(
                        timestamps.count(value) ? timestamps[value] : 0, ts);
                }
            }
        }
        for (const std::string &value : active_reactions) {
            const int64_t ts = reaction_ts.count(value) ? reaction_ts[value] : 0;
            if (peeria::catalog::isPositiveContentReaction(value)) {
                signals.positive_content_reaction = true;
                signals.positive_reaction_ts =
                    std::max(signals.positive_reaction_ts, ts);
            } else if (peeria::catalog::isNegativeContentReaction(value)) {
                signals.negative_content_reaction = true;
            }
        }
        for (const std::string &value : active_assessments) {
            const int64_t ts = assessment_ts.count(value) ? assessment_ts[value] : 0;
            if (peeria::catalog::isNegativePostAssessment(value)) {
                signals.negative_post_assessment = true;
                signals.negative_assessment_ts =
                    std::max(signals.negative_assessment_ts, ts);
            } else if (peeria::catalog::isPositivePostAssessment(value)) {
                signals.positive_post_assessment = true;
                signals.positive_assessment_ts =
                    std::max(signals.positive_assessment_ts, ts);
            }
        }

        if (settings.policy.peer_review_in_retention &&
            !signals.shared_by_user && !signals.commented_by_user &&
            !signals.positive_post_assessment) {
            PeerReviewSummary peer = summarizePeerAssessments(
                *m_catalog, post.id, self, contacts, endorsed_contacts);
            if (peer.peer_negative_weight >=
                    settings.policy.peer_review_negative_threshold &&
                peer.peer_negative_weight > peer.peer_positive_weight) {
                signals.negative_post_assessment = true;
                signals.negative_assessment_ts = std::max(
                    signals.negative_assessment_ts, peer.peer_negative_ts);
            }
        }

        std::vector<std::string> collections_for_post;
        std::vector<std::pair<std::string, uint64_t>> col_observed;
        std::set<std::string> seen_collections;
        uint64_t min_observed = 0;
        bool have_observed = false;
        for (const peeria::catalog::FeedMediaRef &media : post.media) {
            const std::string cid = lower(media.collection);
            if (!seen_collections.insert(cid).second)
                continue;
            collections_for_post.push_back(cid);
            uint64_t block_count = 0;
            peeria::catalog::CollectionManifest manifest;
            if (m_catalog->getCollection(cid, manifest, err) &&
                manifest.block_size > 0) {
                block_count = (manifest.total_size + manifest.block_size - 1) /
                              manifest.block_size;
            }
            uint64_t observed = 0;
            uint64_t partial = 0;
            observedReplicaCounts(
                cid, block_count,
                settings.policy.availability_freshness_seconds, observed,
                partial);
            col_observed.emplace_back(cid, observed);
            collection_partial[cid] = partial;
            collection_jitter[cid] = jitterFor(cid);
            if (!have_observed || observed < min_observed)
                min_observed = observed;
            have_observed = true;
        }

        const peeria::catalog::RetentionOverride *post_override = nullptr;
        auto pit = settings.post_overrides.find(post.id);
        if (pit != settings.post_overrides.end())
            post_override = &pit->second;
        const peeria::catalog::RetentionOverride *author_override = nullptr;
        auto ait = settings.author_overrides.find(author);
        if (ait != settings.author_overrides.end())
            author_override = &ait->second;

        signals.observed_complete_replicas = min_observed;
        RetentionPostPlan plan;
        plan.post_id = post.id;
        plan.author = author;
        plan.ts = static_cast<int64_t>(post.ts);
        plan.decision = peeria::catalog::evaluateRetention(
            settings.policy, signals, post_override, author_override);
        plan.observed_complete_replicas = min_observed;
        plan.collections = collections_for_post;
        posts.push_back(std::move(plan));

        for (const auto &obs : col_observed) {
            peeria::catalog::RetentionPostSignals csum = signals;
            csum.observed_complete_replicas = obs.second;
            csum.availability_grace_until = grace_map[obs.first];
            csum.availability_jitter_offset = collection_jitter[obs.first];
            collection_decisions[obs.first].push_back(
                peeria::catalog::evaluateRetention(
                    settings.policy, csum, post_override, author_override));
            collection_observed[obs.first] = obs.second;
        }
    }

    /* Comment-only attachment collections are not referenced by feed posts;
       evaluate them explicitly so commenter-owned copies remain protected
       while cached remote copies follow the comment-attachment cache policy
       without ever auto-fetching. */
    std::vector<peeria::catalog::CollectionMeta> all_metas;
    if (m_catalog->listAllCollections(4096, all_metas, err)) {
        for (const peeria::catalog::CollectionMeta &meta : all_metas) {
            const std::string cid = lower(meta.id);
            if (collection_decisions.count(cid))
                continue;
            peeria::catalog::CollectionReferences refs;
            if (!m_catalog->getCollectionReferences(cid, refs, err) ||
                !refs.comment_only())
                continue;
            if (!post_filter.empty()) {
                bool matches = false;
                for (const peeria::catalog::CollectionCommentRef &cref :
                     refs.comments) {
                    if (lower(cref.post_id) == post_filter) {
                        matches = true;
                        break;
                    }
                }
                if (!matches)
                    continue;
            }
            peeria::catalog::CollectionManifest manifest;
            if (!m_catalog->getCollection(cid, manifest, err))
                continue;
            const std::string author = lower(manifest.author);
            peeria::catalog::RetentionPostSignals signals;
            signals.author_relation =
                relationForAuthor(author, self, endorsed_contacts, contacts);
            signals.comment_attachment = true;
            const int64_t latest_comment =
                refs.latest_comment_ts > 0
                    ? static_cast<int64_t>(refs.latest_comment_ts)
                    : 0;
            signals.post_ts =
                latest_comment > 0 ? latest_comment
                                   : static_cast<int64_t>(manifest.ts);
            signals.comment_attachment_ts = latest_comment;
            signals.now = now_ts;
            for (const peeria::catalog::CollectionCommentRef &cref :
                 refs.comments) {
                if (lower(cref.author) == self) {
                    signals.commented_by_user = true;
                    signals.commented_ts = std::max(
                        signals.commented_ts, static_cast<int64_t>(cref.ts));
                }
            }
            const uint64_t block_count =
                manifest.block_size > 0
                    ? (manifest.total_size + manifest.block_size - 1) /
                          manifest.block_size
                    : 0;
            uint64_t observed = 0;
            uint64_t partial = 0;
            observedReplicaCounts(
                cid, block_count,
                settings.policy.availability_freshness_seconds, observed,
                partial);
            signals.observed_complete_replicas = observed;
            signals.availability_grace_until = grace_map[cid];
            signals.availability_jitter_offset = jitterFor(cid);
            const peeria::catalog::RetentionOverride *author_override = nullptr;
            auto ait = settings.author_overrides.find(author);
            if (ait != settings.author_overrides.end())
                author_override = &ait->second;
            peeria::catalog::RetentionDecision decision =
                peeria::catalog::evaluateRetention(settings.policy, signals,
                                                   nullptr, author_override);
            decision.reasons.push_back(author == self
                                           ? "comment_attachment:owned"
                                           : "comment_attachment:cached");
            collection_decisions[cid].push_back(decision);
            collection_observed[cid] = observed;
            collection_partial[cid] = partial;
            collection_jitter[cid] = jitterFor(cid);
        }
    }

    std::sort(posts.begin(), posts.end(),
              [](const RetentionPostPlan &a, const RetentionPostPlan &b) {
                  if (a.ts != b.ts)
                      return a.ts > b.ts;
                  return a.post_id < b.post_id;
              });

    for (const auto &kv : collection_decisions) {
        RetentionCollectionPlan &cp = collections[kv.first];
        cp.collection = kv.first;
        cp.has_references = true;
        cp.observed_complete_replicas =
            collection_observed.count(kv.first) ? collection_observed[kv.first] : 0;
        cp.observed_partial_replicas =
            collection_partial.count(kv.first) ? collection_partial[kv.first] : 0;
        bool any_keep = false;
        bool any_stop = false;
        bool any_protected = false;
        bool any_hold = false;
        bool any_auto = false;
        bool any_indef = false;
        bool has_priority = false;
        uint64_t max_until = 0;
        int max_priority = INT_MIN;
        uint64_t max_min_replicas = 0;
        uint64_t max_hold_until = 0;
        std::set<std::string> seen_reasons;
        for (const peeria::catalog::RetentionDecision &d : kv.second) {
            for (const std::string &reason : d.reasons) {
                if (seen_reasons.insert(reason).second)
                    cp.reasons.push_back(reason);
            }
            if (d.stop_seeding)
                any_stop = true;
            if (!d.keep)
                continue;
            any_keep = true;
            any_protected = any_protected || d.protected_item;
            if (d.availability_hold) {
                any_hold = true;
                max_hold_until =
                    std::max(max_hold_until, d.availability_hold_until);
            }
            any_auto = any_auto || (d.auto_fetch && !d.stop_seeding);
            if (d.retain_until == 0)
                any_indef = true;
            else
                max_until = std::max(max_until, d.retain_until);
            max_priority = std::max(max_priority, d.priority);
            has_priority = true;
            max_min_replicas =
                std::max(max_min_replicas, d.min_complete_replicas);
        }
        cp.keep = any_keep;
        cp.evict_allowed = !any_keep;
        cp.stop_seeding = !any_keep && any_stop;
        cp.protected_item = any_protected;
        cp.availability_hold = any_hold;
        cp.availability_hold_until = any_hold ? max_hold_until : 0;
        cp.auto_fetch = any_auto;
        cp.retain_until = any_keep ? (any_indef ? 0 : max_until) : 0;
        cp.priority = has_priority ? max_priority : 0;
        cp.min_complete_replicas = max_min_replicas;

        peeria::catalog::CollectionManifest manifest;
        if (m_catalog->getCollection(kv.first, manifest, err) &&
            manifest.block_size > 0) {
            bool blocks_known = false;
            m_catalog->hasCollectionBlockHashes(kv.first, blocks_known, err);
            cp.blocks_known = blocks_known;
            const uint64_t block_count =
                (manifest.total_size + manifest.block_size - 1) /
                manifest.block_size;
            uint64_t present = 0;
            m_catalog->countPresentBlocks(kv.first, present, err);
            cp.complete = blocks_known && block_count > 0 && present >= block_count;
        }
        m_catalog->isCollectionPinned(kv.first, cp.pinned, err);
        if (cp.availability_hold && cp.availability_hold_until > 0)
            grace_map[kv.first] = cp.availability_hold_until;
        else
            grace_map.erase(kv.first);
    }
    {
        std::lock_guard<std::mutex> lock(m_availability_state_mutex);
        m_availability_hold_until = std::move(grace_map);
    }
}

std::string Node::retentionInventorySyncJson()
{
    if (!m_catalog)
        return "{}";
    /* This runs on the daemon thread during own-device sync, so it must not
       call callSync()/snapshot().  Summarize the local catalog store directly. */
    uint64_t used = 0, pinned_count = 0;
    std::string stats_err;
    catalogCacheStats(used, pinned_count, stats_err);
    uint64_t quota = 0;
    {
        std::lock_guard<std::mutex> lock(m_pins_mutex);
        quota = m_cache_quota_bytes;
    }
    std::string role;
    std::string device_pk;
    {
        std::lock_guard<std::mutex> lock(m_retention_mutex);
        role = m_retention_role;
        device_pk = m_device_pk_hex;
    }
    uint64_t complete = 0, partial = 0, protected_count = 0;
    uint64_t comment_only_count = 0;
    std::vector<std::string> retained;
    std::vector<std::string> complete_ids;
    std::vector<std::string> comment_only_ids;
    std::vector<std::string> ids_with_blocks;
    std::string err;
    if (m_catalog->listCollectionsWithPresentBlocks(512, ids_with_blocks, err)) {
        for (const std::string &id : ids_with_blocks) {
            peeria::catalog::CollectionManifest manifest;
            if (!m_catalog->getCollection(id, manifest, err))
                continue;
            const uint64_t block_count =
                manifest.block_size > 0
                    ? (manifest.total_size + manifest.block_size - 1) /
                          manifest.block_size
                    : 0;
            bool blocks_known = false;
            m_catalog->hasCollectionBlockHashes(id, blocks_known, err);
            uint64_t present = 0;
            m_catalog->countPresentBlocks(id, present, err);
            const bool is_complete =
                blocks_known && block_count > 0 && present >= block_count;
            if (is_complete) {
                ++complete;
                if (complete_ids.size() < 512)
                    complete_ids.push_back(id);
            } else {
                ++partial;
            }
            bool pinned = false;
            m_catalog->isCollectionPinned(id, pinned, err);
            if (pinned)
                ++protected_count;
            peeria::catalog::CollectionReferences refs;
            if (m_catalog->getCollectionReferences(id, refs, err) &&
                refs.comment_only()) {
                ++comment_only_count;
                if (comment_only_ids.size() < 512)
                    comment_only_ids.push_back(id);
            }
            if (retained.size() < 512)
                retained.push_back(id);
        }
    }
    (void)pinned_count;
    std::ostringstream out;
    out << "{\"device_pk\":" << peeria::json::quote(device_pk)
        << ",\"role\":" << peeria::json::quote(role)
        << ",\"used_bytes\":" << used << ",\"quota_bytes\":" << quota
        << ",\"complete_collections\":" << complete
        << ",\"partial_collections\":" << partial
        << ",\"protected_collections\":" << protected_count
        << ",\"comment_only_collections\":" << comment_only_count
        << ",\"updated_at\":"
        << static_cast<uint64_t>(std::time(nullptr))
        << ",\"retained_collections\":[";
    bool first = true;
    for (const std::string &cid : retained) {
        if (!first) out << ",";
        first = false;
        out << peeria::json::quote(cid);
    }
    out << "],\"complete_collection_ids\":[";
    first = true;
    for (const std::string &cid : complete_ids) {
        if (!first) out << ",";
        first = false;
        out << peeria::json::quote(cid);
    }
    out << "],\"comment_only_collection_ids\":[";
    first = true;
    for (const std::string &cid : comment_only_ids) {
        if (!first) out << ",";
        first = false;
        out << peeria::json::quote(cid);
    }
    out << "]}";
    return out.str();
}

bool Node::retentionPlacementAllowsFetch(const std::string &collection,
                                         uint64_t size, bool protected_item,
                                         uint64_t min_replicas) const
{
    std::string role;
    std::string local_device;
    std::map<std::string, RemoteRetentionInventory> remotes;
    {
        std::lock_guard<std::mutex> lock(m_retention_mutex);
        role = m_retention_role;
        local_device = m_device_pk_hex;
        remotes = m_remote_retention_inventories;
    }
    if (role == "limited")
        return false;
    uint64_t local_quota = 0;
    {
        std::lock_guard<std::mutex> lock(m_pins_mutex);
        local_quota = m_cache_quota_bytes;
    }
    bool local_capacity = true;
    if (local_quota > 0) {
        uint64_t used = 0, pinned = 0;
        std::string stats_err;
        if (catalogCacheStats(used, pinned, stats_err) &&
            used + size > local_quota)
            local_capacity = false;
    }
    std::set<std::string> remote_complete, all_complete;
    for (const auto &kv : remotes) {
        const RemoteRetentionInventory &r = kv.second;
        if (r.role != "archive")
            continue;
        for (const std::string &cid : r.complete_collection_ids) {
            if (cid == collection) {
                remote_complete.insert(kv.first);
                all_complete.insert(kv.first);
                break;
            }
        }
    }
    if (role != "archive") {
        /* Opportunistic nodes defer to an archive owner; if no archive holds a
           complete copy (or for unprotected fetches), they may seed locally. */
        return !protected_item || remote_complete.empty();
    }
    const uint64_t target =
        protected_item ? std::max<uint64_t>(1, min_replicas) : 1;
    if (all_complete.size() >= target)
        return false;
    std::vector<std::string> eligible;
    if (local_capacity && !local_device.empty())
        eligible.push_back(local_device);
    for (const auto &kv : remotes) {
        const RemoteRetentionInventory &r = kv.second;
        if (r.role != "archive")
            continue;
        if (all_complete.count(kv.first))
            continue;
        if (r.quota_bytes > 0 && r.used_bytes + size > r.quota_bytes)
            continue;
        eligible.push_back(kv.first);
    }
    struct Ranked {
        uint64_t hash = 0;
        std::string device;
    };
    std::vector<Ranked> ranked;
    for (const std::string &dev : eligible) {
        Ranked r;
        r.hash = stableHash(collection + ":" + dev);
        r.device = dev;
        ranked.push_back(std::move(r));
    }
    std::sort(ranked.begin(), ranked.end(),
              [](const Ranked &a, const Ranked &b) {
                  if (a.hash != b.hash) return a.hash < b.hash;
                  return a.device < b.device;
              });
    uint64_t need = target - all_complete.size();
    for (const Ranked &r : ranked) {
        if (need == 0) break;
        if (r.device == local_device)
            return true;
        --need;
    }
    return false;
}

std::string Node::retentionInventoryJson()
{
    const std::string local_sync = retentionInventorySyncJson();
    peeria::json::Value local;
    std::string parse_err;
    const bool local_ok =
        peeria::json::parse(local_sync, local, &parse_err) && local.isObject();
    std::vector<RemoteRetentionInventory> remotes;
    {
        std::lock_guard<std::mutex> lock(m_retention_mutex);
        for (const auto &kv : m_remote_retention_inventories)
            remotes.push_back(kv.second);
    }
    std::set<std::string> unique_collections;
    std::set<std::string> unique_complete;
    std::set<std::string> unique_comment_only;
    if (local_ok) {
        if (const peeria::json::Value *arr = local.get("retained_collections")) {
            if (arr->isArray())
                for (const auto &v : arr->array)
                    if (v.isString()) unique_collections.insert(v.string);
        }
        if (const peeria::json::Value *arr =
                local.get("complete_collection_ids")) {
            if (arr->isArray())
                for (const auto &v : arr->array)
                    if (v.isString()) unique_complete.insert(v.string);
        }
        if (const peeria::json::Value *arr =
                local.get("comment_only_collection_ids")) {
            if (arr->isArray())
                for (const auto &v : arr->array)
                    if (v.isString()) unique_comment_only.insert(v.string);
        }
    }
    auto localNum = [&](const char *key) -> uint64_t {
        if (!local_ok) return 0;
        return static_cast<uint64_t>(
            std::max<long long>(0, local.getInt(key, 0)));
    };
    uint64_t total_used = localNum("used_bytes");
    uint64_t total_quota = localNum("quota_bytes");
    uint64_t total_complete = localNum("complete_collections");
    uint64_t total_partial = localNum("partial_collections");
    uint64_t total_protected = localNum("protected_collections");
    uint64_t total_comment_only = localNum("comment_only_collections");
    for (const RemoteRetentionInventory &r : remotes) {
        total_used += r.used_bytes;
        total_quota += r.quota_bytes;
        total_complete += r.complete_collections;
        total_partial += r.partial_collections;
        total_protected += r.protected_collections;
        total_comment_only += r.comment_only_collections;
        for (const std::string &cid : r.retained_collections)
            unique_collections.insert(cid);
        for (const std::string &cid : r.complete_collection_ids)
            unique_complete.insert(cid);
        for (const std::string &cid : r.comment_only_collection_ids)
            unique_comment_only.insert(cid);
    }
    std::ostringstream out;
    out << "{\"ok\":true,\"local\":" << local_sync
        << ",\"devices\":[" << local_sync;
    for (const RemoteRetentionInventory &r : remotes) {
        out << ",{\"device_pk\":" << peeria::json::quote(r.device_pk)
            << ",\"role\":" << peeria::json::quote(r.role)
            << ",\"used_bytes\":" << r.used_bytes
            << ",\"quota_bytes\":" << r.quota_bytes
            << ",\"complete_collections\":" << r.complete_collections
            << ",\"partial_collections\":" << r.partial_collections
            << ",\"protected_collections\":" << r.protected_collections
            << ",\"comment_only_collections\":" << r.comment_only_collections
            << ",\"updated_at\":" << r.updated_at
            << ",\"retained_collections\":[";
        bool first = true;
        for (const std::string &cid : r.retained_collections) {
            if (!first) out << ",";
            first = false;
            out << peeria::json::quote(cid);
        }
        out << "],\"complete_collection_ids\":[";
        first = true;
        for (const std::string &cid : r.complete_collection_ids) {
            if (!first) out << ",";
            first = false;
            out << peeria::json::quote(cid);
        }
        out << "],\"comment_only_collection_ids\":[";
        first = true;
        for (const std::string &cid : r.comment_only_collection_ids) {
            if (!first) out << ",";
            first = false;
            out << peeria::json::quote(cid);
        }
        out << "]}";
    }
    out << "],\"aggregate\":{\"device_count\":"
        << (1 + remotes.size()) << ",\"used_bytes\":" << total_used
        << ",\"quota_bytes\":" << total_quota
        << ",\"complete_collections\":" << total_complete
        << ",\"partial_collections\":" << total_partial
        << ",\"protected_collections\":" << total_protected
        << ",\"comment_only_collections\":" << total_comment_only
        << ",\"unique_retained_collections\":" << unique_collections.size()
        << ",\"unique_complete_collections\":" << unique_complete.size()
        << ",\"unique_comment_only_collections\":"
        << unique_comment_only.size() << "}}\n";
    return out.str();
}

bool Node::applyRetentionNodeRequest(const std::string &raw,
                                     std::string &response_json,
                                     std::string &error)
{
    error.clear();
    peeria::json::Value body;
    if (!peeria::json::parse(raw, body, &error) || !body.isObject()) {
        if (error.empty())
            error = "retention node request must be a JSON object";
        return false;
    }
    const std::string role = lower(body.getString("role", ""));
    if (role != "archive" && role != "opportunistic" && role != "limited") {
        error = "role must be archive, opportunistic or limited";
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(m_retention_mutex);
        m_retention_role = role;
        saveRetentionNodeSettingsLocked();
    }
    if (!m_cfg.companion_enabled)
        syncOwnDevices();
    response_json = retentionInventoryJson();
    return true;
}

std::string Node::retentionPlanJson(const std::string &post_id)
{
    std::vector<RetentionPostPlan> posts;
    std::map<std::string, RetentionCollectionPlan> collections;
    buildRetentionPlan(post_id, posts, collections);
    std::ostringstream out;
    out << "{\"ok\":true,\"generated_at\":"
        << static_cast<uint64_t>(std::time(nullptr)) << ",\"posts\":[";
    bool first = true;
    for (const RetentionPostPlan &p : posts) {
        if (!first) out << ",";
        first = false;
        out << "{\"post_id\":" << peeria::json::quote(p.post_id)
            << ",\"author\":" << peeria::json::quote(p.author)
            << ",\"ts\":" << p.ts
            << ",\"observed_complete_replicas\":"
            << p.observed_complete_replicas << ",\"collections\":[";
        bool cf = true;
        for (const std::string &cid : p.collections) {
            if (!cf) out << ",";
            cf = false;
            out << peeria::json::quote(cid);
        }
        out << "],\"decision\":{\"keep\":" << (p.decision.keep ? "true" : "false")
            << ",\"evict_allowed\":"
            << (p.decision.evict_allowed ? "true" : "false")
            << ",\"protected_item\":"
            << (p.decision.protected_item ? "true" : "false")
            << ",\"availability_hold\":"
            << (p.decision.availability_hold ? "true" : "false")
            << ",\"availability_hold_until\":"
            << p.decision.availability_hold_until
            << ",\"auto_fetch\":"
            << (p.decision.auto_fetch ? "true" : "false")
            << ",\"stop_seeding\":"
            << (p.decision.stop_seeding ? "true" : "false")
            << ",\"retain_until\":" << p.decision.retain_until
            << ",\"priority\":" << p.decision.priority
            << ",\"min_complete_replicas\":"
            << p.decision.min_complete_replicas << ",\"reasons\":";
        appendReasons(out, p.decision.reasons);
        out << "}}";
    }
    out << "],\"collections\":[";
    first = true;
    for (const auto &kv : collections) {
        const RetentionCollectionPlan &c = kv.second;
        if (!first) out << ",";
        first = false;
        out << "{\"collection\":" << peeria::json::quote(c.collection)
            << ",\"has_references\":"
            << (c.has_references ? "true" : "false")
            << ",\"keep\":" << (c.keep ? "true" : "false")
            << ",\"evict_allowed\":"
            << (c.evict_allowed ? "true" : "false")
            << ",\"protected_item\":"
            << (c.protected_item ? "true" : "false")
            << ",\"availability_hold\":"
            << (c.availability_hold ? "true" : "false")
            << ",\"availability_hold_until\":"
            << c.availability_hold_until
            << ",\"auto_fetch\":" << (c.auto_fetch ? "true" : "false")
            << ",\"stop_seeding\":"
            << (c.stop_seeding ? "true" : "false")
            << ",\"pinned\":" << (c.pinned ? "true" : "false")
            << ",\"blocks_known\":" << (c.blocks_known ? "true" : "false")
            << ",\"complete\":" << (c.complete ? "true" : "false")
            << ",\"retain_until\":" << c.retain_until
            << ",\"priority\":" << c.priority
            << ",\"min_complete_replicas\":" << c.min_complete_replicas
            << ",\"observed_complete_replicas\":"
            << c.observed_complete_replicas
            << ",\"observed_partial_replicas\":"
            << c.observed_partial_replicas << ",\"reasons\":";
        appendReasons(out, c.reasons);
        out << "}";
    }
    out << "]";
    /* Explicit warnings instead of silently leaving protected content
       unretained when no owned device has room within its quota. */
    uint64_t local_used = 0;
    uint64_t local_pinned = 0;
    std::string stats_err;
    if (!catalogCacheStats(local_used, local_pinned, stats_err))
        local_used = 0;
    uint64_t local_quota = 0;
    {
        std::lock_guard<std::mutex> lock(m_pins_mutex);
        local_quota = m_cache_quota_bytes;
    }
    std::string local_role;
    std::vector<uint64_t> remote_quotas;
    std::vector<uint64_t> remote_used;
    {
        std::lock_guard<std::mutex> lock(m_retention_mutex);
        local_role = m_retention_role;
        for (const auto &kv : m_remote_retention_inventories) {
            if (kv.second.role == "limited")
                continue;
            remote_quotas.push_back(kv.second.quota_bytes);
            remote_used.push_back(kv.second.used_bytes);
        }
    }
    (void)local_pinned;
    auto fitsQuota = [](uint64_t used, uint64_t quota, uint64_t size) {
        if (quota == 0)
            return true;
        if (used > quota)
            return false;
        return size <= quota - used;
    };
    out << ",\"warnings\":[";
    bool first_warning = true;
    for (const auto &kv : collections) {
        const RetentionCollectionPlan &c = kv.second;
        if (!((c.protected_item || c.pinned) && !c.complete))
            continue;
        peeria::catalog::CollectionManifest manifest;
        std::string cerr;
        if (!m_catalog || !m_catalog->getCollection(c.collection, manifest, cerr) ||
            manifest.total_size == 0)
            continue;
        bool any_capacity =
            local_role != "limited" &&
            fitsQuota(local_used, local_quota, manifest.total_size);
        for (size_t i = 0; !any_capacity && i < remote_quotas.size(); ++i)
            any_capacity = fitsQuota(remote_used[i], remote_quotas[i],
                                     manifest.total_size);
        if (any_capacity)
            continue;
        if (!first_warning)
            out << ",";
        first_warning = false;
        out << "{\"code\":\"protected_item_cannot_fit\",\"collection\":"
            << peeria::json::quote(c.collection)
            << ",\"message\":\"Protected collection cannot fit within owned-device retention quotas\""
            << ",\"size_bytes\":" << manifest.total_size
            << ",\"protected_item\":" << (c.protected_item ? "true" : "false")
            << ",\"pinned\":" << (c.pinned ? "true" : "false")
            << ",\"local_used_bytes\":" << local_used
            << ",\"local_quota_bytes\":" << local_quota << "}";
    }
    out << "]}\n";
    return out.str();
}

void Node::runRetentionMaintenance()
{
    if (!m_catalog || !m_catalog_sync || m_cfg.companion_enabled ||
        !m_running.load() || m_finished.load())
        return;
    std::vector<RetentionPostPlan> posts;
    std::map<std::string, RetentionCollectionPlan> collections;
    buildRetentionPlan("", posts, collections);
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    uint64_t quota = 0;
    {
        std::lock_guard<std::mutex> lock(m_pins_mutex);
        quota = m_cache_quota_bytes;
    }
    std::string role;
    {
        std::lock_guard<std::mutex> lock(m_retention_mutex);
        role = m_retention_role;
    }
    uint64_t used = 0;
    uint64_t pinned_count = 0;
    std::string stats_err;
    if (!catalogCacheStats(used, pinned_count, stats_err))
        used = 0;
    int removed = 0;
    uint64_t freed = 0;
    for (const auto &kv : collections) {
        const RetentionCollectionPlan &cp = kv.second;
        if (!cp.has_references)
            continue;
        if (isCollectionPublicExported(cp.collection))
            continue;
        bool busy = false;
        {
            std::lock_guard<std::mutex> lock(m_content_mutex);
            for (const auto &pending : m_pending_blocks) {
                if (pending.second.collection == cp.collection) {
                    busy = true;
                    break;
                }
            }
            if (m_active_streams.count(cp.collection))
                busy = true;
        }
        if (busy)
            continue;
        if (!cp.pinned && cp.evict_allowed && !cp.keep) {
            uint64_t cbytes = 0;
            std::vector<uint64_t> dropped_blocks;
            peeria::catalog::CollectionManifest manifest;
            std::string err;
            if (m_catalog->getCollection(cp.collection, manifest, err) &&
                manifest.block_size > 0) {
                if (m_catalog->listPresentBlocks(cp.collection, dropped_blocks,
                                                 err)) {
                    const uint64_t block_count =
                        (manifest.total_size + manifest.block_size - 1) /
                        manifest.block_size;
                    for (uint64_t block : dropped_blocks) {
                        if (block >= block_count)
                            continue;
                        const uint64_t start = block * manifest.block_size;
                        cbytes += std::min<uint64_t>(
                            manifest.block_size, manifest.total_size - start);
                    }
                }
            }
            std::error_code ec;
            const std::string root =
                (std::filesystem::path(m_cfg.data_dir) / "collections" /
                 cp.collection)
                    .string();
            std::filesystem::remove_all(root, ec);
            if (ec)
                continue;
            const bool cleared =
                m_catalog->clearPresentBlocks(cp.collection, err);
            if (!dropped_blocks.empty())
                announceBlocksDropped(
                    cp.collection,
                    peeria::catalog::compressBlockRanges(dropped_blocks));
            if (!cleared)
                continue;
            used = used > cbytes ? used - cbytes : 0;
            freed += cbytes;
            ++removed;
            continue;
        }
        const bool protected_refetch =
            cp.protected_item && cp.observed_complete_replicas <
                                     cp.min_complete_replicas;
        if (role == "limited")
            continue;
        if (!(cp.keep && (cp.auto_fetch || protected_refetch) &&
              !cp.stop_seeding && cp.blocks_known && !cp.complete))
            continue;
        bool attempt = false;
        {
            std::lock_guard<std::mutex> lock(m_content_mutex);
            auto it = m_retention_fetch_attempts.find(cp.collection);
            if (it == m_retention_fetch_attempts.end() ||
                now >= it->second + 60) {
                m_retention_fetch_attempts[cp.collection] = now;
                attempt = true;
            }
        }
        if (!attempt)
            continue;
        peeria::catalog::CollectionManifest manifest;
        std::string err;
        if (!m_catalog->getCollection(cp.collection, manifest, err))
            continue;
        if (!retentionPlacementAllowsFetch(
                cp.collection, manifest.total_size, cp.protected_item,
                cp.min_complete_replicas))
            continue;
        if (quota > 0 && used + manifest.total_size > quota)
            continue;
        std::string response;
        std::string fetch_err;
        if (fetchCatalogCollectionContent(cp.collection, {}, response,
                                          fetch_err))
            used += manifest.total_size;
    }
    if (removed > 0) {
        addActivity("retention", "Retention maintenance removed " +
                                     std::to_string(removed) + " collection(s)");
        std::ostringstream ev;
        ev << "{\"removed\":" << removed << ",\"freed_bytes\":" << freed
           << "}";
        publishStreamEvent("cache", ev.str());
    }
}

bool Node::cleanupCatalogCollections(bool dry_run, uint64_t min_age_seconds,
                                     size_t max_collections,
                                     bool include_sanitized,
                                     std::string &response_json,
                                     std::string &error)
{
    error.clear();
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    if (max_collections == 0)
        max_collections = 256;
    if (max_collections > 4096)
        max_collections = 4096;
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    peeria::catalog::CollectionCleanupPlan plan;
    if (!peeria::catalog::buildCollectionCleanupPlan(
            *m_catalog, now, min_age_seconds, max_collections,
            [this](const std::string &cid) {
                std::lock_guard<std::mutex> lock(m_content_mutex);
                if (m_active_streams.count(cid))
                    return true;
                for (const auto &kv : m_pending_blocks) {
                    if (kv.second.collection == cid)
                        return true;
                }
                return false;
            },
            plan, error))
        return false;
    std::vector<std::string> ids;
    uint64_t freed = 0;
    for (const peeria::catalog::CollectionCleanupCandidate &candidate :
         plan.candidates) {
        if (!dry_run) {
            if (isCollectionPublicExported(candidate.meta.id))
                continue;
            purgeNodeCollection(candidate.meta.id);
        }
        ids.push_back(candidate.meta.id);
        freed += candidate.present_bytes;
    }
    uint64_t sanitized_files = 0;
    uint64_t sanitized_bytes = 0;
    if (include_sanitized) {
        std::set<std::string> ignoring(ids.begin(), ids.end());
        if (!peeria::catalog::cleanupOrphanSanitizedFiles(
                *m_catalog, m_cfg.data_dir, now, min_age_seconds, dry_run,
                ignoring, 4096, sanitized_files, sanitized_bytes, error))
            return false;
    }
    std::ostringstream out;
    out << "{\"ok\":true,\"dry_run\":"
        << (dry_run ? "true" : "false")
        << ",\"applied\":" << (dry_run ? "false" : "true")
        << ",\"min_age_seconds\":" << min_age_seconds
        << ",\"collection_ids\":[";
    bool first = true;
    for (const std::string &cid : ids) {
        if (!first) out << ",";
        first = false;
        out << peeria::json::quote(cid);
    }
    out << "],\"collection_count\":" << ids.size()
        << ",\"freed_bytes\":" << freed
        << ",\"sanitized_file_count\":" << sanitized_files
        << ",\"sanitized_bytes\":" << sanitized_bytes
        << ",\"skipped_referenced\":" << plan.skipped_referenced
        << ",\"skipped_recent\":" << plan.skipped_recent
        << ",\"skipped_busy\":" << plan.skipped_busy << "}\n";
    if (!dry_run && !ids.empty()) {
        addActivity("retention", "Cleanup removed " + std::to_string(ids.size()) +
                                     " unreferenced collection(s)");
        std::ostringstream ev;
        ev << "{\"removed\":" << ids.size() << ",\"freed_bytes\":" << freed
           << ",\"sanitized_files\":" << sanitized_files << "}";
        publishStreamEvent("cache", ev.str());
    }
    response_json = out.str();
    return true;
}
