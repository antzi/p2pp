#include "config.h"
#include "p2pp/net_addr.h"

#include <algorithm>
#include <arpa/inet.h>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

namespace {

std::string trim(const std::string &s)
{
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

std::string lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

bool parseBool(const std::string &value, bool &out)
{
    const std::string v = lower(trim(value));
    if (v == "1" || v == "true" || v == "yes" || v == "on") { out = true; return true; }
    if (v == "0" || v == "false" || v == "no" || v == "off" || v.empty()) { out = false; return true; }
    return false;
}

bool parseInt(const std::string &value, int &out)
{
    const std::string v = trim(value);
    if (v.empty()) return false;
    char *end = nullptr;
    long n = std::strtol(v.c_str(), &end, 10);
    if (!end || *end != '\0') return false;
    if (n < -2147483647L || n > 2147483647L) return false;
    out = static_cast<int>(n);
    return true;
}

bool parseLogLevel(const std::string &value, int &out)
{
    const std::string v = lower(trim(value));
    if (v == "trace") { out = 0; return true; }
    if (v == "debug") { out = 1; return true; }
    if (v == "info") { out = 2; return true; }
    if (v == "warn" || v == "warning") { out = 3; return true; }
    if (v == "error") { out = 4; return true; }
    if (v == "fatal") { out = 5; return true; }
    int n = 0;
    if (parseInt(v, n) && n >= 0 && n <= 5) { out = n; return true; }
    return false;
}

std::string expandTilde(std::string path)
{
    if (path == "~" || path.rfind("~/", 0) == 0) {
        const char *home = std::getenv("HOME");
        if (home && home[0])
            return std::string(home) + path.substr(1);
    }
    return path;
}

bool isLoopbackHttpBind(const std::string &raw)
{
    std::string h = lower(trim(raw));
    if (h.size() >= 2 && h.front() == '[' && h.back() == ']')
        h = h.substr(1, h.size() - 2);
    if (h == "localhost" || h == "localhost.localdomain")
        return true;
    struct in_addr v4;
    if (inet_pton(AF_INET, h.c_str(), &v4) == 1)
        return (ntohl(v4.s_addr) >> 24) == 127;
    struct in6_addr v6;
    if (inet_pton(AF_INET6, h.c_str(), &v6) == 1)
        return IN6_IS_ADDR_LOOPBACK(&v6) != 0;
    return false;
}

bool hasUnsafeHeaderChars(const std::string &value)
{
    for (unsigned char c : value) {
        if (c < 0x20 || c == 0x7f)
            return true;
    }
    return false;
}

bool normalizePublicUrl(std::string &url, std::string &error)
{
    url = trim(url);
    while (!url.empty() && url.back() == '/')
        url.pop_back();
    if (url.empty())
        return true;
    if (url.size() >= 512) {
        error = "public_url is too long";
        return false;
    }
    std::string rest;
    if (url.rfind("https://", 0) == 0)
        rest = url.substr(8);
    else if (url.rfind("http://", 0) == 0)
        rest = url.substr(7);
    else {
        error = "public_url must use http:// or https://";
        return false;
    }
    if (rest.empty() || rest[0] == '/') {
        error = "public_url must include a host";
        return false;
    }
    for (unsigned char c : url) {
        if (c <= 0x20 || c == 0x7f || c == '?' || c == '#') {
            error = "public_url contains invalid characters";
            return false;
        }
    }
    const size_t slash = rest.find('/');
    const std::string authority = rest.substr(0, slash);
    if (authority.empty() || authority.find('@') != std::string::npos) {
        error = "public_url must not include credentials";
        return false;
    }
    return true;
}

bool readStateBool(const std::string &path, bool &out)
{
    std::ifstream f(path);
    if (!f)
        return false;
    std::string line;
    std::getline(f, line);
    bool v = false;
    if (!parseBool(line, v))
        return false;
    out = v;
    return true;
}

bool applyKeyValue(ServerConfig &cfg, const std::string &key, const std::string &value,
                   bool &backup_set, std::string &error)
{
    if (key == "data_dir") {
        cfg.data_dir = value;
    } else if (key == "listen_port") {
        if (!parseInt(value, cfg.listen_port)) { error = "invalid listen_port"; return false; }
    } else if (key == "dht_port") {
        if (!parseInt(value, cfg.dht_port)) { error = "invalid dht_port"; return false; }
    } else if (key == "http_bind") {
        cfg.http_bind = value;
    } else if (key == "http_port") {
        if (!parseInt(value, cfg.http_port)) { error = "invalid http_port"; return false; }
    } else if (key == "name") {
        cfg.name = value;
    } else if (key == "auto_share") {
        cfg.auto_share = value;
    } else if (key == "auto_share_recursive") {
        if (!parseBool(value, cfg.auto_share_recursive)) { error = "invalid auto_share_recursive"; return false; }
    } else if (key == "backup_all") {
        if (!parseBool(value, cfg.backup_all)) { error = "invalid backup_all"; return false; }
        backup_set = true;
    } else if (key == "upnp") {
        bool enabled = false;
        if (!parseBool(value, enabled)) { error = "invalid upnp"; return false; }
        cfg.skip_upnp = !enabled;
    } else if (key == "log_level") {
        if (!parseLogLevel(value, cfg.log_level)) { error = "invalid log_level"; return false; }
    } else if (key == "api_token") {
        cfg.api_token = value;
    } else if (key == "http_allowed_hosts") {
        cfg.http_allowed_hosts = value;
    } else if (key == "allow_private_relays") {
        if (!parseBool(value, cfg.allow_private_relays)) {
            error = "invalid allow_private_relays";
            return false;
        }
    } else if (key == "publish_profile") {
        if (!parseBool(value, cfg.publish_profile)) { error = "invalid publish_profile"; return false; }
    } else if (key == "advertise_addrs") {
        cfg.advertise_addrs = value;
    } else if (key == "public_url") {
        cfg.public_url = value;
    } else if (key == "dht_read_only") {
        if (!parseBool(value, cfg.dht_read_only)) { error = "invalid dht_read_only"; return false; }
    } else if (key == "utp") {
        if (!parseBool(value, cfg.utp_enabled)) { error = "invalid utp"; return false; }
    } else if (key == "lan_discovery") {
        if (!parseBool(value, cfg.lan_discovery)) { error = "invalid lan_discovery"; return false; }
    } else if (key == "companion") {
        if (!parseBool(value, cfg.companion_enabled)) { error = "invalid companion"; return false; }
    } else if (key == "ssh_bind") {
        cfg.ssh_bind = value;
    } else if (key == "ssh_port") {
        if (!parseInt(value, cfg.ssh_port)) { error = "invalid ssh_port"; return false; }
    } else if (key == "public_host") {
        cfg.public_host = value;
    } else if (key == "tunnel_port") {
        if (!parseInt(value, cfg.tunnel_port)) { error = "invalid tunnel_port"; return false; }
    } else if (key == "sshd_bin") {
        cfg.sshd_bin = value;
    } else if (key == "mirror_quota_mb") {
        if (!parseInt(value, cfg.mirror_quota_mb)) { error = "invalid mirror_quota_mb"; return false; }
    } else if (key == "mailbox_ttl_hours") {
        if (!parseInt(value, cfg.mailbox_ttl_hours)) { error = "invalid mailbox_ttl_hours"; return false; }
    } else if (key == "mailbox_max_items") {
        if (!parseInt(value, cfg.mailbox_max_items)) { error = "invalid mailbox_max_items"; return false; }
    } else if (key == "ssh_max_sessions") {
        if (!parseInt(value, cfg.ssh_max_sessions)) { error = "invalid ssh_max_sessions"; return false; }
    } else if (key == "ssh_idle_timeout") {
        if (!parseInt(value, cfg.ssh_idle_timeout)) { error = "invalid ssh_idle_timeout"; return false; }
    } else if (key == "companion_url") {
        cfg.companion_url = value;
    } else if (key == "companion_api_token") {
        cfg.companion_api_token = value;
    } else if (key == "unix_socket") {
        cfg.unix_socket = value;
    } else if (key == "cache_quota_mb") {
        if (!parseInt(value, cfg.cache_quota_mb)) { error = "invalid cache_quota_mb"; return false; }
    } else if (key == "dht_assist") {
        if (!parseBool(value, cfg.dht_assist)) { error = "invalid dht_assist"; return false; }
    } else if (key == "socks_proxy") {
        cfg.socks_proxy = value;
    } else if (key == "parent_tunnel") {
        cfg.parent_tunnel = value;
    } else if (key == "seed_key_file") {
        cfg.seed_key_file = expandTilde(value);
    } else if (key == "link_previews") {
        if (!parseBool(value, cfg.link_previews)) { error = "invalid link_previews"; return false; }
    } else if (key == "worker_provider") {
        const size_t eq = value.find('=');
        if (eq == std::string::npos || eq == 0 || eq + 1 >= value.size()) {
            error = "worker_provider must be ID=COMMAND";
            return false;
        }
        cfg.worker_providers.emplace_back(trim(value.substr(0, eq)),
                                          trim(value.substr(eq + 1)));
    } else if (key == "worker_provisioner_env_file") {
        cfg.worker_provisioner_env_file = expandTilde(value);
    } else if (key == "worker_daily_provision_limit") {
        if (!parseInt(value, cfg.worker_daily_provision_limit)) {
            error = "invalid worker_daily_provision_limit";
            return false;
        }
    } else if (key == "worker_primary_host") {
        cfg.worker_primary_host = value;
    }
    /* Unknown keys are ignored for forward compatibility. */
    return true;
}

bool loadConfigFile(ServerConfig &cfg, const std::string &path, bool required,
                    bool &backup_set, std::string &error)
{
    std::ifstream f(path);
    if (!f) {
        if (required) {
            error = "cannot open config file: " + path;
            return false;
        }
        return true;
    }
    std::string line;
    int lineno = 0;
    while (std::getline(f, line)) {
        ++lineno;
        std::string s = trim(line);
        if (s.empty() || s[0] == '#')
            continue;
        size_t eq = s.find('=');
        if (eq == std::string::npos) {
            error = "config line " + std::to_string(lineno) + ": expected key=value";
            return false;
        }
        std::string key = lower(trim(s.substr(0, eq)));
        std::string value = trim(s.substr(eq + 1));
        if (value.size() >= 2 &&
            ((value.front() == '"' && value.back() == '"') ||
             (value.front() == '\'' && value.back() == '\''))) {
            value = value.substr(1, value.size() - 2);
        }
        if (!applyKeyValue(cfg, key, value, backup_set, error)) {
            error = "config line " + std::to_string(lineno) + ": " + error;
            return false;
        }
    }
    return true;
}

bool envBool(const char *name, bool &out, std::string &error)
{
    const char *v = std::getenv(name);
    if (!v) return true;
    if (!parseBool(v, out)) {
        error = std::string("invalid boolean in ") + name;
        return false;
    }
    return true;
}

bool envInt(const char *name, int &out, std::string &error)
{
    const char *v = std::getenv(name);
    if (!v) return true;
    if (!parseInt(v, out)) {
        error = std::string("invalid integer in ") + name;
        return false;
    }
    return true;
}

bool applyEnvironment(ServerConfig &cfg, bool &backup_set, std::string &error)
{
    if (const char *v = std::getenv("PEERIA_DATA_DIR")) {
        if (*v) cfg.data_dir = v;
    }
    if (!envInt("PEERIA_LISTEN_PORT", cfg.listen_port, error)) return false;
    if (!envInt("PEERIA_DHT_PORT", cfg.dht_port, error)) return false;
    if (const char *v = std::getenv("PEERIA_HTTP_BIND")) {
        if (*v) cfg.http_bind = v;
    }
    if (!envInt("PEERIA_HTTP_PORT", cfg.http_port, error)) return false;
    if (const char *v = std::getenv("PEERIA_NAME")) {
        cfg.name = v;
    }
    if (const char *v = std::getenv("PEERIA_AUTO_SHARE")) {
        cfg.auto_share = v;
    }
    if (!envBool("PEERIA_AUTO_SHARE_RECURSIVE", cfg.auto_share_recursive, error)) return false;
    if (const char *v = std::getenv("PEERIA_BACKUP_ALL")) {
        if (!parseBool(v, cfg.backup_all)) {
            error = "invalid boolean in PEERIA_BACKUP_ALL";
            return false;
        }
        backup_set = true;
    }
    if (!envBool("PEERIA_PUBLISH_PROFILE", cfg.publish_profile, error)) return false;
    if (const char *v = std::getenv("PEERIA_UPNP")) {
        bool upnp = false;
        if (!parseBool(v, upnp)) {
            error = "invalid boolean in PEERIA_UPNP";
            return false;
        }
        cfg.skip_upnp = !upnp;
    }
    if (const char *v = std::getenv("PEERIA_LOG_LEVEL")) {
        if (!parseLogLevel(v, cfg.log_level)) {
            error = "invalid PEERIA_LOG_LEVEL";
            return false;
        }
    }
    if (const char *v = std::getenv("PEERIA_API_TOKEN")) {
        cfg.api_token = v;
    }
    if (const char *v = std::getenv("PEERIA_HTTP_ALLOWED_HOSTS")) {
        cfg.http_allowed_hosts = v;
    }
    if (!envBool("PEERIA_ALLOW_PRIVATE_RELAYS", cfg.allow_private_relays, error)) return false;
    if (const char *v = std::getenv("PEERIA_ADVERTISE_ADDRS")) {
        cfg.advertise_addrs = v;
    }
    if (const char *v = std::getenv("PEERIA_PUBLIC_URL")) {
        cfg.public_url = v;
    }
    if (!envBool("PEERIA_DHT_READ_ONLY", cfg.dht_read_only, error)) return false;
    if (!envBool("PEERIA_UTP", cfg.utp_enabled, error)) return false;
    if (!envBool("PEERIA_LAN_DISCOVERY", cfg.lan_discovery, error)) return false;
    if (!envBool("PEERIA_COMPANION", cfg.companion_enabled, error)) return false;
    if (const char *v = std::getenv("PEERIA_SSH_BIND")) {
        if (*v) cfg.ssh_bind = v;
    }
    if (!envInt("PEERIA_SSH_PORT", cfg.ssh_port, error)) return false;
    if (const char *v = std::getenv("PEERIA_PUBLIC_HOST")) {
        if (*v) cfg.public_host = v;
    }
    if (!envInt("PEERIA_TUNNEL_PORT", cfg.tunnel_port, error)) return false;
    if (const char *v = std::getenv("PEERIA_SSHD_BIN")) {
        cfg.sshd_bin = v;
    }
    if (!envInt("PEERIA_MIRROR_QUOTA_MB", cfg.mirror_quota_mb, error)) return false;
    if (!envInt("PEERIA_MAILBOX_TTL_HOURS", cfg.mailbox_ttl_hours, error)) return false;
    if (!envInt("PEERIA_MAILBOX_MAX_ITEMS", cfg.mailbox_max_items, error)) return false;
    if (!envInt("PEERIA_SSH_MAX_SESSIONS", cfg.ssh_max_sessions, error)) return false;
    if (!envInt("PEERIA_SSH_IDLE_TIMEOUT", cfg.ssh_idle_timeout, error)) return false;
    if (const char *v = std::getenv("PEERIA_COMPANION_URL")) {
        cfg.companion_url = v;
    }
    if (const char *v = std::getenv("PEERIA_COMPANION_API_TOKEN")) {
        cfg.companion_api_token = v;
    }
    if (const char *v = std::getenv("PEERIA_UNIX_SOCKET")) {
        cfg.unix_socket = v;
    }
    if (!envInt("PEERIA_CACHE_QUOTA_MB", cfg.cache_quota_mb, error)) return false;
    if (!envBool("PEERIA_DHT_ASSIST", cfg.dht_assist, error)) return false;
    if (!envBool("PEERIA_LINK_PREVIEWS", cfg.link_previews, error)) return false;
    if (const char *v = std::getenv("PEERIA_SOCKS_PROXY")) {
        cfg.socks_proxy = v;
    }
    if (const char *v = std::getenv("PEERIA_PARENT_TUNNEL")) {
        cfg.parent_tunnel = v;
    }
    if (const char *v = std::getenv("PEERIA_SEED_KEY_FILE")) {
        if (*v) cfg.seed_key_file = expandTilde(v);
    }
    if (const char *v = std::getenv("PEERIA_WORKER_PROVIDER")) {
        std::string value = v;
        const size_t eq = value.find('=');
        if (eq == std::string::npos || eq == 0 || eq + 1 >= value.size()) {
            error = "invalid PEERIA_WORKER_PROVIDER (expected ID=COMMAND)";
            return false;
        }
        cfg.worker_providers.emplace_back(trim(value.substr(0, eq)),
                                          trim(value.substr(eq + 1)));
    }
    if (const char *v = std::getenv("PEERIA_WORKER_PROVISIONER_ENV_FILE")) {
        if (*v) cfg.worker_provisioner_env_file = expandTilde(v);
    }
    if (!envInt("PEERIA_WORKER_DAILY_PROVISION_LIMIT",
                cfg.worker_daily_provision_limit, error)) return false;
    if (const char *v = std::getenv("PEERIA_WORKER_PRIMARY_HOST")) {
        if (*v) cfg.worker_primary_host = v;
    }
    return true;
}

/* Returns true if option matched; consumes 0 or 1 extra argv entries. */
bool requireValue(int argc, char **argv, int &i, const std::string &arg,
                  const std::string &name, std::string &value, bool &error)
{
    const std::string prefix = "--" + name + "=";
    if (arg.rfind(prefix, 0) == 0) {
        value = arg.substr(prefix.size());
        return true;
    }
    if (arg == "--" + name) {
        if (i + 1 >= argc) {
            error = true;
            return true;
        }
        value = argv[++i];
        return true;
    }
    return false;
}

bool optionPresent(int argc, char **argv, const std::string &name, std::string *value_out = nullptr)
{
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        const std::string prefix = "--" + name + "=";
        if (arg == "--" + name) {
            if (value_out && i + 1 < argc)
                *value_out = argv[i + 1];
            return true;
        }
        if (arg.rfind(prefix, 0) == 0) {
            if (value_out)
                *value_out = arg.substr(prefix.size());
            return true;
        }
    }
    return false;
}

} // namespace

