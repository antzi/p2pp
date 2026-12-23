#include "node.h"

#include "json.h"

#include <algorithm>
#include <cctype>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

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

} // namespace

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
    if (subject == lowerText(m_identity_pk_hex)) {
        error = "cannot share your own identity as a contact";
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

    std::string profile_entry_id = lowerText(trimText(raw_profile_entry_id));
    if (!profile_entry_id.empty()) {
        if (!peeria::catalog::isHex(profile_entry_id, 64)) {
            error = "profile_entry_id must be 64 hexadecimal characters";
            return false;
        }
        peeria::catalog::FeedEntry target;
        if (!m_catalog->getEntryById(profile_entry_id, target, error)) {
            error = "shared profile entry not found locally";
            return false;
        }
        if (target.kind != "profile" || lowerText(target.author) != subject) {
            error = "profile_entry_id must reference the subject's profile entry";
            return false;
        }
    } else {
        peeria::catalog::FeedEntry latest;
        std::string lookup_error;
        if (m_catalog->latestEntryOfKind(subject, "profile", latest,
                                         lookup_error))
            profile_entry_id = latest.id;
    }

    bool known = !profile_entry_id.empty();
    if (!known) {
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
    }
    if (!known) {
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
        error = "contact not found and no signed profile or shared contact entry is available";
        return false;
    }

    peeria::catalog::ContactShareInfo info;
    info.subject = subject;
    info.referenced_author = subject;
    info.profile_entry_id = profile_entry_id;
    info.note = note;
    info.via = via;
    const std::string extra = peeria::catalog::buildContactShareExtra(info);
    const bool ok = publishCatalogEntry("contact_share", "", {}, "", extra,
                                        response_json, error);
    if (!ok)
        return false;
    flushPendingCatalog();
    addActivity("contact", "Shared contact " + shortPk(subject));
    return true;
}

std::string Node::contactSharesJson()
{
    if (!m_catalog)
        return "[]";

    std::vector<peeria::catalog::FeedEntry> entries;
    peeria::catalog::FeedCursor next;
    std::string err;
    if (!m_catalog->pageFeedKind("contact_share", 200,
                                 peeria::catalog::FeedCursor(), entries, next,
                                 err))
        return "[]";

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
    {
        std::lock_guard<std::mutex> lock(m_sync_mutex);
        profile_names = m_contact_profile_names;
        for (const auto &kv : m_fork_warnings)
            forked.insert(lowerText(kv.first));
    }

    const std::string own = lowerText(m_identity_pk_hex);
    std::set<std::string> seen_sharer_subject;
    std::ostringstream out;
    out << "[";
    bool first = true;
    size_t emitted = 0;
    for (const auto &entry : entries) {
        if (emitted >= 100)
            break;
        peeria::catalog::ContactShareInfo info;
        if (!peeria::catalog::parseContactShareExtra(entry.extra, info, err))
            continue;
        const std::string sharer = lowerText(entry.author);
        const std::string dedupe_key = sharer + ":" + info.subject;
        if (!seen_sharer_subject.insert(dedupe_key).second)
            continue;

        peeria::catalog::FeedEntry profile_entry;
        bool profile_known = false;
        {
            std::string lookup_error;
            if (m_catalog->latestEntryOfKind(info.subject, "profile",
                                             profile_entry, lookup_error) &&
                profile_entry.kind == "profile" &&
                lowerText(profile_entry.author) == info.subject)
                profile_known = true;
        }
        if (!profile_known && !info.profile_entry_id.empty()) {
            std::string lookup_error;
            if (m_catalog->getEntryById(info.profile_entry_id, profile_entry,
                                        lookup_error) &&
                profile_entry.kind == "profile" &&
                lowerText(profile_entry.author) == info.subject)
                profile_known = true;
        }
        std::string profile_entry_id =
            profile_known ? profile_entry.id : info.profile_entry_id;
        std::string profile_name;
        if (profile_known) {
            std::string parse_error;
            peeria::catalog::parseProfileEntryName(profile_entry.extra,
                                                   profile_name, parse_error);
        }
        auto pr = profile_names.find(info.subject);
        if (profile_name.empty() && pr != profile_names.end())
            profile_name = pr->second;

        std::string subject_name = profile_name;
        if (subject_name.empty()) {
            auto cit = contact_names.find(info.subject);
            if (cit != contact_names.end())
                subject_name = cit->second;
        }
        if (subject_name.empty())
            subject_name = shortPk(info.subject);

        std::string sharer_name = profile_names[sharer];
        if (sharer_name.empty() && contact_names.count(sharer))
            sharer_name = contact_names[sharer];
        if (sharer_name.empty())
            sharer_name = shortPk(sharer);

        const bool self = sharer == own;
        const bool from_contact = !self && contact_names.count(sharer) > 0;
        const bool trusted = from_contact && !forked.count(sharer);
        const bool subject_is_contact =
            info.subject == own || contact_names.count(info.subject) > 0;

        if (!first)
            out << ",";
        first = false;
        out << "{\"id\":" << peeria::json::quote(entry.id)
            << ",\"sharer\":" << peeria::json::quote(sharer)
            << ",\"sharer_name\":" << peeria::json::quote(sharer_name)
            << ",\"subject\":" << peeria::json::quote(info.subject)
            << ",\"subject_name\":" << peeria::json::quote(subject_name)
            << ",\"profile_name\":" << peeria::json::quote(profile_name)
            << ",\"profile_entry_id\":" << peeria::json::quote(profile_entry_id)
            << ",\"profile_entry_known\":"
            << (profile_known ? "true" : "false")
            << ",\"note\":" << peeria::json::quote(info.note)
            << ",\"via\":" << peeria::json::quote(info.via)
            << ",\"timestamp\":" << entry.ts
            << ",\"self\":" << (self ? "true" : "false")
            << ",\"from_contact\":" << (from_contact ? "true" : "false")
            << ",\"trusted\":" << (trusted ? "true" : "false")
            << ",\"subject_is_contact\":"
            << (subject_is_contact ? "true" : "false")
            << ",\"subject_fork_warning\":"
            << (forked.count(info.subject) ? "true" : "false") << "}";
        ++emitted;
    }
    out << "]";
    return out.str();
}
