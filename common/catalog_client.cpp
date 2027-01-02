#include "catalog_client.h"
#include "collection_cleanup.h"
#include "hashtags.h"
#include "post_activity.h"
#include "peer_policy.h"
#include "moderation.h"
#include "channel_manifest.h"
#include "json.h"
#include "p2pp/net_addr.h"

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

std::string retentionInventoryToJson(const RetentionInventory &x)
{
    std::ostringstream out;
    out << "{\"device_pk\":" << json::quote(x.device_pk)
        << ",\"role\":" << json::quote(x.role)
        << ",\"used_bytes\":" << x.used_bytes
        << ",\"quota_bytes\":" << x.quota_bytes
        << ",\"complete_collections\":" << x.complete_collections
        << ",\"partial_collections\":" << x.partial_collections
        << ",\"protected_collections\":" << x.protected_collections
        << ",\"comment_only_collections\":" << x.comment_only_collections
        << ",\"updated_at\":" << x.updated_at
        << ",\"retained_collections\":[";
    bool first = true;
    for (const std::string &cid : x.retained_collections) {
        if (!first) out << ",";
        first = false;
        out << json::quote(cid);
    }
    out << "],\"complete_collection_ids\":[";
    first = true;
    for (const std::string &cid : x.complete_collection_ids) {
        if (!first) out << ",";
        first = false;
        out << json::quote(cid);
    }
    out << "],\"comment_only_collection_ids\":[";
    first = true;
    for (const std::string &cid : x.comment_only_collection_ids) {
        if (!first) out << ",";
        first = false;
        out << json::quote(cid);
    }
    out << "]}";
    return out.str();
}

bool parseRetentionInventory(const json::Value &o, RetentionInventory &item)
{
    if (!o.isObject())
        return false;
    item.device_pk = o.getString("device_pk", "");
    item.role = lower(o.getString("role", "opportunistic"));
    if (item.role != "archive" && item.role != "opportunistic" &&
        item.role != "limited")
        item.role = "opportunistic";
    item.used_bytes = static_cast<uint64_t>(
        std::max<long long>(0, o.getInt("used_bytes", 0)));
    item.quota_bytes = static_cast<uint64_t>(
        std::max<long long>(0, o.getInt("quota_bytes", 0)));
    item.complete_collections = static_cast<uint64_t>(
        std::max<long long>(0, o.getInt("complete_collections", 0)));
    item.partial_collections = static_cast<uint64_t>(
        std::max<long long>(0, o.getInt("partial_collections", 0)));
    item.protected_collections = static_cast<uint64_t>(
        std::max<long long>(0, o.getInt("protected_collections", 0)));
    item.comment_only_collections = static_cast<uint64_t>(
        std::max<long long>(0, o.getInt("comment_only_collections", 0)));
    item.updated_at = static_cast<uint64_t>(
        std::max<long long>(0, o.getInt("updated_at", 0)));
    item.retained_collections.clear();
    item.complete_collection_ids.clear();
    item.comment_only_collection_ids.clear();
    if (const json::Value *arr = o.get("retained_collections")) {
        if (arr->isArray()) {
            for (const json::Value &cv : arr->array) {
                if (cv.isString() && isHex(cv.string, 64) &&
                    item.retained_collections.size() < 512)
                    item.retained_collections.push_back(cv.string);
            }
        }
    }
    if (const json::Value *arr = o.get("complete_collection_ids")) {
        if (arr->isArray()) {
            for (const json::Value &cv : arr->array) {
                if (cv.isString() && isHex(cv.string, 64) &&
                    item.complete_collection_ids.size() < 512)
                    item.complete_collection_ids.push_back(cv.string);
            }
        }
    }
    if (const json::Value *arr = o.get("comment_only_collection_ids")) {
        if (arr->isArray()) {
            for (const json::Value &cv : arr->array) {
                if (cv.isString() && isHex(cv.string, 64) &&
                    item.comment_only_collection_ids.size() < 512)
                    item.comment_only_collection_ids.push_back(cv.string);
            }
        }
    }
    return true;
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
    m_live_chunks = live::LiveChunkStore(m_data_dir);
    loadRetentionSettings();
    {
        std::ifstream f(m_data_dir + "/live_seed.json");
        if (f) {
            std::ostringstream buf;
            buf << f.rdbuf();
            json::Value root;
            if (json::parse(buf.str(), root) && root.isObject()) {
                if (root.has("enabled"))
                    m_live_seed_settings.enabled = root.getBool("enabled", true);
                if (root.has("background_seeding"))
                    m_live_seed_settings.background_seeding =
                        root.getBool("background_seeding", true);
                if (root.has("max_storage_mb")) {
                    const long long mb = root.getInt("max_storage_mb", 512);
                    m_live_seed_settings.max_storage_bytes =
                        mb <= 0 ? 0
                                : static_cast<uint64_t>(mb) * 1024ULL * 1024ULL;
                }
                if (root.has("max_events")) {
                    const long long ev = root.getInt("max_events", 16);
                    m_live_seed_settings.max_events =
                        ev <= 0 ? 0 : static_cast<uint64_t>(ev);
                }
                if (root.has("max_chunks_per_relay")) {
                    const long long m = root.getInt("max_chunks_per_relay", 4);
                    m_live_seed_settings.max_chunks_per_relay =
                        static_cast<uint32_t>(
                            std::max<long long>(1, std::min<long long>(32, m)));
                }
            }
        }
    }
    return true;
}