bool loadServerConfig(int argc, char **argv, ServerConfig &cfg, std::string &error)
{
    cfg = ServerConfig();

    /* Default data directory. */
    if (const char *v = std::getenv("PEERIA_DATA_DIR")) {
        if (*v) cfg.data_dir = v;
    }
    if (cfg.data_dir.empty()) {
        const char *home = std::getenv("HOME");
        cfg.data_dir = (home && home[0]) ? std::string(home) + "/.peeria" : "/data";
    }

    /* Locate optional config file: --config PATH or <data_dir>/node.conf. */
    std::string config_arg;
    bool have_config_arg = optionPresent(argc, argv, "config", &config_arg);
    if (have_config_arg)
        cfg.config_path = config_arg;
    else
        cfg.config_path = cfg.data_dir + "/node.conf";

    bool backup_set = false;
    if (have_config_arg || optionPresent(argc, argv, "config")) {
        if (!loadConfigFile(cfg, cfg.config_path, true, backup_set, error))
            return false;
    } else {
        if (!loadConfigFile(cfg, cfg.config_path, false, backup_set, error))
            return false;
    }

    if (!applyEnvironment(cfg, backup_set, error))
        return false;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        std::string value;
        bool missing = false;

        if (arg == "--help" || arg == "-h") {
            cfg.show_help = true;
            continue;
        }
        if (arg == "--version" || arg == "-V") {
            cfg.show_version = true;
            continue;
        }
        if (arg == "--recursive") {
            cfg.auto_share_recursive = true;
            continue;
        }
        if (arg == "--no-recursive") {
            cfg.auto_share_recursive = false;
            continue;
        }
        if (arg == "--backup-all") {
            cfg.backup_all = true;
            backup_set = true;
            continue;
        }
        if (arg == "--no-backup-all") {
            cfg.backup_all = false;
            backup_set = true;
            continue;
        }
        if (arg == "--publish-profile") {
            cfg.publish_profile = true;
            continue;
        }
        if (arg == "--upnp") {
            cfg.skip_upnp = false;
            continue;
        }
        if (arg == "--no-upnp") {
            cfg.skip_upnp = true;
            continue;
        }
        if (arg == "--lan-discovery") {
            cfg.lan_discovery = true;
            continue;
        }
        if (arg == "--no-lan-discovery") {
            cfg.lan_discovery = false;
            continue;
        }
        if (arg == "--companion") {
            cfg.companion_enabled = true;
            continue;
        }
        if (arg == "--dht-assist") {
            cfg.dht_assist = true;
            continue;
        }
        if (arg == "--no-dht-assist") {
            cfg.dht_assist = false;
            continue;
        }
        if (arg == "--dht-read-only") {
            cfg.dht_read_only = true;
            continue;
        }
        if (arg == "--no-dht-read-only") {
            cfg.dht_read_only = false;
            continue;
        }
        if (arg == "--utp") {
            cfg.utp_enabled = true;
            continue;
        }
        if (arg == "--no-utp") {
            cfg.utp_enabled = false;
            continue;
        }
        if (arg == "--link-previews") {
            cfg.link_previews = true;
            continue;
        }
        if (arg == "--no-link-previews") {
            cfg.link_previews = false;
            continue;
        }
        if (arg == "--allow-private-relays") {
            cfg.allow_private_relays = true;
            continue;
        }
        if (arg == "--no-allow-private-relays") {
            cfg.allow_private_relays = false;
            continue;
        }
        if (requireValue(argc, argv, i, arg, "http-allowed-host", value, missing)) {
            if (missing || value.empty()) { error = "--http-allowed-host requires a value"; return false; }
            if (!cfg.http_allowed_hosts.empty()) cfg.http_allowed_hosts += ",";
            cfg.http_allowed_hosts += value;
            continue;
        }
        if (requireValue(argc, argv, i, arg, "worker-provider", value, missing)) {
            if (missing) { error = "--worker-provider requires ID=COMMAND"; return false; }
            const size_t eq = value.find('=');
            if (eq == std::string::npos || eq == 0 || eq + 1 >= value.size()) {
                error = "--worker-provider requires ID=COMMAND";
                return false;
            }
            cfg.worker_providers.emplace_back(trim(value.substr(0, eq)),
                                              trim(value.substr(eq + 1)));
            continue;
        }
        if (requireValue(argc, argv, i, arg, "worker-provisioner-env-file", value, missing)) {
            if (missing) { error = "--worker-provisioner-env-file requires a value"; return false; }
            cfg.worker_provisioner_env_file = expandTilde(value);
            continue;
        }
        if (requireValue(argc, argv, i, arg, "worker-primary-host", value, missing)) {
            if (missing) { error = "--worker-primary-host requires a value"; return false; }
            cfg.worker_primary_host = value;
            continue;
        }
        if (requireValue(argc, argv, i, arg, "worker-daily-provision-limit", value, missing)) {
            if (missing || !parseInt(value, cfg.worker_daily_provision_limit)) {
                error = "invalid --worker-daily-provision-limit";
                return false;
            }
            continue;
        }
        if (arg == "--no-companion") {
            cfg.companion_enabled = false;
            continue;
        }
        if (requireValue(argc, argv, i, arg, "advertise-addrs", value, missing)) {
            if (missing) { error = "--advertise-addrs requires a value"; return false; }
            cfg.advertise_addrs = value;
            continue;
        }
        if (requireValue(argc, argv, i, arg, "public-url", value, missing)) {
            if (missing) { error = "--public-url requires a value"; return false; }
            cfg.public_url = value;
            continue;
        }
        if (requireValue(argc, argv, i, arg, "ssh-bind", value, missing)) {
            if (missing) { error = "--ssh-bind requires a value"; return false; }
            cfg.ssh_bind = value;
            continue;
        }
        if (requireValue(argc, argv, i, arg, "ssh-port", value, missing)) {
            if (missing || !parseInt(value, cfg.ssh_port)) { error = "invalid --ssh-port"; return false; }
            continue;
        }
        if (requireValue(argc, argv, i, arg, "public-host", value, missing)) {
            if (missing) { error = "--public-host requires a value"; return false; }
            cfg.public_host = value;
            continue;
        }
        if (requireValue(argc, argv, i, arg, "tunnel-port", value, missing)) {
            if (missing || !parseInt(value, cfg.tunnel_port)) { error = "invalid --tunnel-port"; return false; }
            continue;
        }
        if (requireValue(argc, argv, i, arg, "sshd-bin", value, missing)) {
            if (missing) { error = "--sshd-bin requires a value"; return false; }
            cfg.sshd_bin = value;
            continue;
        }
        if (requireValue(argc, argv, i, arg, "mirror-quota-mb", value, missing)) {
            if (missing || !parseInt(value, cfg.mirror_quota_mb)) { error = "invalid --mirror-quota-mb"; return false; }
            continue;
        }
        if (requireValue(argc, argv, i, arg, "mailbox-ttl-hours", value, missing)) {
            if (missing || !parseInt(value, cfg.mailbox_ttl_hours)) { error = "invalid --mailbox-ttl-hours"; return false; }
            continue;
        }
        if (requireValue(argc, argv, i, arg, "mailbox-max-items", value, missing)) {
            if (missing || !parseInt(value, cfg.mailbox_max_items)) { error = "invalid --mailbox-max-items"; return false; }
            continue;
        }
        if (requireValue(argc, argv, i, arg, "ssh-max-sessions", value, missing)) {
            if (missing || !parseInt(value, cfg.ssh_max_sessions)) { error = "invalid --ssh-max-sessions"; return false; }
            continue;
        }
        if (requireValue(argc, argv, i, arg, "ssh-idle-timeout", value, missing)) {
            if (missing || !parseInt(value, cfg.ssh_idle_timeout)) { error = "invalid --ssh-idle-timeout"; return false; }
            continue;
        }
        if (requireValue(argc, argv, i, arg, "companion-url", value, missing)) {
            if (missing) { error = "--companion-url requires a value"; return false; }
            cfg.companion_url = value;
            continue;
        }
        if (requireValue(argc, argv, i, arg, "companion-api-token", value, missing)) {
            if (missing) { error = "--companion-api-token requires a value"; return false; }
            cfg.companion_api_token = value;
            continue;
        }
        if (requireValue(argc, argv, i, arg, "unix-socket", value, missing)) {
            if (missing) { error = "--unix-socket requires a value"; return false; }
            cfg.unix_socket = value;
            continue;
        }
        if (requireValue(argc, argv, i, arg, "cache-quota-mb", value, missing)) {
            if (missing || !parseInt(value, cfg.cache_quota_mb)) { error = "invalid --cache-quota-mb"; return false; }
            continue;
        }
        if (requireValue(argc, argv, i, arg, "socks-proxy", value, missing)) {
            if (missing) { error = "--socks-proxy requires a value"; return false; }
            cfg.socks_proxy = value;
            continue;
        }
        if (requireValue(argc, argv, i, arg, "parent-tunnel", value, missing)) {
            if (missing) { error = "--parent-tunnel requires a value"; return false; }
            cfg.parent_tunnel = value;
            continue;
        }
        if (requireValue(argc, argv, i, arg, "seed-key-file", value, missing)) {
            if (missing || value.empty()) { error = "--seed-key-file requires a value"; return false; }
            cfg.seed_key_file = expandTilde(value);
            continue;
        }
        if (requireValue(argc, argv, i, arg, "data-dir", value, missing)) {
            if (missing) { error = "--data-dir requires a value"; return false; }
            cfg.data_dir = value;
            continue;
        }
        if (requireValue(argc, argv, i, arg, "listen-port", value, missing)) {
            if (missing || !parseInt(value, cfg.listen_port)) { error = "invalid --listen-port"; return false; }
            continue;
        }
        if (requireValue(argc, argv, i, arg, "dht-port", value, missing)) {
            if (missing || !parseInt(value, cfg.dht_port)) { error = "invalid --dht-port"; return false; }
            continue;
        }
        if (requireValue(argc, argv, i, arg, "http-bind", value, missing)) {
            if (missing) { error = "--http-bind requires a value"; return false; }
            cfg.http_bind = value;
            continue;
        }
        if (requireValue(argc, argv, i, arg, "http-port", value, missing)) {
            if (missing || !parseInt(value, cfg.http_port)) { error = "invalid --http-port"; return false; }
            continue;
        }
        if (requireValue(argc, argv, i, arg, "name", value, missing)) {
            if (missing) { error = "--name requires a value"; return false; }
            cfg.name = value;
            continue;
        }
        if (requireValue(argc, argv, i, arg, "auto-share", value, missing)) {
            if (missing) { error = "--auto-share requires a value"; return false; }
            cfg.auto_share = value;
            continue;
        }
        if (requireValue(argc, argv, i, arg, "log-level", value, missing)) {
            if (missing || !parseLogLevel(value, cfg.log_level)) { error = "invalid --log-level"; return false; }
            continue;
        }
        if (requireValue(argc, argv, i, arg, "token", value, missing)) {
            if (missing) { error = "--token requires a value"; return false; }
            cfg.api_token = value;
            continue;
        }
        if (requireValue(argc, argv, i, arg, "config", value, missing)) {
            if (missing) { error = "--config requires a value"; return false; }
            continue; /* already loaded above */
        }
        error = "unknown argument: " + arg;
        return false;
    }

    /* Restore persisted backup-all setting unless explicitly configured. */
    cfg.data_dir = expandTilde(cfg.data_dir);
    if (!cfg.auto_share.empty())
        cfg.auto_share = expandTilde(cfg.auto_share);

    if (!backup_set) {
        bool saved = false;
        if (readStateBool(cfg.data_dir + "/backup_all", saved))
            cfg.backup_all = saved;
    }

    if (cfg.data_dir.empty()) { error = "data directory must not be empty"; return false; }
    if (!normalizePublicUrl(cfg.public_url, error))
        return false;
    if (cfg.http_bind.empty()) { error = "http bind address must not be empty"; return false; }
    if (hasUnsafeHeaderChars(cfg.api_token)) {
        error = "api token must not contain control characters";
        return false;
    }
    if (!isLoopbackHttpBind(cfg.http_bind) && cfg.api_token.empty()) {
        error = "an API token is required when http_bind is not loopback "
                "(set --token or PEERIA_API_TOKEN)";
        return false;
    }
    if (cfg.listen_port < 1 || cfg.listen_port > 65535) { error = "listen port out of range"; return false; }
    if (cfg.dht_port < 1 || cfg.dht_port > 65535) { error = "DHT port out of range"; return false; }
    if (cfg.http_port < 1 || cfg.http_port > 65535) { error = "HTTP port out of range"; return false; }
    if (cfg.advertise_addrs.size() >= 512) { error = "advertise_addrs is too long"; return false; }
    if (!cfg.advertise_addrs.empty()) {
        size_t pos = 0;
        while (pos <= cfg.advertise_addrs.size()) {
            const size_t comma = cfg.advertise_addrs.find(',', pos);
            const std::string item = trim(cfg.advertise_addrs.substr(
                pos, comma == std::string::npos ? std::string::npos : comma - pos));
            if (!item.empty()) {
                char host[128];
                uint16_t port = 0;
                if (p2pp_parse_host_port(item.c_str(), host, sizeof(host),
                                         &port) != 0) {
                    error = "advertise_addrs must be a comma-separated HOST:PORT list (bracket IPv6 literals)";
                    return false;
                }
            }
            if (comma == std::string::npos) break;
            pos = comma + 1;
        }
    }
    if (cfg.ssh_port < 1 || cfg.ssh_port > 65535) { error = "SSH port out of range"; return false; }
    if (cfg.tunnel_port < 1 || cfg.tunnel_port > 65535) { error = "tunnel port out of range"; return false; }
    if (cfg.ssh_bind.empty()) { error = "ssh bind address must not be empty"; return false; }
    if (cfg.public_host.empty()) { error = "public host must not be empty"; return false; }
    if (cfg.mirror_quota_mb < 0) { error = "mirror quota must not be negative"; return false; }
    if (cfg.cache_quota_mb < 0) { error = "cache quota must not be negative"; return false; }
    if (cfg.socks_proxy.size() >= 256) { error = "socks_proxy is too long"; return false; }
    if (cfg.parent_tunnel.size() >= 256) { error = "parent_tunnel is too long"; return false; }
    if (!cfg.parent_tunnel.empty()) {
        char host[128];
        uint16_t port = 0;
        if (p2pp_parse_host_port(cfg.parent_tunnel.c_str(), host,
                                 sizeof(host), &port) != 0) {
            error = "parent_tunnel must be HOST:PORT";
            return false;
        }
    }
    if (cfg.unix_socket.size() >= 104) { error = "unix socket path too long"; return false; }
    if (cfg.worker_daily_provision_limit < 0) {
        error = "worker daily provision limit must not be negative";
        return false;
    }
    if (cfg.mailbox_ttl_hours < 1) { error = "mailbox TTL must be at least 1 hour"; return false; }
    if (cfg.mailbox_max_items < 1) { error = "mailbox max items must be at least 1"; return false; }
    if (cfg.ssh_max_sessions < 1 || cfg.ssh_max_sessions > 64) { error = "ssh_max_sessions out of range"; return false; }
    if (cfg.ssh_idle_timeout < 15 || cfg.ssh_idle_timeout > 3600) { error = "ssh_idle_timeout out of range"; return false; }
    if (cfg.companion_enabled &&
        (cfg.ssh_port == cfg.listen_port || cfg.ssh_port == cfg.http_port ||
         cfg.tunnel_port == cfg.listen_port || cfg.tunnel_port == cfg.http_port ||
         cfg.ssh_port == cfg.tunnel_port)) {
        error = "companion ssh_port/tunnel_port must not conflict with listen_port/http_port";
        return false;
    }
    return true;
}

