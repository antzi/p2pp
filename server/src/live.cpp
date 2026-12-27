#include "node.h"

#include "json.h"
#include "live_events.h"

#include <algorithm>
#include <cctype>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>

extern "C" {
#include "p2pp/log.h"
}

namespace cat = peeria::catalog;
using peeria::json::quote;

namespace {

std::string lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string trimNewline(std::string text)
{
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r'))
        text.pop_back();
    return text;
}

std::string liveEventObjectJson(const cat::FeedEntry &entry,
                                const peeria::live::LiveEffectiveState &state,
                                uint64_t chunk_count, uint64_t seeded_bytes,
                                bool self, bool allowed)
{
    std::ostringstream out;
    out << "{\"id\":" << quote(lower(entry.id))
        << ",\"author\":" << quote(lower(entry.author))
        << ",\"ts\":" << entry.ts
        << ",\"text\":" << quote(entry.text)
        << ",\"self\":" << (self ? "true" : "false")
        << ",\"audience_allowed\":" << (allowed ? "true" : "false")
        << ",\"chunk_count\":" << chunk_count
        << ",\"seeded_bytes\":" << seeded_bytes
        << ",\"live\":" << peeria::live::effectiveLiveStateJson(state)
        << ",\"entry\":" << trimNewline(cat::buildFeedEntryJson(entry))
        << "}";
    return out.str();
}

} // namespace

void Node::loadLiveSeedSettings()
{
    m_live_seed_enabled = true;
    m_live_background_seeding = true;
    m_live_max_storage_bytes = 512ULL * 1024ULL * 1024ULL;
    m_live_max_events = 16;
    m_live_max_chunks_per_relay = 4;
    std::ifstream f(m_cfg.data_dir + "/live_seed.json");
    if (!f)
        return;
    std::ostringstream buf;
    buf << f.rdbuf();
    peeria::json::Value root;
    if (!peeria::json::parse(buf.str(), root) || !root.isObject())
        return;
    if (root.has("enabled"))
        m_live_seed_enabled = root.getBool("enabled", true);
    if (root.has("background_seeding"))
        m_live_background_seeding = root.getBool("background_seeding", true);
    if (root.has("max_storage_mb")) {
        const long long mb = root.getInt("max_storage_mb", 512);
        m_live_max_storage_bytes =
            mb <= 0 ? 0 : static_cast<uint64_t>(mb) * 1024ULL * 1024ULL;
    }
    if (root.has("max_events")) {
        const long long events = root.getInt("max_events", 16);
        m_live_max_events = events <= 0 ? 0 : static_cast<uint64_t>(events);
    }
    if (root.has("max_chunks_per_relay")) {
        const long long chunks = root.getInt("max_chunks_per_relay", 4);
        m_live_max_chunks_per_relay = static_cast<uint32_t>(
            std::max<long long>(1, std::min<long long>(32, chunks)));
    }
}

void Node::saveLiveSeedSettings() const
{
    const uint64_t max_mb = m_live_max_storage_bytes == 0
        ? 0 : (m_live_max_storage_bytes + 1024ULL * 1024ULL - 1) /
                  (1024ULL * 1024ULL);
    std::ostringstream out;
    out << "{\"enabled\":" << (m_live_seed_enabled ? "true" : "false")
        << ",\"background_seeding\":"
        << (m_live_background_seeding ? "true" : "false")
        << ",\"max_storage_mb\":" << max_mb
        << ",\"max_events\":" << m_live_max_events
        << ",\"max_chunks_per_relay\":" << m_live_max_chunks_per_relay
        << "}\n";
    std::ofstream f(m_cfg.data_dir + "/live_seed.json",
                    std::ios::binary | std::ios::trunc);
    if (f)
        f << out.str();
}

