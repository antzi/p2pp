#include "catalog_client.h"
#include "hashtags.h"
#include "post_activity.h"
#include "peer_policy.h"
#include "moderation.h"
#include "channel_manifest.h"
#include "json.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <sys/stat.h>

namespace peeria {
namespace catalog {

namespace {

std::string lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string blockKey(const std::string &collection, uint64_t block)
{
    return collection + ":" + std::to_string(block);
}

} // namespace

CatalogClient::CatalogClient(const std::string &data_dir)
    : m_data_dir(data_dir)
{
}

CatalogClient::~CatalogClient() = default;

bool CatalogClient::open(std::string &error)
{
    error.clear();
    std::error_code ec;
    if (!m_data_dir.empty())
        std::filesystem::create_directories(m_data_dir, ec);
    m_store = std::make_unique<CatalogStore>(
        m_data_dir + "/catalog.db");
    if (!m_store->ok()) {
        error = "cannot open catalog database: " + m_store->error();
        m_store.reset();
        m_sync.reset();
        return false;
    }
    m_sync = std::make_unique<CatalogSyncSession>(*m_store);
    loadRetentionSettings();
    return true;
}

void CatalogClient::loadRetentionSettings()
{
    RetentionSettings parsed = defaultRetentionSettings();
    std::ifstream f(m_data_dir + "/retention_policy.json");
    if (f) {
        std::ostringstream buf;
        buf << f.rdbuf();
        const std::string raw = buf.str();
        if (!raw.empty()) {
            std::string error;
            RetentionSettings loaded;
            if (parseRetentionSettingsJson(raw, loaded, error))
                parsed = std::move(loaded);
        }
    }
    std::lock_guard<std::mutex> lock(m_retention_mutex);
    m_retention_settings = std::move(parsed);
}

void CatalogClient::saveRetentionSettingsLocked() const
{
    const std::string path = m_data_dir + "/retention_policy.json";
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f)
        return;
    f << retentionSettingsToJson(m_retention_settings) << "\n";
    f.close();
    ::chmod(path.c_str(), 0600);
}

std::string CatalogClient::retentionSettingsJson() const
{
    std::lock_guard<std::mutex> lock(m_retention_mutex);
    return retentionSettingsToJson(m_retention_settings) + "\n";
}

bool CatalogClient::applyRetentionPolicyRequest(const std::string &raw,
                                                std::string &response_json,
                                                std::string &error)
{
    error.clear();
    json::Value body;
    if (!json::parse(raw, body, &error) || !body.isObject()) {
        if (error.empty())
            error = "retention policy request must be a JSON object";
        return false;
    }
    RetentionSettings updated;
    {
        std::lock_guard<std::mutex> lock(m_retention_mutex);
        updated = m_retention_settings;
    }
    if (!applyRetentionPolicyJson(body, updated.policy, error))
        return false;
    updated.updated_at = std::max<uint64_t>(static_cast<uint64_t>(std::time(nullptr)), updated.updated_at + 1);
    {
        std::lock_guard<std::mutex> lock(m_retention_mutex);
        m_retention_settings = std::move(updated);
        saveRetentionSettingsLocked();
    }
    response_json = retentionSettingsJson();
    return true;
}

bool CatalogClient::applyRetentionOverrideRequest(const std::string &raw,
                                                  std::string &response_json,
                                                  std::string &error)
{
    error.clear();
    json::Value body;
    if (!json::parse(raw, body, &error) || !body.isObject()) {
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
    if (!isHex(id, 64)) {
        error = "override id must be 64 hexadecimal characters";
        return false;
    }
    RetentionSettings updated;
    {
        std::lock_guard<std::mutex> lock(m_retention_mutex);
        updated = m_retention_settings;
    }
    auto &overrides = scope == "post" ? updated.post_overrides
                                      : updated.author_overrides;
    RetentionOverride ov;
    auto existing = overrides.find(id);
    if (existing != overrides.end())
        ov = existing->second;
    bool cleared = false;
    if (!applyRetentionOverrideJson(body, ov, cleared, error))
        return false;
    if (cleared)
        overrides.erase(id);
    else
        overrides[id] = ov;
    updated.updated_at = std::max<uint64_t>(static_cast<uint64_t>(std::time(nullptr)), updated.updated_at + 1);
    {
        std::lock_guard<std::mutex> lock(m_retention_mutex);
        m_retention_settings = std::move(updated);
        saveRetentionSettingsLocked();
    }
    response_json = retentionSettingsJson();
    return true;
}

bool CatalogClient::applyRetentionSettingsSyncJson(const std::string &raw,
                                                   bool &changed,
                                                   std::string &error)
{
    changed = false;
    error.clear();
    RetentionSettings remote;
    if (!parseRetentionSettingsJson(raw, remote, error))
        return false;
    std::lock_guard<std::mutex> lock(m_retention_mutex);
    if (remote.updated_at <= m_retention_settings.updated_at)
        return true;
    m_retention_settings = std::move(remote);
    saveRetentionSettingsLocked();
    changed = true;
    return true;
}

bool CatalogClient::retentionShouldAutoFetch(const std::string &post_id,
                                             const std::string &action) const
{
    std::string author;
    if (m_store) {
        FeedEntry target;
        std::string err;
        if (m_store->getEntryById(post_id, target, err))
            author = lower(target.author);
    }
    RetentionSettings settings;
    {
        std::lock_guard<std::mutex> lock(m_retention_mutex);
        settings = m_retention_settings;
    }
    const RetentionPolicy &policy = settings.policy;
    bool fetch = false;
    if (action == "share")
        fetch = policy.auto_fetch_on_share;
    else if (action == "comment")
        fetch = policy.auto_fetch_on_comment;
    else if (action == "positive_reaction")
        fetch = policy.auto_fetch_on_positive_reaction;
    bool stopped = false;
    auto apply = [&](const RetentionOverride &ov) {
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
                     pit->second.has_auto_fetch && pit->second.auto_fetch))
        return false;
    return fetch;
}

void CatalogClient::setCallbacks(CatalogClientCallbacks callbacks)
{
    m_cb = std::move(callbacks);
}

void CatalogClient::setIdentity(const CatalogIdentity &identity)
{
    m_identity = identity;
}

bool CatalogClient::identityReady() const
{
    return isHex(m_identity.identity_pk, 64) &&
           isHex(m_identity.root_pk, 64) &&
           isHex(m_identity.device_pk, 64) &&
           !m_identity.device_cert.empty();
}

AuthFields CatalogClient::authFields() const
{
    AuthFields auth;
    auth.root_pk = m_identity.root_pk;
    auth.device_pk = m_identity.device_pk;
    auth.device_cert = m_identity.device_cert;
    auth.root_chain = m_identity.root_chain;
    return auth;
}

bool CatalogClient::signWithCallbacks(const std::string &signing_bytes,
                                      std::string &sig_hex) const
{
    if (!m_cb.sign)
        return false;
    sig_hex.clear();
    return m_cb.sign(signing_bytes, sig_hex) && sig_hex.size() == 128;
}

void CatalogClient::sendHello(const std::string &recipient_pk_hex)
{
    if (!m_store || !m_sync || !m_cb.send_catalog || !isHex(recipient_pk_hex, 64))
        return;
    CatalogSyncMessage hello;
    std::string error;
    if (!m_sync->makeHelloFor(m_identity.identity_pk, recipient_pk_hex,
                              hello, error))
        return;
    std::string wire;
    if (!encodeCatalogSyncMessage(hello, wire, error))
        return;
    m_cb.send_catalog(recipient_pk_hex, wire);
}

void CatalogClient::requestCollection(const std::string &recipient_pk_hex,
                                      const std::string &collection_id)
{
    if (!m_sync || !m_cb.send_catalog || !isHex(recipient_pk_hex, 64) ||
        !isHex(collection_id, 64))
        return;
    CatalogSyncMessage msg;
    msg.type = CatalogSyncType::WantCollections;
    msg.ids.push_back(collection_id);
    std::string wire, error;
    if (encodeCatalogSyncMessage(msg, wire, error))
        m_cb.send_catalog(recipient_pk_hex, wire);
}

void CatalogClient::requestChannelFrom(const std::string &recipient_pk_hex,
                                       const std::string &tag,
                                       uint64_t cursor_ts,
                                       const std::string &cursor_id,
                                       uint32_t limit)
{
    if (!m_sync || !m_cb.send_catalog || !isHex(recipient_pk_hex, 64))
        return;
    const std::string canon = hashtags::canonicalize(tag);
    if (!hashtags::isValidCanonical(canon) || limit == 0 || limit > 64)
        return;
    CatalogSyncMessage msg;
    msg.type = CatalogSyncType::WantChannel;
    msg.channel_tag = canon;
    msg.cursor_ts = cursor_ts;
    msg.cursor_id = lower(cursor_id);
    msg.limit = limit;
    std::string wire, error;
    if (encodeCatalogSyncMessage(msg, wire, error))
        m_cb.send_catalog(lower(recipient_pk_hex), wire);
}

void CatalogClient::requestChannel(const std::string &tag, uint64_t cursor_ts,
                                   const std::string &cursor_id,
                                   uint32_t limit)
{
    if (!m_cb.list_contacts)
        return;
    const std::string canon = hashtags::canonicalize(tag);
    if (!hashtags::isValidCanonical(canon))
        return;
    for (const std::string &peer : m_cb.list_contacts()) {
        if (!isHex(peer, 64))
            continue;
        requestChannelFrom(peer, canon, cursor_ts, cursor_id, limit);
    }
}

void CatalogClient::requestEntryFrom(const std::string &recipient_pk_hex,
                                     const std::string &entry_id)
{
    if (!m_sync || !m_cb.send_catalog || !isHex(recipient_pk_hex, 64) ||
        !isHex(lower(entry_id), 64))
        return;
    CatalogSyncMessage msg;
    msg.type = CatalogSyncType::WantEntry;
    msg.entry_id = lower(entry_id);
    std::string wire, error;
    if (encodeCatalogSyncMessage(msg, wire, error))
        m_cb.send_catalog(lower(recipient_pk_hex), wire);
}

void CatalogClient::requestAuthorFeed(const std::string &recipient_pk_hex,
                                      const std::string &author_pk_hex)
{
    if (!m_store || !m_sync || !m_cb.send_catalog ||
        !isHex(recipient_pk_hex, 64) || !isHex(author_pk_hex, 64))
        return;
    const std::string recipient = lower(recipient_pk_hex);
    const std::string author = lower(author_pk_hex);
    uint64_t after_seq = 0;
    FeedHead local;
    std::string err;
    if (m_store->head(author, local, err))
        after_seq = local.head_seq;
    CatalogSyncMessage req;
    req.type = CatalogSyncType::WantSegments;
    req.author = author;
    req.after_seq = after_seq;
    req.limit = 16;
    std::string wire;
    if (encodeCatalogSyncMessage(req, wire, err))
        m_cb.send_catalog(recipient, wire);
}

void CatalogClient::requestFollowedFeed(const std::string &recipient_pk_hex)
{
    if (!isHex(recipient_pk_hex, 64))
        return;
    const std::string recipient = lower(recipient_pk_hex);
    bool following = false;
    if (m_cb.list_contacts) {
        for (const std::string &pk : m_cb.list_contacts()) {
            if (lower(pk) == recipient) {
                following = true;
                break;
            }
        }
    }
    if (!following && m_store) {
        std::vector<std::string> edges;
        std::string err;
        if (m_store->listFollowing(m_identity.identity_pk, edges, err)) {
            for (const std::string &pk : edges) {
                if (lower(pk) == recipient) {
                    following = true;
                    break;
                }
            }
        }
    }
    if (!following)
        return;
    requestAuthorFeed(recipient, recipient);
}

void CatalogClient::sendOwnHeadUpdateTo(const std::string &recipient_pk_hex)
{
    if (!m_store || !m_cb.send_catalog || !identityReady() ||
        !isHex(recipient_pk_hex, 64))
        return;
    const std::string recipient = lower(recipient_pk_hex);
    const std::string self = lower(m_identity.identity_pk);
    std::vector<std::string> followers;
    std::string err;
    m_store->listFollowers(self, followers, err);
    bool allowed = recipient == self;
    for (const std::string &pk : followers) {
        if (lower(pk) == recipient) {
            allowed = true;
            break;
        }
    }
    if (!allowed)
        return;
    FeedHead head;
    if (!m_store->head(self, head, err) || head.head_seq == 0)
        return;
    const CatalogSyncMessage update =
        CatalogSyncSession::makeHeadUpdate(head);
    std::string wire;
    if (encodeCatalogSyncMessage(update, wire, err))
        m_cb.send_catalog(recipient, wire);
}

void CatalogClient::handleCatalogMessage(const std::string &sender_pk_hex,
                                         const std::string &raw, uint64_t now)
{
    if (!m_store || !m_sync || !isHex(sender_pk_hex, 64) || raw.empty())
        return;
    const std::string sender = lower(sender_pk_hex);
    CatalogSyncMessage incoming;
    std::string error;
    if (!decodeCatalogSyncMessage(raw, incoming, error))
        return;
    if (incoming.type == CatalogSyncType::WantChannelPush ||
        incoming.type == CatalogSyncType::CancelChannelPush) {
        const std::string canon = hashtags::canonicalize(incoming.channel_tag);
        if (hashtags::isValidCanonical(canon)) {
            std::string serr;
            if (incoming.type == CatalogSyncType::WantChannelPush)
                (void)m_store->addChannelPushSubscriber(canon, sender, now,
                                                        serr);
            else
                (void)m_store->removeChannelPushSubscriber(canon, sender,
                                                           serr);
        }
        return;
    }
    /* Directional relation model: announcements are accepted only from peers
       we follow (or our own identity). A peer we do not follow cannot push its
       feed into our store merely by adding us as a contact. A followed peer
       may also relay public signed feeds it holds for contextual visibility /
       post-swarm resolution. */
    if ((incoming.type == CatalogSyncType::Hello ||
         incoming.type == CatalogSyncType::HeadUpdate) &&
        !incoming.heads.empty() && isHex(m_identity.identity_pk, 64)) {
        const std::string self = lower(m_identity.identity_pk);
        bool followed = sender == self;
        if (!followed && m_cb.list_contacts) {
            for (const std::string &pk : m_cb.list_contacts()) {
                if (lower(pk) == sender) {
                    followed = true;
                    break;
                }
            }
        }
        if (!followed) {
            std::vector<std::string> following;
            std::string ferr;
            if (m_store->listFollowing(self, following, ferr)) {
                for (const std::string &pk : following) {
                    if (lower(pk) == sender) {
                        followed = true;
                        break;
                    }
                }
            }
        }
        if (!followed)
            return;
        std::set<std::string> allowed_authors;
        allowed_authors.insert(self);
        allowed_authors.insert(sender);
        if (m_cb.list_contacts) {
            for (const std::string &pk : m_cb.list_contacts()) {
                if (isHex(lower(pk), 64))
                    allowed_authors.insert(lower(pk));
            }
        }
        if (m_store) {
            std::vector<std::string> following;
            std::string ferr;
            if (m_store->listFollowing(self, following, ferr)) {
                for (const std::string &pk : following) {
                    if (isHex(lower(pk), 64))
                        allowed_authors.insert(lower(pk));
                }
            }
        }
        incoming.heads.erase(
            std::remove_if(incoming.heads.begin(), incoming.heads.end(),
                           [&](const FeedHead &head) {
                               return allowed_authors.count(lower(head.author)) == 0;
                           }),
            incoming.heads.end());
        if (incoming.heads.empty())
            return;
    }
    std::vector<CatalogSyncMessage> replies;
    std::vector<FeedEntry> imported_entries;
    std::vector<PostActivity> imported_activity;
    if (!m_sync->handleMessage(incoming, now, replies, error,
                               &imported_entries, &imported_activity))
        return;
    if (m_cb.send_catalog) {
        for (const CatalogSyncMessage &reply : replies) {
            std::string wire;
            if (encodeCatalogSyncMessage(reply, wire, error))
                m_cb.send_catalog(sender, wire);
        }
    }

    if ((incoming.type == CatalogSyncType::WantPostActivity ||
         incoming.type == CatalogSyncType::PostActivity) &&
        isHex(incoming.post_id, 64)) {
        FeedEntry target;
        std::string err;
        if (m_store->getEntryById(incoming.post_id, target, err))
            m_store->recordPostActivityPeer(incoming.post_id, sender, now, err);
    }
    for (const FeedEntry &entry : imported_entries) {
        if (!(entry.kind == "post" || entry.kind == "repost" ||
              entry.kind.empty()))
            continue;
        std::string err;
        m_store->recordPostActivityPeer(entry.id, sender, now, err);
        requestPostActivity(entry.id, sender);
        requestModeration(entry.id, sender);
        requestPostOverlay(entry.id, sender);
        if (isHex(entry.author, 64) && identityReady() &&
            lower(entry.author) != lower(m_identity.identity_pk))
            requestUserBans(entry.author);
    }
    for (const PostActivity &activity : imported_activity) {
        requestModeration(activity.post_id, sender);
        requestPostOverlay(activity.post_id, sender);
        broadcastPostActivity(activity, sender);
    }
}

bool CatalogClient::publishEntry(const std::string &kind,
                                 const std::string &text,
                                 const std::vector<FeedMediaRef> &media,
                                 const std::string &repost_of,
                                 const std::string &extra,
                                 FeedEntry &out_entry, std::string &error)
{
    error.clear();
    if (!m_store || !m_sync) {
        error = "catalog store unavailable";
        return false;
    }
    if (!identityReady()) {
        error = "identity/device certificate is not ready";
        return false;
    }
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    const std::string normalized_repost = lower(repost_of);
    std::string merged_extra = extra;
    if (!normalized_repost.empty()) {
        if (!isHex(normalized_repost, 64)) {
            error = "repost_of must be 64 hexadecimal characters";
            return false;
        }
        FeedEntry target;
        if (!m_store->getEntryById(normalized_repost, target, error)) {
            error = "shared post not found locally; sync the post before sharing";
            return false;
        }
        bool have_extra_obj = !merged_extra.empty();
        bool have_ref_author = false;
        if (have_extra_obj) {
            json::Value parsed;
            if (!json::parse(merged_extra, parsed, &error) || !parsed.isObject()) {
                error = "post extra metadata must be a JSON object";
                return false;
            }
            have_ref_author = parsed.has("referenced_author");
        }
        if (!have_ref_author) {
            const std::string field =
                "\"referenced_author\":" + json::quote(lower(target.author));
            if (!have_extra_obj) {
                merged_extra = "{" + field + "}";
            } else {
                size_t pos = merged_extra.find_last_of('}');
                std::string before = merged_extra.substr(0, pos);
                while (!before.empty() &&
                       (before.back() == ' ' || before.back() == '\n' ||
                        before.back() == '\r' || before.back() == '\t'))
                    before.pop_back();
                const bool empty_obj = !before.empty() && before.back() == '{';
                merged_extra = before + (empty_obj ? "" : ",") + field + "}";
            }
        }
    }
    if (kind == "post" || kind == "repost" || kind.empty()) {
        PostMetadata meta;
        if (!merged_extra.empty() &&
            !parsePostMetadataExtra(merged_extra, meta, error))
            return false;
        std::vector<std::string> tags = hashtags::extractCanonical(text, 32);
        if (tags.empty())
            tags = meta.hashtags;
        if (!tags.empty() || meta.has_discoverable) {
            merged_extra = mergePostMetadataExtra(
                merged_extra, tags, meta.has_discoverable, meta.discoverable,
                error);
            if (error.size() > 0)
                return false;
        }
    }
    uint64_t seq = 0;
    if (!m_store->allocateSeq(m_identity.identity_pk, seq, error))
        return false;
    FeedEntry entry;
    entry.kind = kind;
    entry.author = m_identity.identity_pk;
    entry.seq = seq;
    entry.ts = now;
    entry.text = text;
    entry.media = media;
    entry.repost_of = normalized_repost.empty() ? repost_of : normalized_repost;
    entry.extra = merged_extra;
    entry.auth = authFields();
    std::string signing_bytes;
    if (!prepareFeedEntry(entry, signing_bytes, error))
        return false;
    std::string sig_hex;
    if (!signWithCallbacks(signing_bytes, sig_hex)) {
        error = "daemon signing unavailable";
        return false;
    }
    entry.auth.sig = sig_hex;
    const std::string raw = buildFeedEntryJson(entry);
    if (!m_store->addPendingEntry(entry, raw, now, error))
        return false;
    out_entry = entry;
    if (kind == "post" || kind == "repost" || kind.empty()) {
        PostMetadata pmeta;
        std::string perr;
        if (!merged_extra.empty() &&
            parsePostMetadataExtra(merged_extra, pmeta, perr) &&
            pmeta.has_discoverable && pmeta.discoverable) {
            for (const std::string &tag : pmeta.hashtags)
                broadcastChannelUpdate(tag, raw);
        }
    }
    if (isHex(normalized_repost, 64))
        ensurePostMediaRetained(normalized_repost, now, "share");
    return true;
}

void CatalogClient::broadcastHeadUpdate(const FeedHead &head)
{
    if (!m_cb.send_catalog)
        return;
    const CatalogSyncMessage update = CatalogSyncSession::makeHeadUpdate(head);
    std::string wire;
    std::string error;
    if (!encodeCatalogSyncMessage(update, wire, error))
        return;
    std::set<std::string> targets;
    if (m_cb.list_contacts) {
        for (const std::string &pk : m_cb.list_contacts()) {
            if (isHex(pk, 64))
                targets.insert(lower(pk));
        }
    }
    /* Announce our own feed to followers (the relation direction that grants
       them subscription). Contacts that do not follow us will filter/drop
       this update on receive. */
    if (m_store && isHex(m_identity.identity_pk, 64)) {
        std::vector<std::string> followers;
        std::string ferr;
        if (m_store->listFollowers(lower(m_identity.identity_pk), followers,
                                   ferr)) {
            for (const std::string &pk : followers) {
                if (isHex(pk, 64))
                    targets.insert(lower(pk));
            }
        }
        targets.insert(lower(m_identity.identity_pk));
    }
    for (const std::string &pk : targets)
        m_cb.send_catalog(pk, wire);
}

bool CatalogClient::flushPending(uint64_t now, std::string &error)
{
    error.clear();
    if (!m_store || !m_sync)
        return false;
    if (!identityReady())
        return true;
    const std::string author = m_identity.identity_pk;
    std::vector<PendingEntry> pending;
    if (!m_store->listPendingEntries(author, pending, error))
        return false;
    if (pending.empty())
        return true;
    {
        FeedHead initial_head;
        if (!m_store->head(author, initial_head, error))
            return false;
        if (pending.front().entry.seq <= initial_head.head_seq) {
            if (!m_store->removePendingEntriesThrough(
                    author, initial_head.head_seq, error))
                return false;
            if (!m_store->listPendingEntries(author, pending, error) ||
                pending.empty())
                return true;
        }
    }
    size_t index = 0;
    while (index < pending.size()) {
        std::vector<std::string> raws;
        size_t bytes = 0;
        while (index < pending.size() && raws.size() < 256) {
            const std::string &raw = pending[index].raw;
            if (!raws.empty() && bytes + raw.size() > 400 * 1024)
                break;
            raws.push_back(raw);
            bytes += raw.size();
            ++index;
        }
        FeedHead head;
        if (!m_store->head(author, head, error))
            return false;
        const std::string prev_hash =
            head.head_seq == 0 ? genesisFeedHash() : head.head_segment;
        FeedSegment segment;
        std::string signing_bytes;
        AuthFields auth = authFields();
        if (!prepareFeedSegment(author, raws, prev_hash, now, auth, now,
                                segment, signing_bytes, error))
            return false;
        std::string sig_hex;
        if (!signWithCallbacks(signing_bytes, sig_hex)) {
            error = "daemon signing unavailable";
            return false;
        }
        segment.auth.sig = sig_hex;
        if (!m_store->addSegment(segment, now, error))
            return false;
        if (!m_store->removePendingEntriesThrough(author, segment.last_seq,
                                                  error))
            return false;
        FeedHead new_head;
        if (!m_store->head(author, new_head, error))
            return false;
        broadcastHeadUpdate(new_head);
        if (segment.last_seq == pending.back().entry.seq)
            break;
    }
    return true;
}

bool CatalogClient::signAndStorePostActivity(PostActivity &activity,
                                             uint64_t now,
                                             std::string &error)
{
    error.clear();
    if (!m_store) {
        error = "catalog store unavailable";
        return false;
    }
    if (!identityReady()) {
        error = "identity/device certificate is not ready";
        return false;
    }
    activity.author = m_identity.identity_pk;
    if (activity.ts == 0)
        activity.ts = now == 0 ? static_cast<uint64_t>(std::time(nullptr)) : now;
    activity.auth = authFields();
    std::string signing_bytes;
    if (!preparePostActivity(activity, signing_bytes, error))
        return false;
    std::string sig_hex;
    if (!signWithCallbacks(signing_bytes, sig_hex)) {
        error = "daemon signing unavailable";
        return false;
    }
    activity.auth.sig = sig_hex;
    const std::string raw = buildPostActivityJson(activity);
    bool inserted = false;
    if (!m_store->addPostActivity(raw, now == 0 ? static_cast<uint64_t>(std::time(nullptr)) : now,
                                  nullptr, inserted, error))
        return false;
    return true;
}

void CatalogClient::broadcastPostActivity(const PostActivity &activity,
                                          const std::string &exclude_pk_hex)
{
    if (!m_store || !m_cb.send_catalog || !isHex(activity.post_id, 64))
        return;
    std::vector<std::string> peers;
    std::string error;
    m_store->listPostActivityPeers(activity.post_id, peers, error);
    FeedEntry target;
    if (m_store->getEntryById(activity.post_id, target, error) &&
        isHex(target.author, 64))
        peers.push_back(lower(target.author));
    CatalogSyncMessage msg;
    msg.type = CatalogSyncType::PostActivity;
    msg.post_id = activity.post_id;
    msg.items.push_back(buildPostActivityJson(activity));
    std::string wire;
    if (!encodeCatalogSyncMessage(msg, wire, error))
        return;
    std::set<std::string> sent;
    for (const std::string &raw_peer : peers) {
        const std::string peer = lower(raw_peer);
        if (!isHex(peer, 64) || peer == exclude_pk_hex ||
            !sent.insert(peer).second)
            continue;
        m_cb.send_catalog(peer, wire);
    }
}

void CatalogClient::requestModeration(const std::string &post_id,
                                       const std::string &recipient_pk_hex)
{
    if (!m_store || !m_sync || !m_cb.send_catalog || !isHex(post_id, 64))
        return;
    const std::string pid = lower(post_id);
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    auto last = m_moderation_requested.find(pid);
    if (last != m_moderation_requested.end() && now < last->second + 15)
        return;
    m_moderation_requested[pid] = now;
    CatalogSyncMessage req;
    req.type = CatalogSyncType::WantModeration;
    req.post_id = pid;
    std::string wire, error;
    if (!encodeCatalogSyncMessage(req, wire, error))
        return;
    std::vector<std::string> peers;
    if (isHex(recipient_pk_hex, 64)) {
        peers.push_back(lower(recipient_pk_hex));
    } else {
        m_store->listPostActivityPeers(pid, peers, error);
        FeedEntry target;
        if (m_store->getEntryById(pid, target, error) &&
            isHex(target.author, 64))
            peers.push_back(lower(target.author));
    }
    std::set<std::string> sent;
    for (const std::string &raw_peer : peers) {
        const std::string peer = lower(raw_peer);
        if (!isHex(peer, 64) || !sent.insert(peer).second)
            continue;
        m_cb.send_catalog(peer, wire);
    }
}

void CatalogClient::broadcastModerationRecord(
    const std::string &post_id, const std::string &raw_record,
    const std::string &exclude_pk_hex)
{
    if (!m_store || !m_cb.send_catalog || !isHex(post_id, 64) ||
        raw_record.empty())
        return;
    const std::string pid = lower(post_id);
    CatalogSyncMessage msg;
    msg.type = CatalogSyncType::Moderation;
    msg.post_id = pid;
    msg.items.push_back(raw_record);
    std::string wire, error;
    if (!encodeCatalogSyncMessage(msg, wire, error))
        return;
    std::vector<std::string> peers;
    m_store->listPostActivityPeers(pid, peers, error);
    FeedEntry target;
    if (m_store->getEntryById(pid, target, error) &&
        isHex(target.author, 64))
        peers.push_back(lower(target.author));
    if (isHex(m_identity.identity_pk, 64))
        peers.push_back(lower(m_identity.identity_pk));
    std::set<std::string> sent;
    for (const std::string &raw_peer : peers) {
        const std::string peer = lower(raw_peer);
        if (!isHex(peer, 64) || peer == lower(exclude_pk_hex) ||
            !sent.insert(peer).second)
            continue;
        m_cb.send_catalog(peer, wire);
    }
}

void CatalogClient::requestUserBans(const std::string &owner_pk_hex,
                                    const std::string &recipient_pk_hex)
{
    if (!m_store || !m_sync || !m_cb.send_catalog ||
        !isHex(owner_pk_hex, 64))
        return;
    const std::string owner = lower(owner_pk_hex);
    const std::string recipient
        = isHex(recipient_pk_hex, 64) ? lower(recipient_pk_hex) : owner;
    if (owner == m_identity.identity_pk && !isHex(recipient_pk_hex, 64))
        return;
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    const std::string key = owner + ":" + recipient;
    auto last = m_user_bans_requested.find(key);
    if (last != m_user_bans_requested.end() && now < last->second + 15)
        return;
    m_user_bans_requested[key] = now;
    CatalogSyncMessage req;
    req.type = CatalogSyncType::WantUserBans;
    req.ban_owner = owner;
    std::string wire, error;
    if (!encodeCatalogSyncMessage(req, wire, error))
        return;
    m_cb.send_catalog(recipient, wire);
}

void CatalogClient::broadcastUserBanRecord(const std::string &raw_record,
                                           const std::string &exclude_pk_hex)
{
    if (!m_store || !m_cb.send_catalog || raw_record.empty() ||
        !identityReady())
        return;
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    peeria::moderation::UserBanRecord parsed;
    std::string error;
    if (!peeria::moderation::verifyUserBanEnvelope(raw_record, now, 300,
                                                   parsed, error))
        return;
    const std::string self = lower(m_identity.identity_pk);
    if (parsed.owner != self)
        return;
    CatalogSyncMessage msg;
    msg.type = CatalogSyncType::UserBans;
    msg.ban_owner = self;
    msg.items.push_back(raw_record);
    std::string wire;
    if (!encodeCatalogSyncMessage(msg, wire, error))
        return;
    std::vector<std::string> peers;
    if (m_cb.list_contacts) {
        for (const std::string &pk : m_cb.list_contacts())
            peers.push_back(pk);
    }
    std::string lerr;
    m_store->listFollowers(self, peers, lerr);
    m_store->listFollowing(self, peers, lerr);
    peers.push_back(self);
    std::set<std::string> sent;
    for (const std::string &raw_peer : peers) {
        const std::string peer = lower(raw_peer);
        if (!isHex(peer, 64) || peer == lower(exclude_pk_hex) ||
            !sent.insert(peer).second)
            continue;
        m_cb.send_catalog(peer, wire);
    }
}

void CatalogClient::requestPostOverlay(const std::string &post_id,
                                       const std::string &recipient_pk_hex)
{
    if (!m_store || !m_sync || !m_cb.send_catalog || !isHex(post_id, 64))
        return;
    const std::string pid = lower(post_id);
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    auto last = m_post_overlay_requested.find(pid);
    if (last != m_post_overlay_requested.end() && now < last->second + 15)
        return;
    m_post_overlay_requested[pid] = now;
    CatalogSyncMessage req;
    req.type = CatalogSyncType::WantPostOverlay;
    req.post_id = pid;
    std::string wire, error;
    if (!encodeCatalogSyncMessage(req, wire, error))
        return;
    std::vector<std::string> peers;
    if (isHex(recipient_pk_hex, 64)) {
        peers.push_back(lower(recipient_pk_hex));
    } else {
        m_store->listPostActivityPeers(pid, peers, error);
        FeedEntry target;
        if (m_store->getEntryById(pid, target, error) &&
            isHex(target.author, 64))
            peers.push_back(lower(target.author));
    }
    std::set<std::string> sent;
    for (const std::string &raw_peer : peers) {
        const std::string peer = lower(raw_peer);
        if (!isHex(peer, 64) || !sent.insert(peer).second)
            continue;
        m_cb.send_catalog(peer, wire);
    }
}

void CatalogClient::broadcastPostOverlayRecord(
    const std::string &post_id, const std::string &raw_record,
    const std::string &exclude_pk_hex)
{
    if (!m_store || !m_cb.send_catalog || !isHex(post_id, 64) ||
        raw_record.empty())
        return;
    const std::string pid = lower(post_id);
    CatalogSyncMessage msg;
    msg.type = CatalogSyncType::PostOverlay;
    msg.post_id = pid;
    msg.items.push_back(raw_record);
    std::string wire, error;
    if (!encodeCatalogSyncMessage(msg, wire, error))
        return;
    std::vector<std::string> peers;
    m_store->listPostActivityPeers(pid, peers, error);
    FeedEntry target;
    if (m_store->getEntryById(pid, target, error) &&
        isHex(target.author, 64))
        peers.push_back(lower(target.author));
    if (isHex(m_identity.identity_pk, 64))
        peers.push_back(lower(m_identity.identity_pk));
    std::set<std::string> sent;
    for (const std::string &raw_peer : peers) {
        const std::string peer = lower(raw_peer);
        if (!isHex(peer, 64) || peer == lower(exclude_pk_hex) ||
            !sent.insert(peer).second)
            continue;
        m_cb.send_catalog(peer, wire);
    }
}

void CatalogClient::requestChannelManifest(const std::string &tag,
                                          const std::string &owner_pk_hex,
                                          const std::string &recipient_pk_hex)
{
    if (!m_store || !m_sync || !m_cb.send_catalog)
        return;
    const std::string canon = hashtags::canonicalize(tag);
    if (!hashtags::isValidCanonical(canon))
        return;
    const std::string owner = owner_pk_hex.empty() ? std::string()
                                                   : lower(owner_pk_hex);
    if (!owner.empty() && !isHex(owner, 64))
        return;
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    const std::string key = canon + ":" + owner;
    auto last = m_channel_manifest_requested.find(key);
    if (last != m_channel_manifest_requested.end() && now < last->second + 15)
        return;
    m_channel_manifest_requested[key] = now;
    CatalogSyncMessage req;
    req.type = CatalogSyncType::WantChannelManifest;
    req.channel_tag = canon;
    req.manifest_owner = owner;
    std::string wire, error;
    if (!encodeCatalogSyncMessage(req, wire, error))
        return;
    std::vector<std::string> peers;
    if (isHex(recipient_pk_hex, 64)) {
        peers.push_back(lower(recipient_pk_hex));
    } else {
        if (m_cb.list_contacts) {
            for (const std::string &pk : m_cb.list_contacts())
                peers.push_back(pk);
        }
        if (!owner.empty())
            peers.push_back(owner);
        if (isHex(m_identity.identity_pk, 64)) {
            std::string lerr;
            m_store->listFollowers(lower(m_identity.identity_pk), peers, lerr);
            m_store->listFollowing(lower(m_identity.identity_pk), peers, lerr);
        }
    }
    std::set<std::string> sent;
    for (const std::string &raw_peer : peers) {
        const std::string peer = lower(raw_peer);
        if (!isHex(peer, 64) || !sent.insert(peer).second)
            continue;
        m_cb.send_catalog(peer, wire);
    }
}

void CatalogClient::broadcastChannelManifest(const std::string &raw_record,
                                             const std::string &exclude_pk_hex)
{
    if (!m_store || !m_cb.send_catalog || raw_record.empty() ||
        !identityReady())
        return;
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    peeria::channel::ChannelManifest manifest;
    std::string error;
    if (!peeria::channel::verifyManifestEnvelope(raw_record, now, 300,
                                                 manifest, error))
        return;
    const std::string self = lower(m_identity.identity_pk);
    if (manifest.owner != self)
        return;
    CatalogSyncMessage msg;
    msg.type = CatalogSyncType::ChannelManifests;
    msg.channel_tag = manifest.tag;
    msg.manifest_owner = self;
    msg.items.push_back(raw_record);
    std::string wire;
    if (!encodeCatalogSyncMessage(msg, wire, error))
        return;
    std::vector<std::string> peers;
    if (m_cb.list_contacts) {
        for (const std::string &pk : m_cb.list_contacts())
            peers.push_back(pk);
    }
    std::string lerr;
    m_store->listFollowers(self, peers, lerr);
    m_store->listFollowing(self, peers, lerr);
    peers.push_back(self);
    std::set<std::string> sent;
    for (const std::string &raw_peer : peers) {
        const std::string peer = lower(raw_peer);
        if (!isHex(peer, 64) || peer == lower(exclude_pk_hex) ||
            !sent.insert(peer).second)
            continue;
        m_cb.send_catalog(peer, wire);
    }
}

void CatalogClient::requestChannelActions(const std::string &tag,
                                          const std::string &owner_pk_hex,
                                          const std::string &recipient_pk_hex)
{
    if (!m_store || !m_sync || !m_cb.send_catalog)
        return;
    const std::string canon = hashtags::canonicalize(tag);
    if (!hashtags::isValidCanonical(canon))
        return;
    const std::string owner = owner_pk_hex.empty() ? std::string()
                                                   : lower(owner_pk_hex);
    if (!owner.empty() && !isHex(owner, 64))
        return;
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    const std::string key = "actions:" + canon + ":" + owner;
    auto last = m_channel_manifest_requested.find(key);
    if (last != m_channel_manifest_requested.end() && now < last->second + 15)
        return;
    m_channel_manifest_requested[key] = now;
    CatalogSyncMessage req;
    req.type = CatalogSyncType::WantChannelActions;
    req.channel_tag = canon;
    req.manifest_owner = owner;
    std::string wire, error;
    if (!encodeCatalogSyncMessage(req, wire, error))
        return;
    std::vector<std::string> peers;
    if (isHex(recipient_pk_hex, 64)) {
        peers.push_back(lower(recipient_pk_hex));
    } else {
        if (m_cb.list_contacts) {
            for (const std::string &pk : m_cb.list_contacts())
                peers.push_back(pk);
        }
        if (!owner.empty())
            peers.push_back(owner);
        if (isHex(m_identity.identity_pk, 64)) {
            std::string lerr;
            m_store->listFollowers(lower(m_identity.identity_pk), peers, lerr);
            m_store->listFollowing(lower(m_identity.identity_pk), peers, lerr);
        }
    }
    std::set<std::string> sent;
    for (const std::string &raw_peer : peers) {
        const std::string peer = lower(raw_peer);
        if (!isHex(peer, 64) || !sent.insert(peer).second)
            continue;
        m_cb.send_catalog(peer, wire);
    }
}

void CatalogClient::broadcastChannelAction(const std::string &raw_record,
                                           const std::string &exclude_pk_hex)
{
    if (!m_store || !m_cb.send_catalog || raw_record.empty() ||
        !identityReady())
        return;
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    peeria::channel::ChannelAction action;
    std::string error;
    if (!peeria::channel::verifyActionEnvelope(raw_record, now, 300, action,
                                               nullptr, error))
        return;
    const std::string self = lower(m_identity.identity_pk);
    if (action.actor != self)
        return;
    CatalogSyncMessage msg;
    msg.type = CatalogSyncType::ChannelActions;
    msg.channel_tag = action.channel_tag;
    msg.manifest_owner = action.owner;
    msg.items.push_back(raw_record);
    std::string wire;
    if (!encodeCatalogSyncMessage(msg, wire, error))
        return;
    std::vector<std::string> peers;
    if (m_cb.list_contacts) {
        for (const std::string &pk : m_cb.list_contacts())
            peers.push_back(pk);
    }
    std::string lerr;
    m_store->listFollowers(self, peers, lerr);
    m_store->listFollowing(self, peers, lerr);
    peers.push_back(action.owner);
    peers.push_back(self);
    std::set<std::string> sent;
    for (const std::string &raw_peer : peers) {
        const std::string peer = lower(raw_peer);
        if (!isHex(peer, 64) || peer == lower(exclude_pk_hex) ||
            !sent.insert(peer).second)
            continue;
        m_cb.send_catalog(peer, wire);
    }
}

void CatalogClient::setChannelPushSubscription(
    const std::string &tag, bool enabled, const std::string &recipient_pk_hex)
{
    if (!m_store || !m_sync || !m_cb.send_catalog)
        return;
    const std::string canon = hashtags::canonicalize(tag);
    if (!hashtags::isValidCanonical(canon))
        return;
    CatalogSyncMessage msg;
    msg.type = enabled ? CatalogSyncType::WantChannelPush
                       : CatalogSyncType::CancelChannelPush;
    msg.channel_tag = canon;
    std::string wire, error;
    if (!encodeCatalogSyncMessage(msg, wire, error))
        return;
    std::vector<std::string> peers;
    if (isHex(recipient_pk_hex, 64)) {
        peers.push_back(lower(recipient_pk_hex));
    } else {
        if (m_cb.list_contacts) {
            for (const std::string &pk : m_cb.list_contacts())
                peers.push_back(pk);
        }
        if (isHex(m_identity.identity_pk, 64)) {
            std::string lerr;
            const std::string self = lower(m_identity.identity_pk);
            m_store->listFollowers(self, peers, lerr);
            m_store->listFollowing(self, peers, lerr);
        }
    }
    std::set<std::string> sent;
    for (const std::string &raw_peer : peers) {
        const std::string peer = lower(raw_peer);
        if (!isHex(peer, 64) || !sent.insert(peer).second)
            continue;
        m_cb.send_catalog(peer, wire);
    }
}

void CatalogClient::broadcastChannelUpdate(const std::string &tag,
                                           const std::string &raw_entry,
                                           const std::string &exclude_pk_hex)
{
    if (!m_store || !m_cb.send_catalog || raw_entry.empty())
        return;
    const std::string canon = hashtags::canonicalize(tag);
    if (!hashtags::isValidCanonical(canon))
        return;
    std::vector<std::string> subscribers;
    std::string error;
    if (!m_store->listChannelPushSubscribers(canon, subscribers, error) ||
        subscribers.empty())
        return;
    CatalogSyncMessage msg;
    msg.type = CatalogSyncType::ChannelUpdate;
    msg.channel_tag = canon;
    msg.items.push_back(raw_entry);
    std::string wire;
    if (!encodeCatalogSyncMessage(msg, wire, error))
        return;
    std::set<std::string> sent;
    for (const std::string &raw_peer : subscribers) {
        const std::string peer = lower(raw_peer);
        if (!isHex(peer, 64) || peer == lower(exclude_pk_hex) ||
            !sent.insert(peer).second)
            continue;
        m_cb.send_catalog(peer, wire);
    }
}

bool CatalogClient::publishComment(const std::string &post_id,
                                   const std::string &parent_id,
                                   const std::string &text,
                                   const std::vector<FeedMediaRef> &media,
                                   PostActivity &out_activity,
                                   std::string &error, uint64_t now,
                                   const std::vector<std::string> &relation_proofs)
{
    error.clear();
    if (!m_store || !m_sync) {
        error = "catalog store unavailable";
        return false;
    }
    const std::string pid = lower(post_id);
    const std::string parent = lower(parent_id);
    if (!isHex(pid, 64)) {
        error = "post_id must be 64 hexadecimal characters";
        return false;
    }
    if (!parent.empty() && !isHex(parent, 64)) {
        error = "parent_id must be empty or 64 hexadecimal characters";
        return false;
    }
    if (text.empty() && media.empty()) {
        error = "comment text or media is required";
        return false;
    }
    FeedEntry target;
    if (!m_store->getEntryById(pid, target, error)) {
        error = "post not found locally; sync the post before commenting";
        return false;
    }
    if (!parent.empty()) {
        std::string praw;
        PostActivity parent_activity;
        if (!m_store->getPostActivityRaw(parent, praw, error) ||
            !parsePostActivityJson(praw, parent_activity, error) ||
            parent_activity.kind != "comment" ||
            parent_activity.post_id != pid) {
            error = "parent comment not found on this post";
            return false;
        }
    }
    if (now == 0)
        now = static_cast<uint64_t>(std::time(nullptr));
    PostActivity activity;
    activity.kind = "comment";
    activity.post_id = pid;
    activity.parent_id = parent;
    activity.text = text;
    activity.media = media;
    activity.ts = now;
    activity.extra = "{\"post_id\":" + json::quote(pid) +
                     ",\"parent_id\":" + json::quote(parent) + "}";
    if (!relation_proofs.empty()) {
        const std::string merged = peer::mergeCommentProofsExtra(
            activity.extra, relation_proofs, error);
        if (merged.empty() && !error.empty())
            return false;
        activity.extra = merged;
    }
    if (!signAndStorePostActivity(activity, now, error))
        return false;
    out_activity = activity;
    broadcastPostActivity(activity);
    ensurePostMediaRetained(pid, now, "comment");
    return true;
}

bool CatalogClient::publishReaction(const std::string &post_id,
                                    const std::string &reaction, bool remove,
                                    const std::string &scope,
                                    PostActivity &out_activity,
                                    std::string &error, uint64_t now)
{
    error.clear();
    if (!m_store || !m_sync) {
        error = "catalog store unavailable";
        return false;
    }
    const std::string pid = lower(post_id);
    if (!isHex(pid, 64)) {
        error = "post_id must be 64 hexadecimal characters";
        return false;
    }
    if (reaction.empty() || reaction.size() > 64) {
        error = "reaction is required";
        return false;
    }
    const std::string clean_scope =
        scope.empty() ? std::string("content") : lower(scope);
    if (clean_scope != "content" && clean_scope != "post") {
        error = "reaction scope must be content or post";
        return false;
    }
    FeedEntry target;
    if (!m_store->getEntryById(pid, target, error)) {
        error = "post not found locally; sync the post before reacting";
        return false;
    }
    if (now == 0)
        now = static_cast<uint64_t>(std::time(nullptr));
    PostActivity activity;
    activity.kind = clean_scope == "post" ? "assessment" : "reaction";
    activity.post_id = pid;
    activity.ts = now;
    activity.extra = "{\"post_id\":" + json::quote(pid) +
                     ",\"reaction\":" + json::quote(reaction) +
                     ",\"scope\":" + json::quote(clean_scope) +
                     ",\"remove\":" + (remove ? "true" : "false") + "}";
    if (!signAndStorePostActivity(activity, now, error))
        return false;
    out_activity = activity;
    broadcastPostActivity(activity);
    if (activity.kind == "reaction" && !remove &&
        isPositiveContentReaction(reaction))
        ensurePostMediaRetained(pid, now, "positive_reaction");
    return true;
}

bool CatalogClient::listPostActivity(const std::string &post_id,
                                     size_t limit,
                                     std::vector<StoredPostActivity> &out,
                                     std::string &error) const
{
    if (!m_store) {
        error = "catalog store unavailable";
        return false;
    }
    return m_store->listPostActivity(post_id, limit, out, error);
}

void CatalogClient::requestPostActivity(const std::string &post_id,
                                        const std::string &recipient_pk_hex)
{
    if (!m_store || !m_sync || !m_cb.send_catalog ||
        !isHex(post_id, 64))
        return;
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    auto last = m_activity_requested.find(post_id);
    if (last != m_activity_requested.end() && now < last->second + 15)
        return;
    m_activity_requested[post_id] = now;
    CatalogSyncMessage req;
    req.type = CatalogSyncType::WantPostActivity;
    req.post_id = post_id;
    std::vector<StoredPostActivity> records;
    std::string error;
    if (m_store->listPostActivity(post_id, 2048, records, error)) {
        const size_t start = records.size() > 64 ? records.size() - 64 : 0;
        for (size_t i = start; i < records.size(); ++i)
            req.ids.push_back(records[i].activity.id);
    }
    std::string wire;
    if (!encodeCatalogSyncMessage(req, wire, error))
        return;
    std::vector<std::string> peers;
    if (isHex(recipient_pk_hex, 64)) {
        peers.push_back(lower(recipient_pk_hex));
    } else {
        m_store->listPostActivityPeers(post_id, peers, error);
        FeedEntry target;
        if (m_store->getEntryById(post_id, target, error) &&
            isHex(target.author, 64))
            peers.push_back(lower(target.author));
    }
    std::set<std::string> sent;
    for (const std::string &raw_peer : peers) {
        const std::string peer = lower(raw_peer);
        if (!isHex(peer, 64) || !sent.insert(peer).second)
            continue;
        m_cb.send_catalog(peer, wire);
    }
}

void CatalogClient::ensurePostMediaRetained(const std::string &post_id,
                                            uint64_t now,
                                            const std::string &action)
{
    if (!m_store || !isHex(post_id, 64))
        return;
    if (!action.empty() && !retentionShouldAutoFetch(post_id, action))
        return;
    FeedEntry target;
    std::string error;
    if (!m_store->getEntryById(post_id, target, error))
        return;
    if (now == 0)
        now = static_cast<uint64_t>(std::time(nullptr));
    std::set<std::string> seen;
    for (const FeedMediaRef &ref : target.media) {
        if (!seen.insert(ref.collection).second)
            continue;
        CollectionManifest manifest;
        if (!m_store->getCollection(ref.collection, manifest, error))
            continue;
        bool blocks_known = false;
        if (!m_store->hasCollectionBlockHashes(ref.collection, blocks_known,
                                               error) ||
            !blocks_known)
            continue;
        uint64_t present = 0;
        if (!m_store->countPresentBlocks(ref.collection, present, error))
            continue;
        const uint64_t count =
            manifest.block_size > 0
                ? (manifest.total_size + manifest.block_size - 1) /
                      manifest.block_size
                : 0;
        if (count == 0 || present >= count)
            continue;
        CatalogFetchResult result;
        std::string fetch_error;
        fetchCollection(ref.collection, {}, now, result, fetch_error);
    }
}

void CatalogClient::sendHaveBlocks(
    const std::string &collection,
    const std::vector<std::pair<uint64_t, uint64_t>> &ranges,
    const std::string &exclude_pk_hex)
{
    if (ranges.empty() || !m_cb.send_content || !m_cb.list_contacts)
        return;
    ContentMessage msg;
    msg.type = ContentMessageType::HaveBlocks;
    msg.collection = collection;
    msg.ranges = ranges;
    std::string wire;
    std::string error;
    if (!encodeContentMessage(msg, wire, error))
        return;
    for (const std::string &pk : m_cb.list_contacts()) {
        if (!exclude_pk_hex.empty() && pk == exclude_pk_hex)
            continue;
        m_cb.send_content(pk, wire);
    }
}

bool CatalogClient::publishLocalCollection(
    const std::string &title,
    const std::vector<ContentFileSource> &sources, uint64_t now,
    CollectionManifest &out_manifest, std::string &error)
{
    error.clear();
    if (!m_store || !m_sync) {
        error = "catalog store unavailable";
        return false;
    }
    if (!identityReady()) {
        error = "identity/device certificate is not ready";
        return false;
    }
    CollectionContent content;
    content.manifest.author = m_identity.identity_pk;
    content.manifest.ts = now;
    content.manifest.title = title;
    content.manifest.auth = authFields();
    if (!buildCollectionContent(content, sources, 0, error))
        return false;
    std::string signing_bytes;
    if (!prepareCollectionManifest(content.manifest, signing_bytes, error))
        return false;
    std::string sig_hex;
    if (!signWithCallbacks(signing_bytes, sig_hex)) {
        error = "daemon signing unavailable";
        return false;
    }
    content.manifest.auth.sig = sig_hex;
    if (!verifyCollectionManifest(content.manifest, now, 300, "post", error))
        return false;
    if (!m_store->addCollection(content.manifest, now, error))
        return false;
    const std::string blocks_raw = buildCollectionBlockHashesJson(content);
    if (!m_store->setCollectionBlockHashes(content.manifest.id, blocks_raw,
                                           now, error))
        return false;
    std::map<std::string, std::string> source_map;
    for (const ContentFileSource &src : sources)
        source_map[src.path] = src.source_path;
    if (!m_store->setCollectionSources(content.manifest.id, source_map, error))
        return false;
    for (uint64_t block = 0; block < content.block_hashes.size(); ++block) {
        if (!m_store->markBlockPresent(content.manifest.id, block, error))
            return false;
    }
    std::vector<uint64_t> all_blocks(content.block_hashes.size());
    for (size_t i = 0; i < all_blocks.size(); ++i)
        all_blocks[i] = static_cast<uint64_t>(i);
    sendHaveBlocks(content.manifest.id, compressBlockRanges(all_blocks));
    out_manifest = content.manifest;
    return true;
}

bool CatalogClient::loadCollectionContent(const std::string &id,
                                          CollectionManifest &manifest,
                                          CollectionContent &content,
                                          std::string &error) const
{
    if (!m_store) {
        error = "catalog store unavailable";
        return false;
    }
    if (!m_store->getCollection(id, manifest, error))
        return false;
    std::vector<std::string> hashes;
    if (!m_store->getCollectionBlockHashes(id, hashes, error))
        return false;
    content.manifest = manifest;
    content.block_hashes = std::move(hashes);
    return verifyCollectionContent(content, error);
}

bool CatalogClient::collectionActualPaths(
    const std::string &id, const CollectionManifest &manifest,
    std::map<std::string, std::string> &paths, bool &using_local_sources,
    std::string &error) const
{
    paths.clear();
    using_local_sources = false;
    std::map<std::string, std::string> sources;
    if (!m_store->getCollectionSources(id, sources, error))
        return false;
    if (!sources.empty()) {
        if (sources.size() != manifest.files.size()) {
            error = "collection source map is incomplete";
            return false;
        }
        for (const CollectionFile &f : manifest.files) {
            auto it = sources.find(f.path);
            if (it == sources.end()) {
                error = "collection source map missing " + f.path;
                return false;
            }
            paths[f.path] = it->second;
        }
        using_local_sources = true;
        return true;
    }
    const std::string root =
        (std::filesystem::path(m_data_dir) / "collections" / id).string();
    for (const CollectionFile &f : manifest.files)
        paths[f.path] = (std::filesystem::path(root) / f.path).string();
    return true;
}

void CatalogClient::handleContentMessage(const std::string &sender_pk_hex,
                                         const std::string &raw, uint64_t now)
{
    uint8_t sender_pk[32];
    if (!fromHex(sender_pk_hex, sender_pk, 32) || !m_store || raw.empty())
        return;
    ContentMessage msg;
    std::string error;
    if (!decodeContentMessage(raw, msg, error))
        return;

    if (msg.type == ContentMessageType::WantBlock) {
        CollectionManifest manifest;
        CollectionContent content;
        std::string load_error;
        ContentMessage unavailable;
        unavailable.type = ContentMessageType::BlockUnavailable;
        unavailable.collection = msg.collection;
        unavailable.block = msg.block;
        auto send_unavailable = [&]() {
            if (!m_cb.send_content)
                return;
            std::string wire;
            std::string enc_error;
            if (encodeContentMessage(unavailable, wire, enc_error))
                m_cb.send_content(sender_pk_hex, wire);
        };
        if (!loadCollectionContent(msg.collection, manifest, content,
                                   load_error)) {
            send_unavailable();
            return;
        }
        std::map<std::string, std::string> paths;
        bool local_sources = false;
        if (!collectionActualPaths(msg.collection, manifest, paths,
                                   local_sources, load_error)) {
            send_unavailable();
            return;
        }
        std::vector<uint8_t> block_data;
        if (!readCollectionBlock(manifest, paths, msg.block, block_data,
                                 load_error)) {
            send_unavailable();
            return;
        }
        if (!verifyCollectionBlock(content, msg.block, block_data.data(),
                                   block_data.size(), load_error)) {
            send_unavailable();
            return;
        }
        if (!m_cb.send_content)
            return;
        size_t offset = 0;
        while (offset < block_data.size()) {
            const size_t chunk_len =
                std::min(kContentChunkSize, block_data.size() - offset);
            ContentMessage chunk;
            chunk.type = ContentMessageType::BlockChunk;
            chunk.collection = msg.collection;
            chunk.block = msg.block;
            chunk.offset = offset;
            chunk.total_len = block_data.size();
            chunk.data.assign(
                reinterpret_cast<const char *>(block_data.data() + offset),
                chunk_len);
            std::string wire;
            if (!encodeContentMessage(chunk, wire, error))
                return;
            if (m_cb.send_content(sender_pk_hex, wire) != 0)
                return;
            offset += chunk_len;
        }
        ++m_blocks_served;
        return;
    }

    if (msg.type == ContentMessageType::BlockUnavailable) {
        retryContentBlock(blockKey(msg.collection, msg.block), sender_pk_hex,
                          now);
        return;
    }

    if (msg.type == ContentMessageType::HaveBlocks) {
        const std::string endpoint =
            m_cb.peer_endpoint ? m_cb.peer_endpoint(sender_pk_hex)
                               : std::string();
        {
            auto &providers = m_content_providers[msg.collection];
            if (!providers.count(sender_pk_hex) && providers.size() >= 64) {
                auto oldest = providers.begin();
                for (auto it = providers.begin(); it != providers.end(); ++it)
                    if (it->second.last_seen < oldest->second.last_seen)
                        oldest = it;
                providers.erase(oldest);
            }
            ContentProviderHint hint;
            hint.last_seen = now;
            hint.endpoint = endpoint;
            hint.ranges = msg.ranges;
            providers[sender_pk_hex] = std::move(hint);
        }
        /* Relay provider hints one hop to other contacts (PEX). */
        if (m_cb.send_content && m_cb.list_contacts) {
            ContentMessage fwd;
            fwd.type = ContentMessageType::Providers;
            fwd.collection = msg.collection;
            ContentProvider provider;
            provider.pk = sender_pk_hex;
            provider.endpoint = endpoint;
            provider.ranges = msg.ranges;
            fwd.providers.push_back(std::move(provider));
            std::string wire;
            if (encodeContentMessage(fwd, wire, error)) {
                for (const std::string &pk : m_cb.list_contacts()) {
                    if (pk == sender_pk_hex)
                        continue;
                    m_cb.send_content(pk, wire);
                }
            }
        }
        return;
    }

    if (msg.type == ContentMessageType::WantProviders) {
        std::map<std::string, ContentProviderHint> hints;
        auto hit = m_content_providers.find(msg.collection);
        if (hit != m_content_providers.end())
            hints = hit->second;
        std::vector<std::pair<uint64_t, std::string>> order;
        for (const auto &kv : hints) {
            if (kv.first == sender_pk_hex ||
                kv.first == m_identity.identity_pk ||
                kv.second.ranges.empty())
                continue;
            order.emplace_back(kv.second.last_seen, kv.first);
        }
        std::sort(order.begin(), order.end(),
                  [](const auto &a, const auto &b) {
                      if (a.first != b.first)
                          return a.first > b.first;
                      return a.second < b.second;
                  });
        ContentMessage out;
        out.type = ContentMessageType::Providers;
        out.collection = msg.collection;
        for (const auto &hp : order) {
            if (out.providers.size() >= 16)
                break;
            const ContentProviderHint &hint = hints[hp.second];
            ContentProvider provider;
            provider.pk = hp.second;
            provider.endpoint = hint.endpoint;
            provider.ranges = hint.ranges;
            out.providers.push_back(std::move(provider));
        }
        if (!out.providers.empty() && m_cb.send_content) {
            std::string wire;
            if (encodeContentMessage(out, wire, error))
                m_cb.send_content(sender_pk_hex, wire);
        }
        return;
    }

    if (msg.type == ContentMessageType::Providers) {
        auto &providers = m_content_providers[msg.collection];
        for (const ContentProvider &provider : msg.providers) {
            if (provider.pk == m_identity.identity_pk)
                continue;
            if (!providers.count(provider.pk) && providers.size() >= 64) {
                auto oldest = providers.begin();
                for (auto it = providers.begin(); it != providers.end(); ++it)
                    if (it->second.last_seen < oldest->second.last_seen)
                        oldest = it;
                providers.erase(oldest);
            }
            ContentProviderHint hint;
            hint.last_seen = now;
            auto existing = providers.find(provider.pk);
            if (!provider.endpoint.empty())
                hint.endpoint = provider.endpoint;
            else if (existing != providers.end())
                hint.endpoint = existing->second.endpoint;
            hint.ranges = provider.ranges;
            providers[provider.pk] = std::move(hint);
        }
        return;
    }

    if (msg.type == ContentMessageType::BlockChunk) {
        const std::string key = blockKey(msg.collection, msg.block);
        std::string collection;
        uint64_t block = 0;
        std::vector<uint8_t> completed;
        {
            auto it = m_pending_blocks.find(key);
            if (it == m_pending_blocks.end())
                return;
            if (!it->second.provider_pk.empty() &&
                it->second.provider_pk != sender_pk_hex)
                return;
            bool complete = false;
            std::string add_error;
            if (!it->second.assembly.addChunk(msg.offset, msg.total_len,
                                              msg.data, complete, add_error)) {
                m_pending_blocks.erase(it);
                return;
            }
            if (complete) {
                collection = it->second.collection;
                block = it->second.block;
                completed = std::move(it->second.assembly.data);
                m_pending_blocks.erase(it);
            }
        }
        if (completed.empty())
            return;
        CollectionManifest manifest;
        CollectionContent content;
        if (!loadCollectionContent(collection, manifest, content, error))
            return;
        if (!verifyCollectionBlock(content, block, completed.data(),
                                   completed.size(), error)) {
            return;
        }
        const std::string root =
            (std::filesystem::path(m_data_dir) / "collections" / collection)
                .string();
        if (!writeCollectionBlock(manifest, root, block, completed.data(),
                                  completed.size(), error)) {
            return;
        }
        if (!m_store->markBlockPresent(collection, block, error))
            return;
        ++m_blocks_received;
        std::vector<uint64_t> present;
        if (m_store->listPresentBlocks(collection, present, error) &&
            !present.empty()) {
            sendHaveBlocks(collection, compressBlockRanges(present));
        }
        if (m_cb.on_block)
            m_cb.on_block(collection, block);
        return;
    }
}

void CatalogClient::sendAvailability(const std::string &recipient_pk_hex)
{
    if (!m_store || !m_cb.send_content || !isHex(recipient_pk_hex, 64))
        return;
    std::vector<std::string> ids;
    std::string error;
    if (!m_store->listCollectionsWithPresentBlocks(32, ids, error))
        return;
    for (const std::string &id : ids) {
        std::vector<uint64_t> blocks;
        if (!m_store->listPresentBlocks(id, blocks, error) || blocks.empty())
            continue;
        ContentMessage msg;
        msg.type = ContentMessageType::HaveBlocks;
        msg.collection = id;
        msg.ranges = compressBlockRanges(blocks);
        std::string wire;
        if (!encodeContentMessage(msg, wire, error))
            continue;
        m_cb.send_content(recipient_pk_hex, wire);
    }
}

void CatalogClient::retryContentBlock(const std::string &key,
                                      const std::string &failed_provider,
                                      uint64_t now)
{
    if (!m_store)
        return;
    std::string collection;
    uint64_t block = 0;
    std::set<std::string> tried;
    bool was_queued = false;
    std::map<std::string, ContentProviderHint> hints;
    {
        auto it = m_pending_blocks.find(key);
        if (it == m_pending_blocks.end())
            return;
        if (!failed_provider.empty() && !it->second.provider_pk.empty() &&
            it->second.provider_pk != failed_provider)
            return;
        was_queued = it->second.provider_pk.empty();
        const std::string failed = failed_provider.empty()
            ? it->second.provider_pk : failed_provider;
        tried = it->second.tried_providers;
        if (!failed.empty())
            tried.insert(failed);
        collection = it->second.collection;
        block = it->second.block;
        it->second.tried_providers = tried;
        it->second.provider_pk.clear();
        it->second.requested_at = now;
        it->second.assembly = BlockAssembly();
        it->second.assembly.collection = collection;
        it->second.assembly.block = block;
        auto hit = m_content_providers.find(collection);
        if (hit != m_content_providers.end())
            hints = hit->second;
    }
    CollectionManifest manifest;
    std::string error;
    if (!m_store->getCollection(collection, manifest, error)) {
        m_pending_blocks.erase(key);
        return;
    }
    std::vector<std::pair<uint64_t, std::string>> hint_order;
    for (const auto &kv : hints)
        hint_order.emplace_back(kv.second.last_seen, kv.first);
    std::sort(hint_order.begin(), hint_order.end(),
              [](const auto &a, const auto &b) {
                  if (a.first != b.first)
                      return a.first > b.first;
                  return a.second < b.second;
              });
    std::vector<std::string> contacts;
    if (m_cb.list_contacts)
        contacts = m_cb.list_contacts();
    auto build_ordered = [&](bool ignore_tried) {
        std::vector<std::string> out;
        for (const auto &hp : hint_order) {
            auto hit = hints.find(hp.second);
            if (hit != hints.end() &&
                contentRangesContain(hit->second.ranges, block) &&
                (ignore_tried || !tried.count(hp.second)))
                out.push_back(hp.second);
        }
        if (isHex(manifest.author, 64) &&
            (ignore_tried || !tried.count(manifest.author)) &&
            std::find(out.begin(), out.end(), manifest.author) == out.end())
            out.push_back(manifest.author);
        for (const std::string &pk_hex : contacts) {
            if ((!ignore_tried && tried.count(pk_hex)) ||
                std::find(out.begin(), out.end(), pk_hex) != out.end())
                continue;
            out.push_back(pk_hex);
        }
        return out;
    };
    std::vector<std::string> ordered = build_ordered(false);
    if (ordered.empty() && !was_queued)
        ordered = build_ordered(true);
    ContentMessage want;
    want.type = ContentMessageType::WantBlock;
    want.collection = collection;
    want.block = block;
    std::string wire;
    if (!encodeContentMessage(want, wire, error) || !m_cb.send_content) {
        m_pending_blocks.erase(key);
        return;
    }
    for (const std::string &provider : ordered) {
        if (m_cb.send_content(provider, wire) != 0)
            continue;
        auto it = m_pending_blocks.find(key);
        if (it == m_pending_blocks.end())
            return;
        it->second.provider_pk = provider;
        it->second.tried_providers.insert(provider);
        it->second.requested_at = now;
        ++m_retries;
        return;
    }
    auto it = m_pending_blocks.find(key);
    if (it != m_pending_blocks.end() && was_queued &&
        it->second.connect_rounds < 5) {
        it->second.connect_rounds++;
        it->second.requested_at = now;
        return;
    }
    m_pending_blocks.erase(key);
}

void CatalogClient::runMaintenance(uint64_t now)
{
    if (!m_store)
        return;
    std::vector<std::string> stale;
    for (const auto &kv : m_pending_blocks) {
        const PendingContentBlock &p = kv.second;
        if (p.requested_at > 0 &&
            (p.provider_pk.empty() || now > p.requested_at + 5))
            stale.push_back(kv.first);
    }
    for (const std::string &key : stale)
        retryContentBlock(key, "", now);
}

bool CatalogClient::requestBlocks(const std::string &id,
                                  const std::vector<uint64_t> &wanted_in,
                                  uint64_t now, CatalogFetchResult &out,
                                  std::string &error)
{
    error.clear();
    out = CatalogFetchResult();
    if (!m_store) {
        error = "catalog store unavailable";
        return false;
    }
    CollectionManifest manifest;
    CollectionContent content;
    if (!loadCollectionContent(id, manifest, content, error))
        return false;
    if (wanted_in.empty()) {
        error = "collection has no blocks to fetch";
        return false;
    }
    if (wanted_in.size() > 2048) {
        error = "too many blocks requested in one fetch";
        return false;
    }
    std::vector<uint64_t> wanted = wanted_in;
    for (uint64_t block : wanted) {
        if (block >= content.block_hashes.size()) {
            error = "block index out of range";
            return false;
        }
    }
    std::vector<uint64_t> to_request;
    std::vector<std::string> keys;
    std::map<std::string, ContentProviderHint> hints;
    for (auto it = m_pending_blocks.begin(); it != m_pending_blocks.end();) {
        if (now > it->second.requested_at + 30)
            it = m_pending_blocks.erase(it);
        else
            ++it;
    }
    for (uint64_t block : wanted) {
        bool present = false;
        if (!m_store->blockPresent(id, block, present, error))
            return false;
        if (present)
            continue;
        const std::string key = blockKey(id, block);
        if (m_pending_blocks.count(key))
            continue;
        PendingContentBlock pending;
        pending.collection = id;
        pending.block = block;
        pending.requested_at = now;
        pending.assembly.collection = id;
        pending.assembly.block = block;
        m_pending_blocks[key] = std::move(pending);
        to_request.push_back(block);
        keys.push_back(key);
    }
    auto pit = m_content_providers.find(id);
    if (pit != m_content_providers.end())
        hints = pit->second;

    size_t sent_count = 0;
    std::vector<std::string> unsent_keys;
    std::set<std::string> used_providers;
    if (!to_request.empty()) {
        const bool author_ok = isHex(manifest.author, 64);
        std::vector<std::pair<uint64_t, std::string>> hint_order;
        for (const auto &kv : hints)
            hint_order.emplace_back(kv.second.last_seen, kv.first);
        std::sort(hint_order.begin(), hint_order.end(),
                  [](const auto &a, const auto &b) {
                      if (a.first != b.first)
                          return a.first > b.first;
                      return a.second < b.second;
                  });
        std::vector<std::string> contacts;
        if (m_cb.list_contacts)
            contacts = m_cb.list_contacts();
        for (size_t i = 0; i < to_request.size(); ++i) {
            const uint64_t block = to_request[i];
            std::vector<std::string> ordered;
            std::vector<std::string> with_block;
            for (const auto &hp : hint_order) {
                auto hit = hints.find(hp.second);
                if (hit != hints.end() &&
                    contentRangesContain(hit->second.ranges, block))
                    with_block.push_back(hp.second);
            }
            for (size_t j = 0; j < with_block.size(); ++j)
                ordered.push_back(with_block[(i + j) % with_block.size()]);
            if (author_ok &&
                std::find(ordered.begin(), ordered.end(), manifest.author) ==
                    ordered.end())
                ordered.push_back(manifest.author);
            for (const std::string &c : contacts) {
                if (std::find(ordered.begin(), ordered.end(), c) ==
                    ordered.end())
                    ordered.push_back(c);
            }
            ContentMessage want;
            want.type = ContentMessageType::WantBlock;
            want.collection = id;
            want.block = block;
            std::string wire;
            std::string enc_error;
            if (!encodeContentMessage(want, wire, enc_error)) {
                unsent_keys.push_back(keys[i]);
                continue;
            }
            bool sent = false;
            bool queued = false;
            for (const std::string &provider_hex : ordered) {
                if (!m_cb.send_content)
                    break;
                if (m_cb.send_content(provider_hex, wire) == 0) {
                    sent = true;
                    auto pending = m_pending_blocks.find(keys[i]);
                    if (pending != m_pending_blocks.end()) {
                        pending->second.provider_pk = provider_hex;
                        pending->second.tried_providers.insert(provider_hex);
                    }
                    used_providers.insert(provider_hex);
                    break;
                }
                auto hit = hints.find(provider_hex);
                if (hit == hints.end() || hit->second.endpoint.empty() ||
                    !m_cb.connect_contact)
                    continue;
                const std::string &ep = hit->second.endpoint;
                const size_t colon = ep.rfind(':');
                if (colon == std::string::npos || colon == 0 ||
                    colon + 1 >= ep.size())
                    continue;
                const std::string host = ep.substr(0, colon);
                const unsigned long port = std::strtoul(
                    ep.substr(colon + 1).c_str(), nullptr, 10);
                if (port == 0 || port > 65535)
                    continue;
                if (m_cb.connect_contact(provider_hex, host,
                                         static_cast<uint16_t>(port))) {
                    queued = true;
                    used_providers.insert(provider_hex);
                    break;
                }
            }
            if (sent || queued)
                ++sent_count;
            else
                unsent_keys.push_back(keys[i]);
        }
    }
    for (const std::string &key : unsent_keys)
        m_pending_blocks.erase(key);
    if (!to_request.empty() && sent_count == 0) {
        error = "no connected provider for collection";
        return false;
    }
    uint64_t present_total = 0;
    if (!m_store->countPresentBlocks(id, present_total, error))
        return false;
    out.requested_blocks = sent_count;
    out.wanted_blocks = wanted.size();
    out.blocks_present = present_total;
    out.block_count = content.block_hashes.size();
    out.providers_used.assign(used_providers.begin(), used_providers.end());
    return true;
}

bool CatalogClient::fetchCollection(const std::string &id,
                                    const std::vector<std::string> &files,
                                    uint64_t now, CatalogFetchResult &out,
                                    std::string &error)
{
    error.clear();
    out = CatalogFetchResult();
    if (!m_store) {
        error = "catalog store unavailable";
        return false;
    }
    CollectionManifest manifest;
    if (!m_store->getCollection(id, manifest, error))
        return false;
    std::vector<uint64_t> wanted;
    if (!collectionBlocksForFiles(manifest, files, wanted, error))
        return false;
    if (wanted.empty()) {
        error = "collection has no blocks to fetch";
        return false;
    }
    return requestBlocks(id, wanted, now, out, error);
}

bool CatalogClient::collectionFileInfo(const std::string &id,
                                       const std::string &path,
                                       std::string &local_path,
                                       std::string &mime, uint64_t &size,
                                       std::string &error) const
{
    if (!m_store) {
        error = "catalog store unavailable";
        return false;
    }
    CollectionManifest manifest;
    if (!m_store->getCollection(id, manifest, error))
        return false;
    const CollectionFile *target = nullptr;
    for (const CollectionFile &f : manifest.files) {
        if (f.path == path) {
            target = &f;
            break;
        }
    }
    if (!target) {
        error = "collection file not found";
        return false;
    }
    std::map<std::string, std::string> paths;
    bool local_sources = false;
    if (!collectionActualPaths(id, manifest, paths, local_sources, error))
        return false;
    if (!local_sources) {
        for (uint64_t block = target->block_start;
             block <= target->block_end; ++block) {
            bool present = false;
            if (!m_store->blockPresent(id, block, present, error))
                return false;
            if (!present) {
                error = "collection file is not downloaded yet";
                return false;
            }
        }
    }
    auto it = paths.find(path);
    if (it == paths.end()) {
        error = "collection file path missing";
        return false;
    }
    std::error_code ec;
    if (!std::filesystem::is_regular_file(it->second, ec) || ec) {
        error = "collection file is missing on disk";
        return false;
    }
    local_path = it->second;
    mime = target->mime.empty() ? "application/octet-stream" : target->mime;
    size = target->size;
    return true;
}

bool CatalogClient::collectionStreamInfo(const std::string &id,
                                          const std::string &path,
                                          CollectionFile &out_file,
                                          std::string &local_path,
                                          std::string &mime, uint64_t &size,
                                          bool &complete,
                                          std::string &error) const
{
    error.clear();
    complete = false;
    if (!m_store) {
        error = "catalog store unavailable";
        return false;
    }
    CollectionManifest manifest;
    if (!m_store->getCollection(id, manifest, error))
        return false;
    const CollectionFile *target = nullptr;
    for (const CollectionFile &f : manifest.files) {
        if (f.path == path) {
            target = &f;
            break;
        }
    }
    if (!target) {
        error = "collection file not found";
        return false;
    }
    out_file = *target;
    mime = target->mime.empty() ? "application/octet-stream" : target->mime;
    size = target->size;
    std::map<std::string, std::string> paths;
    bool local_sources = false;
    if (!collectionActualPaths(id, manifest, paths, local_sources, error))
        return false;
    auto it = paths.find(path);
    if (it == paths.end() || it->second.empty()) {
        error = "collection file path missing";
        return false;
    }
    local_path = it->second;
    if (local_sources) {
        complete = true;
        return true;
    }
    complete = true;
    for (uint64_t block = target->block_start; block <= target->block_end; ++block) {
        bool present = false;
        if (!m_store->blockPresent(id, block, present, error))
            return false;
        if (!present) {
            complete = false;
            break;
        }
    }
    if (!complete) {
        /* writeCollectionBlock creates the target path; make sure the parent
           exists so readers can open it as soon as the first block lands. */
        const size_t slash = local_path.find_last_of('/');
        if (slash != std::string::npos)
            std::filesystem::create_directories(local_path.substr(0, slash));
    }
    return true;
}

bool CatalogClient::feedPage(size_t limit, const FeedCursor &before,
                             const std::vector<std::string> &authors,
                             std::vector<FeedEntry> &out, FeedCursor &next,
                             std::vector<FeedHead> &heads,
                             std::string &error) const
{
    error.clear();
    if (!m_store) {
        error = "catalog store unavailable";
        return false;
    }
    if (limit == 0)
        limit = 50;
    if (limit > 200)
        limit = 200;
    if (!m_store->listFeeds(1024, heads, error))
        return false;
    std::vector<std::string> query_authors;
    if (authors.empty()) {
        for (const FeedHead &h : heads)
            query_authors.push_back(h.author);
    } else {
        for (const std::string &a : authors) {
            const std::string low = lower(a);
            if (isHex(low, 64))
                query_authors.push_back(low);
        }
    }
    return m_store->pageFeed(query_authors, limit, before, out, next, error);
}

bool CatalogClient::collectionStatus(const std::string &id,
                                     CatalogCollectionStatus &out,
                                     std::string &error) const
{
    error.clear();
    if (!m_store) {
        error = "catalog store unavailable";
        return false;
    }
    if (!m_store->getCollection(id, out.manifest, error))
        return false;
    if (!m_store->hasCollectionBlockHashes(id, out.blocks_known, error))
        return false;
    if (!m_store->countPresentBlocks(id, out.blocks_present, error))
        return false;
    out.block_count = out.manifest.block_size > 0
        ? (out.manifest.total_size + out.manifest.block_size - 1) /
              out.manifest.block_size
        : 0;
    return true;
}

CatalogContentStatus CatalogClient::contentStatus() const
{
    CatalogContentStatus status;
    status.pending_blocks = m_pending_blocks.size();
    status.provider_hint_collections = m_content_providers.size();
    for (const auto &kv : m_content_providers)
        status.provider_hints += kv.second.size();
    status.blocks_received = m_blocks_received;
    status.blocks_served = m_blocks_served;
    status.retries = m_retries;
    return status;
}

} // namespace catalog
} // namespace peeria
