#include "api.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <sys/stat.h>

#include "json.h"
#include "media.h"
#include "web_ui_embedded.h"

extern "C" {
#include "p2pp/bt_metadata.h"
}

#ifndef PEERIA_VERSION
#define PEERIA_VERSION "0.1.0"
#endif

namespace {

using peeria::json::Value;
using peeria::json::quote;

struct MediaInput {
    std::string path;
    std::string name;
    std::string mime;
    std::string kind;
    uint64_t size = 0;
};

HttpResponse jsonResponse(int status, const std::string &body)
{
    HttpResponse resp;
    resp.status = status;
    resp.contentType = "application/json; charset=utf-8";
    resp.body = body;
    return resp;
}

HttpResponse jsonError(int status, const std::string &message)
{
    return jsonResponse(status, "{\"ok\":false,\"error\":" + quote(message) + "}\n");
}

HttpResponse jsonOk(const std::string &fields = "")
{
    std::string body = "{\"ok\":true";
    if (!fields.empty())
        body += "," + fields;
    body += "}\n";
    return jsonResponse(200, body);
}

bool parseJsonBody(const HttpRequest &req, Value &out, std::string &error)
{
    if (req.body.empty()) {
        error = "empty request body";
        return false;
    }
    if (!peeria::json::parse(req.body, out, &error))
        return false;
    if (!out.isObject()) {
        error = "JSON body must be an object";
        return false;
    }
    return true;
}

std::string lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

int hexNibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool parseHex(const std::string &hex, uint8_t *out, size_t bytes)
{
    if (hex.size() != bytes * 2)
        return false;
    for (size_t i = 0; i < bytes; ++i) {
        int hi = hexNibble(hex[i * 2]);
        int lo = hexNibble(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0)
            return false;
        out[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return true;
}

std::string hexEncode(const uint8_t *data, size_t len)
{
    static const char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out.push_back(hex[data[i] >> 4]);
        out.push_back(hex[data[i] & 0x0F]);
    }
    return out;
}

std::string urlEncode(const std::string &text)
{
    static const char hex[] = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : text) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 0x0F]);
        }
    }
    return out;
}

std::string sanitizeName(const std::string &name)
{
    std::string out;
    for (unsigned char c : name) {
        if (c == '/' || c == '\\' || c == '\0' || c < 0x20)
            out.push_back('_');
        else
            out.push_back(static_cast<char>(c));
    }
    while (!out.empty() && out.front() == '.')
        out.erase(out.begin());
    if (out.empty() || out == "." || out == "..")
        out = "file";
    if (out.size() > 200)
        out = out.substr(0, 200);
    return out;
}

bool authorized(const HttpRequest &req, const ServerConfig &cfg)
{
    if (cfg.api_token.empty())
        return true;
    auto it = req.headers.find("x-peeria-token");
    if (it != req.headers.end() && it->second == cfg.api_token)
        return true;
    it = req.headers.find("authorization");
    if (it != req.headers.end()) {
        const std::string &v = it->second;
        if (v.size() > 7 && lower(v.substr(0, 7)) == "bearer " &&
            v.substr(7) == cfg.api_token)
            return true;
    }
    auto q = req.query.find("token");
    if (q != req.query.end() && q->second == cfg.api_token)
        return true;
    return false;
}

std::string progressText(double v)
{
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.3f", v);
    return buf;
}

std::string torrentStatus(const TorrentItem &t)
{
    if (t.is_seed)
        return "seeding";
    if (t.total_size > 0 && t.downloaded >= t.total_size)
        return "complete";
    if (t.downloaded > 0)
        return "downloading";
    return "waiting";
}

std::string senderNameFor(const NodeSnapshot &snap, const std::string &pk_hex)
{
    if (pk_hex == snap.identity_pk_hex)
        return "You";
    for (const ContactItem &c : snap.contacts) {
        if (c.pk_hex == pk_hex && !c.name.empty())
            return c.name;
    }
    return pk_hex.substr(0, 8);
}

const TorrentItem *findTorrent(const NodeSnapshot &snap, const std::string &ih)
{
    for (const TorrentItem &t : snap.torrents) {
        if (t.infohash == ih)
            return &t;
    }
    return nullptr;
}

std::string mediaFieldsJson(const MediaItem &m)
{
    std::ostringstream out;
    out << "{\"infohash\":" << quote(m.infohash);
    if (!m.collection.empty() && !m.path.empty())
        out << ",\"collection\":" << quote(m.collection)
            << ",\"path\":" << quote(m.path);
    out << ",\"name\":" << quote(m.name)
        << ",\"mime\":" << quote(m.mime)
        << ",\"kind\":" << quote(m.kind)
        << ",\"size\":" << m.size
        << ",\"downloaded\":" << m.downloaded
        << ",\"progress\":" << progressText(m.progress)
        << ",\"available\":" << (m.available ? "true" : "false");
    if (m.kind == "text" && !m.text_preview.empty())
        out << ",\"text_preview\":" << quote(m.text_preview);
    out << "}";
    return out.str();
}

std::string mediaItemsJson(const std::vector<MediaItem> &media)
{
    std::ostringstream out;
    out << "[";
    bool first = true;
    for (const MediaItem &m : media) {
        if (!first) out << ",";
        first = false;
        out << mediaFieldsJson(m);
    }
    out << "]";
    return out.str();
}

std::string mediaRefsJson(const std::vector<MediaRef> &refs, const NodeSnapshot &snap)
{
    std::ostringstream out;
    out << "[";
    bool first = true;
    for (const MediaRef &mr : refs) {
        if (!first) out << ",";
        first = false;
        MediaItem m;
        m.infohash = mr.infohash;
        m.collection = mr.collection;
        m.path = mr.path;
        const bool catalog = !mr.collection.empty() && !mr.path.empty();
        m.name = mr.name.empty()
            ? (catalog ? mr.path.substr(mr.path.find_last_of('/') == std::string::npos
                                             ? 0
                                             : mr.path.find_last_of('/') + 1)
                       : mr.infohash.substr(0, 12))
            : mr.name;
        m.mime = mr.mime.empty() ? mediaMime(m.name) : mr.mime;
        m.kind = mr.kind.empty() ? mediaKind(m.name) : mr.kind;
        m.size = mr.size;
        if (catalog) {
            auto it = snap.catalog_media.find(mr.collection + ":" + mr.path);
            if (it != snap.catalog_media.end()) {
                const CatalogMediaStatus &st = it->second;
                m.available = st.available;
                if (st.size > 0)
                    m.size = st.size;
                if (!st.mime.empty())
                    m.mime = st.mime;
                if (st.available) {
                    m.progress = 1.0;
                    m.downloaded = m.size;
                    m.text_preview = st.text_preview;
                } else if (st.block_count > 0) {
                    m.progress = static_cast<double>(st.blocks_present) /
                                 static_cast<double>(st.block_count);
                    m.downloaded = static_cast<uint64_t>(
                        static_cast<double>(m.size) * m.progress);
                }
            }
        } else if (const TorrentItem *t = findTorrent(snap, mr.infohash)) {
            m.available = t->is_seed;
            m.downloaded = t->downloaded;
            if (m.size == 0)
                m.size = t->total_size;
            m.progress = t->is_seed
                ? 1.0
                : (t->total_size > 0
                       ? std::min(1.0, static_cast<double>(t->downloaded) /
                                           static_cast<double>(t->total_size))
                       : 0.0);
            if (t->is_seed && m.kind == "text" && !t->filepath.empty())
                m.text_preview = readTextFileLimited(t->filepath, 8192);
        }
        out << mediaFieldsJson(m);
    }
    out << "]";
    return out.str();
}

std::string torrentsJson(const NodeSnapshot &snap)
{
    std::ostringstream out;
    out << "[";
    bool first = true;
    for (const TorrentItem &t : snap.torrents) {
        if (!first) out << ",";
        first = false;
        double progress = t.is_seed ? 1.0
            : (t.total_size > 0 ? std::min(1.0, static_cast<double>(t.downloaded) /
                                                   static_cast<double>(t.total_size)) : 0.0);
        const bool is_post = t.name.rfind("peeria-post-", 0) == 0;
        const std::string kind = mediaKind(t.name);
        out << "{\"infohash\":" << quote(t.infohash)
            << ",\"name\":" << quote(t.name)
            << ",\"availability\":" << t.availability
            << ",\"size\":" << t.total_size
            << ",\"downloaded\":" << t.downloaded
            << ",\"progress\":" << progressText(progress)
            << ",\"progress_percent\":" << static_cast<int>(progress * 100.0)
            << ",\"status\":" << quote(torrentStatus(t))
            << ",\"is_seed\":" << (t.is_seed ? "true" : "false")
            << ",\"is_profile\":" << (t.is_profile ? "true" : "false")
            << ",\"is_post\":" << (is_post ? "true" : "false")
            << ",\"pinned\":" << (t.pinned ? "true" : "false")
            << ",\"mime\":" << quote(mediaMime(t.name))
            << ",\"kind\":" << quote(kind);
        if (t.is_seed && kind == "text" && !t.filepath.empty())
            out << ",\"text_preview\":" << quote(readTextFileLimited(t.filepath, 1200));
        out << ",\"bytes_served\":" << t.bytes_served
            << ",\"peers\":" << t.connected_peers
            << ",\"times_completed\":" << t.times_completed
            << "}";
    }
    out << "]";
    return out.str();
}

std::string contactsJson(const NodeSnapshot &snap)
{
    std::ostringstream out;
    out << "[";
    bool first = true;
    for (const ContactItem &c : snap.contacts) {
        if (!first) out << ",";
        first = false;
        out << "{\"pk\":" << quote(c.pk_hex)
            << ",\"name\":" << quote(c.name)
            << ",\"display_name\":" << quote(c.name.empty() ? c.pk_hex.substr(0, 8) : c.name)
            << ",\"profile_name\":" << quote(c.profile_name)
            << ",\"root_pk\":" << quote(c.root_pk_hex)
            << ",\"directory_revision\":" << c.directory_revision
            << ",\"fork_warning\":" << (c.fork_warning ? "true" : "false")
            << ",\"endorsement_count\":" << c.endorsement_count
            << ",\"endorsed_by_me\":" << (c.endorsed_by_me ? "true" : "false")
            << ",\"endorsement_status\":"
            << quote(c.endorsed_by_me ? "self" : (c.endorsement_count > 0 ? "contacts" : "none"))
            << ",\"unendorsed\":"
            << ((c.endorsement_count == 0 && !c.endorsed_by_me) ? "true" : "false")
            << ",\"auto_download\":" << (c.auto_download ? "true" : "false")
            << ",\"devices\":[";
        bool dfirst = true;
        for (const ContactDeviceItem &d : c.devices) {
            if (!dfirst) out << ",";
            dfirst = false;
            out << "{\"name\":" << quote(d.name)
                << ",\"kind\":" << quote(d.kind)
                << ",\"device_pk\":" << quote(d.device_pk)
                << ",\"serial\":" << quote(d.serial)
                << ",\"expires_at\":" << d.expires_at
                << ",\"revoked\":" << (d.revoked ? "true" : "false")
                << ",\"is_primary\":" << (d.is_primary ? "true" : "false")
                << "}";
        }
        out << "]}";
    }
    out << "]";
    return out.str();
}