std::string Node::liveSeedSettingsJson() const
{
    const uint64_t max_mb = m_live_max_storage_bytes == 0
        ? 0 : (m_live_max_storage_bytes + 1024ULL * 1024ULL - 1) /
                  (1024ULL * 1024ULL);
    std::ostringstream out;
    out << "{\"enabled\":" << (m_live_seed_enabled ? "true" : "false")
        << ",\"background_seeding\":"
        << (m_live_background_seeding ? "true" : "false")
        << ",\"max_storage_mb\":" << max_mb
        << ",\"max_events\":" << m_live_max_events
        << ",\"max_chunks_per_relay\":" << m_live_max_chunks_per_relay
        << "}";
    return out.str();
}

bool Node::setLiveSeedSettingsJson(const std::string &raw,
                                   std::string &response_json,
                                   std::string &error)
{
    error.clear();
    peeria::json::Value root;
    if (!peeria::json::parse(raw, root) || !root.isObject()) {
        error = "live seed settings must be a JSON object";
        return false;
    }
    if (root.has("enabled"))
        m_live_seed_enabled = root.getBool("enabled", m_live_seed_enabled);
    if (root.has("background_seeding"))
        m_live_background_seeding =
            root.getBool("background_seeding", m_live_background_seeding);
    if (root.has("max_storage_mb")) {
        const long long mb = root.getInt("max_storage_mb", 512);
        if (mb < 0 || mb > 102400) {
            error = "max_storage_mb is out of range";
            return false;
        }
        m_live_max_storage_bytes =
            mb == 0 ? 0 : static_cast<uint64_t>(mb) * 1024ULL * 1024ULL;
    }
    if (root.has("max_events")) {
        const long long events = root.getInt("max_events", 16);
        if (events < 0 || events > 1024) {
            error = "max_events is out of range";
            return false;
        }
        m_live_max_events = events == 0 ? 0 : static_cast<uint64_t>(events);
    }
    if (root.has("max_chunks_per_relay")) {
        const long long chunks = root.getInt("max_chunks_per_relay", 4);
        if (chunks < 1 || chunks > 32) {
            error = "max_chunks_per_relay is out of range";
            return false;
        }
        m_live_max_chunks_per_relay = static_cast<uint32_t>(chunks);
    }
    saveLiveSeedSettings();
    response_json = "{\"ok\":true,\"seed_settings\":" +
                    liveSeedSettingsJson() + "}\n";
    return true;
}

bool Node::nodeLiveContact(const std::string &pk_hex) const
{
    const std::string pk = lower(pk_hex);
    if (!cat::isHex(pk, 64))
        return false;
    std::lock_guard<std::mutex> lock(m_peer_policy_mutex);
    return m_known_contacts.count(pk) != 0;
}

std::vector<std::string> Node::nodeLiveProofsFor(
    const std::string &viewer, const std::string &author) const
{
    std::vector<std::string> proofs;
    if (!m_catalog)
        return proofs;
    const std::string v = lower(viewer);
    const std::string a = lower(author);
    auto add = [&](const std::string &follower, const std::string &followee) {
        peeria::peer::FollowRecord rec;
        bool found = false;
        std::string raw, err;
        if (!m_catalog->getFollowRecord(follower, followee, rec, found, err) ||
            !found || rec.action != "follow")
            return;
        bool raw_found = false;
        if (m_catalog->getFollowRecordRaw(follower, followee, raw, raw_found,
                                          err) &&
            raw_found && !raw.empty() &&
            proofs.size() < peeria::live::kMaxReplayProofs)
            proofs.push_back(raw);
    };
    if (cat::isHex(v, 64) && cat::isHex(a, 64) && v != a) {
        add(v, a);
        add(a, v);
    }
    return proofs;
}

bool Node::nodeLiveViewerAllowed(
    const std::string &event_id, const peeria::live::LiveEffectiveState &state,
    const std::string &viewer, const std::vector<std::string> &proofs,
    uint64_t now, std::string &error) const
{
    error.clear();
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    if (m_live_denied.count(lower(event_id))) {
        error = "live event audience denied access";
        return false;
    }
    cat::FeedEntry entry;
    std::string err;
    if (!m_catalog->getEntryById(lower(event_id), entry, err)) {
        error = err;
        return false;
    }
    const std::string author = lower(entry.author);
    const std::string v = lower(viewer);
    if (v == author)
        return true;
    std::vector<std::string> effective = proofs;
    if (effective.empty())
        effective = nodeLiveProofsFor(v, author);
    return m_catalog->liveAudienceAllows(author, state.config.audience, v,
                                         nodeLiveContact(v), effective, now,
                                         error);
}

