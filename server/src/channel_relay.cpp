#include "node.h"

#include "catalog_protocol.h"
#include "feed.h"
#include "hashtags.h"
#include "json.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <sstream>
#include <vector>

#include <curl/curl.h>

namespace cat = peeria::catalog;

namespace {

std::string lowerCopy(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string quote(const std::string &s) { return peeria::json::quote(s); }

std::string trimCopy(std::string s)
{
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a])))
        ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1])))
        --b;
    return s.substr(a, b - a);
}

std::string urlPathEncode(const std::string &in)
{
    static const char hex[] = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : in) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' ||
            c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 0x0f]);
        }
    }
    return out;
}

size_t writeBody(char *ptr, size_t size, size_t nmemb, void *userdata)
{
    const size_t total = size * nmemb;
    auto *body = static_cast<std::string *>(userdata);
    if (body->size() + total > 1024 * 1024)
        return 0;
    body->append(ptr, total);
    return total;
}

std::string normalizeProxy(const std::string &raw)
{
    const std::string proxy = trimCopy(raw);
    if (proxy.empty())
        return std::string();
    if (proxy.find("://") != std::string::npos)
        return proxy;
    return "socks5h://" + proxy;
}

} // namespace

bool Node::updateChannelSourceStatus(const std::string &tag_in,
                                     const std::string &source_key,
                                     const std::string &fields_json)
{
    const std::string canon = peeria::hashtags::canonicalize(tag_in);
    if (!peeria::hashtags::isValidCanonical(canon) || source_key.empty())
        return false;
    peeria::json::Value fields;
    if (!peeria::json::parse(fields_json, fields) || !fields.isObject())
        return false;
    std::lock_guard<std::mutex> lock(m_channels_mutex);
    auto it = m_channel_subscriptions.find(canon);
    if (it == m_channel_subscriptions.end())
        return false;
    peeria::json::Value root;
    bool parsed = !it->second.sources_json.empty() &&
                  peeria::json::parse(it->second.sources_json, root);
    if (!parsed || !root.isObject()) {
        root = peeria::json::Value();
        root.type = peeria::json::Type::Object;
    }
    peeria::json::Value &entry = root.object[source_key];
    if (!entry.isObject()) {
        entry = peeria::json::Value();
        entry.type = peeria::json::Type::Object;
    }
    for (const auto &kv : fields.object)
        entry.object[kv.first] = kv.second;
    it->second.sources_json = peeria::json::serialize(root);
    if (it->second.sources_json.size() > 16384)
        it->second.sources_json = "{}";
    saveChannelSubscriptionsLocked();
    return true;
}

