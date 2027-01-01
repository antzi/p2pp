/* BEP-32/45 IPv6 DHT + dual-stack endpoint tests.
 *
 * Uses a local capture implementation of dht_sendto so no routable IPv6
 * address or network access is needed.  Synthetic global IPv6 sources
 * (2001:db8::/32 documentation prefix) are fed into dht_periodic. */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sodium.h>

#include "dht_fork/dht.h"
#include "p2pp/bencode.h"
#include "p2pp/net_addr.h"
#include "p2pp/pex.h"

static int failures = 0;
#define CHECK(cond, msg) do { \
    if (!(cond)) { printf("  [FAIL] %s\n", msg); failures++; } \
    else { printf("  [PASS] %s\n", msg); } \
} while (0)

#define MAX_SENT 128
#define MAX_PKT 4096

typedef struct {
    int sockfd;
    struct sockaddr_storage to;
    socklen_t tolen;
    uint8_t data[MAX_PKT];
    int len;
} sent_pkt_t;

static sent_pkt_t g_sent[MAX_SENT];
static int g_sent_count = 0;

int dht_sendto(int sockfd, const void *buf, int len, int flags,
               const struct sockaddr *to, int tolen)
{
    (void)flags;
    if (g_sent_count < MAX_SENT && len > 0 && len <= MAX_PKT &&
        to && tolen > 0 && tolen <= (int)sizeof(struct sockaddr_storage)) {
        sent_pkt_t *p = &g_sent[g_sent_count++];
        p->sockfd = sockfd;
        memcpy(&p->to, to, (size_t)tolen);
        p->tolen = (socklen_t)tolen;
        memcpy(p->data, buf, (size_t)len);
        p->len = len;
    }
    return len;
}

int dht_blacklisted(const struct sockaddr *sa, int salen)
{
    (void)sa; (void)salen;
    return 0;
}

void dht_hash(void *hash_return, int hash_size,
              const void *v1, int len1,
              const void *v2, int len2,
              const void *v3, int len3)
{
    crypto_generichash_state st;
    crypto_generichash_init(&st, NULL, 0, (size_t)hash_size);
    if (v1 && len1 > 0) crypto_generichash_update(&st, v1, (unsigned long long)len1);
    if (v2 && len2 > 0) crypto_generichash_update(&st, v2, (unsigned long long)len2);
    if (v3 && len3 > 0) crypto_generichash_update(&st, v3, (unsigned long long)len3);
    crypto_generichash_final(&st, hash_return, (size_t)hash_size);
}

int dht_random_bytes(void *buf, size_t size)
{
    randombytes_buf(buf, size);
    return 0;
}

static void sent_clear(void)
{
    g_sent_count = 0;
}

static sent_pkt_t *sent_last_to(const struct sockaddr *to, socklen_t tolen,
                                int sockfd)
{
    for (int i = g_sent_count - 1; i >= 0; --i) {
        if (g_sent[i].sockfd != sockfd)
            continue;
        if (g_sent[i].tolen < tolen)
            continue;
        if (memcmp(&g_sent[i].to, to, (size_t)tolen) == 0)
            return &g_sent[i];
    }
    return NULL;
}

static void feed(const char *msg, size_t len, const struct sockaddr *from,
                 socklen_t fromlen, dht_callback_t *cb, void *closure)
{
    char buf[4096];
    if (len + 1 > sizeof(buf))
        return;
    memcpy(buf, msg, len);
    buf[len] = '\0';
    time_t tosleep = 0;
    dht_periodic(buf, len, from, (int)fromlen, &tosleep, cb, closure);
}

static void make_addr6(struct sockaddr_in6 *sa, const char *ip, uint16_t port)
{
    memset(sa, 0, sizeof(*sa));
    sa->sin6_family = AF_INET6;
    sa->sin6_port = htons(port);
    inet_pton(AF_INET6, ip, &sa->sin6_addr);
}