bool Node::nodeLiveSeedingAllowed(const std::string &event_id,
                                  const std::string &author) const
{
    (void)event_id;
    if (!m_live_seed_enabled || !m_live_background_seeding)
        return false;
    const std::string self = lower(identityPkHex());
    if (lower(author) == self)
        return true;
    return contactAutoDownload(author);
}

bool Node::nodeLiveStorageAvailable(const std::string &event_id,
                                    size_t incoming_bytes) const
{
    const std::string dir = m_live_chunks.eventDir(event_id);
    if (dir.empty())
        return false;
    const std::filesystem::path root =
        std::filesystem::path(m_cfg.data_dir) / "live";
    std::error_code ec;
    if (!std::filesystem::is_directory(root, ec))
        return true;
    uint64_t events = 0;
    uint64_t bytes = 0;
    bool exists = false;
    for (const auto &entry : std::filesystem::directory_iterator(root, ec)) {
        if (ec)
            break;
        if (!entry.is_directory(ec))
            continue;
        if (lower(entry.path().filename().string()) == lower(event_id))
            exists = true;
        ++events;
        for (const auto &file :
             std::filesystem::directory_iterator(entry.path(), ec)) {
            if (ec)
                break;
            if (file.is_regular_file(ec))
                bytes += file.file_size(ec);
        }
    }
    if (m_live_max_events > 0 && !exists && events >= m_live_max_events)
        return false;
    if (m_live_max_storage_bytes > 0 &&
        bytes + incoming_bytes > m_live_max_storage_bytes)
        return false;
    return true;
}

void Node::sendNodeLiveFrame(const std::string &recipient,
                             const peeria::live::LiveWireMessage &message,
                             p2pp_daemon_t *daemon)
{
    if (!daemon || !cat::isHex(lower(recipient), 64))
        return;
    std::string wire, error;
    if (!peeria::live::encodeLiveWireMessage(message, wire, error))
        return;
    uint8_t pk[32];
    if (!cat::fromHex(lower(recipient), pk, 32))
        return;
    p2pp_send_catalog_message(daemon, pk, wire.data(), wire.size());
}

void Node::sendNodeLiveChunk(const std::string &recipient,
                             const peeria::live::LiveChunk &chunk,
                             const std::string &media, p2pp_daemon_t *daemon)
{
    peeria::live::LiveWireMessage message;
    message.type = peeria::live::LiveWireType::Chunk;
    message.event_id = chunk.event_id;
    message.author = chunk.author;
    message.media = media;
    message.has_chunk = true;
    message.chunk = chunk;
    sendNodeLiveFrame(recipient, message, daemon);
}

void Node::enqueueLiveReplayFetch(const std::string &peer_pk,
                                  const std::string &collection_id)
{
    if (!cat::isHex(lower(peer_pk), 64) || !cat::isHex(lower(collection_id), 64))
        return;
    std::lock_guard<std::mutex> lock(m_live_replay_mutex);
    for (const PendingLiveReplay &p : m_pending_live_replays)
        if (p.collection == lower(collection_id))
            return;
    if (m_pending_live_replays.size() >= 64)
        return;
    PendingLiveReplay item;
    item.peer_pk = lower(peer_pk);
    item.collection = lower(collection_id);
    m_pending_live_replays.push_back(std::move(item));
}

