#include "node.h"

#include "json.h"
#include "retention.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>
#include <sys/stat.h>

namespace {

std::string lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

} // namespace

void Node::loadRetentionSettings()
{
    peeria::catalog::RetentionSettings parsed =
        peeria::catalog::defaultRetentionSettings();
    std::ifstream f(m_cfg.data_dir + "/retention_policy.json");
    if (f) {
        std::ostringstream buf;
        buf << f.rdbuf();
        const std::string raw = buf.str();
        if (!raw.empty()) {
            std::string error;
            peeria::catalog::RetentionSettings loaded;
            if (peeria::catalog::parseRetentionSettingsJson(raw, loaded, error))
                parsed = std::move(loaded);
        }
    }
    std::lock_guard<std::mutex> lock(m_retention_mutex);
    m_retention_settings = std::move(parsed);
}

void Node::saveRetentionSettingsLocked() const
{
    const std::string path = m_cfg.data_dir + "/retention_policy.json";
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f)
        return;
    f << peeria::catalog::retentionSettingsToJson(m_retention_settings) << "\n";
    f.close();
    ::chmod(path.c_str(), 0600);
}

std::string Node::retentionSettingsJson() const
{
    std::lock_guard<std::mutex> lock(m_retention_mutex);
    return peeria::catalog::retentionSettingsToJson(m_retention_settings) + "\n";
}

bool Node::applyRetentionPolicyRequest(const std::string &raw,
                                       std::string &response_json,
                                       std::string &error)
{
    error.clear();
    peeria::json::Value body;
    if (!peeria::json::parse(raw, body, &error) || !body.isObject()) {
        if (error.empty())
            error = "retention policy request must be a JSON object";
        return false;
    }
    peeria::catalog::RetentionSettings updated;
    {
        std::lock_guard<std::mutex> lock(m_retention_mutex);
        updated = m_retention_settings;
    }
    if (!peeria::catalog::applyRetentionPolicyJson(body, updated.policy, error))
        return false;
    {
        std::lock_guard<std::mutex> lock(m_retention_mutex);
        m_retention_settings = std::move(updated);
        saveRetentionSettingsLocked();
    }
    response_json = retentionSettingsJson();
    return true;
}

bool Node::applyRetentionOverrideRequest(const std::string &raw,
                                         std::string &response_json,
                                         std::string &error)
{
    error.clear();
    peeria::json::Value body;
    if (!peeria::json::parse(raw, body, &error) || !body.isObject()) {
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
    if (!peeria::catalog::isHex(id, 64)) {
        error = "override id must be 64 hexadecimal characters";
        return false;
    }
    peeria::catalog::RetentionSettings updated;
    {
        std::lock_guard<std::mutex> lock(m_retention_mutex);
        updated = m_retention_settings;
    }
    auto &overrides = scope == "post" ? updated.post_overrides
                                      : updated.author_overrides;
    peeria::catalog::RetentionOverride ov;
    auto existing = overrides.find(id);
    if (existing != overrides.end())
        ov = existing->second;
    bool cleared = false;
    if (!peeria::catalog::applyRetentionOverrideJson(body, ov, cleared, error))
        return false;
    if (cleared) {
        overrides.erase(id);
    } else {
        overrides[id] = ov;
    }
    {
        std::lock_guard<std::mutex> lock(m_retention_mutex);
        m_retention_settings = std::move(updated);
        saveRetentionSettingsLocked();
    }
    response_json = retentionSettingsJson();
    return true;
}

bool Node::retentionShouldAutoFetch(const std::string &post_id,
                                    const std::string &action) const
{
    std::string author;
    if (m_catalog) {
        peeria::catalog::FeedEntry target;
        std::string err;
        if (m_catalog->getEntryById(post_id, target, err))
            author = lower(target.author);
    }
    peeria::catalog::RetentionSettings settings;
    {
        std::lock_guard<std::mutex> lock(m_retention_mutex);
        settings = m_retention_settings;
    }
    const auto &policy = settings.policy;
    bool fetch = false;
    if (action == "share")
        fetch = policy.auto_fetch_on_share;
    else if (action == "comment")
        fetch = policy.auto_fetch_on_comment;
    else if (action == "positive_reaction")
        fetch = policy.auto_fetch_on_positive_reaction;
    bool stopped = false;
    auto apply = [&](const peeria::catalog::RetentionOverride &ov) {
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
                     pit->second.has_auto_fetch &&
                     pit->second.auto_fetch))
        return false;
    return fetch;
}
