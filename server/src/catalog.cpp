#include "node.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <ctime>
#include <sstream>

#include "json.h"
#include "media.h"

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

bool parsePkHex(const std::string &hex, uint8_t pk[32])
{
    return cat::fromHex(hex, pk, 32);
}

bool sendCatalogFrame(p2pp_daemon_t *d, const uint8_t recipient_pk[32],
                      const cat::CatalogSyncMessage &message,
                      std::string &error)
{
    if (!d || !recipient_pk) {
        error = "daemon unavailable";
        return false;
    }
    std::string wire;
    if (!cat::encodeCatalogSyncMessage(message, wire, error))
        return false;
    return p2pp_send_catalog_message(d, recipient_pk, wire.data(), wire.size()) == 0;
}

std::string trimTrailingNewline(std::string text)
{
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r'))
        text.pop_back();
    return text;
}

} // namespace

void Node::sendCatalogHello(p2pp_daemon_t *d, const uint8_t pk[32])
{
    if (!d || !pk || !m_catalog_sync)
        return;
    std::lock_guard<std::mutex> lock(m_catalog_mutex);
    cat::CatalogSyncMessage hello;
    std::string error;
    if (!m_catalog_sync->makeHello(hello, error)) {
        P2PP_WARN("catalog hello build failed: %s", error.c_str());
        return;
    }
    if (!sendCatalogFrame(d, pk, hello, error))
        P2PP_DEBUG("catalog hello not delivered: %s", error.c_str());
}

void Node::handleCatalogMessage(const std::string &sender_pk_hex,
                                const std::string &raw)
{
    uint8_t sender_pk[32];
    if (!parsePkHex(sender_pk_hex, sender_pk))
        return;
    cat::CatalogSyncMessage incoming;
    std::string error;
    if (!cat::decodeCatalogSyncMessage(raw, incoming, error)) {
        P2PP_WARN("rejecting malformed catalog frame from %s: %s",
                  sender_pk_hex.substr(0, 12).c_str(), error.c_str());
        return;
    }
    std::lock_guard<std::mutex> lock(m_catalog_mutex);
    if (!m_catalog_sync || !m_daemon)
        return;
    std::vector<cat::CatalogSyncMessage> replies;
    if (!m_catalog_sync->handleMessage(incoming, static_cast<uint64_t>(std::time(nullptr)),
                                       replies, error)) {
        P2PP_WARN("catalog sync handling failed for %s: %s",
                  sender_pk_hex.substr(0, 12).c_str(), error.c_str());
        return;
    }
    for (const cat::CatalogSyncMessage &reply : replies) {
        if (!sendCatalogFrame(m_daemon, sender_pk, reply, error))
            P2PP_DEBUG("catalog reply not delivered: %s", error.c_str());
    }
}

bool Node::requestCatalogCollectionMessage(const std::string &peer_pk_hex,
                                           const std::string &collection_id,
                                           bool blocks_only)
{
    uint8_t pk[32];
    if (!cat::fromHex(peer_pk_hex, pk, 32) ||
        !cat::isHex(collection_id, 64) || !m_catalog_sync)
        return false;
    cat::CatalogSyncMessage msg;
    msg.type = blocks_only ? cat::CatalogSyncType::WantCollectionBlocks
                           : cat::CatalogSyncType::WantCollections;
    msg.ids.push_back(collection_id);
    std::string wire;
    std::string err;
    if (!cat::encodeCatalogSyncMessage(msg, wire, err))
        return false;
    bool sent = false;
    callSync([&](p2pp_daemon_t *d) {
        sent = p2pp_send_catalog_message(d, pk, wire.data(), wire.size()) == 0;
    }, 10000);
    return sent;
}

bool Node::publishCatalogPost(
    const std::string &text,
    const std::vector<cat::FeedMediaRef> &media,
    const std::string &repost_of,
    std::string &response_json, std::string &error)
{
    return publishCatalogEntry("post", text, media, repost_of, "", response_json,
                               error);
}

bool Node::publishCatalogReaction(const std::string &post_id,
                                  const std::string &reaction, bool remove,
                                  std::string &response_json,
                                  std::string &error)
{
    std::string pid = lower(post_id);
    if (!cat::isHex(pid, 64)) {
        error = "post_id must be 64 hexadecimal characters";
        return false;
    }
    if (reaction.empty() || reaction.size() > 64) {
        error = "reaction is required";
        return false;
    }
    std::string extra = "{\"post_id\":" + quote(pid) +
                        ",\"reaction\":" + quote(reaction) +
                        ",\"remove\":" + (remove ? "true" : "false") + "}";
    return publishCatalogEntry("reaction", "", {}, "", extra, response_json,
                               error);
}

