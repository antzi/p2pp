#include "p2pp/daemon.h"
#include "p2pp/log.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <getopt.h>
#include <time.h>
#include <sys/stat.h>
#include <pthread.h>
#include <stdatomic.h>

typedef struct {
    atomic_int peers;
    atomic_int download_done;
    atomic_size_t downloaded;
    atomic_size_t total;
    atomic_int ready;
} test_state_t;

static volatile int g_running = 1;
static atomic_int g_daemon_ready = 0;

static void on_event(const p2pp_event_t *event, void *ud)
{
    test_state_t *st = ud;
    switch (event->type) {
    case P2PP_EVENT_PEER_CONNECTED:
        atomic_fetch_add(&st->peers, 1);
        fprintf(stderr, "[PEER] connected\n");
        break;
    case P2PP_EVENT_PEER_DISCONNECTED:
        {
            int p = atomic_load(&st->peers);
            if (p > 0) atomic_store(&st->peers, p - 1);
        }
        fprintf(stderr, "[PEER] disconnected\n");
        break;
    case P2PP_EVENT_DOWNLOAD_COMPLETE:
        atomic_store(&st->download_done, 1);
        fprintf(stderr, "\n[DOWNLOAD] complete\n");
        break;
    case P2PP_EVENT_DOWNLOAD_PROGRESS:
        atomic_store(&st->downloaded, event->u.progress.downloaded);
        atomic_store(&st->total, event->u.progress.total);
        if (event->u.progress.total > 0)
            fprintf(stderr, "\r[PROGRESS] %zu/%zu (%.1f%%)",
                    event->u.progress.downloaded, event->u.progress.total,
                    100.0 * event->u.progress.downloaded / event->u.progress.total);
        break;
    case P2PP_EVENT_ERROR:
        fprintf(stderr, "[ERROR] %s\n", event->u.error.error);
        break;
    }
}

static void sighandler(int sig)
{
    (void)sig;
    g_running = 0;
}

static void *run_daemon(void *arg)
{
    p2pp_daemon_t *d = arg;
    atomic_store(&g_daemon_ready, 1);
    p2pp_daemon_run(d);
    return NULL;
}

static void print_usage(const char *prog)
{
    fprintf(stderr,
        "Usage: %s [options]\n\n"
        "Modes:\n"
        "  --mode share     Create torrent for --file and seed it\n"
        "  --mode download  Download from --magnet link\n\n"
        "Options:\n"
        "  --file <path>        File to share (share mode)\n"
        "  --magnet <uri>       Magnet link (download mode)\n"
        "  --port <port>        TCP listen port (default: random)\n"
        "  --dht-port <port>    UDP DHT port (default: random)\n"
        "  --data-dir <path>    Data directory (default: /tmp/p2pp_harness)\n"
        "  --connect <ip:port>  Directly connect to peer\n"
        "  --duration <secs>    Run duration (default: 30)\n"
        "  --log-level <0-5>    Log level (default: 3=INFO)\n"
        "\nOutput (stderr):\n"
        "  [IDENTITY] <hex>        Daemon identity public key\n"
        "  [MAGNET] <uri>          Torrent magnet link (share mode)\n"
        "  [PEER] connected/disconnected\n"
        "  [PROGRESS] downloaded/total\n"
        "  [RESULT] PASS|FAIL      Final result\n",
        prog);
}

/* Structures for postAction payloads */
typedef struct {
    p2pp_daemon_t *d;
    const char *file;
    char magnet[512];
    atomic_int done;
    atomic_int result;
} share_payload_t;

typedef struct {
    p2pp_daemon_t *d;
    const char *magnet;
    char connect_ip[64];
    uint16_t connect_port;
    uint8_t infohash[20];
    int has_connect;
    atomic_int done;
} download_payload_t;

