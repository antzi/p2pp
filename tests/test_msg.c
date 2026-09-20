/* End-to-end message test: two processes on the same host discover each
 * other over the LAN and exchange a chat message. */

#include "p2pp/daemon.h"
#include "p2pp/log.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <getopt.h>
#include <stdatomic.h>
#include <pthread.h>

static atomic_int g_received = 0;
static char g_received_text[512];

typedef struct {
    p2pp_daemon_t *d;
    char magnet[512];
} dl_arg_t;

static void do_download(void *ud)
{
    dl_arg_t *a = ud;
    printf("[DOWNLOAD] %s\n", a->magnet);
    fflush(stdout);
    p2pp_download(a->d, a->magnet, NULL, NULL);
    free(a);
}

static void on_event(const p2pp_event_t *event, void *ud)
{
    p2pp_daemon_t *d = ud;
    if (event->type == P2PP_EVENT_MESSAGE_RECEIVED) {
        size_t n = event->u.message.msg_len;
        if (n >= sizeof(g_received_text)) n = sizeof(g_received_text) - 1;
        memcpy(g_received_text, event->u.message.msg, n);
        g_received_text[n] = '\0';
        atomic_store(&g_received, 1);
        printf("[MSG] %s\n", g_received_text);
        fflush(stdout);
    } else if (event->type == P2PP_EVENT_TORRENT_ANNOUNCED) {
        char ih[41];
        for (int i = 0; i < 20; i++)
            snprintf(ih + i * 2, 3, "%02x", event->u.announced.infohash[i]);
        printf("[ANNOUNCE] %s %s %llu\n", ih, event->u.announced.name,
               (unsigned long long)event->u.announced.size);
        fflush(stdout);

        static char downloaded[64][41];
        static int downloaded_count = 0;
        int already = 0;
        for (int i = 0; i < downloaded_count; i++)
            if (strcmp(downloaded[i], ih) == 0) { already = 1; break; }

        if (getenv("MSG_AUTO_DOWNLOAD") && d && !already &&
            downloaded_count < 64) {
            snprintf(downloaded[downloaded_count++], 41, "%s", ih);
            dl_arg_t *a = malloc(sizeof(*a));
            if (a) {
                a->d = d;
                snprintf(a->magnet, sizeof(a->magnet),
                         "magnet:?xt=urn:btih:%s&dn=%s", ih,
                         event->u.announced.name);
                p2pp_daemon_post(d, do_download, a);
            }
        }
    } else if (event->type == P2PP_EVENT_DOWNLOAD_COMPLETE) {
        char ih[41];
        for (int i = 0; i < 20; i++)
            snprintf(ih + i * 2, 3, "%02x", (unsigned char)event->u.progress.infohash[i]);
        printf("[COMPLETE] %s\n", ih);
        fflush(stdout);
    }
}

static void *run_daemon(void *arg)
{
    p2pp_daemon_run((p2pp_daemon_t *)arg);
    return NULL;
}

typedef struct {
    p2pp_daemon_t *d;
    uint8_t pk[32];
    char msg[256];
} send_arg_t;

static void do_send(void *ud)
{
    send_arg_t *a = ud;
    p2pp_send_message(a->d, a->pk, a->msg, strlen(a->msg));
    printf("[SENT] %s\n", a->msg);
    fflush(stdout);
}

typedef struct {
    p2pp_daemon_t *d;
    uint8_t pk[32];
} add_contact_arg_t;

static void do_add_contact(void *ud)
{
    add_contact_arg_t *a = ud;
    p2pp_daemon_add_contact(a->d, a->pk, "peer");
    if (getenv("MSG_AUTO_DL_CONTACT"))
        p2pp_daemon_set_contact_auto_download(a->d, a->pk, 1);
    free(a);
}

static int g_publish = 0;

static void do_publish(void *ud)
{
    p2pp_daemon_t *d = ud;
    p2pp_daemon_set_profile_name(d, "TestBot");
    char magnet[512] = {0};
    if (p2pp_daemon_publish_profile(d, 1, magnet, sizeof(magnet)) == 0) {
        printf("[PROFILE] %s\n", magnet);
        fflush(stdout);
    }
}

static const char *g_share_file = NULL;

static void do_autoshare(void *ud)
{
    p2pp_daemon_t *d = ud;
    const char *folder = getenv("MSG_AUTOSHARE_FOLDER");
    if (folder && folder[0]) {
        p2pp_daemon_set_auto_share(d, 1, folder, 1);
        printf("[AUTOSHARE] %s\n", folder);
        fflush(stdout);
    }
}

