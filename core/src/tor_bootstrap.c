#include "p2pp/tor_bootstrap.h"
#include "p2pp/log.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <signal.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <time.h>
#include <errno.h>

struct p2pp_tor_ctx {
    char socks_addr[64];
    int socks_port;
    char data_dir[256];
    char torrc_path[512];
    pid_t tor_pid;
    int is_ready;
    int pipe_fd[2];
};

static void write_torrc(p2pp_tor_ctx_t *ctx)
{
    FILE *f = fopen(ctx->torrc_path, "w");
    if (!f) return;
    fprintf(f, "SocksPort %s:%d\n", ctx->socks_addr, ctx->socks_port);
    fprintf(f, "DataDirectory %s/tor_data\n", ctx->data_dir);
    fprintf(f, "ControlPort 0\n");
    fprintf(f, "CookieAuthentication 0\n");
    fprintf(f, "Log notice stdout\n");
    fprintf(f, "ClientOnly 1\n");
    fclose(f);
}

static int wait_for_socks_port(p2pp_tor_ctx_t *ctx, int timeout_s)
{
    time_t start = time(NULL);
    while (time(NULL) - start < timeout_s) {
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) { sleep(1); continue; }

        struct sockaddr_in addr = {0};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(ctx->socks_port);
        inet_pton(AF_INET, ctx->socks_addr, &addr.sin_addr);

        int ret = connect(fd, (struct sockaddr *)&addr, sizeof(addr));
        close(fd);
        if (ret == 0) return 0;
        sleep(1);
    }
    return -1;
}

p2pp_tor_ctx_t *p2pp_tor_create(const char *socks_addr, int socks_port,
                                 const char *data_dir)
{
    p2pp_tor_ctx_t *ctx = calloc(1, sizeof(*ctx));
    if (!ctx) return NULL;

    strncpy(ctx->socks_addr, socks_addr ? socks_addr : "127.0.0.1",
            sizeof(ctx->socks_addr) - 1);
    ctx->socks_port = socks_port > 0 ? socks_port : 19050;
    strncpy(ctx->data_dir, data_dir ? data_dir : "/tmp/p2pp",
            sizeof(ctx->data_dir) - 1);

    snprintf(ctx->torrc_path, sizeof(ctx->torrc_path),
             "%s/torrc", ctx->data_dir);

    ctx->tor_pid = -1;
    ctx->is_ready = 0;
    return ctx;
}

void p2pp_tor_destroy(p2pp_tor_ctx_t *ctx)
{
    if (!ctx) return;
    p2pp_tor_stop(ctx);
    free(ctx);
}

int p2pp_tor_start(p2pp_tor_ctx_t *ctx, int timeout_s)
{
    if (ctx->is_ready) return 0;

    mkdir(ctx->data_dir, 0755);
    char tor_data_dir[512];
    snprintf(tor_data_dir, sizeof(tor_data_dir), "%s/tor_data", ctx->data_dir);
    mkdir(tor_data_dir, 0755);

    write_torrc(ctx);

    pid_t pid = fork();
    if (pid < 0) return -1;

    if (pid == 0) {
        char port_str[16];
        snprintf(port_str, sizeof(port_str), "%d", ctx->socks_port);

        execlp("tor", "tor",
               "-f", ctx->torrc_path,
               "--SocksPort", port_str,
               "--DataDirectory", tor_data_dir,
               "--Log", "notice stdout",
               NULL);
        _exit(1);
    }

    ctx->tor_pid = pid;
    P2PP_INFO("tor started pid=%d socks=%s:%d", pid, ctx->socks_addr, ctx->socks_port);

    if (wait_for_socks_port(ctx, timeout_s) < 0) {
        P2PP_ERROR("tor socks port not ready after %ds", timeout_s);
        p2pp_tor_stop(ctx);
        return -1;
    }

    ctx->is_ready = 1;
    return 0;
}

int p2pp_tor_is_ready(p2pp_tor_ctx_t *ctx)
{
    return ctx && ctx->is_ready;
}

void p2pp_tor_stop(p2pp_tor_ctx_t *ctx)
{
    if (!ctx || ctx->tor_pid <= 0) return;
    kill(ctx->tor_pid, SIGTERM);
    int status;
    waitpid(ctx->tor_pid, &status, 0);
    ctx->tor_pid = -1;
    ctx->is_ready = 0;
    P2PP_INFO("tor stopped");
}

int p2pp_tor_fetch_url(p2pp_tor_ctx_t *ctx, const char *url,
                       char *buf, size_t buf_cap, size_t *out_len)
{
    if (!ctx->is_ready) return -1;

    char proxy[128];
    snprintf(proxy, sizeof(proxy), "socks5h://%s:%d", ctx->socks_addr, ctx->socks_port);

    char cmd[2048];
    snprintf(cmd, sizeof(cmd),
             "curl -s --max-time 10 --proxy '%s' '%s'",
             proxy, url);

    FILE *fp = popen(cmd, "r");
    if (!fp) return -1;

    size_t total = 0;
    size_t n;
    while (total < buf_cap - 1 &&
           (n = fread(buf + total, 1, buf_cap - total - 1, fp)) > 0) {
        total += n;
    }
    buf[total] = 0;

    int ret = pclose(fp);
    if (out_len) *out_len = total;
    return (ret == 0 && total > 0) ? 0 : -1;
}

int p2pp_tor_fetch_bootstrap_nodes(p2pp_tor_ctx_t *ctx, const char *url,
                                   p2pp_bootstrap_node_t *nodes,
                                   int max_nodes, int *out_count)
{
    char buf[32 * 1024];
    size_t len = 0;

    if (p2pp_tor_fetch_url(ctx, url, buf, sizeof(buf), &len) < 0) {
        *out_count = 0;
        return -1;
    }

    int count = 0;
    char *line = buf;
    while (line && count < max_nodes) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;

        char ip[64] = {0};
        int port = 0;
        if (sscanf(line, "%63[^:]:%d", ip, &port) == 2 && port > 0) {
            if (strchr(ip, ':')) {
                inet_pton(AF_INET6, ip, nodes[count].ip);
                nodes[count].is_ipv6 = 1;
            } else {
                inet_pton(AF_INET, ip, nodes[count].ip);
                nodes[count].is_ipv6 = 0;
            }
            nodes[count].port = (uint16_t)port;
            count++;
        }

        line = nl ? nl + 1 : NULL;
    }

    *out_count = count;
    P2PP_INFO("tor fetched %d bootstrap nodes", count);
    return 0;
}