static void do_share(void *ud)
{
    share_payload_t *sp = ud;
    struct stat st;
    if (stat(sp->file, &st) < 0) {
        fprintf(stderr, "ERROR: cannot stat %s\n", sp->file);
        atomic_store(&sp->result, -1);
        atomic_store(&sp->done, 1);
        return;
    }

    /* Derive torrent name from filename */
    const char *basename = strrchr(sp->file, '/');
    basename = basename ? basename + 1 : sp->file;

    int rc = p2pp_torrent_create(sp->d, sp->file, basename,
                                  sp->magnet, sizeof(sp->magnet));
    if (rc < 0) {
        fprintf(stderr, "ERROR: failed to create torrent\n");
        atomic_store(&sp->result, -1);
        atomic_store(&sp->done, 1);
        return;
    }

    fprintf(stderr, "[MAGNET] %s\n", sp->magnet);
    fflush(stderr);
    fprintf(stderr, "[SHARE] seeding %s (%zu bytes)\n", sp->file, (size_t)st.st_size);
    atomic_store(&sp->result, 0);
}

static void do_download(void *ud)
{
    download_payload_t *dp = ud;

    p2pp_download(dp->d, dp->magnet, NULL, NULL);
    fprintf(stderr, "[DOWNLOAD] started\n");

    if (dp->has_connect) {
        fprintf(stderr, "[CONNECT] connecting to %s:%d\n",
                dp->connect_ip, dp->connect_port);
        p2pp_connect_peer(dp->d, dp->connect_ip, dp->connect_port, dp->infohash);
    }

    atomic_store(&dp->done, 1);
}

