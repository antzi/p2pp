#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <thread>

#include "api.h"
#include "config.h"
#include "http_server.h"
#include "node.h"

#ifndef PEERIA_VERSION
#define PEERIA_VERSION "0.16.0"
#endif

namespace {
volatile sig_atomic_t g_stop = 0;

void handleSignal(int)
{
    g_stop = 1;
}
} // namespace

int main(int argc, char **argv)
{
    ServerConfig cfg;
    std::string error;
    if (!loadServerConfig(argc, argv, cfg, error)) {
        std::fprintf(stderr, "p2ppd: %s\n\n", error.c_str());
        printServerUsage(argv[0]);
        return 2;
    }
    if (cfg.show_help) {
        printServerUsage(argv[0]);
        return 0;
    }
    if (cfg.show_version) {
        std::printf("p2ppd (Peeria Node) %s\n", PEERIA_VERSION);
        return 0;
    }

    std::signal(SIGINT, handleSignal);
    std::signal(SIGTERM, handleSignal);
    std::signal(SIGPIPE, SIG_IGN);

    Node node(cfg);
    if (!node.start(error)) {
        std::fprintf(stderr, "p2ppd: %s\n", error.c_str());
        return 1;
    }

    auto handler = [&](const HttpRequest &req) {
        return handleApiRequest(req, node, cfg);
    };
    HttpServer server(cfg.http_bind, cfg.http_port, handler);
    if (!server.start(error)) {
        std::fprintf(stderr, "p2ppd: %s\n", error.c_str());
        node.stop();
        node.join();
        return 1;
    }
    if (!node.startWorkerController(error)) {
        std::fprintf(stderr, "p2ppd: %s\n", error.c_str());
        server.stop();
        server.join();
        node.stop();
        node.join();
        return 1;
    }
    std::unique_ptr<HttpServer> unix_server;
    if (!cfg.unix_socket.empty()) {
        unix_server = std::make_unique<HttpServer>(cfg.unix_socket, handler);
        if (!unix_server->start(error)) {
            std::fprintf(stderr, "p2ppd: %s\n", error.c_str());
            server.stop();
            server.join();
            node.stop();
            node.join();
            return 1;
        }
    }

    NodeSnapshot snap = node.snapshot();
    std::printf("Peeria Node %s\n", PEERIA_VERSION);
    std::printf("  data dir : %s\n", cfg.data_dir.c_str());
    std::printf("  identity : %s\n", snap.identity_pk_hex.c_str());
    std::printf("  profile  : %s%s\n",
                snap.profile_name.empty() ? "(unnamed)" : snap.profile_name.c_str(),
                snap.profile_published ? " (published)" : " (not published)");
    std::printf("  network  : TCP %d, DHT/UDP %d%s%s\n",
                cfg.listen_port, cfg.dht_port, cfg.skip_upnp ? " (UPnP off)" : " (UPnP on)",
                cfg.dht_read_only ? " (DHT read-only)" : "");
    std::printf("  web ui   : http://%s:%d/%s\n",
                cfg.http_bind == "0.0.0.0" ? "127.0.0.1" : cfg.http_bind.c_str(),
                cfg.http_port, cfg.api_token.empty() ? "" : " (API token required)");
    if (!cfg.auto_share.empty())
        std::printf("  auto-share: %s%s\n", cfg.auto_share.c_str(),
                    cfg.auto_share_recursive ? " (recursive)" : "");
    if (snap.auto_share_enabled && cfg.auto_share.empty() && !snap.auto_share_folder.empty())
        std::printf("  auto-share: %s%s\n", snap.auto_share_folder.c_str(),
                    snap.auto_share_recursive ? " (recursive)" : "");
    if (!cfg.advertise_addrs.empty())
        std::printf("  advertise : %s\n", cfg.advertise_addrs.c_str());
    if (!cfg.unix_socket.empty())
        std::printf("  unix api  : %s\n", cfg.unix_socket.c_str());
    if (cfg.companion_enabled)
        std::printf("  companion : SSH %s:%d, parent tunnel %s:%d\n",
                    cfg.ssh_bind.c_str(), cfg.ssh_port,
                    cfg.public_host.c_str(), cfg.tunnel_port);
    std::printf("  seed at rest: %s\n",
                snap.seed_at_rest ? "encrypted (key file configured)" : "off");
    std::printf("  backup-all : %s\n", snap.backup_all ? "on" : "off");
    std::fflush(stdout);

    int exit_code = 0;
    while (!g_stop && !node.isFinished())
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    if (!g_stop && node.result() != 0)
        exit_code = 1;

    std::printf("p2ppd: shutting down\n");
    std::fflush(stdout);
    node.stopWorkerController();
    server.stop();
    if (unix_server)
        unix_server->stop();
    server.join();
    if (unix_server) {
        unix_server->join();
        unix_server.reset();
    }
    node.stop();
    node.join();
    return exit_code;
}
