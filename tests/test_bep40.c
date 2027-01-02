#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "p2pp/peer_priority.h"
#include "p2pp/anti_censor.h"

static int failures = 0;
#define CHECK(cond, msg) do { \
    if (!(cond)) { printf("  [FAIL] %s\n", msg); failures++; } \
    else { printf("  [PASS] %s\n", msg); } \
} while (0)

static void ip4(uint8_t out[4], unsigned a, unsigned b, unsigned c, unsigned d)
{
    out[0] = (uint8_t)a; out[1] = (uint8_t)b;
    out[2] = (uint8_t)c; out[3] = (uint8_t)d;
}

static void ip6hex(uint8_t out[16], const char *hex)
{
    for (int i = 0; i < 16; ++i) {
        unsigned v = 0;
        sscanf(hex + i * 2, "%2x", &v);
        out[i] = (uint8_t)v;
    }
}

static uint32_t priority4(const uint8_t a[4], uint16_t pa,
                          const uint8_t b[4], uint16_t pb)
{
    uint32_t p = 0;
    if (p2pp_bep40_peer_priority(a, 4, pa, b, 4, pb, &p) != 0) return 0;
    return p;
}

static uint32_t priority6(const uint8_t a[16], uint16_t pa,
                          const uint8_t b[16], uint16_t pb)
{
    uint32_t p = 0;
    if (p2pp_bep40_peer_priority(a, 16, pa, b, 16, pb, &p) != 0) return 0;
    return p;
}

int main(void)
{
    printf("BEP-40 canonical peer priority tests\n");
    uint8_t a[4], b[4];
    ip4(a, 123, 213, 32, 10);
    ip4(b, 98, 76, 54, 32);
    CHECK(priority4(a, 0, b, 0) == 0xec2d7224u,
          "BEP-40 IPv4 test vector 1");
    ip4(b, 123, 213, 32, 234);
    CHECK(priority4(a, 0, b, 0) == 0x99568189u,
          "BEP-40 IPv4 test vector 2 (same /24)");
    CHECK(priority4(a, 0, b, 0) == priority4(b, 0, a, 0),
          "BEP-40 priority is independent of argument order");

    /* Libtorrent BEP-40 examples/vectors. */
    ip4(a, 230, 12, 123, 3);
    CHECK(priority4(a, 0x4d2, a, 0x12c) == 0xae8b7034u,
          "same IP hashes sorted ports (0xae8b7034)");
    ip4(b, 230, 12, 123, 1);
    CHECK(priority4(b, 0x4d2, a, 0x12c) == 0x99c54d79u,
          "same /24 hashes full masks (0x99c54d79)");
    ip4(b, 230, 12, 23, 1);
    CHECK(priority4(b, 0x4d2, a, 0x12c) == 0x21fd5f80u,
          "same /16 uses 0xffffff55 mask (0x21fd5f80)");
    ip4(a, 230, 120, 23, 1);
    ip4(b, 230, 12, 123, 3);
    CHECK(priority4(a, 0x4d2, b, 0x12c) == 0xfa9a860eu,
          "different /16 uses 0xffff5555 mask (0xfa9a860e)");

    uint8_t v6a[16], v6b[16];
    ip6hex(v6a, "ffffffffffffffffffffffffffffffff");
    ip6hex(v6b, "ffff0fffffffffffffffffffffffffff");
    CHECK(priority6(v6a, 0x4d2, v6b, 0x12c) == 0x59d71f38u,
          "IPv6 differing /32 applies full 0x55 tail mask");
    ip6hex(v6b, "ffffffff0fffffffffffffffffffffff");
    CHECK(priority6(v6a, 0x4d2, v6b, 0x12c) == 0x081d5282u,
          "IPv6 shared /32 extends full mask prefix");
    ip6hex(v6b, "ffffffffff0fffffffffffffffffffff");
    CHECK(priority6(v6a, 0x4d2, v6b, 0x12c) == 0xc5f972beu,
          "IPv6 shared /40 extends full mask prefix");
    ip6hex(v6b, "ffffffffffff0fffffffffffffffffff");
    CHECK(priority6(v6a, 0x4d2, v6b, 0x12c) == 0x9ff50bd0u,
          "IPv6 shared /48 extends full mask prefix");
    CHECK(priority6(v6a, 0x4d2, v6a, 0x12c) == 0xae8b7034u,
          "identical IPv6 addresses hash sorted ports");
    CHECK(priority6(v6a, 0x4d2, v6b, 0x12c) ==
              priority6(v6b, 0x12c, v6a, 0x4d2),
          "IPv6 priority is independent of argument order");

    uint32_t out = 0;
    CHECK(p2pp_bep40_peer_priority(a, 4, 1, v6a, 16, 1, &out) != 0 &&
          p2pp_bep40_peer_priority(NULL, 4, 1, a, 4, 1, &out) != 0 &&
          p2pp_bep40_peer_priority(a, 4, 1, a, 4, 1, NULL) != 0,
          "invalid/mixed-family arguments rejected");
    CHECK(p2pp_crc32c((const uint8_t *)"123456789", 9) == 0xe3069283u,
          "CRC32C standard check value (123456789)");

    printf("BEP-40 tests: %s\n", failures ? "FAILED" : "PASSED");
    return failures ? 1 : 0;
}