bool Node::publishCatalogProfile(const std::string &name,
                                 std::string &response_json,
                                 std::string &error)
{
    if (name.empty() || name.size() > 128) {
        error = "profile name is required (max 128 bytes)";
        return false;
    }
    std::string extra = "{\"name\":" + quote(name) + "}";
    return publishCatalogEntry("profile", "", {}, "", extra, response_json,
                               error);
}

bool Node::publishCatalogEntry(
    const std::string &kind, const std::string &text,
    const std::vector<cat::FeedMediaRef> &media,
    const std::string &repost_of, const std::string &extra,
    std::string &response_json, std::string &error)
{
    if (!m_catalog || !m_catalog_sync) {
        error = "catalog store unavailable";
        return false;
    }
    std::lock_guard<std::mutex> publish_lock(m_catalog_publish_mutex);
    const std::string author = m_identity_pk_hex;
    if (!cat::isHex(author, 64) || !cat::isHex(m_root_pk_hex, 64) ||
        !cat::isHex(m_device_pk_hex, 64) || m_device_cert_token.empty()) {
        error = "identity/device certificate is not ready";
        return false;
    }
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    uint64_t seq = 0;
    if (!m_catalog->allocateSeq(author, seq, error))
        return false;

    cat::FeedEntry entry;
    entry.kind = kind;
    entry.author = author;
    entry.seq = seq;
    entry.ts = now;
    entry.text = text;
    entry.media = media;
    entry.repost_of = repost_of;
    entry.extra = extra;
    entry.auth.root_pk = m_root_pk_hex;
    entry.auth.device_pk = m_device_pk_hex;
    entry.auth.device_cert = m_device_cert_token;
    entry.auth.root_chain = m_root_chain_tokens;

    std::string signing_bytes;
    if (!cat::prepareFeedEntry(entry, signing_bytes, error))
        return false;
    bool signed_ok = false;
    bool synced = callSync([&](p2pp_daemon_t *d) {
        uint8_t sig[64] = {0};
        if (p2pp_daemon_sign(
                d, reinterpret_cast<const unsigned char *>(signing_bytes.data()),
                signing_bytes.size(), sig) == 0) {
            entry.auth.sig = cat::toHex(sig, sizeof(sig));
            signed_ok = true;
        }
    }, 10000);
    if (!synced || !signed_ok) {
        error = "daemon signing unavailable";
        return false;
    }
    const std::string entry_raw = cat::buildFeedEntryJson(entry);
    if (!m_catalog->addPendingEntry(entry, entry_raw, now, error))
        return false;

    std::ostringstream out;
    out << "{\"ok\":true,\"id\":" << quote(entry.id)
        << ",\"seq\":" << entry.seq
        << ",\"kind\":" << quote(entry.kind)
        << ",\"pending\":true"
        << ",\"entry\":" << trimTrailingNewline(entry_raw) << "}\n";
    response_json = out.str();
    addActivity("catalog", "Queued catalog " + kind + " " +
                               entry.id.substr(0, 12));
    return true;
}