static void make_addr4(struct sockaddr_in *sa, const char *ip, uint16_t port)
{
    memset(sa, 0, sizeof(*sa));
    sa->sin_family = AF_INET;
    sa->sin_port = htons(port);
    inet_pton(AF_INET, ip, &sa->sin_addr);
}

static int query_has_string(const uint8_t *data, int len,
                            const char *key, const char *value)
{
    char needle[128];
    int klen = (int)strlen(key), vlen = (int)strlen(value);
    for (int i = 0; i + klen + vlen + 16 < len; ++i) {
        if (memcmp(data + i, key, (size_t)klen) == 0) {
            char *q = NULL;
            long l = strtol((const char *)data + i + klen, &q, 10);
            if (q && *q == ':' && l == vlen &&
                memcmp(q + 1, value, (size_t)vlen) == 0)
                return 1;
            (void)needle;
        }
    }
    return 0;
}

static int response_has_key(const uint8_t *data, int len, const char *key)
{
    return memmem(data, (size_t)len, key, strlen(key)) != NULL;
}

static uint8_t *extract_token(const uint8_t *data, int len, int *out_len)
{
    size_t consumed = 0;
    bencode_t *root = bencode_decode((const char *)data, (size_t)len, &consumed);
    if (!root || root->type != BENCODE_DICT)
        return NULL;
    const bencode_t *r = bencode_dict_get(root, "r");
    const bencode_t *tok = r && r->type == BENCODE_DICT ?
        bencode_dict_get(r, "token") : NULL;
    uint8_t *copy = NULL;
    if (tok && tok->type == BENCODE_STRING && tok->u.string.len > 0 &&
        tok->u.string.len < 64) {
        copy = malloc(tok->u.string.len);
        if (copy) {
            memcpy(copy, tok->u.string.data, tok->u.string.len);
            *out_len = (int)tok->u.string.len;
        }
    }
    bencode_free(root);
    return copy;
}

static int extract_tid(const uint8_t *data, int len,
                       uint8_t tid[16], int *tid_len)
{
    size_t consumed = 0;
    bencode_t *root = bencode_decode((const char *)data, (size_t)len, &consumed);
    if (!root || root->type != BENCODE_DICT)
        return -1;
    const bencode_t *t = bencode_dict_get(root, "t");
    int ok = 0;
    if (t && t->type == BENCODE_STRING && t->u.string.len > 0 &&
        t->u.string.len <= 16) {
        memcpy(tid, t->u.string.data, t->u.string.len);
        *tid_len = (int)t->u.string.len;
        ok = 0;
    } else {
        ok = -1;
    }
    bencode_free(root);
    return ok;
}

static void test_net_addr_helpers(void)
{
    char host[128];
    uint16_t port = 0;
    CHECK(p2pp_parse_host_port("127.0.0.1:6881", host, sizeof(host), &port) == 0 &&
          strcmp(host, "127.0.0.1") == 0 && port == 6881,
          "parse IPv4 host:port");
    CHECK(p2pp_parse_host_port("[2001:db8::1]:6881", host, sizeof(host), &port) == 0 &&
          strcmp(host, "2001:db8::1") == 0 && port == 6881,
          "parse bracketed IPv6 host:port");
    CHECK(p2pp_parse_host_port("2001:db8::1:6881", host, sizeof(host), &port) != 0,
          "reject ambiguous unbracketed IPv6 endpoint");
    CHECK(p2pp_parse_host_port("example.com:0", host, sizeof(host), &port) != 0 &&
          p2pp_parse_host_port("example.com:65536", host, sizeof(host), &port) != 0 &&
          p2pp_parse_host_port("example.com", host, sizeof(host), &port) != 0,
          "reject invalid host:port values");

    char out[160];
    CHECK(p2pp_format_host_port("2001:db8::1", 6881, out, sizeof(out)) == 0 &&
          strcmp(out, "[2001:db8::1]:6881") == 0,
          "format bracketed IPv6 endpoint");
    CHECK(p2pp_format_host_port("127.0.0.1", 6882, out, sizeof(out)) == 0 &&
          strcmp(out, "127.0.0.1:6882") == 0,
          "format IPv4 endpoint");

    uint8_t ip[16];
    int iplen = 0;
    CHECK(p2pp_parse_ip("[2001:db8::2]", ip, &iplen) == 0 && iplen == 16 &&
          ip[0] == 0x20 && ip[1] == 0x01 && ip[15] == 2,
          "parse bracketed IPv6 literal");
    CHECK(p2pp_parse_ip("192.0.2.5", ip, &iplen) == 0 && iplen == 4,
          "parse IPv4 literal");
    char ipout[64];
    CHECK(p2pp_format_ip(ip, iplen, ipout, sizeof(ipout)) == 0 &&
          strcmp(ipout, "192.0.2.5") == 0,
          "format IP literal");
}

