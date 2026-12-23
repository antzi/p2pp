#include "node.h"

#include "json.h"
#include "media.h"

#include <algorithm>
#include <cctype>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <vector>

extern "C" {
#include "p2pp/log.h"
}

namespace {

std::string lowerText(std::string text)
{
    for (char &c : text)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

std::string trimText(const std::string &text)
{
    size_t a = 0, b = text.size();
    while (a < b && std::isspace(static_cast<unsigned char>(text[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(text[b - 1]))) --b;
    return text.substr(a, b - a);
}

std::string shortPk(const std::string &pk)
{
    return pk.size() > 8 ? pk.substr(0, 8) : pk;
}

std::string readTextFile(const std::string &path)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) return std::string();
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

bool writePrivateTextFile(const std::string &path, const std::string &data)
{
    const std::string tmp = path + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f.write(data.data(), static_cast<std::streamsize>(data.size()));
        if (!f) return false;
    }
    ::chmod(tmp.c_str(), 0600);
    std::error_code ec;
    std::filesystem::rename(tmp, path, ec);
    return !ec;
}

struct ShareView {
    std::string id;
    std::string sharer;
    std::string subject;
    std::string profile_entry_id;
    std::string profile_name;
    std::string note;
    std::string via;
    uint64_t timestamp = 0;
    bool direct = false;
    bool profile_known = false;
    bool self = false;
    bool from_contact = false;
    bool trusted = false;
    bool subject_is_contact = false;
    bool subject_fork_warning = false;
};

} // namespace

bool Node::resolveContactShareSubject(const std::string &subject,
                                      const std::string &requested_profile,
                                      std::string &profile_entry_id,
                                      std::string &profile_entry_raw,
                                      std::string &device_directory_raw,
                                      std::string &error)
{
    error.clear();
    profile_entry_id.clear();
    profile_entry_raw.clear();
    device_directory_raw.clear();
    if (!peeria::catalog::isHex(subject, 64)) {
        error = "subject must be 64 hexadecimal characters";
        return false;
    }
    if (subject == lowerText(m_identity_pk_hex)) {
        error = "cannot share your own identity as a contact";
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(m_sync_mutex);
        auto dit = m_contact_directory_raw.find(subject);
        if (dit != m_contact_directory_raw.end() &&
            dit->second.size() <= 64 * 1024)
            device_directory_raw = dit->second;
    }
    const std::string requested = lowerText(trimText(requested_profile));
    if (!requested.empty()) {
        if (!peeria::catalog::isHex(requested, 64)) {
            error = "profile_entry_id must be 64 hexadecimal characters";
            return false;
        }
        peeria::catalog::FeedEntry target;
        if (!m_catalog || !m_catalog->getEntryById(requested, target, error)) {
            error = "shared profile entry not found locally";
            return false;
        }
        if (target.kind != "profile" || lowerText(target.author) != subject) {
            error = "profile_entry_id must reference the subject's profile entry";
            return false;
        }
        profile_entry_id = target.id;
        profile_entry_raw = peeria::catalog::buildFeedEntryJson(target);
        return true;
    }

    if (m_catalog) {
        peeria::catalog::FeedEntry latest;
        std::string lookup_error;
        if (m_catalog->latestEntryOfKind(subject, "profile", latest,
                                         lookup_error) &&
            latest.kind == "profile" && lowerText(latest.author) == subject) {
            profile_entry_id = latest.id;
            profile_entry_raw = peeria::catalog::buildFeedEntryJson(latest);
            return true;
        }
    }

    bool known = false;
    callSync([&](p2pp_daemon_t *d) {
        p2pp_contact_t contacts[128];
        int count = 0;
        if (p2pp_daemon_list_contacts(d, contacts, 128, &count) != 0)
            return;
        for (int i = 0; i < count; ++i) {
            if (peeria::catalog::toHex(contacts[i].pk, 32) == subject) {
                known = true;
                return;
            }
        }
    }, 10000);
    if (!known && m_catalog) {
        std::vector<peeria::catalog::FeedEntry> shares;
        peeria::catalog::FeedCursor next;
        std::string list_error;
        if (m_catalog->pageFeedKind("contact_share", 200,
                                    peeria::catalog::FeedCursor(), shares, next,
                                    list_error)) {
            for (const auto &entry : shares) {
                peeria::catalog::ContactShareInfo info;
                if (peeria::catalog::parseContactShareExtra(entry.extra, info,
                                                            list_error) &&
                    info.subject == subject) {
                    known = true;
                    break;
                }
            }
        }
    }
    if (!known) {
        std::lock_guard<std::mutex> lock(m_contact_shares_mutex);
        for (const auto &kv : m_direct_contact_shares) {
            if (kv.second.subject == subject) {
                known = true;
                break;
            }
        }
    }
    if (!known) {
        error = "contact not found and no signed profile or shared contact entry is available";
        return false;
    }
    return true;
}

bool Node::publishContactShare(const std::string &raw_subject_hex,
                               const std::string &raw_profile_entry_id,
                               const std::string &raw_note,
                               const std::string &raw_via,
                               std::string &response_json,
                               std::string &error)
{
    error.clear();
    response_json.clear();
    if (m_cfg.companion_enabled) {
        error = "companion mode cannot share contacts";
        return false;
    }
    if (!m_catalog || !m_catalog_sync) {
        error = "catalog store unavailable";
        return false;
    }
    const std::string subject = lowerText(trimText(raw_subject_hex));
    if (!peeria::catalog::isHex(subject, 64)) {
        error = "subject must be 64 hexadecimal characters";
        return false;
    }
    const std::string note = trimText(raw_note);
    if (note.size() > 511) {
        error = "note must be at most 511 bytes";
        return false;
    }
    const std::string via = lowerText(trimText(raw_via));
    if (!via.empty() && !peeria::catalog::isHex(via, 64)) {
        error = "via must be 64 hexadecimal characters";
        return false;
    }
    std::string profile_entry_id;
    std::string profile_entry_raw;
    std::string device_directory_raw;
    if (!resolveContactShareSubject(subject, raw_profile_entry_id,
                                    profile_entry_id, profile_entry_raw,
                                    device_directory_raw, error))
        return false;
    (void)profile_entry_raw;

    peeria::catalog::ContactShareInfo info;
    info.subject = subject;
    info.referenced_author = subject;
    info.profile_entry_id = profile_entry_id;
    info.note = note;
    info.via = via;
    info.device_directory = device_directory_raw;
    const std::string extra = peeria::catalog::buildContactShareExtra(info);
    const bool ok = publishCatalogEntry("contact_share", "", {}, "", extra,
                                        response_json, error);
    if (!ok)
        return false;
    flushPendingCatalog();
    addActivity("contact", "Shared contact " + shortPk(subject));
    return true;
}

bool Node::sendDirectContactShare(const std::vector<std::string> &raw_recipients,
                                  const std::string &raw_subject_hex,
                                  const std::string &raw_profile_entry_id,
                                  const std::string &raw_note,
                                  const std::string &raw_via,
                                  std::string &response_json,
                                  std::string &error)
{
    error.clear();
    response_json.clear();
    if (m_cfg.companion_enabled) {
        error = "companion mode cannot share contacts";
        return false;
    }
    const std::string subject = lowerText(trimText(raw_subject_hex));
    if (!peeria::catalog::isHex(subject, 64)) {
        error = "subject must be 64 hexadecimal characters";
        return false;
    }
    const std::string note = trimText(raw_note);
    if (note.size() > 511) {
        error = "note must be at most 511 bytes";
        return false;
    }
    const std::string via = lowerText(trimText(raw_via));
    if (!via.empty() && !peeria::catalog::isHex(via, 64)) {
        error = "via must be 64 hexadecimal characters";
        return false;
    }

    std::vector<std::string> recipients;
    std::set<std::string> seen;
    for (const std::string &raw : raw_recipients) {
        const std::string pk = lowerText(trimText(raw));
        if (!peeria::catalog::isHex(pk, 64)) {
            error = "recipient keys must be 64 hexadecimal characters";
            return false;
        }
        if (seen.insert(pk).second)
            recipients.push_back(pk);
    }
    if (recipients.empty()) {
        error = "at least one recipient is required";
        return false;
    }

    std::set<std::string> contact_set;
    bool synced = callSync([&](p2pp_daemon_t *d) {
        p2pp_contact_t contacts[128];
        int count = 0;
        if (p2pp_daemon_list_contacts(d, contacts, 128, &count) != 0)
            return;
        for (int i = 0; i < count; ++i)
            contact_set.insert(lowerText(peeria::catalog::toHex(contacts[i].pk, 32)));
    }, 10000);
    if (!synced) {
        error = "daemon unavailable";
        return false;
    }
    for (const std::string &pk : recipients) {
        if (!contact_set.count(pk)) {
            error = "recipients must be your contacts";
            return false;
        }
    }

    std::string profile_entry_id;
    std::string profile_entry_raw;
    std::string device_directory_raw;
    if (!resolveContactShareSubject(subject, raw_profile_entry_id,
                                    profile_entry_id, profile_entry_raw,
                                    device_directory_raw, error))
        return false;

    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    peeria::catalog::ContactShareInfo info;
    info.subject = subject;
    info.referenced_author = subject;
    info.profile_entry_id = profile_entry_id;
    info.note = note;
    info.via = via;
    info.device_directory = device_directory_raw;
    const std::string payload =
        peeria::catalog::buildContactSharePayload(info, now, profile_entry_raw);

    bool sent = false;
    callSync([&](p2pp_daemon_t *d) {
        const uint8_t *identity = p2pp_daemon_get_identity_pk(d);
        if (!identity)
            return;
        const std::string identity_hex = peeria::catalog::toHex(identity, 32);
        char cert_token[1024] = {0};
        if (p2pp_daemon_get_device_cert_token(d, cert_token,
                                              sizeof(cert_token)) != 0 ||
            !cert_token[0])
            return;
        const std::string wire = buildSignedEnvelopeJson(
            d, "contact_share", identity_hex, cert_token, payload);
        if (wire.empty())
            return;
        bool all_sent = true;
        for (const std::string &pk_hex : recipients) {
            uint8_t pk[32];
            if (!peeria::catalog::fromHex(pk_hex, pk, 32)) {
                all_sent = false;
                continue;
            }
            if (p2pp_send_message(d, pk, wire.data(), wire.size()) != 0)
                all_sent = false;
        }
        sent = all_sent;
    }, 10000);
    if (!sent) {
        error = "failed to send contact share";
        return false;
    }

    std::ostringstream out;
    out << "{\"ok\":true,\"direct\":true,\"subject\":"
        << peeria::json::quote(subject) << ",\"recipients\":[";
    bool first = true;
    for (const std::string &pk : recipients) {
        if (!first) out << ",";
        first = false;
        out << peeria::json::quote(pk);
    }
    out << "]}\n";
    response_json = out.str();
    addActivity("contact", "Privately shared contact " + shortPk(subject) +
                               " with " + std::to_string(recipients.size()) +
                               " contact(s)");
    return true;
}

bool Node::dismissContactShare(const std::string &raw_share_id,
                               std::string &response_json,
                               std::string &error)
{
    error.clear();
    response_json.clear();
    const std::string id = lowerText(trimText(raw_share_id));
    if (!peeria::catalog::isHex(id, 64)) {
        error = "share id must be 64 hexadecimal characters";
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(m_contact_shares_mutex);
        m_dismissed_contact_shares.insert(id);
        saveDirectContactSharesLocked();
    }
    response_json = "{\"ok\":true,\"dismissed\":" +
                    peeria::json::quote(id) + "}\n";
    return true;
}

void Node::requestCatalogSegmentsFrom(const std::string &raw_peer_pk_hex,
                                      const std::string &author_hex,
                                      uint64_t after_seq,
                                      bool daemon_thread)
{
    const std::string peer = lowerText(trimText(raw_peer_pk_hex));
    const std::string author = lowerText(trimText(author_hex));
    if (!peeria::catalog::isHex(peer, 64) ||
        !peeria::catalog::isHex(author, 64))
        return;
    peeria::catalog::CatalogSyncMessage msg;
    msg.type = peeria::catalog::CatalogSyncType::WantSegments;
    msg.author = author;
    msg.after_seq = after_seq;
    msg.limit = 32;
    std::string wire;
    std::string error;
    if (!peeria::catalog::encodeCatalogSyncMessage(msg, wire, error))
        return;
    uint8_t peer_pk[32];
    if (!peeria::catalog::fromHex(peer, peer_pk, 32))
        return;
    if (daemon_thread && m_daemon) {
        p2pp_send_catalog_message(m_daemon, peer_pk, wire.data(), wire.size());
        return;
    }
    callSync([&](p2pp_daemon_t *d) {
        p2pp_send_catalog_message(d, peer_pk, wire.data(), wire.size());
    }, 10000);
}

bool Node::handleContactShareEnvelope(const std::string &raw_sender,
                                      const std::string &payload,
                                      bool from_daemon_thread)
{
    if (!m_daemon || payload.empty())
        return false;
    const std::string sender = lowerText(trimText(raw_sender));
    if (!peeria::catalog::isHex(sender, 64)) {
        P2PP_WARN("rejecting contact share with invalid sender");
        return false;
    }
    peeria::catalog::ContactShareInfo info;
    uint64_t issued_at = 0;
    std::string profile_entry_raw;
    std::string error;
    if (!peeria::catalog::parseContactSharePayload(payload, info, issued_at,
                                                   profile_entry_raw, error)) {
        P2PP_WARN("rejecting contact share: %s", error.c_str());
        return false;
    }
    const std::string subject = lowerText(info.subject);
    if (subject == sender) {
        P2PP_WARN("rejecting self contact share from %s",
                  sender.substr(0, 12).c_str());
        return false;
    }
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    std::string profile_entry_id = lowerText(info.profile_entry_id);
    std::string profile_name;
    if (!profile_entry_raw.empty()) {
        peeria::catalog::FeedEntry profile;
        std::string parse_error;
        const bool valid =
            peeria::catalog::parseFeedEntryJson(profile_entry_raw, profile,
                                                parse_error) &&
            peeria::catalog::verifyFeedEntry(profile, now, 300, parse_error) &&
            profile.kind == "profile" &&
            lowerText(profile.author) == subject &&
            (profile_entry_id.empty() || profile_entry_id == profile.id);
        if (valid) {
            if (profile_entry_id.empty())
                profile_entry_id = profile.id;
            peeria::catalog::parseProfileEntryName(profile.extra,
                                                   profile_name, parse_error);
        } else {
            profile_entry_raw.clear();
        }
    }
    bool directory_verified = false;
    if (!info.device_directory.empty()) {
        DeviceDirectory dir;
        std::string dir_error;
        if (verifyDeviceDirectoryJson(info.device_directory, subject, dir,
                                      dir_error)) {
            directory_verified = true;
            std::string ingest_error;
            if (!ingestContactDirectory(subject, info.device_directory,
                                        ingest_error)) {
                P2PP_WARN("contact share directory ignored: %s",
                          ingest_error.c_str());
            }
        } else {
            P2PP_WARN("contact share directory rejected: %s",
                      dir_error.c_str());
        }
    }
    (void)directory_verified;
    const uint64_t timestamp =
        issued_at > 0 && issued_at <= now + 3600 ? issued_at : now;
    DirectContactShareRecord record;
    record.id = peeria::catalog::sha256Hex(sender + "\n" + payload);
    record.sharer = sender;
    record.subject = subject;
    record.profile_entry_id = profile_entry_id;
    record.profile_entry_raw = profile_entry_raw;
    record.profile_name = profile_name;
    record.note = info.note;
    record.via = info.via;
    record.timestamp = timestamp;
    record.received_at = now;

    bool inserted = false;
    {
        std::lock_guard<std::mutex> lock(m_contact_shares_mutex);
        if (!m_direct_contact_shares.count(record.id)) {
            m_direct_contact_shares[record.id] = record;
            saveDirectContactSharesLocked();
            inserted = true;
        }
    }
    if (!profile_name.empty()) {
        std::lock_guard<std::mutex> lock(m_sync_mutex);
        m_contact_profile_names[subject] = profile_name;
    }
    if (inserted) {
        addActivity("contact", "Contact shared privately by " +
                                   shortPk(sender) + ": " + shortPk(subject));
    }
    requestCatalogSegmentsFrom(sender, subject, 0, from_daemon_thread);
    return true;
}

void Node::loadDirectContactShares()
{
    std::string raw =
        readTextFile(m_cfg.data_dir + "/direct_contact_shares.json");
    if (raw.empty())
        return;
    peeria::json::Value root;
    if (!peeria::json::parse(raw, root) || !root.isObject())
        return;
    std::lock_guard<std::mutex> lock(m_contact_shares_mutex);
    m_direct_contact_shares.clear();
    m_dismissed_contact_shares.clear();
    if (const peeria::json::Value *shares = root.get("shares")) {
        if (shares->isArray()) {
            for (const peeria::json::Value &v : shares->array) {
                if (!v.isObject()) continue;
                DirectContactShareRecord rec;
                rec.id = lowerText(v.getString("id", ""));
                rec.sharer = lowerText(v.getString("sharer", ""));
                rec.subject = lowerText(v.getString("subject", ""));
                if (!peeria::catalog::isHex(rec.id, 64) ||
                    !peeria::catalog::isHex(rec.sharer, 64) ||
                    !peeria::catalog::isHex(rec.subject, 64))
                    continue;
                rec.profile_entry_id =
                    lowerText(v.getString("profile_entry_id", ""));
                rec.profile_entry_raw = v.getString("profile_entry", "");
                rec.profile_name = v.getString("profile_name", "");
                rec.note = v.getString("note", "");
                rec.via = lowerText(v.getString("via", ""));
                rec.timestamp = static_cast<uint64_t>(v.getInt("timestamp", 0));
                rec.received_at =
                    static_cast<uint64_t>(v.getInt("received_at", 0));
                m_direct_contact_shares[rec.id] = std::move(rec);
            }
        }
    }
    if (const peeria::json::Value *dismissed = root.get("dismissed")) {
        if (dismissed->isArray()) {
            for (const peeria::json::Value &v : dismissed->array) {
                if (!v.isString()) continue;
                const std::string id = lowerText(v.string);
                if (peeria::catalog::isHex(id, 64))
                    m_dismissed_contact_shares.insert(id);
            }
        }
    }
}

void Node::saveDirectContactSharesLocked() const
{
    std::ostringstream out;
    out << "{\"version\":1,\"shares\":[";
    bool first = true;
    for (const auto &kv : m_direct_contact_shares) {
        const DirectContactShareRecord &rec = kv.second;
        if (!first) out << ",";
        first = false;
        out << "{\"id\":" << peeria::json::quote(rec.id)
            << ",\"sharer\":" << peeria::json::quote(rec.sharer)
            << ",\"subject\":" << peeria::json::quote(rec.subject)
            << ",\"profile_entry_id\":"
            << peeria::json::quote(rec.profile_entry_id)
            << ",\"profile_entry\":" << peeria::json::quote(rec.profile_entry_raw)
            << ",\"profile_name\":" << peeria::json::quote(rec.profile_name)
            << ",\"note\":" << peeria::json::quote(rec.note)
            << ",\"via\":" << peeria::json::quote(rec.via)
            << ",\"timestamp\":" << rec.timestamp
            << ",\"received_at\":" << rec.received_at << "}";
    }
    out << "],\"dismissed\":[";
    first = true;
    for (const std::string &id : m_dismissed_contact_shares) {
        if (!first) out << ",";
        first = false;
        out << peeria::json::quote(id);
    }
    out << "]}\n";
    if (!writePrivateTextFile(
            m_cfg.data_dir + "/direct_contact_shares.json", out.str())) {
        P2PP_WARN("failed to persist direct contact shares");
    }
}

std::string Node::contactSharesJson()
{
    std::map<std::string, std::string> contact_names;
    bool synced = callSync([&](p2pp_daemon_t *d) {
        p2pp_contact_t contacts[128];
        int count = 0;
        if (p2pp_daemon_list_contacts(d, contacts, 128, &count) != 0)
            return;
        for (int i = 0; i < count; ++i) {
            contact_names[lowerText(peeria::catalog::toHex(contacts[i].pk, 32))] =
                contacts[i].name;
        }
    }, 10000);
    if (!synced)
        contact_names.clear();

    std::map<std::string, std::string> profile_names;
    std::set<std::string> forked;
    std::set<std::string> directory_known;
    std::map<std::string, int> device_counts;
    {
        std::lock_guard<std::mutex> lock(m_sync_mutex);
        profile_names = m_contact_profile_names;
        for (const auto &kv : m_fork_warnings)
            forked.insert(lowerText(kv.first));
        for (const auto &kv : m_contact_directories) {
            directory_known.insert(kv.first);
            int active = 0;
            for (const DeviceDirectoryEntry &d : kv.second.devices)
                if (!d.revoked)
                    ++active;
            device_counts[kv.first] = active;
        }
    }

    std::set<std::string> dismissed;
    std::vector<DirectContactShareRecord> direct_shares;
    {
        std::lock_guard<std::mutex> lock(m_contact_shares_mutex);
        dismissed = m_dismissed_contact_shares;
        for (const auto &kv : m_direct_contact_shares)
            direct_shares.push_back(kv.second);
    }

    const std::string own = lowerText(m_identity_pk_hex);
    std::vector<ShareView> views;

    auto add_profile_lookup = [&](const std::string &subject,
                                  const std::string &hint_id,
                                  ShareView &view) {
        if (m_catalog) {
            peeria::catalog::FeedEntry profile_entry;
            bool known = false;
            std::string lookup_error;
            if (m_catalog->latestEntryOfKind(subject, "profile",
                                             profile_entry, lookup_error) &&
                profile_entry.kind == "profile" &&
                lowerText(profile_entry.author) == subject)
                known = true;
            if (!known && !hint_id.empty() &&
                m_catalog->getEntryById(hint_id, profile_entry,
                                        lookup_error) &&
                profile_entry.kind == "profile" &&
                lowerText(profile_entry.author) == subject)
                known = true;
            if (known) {
                view.profile_known = true;
                view.profile_entry_id = profile_entry.id;
                peeria::catalog::parseProfileEntryName(
                    profile_entry.extra, view.profile_name, lookup_error);
            }
        }
        if (view.profile_entry_id.empty())
            view.profile_entry_id = hint_id;
        if (view.profile_name.empty()) {
            auto pit = profile_names.find(subject);
            if (pit != profile_names.end())
                view.profile_name = pit->second;
        }
    };

    if (m_catalog) {
        std::vector<peeria::catalog::FeedEntry> entries;
        peeria::catalog::FeedCursor next;
        std::string err;
        if (m_catalog->pageFeedKind("contact_share", 200,
                                    peeria::catalog::FeedCursor(), entries,
                                    next, err)) {
            for (const auto &entry : entries) {
                if (dismissed.count(entry.id))
                    continue;
                peeria::catalog::ContactShareInfo info;
                if (!peeria::catalog::parseContactShareExtra(entry.extra, info,
                                                             err))
                    continue;
                ShareView view;
                view.id = entry.id;
                view.sharer = lowerText(entry.author);
                view.subject = lowerText(info.subject);
                view.note = info.note;
                view.via = info.via;
                view.timestamp = entry.ts;
                view.direct = false;
                add_profile_lookup(view.subject, info.profile_entry_id, view);
                if (!view.profile_known && !info.profile_entry_id.empty())
                    view.profile_entry_id = info.profile_entry_id;
                views.push_back(std::move(view));
            }
        }
    }

    for (const DirectContactShareRecord &rec : direct_shares) {
        if (dismissed.count(rec.id))
            continue;
        ShareView view;
        view.id = rec.id;
        view.sharer = rec.sharer;
        view.subject = rec.subject;
        view.note = rec.note;
        view.via = rec.via;
        view.timestamp = rec.timestamp;
        view.direct = true;
        add_profile_lookup(view.subject, rec.profile_entry_id, view);
        if (!view.profile_known && !rec.profile_entry_id.empty()) {
            view.profile_known = !rec.profile_entry_raw.empty() ||
                                 !rec.profile_name.empty();
            view.profile_entry_id = rec.profile_entry_id;
            if (view.profile_name.empty())
                view.profile_name = rec.profile_name;
        }
        views.push_back(std::move(view));
    }

    std::sort(views.begin(), views.end(),
              [](const ShareView &a, const ShareView &b) {
                  if (a.timestamp != b.timestamp)
                      return a.timestamp > b.timestamp;
                  return a.id > b.id;
              });

    std::set<std::string> seen_sharer_subject;
    std::ostringstream out;
    out << "[";
    bool first = true;
    size_t emitted = 0;
    for (ShareView &view : views) {
        if (emitted >= 100)
            break;
        const std::string dedupe_key = view.sharer + ":" + view.subject;
        if (!seen_sharer_subject.insert(dedupe_key).second)
            continue;

        std::string subject_name = view.profile_name;
        if (subject_name.empty()) {
            auto cit = contact_names.find(view.subject);
            if (cit != contact_names.end())
                subject_name = cit->second;
        }
        if (subject_name.empty())
            subject_name = shortPk(view.subject);

        std::string sharer_name = profile_names[view.sharer];
        if (sharer_name.empty() && contact_names.count(view.sharer))
            sharer_name = contact_names[view.sharer];
        if (sharer_name.empty())
            sharer_name = shortPk(view.sharer);

        view.self = view.sharer == own;
        view.from_contact = !view.self && contact_names.count(view.sharer) > 0;
        view.trusted = view.from_contact && !forked.count(view.sharer);
        view.subject_is_contact =
            view.subject == own || contact_names.count(view.subject) > 0;
        view.subject_fork_warning = forked.count(view.subject) > 0;

        if (!first)
            out << ",";
        first = false;
        out << "{\"id\":" << peeria::json::quote(view.id)
            << ",\"sharer\":" << peeria::json::quote(view.sharer)
            << ",\"sharer_name\":" << peeria::json::quote(sharer_name)
            << ",\"subject\":" << peeria::json::quote(view.subject)
            << ",\"subject_name\":" << peeria::json::quote(subject_name)
            << ",\"profile_name\":" << peeria::json::quote(view.profile_name)
            << ",\"profile_entry_id\":"
            << peeria::json::quote(view.profile_entry_id)
            << ",\"profile_entry_known\":"
            << (view.profile_known ? "true" : "false")
            << ",\"note\":" << peeria::json::quote(view.note)
            << ",\"via\":" << peeria::json::quote(view.via)
            << ",\"device_directory_known\":"
            << (directory_known.count(view.subject) ? "true" : "false")
            << ",\"device_count\":" << device_counts[view.subject]
            << ",\"timestamp\":" << view.timestamp
            << ",\"direct\":" << (view.direct ? "true" : "false")
            << ",\"self\":" << (view.self ? "true" : "false")
            << ",\"from_contact\":" << (view.from_contact ? "true" : "false")
            << ",\"trusted\":" << (view.trusted ? "true" : "false")
            << ",\"subject_is_contact\":"
            << (view.subject_is_contact ? "true" : "false")
            << ",\"subject_fork_warning\":"
            << (view.subject_fork_warning ? "true" : "false") << "}";
        ++emitted;
    }
    out << "]";
    return out.str();
}