static void do_share(void *ud)
{
    p2pp_daemon_t *d = ud;
    if (!g_share_file) return;
    char magnet[512] = {0};
    if (p2pp_torrent_create(d, g_share_file, "shared",
                            magnet, sizeof(magnet)) == 0) {
        printf("[SHARED] %s\n", magnet);
        fflush(stdout);
    }
}

static int hex2bin(const char *hex, uint8_t *out, size_t out_len)
{
    for (size_t i = 0; i < out_len; i++) {
        unsigned int b;
        if (sscanf(hex + i * 2, "%2x", &b) != 1) return -1;
        out[i] = (uint8_t)b;
    }
    return 0;
}

int main(int argc, char **argv)
{
    const char *data_dir = "/tmp/p2pp_msgtest";
    int port = 0, dht_port = 0, duration = 40;
    const char *peer_pk_hex = NULL;
    const char *message = NULL;

    static struct option opts[] = {
        {"data-dir", required_argument, 0, 'd'},
        {"port", required_argument, 0, 'p'},
        {"dht-port", required_argument, 0, 'u'},
        {"peer-pk", required_argument, 0, 'k'},
        {"message", required_argument, 0, 'm'},
        {"duration", required_argument, 0, 't'},
        {"share", required_argument, 0, 's'},
        {"publish", no_argument, 0, 'P'},
        {0, 0, 0, 0}
    };
    int c;
    while ((c = getopt_long(argc, argv, "", opts, NULL)) != -1) {
        switch (c) {
        case 'd': data_dir = optarg; break;
        case 'p': port = atoi(optarg); break;
        case 'u': dht_port = atoi(optarg); break;
        case 'k': peer_pk_hex = optarg; break;
        case 'm': message = optarg; break;
        case 't': duration = atoi(optarg); break;
        case 's': g_share_file = optarg; break;
        case 'P': g_publish = 1; break;
        }
    }

    p2pp_config_t *cfg = p2pp_config_default();
    if (port > 0) cfg->listen_port = port;
    if (dht_port > 0) cfg->dht_port = dht_port;
    snprintf(cfg->data_dir, sizeof(cfg->data_dir), "%s", data_dir);
    snprintf(cfg->db_path, sizeof(cfg->db_path), "%s/state.db", data_dir);
    snprintf(cfg->log_file, sizeof(cfg->log_file), "%s/test.log", data_dir);
    cfg->log_level = getenv("MSG_DEBUG") ? P2PP_LOG_DEBUG : P2PP_LOG_INFO;

    p2pp_daemon_t *d = p2pp_daemon_create(cfg);
    free(cfg);
    if (!d) { fprintf(stderr, "daemon create failed\n"); return 1; }

    p2pp_daemon_set_event_cb(d, on_event, d);

    const uint8_t *pk = p2pp_daemon_get_identity_pk(d);
    char pk_hex[65];
    for (int i = 0; i < 32; i++) snprintf(pk_hex + i * 2, 3, "%02x", pk[i]);
    printf("[IDENTITY] %s\n", pk_hex);
    fflush(stdout);

    pthread_t th;
    pthread_create(&th, NULL, run_daemon, d);

    static uint8_t peer_pk[32];
    int have_peer = 0;
    if (peer_pk_hex) {
        if (hex2bin(peer_pk_hex, peer_pk, 32) != 0) {
            fprintf(stderr, "bad peer pk\n");
            return 1;
        }
        have_peer = 1;
    }

    sleep(2);

    if (have_peer) {
        add_contact_arg_t *ac = malloc(sizeof(*ac));
        if (ac) {
            ac->d = d;
            memcpy(ac->pk, peer_pk, 32);
            p2pp_daemon_post(d, do_add_contact, ac);
        }
    }

    if (g_share_file)
        p2pp_daemon_post(d, do_share, d);
    if (getenv("MSG_AUTOSHARE_FOLDER"))
        p2pp_daemon_post(d, do_autoshare, d);
    if (g_publish)
        p2pp_daemon_post(d, do_publish, d);

    if (have_peer && message) {
        static send_arg_t arg;
        arg.d = d;
        memcpy(arg.pk, peer_pk, 32);
        snprintf(arg.msg, sizeof(arg.msg), "%s", message);
        p2pp_daemon_post(d, do_send, &arg);
    }

    sleep((unsigned)duration);

    p2pp_daemon_stop(d);
    pthread_join(th, NULL);
    p2pp_daemon_destroy(d);

    /* The received flag only matters on the receiving side; the sender
       exits successfully once it has sent. */
    if (!message)
        printf("[RESULT] %s\n", atomic_load(&g_received) ? "PASS" : "FAIL");
    return 0;
}