std::string postsJson(const NodeSnapshot &snap)
{
    std::ostringstream out;
    out << "[";
    bool first = true;
    for (const PostItem &p : snap.posts) {
        if (!first) out << ",";
        first = false;
        out << "{\"id\":" << quote(p.id)
            << ",\"infohash\":" << quote(p.descriptor_infohash)
            << ",\"author_pk\":" << quote(p.author_pk_hex)
            << ",\"author_name\":" << quote(p.author_name)
            << ",\"self\":" << (p.self ? "true" : "false")
            << ",\"verified\":" << (p.verified ? "true" : "false")
            << ",\"timestamp\":" << p.timestamp
            << ",\"text\":" << quote(p.text)
            << ",\"title\":" << quote(p.title)
            << ",\"repost_of\":" << quote(p.repost_of)
            << ",\"repost_infohash\":" << quote(p.repost_infohash)
            << ",\"media\":" << mediaItemsJson(p.media)
            << ",\"embedded_posts\":[";
        bool efirst = true;
        for (const EmbeddedPostItem &e : p.embedded) {
            if (!efirst) out << ",";
            efirst = false;
            out << "{\"id\":" << quote(e.id)
                << ",\"infohash\":" << quote(e.infohash)
                << ",\"author_pk\":" << quote(e.author_pk_hex)
                << ",\"author_name\":" << quote(e.author_name)
                << ",\"timestamp\":" << e.timestamp
                << ",\"text\":" << quote(e.text)
                << ",\"media\":" << mediaItemsJson(e.media)
                << "}";
        }
        out << "],\"stats\":{\"seen\":" << p.stats.seen
            << ",\"reacted\":" << p.stats.reacted
            << ",\"reshares\":" << p.stats.reshares
            << ",\"reactions\":{";
        bool rfirst = true;
        for (const auto &r : p.stats.reactions) {
            if (!rfirst) out << ",";
            rfirst = false;
            out << quote(r.first) << ":" << r.second;
        }
        out << "},\"my_reaction\":" << quote(p.stats.my_reaction)
            << ",\"reshared_by_me\":" << (p.stats.reshared_by_me ? "true" : "false")
            << "}}";
    }
    out << "]";
    return out.str();
}

std::string messagesJson(const NodeSnapshot &snap, size_t max_count,
                         const std::string &peer_filter = "")
{
    size_t start = 0;
    if (max_count > 0 && snap.messages.size() > max_count)
        start = snap.messages.size() - max_count;
    std::ostringstream out;
    out << "[";
    bool first = true;
    for (size_t i = start; i < snap.messages.size(); ++i) {
        const MessageItem &m = snap.messages[i];
        if (!peer_filter.empty() && m.peer_pk_hex != peer_filter)
            continue;
        if (!first) out << ",";
        first = false;
        std::string text;
        std::vector<MediaRef> refs;
        parseMessagePayload(m.text, text, refs);
        out << "{\"timestamp\":" << m.timestamp
            << ",\"peer\":" << quote(m.peer_pk_hex)
            << ",\"text\":" << quote(text)
            << ",\"outgoing\":" << (m.outgoing ? "true" : "false")
            << ",\"peer_name\":" << quote(senderNameFor(snap, m.peer_pk_hex))
            << ",\"media\":" << mediaRefsJson(refs, snap)
            << "}";
    }
    out << "]";
    return out.str();
}

std::string activityJson(const NodeSnapshot &snap)
{
    std::ostringstream out;
    out << "[";
    bool first = true;
    for (auto it = snap.activity.rbegin(); it != snap.activity.rend(); ++it) {
        if (!first) out << ",";
        first = false;
        out << "{\"timestamp\":" << it->timestamp
            << ",\"type\":" << quote(it->type)
            << ",\"text\":" << quote(it->text)
            << "}";
    }
    out << "]";
    return out.str();
}

std::string autoShareJson(const NodeSnapshot &snap)
{
    std::ostringstream out;
    out << "{\"enabled\":" << (snap.auto_share_enabled ? "true" : "false")
        << ",\"folder\":" << quote(snap.auto_share_folder)
        << ",\"recursive\":" << (snap.auto_share_recursive ? "true" : "false")
        << "}";
    return out.str();
}

std::string endorsementClaimsJson(const EndorsementViewItem &e)
{
    std::ostringstream out;
    out << "[";
    bool first = true;
    for (const EndorsementClaimItem &c : e.claims) {
        if (!first) out << ",";
        first = false;
        out << "{\"type\":" << quote(c.type) << ",\"value\":" << quote(c.value) << "}";
    }
    out << "]";
    return out.str();
}

std::string endorsementViewJson(const EndorsementViewItem &e, bool include_tokens)
{
    std::ostringstream out;
    out << "{\"id\":" << quote(e.id)
        << ",\"endorser_identity\":" << quote(e.endorser_identity)
        << ",\"endorser_name\":" << quote(e.endorser_name)
        << ",\"endorser_root\":" << quote(e.endorser_root)
        << ",\"subject_identity\":" << quote(e.subject_identity)
        << ",\"subject_root\":" << quote(e.subject_root)
        << ",\"subject_chain_seq\":" << e.subject_chain_seq
        << ",\"issued_at\":" << e.issued_at
        << ",\"expires_at\":" << e.expires_at
        << ",\"visibility\":" << quote(e.visibility)
        << ",\"note\":" << quote(e.note)
        << ",\"withdrawal_reason\":" << quote(e.withdrawal_reason)
        << ",\"claims\":" << endorsementClaimsJson(e)
        << ",\"self\":" << (e.self ? "true" : "false")
        << ",\"from_contact\":" << (e.from_contact ? "true" : "false")
        << ",\"trusted\":" << (e.trusted ? "true" : "false")
        << ",\"withdrawn\":" << (e.withdrawn ? "true" : "false")
        << ",\"expired\":" << (e.expired ? "true" : "false")
        << ",\"verified\":" << (e.verified ? "true" : "false")
        << ",\"relation\":" << quote(e.relation);
    if (include_tokens) {
        out << ",\"token\":" << quote(e.token)
            << ",\"withdrawal_token\":" << quote(e.withdrawal_token);
    }
    out << "}";
    return out.str();
}

std::string endorsementsArrayJson(const NodeSnapshot &snap,
                                  const std::string &subject_filter,
                                  bool include_tokens)
{
    std::ostringstream out;
    out << "[";
    bool first = true;
    for (const EndorsementViewItem &e : snap.endorsements) {
        if (!subject_filter.empty() && e.subject_identity != subject_filter)
            continue;
        if (!first) out << ",";
        first = false;
        out << endorsementViewJson(e, include_tokens);
    }
    out << "]";
    return out.str();
}

std::string endorsementSummaryJson(const NodeSnapshot &snap,
                                   const std::string &subject_identity)
{
    const std::string subject = lower(subject_identity);
    int trusted_contacts = 0;
    bool endorsed_by_me = false;
    bool fork_warning = false;
    std::ostringstream endorsers;
    endorsers << "[";
    bool first = true;
    for (const EndorsementViewItem &e : snap.endorsements) {
        if (e.subject_identity != subject) continue;
        if (e.withdrawn || e.expired) continue;
        if (e.self) endorsed_by_me = true;
        if (!e.self && e.from_contact && e.trusted) trusted_contacts++;
        if (!first) endorsers << ",";
        first = false;
        endorsers << "{\"identity\":" << quote(e.endorser_identity)
                  << ",\"name\":" << quote(e.endorser_name)
                  << ",\"relation\":" << quote(e.relation)
                  << ",\"trusted\":" << (e.trusted ? "true" : "false") << "}";
    }
    endorsers << "]";
    for (const ForkWarningItem &fw : snap.fork_warnings)
        if (fw.identity_pk == subject) fork_warning = true;
    const bool unendorsed = !endorsed_by_me && trusted_contacts == 0;
    std::ostringstream out;
    out << "{\"subject_identity\":" << quote(subject)
        << ",\"trusted_contacts\":" << trusted_contacts
        << ",\"endorsed_by_me\":" << (endorsed_by_me ? "true" : "false")
        << ",\"unendorsed\":" << (unendorsed ? "true" : "false")
        << ",\"fork_warning\":" << (fork_warning ? "true" : "false")
        << ",\"endorsers\":" << endorsers.str() << "}";
    return out.str();
}

std::string readStateJson(const NodeSnapshot &snap)
{
    std::ostringstream out;
    out << "{";
    bool first = true;
    for (const auto &kv : snap.read_state) {
        if (!first) out << ",";
        first = false;
        out << quote(kv.first) << ":" << kv.second;
    }
    out << "}";
    return out.str();
}

std::string forkWarningsJson(const NodeSnapshot &snap)
{
    std::ostringstream out;
    out << "[";
    bool first = true;
    for (const ForkWarningItem &fw : snap.fork_warnings) {
        if (!first) out << ",";
        first = false;
        out << "{\"identity_pk\":" << quote(fw.identity_pk)
            << ",\"message\":" << quote(fw.message)
            << ",\"detected_at\":" << fw.detected_at
            << ",\"existing_root\":" << quote(fw.existing_root)
            << ",\"conflicting_root\":" << quote(fw.conflicting_root) << "}";
    }
    out << "]";
    return out.str();
}

