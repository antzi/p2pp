#include "p2pp/peer_priority.h"
#include "p2pp/anti_censor.h"

#include <string.h>

static int same_family_len(const uint8_t *ip, int len)
{
    if (!ip || (len != 4 && len != 16))
        return -1;
    return len;
}

int p2pp_bep40_peer_priority(const uint8_t *ip1, int ip1_len, uint16_t port1,
                             const uint8_t *ip2, int ip2_len, uint16_t port2,
                             uint32_t *priority_out)
{
    if (!priority_out || same_family_len(ip1, ip1_len) < 0 ||
        same_family_len(ip2, ip2_len) < 0 || ip1_len != ip2_len)
        return -1;

    if (memcmp(ip1, ip2, (size_t)ip1_len) == 0) {
        uint16_t low = port1 <= port2 ? port1 : port2;
        uint16_t high = port1 <= port2 ? port2 : port1;
        uint8_t buf[4] = {
            (uint8_t)(low >> 8), (uint8_t)(low & 0xFF),
            (uint8_t)(high >> 8), (uint8_t)(high & 0xFF)
        };
        *priority_out = p2pp_crc32c(buf, sizeof(buf));
        return 0;
    }

    const uint8_t *a = ip1;
    const uint8_t *b = ip2;
    if (memcmp(a, b, (size_t)ip1_len) > 0) {
        const uint8_t *tmp = a;
        a = b;
        b = tmp;
    }

    if (ip1_len == 4) {
        uint8_t mask[4] = {0xFF, 0xFF, 0x55, 0x55};
        if (memcmp(a, b, 2) == 0) {
            if (memcmp(a, b, 3) == 0) {
                mask[2] = 0xFF;
                mask[3] = 0xFF;
            } else {
                mask[2] = 0xFF;
            }
        }
        uint8_t buf[8];
        for (int i = 0; i < 4; ++i) {
            buf[i] = a[i] & mask[i];
            buf[4 + i] = b[i] & mask[i];
        }
        *priority_out = p2pp_crc32c(buf, sizeof(buf));
        return 0;
    }

    uint8_t ba[16], bb[16];
    memcpy(ba, a, 16);
    memcpy(bb, b, 16);
    size_t offset = 0xff;
    for (size_t i = 0; i < 16; ++i) {
        if (offset == 0xff && ba[i] != bb[i]) {
            offset = i + 1 > 5 ? i + 1 : 5;
        } else if (i > offset) {
            ba[i] &= 0x55;
            bb[i] &= 0x55;
        }
    }
    uint8_t buf[32];
    memcpy(buf, ba, 16);
    memcpy(buf + 16, bb, 16);
    *priority_out = p2pp_crc32c(buf, sizeof(buf));
    return 0;
}