void Node::flushPendingCatalog()
{
    if (!m_catalog || !m_catalog_sync || !m_running.load() || m_finished.load())
        return;
    const std::string author = m_identity_pk_hex;
    if (!cat::isHex(author, 64) || !cat::isHex(m_root_pk_hex, 64) ||
        !cat::isHex(m_device_pk_hex, 64) || m_device_cert_token.empty())
        return;
    std::lock_guard<std::mutex> publish_lock(m_catalog_publish_mutex);
    std::vector<cat::PendingEntry> pending;
    std::string error;
    if (!m_catalog->listPendingEntries(author, pending, error) ||
        pending.empty())
        return;
    {
        cat::FeedHead initial_head;
        if (!m_catalog->head(author, initial_head, error))
            return;
        if (pending.front().entry.seq <= initial_head.head_seq) {
            if (!m_catalog->removePendingEntriesThrough(
                    author, initial_head.head_seq, error))
                return;
            if (!m_catalog->listPendingEntries(author, pending, error) ||
                pending.empty())
                return;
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
        cat::FeedHead head;
        if (!m_catalog->head(author, head, error))
            return;
        const std::string prev_hash =
            head.head_seq == 0 ? cat::genesisFeedHash() : head.head_segment;
        const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
        cat::FeedEntry first_entry;
        if (!parseFeedEntryJson(raws.front(), first_entry, error))
            return;
        cat::FeedSegment segment;
        std::string signing_bytes;
        cat::AuthFields auth;
        auth.root_pk = m_root_pk_hex;
        auth.device_pk = m_device_pk_hex;
        auth.device_cert = m_device_cert_token;
        auth.root_chain = m_root_chain_tokens;
        if (!cat::prepareFeedSegment(author, raws, prev_hash, now, auth, now,
                                     segment, signing_bytes, error)) {
            P2PP_WARN("catalog flush: prepare segment failed: %s", error.c_str());
            return;
        }
        bool signed_ok = false;
        bool synced = callSync([&](p2pp_daemon_t *d) {
            uint8_t sig[64] = {0};
            if (p2pp_daemon_sign(
                    d, reinterpret_cast<const unsigned char *>(signing_bytes.data()),
                    signing_bytes.size(), sig) == 0) {
                segment.auth.sig = cat::toHex(sig, sizeof(sig));
                signed_ok = true;
            }
        }, 10000);
        if (!synced || !signed_ok) {
            P2PP_WARN("catalog flush: daemon signing unavailable");
            return;
        }
        if (!m_catalog->addSegment(segment, now, error)) {
            P2PP_WARN("catalog flush: add segment failed: %s", error.c_str());
            return;
        }
        if (!m_catalog->removePendingEntriesThrough(author, segment.last_seq,
                                                    error)) {
            P2PP_WARN("catalog flush: pending cleanup failed: %s", error.c_str());
            return;
        }
        cat::FeedHead new_head;
        if (!m_catalog->head(author, new_head, error))
            return;
        const cat::CatalogSyncMessage update =
            cat::CatalogSyncSession::makeHeadUpdate(new_head);
        std::string update_wire;
        std::string encode_error;
        if (cat::encodeCatalogSyncMessage(update, update_wire, encode_error)) {
            callSync([&](p2pp_daemon_t *d) {
                p2pp_contact_t contacts[128];
                int count = 0;
                if (p2pp_daemon_list_contacts(d, contacts, 128, &count) == 0) {
                    for (int i = 0; i < count; ++i) {
                        p2pp_send_catalog_message(d, contacts[i].pk,
                                                  update_wire.data(),
                                                  update_wire.size());
                    }
                }
                uint8_t self_pk[32];
                if (cat::fromHex(author, self_pk, 32))
                    p2pp_send_catalog_message(d, self_pk, update_wire.data(),
                                              update_wire.size());
            }, 10000);
        }
        if (segment.last_seq == pending.back().entry.seq)
            break;
    }
}

bool Node::publishCatalogCollectionsFromFolder(
    const std::string &folder, bool recursive, const std::string &title,
    size_t max_files, uint64_t max_bytes, std::string &response_json,
    std::string &error)
{
    error.clear();
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    if (max_files == 0)
        max_files = 64;
    if (max_files > 256)
        max_files = 256;
    if (max_bytes == 0)
        max_bytes = 1024ULL * 1024ULL * 1024ULL;
    std::error_code ec;
    const std::filesystem::path root =
        std::filesystem::weakly_canonical(folder, ec);
    if (ec || !std::filesystem::is_directory(root, ec) || ec) {
        error = "folder does not exist or is not a directory";
        return false;
    }
    const std::filesystem::path data_root =
        std::filesystem::weakly_canonical(m_cfg.data_dir, ec);
    struct Found {
        std::string rel;
        std::string path;
        uint64_t size = 0;
    };
    std::vector<Found> found;
    auto consider = [&](const std::filesystem::directory_entry &entry) {
        std::error_code sec;
        if (!entry.is_regular_file(sec) || sec)
            return;
        const std::filesystem::path p =
            std::filesystem::weakly_canonical(entry.path(), sec);
        if (sec)
            return;
        if (!data_root.empty()) {
            auto it = data_root.begin();
            auto pit = p.begin();
            bool inside = true;
            for (; it != data_root.end(); ++it, ++pit) {
                if (it->empty())
                    continue;
                if (pit == p.end() || *pit != *it) {
                    inside = false;
                    break;
                }
            }
            if (inside)
                return;
        }
        std::filesystem::path rel = std::filesystem::relative(p, root, sec);
        if (sec || rel.empty())
            return;
        const std::string rel_str = rel.generic_string();
        if (rel_str.empty() || rel_str[0] == '/' ||
            rel_str.find('\\') != std::string::npos)
            return;
        size_t start = 0;
        while (start <= rel_str.size()) {
            size_t slash = rel_str.find('/', start);
            const std::string part = rel_str.substr(
                start, slash == std::string::npos ? std::string::npos : slash - start);
            if (part.empty() || part[0] == '.')
                return;
            if (slash == std::string::npos)
                break;
            start = slash + 1;
        }
        const uint64_t size =
            static_cast<uint64_t>(std::filesystem::file_size(p, sec));
        if (sec || size == 0)
            return;
        Found f;
        f.rel = rel_str;
        f.path = p.string();
        f.size = size;
        found.push_back(std::move(f));
    };
    if (recursive) {
        for (std::filesystem::recursive_directory_iterator it(root, ec), end;
             !ec && it != end; it.increment(ec))
            consider(*it);
    } else {
        for (std::filesystem::directory_iterator it(root, ec), end;
             !ec && it != end; it.increment(ec))
            consider(*it);
    }
    if (ec) {
        error = "folder scan failed: " + ec.message();
        return false;
    }
    if (found.empty()) {
        error = "folder has no shareable non-empty files";
        return false;
    }
    std::sort(found.begin(), found.end(),
              [](const Found &a, const Found &b) { return a.rel < b.rel; });
    const std::string base_title = title.empty()
        ? root.filename().string()
        : title;
    std::vector<std::vector<Found>> batches;
    std::vector<Found> current;
    uint64_t current_bytes = 0;
    for (const Found &f : found) {
        if (!current.empty() &&
            (current.size() >= max_files ||
             current_bytes + f.size > max_bytes)) {
            batches.push_back(current);
            current.clear();
            current_bytes = 0;
        }
        current.push_back(f);
        current_bytes += f.size;
    }
    if (!current.empty())
        batches.push_back(current);

    std::ostringstream out;
    out << "{\"ok\":true,\"folder\":" << quote(root.string())
        << ",\"collections\":[";
    uint64_t total_files = 0;
    uint64_t total_bytes = 0;
    bool first_batch = true;
    for (size_t i = 0; i < batches.size(); ++i) {
        std::vector<cat::ContentFileSource> sources;
        for (const Found &f : batches[i]) {
            const size_t slash = f.rel.rfind('/');
            const std::string name =
                slash == std::string::npos ? f.rel : f.rel.substr(slash + 1);
            sources.push_back({f.rel, f.path, mediaMime(name), mediaKind(name)});
            total_bytes += f.size;
        }
        total_files += batches[i].size();
        const std::string btitle = batches.size() > 1
            ? base_title + " (" + std::to_string(i + 1) + "/" +
                  std::to_string(batches.size()) + ")"
            : base_title;
        std::string one_response;
        if (!publishCatalogCollectionLocal(btitle, sources, one_response,
                                           error))
            return false;
        peeria::json::Value parsed;
        if (!peeria::json::parse(one_response, parsed) || !parsed.isObject()) {
            error = "internal collection response parse error";
            return false;
        }
        if (!first_batch) out << ",";
        first_batch = false;
        out << "{\"id\":" << quote(parsed.getString("id", ""))
            << ",\"infohash\":" << quote(parsed.getString("infohash", ""))
            << ",\"files\":" << parsed.getInt("files", 0)
            << ",\"blocks\":" << parsed.getInt("block_count", 0) << "}";
    }
    out << "],\"total_files\":" << total_files
        << ",\"total_bytes\":" << total_bytes << "}\n";
    response_json = out.str();
    return true;
}

bool Node::importCatalogCollectionRaw(const std::string &raw,
                                      std::string &response_json,
                                      std::string &error)
{
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    cat::CollectionManifest manifest;
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    std::lock_guard<std::mutex> lock(m_catalog_mutex);
    if (!m_catalog->importCollectionRaw(raw, now, &manifest, error))
        return false;
    response_json = "{\"ok\":true,\"id\":" + quote(manifest.id) +
                    ",\"infohash\":" + quote(manifest.infohash) +
                    ",\"files\":" + std::to_string(manifest.files.size()) + "}\n";
    addActivity("catalog", "Stored collection " + manifest.id.substr(0, 12));
    return true;
}

bool Node::publishCatalogCollectionLocal(
    const std::string &title,
    const std::vector<cat::ContentFileSource> &sources,
    std::string &response_json, std::string &error)
{
    if (!m_catalog || !m_catalog_sync) {
        error = "catalog store unavailable";
        return false;
    }
    std::lock_guard<std::mutex> publish_lock(m_catalog_publish_mutex);
    const std::string author = m_identity_pk_hex;
    if (!cat::isHex(author, 64) || !cat::isHex(m_root_pk_hex, 64) ||
        !cat::isHex(m_device_pk_hex, 64) || m_device_cert_token.empty()) {
        error = "identity/device certificate is not ready";
        return false;
    }
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    cat::CollectionContent content;
    content.manifest.author = author;
    content.manifest.ts = now;
    content.manifest.title = title;
    content.manifest.auth.root_pk = m_root_pk_hex;
    content.manifest.auth.device_pk = m_device_pk_hex;
    content.manifest.auth.device_cert = m_device_cert_token;
    content.manifest.auth.root_chain = m_root_chain_tokens;
    if (!cat::buildCollectionContent(content, sources, 0, error))
        return false;
    std::string signing_bytes;
    if (!cat::prepareCollectionManifest(content.manifest, signing_bytes, error))
        return false;
    bool signed_ok = false;
    bool synced = callSync([&](p2pp_daemon_t *d) {
        uint8_t sig[64] = {0};
        if (p2pp_daemon_sign(
                d, reinterpret_cast<const unsigned char *>(signing_bytes.data()),
                signing_bytes.size(), sig) == 0) {
            content.manifest.auth.sig = cat::toHex(sig, sizeof(sig));
            signed_ok = true;
        }
    }, 10000);
    if (!synced || !signed_ok) {
        error = "daemon signing unavailable";
        return false;
    }
    if (!cat::verifyCollectionManifest(content.manifest, now, 300, "post",
                                       error))
        return false;
    if (!m_catalog->addCollection(content.manifest, now, error))
        return false;
    const std::string blocks_raw = cat::buildCollectionBlockHashesJson(content);
    if (!m_catalog->setCollectionBlockHashes(content.manifest.id, blocks_raw,
                                             now, error))
        return false;
    std::map<std::string, std::string> source_map;
    for (const cat::ContentFileSource &src : sources)
        source_map[src.path] = src.source_path;
    if (!m_catalog->setCollectionSources(content.manifest.id, source_map,
                                        error))
        return false;
    for (uint64_t block = 0; block < content.block_hashes.size(); ++block) {
        if (!m_catalog->markBlockPresent(content.manifest.id, block, error))
            return false;
    }
    /* Announce newly authored content blocks to connected contacts. */
    {
        std::vector<uint64_t> all_blocks(content.block_hashes.size());
        for (size_t i = 0; i < all_blocks.size(); ++i)
            all_blocks[i] = i;
        cat::ContentMessage have;
        have.type = cat::ContentMessageType::HaveBlocks;
        have.collection = content.manifest.id;
        have.ranges = cat::compressBlockRanges(all_blocks);
        std::string have_wire;
        std::string enc_error;
        if (cat::encodeContentMessage(have, have_wire, enc_error)) {
            callSync([&](p2pp_daemon_t *d) {
                p2pp_contact_t contacts[128];
                int count = 0;
                if (p2pp_daemon_list_contacts(d, contacts, 128, &count) == 0) {
                    for (int i = 0; i < count; ++i)
                        p2pp_send_content_message(d, contacts[i].pk,
                                                  have_wire.data(),
                                                  have_wire.size());
                }
            }, 10000);
        }
    }
    std::ostringstream out;
    out << "{\"ok\":true,\"id\":" << quote(content.manifest.id)
        << ",\"infohash\":" << quote(content.manifest.infohash)
        << ",\"block_size\":" << content.manifest.block_size
        << ",\"block_count\":" << content.block_hashes.size()
        << ",\"files\":" << content.manifest.files.size()
        << ",\"manifest\":"
        << trimTrailingNewline(cat::buildCollectionJson(content.manifest))
        << "}\n";
    response_json = out.str();
    addActivity("catalog", "Created collection " +
                               content.manifest.id.substr(0, 12));
    return true;
}

bool Node::catalogFeedJson(size_t limit, uint64_t before_ts,
                           const std::string &before_id,
                           const std::vector<std::string> &authors,
                           std::string &response_json, std::string &error)
{
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    if (limit == 0)
        limit = 50;
    if (limit > 200)
        limit = 200;
    std::vector<cat::FeedHead> heads;
    if (!m_catalog->listFeeds(1024, heads, error))
        return false;
    std::vector<std::string> query_authors;
    if (authors.empty()) {
        for (const cat::FeedHead &h : heads)
            query_authors.push_back(h.author);
    } else {
        for (const std::string &a : authors) {
            const std::string low = lower(a);
            if (cat::isHex(low, 64))
                query_authors.push_back(low);
        }
    }
    cat::FeedCursor before;
    if (!before_id.empty()) {
        before.valid = true;
        before.ts = before_ts;
        before.id = before_id;
    }
    std::vector<cat::FeedEntry> entries;
    cat::FeedCursor next;
    if (!m_catalog->pageFeed(query_authors, limit, before, entries, next, error))
        return false;
    std::ostringstream out;
    out << "{\"ok\":true,\"entries\":[";
    bool first = true;
    for (const cat::FeedEntry &e : entries) {
        if (!first) out << ",";
        first = false;
        out << trimTrailingNewline(cat::buildFeedEntryJson(e));
    }
    out << "],\"next\":";
    if (next.valid) {
        out << "{\"ts\":" << next.ts << ",\"id\":" << quote(next.id) << "}";
    } else {
        out << "null";
    }
    out << ",\"heads\":[";
    first = true;
    for (const cat::FeedHead &h : heads) {
        if (!first) out << ",";
        first = false;
        out << "{\"author\":" << quote(h.author)
            << ",\"head_seq\":" << h.head_seq
            << ",\"head_segment\":" << quote(h.head_segment) << "}";
    }
    out << "]}\n";
    response_json = out.str();
    return true;
}

bool Node::catalogCollectionsJson(size_t limit, std::string &response_json,
                                  std::string &error)
{
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    if (limit == 0)
        limit = 100;
    if (limit > 500)
        limit = 500;
    std::vector<cat::CollectionMeta> metas;
    if (!m_catalog->listAllCollections(limit, metas, error))
        return false;
    std::ostringstream out;
    out << "{\"ok\":true,\"collections\":[";
    bool first = true;
    for (const cat::CollectionMeta &meta : metas) {
        bool blocks_known = false;
        uint64_t blocks_present = 0;
        bool pinned = false;
        std::string ierr;
        m_catalog->hasCollectionBlockHashes(meta.id, blocks_known, ierr);
        m_catalog->countPresentBlocks(meta.id, blocks_present, ierr);
        m_catalog->isCollectionPinned(meta.id, pinned, ierr);
        const uint64_t block_count = meta.block_size > 0
            ? (meta.total_size + meta.block_size - 1) / meta.block_size
            : 0;
        if (!first)
            out << ",";
        first = false;
        out << "{\"id\":" << quote(meta.id)
            << ",\"author\":" << quote(meta.author)
            << ",\"title\":" << quote(meta.title)
            << ",\"ts\":" << meta.ts
            << ",\"total_size\":" << meta.total_size
            << ",\"file_count\":" << meta.file_count
            << ",\"block_size\":" << meta.block_size
            << ",\"blocks_known\":" << (blocks_known ? "true" : "false")
            << ",\"block_count\":" << block_count
            << ",\"blocks_present\":" << blocks_present
            << ",\"complete\":"
            << (block_count > 0 && blocks_present >= block_count ? "true"
                                                                  : "false")
            << ",\"pinned\":" << (pinned ? "true" : "false")
            << "}";
    }
    out << "]}\n";
    response_json = out.str();
    return true;
}

bool Node::catalogCollectionJson(const std::string &id,
                                 std::string &response_json,
                                 std::string &error)
{
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    std::string raw;
    if (!m_catalog->getCollectionRaw(id, raw, error))
        return false;
    cat::CollectionManifest manifest;
    if (!cat::parseCollectionJson(raw, manifest, error))
        return false;
    bool blocks_known = false;
    if (!m_catalog->hasCollectionBlockHashes(id, blocks_known, error))
        return false;
    uint64_t blocks_present = 0;
    if (!m_catalog->countPresentBlocks(id, blocks_present, error))
        return false;
    const uint64_t block_count = manifest.block_size > 0
        ? (manifest.total_size + manifest.block_size - 1) / manifest.block_size
        : 0;
    response_json = "{\"ok\":true,\"collection\":" +
                    trimTrailingNewline(raw) +
                    ",\"blocks_known\":" +
                    (blocks_known ? "true" : "false") +
                    ",\"block_count\":" + std::to_string(block_count) +
                    ",\"blocks_present\":" +
                    std::to_string(blocks_present) + "}\n";
    return true;
}