std::string stateJson(const NodeSnapshot &snap, const ServerConfig &cfg, bool full,
                      const std::string &companion_json,
                      const std::string &mirror_json,
                      const std::string &presence_json,
                      const std::string &mailbox_json,
                      const std::string &devices_json)
{
    std::ostringstream out;
    out << "{\"ok\":" << (snap.ok ? "true" : "false")
        << ",\"version\":" << quote(PEERIA_VERSION)
        << ",\"identity_pk\":" << quote(snap.identity_pk_hex)
        << ",\"root_pk\":" << quote(snap.root_pk_hex)
        << ",\"device_pk\":" << quote(snap.device_pk_hex)
        << ",\"device_cert\":" << quote(snap.device_cert_token)
        << ",\"root_chain\":[";
    bool cfirst = true;
    for (const std::string &tok : snap.root_chain_tokens) {
        if (!cfirst) out << ",";
        cfirst = false;
        out << quote(tok);
    }
    out << "]"
        << ",\"delegated_device\":" << (snap.delegated_device ? "true" : "false")
        << ",\"profile_name\":" << quote(snap.profile_name)
        << ",\"profile_entry_id\":" << quote(snap.profile_entry_id)
        << ",\"profile_published\":" << (snap.profile_published ? "true" : "false")
        << ",\"listen_port\":" << snap.listen_port
        << ",\"dht_port\":" << snap.dht_port
        << ",\"network\":{\"dht_good\":" << snap.dht_good
        << ",\"dht_dubious\":" << snap.dht_dubious
        << ",\"dht_cached\":" << snap.dht_cached
        << ",\"dht_incoming\":" << snap.dht_incoming
        << ",\"peers\":" << snap.peers << "}"
        << ",\"backup_all\":" << (snap.backup_all ? "true" : "false")
        << ",\"auto_share\":" << autoShareJson(snap)
        << ",\"cache\":{\"quota_bytes\":" << snap.cache_quota_bytes
        << ",\"used_bytes\":" << snap.cache_used_bytes
        << ",\"pinned_count\":" << snap.cache_pinned_count << "}"
        << ",\"api_token_required\":" << (!cfg.api_token.empty() ? "true" : "false")
        << ",\"companion\":" << (companion_json.empty() ? "{\"enabled\":false,\"paired\":false}"
                                                        : companion_json)
        << ",\"mirror\":" << (mirror_json.empty() ? "{\"posts\":[],\"media\":[]}"
                                                  : mirror_json)
        << ",\"presence\":" << (presence_json.empty() ? "{\"online\":false}"
                                                      : presence_json)
        << ",\"mailbox\":" << (mailbox_json.empty() ? "{\"count\":0}"
                                                    : mailbox_json)
        << ",\"devices\":" << (devices_json.empty() ? "{}" : devices_json)
        << ",\"torrents\":" << torrentsJson(snap)
        << ",\"contacts\":" << contactsJson(snap)
        << ",\"read_state\":" << readStateJson(snap)
        << ",\"fork_warnings\":" << forkWarningsJson(snap)
        << ",\"endorsements\":" << endorsementsArrayJson(snap, "", false)
        << ",\"endorsement_summary\":"
        << endorsementSummaryJson(snap, snap.identity_pk_hex)
        << ",\"posts\":" << postsJson(snap);
    if (full) {
        out << ",\"messages\":" << messagesJson(snap, 300)
            << ",\"activity\":" << activityJson(snap);
    }
    if (!snap.ok) {
        out << ",\"error\":" << quote(snap.error);
    }
    out << "}\n";
    return out.str();
}

HttpResponse htmlResponse()
{
    HttpResponse resp;
    resp.status = 200;
    resp.contentType = "text/html; charset=utf-8";
    resp.body = kWebUiHtml;
    resp.headers.emplace_back("Content-Security-Policy",
                              "default-src 'self'; style-src 'unsafe-inline'; script-src 'unsafe-inline'; media-src 'self' blob:; img-src 'self' data:");
    return resp;
}

bool jsonHasField(const HttpRequest &req, const std::string &json_key)
{
    /* Quick scan for a top-level key name in a JSON object. */
    const std::string needle = "\"" + json_key + "\"";
    return req.body.find(needle) != std::string::npos;
}

bool parseMediaInputs(const Value &body, std::vector<MediaInput> &out,
                      std::string &error)
{
    out.clear();
    const Value *media = body.get("media");
    if (!media)
        return true;
    if (!media->isArray()) {
        error = "media must be an array";
        return false;
    }
    if (media->array.size() > 10) {
        error = "too many media attachments (max 10)";
        return false;
    }
    for (const Value &item : media->array) {
        std::string path, name;
        if (item.isString()) {
            path = item.string;
        } else if (item.isObject()) {
            path = item.getString("path", "");
            name = item.getString("name", "");
        } else {
            error = "media entries must be file paths or {path,name} objects";
            return false;
        }
        if (path.empty()) {
            error = "media path must not be empty";
            return false;
        }
        if (name.empty()) {
            size_t slash = path.find_last_of('/');
            name = slash == std::string::npos ? path : path.substr(slash + 1);
        }
        name = sanitizeName(name);
        std::error_code ec;
        if (!std::filesystem::is_regular_file(path, ec)) {
            error = "media file not found on server: " + path;
            return false;
        }
        const uint64_t size = static_cast<uint64_t>(std::filesystem::file_size(path, ec));
        if (ec) {
            error = "cannot read media file: " + path;
            return false;
        }
        MediaInput in;
        in.path = path;
        in.name = name;
        in.mime = mediaMime(name);
        in.kind = mediaKind(name);
        in.size = size;
        out.push_back(std::move(in));
    }
    return true;
}

bool createMediaTorrents(p2pp_daemon_t *d, const std::vector<MediaInput> &inputs,
                         std::vector<MediaRef> &refs)
{
    refs.clear();
    for (const MediaInput &in : inputs) {
        char magnet[512] = {0};
        if (p2pp_torrent_create(d, in.path.c_str(), in.name.c_str(),
                                magnet, sizeof(magnet)) != 0 || !magnet[0])
            return false;
        uint8_t ih[20] = {0};
        char parsed_name[256] = {0};
        if (p2pp_parse_magnet(magnet, ih, parsed_name, sizeof(parsed_name)) != 0)
            return false;
        MediaRef ref;
        ref.infohash = hexEncode(ih, 20);
        ref.name = in.name;
        ref.mime = in.mime;
        ref.kind = in.kind;
        ref.size = in.size;
        refs.push_back(std::move(ref));
    }
    return true;
}

std::vector<std::string> parseFieldStringList(const Value &body,
                                               const std::string &field,
                                               const std::string &object_key = "")
{
    std::vector<std::string> out;
    const Value *v = body.get(field);
    if (!v)
        return out;
    if (v->isString()) {
        out.push_back(v->string);
    } else if (v->isArray()) {
        for (const Value &item : v->array) {
            if (item.isString()) {
                if (!item.string.empty())
                    out.push_back(item.string);
            } else if (item.isObject()) {
                std::string s = item.getString(object_key, "");
                if (s.empty() && object_key != "id")
                    s = item.getString("id", "");
                if (!s.empty())
                    out.push_back(s);
            }
        }
    }
    return out;
}

EmbeddedPostRef snapshotEmbedded(const PostItem &p)
{
    EmbeddedPostRef e;
    e.id = p.id;
    e.infohash = p.descriptor_infohash;
    e.author_pk_hex = p.author_pk_hex;
    e.author_name = p.self ? std::string() : p.author_name;
    e.timestamp = p.timestamp;
    e.text = p.text;
    for (const MediaItem &m : p.media) {
        MediaRef r;
        r.infohash = m.infohash;
        r.name = m.name;
        r.mime = m.mime;
        r.kind = m.kind;
        r.size = m.size;
        e.media.push_back(std::move(r));
    }
    return e;
}

} // namespace