static void test_pex_ipv6_codec(void)
{
    p2pp_pex_peer_t peers[2];
    memset(peers, 0, sizeof(peers));
    peers[0].is_ipv6 = 1;
    inet_pton(AF_INET6, "2001:db8::10", peers[0].ip);
    peers[0].port = 6881;
    peers[1].is_ipv6 = 1;
    inet_pton(AF_INET6, "2001:db8::20", peers[1].ip);
    peers[1].port = 6882;

    uint8_t buf[64];
    CHECK(pex_encode_compact(peers, 2, buf, sizeof(buf)) == 0,
          "IPv4 PEX encode skips IPv6 peers");
    int len = pex_encode_compact6(peers, 2, buf, sizeof(buf));
    CHECK(len == 36, "compact6 PEX encodes 18 bytes per peer");

    p2pp_pex_list_t list;
    list.count = 0;
    int count = pex_decode_compact6(buf, (size_t)len, &list);
    CHECK(count == 2 && list.count == 2 &&
          list.peers[0].is_ipv6 && list.peers[0].port == 6881 &&
          list.peers[1].port == 6882 &&
          memcmp(list.peers[0].ip, peers[0].ip, 16) == 0 &&
          memcmp(list.peers[1].ip, peers[1].ip, 16) == 0,
          "compact6 PEX round-trip preserves IPv6 peers");
}

static uint8_t g_values6[18];
static int g_values6_events = 0;

static void values_cb(void *closure, int event,
                      const unsigned char *info_hash,
                      const void *data, size_t data_len)
{
    (void)closure; (void)info_hash;
    if (event == DHT_EVENT_VALUES6 && data && data_len == 18) {
        memcpy(g_values6, data, 18);
        g_values6_events++;
    }
}

static uint8_t g_mutable_value[20];
static int g_mutable_found = 0;

static void mutable_cb(void *closure, int event,
                       const unsigned char *info_hash,
                       const void *data, size_t data_len)
{
    (void)closure;
    if (event != DHT_EVENT_MUTABLE_VALUE ||
        data_len < sizeof(dht_mutable_t) || !data)
        return;
    const dht_mutable_t *mv = data;
    (void)info_hash;
    if (mv->value_len == 20 && memcmp(mv->value, g_mutable_value, 20) == 0)
        g_mutable_found = 1;
}