void CatalogClient::setLiveSeedSettings(const LiveSeedSettings &settings)
{
    m_live_seed_settings = settings;
    if (m_live_seed_settings.max_chunks_per_relay == 0)
        m_live_seed_settings.max_chunks_per_relay = 1;
    if (m_live_seed_settings.max_chunks_per_relay > 32)
        m_live_seed_settings.max_chunks_per_relay = 32;
    if (m_data_dir.empty())
        return;
    const uint64_t max_mb =
        m_live_seed_settings.max_storage_bytes == 0
            ? 0
            : (m_live_seed_settings.max_storage_bytes + 1024ULL * 1024ULL - 1) /
                  (1024ULL * 1024ULL);
    std::ostringstream out;
    out << "{\"enabled\":" << (m_live_seed_settings.enabled ? "true" : "false")
        << ",\"background_seeding\":"
        << (m_live_seed_settings.background_seeding ? "true" : "false")
        << ",\"max_storage_mb\":" << max_mb
        << ",\"max_events\":" << m_live_seed_settings.max_events
        << ",\"max_chunks_per_relay\":"
        << m_live_seed_settings.max_chunks_per_relay << "}\n";
    std::ofstream f(m_data_dir + "/live_seed.json",
                    std::ios::binary | std::ios::trunc);
    if (f)
        f << out.str();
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
    std::string role = "opportunistic";
    {
        std::ifstream rf(m_data_dir + "/retention_node.json");
        if (rf) {
            std::ostringstream rb;
            rb << rf.rdbuf();
            peeria::json::Value rv;
            if (peeria::json::parse(rb.str(), rv) && rv.isObject()) {
                const std::string r = lower(rv.getString("role", "opportunistic"));
                if (r == "archive" || r == "opportunistic" || r == "limited")
                    role = r;
            }
        }
    }
    std::map<std::string, RetentionInventory> remote;
    {
        std::ifstream inf(m_data_dir + "/retention_inventories.json");
        if (inf) {
            std::ostringstream ib;
            ib << inf.rdbuf();
            peeria::json::Value iv;
            if (peeria::json::parse(ib.str(), iv) && iv.isObject()) {
                for (const auto &kv : iv.object) {
                    if (!kv.second.isObject())
                        continue;
                    if (!isHex(kv.first, 64))
                        continue;
                    const auto &o = kv.second;
                    RetentionInventory item;
                    item.device_pk = kv.first;
                    item.role = lower(o.getString("role", "opportunistic"));
                    if (item.role != "archive" && item.role != "opportunistic" &&
                        item.role != "limited")
                        item.role = "opportunistic";
                    item.used_bytes = static_cast<uint64_t>(
                        std::max<long long>(0, o.getInt("used_bytes", 0)));
                    item.quota_bytes = static_cast<uint64_t>(
                        std::max<long long>(0, o.getInt("quota_bytes", 0)));
                    item.complete_collections = static_cast<uint64_t>(
                        std::max<long long>(0, o.getInt("complete_collections", 0)));
                    item.partial_collections = static_cast<uint64_t>(
                        std::max<long long>(0, o.getInt("partial_collections", 0)));
                    item.protected_collections = static_cast<uint64_t>(
                        std::max<long long>(0, o.getInt("protected_collections", 0)));
                    item.comment_only_collections = static_cast<uint64_t>(
                        std::max<long long>(0, o.getInt("comment_only_collections", 0)));
                    item.updated_at = static_cast<uint64_t>(
                        std::max<long long>(0, o.getInt("updated_at", 0)));
                    if (const peeria::json::Value *arr =
                            o.get("retained_collections")) {
                        if (arr->isArray()) {
                            for (const peeria::json::Value &cv : arr->array) {
                                if (cv.isString() && isHex(cv.string, 64) &&
                                    item.retained_collections.size() < 512)
                                    item.retained_collections.push_back(cv.string);
                            }
                        }
                    }
                    if (const peeria::json::Value *arr =
                            o.get("complete_collection_ids")) {
                        if (arr->isArray()) {
                            for (const peeria::json::Value &cv : arr->array) {
                                if (cv.isString() && isHex(cv.string, 64) &&
                                    item.complete_collection_ids.size() < 512)
                                    item.complete_collection_ids.push_back(cv.string);
                            }
                        }
                    }
                    if (const peeria::json::Value *arr =
                            o.get("comment_only_collection_ids")) {
                        if (arr->isArray()) {
                            for (const peeria::json::Value &cv : arr->array) {
                                if (cv.isString() && isHex(cv.string, 64) &&
                                    item.comment_only_collection_ids.size() < 512)
                                    item.comment_only_collection_ids.push_back(cv.string);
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

void CatalogClient::saveRetentionNodeSettingsLocked() const
{
    if (m_data_dir.empty())
        return;
    const std::string path = m_data_dir + "/retention_node.json";
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f)
        return;
    f << "{\"role\":" << peeria::json::quote(m_retention_role) << "}\n";
    f.close();
    ::chmod(path.c_str(), 0600);
}

void CatalogClient::saveRemoteRetentionInventoriesLocked() const
{
    if (m_data_dir.empty())
        return;
    const std::string path = m_data_dir + "/retention_inventories.json";
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f)
        return;
    f << "{";
    bool first = true;
    for (const auto &kv : m_remote_retention_inventories) {
        if (!first) f << ",";
        first = false;
        const RetentionInventory &r = kv.second;
        f << peeria::json::quote(kv.first) << ":{\"device_pk\":"
          << peeria::json::quote(r.device_pk) << ",\"role\":"
          << peeria::json::quote(r.role) << ",\"used_bytes\":" << r.used_bytes
          << ",\"quota_bytes\":" << r.quota_bytes
          << ",\"complete_collections\":" << r.complete_collections
          << ",\"partial_collections\":" << r.partial_collections
          << ",\"protected_collections\":" << r.protected_collections
          << ",\"comment_only_collections\":" << r.comment_only_collections
          << ",\"updated_at\":" << r.updated_at
          << ",\"retained_collections\":[";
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
    updated.conflicts.clear();
    updated.updated_at = std::max<uint64_t>(static_cast<uint64_t>(std::time(nullptr)), updated.updated_at + 1);
    {
        std::lock_guard<std::mutex> lock(m_retention_mutex);
        m_retention_settings = std::move(updated);
        m_retention_dirty = true;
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
    const bool replace = body.getBool("replace", false);
    RetentionOverride ov;
    auto existing = overrides.find(id);
    if (!replace && existing != overrides.end())
        ov = existing->second;
    bool cleared = false;
    if (!applyRetentionOverrideJson(body, ov, cleared, error))
        return false;
    if (!cleared && replace && retentionOverrideIsEmpty(ov))
        cleared = true;
    if (cleared)
        overrides.erase(id);
    else
        overrides[id] = ov;
    updated.conflicts.clear();
    updated.updated_at = std::max<uint64_t>(static_cast<uint64_t>(std::time(nullptr)), updated.updated_at + 1);
    {
        std::lock_guard<std::mutex> lock(m_retention_mutex);
        m_retention_settings = std::move(updated);
        m_retention_dirty = true;
        saveRetentionSettingsLocked();
    }
    response_json = retentionSettingsJson();
    return true;
}

bool CatalogClient::clearRetentionConflictsRequest(std::string &response_json,
                                                   std::string &error)
{
    error.clear();
    RetentionSettings updated;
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
    bool conflicts_added = false;
    const uint64_t before = m_retention_settings.updated_at;
    mergeRetentionSettingsSync(
        m_retention_settings, remote, m_retention_dirty,
        static_cast<uint64_t>(std::time(nullptr)), changed, conflicts_added);
    if (remote.updated_at >= before)
        m_retention_dirty = false;
    if (changed)
        saveRetentionSettingsLocked();
    return true;
}

std::string CatalogClient::retentionNodeSettingsJson() const
{
    std::lock_guard<std::mutex> lock(m_retention_mutex);
    return "{\"role\":" + json::quote(m_retention_role) + "}\n";
}

bool CatalogClient::applyRetentionNodeRequest(const std::string &raw,
                                              std::string &response_json,
                                              std::string &error)
{
    error.clear();
    json::Value body;
    if (!json::parse(raw, body, &error) || !body.isObject()) {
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
    response_json = retentionInventoryJson();
    return true;
}

RetentionInventory CatalogClient::localRetentionInventory() const
{
    RetentionInventory item;
    std::string role;
    {
        std::lock_guard<std::mutex> lock(m_retention_mutex);
        role = m_retention_role;
    }
    item.role = role;
    item.device_pk = !m_identity.device_pk.empty() ? lower(m_identity.device_pk)
                                                   : lower(m_identity.identity_pk);
    item.updated_at = static_cast<uint64_t>(std::time(nullptr));
    if (!m_store)
        return item;
    std::vector<std::string> ids;
    std::string err;
    if (!m_store->listCollectionsWithPresentBlocks(512, ids, err))
        return item;
    for (const std::string &id : ids) {
        CollectionManifest manifest;
        if (!m_store->getCollection(id, manifest, err))
            continue;
        const uint64_t block_count =
            manifest.block_size > 0
                ? (manifest.total_size + manifest.block_size - 1) /
                      manifest.block_size
                : 0;
        bool blocks_known = false;
        m_store->hasCollectionBlockHashes(id, blocks_known, err);
        uint64_t present = 0;
        m_store->countPresentBlocks(id, present, err);
        const bool is_complete =
            blocks_known && block_count > 0 && present >= block_count;
        if (is_complete) {
            ++item.complete_collections;
            if (item.complete_collection_ids.size() < 512)
                item.complete_collection_ids.push_back(id);
            item.used_bytes += manifest.total_size;
        } else {
            ++item.partial_collections;
            if (manifest.block_size > 0)
                item.used_bytes += std::min<uint64_t>(
                    manifest.total_size, present * manifest.block_size);
        }
        bool pinned = false;
        if (m_store->isCollectionPinned(id, pinned, err) && pinned)
            ++item.protected_collections;
        CollectionReferences refs;
        if (m_store->getCollectionReferences(id, refs, err) &&
            refs.comment_only()) {
            ++item.comment_only_collections;
            if (item.comment_only_collection_ids.size() < 512)
                item.comment_only_collection_ids.push_back(id);
        }
        if (item.retained_collections.size() < 512)
            item.retained_collections.push_back(id);
    }
    return item;
}

std::map<std::string, RetentionInventory>
CatalogClient::remoteRetentionInventories() const
{
    std::lock_guard<std::mutex> lock(m_retention_mutex);
    return m_remote_retention_inventories;
}

std::string CatalogClient::retentionInventorySyncJson() const
{
    if (!m_store)
        return "{}";
    return retentionInventoryToJson(localRetentionInventory());
}

std::string CatalogClient::retentionInventoryJson() const
{
    const RetentionInventory local = localRetentionInventory();
    const auto remotes = remoteRetentionInventories();
    uint64_t total_used = local.used_bytes;
    uint64_t total_quota = local.quota_bytes;
    uint64_t total_complete = local.complete_collections;
    uint64_t total_partial = local.partial_collections;
    uint64_t total_protected = local.protected_collections;
    uint64_t total_comment_only = local.comment_only_collections;
    std::set<std::string> unique_retained(local.retained_collections.begin(),
                                          local.retained_collections.end());
    std::set<std::string> unique_complete(
        local.complete_collection_ids.begin(),
        local.complete_collection_ids.end());
    std::set<std::string> unique_comment_only(
        local.comment_only_collection_ids.begin(),
        local.comment_only_collection_ids.end());
    for (const auto &kv : remotes) {
        const RetentionInventory &r = kv.second;
        total_used += r.used_bytes;
        total_quota += r.quota_bytes;
        total_complete += r.complete_collections;
        total_partial += r.partial_collections;
        total_protected += r.protected_collections;
        total_comment_only += r.comment_only_collections;
        unique_retained.insert(r.retained_collections.begin(),
                               r.retained_collections.end());
        unique_complete.insert(r.complete_collection_ids.begin(),
                               r.complete_collection_ids.end());
        unique_comment_only.insert(r.comment_only_collection_ids.begin(),
                                   r.comment_only_collection_ids.end());
    }
    std::ostringstream out;
    out << "{\"ok\":true,\"local\":" << retentionInventoryToJson(local)
        << ",\"devices\":[" << retentionInventoryToJson(local);
    for (const auto &kv : remotes)
        out << "," << retentionInventoryToJson(kv.second);
    out << "],\"aggregate\":{\"device_count\":"
        << (1 + remotes.size()) << ",\"used_bytes\":" << total_used
        << ",\"quota_bytes\":" << total_quota
        << ",\"complete_collections\":" << total_complete
        << ",\"partial_collections\":" << total_partial
        << ",\"protected_collections\":" << total_protected
        << ",\"comment_only_collections\":" << total_comment_only
        << ",\"unique_retained_collections\":" << unique_retained.size()
        << ",\"unique_complete_collections\":" << unique_complete.size()
        << ",\"unique_comment_only_collections\":"
        << unique_comment_only.size() << "}}\n";
    return out.str();
}

bool CatalogClient::applyRetentionInventorySyncJson(
    const std::string &from_device, const std::string &raw, bool &changed,
    std::string &error)
{
    changed = false;
    error.clear();
    json::Value root;
    if (!json::parse(raw, root, &error) || !root.isObject()) {
        if (error.empty())
            error = "retention inventory must be a JSON object";
        return false;
    }
    RetentionInventory item;
    if (!parseRetentionInventory(root, item)) {
        error = "invalid retention inventory";
        return false;
    }
    std::string device = lower(from_device);
    if (!isHex(device, 64)) {
        device = lower(root.getString("device_pk", ""));
        item.device_pk = device;
    }
    if (!isHex(device, 64)) {
        error = "retention inventory device must be 64 hexadecimal characters";
        return false;
    }
    item.device_pk = device;
    std::lock_guard<std::mutex> lock(m_retention_mutex);
    auto existing = m_remote_retention_inventories.find(device);
    if (existing != m_remote_retention_inventories.end()) {
        if (item.updated_at < existing->second.updated_at)
            return true;
        if (item.updated_at == existing->second.updated_at &&
            retentionInventoryToJson(item) ==
                retentionInventoryToJson(existing->second))
            return true;
    }
    m_remote_retention_inventories[device] = std::move(item);
    saveRemoteRetentionInventoriesLocked();
    changed = true;
    return true;
}

bool CatalogClient::retentionPlacementAllowsFetch(
    const std::string &collection) const
{
    std::string role;
    std::map<std::string, RetentionInventory> remotes;
    {
        std::lock_guard<std::mutex> lock(m_retention_mutex);
        role = m_retention_role;
        remotes = m_remote_retention_inventories;
    }
    if (role == "limited")
        return false;
    if (role == "opportunistic") {
        for (const auto &kv : remotes) {
            const RetentionInventory &r = kv.second;
            if (r.role != "archive")
                continue;
            if (std::find(r.complete_collection_ids.begin(),
                          r.complete_collection_ids.end(),
                          collection) != r.complete_collection_ids.end())
                return false;
        }
    }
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
    if (live::isLiveWireFrame(raw)) {
        handleLiveMessage(sender, raw, now);
        return;
    }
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
        if (entry.kind == "live_state") {
            live::LiveStateRecord record;
            bool present = false;
            std::string perr;
            if (live::parseLiveStateExtra(entry.extra, record, present, perr) &&
                present) {
                if (record.replay_removed) {
                    if (record.replay.present) {
                        std::string purge_err;
                        (void)purgeLocalCollection(record.replay.collection,
                                                   purge_err);
                    }
                    std::string purge_err;
                    (void)m_live_chunks.purgeEvent(record.event_id, purge_err);
                    m_live_interested.erase(record.event_id);
                    m_live_watching.erase(record.event_id);
                }
                if (m_cb.on_live_state)
                    m_cb.on_live_state(record.event_id, record.state);
            }
            continue;
        }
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
        live::LiveConfig live_cfg;
        bool live_present = false;
        std::string lerr;
        if (live::parseLiveConfigExtra(entry.extra, live_cfg, live_present,
                                       lerr) &&
            live_present) {
            std::string self = identityReady() ? lower(m_identity.identity_pk)
                                               : std::string();
            if (self != lower(entry.author) &&
                liveSeedingAllowed(entry.id, entry.author) &&
                m_live_seed_settings.background_seeding &&
                !m_live_denied.count(entry.id)) {
                requestLiveJoin(entry.id, entry.author);
            }
        }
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
                                   const std::vector<std::string> &relation_proofs,
                                   const std::vector<std::string> &media_alt)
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
    if (media.size() > kMaxCommentMediaRefs) {
        error = "comment has too many media attachments";
        return false;
    }
    if (media_alt.size() > media.size()) {
        error = "comment media_alt has more entries than attachments";
        return false;
    }
    for (const std::string &alt : media_alt) {
        if (alt.size() > kMaxCommentMediaAltBytes) {
            error = "comment attachment alt text is too large";
            return false;
        }
    }
    if (!m_store->validateCommentMediaReferences(media, true, error))
        return false;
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
    activity.extra = buildCommentExtra(pid, parent, media_alt);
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

bool CatalogClient::publishCommentRetract(const std::string &post_id,
                                          const std::string &comment_id,
                                          const std::string &reason,
                                          PostActivity &out_activity,
                                          std::string &error, uint64_t now,
                                          bool delete_attachments)
{
    error.clear();
    if (!m_store || !m_sync) {
        error = "catalog store unavailable";
        return false;
    }
    const std::string pid = lower(post_id);
    const std::string cid = lower(comment_id);
    if (!isHex(pid, 64) || !isHex(cid, 64)) {
        error = "post_id and comment_id must be 64 hexadecimal characters";
        return false;
    }
    if (reason.size() > kMaxCommentRetractReasonBytes) {
        error = "comment retraction reason is too large";
        return false;
    }
    if (!identityReady()) {
        error = "identity/device certificate is not ready";
        return false;
    }
    std::string raw;
    PostActivity target;
    if (!m_store->getPostActivityRaw(cid, raw, error) ||
        !parsePostActivityJson(raw, target, error)) {
        error = "comment not found locally";
        return false;
    }
    if (target.kind != "comment" || target.post_id != pid) {
        error = "comment retraction target does not match post";
        return false;
    }
    if (lower(target.author) != lower(m_identity.identity_pk)) {
        error = "only the comment author can retract a comment";
        return false;
    }
    std::set<std::string> attachment_collections;
    for (const FeedMediaRef &m : target.media)
        attachment_collections.insert(m.collection);
    if (now == 0)
        now = static_cast<uint64_t>(std::time(nullptr));
    json::Value extra;
    extra.type = json::Type::Object;
    json::Value targetv;
    targetv.type = json::Type::String;
    targetv.string = cid;
    extra.object["target_id"] = std::move(targetv);
    json::Value reasonv;
    reasonv.type = json::Type::String;
    reasonv.string = reason;
    extra.object["reason"] = std::move(reasonv);
    PostActivity activity;
    activity.kind = "comment_retract";
    activity.post_id = pid;
    activity.ts = now;
    activity.extra = json::serialize(extra);
    if (!signAndStorePostActivity(activity, now, error))
        return false;
    out_activity = activity;
    broadcastPostActivity(activity);
    if (delete_attachments) {
        for (const std::string &cid : attachment_collections) {
            CollectionManifest manifest;
            std::string rerr;
            if (!m_store->getCollection(cid, manifest, rerr) ||
                lower(manifest.author) != lower(m_identity.identity_pk))
                continue;
            bool referenced = false;
            if (!m_store->isCollectionReferenced(cid, referenced, rerr) ||
                referenced)
                continue;
            std::string purge_error;
            (void)purgeLocalCollection(cid, purge_error);
        }
    }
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
        if (!retentionPlacementAllowsFetch(ref.collection))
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

void CatalogClient::sendDropBlocks(
    const std::string &collection,
    const std::vector<std::pair<uint64_t, uint64_t>> &ranges,
    const std::string &exclude_pk_hex)
{
    if (ranges.empty() || !m_cb.send_content || !m_cb.list_contacts)
        return;
    ContentMessage msg;
    msg.type = ContentMessageType::DropBlocks;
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

    if (msg.type == ContentMessageType::DropBlocks) {
        auto cit = m_content_providers.find(msg.collection);
        if (cit != m_content_providers.end()) {
            auto hit = cit->second.find(sender_pk_hex);
            if (hit != cit->second.end()) {
                hit->second.ranges = subtractBlockRanges(hit->second.ranges,
                                                         msg.ranges);
                if (hit->second.ranges.empty())
                    cit->second.erase(hit);
            }
            if (cit->second.empty())
                m_content_providers.erase(cit);
        }
        std::vector<std::string> retry_keys;
        for (const auto &kv : m_pending_blocks) {
            if (kv.second.collection != msg.collection)
                continue;
            if (!contentRangesContain(msg.ranges, kv.second.block))
                continue;
            if (!kv.second.provider_pk.empty() &&
                kv.second.provider_pk == sender_pk_hex)
                retry_keys.push_back(kv.first);
        }
        for (const std::string &key : retry_keys)
            retryContentBlock(key, sender_pk_hex, now);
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
    constexpr size_t kMaxPendingBlocksTotal = 4096;
    bool pending_limit_hit = false;
    for (uint64_t block : wanted) {
        bool present = false;
        if (!m_store->blockPresent(id, block, present, error))
            return false;
        if (present)
            continue;
        const std::string key = blockKey(id, block);
        if (m_pending_blocks.count(key))
            continue;
        if (m_pending_blocks.size() >= kMaxPendingBlocksTotal) {
            pending_limit_hit = true;
            break;
        }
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
    if (pending_limit_hit) {
        for (const std::string &key : keys)
            m_pending_blocks.erase(key);
        error = "pending content block limit reached (try again later)";
        return false;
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
                char host[128];
                uint16_t port = 0;
                if (p2pp_parse_host_port(hit->second.endpoint.c_str(),
                                         host, sizeof(host), &port) != 0)
                    continue;
                if (m_cb.connect_contact(provider_hex, host, port)) {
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

bool CatalogClient::liveContactKnown(const std::string &pk_hex) const
{
    const std::string pk = lower(pk_hex);
    if (!isHex(pk, 64))
        return false;
    if (m_cb.is_contact)
        return m_cb.is_contact(pk);
    if (m_cb.list_contacts) {
        for (const std::string &item : m_cb.list_contacts()) {
            if (lower(item) == pk)
                return true;
        }
    }
    return false;
}

std::vector<std::string> CatalogClient::liveProofsFor(
    const std::string &viewer, const std::string &author) const
{
    std::vector<std::string> proofs;
    if (!m_store)
        return proofs;
    const std::string v = lower(viewer);
    const std::string a = lower(author);
    auto add = [&](const std::string &follower, const std::string &followee) {
        peer::FollowRecord rec;
        bool found = false;
        std::string err;
        if (!m_store->getFollowRecord(follower, followee, rec, found, err) ||
            !found || rec.action != "follow")
            return;
        std::string raw;
        bool raw_found = false;
        if (m_store->getFollowRecordRaw(follower, followee, raw, raw_found,
                                        err) &&
            raw_found && !raw.empty() && proofs.size() < live::kMaxReplayProofs)
            proofs.push_back(raw);
    };
    if (isHex(v, 64) && isHex(a, 64) && v != a) {
        add(v, a);
        add(a, v);
    }
    return proofs;
}

bool CatalogClient::liveViewerAllowed(
    const std::string &event_id, const live::LiveEffectiveState &state,
    const std::string &viewer, const std::vector<std::string> &provided_proofs,
    uint64_t now, std::string &error) const
{
    error.clear();
    if (!m_store) {
        error = "catalog store unavailable";
        return false;
    }
    FeedEntry entry;
    if (!m_store->getEntryById(event_id, entry, error))
        return false;
    const std::string author = lower(entry.author);
    const std::string v = lower(viewer);
    if (v == author)
        return true;
    std::vector<std::string> proofs = provided_proofs;
    if (proofs.empty())
        proofs = liveProofsFor(v, author);
    return m_store->liveAudienceAllows(author, state.config.audience, v,
                                       liveContactKnown(v), proofs, now, error);
}

bool CatalogClient::liveSeedingAllowed(const std::string &event_id,
                                       const std::string &author) const
{
    if (!m_live_seed_settings.enabled)
        return false;
    const std::string self =
        identityReady() ? lower(m_identity.identity_pk) : std::string();
    if (lower(author) == self)
        return true;
    if (m_cb.allow_live_seeding)
        return m_cb.allow_live_seeding(lower(event_id), lower(author));
    return liveContactKnown(author);
}

bool CatalogClient::liveStorageAvailable(const std::string &event_id,
                                         size_t incoming_bytes) const
{
    if (m_data_dir.empty())
        return false;
    const std::filesystem::path root =
        std::filesystem::path(m_data_dir) / "live";
    std::error_code ec;
    if (!std::filesystem::is_directory(root, ec))
        return true;
    uint64_t events = 0;
    uint64_t bytes = 0;
    bool this_exists = false;
    for (const auto &entry : std::filesystem::directory_iterator(root, ec)) {
        if (ec)
            break;
        if (!entry.is_directory(ec))
            continue;
        const std::string name = entry.path().filename().string();
        if (lower(name) == lower(event_id))
            this_exists = true;
        ++events;
        for (const auto &file : std::filesystem::directory_iterator(
                 entry.path(), ec)) {
            if (ec)
                break;
            if (file.is_regular_file(ec))
                bytes += file.file_size(ec);
        }
    }
    if (m_live_seed_settings.max_events > 0 && !this_exists &&
        events >= m_live_seed_settings.max_events)
        return false;
    if (m_live_seed_settings.max_storage_bytes > 0 &&
        bytes + incoming_bytes > m_live_seed_settings.max_storage_bytes)
        return false;
    return true;
}

bool CatalogClient::publishLiveAnnouncement(const std::string &text,
                                            const live::LiveConfig &config,
                                            FeedEntry &out_entry,
                                            std::string &error)
{
    error.clear();
    std::string extra = live::buildLiveConfigExtra("", config, error);
    if (extra.empty())
        return false;
    return publishEntry("post", text, {}, "", extra, out_entry, error);
}

bool CatalogClient::publishLiveState(const std::string &event_id_in,
                                     const live::LiveStateRecord &record,
                                     FeedEntry &out_entry, std::string &error)
{
    error.clear();
    if (!m_store || !identityReady()) {
        error = "catalog client identity is not ready";
        return false;
    }
    const std::string event_id = lower(event_id_in);
    if (!isHex(event_id, 64)) {
        error = "live event id must be 64 hex";
        return false;
    }
    FeedEntry announcement;
    if (!m_store->getEntryById(event_id, announcement, error))
        return false;
    if (lower(announcement.author) != lower(m_identity.identity_pk)) {
        error = "only the event author can publish live state";
        return false;
    }
    live::LiveConfig config;
    bool configured = false;
    if (!live::parseLiveConfigExtra(announcement.extra, config, configured,
                                    error))
        return false;
    if (!configured) {
        error = "event is not a live announcement";
        return false;
    }
    live::LiveStateRecord current;
    bool found = false;
    if (!m_store->getLiveStateRecord(event_id, current, found, error))
        return false;
    live::LiveStateRecord next = record;
    next.version = 1;
    next.event_id = event_id;
    next.author = lower(m_identity.identity_pk);
    const uint64_t highest = found ? current.seq : 0;
    next.seq = std::max<uint64_t>(next.seq, highest + 1);
    if (next.seq == 0)
        next.seq = 1;
    if (next.issued_at == 0)
        next.issued_at = static_cast<uint64_t>(std::time(nullptr));
    if (next.media.empty())
        next.media = config.media;
    if (!next.has_audience) {
        next.audience = config.audience;
        next.has_audience = true;
    }
    if (!live::validateLiveStateRecord(next, error))
        return false;
    const std::string extra = live::buildLiveStateExtra(next);
    return publishEntry("live_state", "", {}, "", extra, out_entry, error);
}

bool CatalogClient::getLiveEffectiveState(const std::string &event_id_in,
                                          live::LiveEffectiveState &out,
                                          std::string &error) const
{
    error.clear();
    out = live::LiveEffectiveState();
    if (!m_store) {
        error = "catalog store unavailable";
        return false;
    }
    const std::string event_id = lower(event_id_in);
    if (!isHex(event_id, 64)) {
        error = "live event id must be 64 hex";
        return false;
    }
    FeedEntry entry;
    if (!m_store->getEntryById(event_id, entry, error))
        return false;
    live::LiveConfig config;
    bool configured = false;
    if (!live::parseLiveConfigExtra(entry.extra, config, configured, error))
        return false;
    if (!configured)
        return true;
    live::LiveStateRecord record;
    bool found = false;
    if (!m_store->getLiveStateRecord(event_id, record, found, error))
        return false;
    std::vector<live::LiveStateRecord> records;
    if (found)
        records.push_back(record);
    out = live::mergeLiveState(event_id, entry.author, config, records);
    return true;
}

bool CatalogClient::publishLiveChunk(const std::string &event_id_in,
                                     const std::string &data,
                                     const std::string &mime_in,
                                     bool final_chunk,
                                     live::LiveChunk &out_chunk,
                                     std::string &error)
{
    error.clear();
    if (!m_store || !identityReady()) {
        error = "catalog client identity is not ready";
        return false;
    }
    if (m_data_dir.empty()) {
        error = "live chunk storage is not configured";
        return false;
    }
    const std::string event_id = lower(event_id_in);
    live::LiveEffectiveState state;
    if (!getLiveEffectiveState(event_id, state, error))
        return false;
    if (!state.configured) {
        error = "event is not a live announcement";
        return false;
    }
    FeedEntry announcement;
    if (!m_store->getEntryById(event_id, announcement, error))
        return false;
    if (lower(announcement.author) != lower(m_identity.identity_pk)) {
        error = "only the event author can publish live chunks";
        return false;
    }
    if (state.state != "live") {
        error = "live event is not in live state";
        return false;
    }
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    live::LiveChunk chunk;
    chunk.version = 1;
    chunk.event_id = event_id;
    chunk.author = lower(m_identity.identity_pk);
    chunk.seq = m_live_chunks.chunkCount(event_id) + 1;
    chunk.ts = now;
    if (chunk.seq == 1) {
        chunk.prev_hash = std::string(64, '0');
    } else {
        live::LiveChunk prev;
        if (!m_live_chunks.readChunk(event_id, chunk.seq - 1, prev, error))
            return false;
        chunk.prev_hash = prev.hash;
    }
    chunk.final = final_chunk;
    chunk.mime = mime_in.empty() ? live::liveMimeForMedia(state.config.media)
                                 : mime_in;
    chunk.data = data;
    chunk.auth = authFields();
    std::string signing_bytes;
    if (!live::prepareLiveChunk(chunk, signing_bytes, error))
        return false;
    std::string sig_hex;
    if (!signWithCallbacks(signing_bytes, sig_hex)) {
        error = "daemon signing unavailable";
        return false;
    }
    chunk.auth.sig = sig_hex;
    if (!m_live_chunks.writeChunk(chunk, error))
        return false;
    out_chunk = chunk;
    if (m_cb.on_live_chunk)
        m_cb.on_live_chunk(event_id, chunk.seq);
    std::set<std::string> targets;
    if (m_cb.list_contacts) {
        for (const std::string &pk : m_cb.list_contacts())
            if (isHex(lower(pk), 64))
                targets.insert(lower(pk));
    }
    if (auto it = m_live_interested.find(event_id);
        it != m_live_interested.end())
        targets.insert(it->second.begin(), it->second.end());
    targets.insert(lower(m_identity.identity_pk));
    for (const std::string &target : targets) {
        if (target == lower(m_identity.identity_pk)) {
            sendLiveChunkTo(target, chunk, state.config.media);
            continue;
        }
        std::string aerr;
        if (liveViewerAllowed(event_id, state, target, {}, now, aerr))
            sendLiveChunkTo(target, chunk, state.config.media);
    }
    return true;
}

void CatalogClient::sendLiveWire(const std::string &recipient,
                                 const live::LiveWireMessage &message)
{
    if (!m_cb.send_catalog || !isHex(lower(recipient), 64))
        return;
    std::string wire;
    std::string err;
    if (live::encodeLiveWireMessage(message, wire, err))
        m_cb.send_catalog(lower(recipient), wire);
}

void CatalogClient::sendLiveChunkTo(const std::string &recipient,
                                    const live::LiveChunk &chunk,
                                    const std::string &media)
{
    live::LiveWireMessage wire;
    wire.type = live::LiveWireType::Chunk;
    wire.event_id = chunk.event_id;
    wire.author = chunk.author;
    wire.media = media;
    wire.has_chunk = true;
    wire.chunk = chunk;
    sendLiveWire(recipient, wire);
}

void CatalogClient::announceLiveEvent(const std::string &event_id_in,
                                      const live::LiveEffectiveState &state)
{
    if (!m_store || !identityReady() || !state.configured)
        return;
    const std::string event_id = lower(event_id_in);
    FeedEntry entry;
    std::string err;
    if (!m_store->getEntryById(event_id, entry, err))
        return;
    const std::string author = lower(entry.author);
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    live::LiveWireMessage message;
    message.type = live::LiveWireType::Announce;
    message.event_id = event_id;
    message.author = author;
    message.media = state.config.media;
    message.audience = state.config.audience.name;
    message.scheduled_at = state.scheduled_at;
    message.seq = state.state_seq;
    message.ts = now;
    message.live = state.state == "live";
    message.active = state.state == "live" || state.state == "scheduled";
    message.replay_removed = state.replay_removed;
    if (state.replay.present) {
        message.has_replay = true;
        message.replay = state.replay;
    }
    std::set<std::string> targets;
    targets.insert(lower(m_identity.identity_pk));
    if (m_cb.list_contacts) {
        for (const std::string &pk : m_cb.list_contacts())
            if (isHex(lower(pk), 64))
                targets.insert(lower(pk));
    }
    if (isHex(lower(m_identity.identity_pk), 64)) {
        std::vector<std::string> followers;
        std::string ferr;
        if (m_store->listFollowers(lower(m_identity.identity_pk), followers,
                                   ferr)) {
            for (const std::string &pk : followers)
                if (isHex(lower(pk), 64))
                    targets.insert(lower(pk));
        }
    }
    for (const std::string &target : targets) {
        if (target != author) {
            std::string aerr;
            if (!liveViewerAllowed(event_id, state, target, {}, now, aerr))
                continue;
        }
        sendLiveWire(target, message);
    }
}

void CatalogClient::requestLiveJoin(const std::string &event_id_in,
                                    const std::string &author_in,
                                    const std::vector<std::string> &proofs)
{
    const std::string event_id = lower(event_id_in);
    const std::string author = lower(author_in);
    if (!isHex(event_id, 64) || !isHex(author, 64) || !identityReady())
        return;
    m_live_watching.insert(event_id);
    m_live_denied.erase(event_id);
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    m_live_join_sent[event_id] = now;
    if (author == lower(m_identity.identity_pk))
        return;
    live::LiveWireMessage message;
    message.type = live::LiveWireType::Join;
    message.event_id = event_id;
    message.author = author;
    message.from_seq = m_live_chunks.chunkCount(event_id) + 1;
    message.max_chunks = 4;
    message.active = true;
    message.proof_envelopes = proofs.empty()
                                  ? liveProofsFor(lower(m_identity.identity_pk),
                                                  author)
                                  : proofs;
    sendLiveWire(author, message);
}

void CatalogClient::stopLiveWatching(const std::string &event_id_in)
{
    const std::string event_id = lower(event_id_in);
    m_live_watching.erase(event_id);
    if (!m_store || !isHex(event_id, 64))
        return;
    FeedEntry entry;
    std::string err;
    if (!m_store->getEntryById(event_id, entry, err))
        return;
    live::LiveWireMessage message;
    message.type = live::LiveWireType::Stop;
    message.event_id = event_id;
    message.author = lower(entry.author);
    message.active = false;
    sendLiveWire(lower(entry.author), message);
}

bool CatalogClient::isLiveEventDenied(const std::string &event_id) const
{
    return m_live_denied.count(lower(event_id)) > 0;
}

bool CatalogClient::liveEventAllowedForLocalViewer(const std::string &event_id,
                                                   uint64_t now,
                                                   std::string &error) const
{
    error.clear();
    if (!identityReady()) {
        error = "identity is not ready";
        return false;
    }
    if (isLiveEventDenied(event_id)) {
        error = "live event audience denied access";
        return false;
    }
    live::LiveEffectiveState state;
    if (!getLiveEffectiveState(event_id, state, error))
        return false;
    if (!state.configured) {
        error = "event is not a live announcement";
        return false;
    }
    return liveViewerAllowed(event_id, state, lower(m_identity.identity_pk),
                             {}, now, error);
}

bool CatalogClient::purgeLocalCollection(const std::string &id_in,
                                         std::string &error)
{
    error.clear();
    const std::string id = lower(id_in);
    if (!m_store) {
        error = "catalog store unavailable";
        return false;
    }
    std::vector<uint64_t> present;
    std::string present_err;
    if (m_store->listPresentBlocks(id, present, present_err) &&
        !present.empty())
        sendDropBlocks(id, compressBlockRanges(present));
    std::map<std::string, std::string> sources;
    std::string sources_err;
    const bool have_sources =
        m_store->getCollectionSources(id, sources, sources_err);
    if (!m_store->purgeCollection(id, error))
        return false;
    if (!m_data_dir.empty()) {
        std::error_code ec;
        std::filesystem::remove_all(
            std::filesystem::path(m_data_dir) / "collections" / id, ec);
        if (ec && ec != std::errc::no_such_file_or_directory) {
            error = "cannot remove local replay files: " + ec.message();
            return false;
        }
        if (have_sources) {
            std::error_code root_ec;
            const std::filesystem::path sanitized_root =
                std::filesystem::weakly_canonical(
                    std::filesystem::path(m_data_dir) / "sanitized_media",
                    root_ec);
            if (!root_ec) {
                for (const auto &kv : sources) {
                    std::error_code sec;
                    const std::filesystem::path src =
                        std::filesystem::weakly_canonical(kv.second, sec);
                    if (sec)
                        continue;
                    auto it = sanitized_root.begin();
                    auto pit = src.begin();
                    bool within = true;
                    for (; it != sanitized_root.end(); ++it, ++pit) {
                        if (it->empty())
                            continue;
                        if (pit == src.end() || *pit != *it) {
                            within = false;
                            break;
                        }
                    }
                    if (within && pit != src.end())
                        std::filesystem::remove(src, sec);
                }
            }
        }
    }
    for (auto it = m_pending_blocks.begin(); it != m_pending_blocks.end();) {
        if (it->second.collection == id)
            it = m_pending_blocks.erase(it);
        else
            ++it;
    }
    m_content_providers.erase(id);
    return true;
}

bool CatalogClient::cleanupLocalCollections(bool dry_run,
                                            uint64_t min_age_seconds,
                                            size_t max_collections,
                                            std::string &response_json,
                                            std::string &error)
{
    error.clear();
    if (!m_store) {
        error = "catalog store unavailable";
        return false;
    }
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    CollectionCleanupPlan plan;
    if (!buildCollectionCleanupPlan(
            *m_store, now, min_age_seconds, max_collections,
            [this](const std::string &cid) {
                for (const auto &kv : m_pending_blocks) {
                    if (kv.second.collection == cid)
                        return true;
                }
                return false;
            },
            plan, error))
        return false;
    std::vector<std::string> removed_ids;
    uint64_t freed = 0;
    for (const CollectionCleanupCandidate &candidate : plan.candidates) {
        if (!dry_run) {
            std::string purge_error;
            if (!purgeLocalCollection(candidate.meta.id, purge_error)) {
                error = purge_error;
                return false;
            }
        }
        removed_ids.push_back(candidate.meta.id);
        freed += candidate.present_bytes;
    }
    uint64_t sanitized_files = 0;
    uint64_t sanitized_bytes = 0;
    std::set<std::string> ignoring(removed_ids.begin(), removed_ids.end());
    if (!cleanupOrphanSanitizedFiles(*m_store, m_data_dir, now,
                                     min_age_seconds, dry_run, ignoring, 4096,
                                     sanitized_files, sanitized_bytes, error))
        return false;
    std::ostringstream out;
    out << "{\"ok\":true,\"dry_run\":"
        << (dry_run ? "true" : "false")
        << ",\"applied\":" << (dry_run ? "false" : "true")
        << ",\"min_age_seconds\":" << min_age_seconds
        << ",\"collection_ids\":[";
    bool first = true;
    for (const std::string &cid : removed_ids) {
        if (!first) out << ",";
        first = false;
        out << json::quote(cid);
    }
    out << "],\"collection_count\":" << removed_ids.size()
        << ",\"freed_bytes\":" << freed
        << ",\"sanitized_file_count\":" << sanitized_files
        << ",\"sanitized_bytes\":" << sanitized_bytes
        << ",\"skipped_referenced\":" << plan.skipped_referenced
        << ",\"skipped_recent\":" << plan.skipped_recent
        << ",\"skipped_busy\":" << plan.skipped_busy << "}\n";
    response_json = out.str();
    return true;
}

void CatalogClient::handleLiveMessage(const std::string &sender_pk_hex,
                                      const std::string &raw, uint64_t now)
{
    if (!m_store)
        return;
    const std::string sender = lower(sender_pk_hex);
    live::LiveWireMessage message;
    std::string error;
    if (!live::decodeLiveWireMessage(raw, message, error))
        return;
    const std::string event_id = lower(message.event_id);
    if (!isHex(event_id, 64))
        return;
    auto load_event = [&](FeedEntry &entry, live::LiveEffectiveState &state) {
        if (!m_store->getEntryById(event_id, entry, error))
            return false;
        live::LiveConfig config;
        bool configured = false;
        if (!live::parseLiveConfigExtra(entry.extra, config, configured,
                                        error))
            return false;
        if (!configured)
            return false;
        live::LiveStateRecord current;
        bool found = false;
        if (!m_store->getLiveStateRecord(event_id, current, found, error))
            return false;
        std::vector<live::LiveStateRecord> records;
        if (found)
            records.push_back(current);
        state = live::mergeLiveState(event_id, entry.author, config, records);
        return true;
    };
    if (message.type == live::LiveWireType::Announce) {
        const std::string author = message.author.empty() ? sender
                                                           : lower(message.author);
        FeedEntry entry;
        live::LiveEffectiveState state;
        if (!load_event(entry, state)) {
            requestEntryFrom(author, event_id);
            return;
        }
        if (lower(entry.author) != author)
            return;
        if (message.replay_removed)
            return;
        if (sender != author)
            m_live_interested[event_id].insert(sender);
        const std::string self = lower(m_identity.identity_pk);
        if (author == self || m_live_watching.count(event_id) > 0)
            return;
        const bool allowed = liveViewerAllowed(event_id, state, self, {}, now,
                                               error);
        if (!allowed)
            return;
        if (!m_live_seed_settings.background_seeding &&
            !m_live_watching.count(event_id))
            return;
        if (!liveSeedingAllowed(event_id, author))
            return;
        auto it = m_live_join_sent.find(event_id);
        if (it != m_live_join_sent.end() && it->second + 5 > now)
            return;
        if (state.state == "live" || state.state == "scheduled") {
            const std::string target =
                sender == author ? author : sender;
            live::LiveWireMessage join;
            join.type = live::LiveWireType::Join;
            join.event_id = event_id;
            join.author = author;
            join.from_seq = m_live_chunks.chunkCount(event_id) + 1;
            join.max_chunks = 4;
            join.active = true;
            join.proof_envelopes = liveProofsFor(self, author);
            m_live_join_sent[event_id] = now;
            sendLiveWire(target, join);
        }
        return;
    }
    if (message.type == live::LiveWireType::Join) {
        FeedEntry entry;
        live::LiveEffectiveState state;
        if (!load_event(entry, state)) {
            requestEntryFrom(sender, event_id);
            return;
        }
        std::string aerr;
        if (!liveViewerAllowed(event_id, state, sender,
                               message.proof_envelopes, now, aerr)) {
            live::LiveWireMessage deny;
            deny.type = live::LiveWireType::Deny;
            deny.event_id = event_id;
            deny.author = lower(entry.author);
            deny.reason = aerr.empty() ? "audience denied" : aerr;
            sendLiveWire(sender, deny);
            return;
        }
        m_live_denied.erase(event_id);
        m_live_interested[event_id].insert(sender);
        std::string lerr;
        const std::vector<uint64_t> seqs =
            m_live_chunks.listChunkSeqs(event_id, lerr);
        live::LiveWireMessage have;
        have.type = live::LiveWireType::Have;
        have.event_id = event_id;
        have.author = lower(entry.author);
        have.media = state.config.media;
        have.seq = state.state_seq;
        have.active = state.state == "live";
        for (uint64_t seq : seqs) {
            if (have.have_ranges.empty() ||
                seq != have.have_ranges.back().second + 1)
                have.have_ranges.emplace_back(seq, seq);
            else
                have.have_ranges.back().second = seq;
        }
        sendLiveWire(sender, have);
        return;
    }
    if (message.type == live::LiveWireType::Have) {
        FeedEntry entry;
        live::LiveEffectiveState state;
        if (!load_event(entry, state))
            return;
        const std::string self = lower(m_identity.identity_pk);
        if (!m_live_watching.count(event_id) &&
            !m_live_seed_settings.background_seeding)
            return;
        const uint64_t next = m_live_chunks.chunkCount(event_id) + 1;
        bool wanted = false;
        for (const auto &range : message.have_ranges) {
            if (next >= range.first && next <= range.second) {
                wanted = true;
                break;
            }
        }
        if (!wanted)
            return;
        if (sender != lower(entry.author)) {
            if (!liveViewerAllowed(event_id, state, self, {}, now, error))
                return;
            m_live_interested[event_id].insert(sender);
        }
        live::LiveWireMessage want;
        want.type = live::LiveWireType::Want;
        want.event_id = event_id;
        want.author = lower(entry.author);
        want.from_seq = next;
        want.max_chunks = 4;
        want.proof_envelopes = liveProofsFor(self, lower(entry.author));
        sendLiveWire(sender, want);
        return;
    }
    if (message.type == live::LiveWireType::Want) {
        FeedEntry entry;
        live::LiveEffectiveState state;
        if (!load_event(entry, state)) {
            requestEntryFrom(sender, event_id);
            return;
        }
        std::string aerr;
        if (sender != lower(entry.author) &&
            !liveViewerAllowed(event_id, state, sender,
                               message.proof_envelopes, now, aerr)) {
            live::LiveWireMessage deny;
            deny.type = live::LiveWireType::Deny;
            deny.event_id = event_id;
            deny.author = lower(entry.author);
            deny.reason = aerr.empty() ? "audience denied" : aerr;
            sendLiveWire(sender, deny);
            return;
        }
        m_live_interested[event_id].insert(sender);
        uint64_t start = message.from_seq == 0 ? 1 : message.from_seq;
        uint32_t max_chunks = message.max_chunks == 0
                                  ? m_live_seed_settings.max_chunks_per_relay
                                  : message.max_chunks;
        max_chunks = std::max<uint32_t>(
            1, std::min<uint32_t>(
                   max_chunks,
                   std::max<uint32_t>(1,
                                      m_live_seed_settings.max_chunks_per_relay)));
        uint32_t sent = 0;
        while (sent < max_chunks) {
            std::string lerr;
            const std::vector<uint64_t> seqs =
                m_live_chunks.listChunkSeqs(event_id, lerr);
            if (std::find(seqs.begin(), seqs.end(), start) == seqs.end())
                break;
            live::LiveChunk chunk;
            if (!m_live_chunks.readChunk(event_id, start, chunk, error))
                break;
            sendLiveChunkTo(sender, chunk, state.config.media);
            ++start;
            ++sent;
        }
        return;
    }
    if (message.type == live::LiveWireType::Chunk) {
        if (!message.has_chunk)
            return;
        const live::LiveChunk &chunk = message.chunk;
        if (lower(chunk.event_id) != event_id)
            return;
        FeedEntry entry;
        live::LiveEffectiveState state;
        if (!load_event(entry, state)) {
            requestEntryFrom(sender, event_id);
            return;
        }
        if (lower(entry.author) != lower(chunk.author))
            return;
        if (!live::verifyLiveChunk(chunk, now, 300, error))
            return;
        const std::string self = lower(m_identity.identity_pk);
        if (lower(entry.author) != self) {
            if (!m_live_watching.count(event_id) &&
                !liveSeedingAllowed(event_id, entry.author))
                return;
            if (!liveViewerAllowed(event_id, state, self, {}, now, error))
                return;
        }
        if (!liveStorageAvailable(event_id, chunk.data.size()))
            return;
        const uint64_t expected = m_live_chunks.chunkCount(event_id) + 1;
        if (chunk.seq > expected) {
            live::LiveWireMessage want;
            want.type = live::LiveWireType::Want;
            want.event_id = event_id;
            want.author = lower(entry.author);
            want.from_seq = expected;
            want.max_chunks = 4;
            want.proof_envelopes = liveProofsFor(self, lower(entry.author));
            sendLiveWire(sender, want);
            return;
        }
        if (chunk.seq < expected)
            return;
        std::string prev_hash = std::string(64, '0');
        if (expected > 1) {
            live::LiveChunk prev;
            if (!m_live_chunks.readChunk(event_id, expected - 1, prev, error))
                return;
            prev_hash = prev.hash;
        }
        if (lower(chunk.prev_hash) != lower(prev_hash))
            return;
        if (!m_live_chunks.writeChunk(chunk, error))
            return;
        m_live_interested[event_id].insert(sender);
        if (m_cb.on_live_chunk)
            m_cb.on_live_chunk(event_id, chunk.seq);
        if (chunk.final || m_cb.on_live_state) {
            if (m_cb.on_live_state && chunk.final)
                m_cb.on_live_state(event_id, "final_chunk");
        }
        auto it = m_live_interested.find(event_id);
        if (it != m_live_interested.end()) {
            const auto peers = it->second;
            for (const std::string &peer : peers) {
                if (peer == sender || peer == lower(entry.author) ||
                    peer == self)
                    continue;
                sendLiveChunkTo(peer, chunk, state.config.media);
            }
        }
        return;
    }
    if (message.type == live::LiveWireType::Deny) {
        m_live_denied.insert(event_id);
        m_live_watching.erase(event_id);
        if (m_cb.on_live_state)
            m_cb.on_live_state(event_id, "denied");
        return;
    }
    if (message.type == live::LiveWireType::Stop) {
        for (auto &kv : m_live_interested)
            kv.second.erase(sender);
        return;
    }
}

} // namespace catalog
} // namespace peeria