HttpResponse handleApiRequest(const HttpRequest &req, Node &node, const ServerConfig &cfg)
{
    const std::string &path = req.path;
    const std::string &method = req.method;

    if (path == "/" && (method == "GET" || method == "HEAD")) {
        HttpResponse resp = htmlResponse();
        if (method == "HEAD")
            resp.suppressBody = true;
        return resp;
    }
    if (path == "/favicon.ico") {
        HttpResponse resp;
        resp.status = 204;
        resp.body.clear();
        return resp;
    }
    if (path == "/api/health" && method == "GET") {
        return jsonResponse(200, "{\"ok\":true,\"status\":\"ok\"}\n");
    }
    const bool control_path = path.rfind("/api/companion/control/", 0) == 0;
    if (control_path) {
        auto header = [&](const std::string &name) -> std::string {
            auto it = req.headers.find(name);
            return it == req.headers.end() ? std::string() : it->second;
        };
        std::string control_error;
        if (!node.companionControlVerify(req.method, req.path,
                                         header("x-peeria-timestamp"),
                                         header("x-peeria-nonce"),
                                         header("x-peeria-signature"),
                                         req.body,
                                         header("x-peeria-device-cert"),
                                         header("x-peeria-root-chain"),
                                         control_error))
            return jsonError(401, control_error);
    } else if (!authorized(req, cfg)) {
        return jsonError(401, "unauthorized: provide X-Peeria-Token or ?token=");
    }

    if (path == "/api/state" && method == "GET") {
        NodeSnapshot snap = node.snapshot();
        if (!snap.ok)
            return jsonError(503, snap.error);
        return jsonResponse(200, stateJson(snap, cfg, true,
                                           node.companionStatusJson(),
                                           node.mirrorStatusJson(),
                                           node.companionPresenceJson(),
                                           node.mailboxStatusJson(),
                                           node.devicesStatusJson()));
    }
    if (path == "/api/status" && method == "GET") {
        NodeSnapshot snap = node.snapshot();
        if (!snap.ok)
            return jsonError(503, snap.error);
        return jsonResponse(200, stateJson(snap, cfg, false,
                                           node.companionStatusJson(),
                                           node.mirrorStatusJson(),
                                           node.companionPresenceJson(),
                                           node.mailboxStatusJson(),
                                           node.devicesStatusJson()));
    }
    if (path == "/api/companion/status" && method == "GET") {
        return jsonResponse(200, "{\"ok\":true,\"companion\":" +
                                 node.companionStatusJson() +
                                 ",\"mirror\":" + node.mirrorStatusJson() +
                                 ",\"presence\":" + node.companionPresenceJson() +
                                 ",\"mailbox\":" + node.mailboxStatusJson() +
                                 ",\"directory\":" + node.companionDirectoryStatusJson() +
                                 "}\n");
    }
    if (path == "/api/companion/directory" && method == "GET") {
        return jsonResponse(200, "{\"ok\":true,\"directory\":" +
                                 node.companionDirectoryStatusJson() + "}\n");
    }
    if (path == "/api/devices" && method == "GET") {
        return jsonResponse(200, "{\"ok\":true,\"devices\":" +
                                 node.devicesStatusJson() + "}\n");
    }
    if (path == "/api/devices/directory" && method == "GET") {
        std::string directory_json, err;
        if (!node.deviceDirectoryJson(directory_json, err))
            return jsonError(404, err);
        return jsonResponse(200, directory_json + "\n");
    }
    if (path.rfind("/api/devices/pair/requests/", 0) == 0 && method == "GET") {
        const std::string request_id = path.substr(
            std::string("/api/devices/pair/requests/").size());
        std::string response, err;
        if (!node.devicePairRequestStatus(request_id, response, err))
            return jsonError(404, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/identity/root" && method == "GET") {
        std::string response, err;
        if (!node.identityRootStatus(response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/companion/mirror" && method == "GET") {
        return jsonResponse(200, "{\"ok\":true,\"mirror\":" +
                                 node.mirrorStatusJson() + "}\n");
    }
    if (path == "/api/companion/mailbox" && method == "GET") {
        return jsonResponse(200, "{\"ok\":true,\"presence\":" +
                                 node.companionPresenceJson() +
                                 ",\"mailbox\":" + node.mailboxStatusJson() + "}\n");
    }
    if (path == "/api/torrents" && method == "GET") {
        NodeSnapshot snap = node.snapshot();
        if (!snap.ok) return jsonError(503, snap.error);
        return jsonResponse(200, "{\"ok\":true,\"torrents\":" + torrentsJson(snap) + "}\n");
    }
    if (path == "/api/pins" && method == "GET") {
        return jsonResponse(200, "{\"ok\":true,\"pins\":" + node.pinsJson() + "}\n");
    }
    if (path == "/api/events" && method == "GET") {
        HttpResponse resp;
        resp.contentType = "text/event-stream; charset=utf-8";
        resp.headers.emplace_back("X-Accel-Buffering", "no");
        uint64_t since = node.streamSeq();
        auto hit = req.headers.find("last-event-id");
        if (hit != req.headers.end() && !hit->second.empty())
            since = std::strtoull(hit->second.c_str(), nullptr, 10);
        auto qit = req.query.find("since");
        if (qit != req.query.end() && !qit->second.empty())
            since = std::strtoull(qit->second.c_str(), nullptr, 10);
        resp.stream = [&node, since](const HttpResponse::StreamWriter &writer) mutable {
            const char retry[] = "retry: 1500\n\n";
            if (!writer(retry, sizeof(retry) - 1))
                return;
            uint64_t current = node.streamSeq();
            if (since > current) since = current;
            {
                std::ostringstream hello;
                hello << "event: hello\ndata: {\"seq\":" << current << "}\n\n";
                const std::string msg = hello.str();
                if (!writer(msg.data(), msg.size()))
                    return;
            }
            int idle_ticks = 0;
            for (;;) {
                uint64_t seq_now = 0;
                std::vector<StreamEvent> events =
                    node.waitStreamEvents(since, 1000, seq_now);
                for (const StreamEvent &ev : events) {
                    std::ostringstream msg;
                    msg << "id: " << ev.seq << "\nevent: " << ev.type
                        << "\ndata: " << ev.data << "\n\n";
                    const std::string text = msg.str();
                    if (!writer(text.data(), text.size()))
                        return;
                    since = ev.seq;
                    idle_ticks = 0;
                }
                if (events.empty()) {
                    idle_ticks++;
                    if (idle_ticks >= 1) {
                        const char keepalive[] = ": keepalive\n\n";
                        if (!writer(keepalive, sizeof(keepalive) - 1))
                            return;
                        idle_ticks = 0;
                    }
                }
                if (seq_now > since)
                    since = seq_now;
            }
        };
        return resp;
    }
    if (path == "/api/endorsements" && method == "GET") {
        NodeSnapshot snap = node.snapshot();
        if (!snap.ok)
            return jsonError(503, snap.error);
        std::string subject;
        auto sit = req.query.find("subject");
        if (sit != req.query.end())
            subject = lower(sit->second);
        if (!subject.empty() && !looksLikeHex(subject, 64))
            return jsonError(400, "subject must be 64 hexadecimal characters");
        std::ostringstream out;
        out << "{\"ok\":true,\"endorsements\":"
            << endorsementsArrayJson(snap, subject, true)
            << ",\"summary\":"
            << endorsementSummaryJson(snap, subject.empty() ? snap.identity_pk_hex : subject)
            << "}\n";
        return jsonResponse(200, out.str());
    }
    if (path.rfind("/api/endorsements/token/", 0) == 0 && method == "GET") {
        const std::string id = lower(path.substr(std::string("/api/endorsements/token/").size()));
        NodeSnapshot snap = node.snapshot();
        if (!snap.ok)
            return jsonError(503, snap.error);
        for (const EndorsementViewItem &e : snap.endorsements) {
            if (e.id == id) {
                return jsonOk("\"id\":" + quote(e.id) +
                              ",\"token\":" + quote(e.token) +
                              ",\"withdrawal_token\":" + quote(e.withdrawal_token));
            }
        }
        return jsonError(404, "endorsement not found");
    }

    if (path == "/api/contacts" && method == "GET") {
        NodeSnapshot snap = node.snapshot();
        if (!snap.ok) return jsonError(503, snap.error);
        return jsonResponse(200, "{\"ok\":true,\"contacts\":" + contactsJson(snap) +
                                 ",\"fork_warnings\":" + forkWarningsJson(snap) + "}\n");
    }
    if (path == "/api/feed" && method == "GET") {
        NodeSnapshot snap = node.snapshot();
        if (!snap.ok) return jsonError(503, snap.error);
        return jsonResponse(200, "{\"ok\":true,\"posts\":" + postsJson(snap) + "}\n");
    }
    if (path == "/api/catalog/feed" && method == "GET") {
        size_t limit = 50;
        uint64_t before_ts = 0;
        std::string before_id;
        std::vector<std::string> authors;
        auto bit = req.query.find("limit");
        if (bit != req.query.end() && !bit->second.empty())
            limit = static_cast<size_t>(std::strtoull(bit->second.c_str(), nullptr, 10));
        auto tit = req.query.find("before_ts");
        if (tit != req.query.end() && !tit->second.empty())
            before_ts = std::strtoull(tit->second.c_str(), nullptr, 10);
        auto iit = req.query.find("before_id");
        if (iit != req.query.end())
            before_id = lower(iit->second);
        auto ait = req.query.find("authors");
        if (ait != req.query.end() && !ait->second.empty()) {
            std::stringstream ss(ait->second);
            std::string item;
            while (std::getline(ss, item, ',')) {
                if (!item.empty())
                    authors.push_back(item);
            }
        }
        std::string response, err;
        if (!node.catalogFeedJson(limit, before_ts, before_id, authors,
                                  response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/catalog/content/status" && method == "GET") {
        std::string response, err;
        if (!node.contentStatusJson(response, err))
            return jsonError(503, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/workers" && method == "GET") {
        std::string response, err;
        if (!node.workersStatusJson(response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/workers/autoscale-plan" && method == "GET") {
        int cpw = 4, min_w = 1, max_w = 8;
        auto get_int = [&](const char *key, int def) {
            auto it = req.query.find(key);
            if (it == req.query.end() || it->second.empty())
                return def;
            return static_cast<int>(std::strtol(it->second.c_str(), nullptr, 10));
        };
        cpw = get_int("collections_per_worker", 4);
        min_w = get_int("min_workers", 1);
        max_w = get_int("max_workers", 8);
        std::string response, err;
        if (!node.workerAutoscalePlanJson(cpw, min_w, max_w, response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/workers/directory" && method == "GET") {
        std::string response, err;
        if (!node.workerDirectoryJson(response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/catalog/pins" && method == "GET") {
        return jsonResponse(200, "{\"ok\":true,\"pins\":" +
                                 node.catalogPinsJson() + "}\n");
    }
    if (path == "/api/catalog/collections" && method == "GET") {
        size_t limit = 100;
        auto lit = req.query.find("limit");
        if (lit != req.query.end() && !lit->second.empty())
            limit = static_cast<size_t>(
                std::strtoull(lit->second.c_str(), nullptr, 10));
        std::string response, err;
        if (!node.catalogCollectionsJson(limit, response, err))
            return jsonError(500, err);
        return jsonResponse(200, response);
    }
    if (path.rfind("/api/catalog/collections/", 0) == 0 &&
        (method == "GET" || method == "HEAD")) {
        const std::string prefix = "/api/catalog/collections/";
        const std::string rest = path.substr(prefix.size());
        const std::string placement_suffix = "/placement";
        if (rest.size() > placement_suffix.size() &&
            rest.compare(rest.size() - placement_suffix.size(),
                         placement_suffix.size(), placement_suffix) == 0) {
            const std::string id =
                lower(rest.substr(0, rest.size() - placement_suffix.size()));
            size_t replicas = 2;
            auto rit = req.query.find("replicas");
            if (rit != req.query.end() && !rit->second.empty())
                replicas = static_cast<size_t>(
                    std::strtoull(rit->second.c_str(), nullptr, 10));
            std::string response, err;
            if (!node.collectionPlacementJson(id, replicas, response, err))
                return jsonError(err == "no workers enrolled" ? 409 : 400, err);
            return jsonResponse(200, response);
        }
        const size_t files_pos = rest.find("/files/");
        if (files_pos != std::string::npos) {
            const std::string id = lower(rest.substr(0, files_pos));
            if (!peeria::catalog::isHex(id, 64))
                return jsonError(400, "collection id must be 64 hexadecimal characters");
            const std::string file_path =
                urlDecode(rest.substr(files_pos + std::string("/files/").size()));
            std::string local_path, mime, err;
            uint64_t size = 0;
            if (!node.catalogCollectionFileInfo(id, file_path, local_path,
                                                mime, size, err))
                return jsonError(404, err);
            HttpResponse resp;
            resp.status = 200;
            resp.contentType = mime;
            resp.filePath = local_path;
            resp.fileLength = size;
            if (method == "HEAD")
                resp.suppressBody = true;
            return resp;
        }
        const std::string id = lower(rest);
        if (!peeria::catalog::isHex(id, 64))
            return jsonError(400, "collection id must be 64 hexadecimal characters");
        std::string response, err;
        if (!node.catalogCollectionJson(id, response, err))
            return jsonError(err == "collection not found" ? 404 : 503, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/activity" && method == "GET") {
        NodeSnapshot snap = node.snapshot();
        if (!snap.ok) return jsonError(503, snap.error);
        return jsonResponse(200, "{\"ok\":true,\"activity\":" + activityJson(snap) + "}\n");
    }
    if (path == "/api/messages" && method == "GET") {
        NodeSnapshot snap = node.snapshot();
        if (!snap.ok) return jsonError(503, snap.error);
        std::string peer;
        auto it = req.query.find("peer");
        if (it != req.query.end())
            peer = lower(it->second);
        return jsonResponse(200, "{\"ok\":true,\"messages\":" +
                                 messagesJson(snap, 0, peer) + "}\n");
    }

    if (path == "/api/files" && method == "GET") {
        NodeSnapshot snap = node.snapshot();
        if (!snap.ok)
            return jsonError(503, snap.error);
        std::ostringstream out;
        out << "{\"ok\":true,\"folder\":" << quote(snap.auto_share_folder)
            << ",\"files\":[";
        bool first = true;
        if (snap.auto_share_enabled && !snap.auto_share_folder.empty()) {
            std::error_code ec;
            std::vector<std::filesystem::path> files;
            if (snap.auto_share_recursive) {
                for (auto it = std::filesystem::recursive_directory_iterator(
                         snap.auto_share_folder, ec);
                     !ec && it != std::filesystem::recursive_directory_iterator(); ++it) {
                    if (!it->is_regular_file(ec))
                        continue;
                    const std::string name = it->path().filename().string();
                    if (!name.empty() && name[0] == '.')
                        continue;
                    files.push_back(it->path());
                    if (files.size() >= 200)
                        break;
                }
            } else {
                for (auto it = std::filesystem::directory_iterator(
                         snap.auto_share_folder, ec);
                     !ec && it != std::filesystem::directory_iterator(); ++it) {
                    if (!it->is_regular_file(ec))
                        continue;
                    const std::string name = it->path().filename().string();
                    if (!name.empty() && name[0] == '.')
                        continue;
                    files.push_back(it->path());
                    if (files.size() >= 200)
                        break;
                }
            }
            std::sort(files.begin(), files.end());
            for (const auto &p : files) {
                std::error_code size_ec;
                const uint64_t size = static_cast<uint64_t>(
                    std::filesystem::file_size(p, size_ec));
                if (size_ec)
                    continue;
                const std::string name = p.filename().string();
                if (!first) out << ",";
                first = false;
                out << "{\"path\":" << quote(p.string())
                    << ",\"name\":" << quote(name)
                    << ",\"size\":" << size
                    << ",\"mime\":" << quote(mediaMime(name))
                    << ",\"kind\":" << quote(mediaKind(name))
                    << "}";
            }
        }
        out << "]}\n";
        return jsonResponse(200, out.str());
    }

    if (path.rfind("/api/media/", 0) == 0 && (method == "GET" || method == "HEAD")) {
        const std::string ih_hex = lower(path.substr(std::string("/api/media/").size()));
        if (!looksLikeHex(ih_hex, 40))
            return jsonError(404, "media not found");
        NodeSnapshot snap = node.snapshot();
        if (!snap.ok)
            return jsonError(503, snap.error);
        const TorrentItem *t = findTorrent(snap, ih_hex);
        if (!t || !t->is_seed || t->filepath.empty())
            return jsonError(404, "media not available yet");
        std::error_code ec;
        const uint64_t total = static_cast<uint64_t>(
            std::filesystem::file_size(t->filepath, ec));
        if (ec)
            return jsonError(404, "media file missing");
        uint64_t start = 0, end = total > 0 ? total - 1 : 0;
        bool partial = false;
        auto rit = req.headers.find("range");
        if (rit != req.headers.end() && total > 0) {
            const std::string &range = rit->second;
            if (range.rfind("bytes=", 0) == 0) {
                std::string spec = range.substr(6);
                size_t comma = spec.find(',');
                if (comma != std::string::npos)
                    spec = spec.substr(0, comma);
                size_t dash = spec.find('-');
                if (dash != std::string::npos) {
                    const std::string a = spec.substr(0, dash);
                    const std::string b = spec.substr(dash + 1);
                    try {
                        if (a.empty() && !b.empty()) {
                            uint64_t suffix = std::stoull(b);
                            if (suffix > total) suffix = total;
                            start = total - suffix;
                            end = total - 1;
                            partial = true;
                        } else if (!a.empty()) {
                            start = std::stoull(a);
                            if (start < total) {
                                end = b.empty() ? total - 1
                                                : std::min<uint64_t>(total - 1, std::stoull(b));
                                if (end >= start) partial = true;
                            }
                        }
                    } catch (...) {
                        partial = false;
                    }
                }
            }
        }
        if (partial && (start >= total || end < start))
            return jsonError(416, "range not satisfiable");
        HttpResponse resp;
        resp.status = partial ? 206 : 200;
        resp.contentType = mediaMime(t->name);
        resp.filePath = t->filepath;
        resp.fileOffset = partial ? start : 0;
        resp.fileLength = partial ? (end - start + 1) : total;
        resp.headers.emplace_back("Accept-Ranges", "bytes");
        if (partial) {
            resp.headers.emplace_back("Content-Range",
                "bytes " + std::to_string(start) + "-" + std::to_string(end) +
                "/" + std::to_string(total));
        }
        if (method == "HEAD")
            resp.suppressBody = true;
        return resp;
    }

    if (method != "POST")
        return jsonError(405, "method not allowed");

    /* Raw binary media upload for the parent-only mirror. */
    if (path.rfind("/api/companion/mirror/media/", 0) == 0) {
        const std::string ih = lower(path.substr(std::string("/api/companion/mirror/media/").size()));
        std::string name;
        auto it = req.query.find("name");
        if (it != req.query.end())
            name = it->second;
        std::string fields, err;
        if (!node.mirrorUploadMedia(ih, name, req.body, fields, err)) {
            if (err.find("quota") != std::string::npos)
                return jsonError(413, err);
            return jsonError(400, err);
        }
        return jsonOk(fields);
    }

    /* Raw signed post descriptor upload for the parent-only mirror. */
    if (path == "/api/companion/mirror/posts") {
        std::string fields, err;
        if (!node.mirrorUploadPost(req.body, fields, err))
            return jsonError(400, err);
        return jsonOk(fields);
    }

    /* Raw root-signed parent device directory upload (Phase 7.6 M2). */
    if (path == "/api/companion/directory") {
        std::string response, err;
        if (!node.companionAcceptDirectory(req.body, response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }

    Value body;
    std::string parse_error;
    if (!parseJsonBody(req, body, parse_error))
        return jsonError(400, parse_error);

    if (path == "/api/endorsements") {
        const std::string subject = lower(body.getString(
            "subject", body.getString("subject_pk", body.getString("pk", ""))));
        std::vector<std::pair<std::string, std::string>> claims;
        const Value *arr = body.get("claims");
        if (arr && arr->isArray()) {
            for (const Value &item : arr->array) {
                if (item.isString()) {
                    claims.emplace_back(item.string, "");
                } else if (item.isObject()) {
                    claims.emplace_back(item.getString("type", ""),
                                        item.getString("value", ""));
                }
            }
        }
        const int expires_days = static_cast<int>(body.getInt("expires_days", 730));
        const uint64_t seq = static_cast<uint64_t>(
            std::max<long long>(0, body.getInt("subject_chain_seq", 0)));
        std::string response, err;
        if (!node.createEndorsement(
                subject, claims, body.getString("note", ""),
                body.getString("visibility", "public"), expires_days,
                body.getString("subject_root", ""), seq, response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/endorsements/withdraw") {
        const std::string id = lower(body.getString(
            "id", body.getString("endorsement_id", "")));
        std::string response, err;
        if (!node.withdrawEndorsement(id, body.getString("reason", ""),
                                      response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }

    if (path == "/api/contacts") {
        const std::string pk_hex = lower(body.getString("pk", body.getString("public_key")));
        uint8_t pk[32];
        if (!parseHex(pk_hex, pk, 32))
            return jsonError(400, "pk must be 64 hexadecimal characters");
        const std::string name = body.getString("name", "");
        const bool auto_dl = !cfg.companion_enabled &&
                             (body.has("auto_download")
                                  ? body.getBool("auto_download")
                                  : node.backupAll());
        bool ok = node.callSync([&](p2pp_daemon_t *d) {
            p2pp_daemon_add_contact(d, pk, name.c_str());
            p2pp_daemon_set_contact_auto_download(d, pk, auto_dl ? 1 : 0);
        });
        if (!ok)
            return jsonError(503, "daemon unavailable");
        node.addActivity("contact", "Contact added: " +
                         (name.empty() ? pk_hex.substr(0, 8) : name));
        node.syncOwnDevices();
        return jsonOk();
    }

    if (path == "/api/peers/connect") {
        const std::string pk_hex = lower(body.getString("pk", body.getString("public_key")));
        uint8_t pk[32];
        if (!parseHex(pk_hex, pk, 32))
            return jsonError(400, "pk must be 64 hexadecimal characters");
        std::vector<std::pair<std::string, int>> endpoints;
        auto addEndpoint = [&](const std::string &raw) -> bool {
            size_t slash = raw.rfind(':');
            if (slash == std::string::npos || slash == 0 ||
                slash + 1 >= raw.size())
                return false;
            int p = std::atoi(raw.substr(slash + 1).c_str());
            if (p < 1 || p > 65535) return false;
            endpoints.emplace_back(raw.substr(0, slash), p);
            return true;
        };
        for (const char *field : {"endpoints", "addrs"}) {
            const Value *arr = body.get(field);
            if (!arr) continue;
            if (arr->isString()) {
                addEndpoint(arr->string);
            } else if (arr->isArray()) {
                for (const Value &item : arr->array) {
                    if (item.isString()) {
                        addEndpoint(item.string);
                    } else if (item.isObject()) {
                        const std::string host = item.getString(
                            "host", item.getString("ip", item.getString("addr", "")));
                        int port = static_cast<int>(item.getInt("port", 0));
                        if (!host.empty() && port < 1) addEndpoint(host);
                        else if (!host.empty() && port >= 1 && port <= 65535)
                            endpoints.emplace_back(host, port);
                    }
                }
            }
        }
        std::string host = body.getString("host", body.getString("ip", ""));
        int port = static_cast<int>(body.getInt("port", 0));
        const std::string addr = body.getString("addr", "");
        if (!addr.empty() && addEndpoint(addr)) {
            host.clear();
            port = 0;
        } else if (!host.empty() && port >= 1 && port <= 65535) {
            endpoints.emplace_back(host, port);
        }
        const std::string device_hex = lower(body.getString("device_pk", ""));
        if (endpoints.empty() && !looksLikeHex(device_hex, 64)) {
            if (!addr.empty() && host.empty())
                return jsonError(400, "addr must be host:port");
            return jsonError(400, "host/ip and port, device_pk, or endpoints are required");
        }
        int rc = -1;
        std::string last_error;
        bool ok = node.callSync([&](p2pp_daemon_t *d) {
            if (endpoints.empty()) {
                uint8_t dev_pk[32];
                if (!parseHex(device_hex, dev_pk, 32))
                    return;
                rc = p2pp_daemon_connect_device(d, pk, dev_pk);
                if (rc != 0) last_error = "failed to resolve device endpoint";
                return;
            }
            for (const auto &ep : endpoints) {
                int r = p2pp_daemon_connect_contact_addr(
                    d, pk, ep.first.c_str(), static_cast<uint16_t>(ep.second));
                if (r == 0) rc = 0;
                else if (rc != 0) last_error = "failed to connect to " + ep.first;
            }
        });
        if (!ok)
            return jsonError(503, "daemon unavailable");
        if (rc != 0)
            return jsonError(502, last_error.empty()
                                      ? "failed to initiate connection to contact"
                                      : last_error);
        node.addActivity("contact", "Connecting to contact " + pk_hex.substr(0, 8));
        return jsonOk();
    }

    if (path == "/api/companion/pair/start") {
        std::string response;
        std::string err;
        if (!node.companionPairStart(response, err))
            return jsonError(400, err);
        return jsonResponse(200, response + "\n");
    }

    if (path == "/api/companion/pair") {
        std::string err;
        if (!node.companionCompletePairing(body, err))
            return jsonError(400, err);
        return jsonOk();
    }

    if (path == "/api/companion/unpair") {
        std::string err;
        if (!node.companionUnpair(err))
            return jsonError(400, err);
        return jsonOk();
    }

    if (path == "/api/companion/mirror/unpin") {
        const std::string post_id = body.getString("post_id", "");
        const std::string infohash = lower(body.getString("infohash", ""));
        const bool all = body.getBool("all", false);
        std::string err;
        if (!node.mirrorUnpin(post_id, infohash, all, err))
            return jsonError(400, err);
        return jsonOk();
    }

    if (path == "/api/companion/control/heartbeat") {
        node.companionRecordHeartbeat();
        return jsonResponse(200, "{\"ok\":true,\"presence\":" +
                                 node.companionPresenceJson() +
                                 ",\"mailbox\":" + node.mailboxStatusJson() + "}\n");
    }
    if (path == "/api/companion/control/poll") {
        size_t limit = static_cast<size_t>(std::max<long long>(0, body.getInt("limit", 100)));
        return jsonResponse(200, "{\"ok\":true,\"presence\":" +
                                 node.companionPresenceJson() +
                                 ",\"mailbox\":" + node.mailboxPollJson(limit) + "}\n");
    }
    if (path == "/api/companion/control/ack") {
        std::vector<std::string> ids;
        if (const peeria::json::Value *arr = body.get("ids")) {
            if (arr->isArray())
                for (const auto &v : arr->array)
                    if (v.isString() && !v.string.empty())
                        ids.push_back(v.string);
        }
        size_t acked = 0;
        if (!node.mailboxAck(ids, acked))
            return jsonError(503, "mailbox unavailable");
        return jsonResponse(200, "{\"ok\":true,\"acked\":" + std::to_string(acked) +
                                 ",\"mailbox\":" + node.mailboxStatusJson() + "}\n");
    }
    if (path == "/api/companion/control/status") {
        return jsonResponse(200, "{\"ok\":true,\"companion\":" +
                                 node.companionStatusJson() +
                                 ",\"mirror\":" + node.mirrorStatusJson() +
                                 ",\"presence\":" + node.companionPresenceJson() +
                                 ",\"mailbox\":" + node.mailboxStatusJson() + "}\n");
    }
    if (path == "/api/devices/pair/start") {
        std::string response, err;
        if (!node.devicePairStart(response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/devices/pair/request") {
        std::string response, err;
        if (!node.devicePairRequest(
                body.getString("code", ""), body.getString("device_pk", ""),
                body.getString("name", ""), body.getString("kind", "desktop"),
                response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/devices/pair/approve") {
        std::string response, err;
        if (!node.devicePairApprove(body.getString("request_id", ""),
                                    response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/devices/pair/reject") {
        std::string response, err;
        if (!node.devicePairReject(body.getString("request_id", ""),
                                   response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/devices/renew") {
        std::string response, err;
        const int days = static_cast<int>(body.getInt("expires_days", 540));
        if (!node.deviceRenew(lower(body.getString("serial", "")), days,
                              response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/devices/revoke") {
        std::string response, err;
        if (!node.deviceRevoke(lower(body.getString("serial", "")),
                               response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/devices/rotate") {
        std::string response, err;
        if (!node.deviceRotate(lower(body.getString("serial", "")),
                               lower(body.getString("device_pk", "")),
                               response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/identity/root/rotate") {
        std::string response, err;
        if (!node.identityRotateRoot(body.getString("reason", "planned"),
                                     response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/identity/root/witness") {
        std::string response, err;
        std::string token = body.getString("witness",
                                           body.getString("token", ""));
        if (!node.identityAddWitness(token, response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/identity/backup") {
        std::string response, err;
        if (!node.identityBackup(body.getString("passphrase", ""),
                                 response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/companion/control/revoke") {
        const std::string selector = body.getString(
            "fingerprint",
            body.getString("ssh_public_key", body.getString("ssh_key", "")));
        bool removed = false;
        std::string err;
        if (!node.companionRevokeDevice(selector, removed, err))
            return jsonError(400, err);
        return jsonResponse(200, "{\"ok\":true,\"removed\":" +
                                 std::string(removed ? "true" : "false") +
                                 ",\"companion\":" + node.companionStatusJson() + "}\n");
    }
    if (path == "/api/companion/devices/revoke") {
        const std::string selector = body.getString(
            "fingerprint",
            body.getString("ssh_public_key", body.getString("ssh_key", "")));
        bool removed = false;
        std::string err;
        if (!node.companionRevokeDevice(selector, removed, err))
            return jsonError(400, err);
        return jsonResponse(200, "{\"ok\":true,\"removed\":" +
                                 std::string(removed ? "true" : "false") +
                                 ",\"companion\":" + node.companionStatusJson() + "}\n");
    }

    if (path == "/api/contacts/remove") {
        const std::string pk_hex = lower(body.getString("pk", body.getString("public_key")));
        uint8_t pk[32];
        if (!parseHex(pk_hex, pk, 32))
            return jsonError(400, "pk must be 64 hexadecimal characters");
        bool ok = node.callSync([&](p2pp_daemon_t *d) {
            p2pp_daemon_remove_contact(d, pk);
        });
        if (!ok)
            return jsonError(503, "daemon unavailable");
        node.addActivity("contact", "Contact removed: " + pk_hex.substr(0, 8));
        node.syncOwnDevices();
        return jsonOk();
    }

    if (path == "/api/contacts/auto-download") {
        const std::string pk_hex = lower(body.getString("pk", body.getString("public_key")));
        uint8_t pk[32];
        if (!parseHex(pk_hex, pk, 32))
            return jsonError(400, "pk must be 64 hexadecimal characters");
        const bool enabled = body.getBool("enabled", false);
        if (cfg.companion_enabled && enabled)
            return jsonError(400, "auto-download is disabled in companion mode");
        bool ok = node.callSync([&](p2pp_daemon_t *d) {
            p2pp_daemon_set_contact_auto_download(d, pk, enabled ? 1 : 0);
        });
        if (!ok)
            return jsonError(503, "daemon unavailable");
        return jsonOk();
    }

    if (path == "/api/messages/read") {
        const std::string peer_hex = lower(body.getString("peer", body.getString("pk")));
        const uint64_t ts = static_cast<uint64_t>(body.getInt("timestamp", 0));
        if (!node.markMessagesRead(peer_hex, ts))
            return jsonError(400, "peer must be 64 hexadecimal characters");
        NodeSnapshot snap = node.snapshot();
        return jsonOk("\"read_state\":" + readStateJson(snap));
    }

    if (path == "/api/messages") {
        const std::string peer_hex = lower(body.getString("peer", body.getString("pk")));
        uint8_t pk[32];
        if (!parseHex(peer_hex, pk, 32))
            return jsonError(400, "peer must be 64 hexadecimal characters");
        const std::string text = body.getString("text", "");
        std::vector<MediaInput> media_inputs;
        if (!parseMediaInputs(body, media_inputs, parse_error))
            return jsonError(400, parse_error);
        if (text.empty() && media_inputs.empty())
            return jsonError(400, "text or media is required");

        std::vector<MediaRef> refs;
        for (const MediaInput &in : media_inputs) {
            peeria::catalog::ContentFileSource src;
            const std::string safe = sanitizeName(in.name);
            src.path = "media/" + safe;
            src.source_path = in.path;
            src.mime = in.mime;
            src.kind = in.kind;
            std::string response, err;
            if (!node.publishCatalogCollectionLocal(in.name, {src}, response,
                                                    err))
                return jsonError(400, err);
            Value parsed;
            if (!peeria::json::parse(response, parsed) || !parsed.isObject())
                return jsonError(500, "invalid catalog collection response");
            const std::string id = parsed.getString("id", "");
            if (!peeria::catalog::isHex(id, 64))
                return jsonError(500, "invalid catalog collection id");
            MediaRef ref;
            ref.collection = id;
            ref.path = src.path;
            ref.name = in.name;
            ref.size = in.size;
            ref.mime = in.mime;
            ref.kind = in.kind;
            refs.push_back(std::move(ref));
        }
        const std::string payload = refs.empty()
            ? text
            : buildMessagePayload(text, refs);
        int send_rc = -1;
        bool ok = node.callSync([&](p2pp_daemon_t *d) {
            std::string wire = payload;
            if (p2pp_daemon_should_sign_v4(d)) {
                const uint8_t *root_pk = p2pp_daemon_get_identity_pk(d);
                char cert_token[1024] = {0};
                if (!root_pk ||
                    p2pp_daemon_get_device_cert_token(d, cert_token,
                                                      sizeof(cert_token)) != 0) {
                    send_rc = -2;
                    return;
                }
                const std::string root_hex = hexEncode(root_pk, 32);
                wire = buildSignedEnvelopeJson(d, "message", root_hex,
                                               cert_token, payload);
                if (wire.empty()) {
                    send_rc = -2;
                    return;
                }
            }
            send_rc = p2pp_send_message(d, pk, wire.data(), wire.size());
        });
        if (!ok)
            return jsonError(503, "daemon unavailable");
        if (send_rc != 0)
            return jsonError(500, "failed to queue message");
        node.recordOutgoingMessage(peer_hex, payload);
        return jsonOk();
    }

    if (path == "/api/posts/react") {
        const std::string post_id = body.getString("post_id", "");
        const std::string post_ih = lower(body.getString("infohash",
                                        body.getString("post_infohash", "")));
        if (post_id.empty() && post_ih.empty())
            return jsonError(400, "post_id or infohash is required");
        NodeSnapshot snap = node.snapshot();
        if (!snap.ok)
            return jsonError(503, snap.error);
        const PostItem *target = nullptr;
        for (const PostItem &p : snap.posts) {
            if ((!post_id.empty() && (p.id == post_id || p.descriptor_infohash == post_id)) ||
                (!post_ih.empty() && p.descriptor_infohash == post_ih)) {
                target = &p;
                break;
            }
        }
        if (!target)
            return jsonError(404, "post not found");
        const std::string reaction = body.getString("reaction", "");
        const bool remove = body.getBool("remove", false);
        std::string err;
        if (!node.reactToPost(target->id.empty() ? target->descriptor_infohash : target->id,
                              target->author_pk_hex, reaction, remove, err))
            return jsonError(503, err);
        return jsonOk();
    }

    if (path == "/api/workers" && method == "POST") {
        Value wbody;
        std::string wparse_error;
        if (!parseJsonBody(req, wbody, wparse_error))
            return jsonError(400, wparse_error);
        std::string response, err;
        if (!node.enrollWorker(wbody, response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/workers/remove" && method == "POST") {
        Value wbody;
        std::string wparse_error;
        if (!parseJsonBody(req, wbody, wparse_error))
            return jsonError(400, wparse_error);
        const std::string id = wbody.getString("id", "");
        std::string response, err;
        if (!node.removeWorker(id, response, err))
            return jsonError(err == "worker not found" ? 404 : 400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/catalog/posts" && method == "POST") {
        if (cfg.companion_enabled)
            return jsonError(403, "companion mode cannot publish catalog posts");
        Value cbody;
        std::string cparse_error;
        if (!parseJsonBody(req, cbody, cparse_error))
            return jsonError(400, cparse_error);
        const std::string text = cbody.getString("text", "");
        const std::string repost_of = cbody.getString("repost_of", "");
        std::vector<peeria::catalog::FeedMediaRef> media;
        if (const Value *mv = cbody.get("media")) {
            if (!mv->isArray())
                return jsonError(400, "media must be an array");
            for (const Value &item : mv->array) {
                if (!item.isObject())
                    return jsonError(400, "media entries must be objects");
                peeria::catalog::FeedMediaRef ref;
                ref.collection = lower(item.getString("collection", ""));
                ref.path = item.getString("path", "");
                ref.name = item.getString("name", "");
                ref.size = static_cast<uint64_t>(item.getInt("size", 0));
                ref.mime = item.getString("mime", "application/octet-stream");
                ref.kind = item.getString("kind", "file");
                if (!peeria::catalog::isHex(ref.collection, 64) ||
                    ref.path.empty() || ref.name.empty())
                    return jsonError(400, "invalid catalog media reference");
                media.push_back(std::move(ref));
            }
        }
        if (text.empty() && media.empty() && repost_of.empty())
            return jsonError(400, "text, media or repost_of is required");
        std::string response, err;
        if (!node.publishCatalogPost(text, media, repost_of, response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/catalog/reactions" && method == "POST") {
        if (cfg.companion_enabled)
            return jsonError(403, "companion mode cannot publish catalog reactions");
        Value rbody;
        std::string rparse_error;
        if (!parseJsonBody(req, rbody, rparse_error))
            return jsonError(400, rparse_error);
        const std::string post_id = rbody.getString("post_id", "");
        const std::string reaction = rbody.getString("reaction", "");
        const bool remove = rbody.getBool("remove", false);
        std::string response, err;
        if (!node.publishCatalogReaction(post_id, reaction, remove, response,
                                         err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/catalog/profile" && method == "POST") {
        if (cfg.companion_enabled)
            return jsonError(403, "companion mode cannot publish catalog profiles");
        Value pbody;
        std::string pparse_error;
        if (!parseJsonBody(req, pbody, pparse_error))
            return jsonError(400, pparse_error);
        std::string response, err;
        if (!node.publishCatalogProfile(pbody.getString("name", ""),
                                        response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/catalog/collections" && method == "POST") {
        std::string response, err;
        if (!node.importCatalogCollectionRaw(req.body, response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path.rfind("/api/catalog/collections/", 0) == 0 && method == "POST") {
        const std::string prefix = "/api/catalog/collections/";
        const std::string rest = path.substr(prefix.size());
        const std::string pin_suffix = "/pin";
        if (rest.size() > pin_suffix.size() &&
            rest.compare(rest.size() - pin_suffix.size(), pin_suffix.size(),
                         pin_suffix) == 0) {
            const std::string id = lower(rest.substr(0, rest.size() - pin_suffix.size()));
            if (!peeria::catalog::isHex(id, 64))
                return jsonError(400, "collection id must be 64 hexadecimal characters");
            bool pinned = true;
            if (!req.body.empty()) {
                Value pbody;
                std::string pparse_error;
                if (!parseJsonBody(req, pbody, pparse_error))
                    return jsonError(400, pparse_error);
                if (pbody.has("pinned"))
                    pinned = pbody.getBool("pinned", true);
                else
                    pinned = !pbody.getBool("remove", false);
            }
            std::string response, err;
            if (!node.setCatalogCollectionPinned(id, pinned, response, err))
                return jsonError(err == "collection not found" ? 404 : 400, err);
            return jsonResponse(200, response);
        }
        const std::string suffix = "/fetch";
        if (rest.size() > suffix.size() &&
            rest.compare(rest.size() - suffix.size(), suffix.size(), suffix) == 0) {
            const std::string id = lower(rest.substr(0, rest.size() - suffix.size()));
            if (!peeria::catalog::isHex(id, 64))
                return jsonError(400, "collection id must be 64 hexadecimal characters");
            std::vector<std::string> files;
            if (!req.body.empty()) {
                Value fbody;
                std::string fparse_error;
                if (!parseJsonBody(req, fbody, fparse_error))
                    return jsonError(400, fparse_error);
                if (const Value *fv = fbody.get("files")) {
                    if (!fv->isArray())
                        return jsonError(400, "files must be an array");
                    for (const Value &item : fv->array) {
                        if (!item.isString())
                            return jsonError(400, "files entries must be strings");
                        files.push_back(item.string);
                    }
                }
            }
            std::string response, err;
            if (!node.fetchCatalogCollectionContent(id, files, response, err))
                return jsonError(400, err);
            return jsonResponse(200, response);
        }
    }

    if (path == "/api/catalog/collections/folder" && method == "POST") {
        if (cfg.companion_enabled)
            return jsonError(403, "companion mode cannot share collections");
        Value fbody;
        std::string fparse_error;
        if (!parseJsonBody(req, fbody, fparse_error))
            return jsonError(400, fparse_error);
        const std::string folder = fbody.getString("folder", "");
        if (folder.empty())
            return jsonError(400, "folder is required");
        const bool recursive = fbody.getBool("recursive", false);
        const std::string title = fbody.getString("title", "");
        const size_t max_files = static_cast<size_t>(
            std::max<long long>(0, fbody.getInt("max_files", 64)));
        const uint64_t max_bytes = static_cast<uint64_t>(
            std::max<long long>(0, fbody.getInt("max_bytes",
                                                 1024LL * 1024 * 1024)));
        std::string response, err;
        if (!node.publishCatalogCollectionsFromFolder(
                folder, recursive, title, max_files, max_bytes, response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/catalog/collections/local" && method == "POST") {
        if (cfg.companion_enabled)
            return jsonError(403, "companion mode cannot create collections");
        Value cbody;
        std::string cparse_error;
        if (!parseJsonBody(req, cbody, cparse_error))
            return jsonError(400, cparse_error);
        const std::string title = cbody.getString("title", "");
        const Value *files = cbody.get("files");
        if (!files || !files->isArray() || files->array.empty())
            return jsonError(400, "files array is required");
        std::vector<peeria::catalog::ContentFileSource> sources;
        for (const Value &fv : files->array) {
            if (!fv.isObject())
                return jsonError(400, "file entries must be objects");
            const std::string source_path = fv.getString("path", "");
            if (source_path.empty())
                return jsonError(400, "file path is required");
            std::string collection_path = fv.getString("collection_path", "");
            std::string name = fv.getString("name", "");
            if (collection_path.empty()) {
                if (name.empty()) {
                    const size_t slash = source_path.rfind('/');
                    name = slash == std::string::npos
                               ? source_path
                               : source_path.substr(slash + 1);
                }
                collection_path = name;
            }
            if (name.empty()) {
                const size_t slash = collection_path.rfind('/');
                name = slash == std::string::npos
                           ? collection_path
                           : collection_path.substr(slash + 1);
            }
            std::string mime = fv.getString("mime", "");
            std::string kind = fv.getString("kind", "");
            if (mime.empty())
                mime = mediaMime(name);
            if (kind.empty())
                kind = mediaKind(name);
            sources.push_back({collection_path, source_path, mime, kind});
        }
        std::string response, err;
        if (!node.publishCatalogCollectionLocal(title, sources, response, err))
            return jsonError(400, err);
        return jsonResponse(200, response);
    }

    if (path == "/api/posts") {
        if (cfg.companion_enabled)
            return jsonError(403, "companion mode only mirrors signed posts from its paired parent; use /api/companion/mirror/posts");
        const std::string text = body.getString("text", "");
        std::vector<MediaInput> media_inputs;
        if (!parseMediaInputs(body, media_inputs, parse_error))
            return jsonError(400, parse_error);
        const std::vector<std::string> attach_media =
            parseFieldStringList(body, "attach_media", "infohash");
        const std::vector<std::string> attach_posts =
            parseFieldStringList(body, "attach_posts", "id");
        const std::string repost_of = body.getString("repost_of", "");
        std::string repost_infohash = lower(body.getString("repost_infohash", ""));
        const bool needs_snapshot = !attach_posts.empty() || !repost_of.empty();

        NodeSnapshot snap;
        if (needs_snapshot) {
            snap = node.snapshot();
            if (!snap.ok)
                return jsonError(503, snap.error);
        }
        auto findPost = [&](const std::string &ref) -> const PostItem * {
            const std::string low = lower(ref);
            for (const PostItem &p : snap.posts) {
                if (p.id == ref || lower(p.id) == low ||
                    p.descriptor_infohash == ref || p.descriptor_infohash == low)
                    return &p;
            }
            return nullptr;
        };
        std::vector<EmbeddedPostRef> embedded;
        const PostItem *repost_target = nullptr;
        if (!repost_of.empty()) {
            repost_target = findPost(repost_of);
            if (!repost_target)
                return jsonError(400, "repost_of post not found");
            if (repost_infohash.empty())
                repost_infohash = repost_target->descriptor_infohash;
            embedded.push_back(snapshotEmbedded(*repost_target));
        }
        for (const std::string &ref : attach_posts) {
            const PostItem *p = findPost(ref);
            if (!p)
                return jsonError(400, "attached post not found: " + ref);
            bool dup = false;
            for (const EmbeddedPostRef &e : embedded) {
                if ((!e.infohash.empty() && e.infohash == p->descriptor_infohash) ||
                    (!e.id.empty() && e.id == p->id)) {
                    dup = true;
                    break;
                }
            }
            if (!dup)
                embedded.push_back(snapshotEmbedded(*p));
        }
        if (text.empty() && media_inputs.empty() && attach_media.empty() && embedded.empty())
            return jsonError(400, "text, media or attached items are required");

        bool created_ok = true;
        std::string created_error;
        std::string post_id;
        std::string descriptor_infohash;
        std::string descriptor_magnet;
        const std::string author_pk_hex = node.identityPkHex();

        bool ok = node.callSync([&](p2pp_daemon_t *d) {
            std::vector<MediaRef> refs;
            if (!createMediaTorrents(d, media_inputs, refs)) {
                created_ok = false;
                created_error = "failed to seed one of the media files";
                return;
            }
            if (!attach_media.empty()) {
                p2pp_torrent_info_t tors[128];
                int nt = 0;
                if (p2pp_daemon_list_torrents(d, tors, 128, &nt) != 0)
                    nt = 0;
                for (const std::string &raw_ih : attach_media) {
                    const std::string ih = lower(raw_ih);
                    if (!looksLikeHex(ih, 40)) {
                        created_ok = false;
                        created_error = "invalid attached media infohash";
                        return;
                    }
                    bool dup = false;
                    for (const MediaRef &r : refs)
                        if (r.infohash == ih) dup = true;
                    if (dup)
                        continue;
                    const p2pp_torrent_info_t *found = nullptr;
                    for (int i = 0; i < nt; ++i) {
                        if (hexEncode(tors[i].infohash, 20) == ih) {
                            found = &tors[i];
                            break;
                        }
                    }
                    if (!found || !found->is_seed || found->is_profile) {
                        created_ok = false;
                        created_error = "attached media is not available/seeding: " + ih;
                        return;
                    }
                    MediaRef ref;
                    ref.infohash = ih;
                    ref.name = found->name;
                    ref.mime = mediaMime(ref.name);
                    ref.kind = mediaKind(ref.name);
                    ref.size = found->total_size;
                    refs.push_back(std::move(ref));
                }
            }
            ParsedPost post;
            post.id = makePostId();
            post.author_pk_hex = author_pk_hex;
            post.root_pk_hex = author_pk_hex;
            post.timestamp = static_cast<uint64_t>(std::time(nullptr));
            post.text = text;
            post.media = refs;
            post.repost_of = repost_of;
            post.repost_infohash = repost_infohash;
            post.embedded = embedded;
            std::string signing_bytes;
            if (p2pp_daemon_should_sign_v4(d)) {
                const uint8_t *dev_pk = p2pp_daemon_get_device_pk(d);
                const uint8_t *root_pk = p2pp_daemon_get_root_pk(d);
                char cert_token[1024] = {0};
                if (!dev_pk || !root_pk ||
                    p2pp_daemon_get_device_cert_token(d, cert_token,
                                                      sizeof(cert_token)) != 0) {
                    created_ok = false;
                    created_error = "device certificate unavailable";
                    return;
                }
                post.version = 4;
                post.root_pk_hex = hexEncode(root_pk, 32);
                post.device_pk_hex = hexEncode(dev_pk, 32);
                post.device_cert_token = cert_token;
                const size_t chain_count = p2pp_daemon_root_chain_count(d);
                for (size_t i = 0; i < chain_count; i++) {
                    char tok[1024] = {0};
                    if (p2pp_daemon_root_chain_token(d, i, tok, sizeof(tok)) == 0)
                        post.root_chain_tokens.emplace_back(tok);
                }
                signing_bytes = postSigningBytesV4(post);
            } else {
                post.version = 3;
                signing_bytes = postSigningBytes(post);
            }
            uint8_t signature[64] = {0};
            if (p2pp_daemon_sign(d,
                                 reinterpret_cast<const unsigned char *>(signing_bytes.data()),
                                 signing_bytes.size(), signature) != 0) {
                created_ok = false;
                created_error = "failed to sign post descriptor";
                return;
            }
            post.sig_hex = hexEncode(signature, sizeof(signature));
            const std::string descriptor = buildPostJson(post);

            std::error_code ec;
            const std::string posts_dir = cfg.data_dir + "/posts";
            std::filesystem::create_directories(posts_dir, ec);
            const std::string filename = "peeria-post-" + post.id + ".json";
            const std::string filepath = posts_dir + "/" + filename;
            {
                std::ofstream f(filepath, std::ios::binary | std::ios::trunc);
                if (!f) {
                    created_ok = false;
                    created_error = "cannot write post descriptor";
                    return;
                }
                f << descriptor;
            }
            char magnet[512] = {0};
            if (p2pp_torrent_create(d, filepath.c_str(), filename.c_str(),
                                    magnet, sizeof(magnet)) != 0 || !magnet[0]) {
                created_ok = false;
                created_error = "failed to seed post descriptor";
                return;
            }
            uint8_t ih[20] = {0};
            char pname[256] = {0};
            if (p2pp_parse_magnet(magnet, ih, pname, sizeof(pname)) != 0) {
                created_ok = false;
                created_error = "invalid post magnet";
                return;
            }
            post_id = post.id;
            descriptor_infohash = hexEncode(ih, 20);
            descriptor_magnet = magnet;
        });
        if (!ok)
            return jsonError(503, "daemon unavailable");
        if (!created_ok)
            return jsonError(400, created_error);
        if (repost_target) {
            node.notePostReshare(repost_target->id.empty()
                                     ? repost_target->descriptor_infohash
                                     : repost_target->id,
                                 repost_target->author_pk_hex, descriptor_infohash);
        }
        node.addActivity("post", repost_target ? "Shared a post"
                                               : (text.empty()
                                                      ? "New post shared"
                                                      : "New post: " + text.substr(0, 60)));
        node.syncOwnDevices();
        return jsonOk("\"post_id\":" + quote(post_id) +
                      ",\"infohash\":" + quote(descriptor_infohash) +
                      ",\"magnet\":" + quote(descriptor_magnet));
    }

    if (path == "/api/download") {
        std::string magnet = body.getString("magnet", "");
        std::string infohash = lower(body.getString("infohash", ""));
        std::string name = body.getString("name", "");
        std::string sender_hex = lower(body.getString("sender_pk", ""));
        if (magnet.empty() && !infohash.empty()) {
            uint8_t tmp[20];
            if (!parseHex(infohash, tmp, 20))
                return jsonError(400, "infohash must be 40 hexadecimal characters");
            magnet = "magnet:?xt=urn:btih:" + infohash;
            if (!name.empty())
                magnet += "&dn=" + urlEncode(name);
        }
        if (magnet.empty())
            return jsonError(400, "magnet or infohash is required");

        uint8_t ih[20] = {0};
        char parsed_name[256] = {0};
        if (p2pp_parse_magnet(magnet.c_str(), ih, parsed_name, sizeof(parsed_name)) != 0)
            return jsonError(400, "invalid magnet link");
        const std::string ih_hex = hexEncode(ih, 20);
        if (name.empty())
            name = parsed_name[0] ? parsed_name : ih_hex.substr(0, 16);

        uint8_t sender[32] = {0};
        const bool has_sender = parseHex(sender_hex, sender, 32);
        int rc = -1;
        bool ok = node.callSync([&](p2pp_daemon_t *d) {
            if (has_sender)
                rc = p2pp_download_from(d, sender, magnet.c_str(), nullptr, nullptr);
            else
                rc = p2pp_download(d, magnet.c_str(), nullptr, nullptr);
        });
        if (!ok)
            return jsonError(503, "daemon unavailable");
        if (rc != 0)
            return jsonError(400, "failed to start download");
        node.addActivity("download", "Added download: " + name);
        return jsonOk("\"infohash\":" + quote(ih_hex) + ",\"name\":" + quote(name));
    }

    if (path == "/api/torrents/pin") {
        const std::string ih_hex = lower(body.getString("infohash", ""));
        const bool pinned = body.has("pinned")
                                ? body.getBool("pinned", true)
                                : !body.getBool("remove", false);
        std::string response, err;
        if (!node.setTorrentPinned(ih_hex, pinned, response, err))
            return jsonError(err == "torrent not found" ? 404 : 400, err);
        return jsonResponse(200, response);
    }
    if (path == "/api/cache/prune") {
        std::string response, err;
        if (!node.pruneCache(response, err))
            return jsonError(503, err);
        return jsonResponse(200, response);
    }

    if (path == "/api/torrents/remove") {
        const std::string ih_hex = lower(body.getString("infohash", ""));
        uint8_t ih[20];
        if (!parseHex(ih_hex, ih, 20))
            return jsonError(400, "infohash must be 40 hexadecimal characters");
        const bool delete_file = body.getBool("delete_file", false);
        const bool force = body.getBool("force", false);
        if (!force && node.isTorrentPinned(ih_hex))
            return jsonError(400, "torrent is pinned; unpin it first or pass force=true");
        bool ok = node.callSync([&](p2pp_daemon_t *d) {
            p2pp_daemon_remove_torrent(d, ih, delete_file ? 1 : 0);
        });
        if (!ok)
            return jsonError(503, "daemon unavailable");
        return jsonOk();
    }

    if (path == "/api/share") {
        if (cfg.companion_enabled)
            return jsonError(403, "file sharing is disabled in companion mode; mirror signed parent posts instead");
        const std::string file_path = body.getString("path", "");
        if (file_path.empty())
            return jsonError(400, "path is required");
        std::string name = sanitizeName(body.getString("name", ""));
        if (name == "file" && !body.has("name")) {
            size_t slash = file_path.find_last_of('/');
            name = sanitizeName(slash == std::string::npos ? file_path
                                                           : file_path.substr(slash + 1));
        }
        std::error_code ec;
        if (!std::filesystem::is_regular_file(file_path, ec))
            return jsonError(400, "file not found on the server: " + file_path);
        std::string magnet;
        bool created = false;
        bool ok = node.callSync([&](p2pp_daemon_t *d) {
            char buf[512] = {0};
            int rc = p2pp_torrent_create(d, file_path.c_str(), name.c_str(),
                                         buf, sizeof(buf));
            if (rc == 0 && buf[0]) {
                created = true;
                magnet = buf;
            }
        });
        if (!ok)
            return jsonError(503, "daemon unavailable");
        if (!created)
            return jsonError(400, "failed to share file (does the path exist on the server?)");
        node.addActivity("share", "Sharing file: " + name);
        return jsonOk("\"magnet\":" + quote(magnet) + ",\"name\":" + quote(name));
    }

    if (path == "/api/profile") {
        bool ok = true;
        if (body.has("name")) {
            const std::string name = body.getString("name", "");
            ok = node.callSync([&](p2pp_daemon_t *d) {
                p2pp_daemon_set_profile_name(d, name.c_str());
            });
            if (!ok)
                return jsonError(503, "daemon unavailable");
        }
        std::string entry_id;
        if (body.getBool("publish", false)) {
            std::string err;
            if (!node.publishProfile(entry_id, err))
                return jsonError(500, err);
        }
        NodeSnapshot snap = node.snapshot();
        return jsonOk("\"profile_name\":" + quote(snap.profile_name) +
                      ",\"profile_entry_id\":" + quote(snap.profile_entry_id) +
                      ",\"profile_published\":" + (snap.profile_published ? "true" : "false"));
    }

    if (path == "/api/settings") {
        if (cfg.companion_enabled)
            return jsonError(400, "auto-share and backup-all settings are disabled in companion mode");
        bool changed = false;
        if (body.has("auto_share_enabled") || body.has("auto_share_folder") ||
            body.has("auto_share_recursive")) {
            const bool has_enabled = body.has("auto_share_enabled");
            const bool has_folder = body.has("auto_share_folder");
            const bool has_recursive = body.has("auto_share_recursive");
            const bool enabled = body.getBool("auto_share_enabled", false);
            const std::string folder = body.getString("auto_share_folder", "");
            const bool recursive = body.getBool("auto_share_recursive", false);
            NodeSnapshot snap = node.snapshot();
            const bool en = has_enabled ? enabled : snap.auto_share_enabled;
            const bool rec = has_recursive ? recursive : snap.auto_share_recursive;
            const std::string f = has_folder ? folder : snap.auto_share_folder;
            std::string auto_err;
            if (!node.setAutoShare(en, f, rec, auto_err))
                return jsonError(400, auto_err);
            node.addActivity("settings", "Auto-share settings updated");
            changed = true;
        }
        if (body.has("backup_all")) {
            if (!node.setBackupAll(body.getBool("backup_all", false)))
                return jsonError(503, "daemon unavailable");
            changed = true;
        }
        int pruned = 0;
        if (body.has("cache_quota_mb")) {
            const int quota = static_cast<int>(body.getInt("cache_quota_mb", 0));
            std::string err;
            if (!node.setCacheQuotaMb(quota, err))
                return jsonError(400, err);
            node.addActivity("settings", "Cache quota set to " +
                                             std::to_string(quota) + " MiB");
            if (quota > 0) {
                std::string response, perr;
                if (node.pruneCache(response, perr)) {
                    const size_t pos = response.find("\"removed\":");
                    if (pos != std::string::npos)
                        pruned = std::atoi(response.c_str() + pos + 10);
                }
            }
            changed = true;
        }
        if (!changed)
            return jsonError(400, "no recognised settings fields");
        return jsonOk(std::string("\"cache_pruned\":") + std::to_string(pruned));
    }

    return jsonError(404, "not found");
}