int main(int argc, char **argv)
{
    const char *mode = NULL;
    const char *file = NULL;
    const char *magnet = NULL;
    const char *data_dir = "/tmp/p2pp_harness";
    const char *connect_to = NULL;
    int port = 0;
    int dht_port = 0;
    int duration = 30;
    int log_level = P2PP_LOG_INFO;

    static struct option long_opts[] = {
        {"mode",       required_argument, NULL, 'm'},
        {"file",       required_argument, NULL, 'f'},
        {"magnet",     required_argument, NULL, 'M'},
        {"port",       required_argument, NULL, 'p'},
        {"dht-port",   required_argument, NULL, 'd'},
        {"data-dir",   required_argument, NULL, 'D'},
        {"connect",    required_argument, NULL, 'c'},
        {"duration",   required_argument, NULL, 't'},
        {"log-level",  required_argument, NULL, 'l'},
        {NULL, 0, NULL, 0}
    };

    int opt;
    while ((opt = getopt_long(argc, argv, "m:f:M:p:d:D:c:t:l:", long_opts, NULL)) != -1) {
        switch (opt) {
        case 'm': mode = optarg; break;
        case 'f': file = optarg; break;
        case 'M': magnet = optarg; break;
        case 'p': port = atoi(optarg); break;
        case 'd': dht_port = atoi(optarg); break;
        case 'D': data_dir = optarg; break;
        case 'c': connect_to = optarg; break;
        case 't': duration = atoi(optarg); break;
        case 'l': log_level = atoi(optarg); break;
        default:
            print_usage(argv[0]);
            return 1;
        }
    }

    if (!mode || (strcmp(mode, "share") != 0 && strcmp(mode, "download") != 0)) {
        print_usage(argv[0]);
        return 1;
    }
    if (strcmp(mode, "share") == 0 && !file) {
        fprintf(stderr, "ERROR: --file required for share mode\n");
        return 1;
    }
    if (strcmp(mode, "download") == 0 && !magnet) {
        fprintf(stderr, "ERROR: --magnet required for download mode\n");
        return 1;
    }

    signal(SIGINT, sighandler);
    signal(SIGTERM, sighandler);

    mkdir(data_dir, 0755);

    p2pp_config_t *cfg = p2pp_config_default();
    if (port > 0) cfg->listen_port = port;
    if (dht_port > 0) cfg->dht_port = dht_port;
    snprintf(cfg->data_dir, sizeof(cfg->data_dir), "%s", data_dir);
    snprintf(cfg->db_path, sizeof(cfg->db_path), "%s/state.db", data_dir);
    snprintf(cfg->log_file, sizeof(cfg->log_file), "%s/test.log", data_dir);
    cfg->log_level = log_level;

    test_state_t state = {0};
    atomic_init(&state.peers, 0);
    atomic_init(&state.download_done, 0);
    atomic_init(&state.downloaded, 0);
    atomic_init(&state.total, 0);
    atomic_init(&state.ready, 0);

    p2pp_daemon_t *d = p2pp_daemon_create(cfg);
    free(cfg);
    if (!d) {
        fprintf(stderr, "ERROR: failed to create daemon\n");
        return 1;
    }

    p2pp_daemon_set_event_cb(d, on_event, &state);

    const uint8_t *pk = p2pp_daemon_get_identity_pk(d);
    char pk_hex[65] = {0};
    for (int i = 0; i < 32; i++)
        snprintf(pk_hex + i * 2, 3, "%02x", pk[i]);
    fprintf(stderr, "[IDENTITY] %s\n", pk_hex);

    /* Start daemon in background thread */
    pthread_t daemon_tid;
    pthread_create(&daemon_tid, NULL, run_daemon, d);

    /* Wait for daemon to be ready */
    for (int i = 0; i < 50 && !atomic_load(&g_daemon_ready); i++)
        usleep(100000);

    if (!atomic_load(&g_daemon_ready)) {
        fprintf(stderr, "ERROR: daemon did not start\n");
        p2pp_daemon_stop(d);
        pthread_join(daemon_tid, NULL);
        p2pp_daemon_destroy(d);
        return 1;
    }

    /* Small extra delay for DHT/UPnP initialization */
    sleep(2);

    if (strcmp(mode, "share") == 0) {
        share_payload_t sp = {0};
        sp.d = d;
        sp.file = file;
        atomic_init(&sp.done, 0);
        atomic_init(&sp.result, 0);

        p2pp_daemon_post(d, do_share, &sp);

        /* Wait for torrent creation */
        for (int i = 0; i < 50 && !atomic_load(&sp.done); i++)
            usleep(100000);

        if (atomic_load(&sp.result) != 0) {
            p2pp_daemon_stop(d);
            pthread_join(daemon_tid, NULL);
            p2pp_daemon_destroy(d);
            return 1;
        }

        /* Wait for peers or timeout */
        time_t end = time(NULL) + duration;
        while (g_running && time(NULL) < end) {
            sleep(1);
        }

        int peers = atomic_load(&state.peers);
        fprintf(stderr, "[RESULT] %s\n", peers > 0 ? "PASS" : "FAIL (no peers connected)");

    } else {
        download_payload_t dp = {0};
        dp.d = d;
        dp.magnet = magnet;
        atomic_init(&dp.done, 0);

        if (connect_to) {
            const char *colon = strrchr(connect_to, ':');
            if (colon) {
                size_t iplen = colon - connect_to;
                if (iplen >= sizeof(dp.connect_ip)) iplen = sizeof(dp.connect_ip) - 1;
                memcpy(dp.connect_ip, connect_to, iplen);
                dp.connect_port = (uint16_t)atoi(colon + 1);
                dp.has_connect = 1;

                const char *xt = strstr(magnet, "xt=urn:btih:");
                if (xt) {
                    xt += 12;
                    for (int i = 0; i < 20 && xt[i * 2]; i++) {
                        unsigned int byte;
                        if (sscanf(xt + i * 2, "%2x", &byte) == 1)
                            dp.infohash[i] = (uint8_t)byte;
                    }
                }
            }
        }

        p2pp_daemon_post(d, do_download, &dp);

        for (int i = 0; i < 50 && !atomic_load(&dp.done); i++)
            usleep(100000);

        time_t end = time(NULL) + duration;
        while (g_running && time(NULL) < end) {
            if (atomic_load(&state.download_done)) break;
            sleep(1);
        }

        int complete = atomic_load(&state.download_done);
        int peers = atomic_load(&state.peers);
        fprintf(stderr, "\n[RESULT] %s\n",
                complete ? "PASS (complete)" :
                peers > 0 ? "PASS (peer connected)" : "FAIL (no peers)");
    }

    p2pp_daemon_stop(d);
    pthread_join(daemon_tid, NULL);
    p2pp_daemon_destroy(d);
    return 0;
}