void printServerUsage(const char *prog)
{
    std::printf(
        "Peeria Node — headless peer-to-peer server\n"
        "\n"
        "Usage: %s [options]\n"
        "\n"
        "Options:\n"
        "  --data-dir DIR          State directory (default: $PEERIA_DATA_DIR or ~/.peeria)\n"
        "  --listen-port N         BitTorrent listen port (default: 6881)\n"
        "  --dht-port N            DHT UDP port (default: 6881)\n"
        "  --http-bind ADDR        Web/API bind address (default: 127.0.0.1)\n"
        "  --http-port N           Web/API port (default: 8787)\n"
        "  --name NAME             Profile display name\n"
        "  --auto-share DIR        Share and seed every file in DIR\n"
        "  --recursive             Include sub-folders for --auto-share\n"
        "  --backup-all            Auto-fetch and cache catalog collections shared by contacts\n"
        "  --publish-profile       Publish the profile on startup\n"
        "  --upnp / --no-upnp      Enable or disable UPnP discovery (default: disabled)\n"
        "  --dht-read-only / --no-dht-read-only  BEP-43 read-only DHT mode (no query replies, ro=1)\n"
        "  --utp / --no-utp        Enable BEP-29 uTP peer transport with TCP fallback (default: off)\n"
        "  --log-level LEVEL       trace, debug, info, warn, error, fatal (default: info)\n"
        "  --token TOKEN           Require this API token for /api/* requests (required for non-loopback binds)\n"
        "  --http-allowed-host H   Extra allowed Host header (repeatable; for reverse proxies)\n"
        "  --advertise-addrs LIST  Comma-separated public host:port endpoints for identity record\n"
        "  --public-url URL        Public http(s) base URL for explicit public collection WebSeed exports\n"
        "  --lan-discovery / --no-lan-discovery  Enable/disable LAN multicast discovery\n"
        "  --companion             Enable managed OpenSSH companion gateway for the parent\n"
        "  --ssh-bind ADDR         Companion SSH listen address (default: 127.0.0.1)\n"
        "  --ssh-port N            Companion SSH port (default: 2222)\n"
        "  --public-host HOST      Public host advertised for SSH and parent tunnel\n"
        "  --tunnel-port N         Public TCP port allocated for parent reverse tunnel (default: 16881)\n"
        "  --sshd-bin PATH         Explicit sshd binary path (default: autodetect)\n"
        "  --mirror-quota-mb N     Companion parent-only mirror quota in MiB (0 = unlimited)\n"
        "  --mailbox-ttl-hours N   Encrypted offline mailbox item TTL in hours (default: 72)\n"
        "  --mailbox-max-items N   Encrypted offline mailbox item quota (default: 500)\n"
        "  --ssh-max-sessions N    Managed sshd MaxSessions limit (default: 4)\n"
        "  --ssh-idle-timeout N    Managed sshd idle timeout in seconds (default: 90)\n"
        "  --companion-url URL     Paired companion node base URL for automatic directory updates\n"
        "  --companion-api-token T API token for the paired companion node (if required)\n"
        "  --unix-socket PATH      Also serve the HTTP API on a Unix-domain socket (mode 0600)\n"
        "  --cache-quota-mb N      Automatic unpinned cached-media quota in MiB (0 = unlimited)\n"
        "  --dht-assist / --no-dht-assist  Companion node announces the parent tunnel endpoint in the DHT (default: on)\n"
        "  --socks-proxy URL       Optional SOCKS5/HTTP proxy for outbound channel relay fetches\n"
        "  --parent-tunnel H:P     Reuse a paired companion reverse tunnel to reach the primary device\n"
        "  --seed-key-file PATH    Encrypt identity/root/device seed files at rest with key material from PATH\n"
        "  --link-previews / --no-link-previews  Fetch/cache page and video-link previews automatically (default: on)\n"
        "  --allow-private-relays  Allow loopback/LAN hosts for channel relay fetches (default: off)\n"
        "  --worker-provider ID=CMD  Child-node provider command (repeatable; JSON stdin/stdout protocol)\n"
        "  --worker-provisioner-env-file PATH  KEY=VALUE secrets passed only to worker provider commands\n"
        "  --worker-daily-provision-limit N  Max child workers provisioned per UTC day (0 = unlimited)\n"
        "  --worker-primary-host HOST  Address child workers use to connect back to this primary\n"
        "  --config FILE           Config file (default: <data-dir>/node.conf)\n"
        "  --version               Print version and exit\n"
        "  --help                  Show this help\n"
        "\n"
        "Environment variables mirror the options with a PEERIA_ prefix\n"
        "(PEERIA_DATA_DIR, PEERIA_LISTEN_PORT, PEERIA_DHT_PORT, PEERIA_HTTP_BIND,\n"
        "PEERIA_HTTP_PORT, PEERIA_NAME, PEERIA_AUTO_SHARE, PEERIA_AUTO_SHARE_RECURSIVE,\n"
        "PEERIA_BACKUP_ALL, PEERIA_PUBLISH_PROFILE, PEERIA_UPNP, PEERIA_LOG_LEVEL,\n"
        "PEERIA_API_TOKEN, PEERIA_HTTP_ALLOWED_HOSTS, PEERIA_ALLOW_PRIVATE_RELAYS,\n"
        "PEERIA_ADVERTISE_ADDRS, PEERIA_PUBLIC_URL, PEERIA_DHT_READ_ONLY, PEERIA_UTP, PEERIA_LAN_DISCOVERY, PEERIA_COMPANION,\n"
        "PEERIA_SSH_BIND, PEERIA_SSH_PORT, PEERIA_PUBLIC_HOST, PEERIA_TUNNEL_PORT,\n"
        "PEERIA_SSHD_BIN, PEERIA_COMPANION_URL, PEERIA_COMPANION_API_TOKEN,\n"
        "PEERIA_UNIX_SOCKET, PEERIA_CACHE_QUOTA_MB, PEERIA_DHT_ASSIST, PEERIA_SOCKS_PROXY, PEERIA_PARENT_TUNNEL,\n"
        "PEERIA_SEED_KEY_FILE, PEERIA_LINK_PREVIEWS, PEERIA_WORKER_PROVIDER, PEERIA_WORKER_PROVISIONER_ENV_FILE,\n"
        "PEERIA_WORKER_DAILY_PROVISION_LIMIT, PEERIA_WORKER_PRIMARY_HOST).\n",
        prog);
}
