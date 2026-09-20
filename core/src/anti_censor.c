#include "p2pp/anti_censor.h"
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>

void p2pp_random_bytes(uint8_t *buf, size_t len)
{
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd >= 0) {
        size_t done = 0;
        while (done < len) {
            ssize_t n = read(fd, buf + done, len - done);
            if (n <= 0) break;
            done += n;
        }
        close(fd);
    }
}

uint16_t p2pp_random_port(uint16_t min, uint16_t max)
{
    uint16_t range = max - min;
    uint16_t r;
    p2pp_random_bytes((uint8_t *)&r, sizeof(r));
    return min + (r % range);
}

static uint32_t crc32c_table[256];
static int crc32c_table_ready = 0;

static void crc32c_init(void)
{
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t crc = i;
        for (int j = 0; j < 8; j++) {
            if (crc & 1)
                crc = (crc >> 1) ^ 0x82F63B78;
            else
                crc >>= 1;
        }
        crc32c_table[i] = crc;
    }
    crc32c_table_ready = 1;
}

uint32_t p2pp_crc32c(const void *data, size_t len)
{
    if (!crc32c_table_ready) crc32c_init();
    const uint8_t *p = data;
    uint32_t crc = 0xFFFFFFFF;
    for (size_t i = 0; i < len; i++) {
        crc = crc32c_table[(crc ^ p[i]) & 0xFF] ^ (crc >> 8);
    }
    return crc ^ 0xFFFFFFFF;
}

void p2pp_compute_node_id(uint8_t node_id[20], const uint8_t ip[4])
{
    uint32_t hash = p2pp_crc32c(ip, 4);
    memset(node_id, 0, 20);
    node_id[0] = (hash >> 24) & 0xFF;
    node_id[1] = (hash >> 16) & 0xFF;
    node_id[2] = (hash >> 8) & 0xF0;
    p2pp_random_bytes(node_id + 3, 17);
}

void p2pp_pad_packet(uint8_t **buf, size_t *len, size_t target_min)
{
    if (*len >= target_min) return;
    size_t new_len = target_min + (rand() % 64);
    uint8_t *new_buf = realloc(*buf, new_len);
    if (!new_buf) return;
    p2pp_random_bytes(new_buf + *len, new_len - *len);
    *buf = new_buf;
    *len = new_len;
}

uint32_t p2pp_random_delay_ms(uint32_t min_ms, uint32_t max_ms)
{
    uint32_t range = max_ms - min_ms;
    uint32_t r;
    p2pp_random_bytes((uint8_t *)&r, sizeof(r));
    return min_ms + (r % range);
}