void Node::processPendingLiveReplays()
{
    if (!m_catalog || !m_catalog_sync)
        return;
    std::vector<PendingLiveReplay> items;
    {
        std::lock_guard<std::mutex> lock(m_live_replay_mutex);
        if (m_pending_live_replays.empty())
            return;
        items.swap(m_pending_live_replays);
    }
    for (PendingLiveReplay &item : items) {
        std::string err;
        bool exists = false;
        m_catalog->hasCollection(item.collection, exists, err);
        if (!exists) {
            requestCatalogCollectionMessage(item.peer_pk, item.collection, false);
            if (++item.attempts < 120) {
                std::lock_guard<std::mutex> lock(m_live_replay_mutex);
                m_pending_live_replays.push_back(std::move(item));
            }
            continue;
        }
        bool have_hashes = false;
        m_catalog->hasCollectionBlockHashes(item.collection, have_hashes, err);
        if (!have_hashes) {
            requestCatalogCollectionMessage(item.peer_pk, item.collection, true);
            if (++item.attempts < 120) {
                std::lock_guard<std::mutex> lock(m_live_replay_mutex);
                m_pending_live_replays.push_back(std::move(item));
            }
            continue;
        }
        cat::CollectionManifest manifest;
        if (!m_catalog->getCollection(item.collection, manifest, err))
            continue;
        std::string response;
        fetchCatalogCollectionContent(item.collection, {}, response, err);
        std::string lpath, mime;
        uint64_t fsize = 0;
        bool complete = true;
        for (const cat::CollectionFile &f : manifest.files) {
            if (!catalogCollectionFileInfo(item.collection, f.path, lpath, mime,
                                           fsize, err)) {
                complete = false;
                break;
            }
        }
        if (!complete && ++item.attempts < 120) {
            std::lock_guard<std::mutex> lock(m_live_replay_mutex);
            m_pending_live_replays.push_back(std::move(item));
        }
    }
}

void Node::purgeNodeCollection(const std::string &id)
{
    if (!m_catalog || !cat::isHex(lower(id), 64))
        return;
    std::string err;
    m_catalog->purgeCollection(lower(id), err);
    std::error_code ec;
    std::filesystem::remove_all(
        std::filesystem::path(m_cfg.data_dir) / "collections" / lower(id), ec);
    std::lock_guard<std::mutex> lock(m_content_mutex);
    for (auto it = m_pending_blocks.begin(); it != m_pending_blocks.end();) {
        if (it->second.collection == lower(id))
            it = m_pending_blocks.erase(it);
        else
            ++it;
    }
    m_content_providers.erase(lower(id));
}

