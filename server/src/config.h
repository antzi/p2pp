#ifndef PEERIA_SERVER_CONFIG_H
#define PEERIA_SERVER_CONFIG_H

#include <string>

struct ServerConfig {
    std::string data_dir;
    int listen_port = 6881;
    int dht_port = 6881;
    std::string http_bind = "127.0.0.1";
    int http_port = 8787;
    std::string name;               /* profile display name override */
    std::string auto_share;         /* auto-share folder override (empty = keep core setting) */
    bool auto_share_recursive = false;
    bool backup_all = false;
    bool skip_upnp = true;          /* headless default: skip 3s UPnP discovery */
    int log_level = 2;              /* 0 trace .. 5 fatal (2 = info) */
    std::string api_token;          /* optional bearer token for /api/* */
    bool publish_profile = false;   /* publish profile on startup */
    std::string config_path;
    bool show_help = false;
    bool show_version = false;
};

/* Loads defaults, optional config file, environment variables and CLI flags. */
bool loadServerConfig(int argc, char **argv, ServerConfig &cfg, std::string &error);
void printServerUsage(const char *prog);

#endif
