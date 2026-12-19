#include "node.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <map>
#include <sstream>
#include <vector>

#include "json.h"

extern "C" {
#include "p2pp/log.h"
}

namespace cat = peeria::catalog;
using peeria::json::quote;

namespace {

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
        return;
    }

    if (msg.type == cat::ContentMessageType::BlockUnavailable) {
        std::lock_guard<std::mutex> lock(m_content_mutex);
        m_pending_blocks.erase(blockKey(msg.collection, msg.block));
        P2PP_DEBUG("content: provider unavailable for %s:%llu",
                   msg.collection.substr(0, 12).c_str(),
                   static_cast<unsigned long long>(msg.block));
        return;
    }

    if (msg.type == cat::ContentMessageType::BlockChunk) {
        const std::string key = blockKey(msg.collection, msg.block);
        std::string collection;
        uint64_t block = 0;
        std::vector<uint8_t> completed;
        {
            std::lock_guard<std::mutex> lock(m_content_mutex);
            auto it = m_pending_blocks.find(key);
            if (it == m_pending_blocks.end()) {
                P2PP_DEBUG("content: ignoring unsolicited chunk %s",
                           key.c_str());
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
            if (complete) {
                collection = it->second.collection;
                block = it->second.block;
                completed = std::move(it->second.assembly.data);
                m_pending_blocks.erase(it);
            }
        }
        if (completed.empty())
            return;

        cat::CollectionManifest manifest;
        cat::CollectionContent content;
        if (!loadCollectionContent(*m_catalog, collection, manifest, content,
                                   error))
            return;
        if (!cat::verifyCollectionBlock(content, block, completed.data(),
                                        completed.size(), error)) {
            P2PP_WARN("content: downloaded block failed verification %s:%llu: %s",
                      collection.substr(0, 12).c_str(),
                      static_cast<unsigned long long>(block),
                      error.c_str());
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
            return;
        }
        if (!m_catalog->markBlockPresent(collection, block, error)) {
            P2PP_WARN("content: block state persist failed: %s",
                      error.c_str());
            return;
        }
        std::ostringstream ev;
        ev << "{\"type\":\"block\",\"collection\":" << quote(collection)
           << ",\"block\":" << block << "}";
        publishStreamEvent("catalog", ev.str());
        return;
    }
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

    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    std::vector<uint64_t> to_request;
    std::vector<std::string> keys;
    {
        std::lock_guard<std::mutex> lock(m_content_mutex);
        for (auto it = m_pending_blocks.begin(); it != m_pending_blocks.end();) {
            if (now > it->second.requested_at + 30)
                it = m_pending_blocks.erase(it);
            else
                ++it;
        }
        for (uint64_t block : wanted) {
            bool present = false;
            if (!m_catalog->blockPresent(id, block, present, error))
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
    }

    size_t sent_count = 0;
    std::vector<std::string> unsent_keys;
    size_t guard = 0; /* silence unused warnings for modified keys */
    (void)guard;
    if (!to_request.empty()) {
        uint8_t author_pk[32];
        const bool author_ok = cat::fromHex(manifest.author, author_pk, 32);
        bool synced = callSync([&](p2pp_daemon_t *d) {
            std::vector<std::array<uint8_t, 32>> targets;
            if (author_ok) {
                std::array<uint8_t, 32> author_arr{};
                std::memcpy(author_arr.data(), author_pk, 32);
                targets.push_back(author_arr);
            }
            p2pp_contact_t contacts[128];
            int count = 0;
            if (p2pp_daemon_list_contacts(d, contacts, 128, &count) == 0) {
                for (int i = 0; i < count; ++i) {
                    if (author_ok &&
                        std::memcmp(contacts[i].pk, author_pk, 32) == 0)
                        continue;
                    std::array<uint8_t, 32> pk{};
                    std::memcpy(pk.data(), contacts[i].pk, 32);
                    targets.push_back(pk);
                }
            }
            for (size_t i = 0; i < to_request.size(); ++i) {
                cat::ContentMessage want;
                want.type = cat::ContentMessageType::WantBlock;
                want.collection = id;
                want.block = to_request[i];
                std::string wire;
                std::string enc_error;
                if (!cat::encodeContentMessage(want, wire, enc_error)) {
                    unsent_keys.push_back(keys[i]);
                    continue;
                }
                bool sent = false;
                for (const auto &target : targets) {
                    if (p2pp_send_content_message(d, target.data(), wire.data(),
                                                  wire.size()) == 0) {
                        sent = true;
                        break;
                    }
                }
                if (sent)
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

    uint64_t present_total = 0;
    if (!m_catalog->countPresentBlocks(id, present_total, error))
        return false;
    std::ostringstream out;
    out << "{\"ok\":true,\"collection\":" << quote(id)
        << ",\"requested_blocks\":" << sent_count
        << ",\"wanted_blocks\":" << wanted.size()
        << ",\"blocks_present\":" << present_total
        << ",\"block_count\":" << content.block_hashes.size() << "}\n";
    response_json = out.str();
    return true;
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