bool Node::handleLiveFrame(const std::string &sender_pk_hex,
                           const std::string &raw, uint64_t now,
                           p2pp_daemon_t *daemon)
{
    if (!m_catalog || !daemon || !cat::isHex(sender_pk_hex, 64))
        return false;
    const std::string sender = lower(sender_pk_hex);
    peeria::live::LiveWireMessage message;
    std::string error;
    if (!peeria::live::decodeLiveWireMessage(raw, message, error))
        return false;
    const std::string event_id = lower(message.event_id);
    if (!cat::isHex(event_id, 64))
        return false;
    const std::string self = lower(identityPkHex());
    auto load_event = [&](cat::FeedEntry &entry,
                          peeria::live::LiveEffectiveState &state) {
        if (!m_catalog->getEntryById(event_id, entry, error))
            return false;
        peeria::live::LiveConfig config;
        bool configured = false;
        if (!peeria::live::parseLiveConfigExtra(entry.extra, config,
                                                configured, error) ||
            !configured)
            return false;
        peeria::live::LiveStateRecord current;
        bool found = false;
        if (!m_catalog->getLiveStateRecord(event_id, current, found, error))
            return false;
        std::vector<peeria::live::LiveStateRecord> records;
        if (found)
            records.push_back(current);
        state = peeria::live::mergeLiveState(event_id, entry.author, config,
                                             records);
        return true;
    };
    auto send_want_entry = [&](const std::string &peer) {
        cat::CatalogSyncMessage req;
        req.type = cat::CatalogSyncType::WantEntry;
        req.entry_id = event_id;
        std::string wire;
        if (!cat::encodeCatalogSyncMessage(req, wire, error))
            return;
        uint8_t pk[32];
        if (cat::fromHex(peer, pk, 32))
            p2pp_send_catalog_message(daemon, pk, wire.data(), wire.size());
    };

    if (message.type == peeria::live::LiveWireType::Announce) {
        const std::string author =
            message.author.empty() ? sender : lower(message.author);
        cat::FeedEntry entry;
        peeria::live::LiveEffectiveState state;
        if (!load_event(entry, state)) {
            send_want_entry(sender);
            return true;
        }
        if (lower(entry.author) != author || message.replay_removed)
            return true;
        if (sender != author)
            m_live_interested[event_id].insert(sender);
        if (author == self || !nodeLiveSeedingAllowed(event_id, author))
            return true;
        if (!nodeLiveViewerAllowed(event_id, state, self, {}, now, error))
            return true;
        auto it = m_live_join_sent.find(event_id);
        if (it != m_live_join_sent.end() && it->second + 5 > now)
            return true;
        if (state.state == "live" || state.state == "scheduled") {
            peeria::live::LiveWireMessage join;
            join.type = peeria::live::LiveWireType::Join;
            join.event_id = event_id;
            join.author = author;
            join.from_seq = m_live_chunks.chunkCount(event_id) + 1;
            join.max_chunks = m_live_max_chunks_per_relay;
            join.active = true;
            join.proof_envelopes = nodeLiveProofsFor(self, author);
            m_live_join_sent[event_id] = now;
            sendNodeLiveFrame(sender == author ? author : sender, join, daemon);
        }
        return true;
    }
    if (message.type == peeria::live::LiveWireType::Join) {
        cat::FeedEntry entry;
        peeria::live::LiveEffectiveState state;
        if (!load_event(entry, state)) {
            send_want_entry(sender);
            return true;
        }
        if (!nodeLiveViewerAllowed(event_id, state, sender,
                                   message.proof_envelopes, now, error)) {
            peeria::live::LiveWireMessage deny;
            deny.type = peeria::live::LiveWireType::Deny;
            deny.event_id = event_id;
            deny.author = lower(entry.author);
            deny.reason = error.empty() ? "audience denied" : error;
            sendNodeLiveFrame(sender, deny, daemon);
            return true;
        }
        m_live_denied.erase(event_id);
        m_live_interested[event_id].insert(sender);
        std::string lerr;
        const std::vector<uint64_t> seqs =
            m_live_chunks.listChunkSeqs(event_id, lerr);
        peeria::live::LiveWireMessage have;
        have.type = peeria::live::LiveWireType::Have;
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
        sendNodeLiveFrame(sender, have, daemon);
        return true;
    }
    if (message.type == peeria::live::LiveWireType::Have) {
        cat::FeedEntry entry;
        peeria::live::LiveEffectiveState state;
        if (!load_event(entry, state))
            return true;
        if (sender != lower(entry.author)) {
            if (!nodeLiveSeedingAllowed(event_id, entry.author))
                return true;
            if (!nodeLiveViewerAllowed(event_id, state, self, {}, now, error))
                return true;
            m_live_interested[event_id].insert(sender);
        }
        const uint64_t next = m_live_chunks.chunkCount(event_id) + 1;
        bool wanted = false;
        for (const auto &range : message.have_ranges) {
            if (next >= range.first && next <= range.second) {
                wanted = true;
                break;
            }
        }
        if (!wanted)
            return true;
        peeria::live::LiveWireMessage want;
        want.type = peeria::live::LiveWireType::Want;
        want.event_id = event_id;
        want.author = lower(entry.author);
        want.from_seq = next;
        want.max_chunks = m_live_max_chunks_per_relay;
        want.proof_envelopes = nodeLiveProofsFor(self, lower(entry.author));
        sendNodeLiveFrame(sender, want, daemon);
        return true;
    }
    if (message.type == peeria::live::LiveWireType::Want) {
        cat::FeedEntry entry;
        peeria::live::LiveEffectiveState state;
        if (!load_event(entry, state)) {
            send_want_entry(sender);
            return true;
        }
        if (sender != lower(entry.author) &&
            !nodeLiveViewerAllowed(event_id, state, sender,
                                   message.proof_envelopes, now, error)) {
            peeria::live::LiveWireMessage deny;
            deny.type = peeria::live::LiveWireType::Deny;
            deny.event_id = event_id;
            deny.author = lower(entry.author);
            deny.reason = error.empty() ? "audience denied" : error;
            sendNodeLiveFrame(sender, deny, daemon);
            return true;
        }
        m_live_interested[event_id].insert(sender);
        uint64_t start = message.from_seq == 0 ? 1 : message.from_seq;
        uint32_t max_chunks = message.max_chunks == 0
                                  ? m_live_max_chunks_per_relay
                                  : message.max_chunks;
        max_chunks = std::max<uint32_t>(
            1, std::min<uint32_t>(
                   max_chunks,
                   std::max<uint32_t>(1, m_live_max_chunks_per_relay)));
        uint32_t sent = 0;
        while (sent < max_chunks) {
            std::string lerr;
            const std::vector<uint64_t> seqs =
                m_live_chunks.listChunkSeqs(event_id, lerr);
            if (std::find(seqs.begin(), seqs.end(), start) == seqs.end())
                break;
            peeria::live::LiveChunk chunk;
            if (!m_live_chunks.readChunk(event_id, start, chunk, error))
                break;
            sendNodeLiveChunk(sender, chunk, state.config.media, daemon);
            ++start;
            ++sent;
        }
        return true;
    }
    if (message.type == peeria::live::LiveWireType::Chunk) {
        if (!message.has_chunk)
            return true;
        const peeria::live::LiveChunk &chunk = message.chunk;
        if (lower(chunk.event_id) != event_id)
            return true;
        cat::FeedEntry entry;
        peeria::live::LiveEffectiveState state;
        if (!load_event(entry, state)) {
            send_want_entry(sender);
            return true;
        }
        if (lower(entry.author) != lower(chunk.author))
            return true;
        if (!peeria::live::verifyLiveChunk(chunk, now, 300, error))
            return true;
        if (lower(entry.author) != self) {
            if (!nodeLiveSeedingAllowed(event_id, entry.author))
                return true;
            if (!nodeLiveViewerAllowed(event_id, state, self, {}, now, error))
                return true;
        }
        if (!nodeLiveStorageAvailable(event_id, chunk.data.size()))
            return true;
        const uint64_t expected = m_live_chunks.chunkCount(event_id) + 1;
        if (chunk.seq > expected) {
            peeria::live::LiveWireMessage want;
            want.type = peeria::live::LiveWireType::Want;
            want.event_id = event_id;
            want.author = lower(entry.author);
            want.from_seq = expected;
            want.max_chunks = m_live_max_chunks_per_relay;
            want.proof_envelopes = nodeLiveProofsFor(self, lower(entry.author));
            sendNodeLiveFrame(sender, want, daemon);
            return true;
        }
        if (chunk.seq < expected)
            return true;
        std::string prev_hash = std::string(64, '0');
        if (expected > 1) {
            peeria::live::LiveChunk prev;
            if (!m_live_chunks.readChunk(event_id, expected - 1, prev, error))
                return true;
            prev_hash = prev.hash;
        }
        if (lower(chunk.prev_hash) != lower(prev_hash))
            return true;
        if (!m_live_chunks.writeChunk(chunk, error))
            return true;
        m_live_interested[event_id].insert(sender);
        publishStreamEvent("live", "{\"type\":\"live_chunk\",\"event_id\":" +
                                       quote(event_id) + ",\"seq\":" +
                                       std::to_string(chunk.seq) + "}");
        auto it = m_live_interested.find(event_id);
        if (it != m_live_interested.end()) {
            const auto peers = it->second;
            for (const std::string &peer : peers) {
                if (peer == sender || peer == lower(entry.author) ||
                    peer == self)
                    continue;
                sendNodeLiveChunk(peer, chunk, state.config.media, daemon);
            }
        }
        return true;
    }
    if (message.type == peeria::live::LiveWireType::Deny) {
        m_live_denied.insert(event_id);
        publishStreamEvent("live", "{\"type\":\"live_denied\",\"event_id\":" +
                                       quote(event_id) + "}");
        return true;
    }
    if (message.type == peeria::live::LiveWireType::Stop) {
        for (auto &kv : m_live_interested)
            kv.second.erase(sender);
        return true;
    }
    return true;
}

