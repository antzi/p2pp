/* Regression test for the daemon action queue:
 * - indices must wrap modulo MAX_ACTIONS (more than 256 actions total);
 * - concurrent producers must be safe;
 * - callbacks must run exactly once. */
#include "p2pp/daemon.h"
#include "p2pp/log.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static atomic_int g_executed = 0;

static void action_cb(void *ud)
{
    (void)ud;
    atomic_fetch_add(&g_executed, 1);
}

typedef struct {
    p2pp_daemon_t *d;
    int count;
} producer_arg_t;

static void *producer(void *ud)
{
    producer_arg_t *a = ud;
    int sent = 0;
    int spin = 0;
    while (sent < a->count) {
        if (p2pp_daemon_post(a->d, action_cb, NULL) == 0) {
            sent++;
            spin = 0;
        } else {
            usleep(1000);
            if (++spin > 5000) {
                fprintf(stderr, "producer timed out (queue stuck)\n");
                break;
            }
        }
    }
    return NULL;
}

int main(void)
{
    p2pp_config_t *def = p2pp_config_default();
    p2pp_config_t cfg = *def;
    free(def);

    char tmpl[] = "/tmp/p2pp-actions-XXXXXX";
    char *dir = mkdtemp(tmpl);
    if (!dir) {
        perror("mkdtemp");
        return 1;
    }
    cfg.skip_upnp = 1;
    cfg.log_level = P2PP_LOG_ERROR;
    snprintf(cfg.data_dir, sizeof(cfg.data_dir), "%s", dir);
    snprintf(cfg.db_path, sizeof(cfg.db_path), "%s/state.db", dir);
    cfg.log_file[0] = '\0';
    int base = 22000 + (int)(getpid() % 5000);
    cfg.listen_port = base;
    cfg.dht_port = base + 1;

    p2pp_daemon_t *d = p2pp_daemon_create(&cfg);
    if (!d) {
        fprintf(stderr, "daemon_create failed\n");
        return 1;
    }

    /* Run the daemon loop in a background thread. */
    pthread_t thread;
    if (pthread_create(&thread, NULL, (void *(*)(void *))p2pp_daemon_run, d) != 0) {
        fprintf(stderr, "pthread_create failed\n");
        return 1;
    }

    /* 4 producers x 350 actions = 1400 actions (> 5 wraps of the 256 ring). */
    enum { PRODUCERS = 4, PER_PRODUCER = 350 };
    pthread_t prod[PRODUCERS];
    producer_arg_t args[PRODUCERS];
    for (int i = 0; i < PRODUCERS; ++i) {
        args[i].d = d;
        args[i].count = PER_PRODUCER;
        pthread_create(&prod[i], NULL, producer, &args[i]);
    }
    for (int i = 0; i < PRODUCERS; ++i)
        pthread_join(prod[i], NULL);

    const int expected = PRODUCERS * PER_PRODUCER;
    for (int i = 0; i < 10000 && atomic_load(&g_executed) < expected; ++i)
        usleep(1000);

    int executed = atomic_load(&g_executed);
    p2pp_daemon_stop(d);
    pthread_join(thread, NULL);
    p2pp_daemon_destroy(d);

    if (executed != expected) {
        fprintf(stderr, "FAIL: expected %d actions, executed %d\n", expected, executed);
        return 1;
    }
    printf("test_actions: %d actions executed correctly across queue wraps\n", executed);
    return 0;
}
