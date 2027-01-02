#ifndef PEERIA_SERVER_CONFIG_H
#define PEERIA_SERVER_CONFIG_H

#include <string>
#include <utility>
#include <vector>

struct ServerConfig {
    std::string data_dir;
    int listen_port = 6881;
    int dht_port = 6881;
    std::string http_bind = "127.0.0.1";
    int http_port = 8787;
    std::string name;               /* profile display name override */
    std::string auto_share;         /* auto-share folder override (empty = keep core setting) */
    bool auto_share_recursive = false;
    bool backup_all = false;        /* auto-fetch/cache contact catalog collections */
    bool skip_upnp = true;          /* headless default: skip 3s UPnP discovery */
    bool dht_read_only = false;     /* BEP-43 read-only DHT mode */
    bool utp_enabled = false;       /* BEP-29 uTP transport (opt-in; TCP fallback) */
    int log_level = 2;              /* 0 trace .. 5 fatal (2 = info) */
    std::string api_token;          /* required for non-loopback binds; optional on loopback */
    std::string http_allowed_hosts; /* comma-separated extra Host header allowlist */
    bool allow_private_relays = false; /* opt-in for loopback/LAN relay URLs */
    bool publish_profile = false;   /* publish profile on startup */
    std::string advertise_addrs;    /* optional public host:port list for the identity record */
    std::string public_url;         /* optional public HTTP(S) base URL for WebSeed/public collection exports */
    bool lan_discovery = true;      /* join LAN discovery multicast (off for isolated/NAT tests) */
    bool companion_enabled = false; /* managed OpenSSH companion gateway */
    std::string ssh_bind = "127.0.0.1";
    int ssh_port = 2222;
    std::string public_host = "127.0.0.1"; /* advertised SSH/tunnel host */
    int tunnel_port = 16881;        /* public reverse-tunnel port for the parent */
    std::string sshd_bin;           /* optional explicit sshd path */
    int mirror_quota_mb = 0;        /* parent-only mirror quota in MiB (0 = unlimited) */
    int mailbox_ttl_hours = 72;     /* encrypted offline mailbox item TTL */
    int mailbox_max_items = 500;    /* encrypted offline mailbox item quota */
    int ssh_max_sessions = 4;       /* managed sshd MaxSessions */
    int ssh_idle_timeout = 90;      /* managed sshd idle timeout in seconds */
    std::string companion_url;      /* optional paired companion HTTP base URL */
    std::string companion_api_token; /* optional API token for companion updates */
    std::string unix_socket;        /* optional Unix-domain HTTP API socket path */
    int cache_quota_mb = 0;         /* cached contact media quota in MiB (0 = unlimited) */
    bool dht_assist = true;         /* companion node announces parent endpoint in DHT */
    bool link_previews = true;      /* automatically fetch link previews for Web UI/API */
    /* Persistent child-node deployment controller provider commands
       (ID=COMMAND entries, executed via /bin/sh -c with JSON stdin/stdout). */
    std::vector<std::pair<std::string, std::string>> worker_providers;
    std::string worker_provisioner_env_file;
    int worker_daily_provision_limit = 0;
    std::string worker_primary_host;
    std::string socks_proxy;        /* optional SOCKS5/HTTP proxy for outbound relay fetches */
    std::string parent_tunnel;      /* host:port of a paired companion reverse tunnel */
                                 /* (delegated/mobile devices reuse it to reach primary) */
    std::string seed_key_file;      /* optional key file for seed-at-rest encryption */
    std::string config_path;
    bool show_help = false;
    bool show_version = false;
};

/* Loads defaults, optional config file, environment variables and CLI flags. */
bool loadServerConfig(int argc, char **argv, ServerConfig &cfg, std::string &error);
void printServerUsage(const char *prog);

#endif