std::string Node::liveEventsJson(std::string &error)
{
    error.clear();
    if (!m_catalog) {
        error = "catalog store unavailable";
        return std::string();
    }
    std::vector<cat::FeedHead> heads;
    if (!m_catalog->listFeeds(1024, heads, error))
        return std::string();
    std::vector<std::string> authors;
    for (const auto &head : heads)
        authors.push_back(head.author);
    std::vector<cat::FeedEntry> entries;
    cat::FeedCursor next;
    if (!m_catalog->pageFeed(authors, 200, cat::FeedCursor(), entries, next,
                             error))
        return std::string();
    const std::string self = lower(identityPkHex());
    bool self_is_contact = false;
    (void)self_is_contact;
    std::ostringstream out;
    out << "{\"ok\":true,\"seed_settings\":" << liveSeedSettingsJson()
        << ",\"events\":[";
    bool first = true;
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    for (const cat::FeedEntry &entry : entries) {
        if (!(entry.kind == "post" || entry.kind == "repost" ||
              entry.kind.empty()))
            continue;
        peeria::live::LiveConfig config;
        bool configured = false;
        std::string lerr;
        if (!peeria::live::parseLiveConfigExtra(entry.extra, config, configured,
                                                lerr) ||
            !configured)
            continue;
        peeria::live::LiveStateRecord record;
        bool found = false;
        if (!m_catalog->getLiveStateRecord(entry.id, record, found, lerr))
            continue;
        std::vector<peeria::live::LiveStateRecord> records;
        if (found)
            records.push_back(record);
        const peeria::live::LiveEffectiveState state =
            peeria::live::mergeLiveState(entry.id, entry.author, config,
                                         records);
        const bool is_self = lower(entry.author) == self;
        bool allowed = true;
        if (!is_self) {
            std::string aerr;
            allowed = nodeLiveViewerAllowed(entry.id, state, self, {}, now,
                                            aerr);
        }
        if (!first)
            out << ",";
        first = false;
        out << liveEventObjectJson(entry, state,
                                   m_live_chunks.chunkCount(entry.id),
                                   m_live_chunks.totalBytes(entry.id), is_self,
                                   allowed);
    }
    out << "]}\n";
    return out.str();
}