bool Node::fetchChannelFromRelay(const std::string &relay_url_in,
                                 const std::string &tag_in,
                                 const std::string &token,
                                 std::string &response_json,
                                 std::string &error)
{
    error.clear();
    if (!m_catalog) {
        error = "catalog store unavailable";
        return false;
    }
    std::string base = trimCopy(relay_url_in);
    while (!base.empty() && base.back() == '/')
        base.pop_back();
    if (!(base.rfind("http://", 0) == 0 || base.rfind("https://", 0) == 0)) {
        error = "relay URL must use http or https";
        return false;
    }
    if (base.size() > 512 || base.find_first_of(" \t\r\n") != std::string::npos) {
        error = "invalid relay URL";
        return false;
    }
    const std::string canon = peeria::hashtags::canonicalize(tag_in);
    if (!peeria::hashtags::isValidCanonical(canon)) {
        error = "invalid hashtag";
        return false;
    }
    const std::string source_key = "relay:" + base;
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    auto valueString = [](const std::string &v) {
        peeria::json::Value out;
        out.type = peeria::json::Type::String;
        out.string = v;
        return out;
    };
    auto valueBool = [](bool v) {
        peeria::json::Value out;
        out.type = peeria::json::Type::Bool;
        out.boolean = v;
        return out;
    };
    auto valueNum = [](double v) {
        peeria::json::Value out;
        out.type = peeria::json::Type::Number;
        out.number = v;
        return out;
    };
    auto report_source = [&](bool ok_flag, long status_code,
                             const std::string &err_msg, int fetched,
                             int added, bool has_cursor, uint64_t cursor_ts,
                             const std::string &cursor_id, bool has_next,
                             uint64_t next_ts, const std::string &next_id,
                             bool more_flag) -> std::string {
        peeria::json::Value f;
        f.type = peeria::json::Type::Object;
        f.object["kind"] = valueString("relay");
        f.object["label"] = valueString(base);
        f.object["ok"] = valueBool(ok_flag);
        f.object["status"] = valueNum(static_cast<double>(status_code));
        f.object["error"] = valueString(ok_flag ? std::string() : err_msg);
        f.object["fetched"] = valueNum(fetched);
        f.object["added"] = valueNum(added);
        f.object["lastSyncAt"] = valueNum(static_cast<double>(now));
        if (ok_flag)
            f.object["lastOkAt"] = valueNum(static_cast<double>(now));
        if (has_cursor && cursor_ts > 0) {
            f.object["cursorTs"] = valueNum(static_cast<double>(cursor_ts));
            f.object["cursorId"] = valueString(cursor_id);
        }
        if (has_next && next_ts > 0) {
            f.object["nextCursorTs"] = valueNum(static_cast<double>(next_ts));
            f.object["nextCursorId"] = valueString(next_id);
        } else {
            f.object["nextCursorTs"] = valueNum(0);
            f.object["nextCursorId"] = valueString("");
        }
        f.object["more"] = valueBool(more_flag);
        const std::string fields_json = peeria::json::serialize(f);
        if (updateChannelSourceStatus(canon, source_key, fields_json))
            syncOwnDevices();
        return fields_json;
    };

    const std::string url = base + "/api/channels/" + urlPathEncode(canon) +
                            "/posts?limit=40";
    CURL *curl = curl_easy_init();
    if (!curl) {
        error = "relay HTTP client unavailable";
        report_source(false, 0, error, 0, 0, false, 0, "", false, 0, "", false);
        return false;
    }
    std::string body;
    char errbuf[CURL_ERROR_SIZE] = {0};
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 0L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 5L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 8L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "Peeria-Node/relay-fetch");
#if LIBCURL_VERSION_NUM >= 0x075500
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "http,https");
#else
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS, CURLPROTO_HTTP | CURLPROTO_HTTPS);
#endif
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, writeBody);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);
    curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, errbuf);
    struct curl_slist *headers = nullptr;
    if (!token.empty()) {
        const std::string hdr = "X-Peeria-Token: " + token;
        headers = curl_slist_append(headers, hdr.c_str());
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    }
    const std::string proxy = normalizeProxy(m_cfg.socks_proxy);
    if (!proxy.empty())
        curl_easy_setopt(curl, CURLOPT_PROXY, proxy.c_str());
    const CURLcode rc = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_cleanup(curl);
    if (headers)
        curl_slist_free_all(headers);
    if (rc != CURLE_OK) {
        error = std::string("relay request failed: ") +
                (errbuf[0] ? errbuf : curl_easy_strerror(rc));
        report_source(false, status, error, 0, 0, false, 0, "", false, 0, "",
                      false);
        return false;
    }
    if (status < 200 || status >= 300) {
        error = "relay returned HTTP " + std::to_string(status);
        report_source(false, status, error, 0, 0, false, 0, "", false, 0, "",
                      false);
        return false;
    }
    peeria::json::Value root;
    if (!peeria::json::parse(body, root) || !root.isObject()) {
        error = "relay returned invalid JSON";
        report_source(false, status, error, 0, 0, false, 0, "", false, 0, "",
                      false);
        return false;
    }
    const peeria::json::Value *entries_v = root.get("entries");
    if (!entries_v || !entries_v->isArray()) {
        error = "relay response missing entries";
        report_source(false, status, error, 0, 0, false, 0, "", false, 0, "",
                      false);
        return false;
    }
    int fetched = 0;
    int added = 0;
    int blocked = 0;
    uint64_t newest_ts = 0;
    std::string newest_id;
    std::vector<std::string> accepted_raw;
    std::vector<std::string> push_tags;
    for (const peeria::json::Value &ev : entries_v->array) {
        if (!ev.isObject())
            continue;
        const std::string raw = peeria::json::serialize(ev);
        cat::FeedEntry entry;
        std::string rerr;
        if (!cat::parseFeedEntryJson(raw, entry, rerr) ||
            !cat::verifyFeedEntry(entry, now, 300, rerr))
            continue;
        if (!(entry.kind == "post" || entry.kind == "repost" ||
              entry.kind.empty()))
            continue;
        cat::PostMetadata meta;
        if (!entry.extra.empty() &&
            !cat::parsePostMetadataExtra(entry.extra, meta, rerr))
            continue;
        if (!meta.has_discoverable || !meta.discoverable ||
            std::find(meta.hashtags.begin(), meta.hashtags.end(), canon) ==
                meta.hashtags.end())
            continue;
        if (peerIsBlocked(entry.author)) {
            ++blocked;
            continue;
        }
        bool inserted = false;
        bool ok = false;
        {
            std::lock_guard<std::mutex> clock(m_catalog_mutex);
            ok = m_catalog->addChannelEntry(entry, raw, "relay-fetch", true,
                                            now, inserted, rerr);
        }
        if (!ok)
            continue;
        ++fetched;
        accepted_raw.push_back(raw);
        if (entry.ts > newest_ts ||
            (entry.ts == newest_ts && entry.id > newest_id)) {
            newest_ts = entry.ts;
            newest_id = entry.id;
        }
        if (inserted) {
            ++added;
            for (const std::string &t : meta.hashtags)
                push_tags.push_back(t);
            std::vector<std::pair<std::string, uint32_t>> limits;
            {
                std::lock_guard<std::mutex> lock(m_channels_mutex);
                for (const std::string &t : meta.hashtags) {
                    auto it = m_channel_subscriptions.find(t);
                    if (it != m_channel_subscriptions.end())
                        limits.emplace_back(t, it->second.cache_limit);
                }
            }
            for (const auto &item : limits) {
                size_t removed = 0;
                std::string perr;
                std::lock_guard<std::mutex> clock(m_catalog_mutex);
                (void)m_catalog->purgeChannelEntries(
                    item.first, item.second, now, removed, perr);
            }
        }
    }
    std::sort(push_tags.begin(), push_tags.end());
    push_tags.erase(std::unique(push_tags.begin(), push_tags.end()),
                    push_tags.end());
    for (const std::string &t : push_tags) {
        for (const std::string &raw : accepted_raw)
            broadcastChannelUpdate(t, raw);
    }
    uint64_t next_ts = 0;
    std::string next_id;
    const peeria::json::Value *next_v = root.get("next");
    if (next_v && next_v->isObject()) {
        next_ts = static_cast<uint64_t>(std::max<long long>(
            0, next_v->getInt("ts", 0)));
        next_id = next_v->getString("id", "");
    }
    const bool more = root.getBool("more", false);
    const std::string source_json = report_source(
        true, status, std::string(), fetched, added, newest_ts > 0, newest_ts,
        newest_id, next_ts > 0, next_ts, next_id, more);
    std::ostringstream out;
    out << "{\"ok\":true,\"tag\":" << quote(canon)
        << ",\"relay\":" << quote(base)
        << ",\"fetched\":" << fetched << ",\"added\":" << added
        << ",\"blocked\":" << blocked
        << ",\"source\":" << source_json << ",\"entries\":[";
    for (size_t i = 0; i < accepted_raw.size(); ++i) {
        if (i) out << ",";
        out << accepted_raw[i];
    }
    out << "]}\n";
    response_json = out.str();
    if (added > 0)
        addActivity("channel", "Fetched " + std::to_string(added) +
                                   " relay channel entr" +
                                   (added == 1 ? "y" : "ies") + " for #" +
                                   canon);
    return true;
}
