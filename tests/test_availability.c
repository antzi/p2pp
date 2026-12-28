#include "p2pp/log.h"
#include "p2pp/bt_wire.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

static int g_failures = 0;

#define CHECK(cond, msg)                                                       \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__);   \
            ++g_failures;                                                      \
        }                                                                      \
    } while (0)

static off_t file_size(const char *path)
{
    struct stat st;
    if (stat(path, &st) != 0)
        return -1;
    return st.st_size;
}

static void test_log_rotation(void)
{
    char dir[] = "/tmp/peeria-log-test-XXXXXX";
    if (!mkdtemp(dir)) {
        CHECK(0, "mkdtemp for log test");
        return;
    }
    char path[512];
    snprintf(path, sizeof(path), "%s/peeria.log", dir);
    p2pp_log_set_max_bytes(1024);
    CHECK(p2pp_log_get_max_bytes() == 1024, "log max bytes configured");
    CHECK(p2pp_log_set_file(path) == 0, "log file opened");
    p2pp_log_set_level(P2PP_LOG_INFO);
    char msg[160];
    memset(msg, 'x', sizeof(msg) - 1);
    msg[sizeof(msg) - 1] = '\0';
    for (int i = 0; i < 40; ++i)
        P2PP_INFO("rotation line %d %s", i, msg);
    p2pp_log_set_file(NULL);
    char backup[520];
    snprintf(backup, sizeof(backup), "%s.1", path);
    off_t active = file_size(path);
    off_t rotated = file_size(backup);
    CHECK(active > 0 && active <= 4096, "rotated active log size bounded");
    CHECK(rotated > 0 && rotated <= 4096, "rotated backup log size bounded");
    unlink(path);
    unlink(backup);
    rmdir(dir);
}

static void test_bt_send_cap(void)
{
    int fds[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) != 0) {
        CHECK(0, "socketpair for wire cap test");
        return;
    }
    int flags = fcntl(fds[0], F_GETFL, 0);
    fcntl(fds[0], F_SETFL, flags | O_NONBLOCK);
    const uint8_t ih[20] = {0};
    p2pp_bt_peer_t *peer = bt_peer_create(fds[0], ih, 0);
    CHECK(peer != NULL, "peer created");
    if (peer) {
        size_t chunk = 1024 * 1024;
        uint8_t *data = calloc(1, chunk);
        int overflowed = 0;
        for (int i = 0; i < 8 && data; ++i) {
            if (bt_peer_send_extended(peer, 1, data, chunk) < 0) {
                overflowed = 1;
                break;
            }
        }
        CHECK(overflowed && peer->send_overflow,
              "peer send buffer overflow is rejected and marked");
        CHECK(peer->send_cap <= P2PP_BT_SEND_MAX,
              "peer send buffer stays within cap");
        free(data);
        bt_peer_destroy(peer);
    }
    close(fds[1]);
}

int main(void)
{
    test_log_rotation();
    test_bt_send_cap();
    if (g_failures) {
        fprintf(stderr, "test_availability: %d failure(s)\n", g_failures);
        return 1;
    }
    printf("test_availability: all checks passed\n");
    return 0;
}