bool Node::liveEventJson(const std::string &event_id_in,
                         std::string &response_json, std::string &error)
{
    error.clear();
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    const std::string event_id = lower(event_id_in);
    if (!cat::isHex(event_id, 64)) {
        error = "live event id must be 64 hex";
        return false;
    }
    cat::FeedEntry entry;
    if (!m_catalog->getEntryById(event_id, entry, error))
        return false;
    peeria::live::LiveConfig config;
    bool configured = false;
    if (!peeria::live::parseLiveConfigExtra(entry.extra, config, configured,
                                            error))
        return false;
    if (!configured) {
        error = "event is not a live announcement";
        return false;
    }
    peeria::live::LiveStateRecord record;
    bool found = false;
    if (!m_catalog->getLiveStateRecord(event_id, record, found, error))
        return false;
    std::vector<peeria::live::LiveStateRecord> records;
    if (found)
        records.push_back(record);
    const peeria::live::LiveEffectiveState state =
        peeria::live::mergeLiveState(event_id, entry.author, config, records);
    const std::string self = lower(identityPkHex());
    const bool is_self = lower(entry.author) == self;
    bool allowed = true;
    if (!is_self) {
        std::string aerr;
        allowed = nodeLiveViewerAllowed(event_id, state, self, {},
                                        static_cast<uint64_t>(std::time(nullptr)),
                                        aerr);
    }
    std::ostringstream out;
    out << "{\"ok\":true,\"event\":"
        << liveEventObjectJson(entry, state,
                               m_live_chunks.chunkCount(event_id),
                               m_live_chunks.totalBytes(event_id), is_self,
                               allowed)
        << "}\n";
    response_json = out.str();
    return true;
}