static void test_dual_stack_dht(void)
{
    uint8_t myid[20], peer4_id[20], peer6_id[20];
    randombytes_buf(myid, 20);
    randombytes_buf(peer4_id, 20);
    randombytes_buf(peer6_id, 20);

    CHECK(dht_init(11, 12, myid, (const unsigned char *)"p2pp") > 0,
          "dht_init accepts separate IPv4 and IPv6 sockets");

    struct sockaddr_in6 peer6;
    make_addr6(&peer6, "2001:db8::1", 6881);
    struct sockaddr_in peer4;
    make_addr4(&peer4, "192.0.2.1", 6882);

    CHECK(dht_insert_node(peer6_id, (struct sockaddr *)&peer6,
                          sizeof(peer6)) == 1,
          "insert IPv6 node into IPv6 routing table");
    CHECK(dht_insert_node(peer4_id, (struct sockaddr *)&peer4,
                          sizeof(peer4)) == 1,
          "insert IPv4 node into IPv4 routing table");

    /* Feed an IPv6 PING query and verify the response is sent via the
     * IPv6 socket back to the IPv6 source. */
    uint8_t requester_id[20];
    randombytes_buf(requester_id, 20);
    struct sockaddr_in6 requester;
    make_addr6(&requester, "2001:db8::9", 7001);
    sent_clear();
    char q[256];
    int n = snprintf(q, sizeof(q), "d1:ad2:id20:");
    memcpy(q + n, requester_id, 20); n += 20;
    n += snprintf(q + n, sizeof(q) - (size_t)n,
                  "e1:q4:ping1:t4:ping1:y1:qe");
    feed(q, (size_t)n, (struct sockaddr *)&requester, sizeof(requester),
         NULL, NULL);
    sent_pkt_t *resp = sent_last_to((struct sockaddr *)&requester,
                                    sizeof(requester), 12);
    CHECK(resp && resp->to.ss_family == AF_INET6 &&
          response_has_key(resp->data, resp->len, "1:y1:r") &&
          response_has_key(resp->data, resp->len, "1:t4:ping"),
          "IPv6 ping answered over IPv6 socket");

    /* Make both peer entries good via pong replies. */
    dht_ping_node((struct sockaddr *)&peer6, sizeof(peer6));
    {
        char reply[256];
        int rn = snprintf(reply, sizeof(reply), "d1:rd2:id20:");
        memcpy(reply + rn, peer6_id, 20); rn += 20;
        memcpy(reply + rn, "e1:t4:", 6); rn += 6;
        memcpy(reply + rn, "pn\0\0", 4); rn += 4;
        memcpy(reply + rn, "1:y1:re", 7); rn += 7;
        feed(reply, (size_t)rn, (struct sockaddr *)&peer6,
             sizeof(peer6), NULL, NULL);
    }
    dht_ping_node((struct sockaddr *)&peer4, sizeof(peer4));
    {
        char reply[256];
        int rn = snprintf(reply, sizeof(reply), "d1:rd2:id20:");
        memcpy(reply + rn, peer4_id, 20); rn += 20;
        memcpy(reply + rn, "e1:t4:", 6); rn += 6;
        memcpy(reply + rn, "pn\0\0", 4); rn += 4;
        memcpy(reply + rn, "1:y1:re", 7); rn += 7;
        feed(reply, (size_t)rn, (struct sockaddr *)&peer4,
             sizeof(peer4), NULL, NULL);
    }
    int good = -1, dubious = -1, cached = -1, incoming = -1;
    dht_nodes(AF_INET6, &good, &dubious, &cached, &incoming);
    CHECK(good >= 1, "IPv6 routing table marks replied node good");
    dht_nodes(AF_INET, &good, &dubious, &cached, &incoming);
    CHECK(good >= 1, "IPv4 routing table marks replied node good");

    {
        struct sockaddr_in got4[8];
        struct sockaddr_in6 got6[8];
        int n4 = 8, n6 = 8;
        memset(got4, 0, sizeof(got4));
        memset(got6, 0, sizeof(got6));
        dht_get_nodes(got4, &n4, got6, &n6);
        CHECK(n4 == 1 && n6 == 1 &&
              memcmp(&got6[0].sin6_addr, &peer6.sin6_addr, 16) == 0 &&
              ntohs(got6[0].sin6_port) == 6881,
              "dht_get_nodes returns IPv6 compact endpoint");
    }

    /* FIND_NODE with want n4+n6 over IPv6 returns both nodes/nodes6. */
    sent_clear();
    n = snprintf(q, sizeof(q), "d1:ad2:id20:");
    memcpy(q + n, requester_id, 20); n += 20;
    n += snprintf(q + n, sizeof(q) - (size_t)n, "6:target20:");
    memcpy(q + n, peer6_id, 20); n += 20;
    n += snprintf(q + n, sizeof(q) - (size_t)n,
                  "4:wantl2:n42:n6ee1:q9:find_node1:t4:fn011:y1:qe");
    feed(q, (size_t)n, (struct sockaddr *)&requester, sizeof(requester),
         NULL, NULL);
    resp = sent_last_to((struct sockaddr *)&requester, sizeof(requester), 12);
    int found_nodes = 0, found_nodes6 = 0;
    if (resp) {
        size_t consumed = 0;
        bencode_t *root = bencode_decode((const char *)resp->data,
                                         (size_t)resp->len, &consumed);
        if (root && root->type == BENCODE_DICT) {
            const bencode_t *r = bencode_dict_get(root, "r");
            if (r && r->type == BENCODE_DICT) {
                const bencode_t *bn = bencode_dict_get(r, "nodes");
                const bencode_t *bn6 = bencode_dict_get(r, "nodes6");
                found_nodes = bn && bn->type == BENCODE_STRING &&
                    bn->u.string.len >= 26;
                found_nodes6 = bn6 && bn6->type == BENCODE_STRING &&
                    bn6->u.string.len >= 38;
            }
        }
        bencode_free(root);
    }
    CHECK(found_nodes && found_nodes6,
          "IPv6 find_node reply includes nodes and nodes6 when wanted");

    /* IPv6 get_peers search parses values6 and invokes callback. */
    {
        uint8_t ih_search[20];
        randombytes_buf(ih_search, 20);
        sent_clear();
        g_values6_events = 0;
        memset(g_values6, 0, sizeof(g_values6));
        CHECK(dht_search(ih_search, 0, AF_INET6, values_cb, NULL) >= 0,
              "IPv6 get_peers search starts");
        resp = sent_last_to((struct sockaddr *)&peer6, sizeof(peer6), 12);
        uint8_t stid[16];
        int stid_len = 0;
        int have_stid = resp &&
            extract_tid(resp->data, resp->len, stid, &stid_len) == 0;
        CHECK(have_stid, "captured IPv6 get_peers query");
        if (have_stid) {
            uint8_t compact[18];
            inet_pton(AF_INET6, "2001:db8::55", compact);
            compact[16] = (uint8_t)(6000 >> 8);
            compact[17] = (uint8_t)(6000 & 0xff);
            char reply[512];
            int rn = snprintf(reply, sizeof(reply), "d1:rd2:id20:");
            memcpy(reply + rn, peer6_id, 20); rn += 20;
            rn += snprintf(reply + rn, sizeof(reply) - (size_t)rn,
                           "6:valuesl18:");
            memcpy(reply + rn, compact, 18); rn += 18;
            rn += snprintf(reply + rn, sizeof(reply) - (size_t)rn,
                           "e1:t%d:", stid_len);
            memcpy(reply + rn, stid, (size_t)stid_len); rn += stid_len;
            rn += snprintf(reply + rn, sizeof(reply) - (size_t)rn,
                           "1:y1:re");
            feed(reply, (size_t)rn, (struct sockaddr *)&peer6, sizeof(peer6),
                 values_cb, NULL);
            CHECK(g_values6_events >= 1 &&
                  memcmp(g_values6, compact, 18) == 0,
                  "DHT_EVENT_VALUES6 callback receives 18-byte IPv6 peer");
        }
    }

    /* get_peers + announce_peer + values6. */
    uint8_t ih[20];
    randombytes_buf(ih, 20);
    sent_clear();
    n = snprintf(q, sizeof(q), "d1:ad2:id20:");
    memcpy(q + n, peer6_id, 20); n += 20;
    n += snprintf(q + n, sizeof(q) - (size_t)n, "9:info_hash20:");
    memcpy(q + n, ih, 20); n += 20;
    n += snprintf(q + n, sizeof(q) - (size_t)n,
                  "e1:q9:get_peers1:t4:gp011:y1:qe");
    feed(q, (size_t)n, (struct sockaddr *)&peer6, sizeof(peer6),
         NULL, NULL);
    resp = sent_last_to((struct sockaddr *)&peer6, sizeof(peer6), 12);
    int tok_len = 0;
    uint8_t *token = resp ? extract_token(resp->data, resp->len, &tok_len)
                          : NULL;
    CHECK(token && tok_len > 0, "IPv6 get_peers returns a write token");

    sent_clear();
    if (token) {
        char ap[512];
        int an = snprintf(ap, sizeof(ap), "d1:ad2:id20:");
        memcpy(ap + an, peer6_id, 20); an += 20;
        an += snprintf(ap + an, sizeof(ap) - (size_t)an, "9:info_hash20:");
        memcpy(ap + an, ih, 20); an += 20;
        an += snprintf(ap + an, sizeof(ap) - (size_t)an, "4:porti5555e5:token%d:",
                       tok_len);
        memcpy(ap + an, token, (size_t)tok_len); an += tok_len;
        an += snprintf(ap + an, sizeof(ap) - (size_t)an,
                       "e1:q13:announce_peer1:t4:ap011:y1:qe");
        feed(ap, (size_t)an, (struct sockaddr *)&peer6, sizeof(peer6),
             NULL, NULL);
        resp = sent_last_to((struct sockaddr *)&peer6, sizeof(peer6), 12);
        CHECK(resp && !response_has_key(resp->data, resp->len, "1:e"),
              "IPv6 announce_peer accepted");
    }
    free(token);

    struct sockaddr_in6 other6;
    make_addr6(&other6, "2001:db8::8", 7008);
    sent_clear();
    n = snprintf(q, sizeof(q), "d1:ad2:id20:");
    memcpy(q + n, requester_id, 20); n += 20;
    n += snprintf(q + n, sizeof(q) - (size_t)n, "9:info_hash20:");
    memcpy(q + n, ih, 20); n += 20;
    n += snprintf(q + n, sizeof(q) - (size_t)n,
                  "e1:q9:get_peers1:t4:gp021:y1:qe");
    feed(q, (size_t)n, (struct sockaddr *)&other6, sizeof(other6),
         NULL, NULL);
    resp = sent_last_to((struct sockaddr *)&other6, sizeof(other6), 12);
    int value_ok = 0;
    if (resp) {
        size_t consumed = 0;
        bencode_t *root = bencode_decode((const char *)resp->data,
                                         (size_t)resp->len, &consumed);
        if (root && root->type == BENCODE_DICT) {
            const bencode_t *r = bencode_dict_get(root, "r");
            const bencode_t *vals = r && r->type == BENCODE_DICT ?
                bencode_dict_get(r, "values") : NULL;
            if (vals && vals->type == BENCODE_LIST && vals->u.list.count >= 1) {
                const bencode_t *v = vals->u.list.items[0];
                if (v && v->type == BENCODE_STRING && v->u.string.len == 18) {
                    uint8_t port_be[2];
                    port_be[0] = (uint8_t)(5555 >> 8);
                    port_be[1] = (uint8_t)(5555 & 0xff);
                    value_ok = memcmp(v->u.string.data, &peer6.sin6_addr, 16) == 0 &&
                        memcmp(v->u.string.data + 16, port_be, 2) == 0;
                }
            }
        }
        bencode_free(root);
    }
    CHECK(value_ok,
          "IPv6 get_peers returns 18-byte IPv6 values from announce_peer");

    /* BEP-44 put/get over IPv6. */
    uint8_t pk[32], sk[64];
    crypto_sign_ed25519_keypair(pk, sk);
    uint8_t target[20];
    dht_mutable_target(target, pk, NULL, 0);
    uint8_t value[20];
    randombytes_buf(value, 20);
    uint8_t payload[128];
    int plen = snprintf((char *)payload, sizeof(payload), "3:seqi1e1:v20:");
    memcpy(payload + plen, value, 20); plen += 20;
    uint8_t sig[64];
    crypto_sign_ed25519_detached(sig, NULL, payload, (unsigned long long)plen, sk);

    sent_clear();
    {
        char put[1024];
        int pn = snprintf(put, sizeof(put), "d1:ad2:id20:");
        memcpy(put + pn, peer6_id, 20); pn += 20;
        pn += snprintf(put + pn, sizeof(put) - (size_t)pn, "1:k32:");
        memcpy(put + pn, pk, 32); pn += 32;
        pn += snprintf(put + pn, sizeof(put) - (size_t)pn, "3:seqi1e3:sig64:");
        memcpy(put + pn, sig, 64); pn += 64;
        pn += snprintf(put + pn, sizeof(put) - (size_t)pn, "1:v20:");
        memcpy(put + pn, value, 20); pn += 20;
        pn += snprintf(put + pn, sizeof(put) - (size_t)pn,
                       "e1:q3:put1:t4:pp011:y1:qe");
        feed(put, (size_t)pn, (struct sockaddr *)&peer6, sizeof(peer6),
             NULL, NULL);
        resp = sent_last_to((struct sockaddr *)&peer6, sizeof(peer6), 12);
        CHECK(resp && !response_has_key(resp->data, resp->len, "1:eli"),
              "IPv6 mutable put accepted");
    }
    sent_clear();
    n = snprintf(q, sizeof(q), "d1:ad2:id20:");
    memcpy(q + n, requester_id, 20); n += 20;
    n += snprintf(q + n, sizeof(q) - (size_t)n, "6:target20:");
    memcpy(q + n, target, 20); n += 20;
    n += snprintf(q + n, sizeof(q) - (size_t)n, "e1:q3:get1:t4:gg011:y1:qe");
    feed(q, (size_t)n, (struct sockaddr *)&other6, sizeof(other6),
         NULL, NULL);
    resp = sent_last_to((struct sockaddr *)&other6, sizeof(other6), 12);
    int mutable_reply_ok = 0;
    if (resp) {
        size_t consumed = 0;
        bencode_t *root = bencode_decode((const char *)resp->data,
                                         (size_t)resp->len, &consumed);
        if (root && root->type == BENCODE_DICT) {
            const bencode_t *r = bencode_dict_get(root, "r");
            const bencode_t *vb = r && r->type == BENCODE_DICT ?
                bencode_dict_get(r, "v") : NULL;
            const bencode_t *kb = r && r->type == BENCODE_DICT ?
                bencode_dict_get(r, "k") : NULL;
            mutable_reply_ok = vb && vb->type == BENCODE_STRING &&
                vb->u.string.len == 20 &&
                memcmp(vb->u.string.data, value, 20) == 0 &&
                kb && kb->type == BENCODE_STRING &&
                kb->u.string.len == 32 &&
                memcmp(kb->u.string.data, pk, 32) == 0;
        }
        bencode_free(root);
    }
    CHECK(mutable_reply_ok, "IPv6 mutable get returns stored value");

    memcpy(g_mutable_value, value, 20);
    g_mutable_found = 0;
    CHECK(dht_get_mutable(target, NULL, 0, mutable_cb, NULL) == 0 &&
          g_mutable_found == 1,
          "local mutable get callback works after IPv6 put");

    /* dht_get_mutable issues dual-stack search queries. */
    uint8_t pk2[32], sk2[64];
    crypto_sign_ed25519_keypair(pk2, sk2);
    uint8_t target2[20];
    dht_mutable_target(target2, pk2, NULL, 0);
    sent_clear();
    CHECK(dht_get_mutable(target2, NULL, 0, mutable_cb, NULL) == 0,
          "dht_get_mutable starts dual-stack searches");
    int v4_search = 0, v6_search = 0;
    for (int i = 0; i < g_sent_count; ++i) {
        if (memmem(g_sent[i].data, (size_t)g_sent[i].len, target2, 20) &&
            memmem(g_sent[i].data, (size_t)g_sent[i].len, "1:q3:get", 8)) {
            if (g_sent[i].sockfd == 12) v6_search = 1;
            if (g_sent[i].sockfd == 11) v4_search = 1;
        }
    }
    CHECK(v4_search && v6_search,
          "mutable lookup queries both IPv4 and IPv6 routing tables");

    /* Resolve a remote mutable value received over IPv6. */
    uint8_t rvalue[20];
    randombytes_buf(rvalue, 20);
    uint8_t rpayload[128];
    int rplen = snprintf((char *)rpayload, sizeof(rpayload), "3:seqi1e1:v20:");
    memcpy(rpayload + rplen, rvalue, 20); rplen += 20;
    uint8_t rsig[64];
    crypto_sign_ed25519_detached(rsig, NULL, rpayload,
                                 (unsigned long long)rplen, sk2);

    sent_clear();
    memcpy(g_mutable_value, rvalue, 20);
    g_mutable_found = 0;
    CHECK(dht_get_mutable(target2, NULL, 0, mutable_cb, NULL) == 0,
          "remote mutable lookup starts");
    resp = sent_last_to((struct sockaddr *)&peer6, sizeof(peer6), 12);
    uint8_t tid[16];
    int tid_len = 0;
    int have_tid = resp && extract_tid(resp->data, resp->len, tid, &tid_len) == 0;
    CHECK(have_tid, "captured IPv6 mutable get request");
    if (have_tid) {
        char reply[1024];
        int rn = snprintf(reply, sizeof(reply), "d1:rd2:id20:");
        memcpy(reply + rn, peer6_id, 20); rn += 20;
        rn += snprintf(reply + rn, sizeof(reply) - (size_t)rn, "1:k32:");
        memcpy(reply + rn, pk2, 32); rn += 32;
        rn += snprintf(reply + rn, sizeof(reply) - (size_t)rn, "3:seqi1e3:sig64:");
        memcpy(reply + rn, rsig, 64); rn += 64;
        rn += snprintf(reply + rn, sizeof(reply) - (size_t)rn, "1:v20:");
        memcpy(reply + rn, rvalue, 20); rn += 20;
        rn += snprintf(reply + rn, sizeof(reply) - (size_t)rn, "e1:t%d:", tid_len);
        memcpy(reply + rn, tid, (size_t)tid_len); rn += tid_len;
        rn += snprintf(reply + rn, sizeof(reply) - (size_t)rn, "1:y1:re");
        feed(reply, (size_t)rn, (struct sockaddr *)&peer6, sizeof(peer6),
             mutable_cb, NULL);
    }
    CHECK(g_mutable_found == 1,
          "remote mutable value over IPv6 resolves callback");

    /* dht_put_mutable announces to good nodes in both families. */
    uint8_t pk3[32], sk3[64];
    crypto_sign_ed25519_keypair(pk3, sk3);
    uint8_t target3[20], mvalue[20];
    dht_mutable_target(target3, pk3, NULL, 0);
    randombytes_buf(mvalue, 20);
    sent_clear();
    CHECK(dht_put_mutable(NULL, 0, mvalue, 20, 1, sk3) == 0,
          "dht_put_mutable stores and announces");
    int announcement_v4 = 0, announcement_v6 = 0;
    for (int i = 0; i < g_sent_count; ++i) {
        if (memmem(g_sent[i].data, (size_t)g_sent[i].len, target3, 20) &&
            memmem(g_sent[i].data, (size_t)g_sent[i].len, "1:q3:get", 8)) {
            if (g_sent[i].sockfd == 11) announcement_v4 = 1;
            if (g_sent[i].sockfd == 12) announcement_v6 = 1;
        }
    }
    CHECK(announcement_v4 && announcement_v6,
          "mutable put announces write-token lookups over IPv4 and IPv6");

    dht_uninit();
}

int main(void)
{
    if (sodium_init() < 0) return 1;
    if (getenv("BEPV6_DEBUG"))
        dht_debug = stderr;
    printf("BEP-32/45 IPv6 + endpoint tests\n");
    test_net_addr_helpers();
    test_pex_ipv6_codec();
    test_dual_stack_dht();
    printf("BEP-32/45 IPv6 tests: %s\n", failures ? "FAILED" : "PASSED");
    return failures ? 1 : 0;
}
