#include "node.h"

#include <algorithm>
#include <chrono>
#include <array>
#include <cstring>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <map>
#include <new>
#include <set>
#include <sstream>
#include <vector>

#include "json.h"

extern "C" {
#include "p2pp/log.h"
#include "p2pp/net_addr.h"
}

namespace cat = peeria::catalog;
using peeria::json::quote;

namespace {

constexpr size_t kMaxPendingBlocksTotal = 4096;

std::string blockKey(const std::string &collection, uint64_t block)
{
    return collection + ":" + std::to_string(block);
}

bool loadCollectionContent(peeria::catalog::CatalogStore &store,
                           const std::string &id,
                           cat::CollectionManifest &manifest,
                           cat::CollectionContent &content,
                           std::string &error)
{
    if (!store.getCollection(id, manifest, error))
        return false;
    std::vector<std::string> hashes;
    if (!store.getCollectionBlockHashes(id, hashes, error))
        return false;
    content.manifest = manifest;
    content.block_hashes = std::move(hashes);
    return cat::verifyCollectionContent(content, error);
}

bool collectionActualPaths(peeria::catalog::CatalogStore &store,
                           const std::string &id,
                           const cat::CollectionManifest &manifest,
                           const std::string &data_dir,
                           std::map<std::string, std::string> &paths,
                           bool &using_local_sources, std::string &error)
{
    paths.clear();
    using_local_sources = false;
    std::map<std::string, std::string> sources;
    if (!store.getCollectionSources(id, sources, error))
        return false;
    if (!sources.empty()) {
        if (sources.size() != manifest.files.size()) {
            error = "collection source map is incomplete";
            return false;
        }
        for (const cat::CollectionFile &f : manifest.files) {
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
        (std::filesystem::path(data_dir) / "collections" / id).string();
    for (const cat::CollectionFile &f : manifest.files)
        paths[f.path] = (std::filesystem::path(root) / f.path).string();
    return true;
}

bool collectionPresentBytes(peeria::catalog::CatalogStore &store,
                            const std::string &id, uint64_t &bytes,
                            std::string &error)
{
    bytes = 0;
    cat::CollectionManifest manifest;
    if (!store.getCollection(id, manifest, error))
        return false;
    if (manifest.block_size == 0 || manifest.total_size == 0) {
        error = "invalid collection layout";
        return false;
    }
    std::vector<uint64_t> blocks;
    if (!store.listPresentBlocks(id, blocks, error))
        return false;
    const uint64_t block_count =
        (manifest.total_size + manifest.block_size - 1) / manifest.block_size;
    for (uint64_t block : blocks) {
        if (block >= block_count)
            continue;
        const uint64_t start = block * manifest.block_size;
        const uint64_t len = std::min<uint64_t>(
            manifest.block_size, manifest.total_size - start);
        bytes += len;
    }
    return true;
}

void sendHaveBlocksToContacts(p2pp_daemon_t *d,
                              const std::string &collection,
                              const std::vector<std::pair<uint64_t, uint64_t>> &ranges,
                              const std::string &exclude_pk_hex = "")
{
    if (!d || ranges.empty())
        return;
    cat::ContentMessage msg;
    msg.type = cat::ContentMessageType::HaveBlocks;
    msg.collection = collection;
    msg.ranges = ranges;
    std::string wire;
    std::string error;
    if (!cat::encodeContentMessage(msg, wire, error))
        return;
    p2pp_contact_t contacts[128];
    int count = 0;
    if (p2pp_daemon_list_contacts(d, contacts, 128, &count) != 0)
        return;
    for (int i = 0; i < count; ++i) {
        const std::string pk_hex = cat::toHex(contacts[i].pk, 32);
        if (!exclude_pk_hex.empty() && pk_hex == exclude_pk_hex)
            continue;
        p2pp_send_content_message(d, contacts[i].pk, wire.data(), wire.size());
    }
}

} // namespace

void Node::handleContentMessage(const std::string &sender_pk_hex,
                                const std::string &raw)
{
    uint8_t sender_pk[32];
    if (!cat::fromHex(sender_pk_hex, sender_pk, 32) || !m_daemon ||
        !m_catalog || raw.empty())
        return;
    cat::ContentMessage msg;
    std::string error;
    if (!cat::decodeContentMessage(raw, msg, error)) {
        P2PP_WARN("rejecting malformed content frame from %s: %s",
                  sender_pk_hex.substr(0, 12).c_str(), error.c_str());
        return;
    }
    if (msg.type == cat::ContentMessageType::WantBlock) {
        cat::CollectionManifest manifest;
        cat::CollectionContent content;
        std::string load_error;
        cat::ContentMessage unavailable;
        unavailable.type = cat::ContentMessageType::BlockUnavailable;
        unavailable.collection = msg.collection;
        unavailable.block = msg.block;
        auto send_unavailable = [&]() {
            std::string wire;
            std::string enc_error;
            if (cat::encodeContentMessage(unavailable, wire, enc_error))
                p2pp_send_content_message(m_daemon, sender_pk, wire.data(),
                                          wire.size());
        };
        if (!loadCollectionContent(*m_catalog, msg.collection, manifest,
                                   content, load_error)) {
            P2PP_DEBUG("content: want_block unavailable (%s): %s",
                       msg.collection.substr(0, 12).c_str(),
                       load_error.c_str());
            send_unavailable();
            return;
        }
        std::map<std::string, std::string> paths;
        bool local_sources = false;
        if (!collectionActualPaths(*m_catalog, msg.collection, manifest,
                                   m_cfg.data_dir, paths, local_sources,
                                   load_error)) {
            send_unavailable();
            return;
        }
        std::vector<uint8_t> block_data;
        if (!cat::readCollectionBlock(manifest, paths, msg.block, block_data,
                                      load_error)) {
            P2PP_DEBUG("content: block read failed (%s): %s",
                       msg.collection.substr(0, 12).c_str(),
                       load_error.c_str());
            send_unavailable();
            return;
        }
        if (!cat::verifyCollectionBlock(content, msg.block, block_data.data(),
                                        block_data.size(), load_error)) {
            P2PP_WARN("content: refusing to serve invalid block %s:%llu: %s",
                      msg.collection.substr(0, 12).c_str(),
                      static_cast<unsigned long long>(msg.block),
                      load_error.c_str());
            send_unavailable();
            return;
        }
        size_t offset = 0;
        while (offset < block_data.size()) {
            const size_t chunk_len =
                std::min(cat::kContentChunkSize, block_data.size() - offset);
            cat::ContentMessage chunk;
            chunk.type = cat::ContentMessageType::BlockChunk;
            chunk.collection = msg.collection;
            chunk.block = msg.block;
            chunk.offset = offset;
            chunk.total_len = block_data.size();
            chunk.data.assign(
                reinterpret_cast<const char *>(block_data.data() + offset),
                chunk_len);
            std::string wire;
            if (!cat::encodeContentMessage(chunk, wire, error)) {
                P2PP_WARN("content: encode chunk failed: %s", error.c_str());
                return;
            }
            if (p2pp_send_content_message(m_daemon, sender_pk, wire.data(),
                                          wire.size()) != 0) {
                P2PP_DEBUG("content: chunk delivery failed");
                return;
            }
            offset += chunk_len;
        }
        m_content_blocks_served.fetch_add(1);
        return;
    }

    if (msg.type == cat::ContentMessageType::BlockUnavailable) {
        const std::string key = blockKey(msg.collection, msg.block);
        P2PP_DEBUG("content: provider unavailable for %s:%llu, retrying",
                   msg.collection.substr(0, 12).c_str(),
                   static_cast<unsigned long long>(msg.block));
        retryContentBlockOnDaemon(m_daemon, key, sender_pk_hex);
        return;
    }

    if (msg.type == cat::ContentMessageType::DropBlocks) {
        std::vector<std::string> retry_keys;
        {
            std::lock_guard<std::mutex> lock(m_content_mutex);
            auto cit = m_content_providers.find(msg.collection);
            if (cit != m_content_providers.end()) {
                auto hit = cit->second.find(sender_pk_hex);
                if (hit != cit->second.end()) {
                    hit->second.ranges = cat::subtractBlockRanges(
                        hit->second.ranges, msg.ranges);
                    if (hit->second.ranges.empty())
                        cit->second.erase(hit);
                }
                if (cit->second.empty())
                    m_content_providers.erase(cit);
            }
            for (const auto &kv : m_pending_blocks) {
                if (kv.second.collection != msg.collection)
                    continue;
                if (!cat::contentRangesContain(msg.ranges, kv.second.block))
                    continue;
                if (!kv.second.provider_pk.empty() &&
                    kv.second.provider_pk == sender_pk_hex)
                    retry_keys.push_back(kv.first);
            }
        }
        for (const std::string &key : retry_keys)
            retryContentBlockOnDaemon(m_daemon, key, sender_pk_hex);
        return;
    }

    if (msg.type == cat::ContentMessageType::HaveBlocks) {
        const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
        const std::string endpoint = [&]() {
            uint8_t pk[32];
            if (!cat::fromHex(sender_pk_hex, pk, 32))
                return std::string();
            char host[64] = {0};
            uint16_t port = 0;
            if (p2pp_daemon_get_peer_endpoint(m_daemon, pk, host, sizeof(host),
                                              &port) != 0 ||
                port == 0)
                return std::string();
            char formatted[160];
            if (p2pp_format_host_port(host, port, formatted,
                                      sizeof(formatted)) != 0)
                return std::string();
            return std::string(formatted);
        }();
        {
            std::lock_guard<std::mutex> lock(m_content_mutex);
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
        cat::ContentMessage fwd;
        fwd.type = cat::ContentMessageType::Providers;
        fwd.collection = msg.collection;
        cat::ContentProvider provider;
        provider.pk = sender_pk_hex;
        provider.endpoint = endpoint;
        provider.ranges = msg.ranges;
        fwd.providers.push_back(std::move(provider));
        std::string wire;
        std::string enc_error;
        if (cat::encodeContentMessage(fwd, wire, enc_error)) {
            p2pp_contact_t contacts[128];
            int count = 0;
            if (p2pp_daemon_list_contacts(m_daemon, contacts, 128, &count) == 0) {
                for (int i = 0; i < count; ++i) {
                    if (cat::toHex(contacts[i].pk, 32) == sender_pk_hex)
                        continue;
                    p2pp_send_content_message(m_daemon, contacts[i].pk,
                                              wire.data(), wire.size());
                }
            }
        }
        return;
    }

    if (msg.type == cat::ContentMessageType::WantProviders) {
        std::map<std::string, ContentProviderHint> hints;
        {
            std::lock_guard<std::mutex> lock(m_content_mutex);
            auto hit = m_content_providers.find(msg.collection);
            if (hit != m_content_providers.end())
                hints = hit->second;
        }
        std::vector<std::pair<uint64_t, std::string>> order;
        for (const auto &kv : hints) {
            if (kv.first == sender_pk_hex ||
                kv.first == m_identity_pk_hex ||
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
        cat::ContentMessage out;
        out.type = cat::ContentMessageType::Providers;
        out.collection = msg.collection;
        for (const auto &hp : order) {
            if (out.providers.size() >= 16)
                break;
            const ContentProviderHint &hint = hints[hp.second];
            cat::ContentProvider provider;
            provider.pk = hp.second;
            provider.endpoint = hint.endpoint;
            provider.ranges = hint.ranges;
            out.providers.push_back(std::move(provider));
        }
        if (!out.providers.empty()) {
            std::string wire;
            std::string error;
            if (cat::encodeContentMessage(out, wire, error))
                p2pp_send_content_message(m_daemon, sender_pk, wire.data(),
                                          wire.size());
        }
        return;
    }

    if (msg.type == cat::ContentMessageType::Providers) {
        const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
        std::lock_guard<std::mutex> lock(m_content_mutex);
        auto &providers = m_content_providers[msg.collection];
        for (const cat::ContentProvider &provider : msg.providers) {
            if (provider.pk == m_identity_pk_hex)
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

    if (msg.type == cat::ContentMessageType::BlockChunk) {
        const std::string key = blockKey(msg.collection, msg.block);
        std::string collection;
        uint64_t block = 0;
        {
            /* Keep the pending entry until the block is written and marked
               present in the catalog store. Otherwise a concurrent HTTP range
               stream request could observe the gap (pending erased but block
               not present yet) and enqueue a duplicate pending request that
               may never be answered. */
            std::lock_guard<std::mutex> lock(m_content_mutex);
            auto it = m_pending_blocks.find(key);
            if (it == m_pending_blocks.end()) {
                P2PP_DEBUG("content: ignoring unsolicited chunk %s",
                           key.c_str());
                return;
            }
            if (!it->second.provider_pk.empty() &&
                it->second.provider_pk != sender_pk_hex) {
                P2PP_DEBUG("content: ignoring chunk from non-assigned provider");
                return;
            }
            bool complete = false;
            std::string add_error;
            if (!it->second.assembly.addChunk(msg.offset, msg.total_len,
                                              msg.data, complete, add_error)) {
                P2PP_WARN("content: invalid chunk for %s: %s", key.c_str(),
                          add_error.c_str());
                m_pending_blocks.erase(it);
                return;
            }
            if (!complete)
                return;
            collection = it->second.collection;
            block = it->second.block;
            std::vector<uint8_t> completed =
                std::move(it->second.assembly.data);

            cat::CollectionManifest manifest;
            cat::CollectionContent content;
            if (!loadCollectionContent(*m_catalog, collection, manifest, content,
                                       error)) {
                m_pending_blocks.erase(key);
                return;
            }
            if (!cat::verifyCollectionBlock(content, block, completed.data(),
                                            completed.size(), error)) {
                P2PP_WARN("content: downloaded block failed verification %s:%llu: %s",
                          collection.substr(0, 12).c_str(),
                          static_cast<unsigned long long>(block),
                          error.c_str());
                m_pending_blocks.erase(key);
                return;
            }
            const std::string root =
                (std::filesystem::path(m_cfg.data_dir) / "collections" / collection)
                    .string();
            if (!cat::writeCollectionBlock(manifest, root, block, completed.data(),
                                           completed.size(), error)) {
                P2PP_WARN("content: block write failed %s:%llu: %s",
                          collection.substr(0, 12).c_str(),
                          static_cast<unsigned long long>(block),
                          error.c_str());
                m_pending_blocks.erase(key);
                return;
            }
            if (!m_catalog->markBlockPresent(collection, block, error)) {
                P2PP_WARN("content: block state persist failed: %s",
                          error.c_str());
                m_pending_blocks.erase(key);
                return;
            }
            m_pending_blocks.erase(key);
        }
        m_block_wait_cv.notify_all();
        m_content_blocks_received.fetch_add(1);
        std::vector<uint64_t> present;
        if (m_catalog->listPresentBlocks(collection, present, error) &&
            !present.empty()) {
            const auto ranges = cat::compressBlockRanges(present);
            sendHaveBlocksToContacts(m_daemon, collection, ranges);
        }
        std::ostringstream ev;
        ev << "{\"type\":\"block\",\"collection\":" << quote(collection)
           << ",\"block\":" << block << "}";
        publishStreamEvent("catalog", ev.str());
        return;
    }
}

bool Node::storeCatalogBlockBytes(const std::string &collection,
                                  uint64_t block,
                                  const std::vector<uint8_t> &data,
                                  std::string &error)
{
    error.clear();
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    cat::CollectionManifest manifest;
    cat::CollectionContent content;
    if (!loadCollectionContent(*m_catalog, collection, manifest, content,
                               error))
        return false;
    if (!cat::verifyCollectionBlock(content, block, data.data(), data.size(),
                                    error))
        return false;
    const std::string root =
        (std::filesystem::path(m_cfg.data_dir) / "collections" / collection)
            .string();
    if (!cat::writeCollectionBlock(manifest, root, block, data.data(),
                                   data.size(), error))
        return false;
    if (!m_catalog->markBlockPresent(collection, block, error))
        return false;
    m_content_blocks_received.fetch_add(1);
    m_block_wait_cv.notify_all();
    std::vector<uint64_t> present;
    if (m_catalog->listPresentBlocks(collection, present, error) &&
        !present.empty()) {
        const auto ranges = cat::compressBlockRanges(present);
        const std::string collection_copy = collection;
        callSync([&](p2pp_daemon_t *d) {
            sendHaveBlocksToContacts(d, collection_copy, ranges);
        }, 10000);
    }
    std::ostringstream ev;
    ev << "{\"type\":\"block\",\"collection\":" << quote(collection)
       << ",\"block\":" << block << "}";
    publishStreamEvent("catalog", ev.str());
    return true;
}

void Node::sendContentAvailability(p2pp_daemon_t *d,
                                   const uint8_t recipient_pk[32])
{
    if (!d || !recipient_pk || !m_catalog)
        return;
    std::vector<std::string> ids;
    std::string error;
    if (!m_catalog->listCollectionsWithPresentBlocks(32, ids, error))
        return;
    for (const std::string &id : ids) {
        std::vector<uint64_t> blocks;
        if (!m_catalog->listPresentBlocks(id, blocks, error) || blocks.empty())
            continue;
        cat::ContentMessage msg;
        msg.type = cat::ContentMessageType::HaveBlocks;
        msg.collection = id;
        msg.ranges = cat::compressBlockRanges(blocks);
        std::string wire;
        if (!cat::encodeContentMessage(msg, wire, error))
            continue;
        p2pp_send_content_message(d, recipient_pk, wire.data(), wire.size());
    }
}

void Node::announceBlocksDropped(
    const std::string &collection,
    const std::vector<std::pair<uint64_t, uint64_t>> &ranges,
    const std::string &exclude_pk_hex)
{
    if (!cat::isHex(collection, 64) || ranges.empty())
        return;
    cat::ContentMessage msg;
    msg.type = cat::ContentMessageType::DropBlocks;
    msg.collection = collection;
    msg.ranges = ranges;
    std::string wire, error;
    if (!cat::encodeContentMessage(msg, wire, error))
        return;
    /* This can be called from the daemon event thread (live/catalog events)
       as well as API/maintenance threads, so post the delivery rather than
       waiting on callSync(). */
    p2pp_daemon_t *daemon = m_daemon;
    if (!daemon)
        return;
    struct DropJob {
        p2pp_daemon_t *daemon;
        std::string wire;
        std::string exclude;
    };
    auto *job = new (std::nothrow) DropJob;
    if (!job)
        return;
    job->daemon = daemon;
    job->wire = wire;
    job->exclude = exclude_pk_hex;
    if (p2pp_daemon_post(daemon, [](void *ud) {
            auto *j = static_cast<DropJob *>(ud);
            if (j) {
                p2pp_contact_t contacts[128];
                int count = 0;
                if (p2pp_daemon_list_contacts(j->daemon, contacts, 128,
                                              &count) == 0) {
                    for (int i = 0; i < count; ++i) {
                        const std::string pk_hex = cat::toHex(contacts[i].pk, 32);
                        if (!j->exclude.empty() && pk_hex == j->exclude)
                            continue;
                        p2pp_send_content_message(j->daemon, contacts[i].pk,
                                                  j->wire.data(),
                                                  j->wire.size());
                    }
                }
                delete j;
            }
        }, job) != 0) {
        delete job;
    }
}

void Node::retryContentBlockOnDaemon(p2pp_daemon_t *d, const std::string &key,
                                     const std::string &failed_provider)
{
    if (!d || !m_catalog)
        return;
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    std::string collection;
    uint64_t block = 0;
    std::set<std::string> tried;
    bool was_queued = false;
    std::map<std::string, ContentProviderHint> hints;
    {
        std::lock_guard<std::mutex> lock(m_content_mutex);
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
        it->second.assembly = cat::BlockAssembly();
        it->second.assembly.collection = collection;
        it->second.assembly.block = block;
        auto hit = m_content_providers.find(collection);
        if (hit != m_content_providers.end())
            hints = hit->second;
    }
    cat::CollectionManifest manifest;
    std::string error;
    bool already_present = false;
    if (m_catalog->blockPresent(collection, block, already_present, error) &&
        already_present) {
        std::lock_guard<std::mutex> lock(m_content_mutex);
        m_pending_blocks.erase(key);
        return;
    }
    if (!m_catalog->getCollection(collection, manifest, error)) {
        std::lock_guard<std::mutex> lock(m_content_mutex);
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
    std::vector<std::string> ordered;
    for (const auto &hp : hint_order) {
        auto hit = hints.find(hp.second);
        if (hit != hints.end() &&
            cat::contentRangesContain(hit->second.ranges, block) &&
            !tried.count(hp.second))
            ordered.push_back(hp.second);
    }
    std::vector<std::string> contacts_order;
    p2pp_contact_t contacts[128];
    int count = 0;
    if (p2pp_daemon_list_contacts(d, contacts, 128, &count) == 0) {
        for (int i = 0; i < count; ++i)
            contacts_order.push_back(cat::toHex(contacts[i].pk, 32));
    }
    auto build_ordered = [&](bool ignore_tried) {
        std::vector<std::string> out;
        for (const auto &hp : hint_order) {
            auto hit = hints.find(hp.second);
            if (hit != hints.end() &&
                cat::contentRangesContain(hit->second.ranges, block) &&
                (ignore_tried || !tried.count(hp.second)))
                out.push_back(hp.second);
        }
        if (cat::isHex(manifest.author, 64) &&
            (ignore_tried || !tried.count(manifest.author)) &&
            std::find(out.begin(), out.end(), manifest.author) == out.end())
            out.push_back(manifest.author);
        for (const std::string &pk_hex : contacts_order) {
            if ((!ignore_tried && tried.count(pk_hex)) ||
                std::find(out.begin(), out.end(), pk_hex) != out.end())
                continue;
            out.push_back(pk_hex);
        }
        return out;
    };
    ordered = build_ordered(false);
    if (ordered.empty() && !was_queued)
        ordered = build_ordered(true);
    cat::ContentMessage want;
    want.type = cat::ContentMessageType::WantBlock;
    want.collection = collection;
    want.block = block;
    std::string wire;
    if (!cat::encodeContentMessage(want, wire, error)) {
        std::lock_guard<std::mutex> lock(m_content_mutex);
        m_pending_blocks.erase(key);
        return;
    }
    for (const std::string &provider : ordered) {
        uint8_t pk[32];
        if (!cat::fromHex(provider, pk, 32))
            continue;
        if (p2pp_send_content_message(d, pk, wire.data(), wire.size()) != 0)
            continue;
        {
            std::lock_guard<std::mutex> lock(m_content_mutex);
            auto it = m_pending_blocks.find(key);
            if (it == m_pending_blocks.end())
                return;
            it->second.provider_pk = provider;
            it->second.tried_providers.insert(provider);
            it->second.requested_at = now;
        }
        m_content_retries.fetch_add(1);
        std::ostringstream ev;
        ev << "{\"type\":\"block_retry\",\"collection\":" << quote(collection)
           << ",\"block\":" << block << ",\"provider\":" << quote(provider)
           << "}";
        publishStreamEvent("catalog", ev.str());
        return;
    }
    {
        std::lock_guard<std::mutex> lock(m_content_mutex);
        auto it = m_pending_blocks.find(key);
        if (it != m_pending_blocks.end() && was_queued &&
            it->second.connect_rounds < 5) {
            it->second.connect_rounds++;
            it->second.requested_at = now;
            return;
        }
        m_pending_blocks.erase(key);
    }
}

void Node::contentMaintenanceLoop()
{
    while (!m_content_stop.load()) {
        std::unique_lock<std::mutex> lock(m_content_cv_mutex);
        m_content_cv.wait_for(lock, std::chrono::seconds(1),
                              [&]() { return m_content_stop.load(); });
        if (m_content_stop.load())
            break;
        lock.unlock();
        runContentMaintenance();
        {
            const uint64_t retention_now =
                static_cast<uint64_t>(std::time(nullptr));
            uint64_t last = m_last_retention_maintenance.load();
            if (retention_now >= last + 5 &&
                m_last_retention_maintenance.compare_exchange_strong(
                    last, retention_now))
                runRetentionMaintenance();
        }
        scanAutoShareFolder();
        processPendingMessageMediaFetches();
        processPendingLiveReplays();
        if (m_profile_republish_pending.exchange(false)) {
            std::string entry_id;
            std::string profile_error;
            if (!publishProfile(entry_id, profile_error))
                addActivity("error", "Profile republish failed: " + profile_error);
        }
        flushPendingCatalog();
        maybeReplicateRecoveryBundles();
        if (m_auto_rotation_pending.exchange(false)) {
            std::string rotation_response, rotation_error;
            if (!deviceEmergencyRotate("", "backup-compromise-auto",
                                       rotation_response, rotation_error)) {
                addActivity("error",
                            "Automatic emergency rotation failed: " +
                                rotation_error);
            } else {
                addActivity("warning",
                            "Automatic emergency rotation completed after backup compromise alert");
            }
        }
        if (m_cfg.companion_enabled) {
            runMirrorMaintenance();
            assistCompanionDht();
        } else if (backupAll()) {
            runBackupAllMaintenance();
        }
        maybeConnectParentTunnel();
    }
}

void Node::runContentMaintenance()
{
    if (!m_catalog || !m_running.load() || m_finished.load())
        return;
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    std::vector<std::string> stale;
    {
        std::lock_guard<std::mutex> lock(m_content_mutex);
        for (const auto &kv : m_pending_blocks) {
            const PendingContentBlock &p = kv.second;
            if (p.requested_at > 0 &&
                (p.provider_pk.empty() || now > p.requested_at + 5))
                stale.push_back(kv.first);
        }
    }
    if (stale.empty())
        return;
    callSync([&](p2pp_daemon_t *d) {
        for (const std::string &key : stale)
            retryContentBlockOnDaemon(d, key, "");
    }, 10000);
}

bool Node::requestCatalogBlocks(const std::string &id,
                                const std::vector<uint64_t> &wanted,
                                std::string &error,
                                size_t *sent_count_out,
                                std::set<std::string> *used_providers_out)
{
    error.clear();
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    if (wanted.empty()) {
        error = "collection has no blocks to fetch";
        return false;
    }
    if (wanted.size() > 2048) {
        error = "too many blocks requested in one fetch";
        return false;
    }
    cat::CollectionManifest manifest;
    if (!m_catalog->getCollection(id, manifest, error))
        return false;

    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    std::vector<uint64_t> to_request;
    std::vector<std::string> keys;
    std::map<std::string, ContentProviderHint> hints;
    {
        std::lock_guard<std::mutex> lock(m_content_mutex);
        for (auto it = m_pending_blocks.begin(); it != m_pending_blocks.end();) {
            if (now > it->second.requested_at + 30)
                it = m_pending_blocks.erase(it);
            else
                ++it;
        }
        bool pending_limit_hit = false;
        for (uint64_t block : wanted) {
            bool present = false;
            if (!m_catalog->blockPresent(id, block, present, error))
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
    }

    size_t sent_count = 0;
    std::vector<std::string> unsent_keys;
    std::set<std::string> used_providers;
    if (!to_request.empty()) {
        uint8_t author_pk[32];
        const bool author_ok = cat::fromHex(manifest.author, author_pk, 32);
        std::vector<std::pair<uint64_t, std::string>> hint_order;
        for (const auto &kv : hints)
            hint_order.emplace_back(kv.second.last_seen, kv.first);
        std::sort(hint_order.begin(), hint_order.end(),
                  [](const auto &a, const auto &b) {
                      if (a.first != b.first)
                          return a.first > b.first;
                      return a.second < b.second;
                  });
        bool synced = callSync([&](p2pp_daemon_t *d) {
            std::vector<std::pair<std::array<uint8_t, 32>, std::string>> contacts;
            p2pp_contact_t raw_contacts[128];
            int count = 0;
            if (p2pp_daemon_list_contacts(d, raw_contacts, 128, &count) == 0) {
                for (int i = 0; i < count; ++i) {
                    std::array<uint8_t, 32> pk{};
                    std::memcpy(pk.data(), raw_contacts[i].pk, 32);
                    contacts.emplace_back(pk, cat::toHex(raw_contacts[i].pk, 32));
                }
            }
            for (size_t i = 0; i < to_request.size(); ++i) {
                const uint64_t block = to_request[i];
                std::vector<std::string> ordered;
                std::vector<std::string> with_block;
                for (const auto &hp : hint_order) {
                    auto hit = hints.find(hp.second);
                    if (hit != hints.end() &&
                        cat::contentRangesContain(hit->second.ranges, block))
                        with_block.push_back(hp.second);
                }
                for (size_t j = 0; j < with_block.size(); ++j)
                    ordered.push_back(with_block[(i + j) % with_block.size()]);
                if (author_ok) {
                    const std::string author_hex = manifest.author;
                    if (std::find(ordered.begin(), ordered.end(), author_hex) ==
                        ordered.end())
                        ordered.push_back(author_hex);
                }
                for (const auto &c : contacts) {
                    if (std::find(ordered.begin(), ordered.end(), c.second) ==
                        ordered.end())
                        ordered.push_back(c.second);
                }
                cat::ContentMessage want;
                want.type = cat::ContentMessageType::WantBlock;
                want.collection = id;
                want.block = block;
                std::string wire;
                std::string enc_error;
                if (!cat::encodeContentMessage(want, wire, enc_error)) {
                    unsent_keys.push_back(keys[i]);
                    continue;
                }
                bool sent = false;
                bool queued = false;
                for (const std::string &provider_hex : ordered) {
                    uint8_t pk[32];
                    if (!cat::fromHex(provider_hex, pk, 32))
                        continue;
                    if (p2pp_send_content_message(d, pk, wire.data(),
                                                  wire.size()) == 0) {
                        sent = true;
                        {
                            std::lock_guard<std::mutex> lock(m_content_mutex);
                            auto pit = m_pending_blocks.find(keys[i]);
                            if (pit != m_pending_blocks.end()) {
                                pit->second.provider_pk = provider_hex;
                                pit->second.tried_providers.insert(provider_hex);
                            }
                        }
                        used_providers.insert(provider_hex);
                        break;
                    }
                    auto hit = hints.find(provider_hex);
                    if (hit == hints.end() || hit->second.endpoint.empty())
                        continue;
                    char host[128];
                    uint16_t port = 0;
                    if (p2pp_parse_host_port(hit->second.endpoint.c_str(),
                                             host, sizeof(host),
                                             &port) != 0)
                        continue;
                    if (p2pp_daemon_connect_contact_addr(
                            d, pk, host, port) == 0) {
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
        }, 10000);
        if (!synced)
            unsent_keys = keys;
    }
    {
        std::lock_guard<std::mutex> lock(m_content_mutex);
        for (const std::string &key : unsent_keys)
            m_pending_blocks.erase(key);
    }
    if (!to_request.empty() && sent_count == 0) {
        error = "no connected provider for collection";
        return false;
    }
    if (sent_count_out) *sent_count_out = sent_count;
    if (used_providers_out) *used_providers_out = used_providers;
    return true;
}

bool Node::fetchCatalogCollectionContent(
    const std::string &id, const std::vector<std::string> &files,
    std::string &response_json, std::string &error)
{
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    cat::CollectionManifest manifest;
    cat::CollectionContent content;
    if (!loadCollectionContent(*m_catalog, id, manifest, content, error))
        return false;
    std::vector<uint64_t> wanted;
    if (!cat::collectionBlocksForFiles(manifest, files, wanted, error))
        return false;
    if (wanted.empty()) {
        error = "collection has no blocks to fetch";
        return false;
    }
    size_t sent_count = 0;
    std::set<std::string> used_providers;
    if (!requestCatalogBlocks(id, wanted, error, &sent_count, &used_providers))
        return false;
    uint64_t present_total = 0;
    if (!m_catalog->countPresentBlocks(id, present_total, error))
        return false;
    std::ostringstream out;
    out << "{\"ok\":true,\"collection\":" << quote(id)
        << ",\"requested_blocks\":" << sent_count
        << ",\"wanted_blocks\":" << wanted.size()
        << ",\"blocks_present\":" << present_total
        << ",\"block_count\":" << content.block_hashes.size()
        << ",\"providers_used\":[";
    bool first_provider = true;
    for (const std::string &provider : used_providers) {
        if (!first_provider) out << ",";
        first_provider = false;
        out << quote(provider);
    }
    out << "]}\n";
    response_json = out.str();
    return true;
}

bool Node::waitCatalogBlock(const std::string &id, uint64_t block,
                            int timeout_ms)
{
    if (!m_catalog)
        return false;
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms);
    while (true) {
        bool present = false;
        std::string err;
        if (!m_catalog->blockPresent(id, block, present, err) || present)
            return present;
        if (!m_running.load() || std::chrono::steady_clock::now() >= deadline)
            return false;
        std::unique_lock<std::mutex> lock(m_block_wait_mutex);
        m_block_wait_cv.wait_for(lock, std::chrono::milliseconds(150));
    }
}

bool Node::catalogCollectionBlockSize(const std::string &id,
                                      uint64_t &block_size,
                                      std::string &error) const
{
    error.clear();
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    cat::CollectionManifest manifest;
    if (!m_catalog->getCollection(id, manifest, error))
        return false;
    if (manifest.block_size == 0) {
        error = "collection has invalid block size";
        return false;
    }
    block_size = manifest.block_size;
    return true;
}

void Node::trackCatalogStream(const std::string &id, int delta)
{
    std::lock_guard<std::mutex> lock(m_content_mutex);
    auto it = m_active_streams.find(id);
    if (it == m_active_streams.end()) {
        if (delta > 0) m_active_streams[id] = delta;
    } else {
        it->second += delta;
        if (it->second <= 0) m_active_streams.erase(it);
    }
}

bool Node::catalogCollectionFileInfo(const std::string &id,
                                     const std::string &path,
                                     std::string &local_path, std::string &mime,
                                     uint64_t &size, std::string &error)
{
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    cat::CollectionManifest manifest;
    if (!m_catalog->getCollection(id, manifest, error))
        return false;
    const cat::CollectionFile *target = nullptr;
    for (const cat::CollectionFile &f : manifest.files) {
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
    if (!collectionActualPaths(*m_catalog, id, manifest, m_cfg.data_dir,
                               paths, local_sources, error))
        return false;
    if (!local_sources) {
        for (uint64_t block = target->block_start;
             block <= target->block_end; ++block) {
            bool present = false;
            if (!m_catalog->blockPresent(id, block, present, error))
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

bool Node::catalogCollectionStreamInfo(const std::string &id,
                                       const std::string &path,
                                       peeria::catalog::CollectionFile &out_file,
                                       std::string &local_path, std::string &mime,
                                       uint64_t &size, bool &complete,
                                       std::string &error)
{
    error.clear();
    complete = false;
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    cat::CollectionManifest manifest;
    if (!m_catalog->getCollection(id, manifest, error))
        return false;
    const cat::CollectionFile *target = nullptr;
    for (const cat::CollectionFile &f : manifest.files) {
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
    if (!collectionActualPaths(*m_catalog, id, manifest, m_cfg.data_dir,
                               paths, local_sources, error))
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
        if (!m_catalog->blockPresent(id, block, present, error))
            return false;
        if (!present) {
            complete = false;
            break;
        }
    }
    if (!complete) {
        const size_t slash = local_path.find_last_of('/');
        if (slash != std::string::npos)
            std::filesystem::create_directories(local_path.substr(0, slash));
    }
    return true;
}

bool Node::setCatalogCollectionPinned(const std::string &id, bool pinned,
                                      std::string &response_json,
                                      std::string &error)
{
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    if (!cat::isHex(id, 64)) {
        error = "collection id must be 64 hexadecimal characters";
        return false;
    }
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    if (!m_catalog->setCollectionPinned(id, pinned, now, error))
        return false;
    if (pinned && m_cfg.companion_enabled) {
        std::lock_guard<std::mutex> lock(m_mirror_mutex);
        if (!m_mirror_unpinned_loaded)
            loadMirrorUnpinned();
        if (m_mirror_unpinned.erase(id) > 0 || !m_mirror_unpinned_loaded)
            saveMirrorUnpinnedLocked();
    }
    addActivity("cache", std::string(pinned ? "Pinned collection " : "Unpinned collection ") +
                            id.substr(0, 12));
    response_json = "{\"ok\":true,\"id\":" + quote(id) +
                    ",\"pinned\":" + (pinned ? "true" : "false") + "}\n";
    return true;
}

std::string Node::catalogPinsJson() const
{
    std::vector<std::string> ids;
    std::string error;
    if (m_catalog)
        m_catalog->listPinnedCollections(ids, error);
    std::ostringstream out;
    out << "[";
    for (size_t i = 0; i < ids.size(); ++i) {
        if (i) out << ",";
        out << quote(ids[i]);
    }
    out << "]";
    return out.str();
}

bool Node::catalogCacheStats(uint64_t &bytes, uint64_t &pinned_count,
                             std::string &error) const
{
    bytes = 0;
    pinned_count = 0;
    error.clear();
    if (!m_catalog)
        return false;
    std::vector<std::pair<std::string, uint64_t>> downloaded;
    if (!m_catalog->listDownloadedCollectionsWithBlocks(downloaded, error))
        return false;
    for (const auto &entry : downloaded) {
        uint64_t cbytes = 0;
        if (!collectionPresentBytes(*m_catalog, entry.first, cbytes, error))
            return false;
        bytes += cbytes;
        bool pinned = false;
        if (!m_catalog->isCollectionPinned(entry.first, pinned, error))
            return false;
        if (pinned)
            ++pinned_count;
    }
    return true;
}

bool Node::contentStatusJson(std::string &response_json, std::string &error)
{
    error.clear();
    size_t pending_count = 0;
    size_t hint_collections = 0;
    size_t hint_count = 0;
    struct PendingView {
        std::string collection;
        uint64_t block;
        std::string provider;
        size_t attempts;
    };
    std::vector<PendingView> pending;
    struct ProviderView {
        std::string collection;
        std::string provider;
        std::string endpoint;
        uint64_t last_seen;
    };
    std::vector<ProviderView> provider_views;
    {
        std::lock_guard<std::mutex> lock(m_content_mutex);
        pending_count = m_pending_blocks.size();
        for (const auto &kv : m_pending_blocks) {
            if (pending.size() >= 64)
                break;
            PendingView v;
            v.collection = kv.second.collection;
            v.block = kv.second.block;
            v.provider = kv.second.provider_pk;
            v.attempts = kv.second.tried_providers.size();
            pending.push_back(std::move(v));
        }
        hint_collections = m_content_providers.size();
        for (const auto &kv : m_content_providers) {
            hint_count += kv.second.size();
            for (const auto &pk : kv.second) {
                if (provider_views.size() >= 64)
                    break;
                ProviderView v;
                v.collection = kv.first;
                v.provider = pk.first;
                v.endpoint = pk.second.endpoint;
                v.last_seen = pk.second.last_seen;
                provider_views.push_back(std::move(v));
            }
        }
    }
    std::ostringstream out;
    out << "{\"ok\":true,\"pending_blocks\":" << pending_count
        << ",\"provider_hint_collections\":" << hint_collections
        << ",\"provider_hints\":" << hint_count
        << ",\"blocks_received\":" << m_content_blocks_received.load()
        << ",\"blocks_served\":" << m_content_blocks_served.load()
        << ",\"retries\":" << m_content_retries.load()
        << ",\"limits\":{\"max_pending_blocks_per_fetch\":2048,"
        << "\"max_pending_blocks_total\":" << kMaxPendingBlocksTotal
        << ",\"request_timeout_seconds\":5,\"chunk_bytes\":"
        << cat::kContentChunkSize << "},\"pending\":[";
    for (size_t i = 0; i < pending.size(); ++i) {
        if (i) out << ",";
        out << "{\"collection\":" << quote(pending[i].collection)
            << ",\"block\":" << pending[i].block
            << ",\"provider\":" << quote(pending[i].provider)
            << ",\"attempts\":" << pending[i].attempts << "}";
    }
    out << "],\"providers\":[";
    for (size_t i = 0; i < provider_views.size(); ++i) {
        if (i) out << ",";
        out << "{\"collection\":" << quote(provider_views[i].collection)
            << ",\"provider\":" << quote(provider_views[i].provider)
            << ",\"endpoint\":" << quote(provider_views[i].endpoint)
            << ",\"last_seen\":" << provider_views[i].last_seen << "}";
    }
    out << "]}\n";
    response_json = out.str();
    return true;
}
