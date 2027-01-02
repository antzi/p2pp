#include "p2pp/daemon.h"
#include "p2pp/log.h"
#include "p2pp/event_loop.h"
#include "p2pp/bootstrap.h"
#include "p2pp/bep44.h"
#include "p2pp/bep46.h"
#include "p2pp/identity.h"
#include "p2pp/anti_censor.h"
#include "p2pp/bt_wire.h"
#include "p2pp/bt_pieces.h"
#include "p2pp/bt_create.h"
#include "p2pp/bt_metadata.h"
#include "p2pp/mse.h"
#include "p2pp/pex.h"
#include "p2pp/bencode.h"
#include "p2pp/upnp.h"
#include "p2pp/store.h"
#include "p2pp/net_addr.h"
#include "p2pp/peer_priority.h"
#include "p2pp/utp.h"

#include <stdlib.h>
#include <limits.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/ioctl.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <dirent.h>
#include <sodium.h>
#include "sha1_compat.h"
#include <sys/stat.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <inttypes.h>

#include "dht_fork/dht.h"

#define MAX_PEERS 256
#define MAX_DOWNLOADS 64
#define MAX_ACTIONS 256
#define MAX_MESSAGES 256
#define P2PP_PIECE_SIZE (256 * 1024)
#define P2PP_CHAT_EXT_ID 3
#define P2PP_TORRENT_EXT_ID 4
#define P2PP_OUTBOX_EXT_ID 5
#define P2PP_CATALOG_EXT_ID 6
#define P2PP_CONTENT_EXT_ID 7
#define P2PP_HOLEPUNCH_EXT_ID 8
#define P2PP_CATALOG_FRAME_MAX (1024 * 1024)
#define P2PP_CONTENT_FRAME_MAX (1024 * 1024)
#define MAX_ANNOUNCED 256
#define MAX_OUTBOX_SEEN 1024
#define P2PP_MAX_PEERS_PER_IP_DEFAULT 32
#define P2PP_HANDSHAKE_TIMEOUT_S_DEFAULT 15
#define P2PP_IDLE_TIMEOUT_S_DEFAULT 120
#define P2PP_OUTBOX_FANOUT_MAX 8
#define P2PP_OUTBOX_TEXT_MAX (64 * 1024)
#define P2PP_OUTBOX_FORWARD_RATE_PER_S 100
#define P2PP_UDP_PACKET_RATE_PER_S 2000
#define P2PP_EXT_MSG_RATE_PER_S 2000
#define P2PP_ACCEPT_RATE_PER_S 200

typedef struct {
    uint8_t contact_pk[32];
    uint8_t infohash[20];
    char name[256];
    uint64_t size;
    time_t last_seen;
} p2pp_announced_rec_t;

typedef struct p2pp_utp_link p2pp_utp_link_t;

/* Lightweight LAN discovery: peers multicast their identity + current
   TCP port so same-network contacts can connect directly, regardless of
   the randomly chosen port or NAT. */
#define P2PP_DISC_PORT 45999
#define P2PP_DISC_GROUP "239.192.72.80"
#define P2PP_DISC_MAX 64

typedef struct {
    uint8_t pk[32];
    struct in_addr ip;
    uint16_t port;
    time_t last_seen;
} p2pp_disc_peer_t;

typedef struct {
    char magic[8];
    uint8_t pk[32];
    uint16_t port;
} __attribute__((packed)) p2pp_disc_pkt_t;

typedef struct {
    uint8_t recipient_pk[32];
    uint8_t mid[16];
    char msg[16384]; /* room for signed envelopes, sync payloads and directories */
    int pending;
} p2pp_pending_msg_t;

typedef struct {
    uint8_t infohash[20];
    char name[256];
    char data_dir[256];
    char filepath[1024];
    p2pp_piece_state_t *pieces;
    p2pp_pieces_info_t *info;
    p2pp_progress_cb *progress_cb;
    void *progress_userdata;
    int is_seed;
    int active;
    uint64_t total_size;
    uint32_t num_pieces;
    p2pp_meta_fetch_t *meta_fetch;
    time_t last_announce;
    time_t seeded_since;
    uint64_t bytes_served;
    int connected_peers;
    int times_completed;
    uint8_t *info_dict;
    size_t info_dict_len;
    /* Contact this torrent came from (if any). */
    uint8_t contact_pk[32];
    int contact_pk_valid;
    int profile_download;   /* store under a per-contact profile path */

    /* Seeder to ask (via the outbox) to connect back to us. */
    uint8_t request_pk[32];
    int request_pk_valid;
    time_t last_request_sent;
} p2pp_download_t;

struct p2pp_daemon {
    p2pp_config_t config;
    p2pp_event_loop_t *loop;
    p2pp_bep44_t *bep44_store;
    p2pp_bootstrap_ctx_t *bootstrap;
    p2pp_store_t *store;

    int udp_fd;
    int tcp_fd;
    int udp6_fd;
    int tcp6_fd;

    /* BEP-29 uTP transport (opt-in). uTP UDP sockets use listen_port;
       when it equals dht_port they are shared with the DHT sockets. */
    p2pp_utp_ctx_t *utp_ctx;
    int utp_fd4;
    int utp_fd6;
    int utp_own_fd4;
    int utp_own_fd6;
    int utp_shared_dht;
    time_t utp_rate_window;
    unsigned utp_rate_count;
    time_t holepunch_rate_window;
    unsigned holepunch_rate_count;
    uint64_t net_utp_connects;
    uint64_t net_utp_accepts;
    uint64_t net_utp_fallbacks;
    uint64_t net_holepunch_rendezvous;
    uint64_t net_holepunch_connects;
    uint64_t net_holepunch_errors;
    p2pp_utp_link_t *utp_links;

    uint8_t node_id[20];
    uint8_t identity_pk[32];   /* stable person identity_id (genesis root pk) */
    uint8_t root_pk[32];       /* current root signing key */
    uint8_t root_sk[64];       /* current root secret (primary/root mode only) */
    uint8_t root_seed[32];     /* current root seed (primary/root mode only) */
    uint8_t device_pk[32];     /* transport/device key */
    uint8_t device_sk[64];     /* device key secret (used for signing) */
    uint8_t identity_seed[32]; /* primary device/genesis seed (primary only) */
    int has_root_key;
    int delegated_device;      /* non-primary / no root key */
    p2pp_device_cert_t device_cert;
    char device_cert_token[1024];
    char root_chain_tokens[P2PP_MAX_ROOT_CHAIN][1024];
    size_t root_chain_count;
    char root_chain_csv[8192];

    char profile_name[256];
    uint8_t profile_infohash[20];
    int profile_infohash_valid;
    uint64_t profile_seq;

    p2pp_event_cb event_cb;
    void *event_userdata;

    volatile int running;
    volatile int stop_requested;

    p2pp_bt_peer_t *peers[MAX_PEERS];
    int peer_count;
    int max_peers_per_ip;
    int handshake_timeout_s;
    int idle_timeout_s;
    time_t udp_rate_window;
    unsigned udp_rate_count;
    time_t outbox_forward_window;
    unsigned outbox_forward_count;
    time_t last_peer_sweep;
    time_t accept_rate_window;
    unsigned accept_rate_count;

    p2pp_download_t downloads[MAX_DOWNLOADS];
    int download_count;

    int mse_enabled;
    p2pp_mse_state_t mse_state;

    struct {
        void (*fn)(void *userdata);
        void *userdata;
    } actions[MAX_ACTIONS];
    volatile int action_head;
    volatile int action_tail;
    pthread_mutex_t action_lock;
    int action_pipe[2];

    time_t dht_next_sleep;

    p2pp_upnp_t *upnp;
    time_t upnp_next_refresh;

    p2pp_pending_msg_t pending_msgs[MAX_MESSAGES];
    int pending_msg_count;

    int disc_fd;
    time_t disc_next_announce;
    p2pp_disc_peer_t disc_peers[P2PP_DISC_MAX];
    int disc_count;

    p2pp_announced_rec_t announced[MAX_ANNOUNCED];
    int announced_count;
    time_t announced_next_share;

    /* Automatically share files from a folder. */
    int auto_share_enabled;
    int auto_share_recursive;
    char auto_share_folder[1024];

    /* 0 = strict NAT, 1 = NAT with opened ports, 2 = direct. */
    int conn_status;

    /* Last published connectivity, to detect roaming/NAT changes. */
    char published_addrs[512];
    int published_conn;
    int published_valid;

    /* Recently seen outbox message ids, to avoid forwarding loops. */
    struct {
        uint8_t id[16];
        time_t seen;
    } outbox_seen[MAX_OUTBOX_SEEN];
    int outbox_seen_count;

    /* Known reachable endpoints per remote device key (from peer handshakes).
       Keeps IPv4 and IPv6 entries for the same device separately. */
    struct {
        uint8_t identity_pk[32];
        uint8_t device_pk[32];
        uint8_t ip[16];
        uint8_t ip_len;
        uint16_t port;
        time_t seen;
        int valid;
    } peer_endpoints[P2PP_DISC_MAX];
};

struct p2pp_utp_link {
    p2pp_daemon_t *d;
    p2pp_utp_conn_t *conn;
    p2pp_utp_link_t *next;
    int pump_fd;      /* socketpair endpoint bridging libutp and bt_peer */
    int peer_fd;      /* socketpair endpoint handed to bt_peer once attached */
    int peer_slot;
    int peer_attached;
    int outgoing;
    int fallback_started;
    int closing;
    int eof_received;
    int need_disconnect;
    int need_fallback;
    uint8_t peer_ip[16];
    int peer_ip_len;
    uint16_t peer_port;
    uint8_t infohash[20];
    int has_infohash;
    uint8_t *to_utp;
    size_t to_utp_len;
    size_t to_utp_cap;
    uint8_t *from_utp;
    size_t from_utp_off;
    size_t from_utp_len;
    size_t from_utp_cap;
    time_t connect_deadline;
    uint32_t pump_events;
};

/* Global pointer for dht_sendto callback */
static p2pp_daemon_t *g_daemon = NULL;

static int daemon_connect_host(p2pp_daemon_t *d, const char *host,
                               uint16_t port, const uint8_t infohash[20]);

static void emit_event(p2pp_daemon_t *d, const p2pp_event_t *ev)
{
    if (d->event_cb)
        d->event_cb(ev, d->event_userdata);
}

static void signal_handler(int sig)
{
    (void)sig;
}

static int find_peer_slot(p2pp_daemon_t *d)
{
    for (int i = 0; i < MAX_PEERS; i++) {
        if (!d->peers[i]) return i;
    }
    return -1;
}

static int find_download(p2pp_daemon_t *d, const uint8_t infohash[20]);

/* Ask a peer to send the next piece we are missing.  Works for peers
   that connected to us as well, which is how a seed behind a strict NAT
   serves leechers: the NATed seed connects out, the leecher uses the
   same connection to request pieces. */
static void kick_peer_download(p2pp_daemon_t *d, p2pp_bt_peer_t *peer)
{
    int dl = find_download(d, peer->infohash);
    if (dl < 0) return;
    p2pp_download_t *download = &d->downloads[dl];
    if (download->is_seed || !download->pieces || !download->info)
        return;
    if (peer->state < BT_STATE_BITFIELD)
        return;

    bt_peer_send_interested(peer, 1);
    for (uint32_t p = 0; p < download->num_pieces; p++) {
        if (bt_piece_state_has(download->pieces, p))
            continue;
        uint32_t piece_len = P2PP_PIECE_SIZE;
        if ((uint64_t)p * P2PP_PIECE_SIZE + P2PP_PIECE_SIZE >
            download->total_size)
            piece_len = (uint32_t)(download->total_size -
                                   (uint64_t)p * P2PP_PIECE_SIZE);
        bt_peer_send_request(peer, p, 0, piece_len);
        break;
    }
}

static void kick_download_peers(p2pp_daemon_t *d, const uint8_t infohash[20])
{
    int dl = find_download(d, infohash);
    if (dl < 0 || !d->downloads[dl].info || d->downloads[dl].is_seed)
        return;
    for (int i = 0; i < MAX_PEERS; i++) {
        p2pp_bt_peer_t *peer = d->peers[i];
        if (peer && memcmp(peer->infohash, infohash, 20) == 0)
            kick_peer_download(d, peer);
    }
}

static void emit_download_started(p2pp_daemon_t *d, const p2pp_download_t *dl)
{
    p2pp_event_t ev = {0};
    ev.type = P2PP_EVENT_DOWNLOAD_STARTED;
    for (int j = 0; j < 20; j++)
        snprintf(ev.u.dl.infohash + j * 2, 3, "%02x", dl->infohash[j]);
    snprintf(ev.u.dl.name, sizeof(ev.u.dl.name), "%s", dl->name);
    ev.u.dl.total = dl->total_size;
    emit_event(d, &ev);
}

static int find_download_slot(p2pp_daemon_t *d)
{
    for (int i = 0; i < MAX_DOWNLOADS; i++) {
        if (!d->downloads[i].active) return i;
    }
    return -1;
}

static int find_download(p2pp_daemon_t *d, const uint8_t infohash[20])
{
    for (int i = 0; i < MAX_DOWNLOADS; i++) {
        if (d->downloads[i].active &&
            memcmp(d->downloads[i].infohash, infohash, 20) == 0)
            return i;
    }
    return -1;
}

/* dht_sendto: required by jech/dht */
int dht_sendto(int sockfd, const void *buf, int len, int flags,
               const struct sockaddr *to, int tolen)
{
    (void)flags;
    return sendto(sockfd, buf, len, 0, to, tolen);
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
    /* Simple hash for DHT tables — use SHA-256 truncated */
    crypto_generichash_state state;
    crypto_generichash_init(&state, NULL, 0, hash_size);
    if (v1 && len1 > 0) crypto_generichash_update(&state, v1, len1);
    if (v2 && len2 > 0) crypto_generichash_update(&state, v2, len2);
    if (v3 && len3 > 0) crypto_generichash_update(&state, v3, len3);
    crypto_generichash_final(&state, hash_return, hash_size);
}

int dht_random_bytes(void *buf, size_t size)
{
    randombytes_buf(buf, size);
    return 0;
}

typedef struct {
    uint8_t ip[16];
    int ip_len;
    uint16_t port;
    uint32_t priority;
    int order;
} dht_peer_candidate_t;

static int daemon_local_ip_for_peer(int family, const uint8_t *peer_ip,
                                    int peer_ip_len, uint16_t peer_port,
                                    uint8_t out[16], int *out_len)
{
    int fd = socket(family, SOCK_DGRAM, 0);
    if (fd < 0)
        return -1;
    struct sockaddr_storage dst;
    socklen_t dstlen;
    memset(&dst, 0, sizeof(dst));
    if (family == AF_INET && peer_ip_len == 4) {
        struct sockaddr_in *sa = (struct sockaddr_in *)&dst;
        sa->sin_family = AF_INET;
        sa->sin_port = htons(peer_port ? peer_port : 6881);
        memcpy(&sa->sin_addr, peer_ip, 4);
        dstlen = sizeof(*sa);
    } else if (family == AF_INET6 && peer_ip_len == 16) {
        struct sockaddr_in6 *sa6 = (struct sockaddr_in6 *)&dst;
        sa6->sin6_family = AF_INET6;
        sa6->sin6_port = htons(peer_port ? peer_port : 6881);
        memcpy(&sa6->sin6_addr, peer_ip, 16);
        dstlen = sizeof(*sa6);
    } else {
        close(fd);
        return -1;
    }
    if (connect(fd, (struct sockaddr *)&dst, dstlen) != 0) {
        close(fd);
        return -1;
    }
    struct sockaddr_storage local;
    socklen_t locallen = sizeof(local);
    if (getsockname(fd, (struct sockaddr *)&local, &locallen) != 0) {
        close(fd);
        return -1;
    }
    close(fd);
    if (local.ss_family == AF_INET) {
        memcpy(out, &((struct sockaddr_in *)&local)->sin_addr, 4);
        *out_len = 4;
        return 0;
    }
    if (local.ss_family == AF_INET6) {
        memcpy(out, &((struct sockaddr_in6 *)&local)->sin6_addr, 16);
        *out_len = 16;
        return 0;
    }
    return -1;
}

static int dht_peer_candidate_cmp(const void *va, const void *vb)
{
    const dht_peer_candidate_t *a = va;
    const dht_peer_candidate_t *b = vb;
    if (a->priority != b->priority)
        return a->priority < b->priority ? -1 : 1;
    int cmp = memcmp(a->ip, b->ip, (size_t)(a->ip_len < b->ip_len ?
                                             a->ip_len : b->ip_len));
    if (cmp != 0)
        return cmp;
    if (a->ip_len != b->ip_len)
        return a->ip_len < b->ip_len ? -1 : 1;
    if (a->port != b->port)
        return a->port < b->port ? -1 : 1;
    return a->order - b->order;
}

static void dht_handle_values(p2pp_daemon_t *d,
                              const unsigned char *info_hash,
                              const void *data, size_t data_len,
                              int is_ipv6)
{
    const unsigned char *peers = data;
    size_t entry_len = is_ipv6 ? 18 : 6;
    int num_peers = peers ? (int)(data_len / entry_len) : 0;
    if (num_peers <= 0)
        return;

    int dl = find_download(d, info_hash);
    if (dl < 0)
        return;

    /* We connect both when downloading and when seeding: a seed
       behind a strict NAT cannot be reached by leechers, so it has
       to connect out to them and serve over that connection. */
    int is_seed = d->downloads[dl].is_seed;

    P2PP_INFO("DHT: found %d IPv%d peers for %s %02x%02x...",
              num_peers, is_ipv6 ? 6 : 4, is_seed ? "seed" : "download",
              info_hash[0], info_hash[1]);

    dht_peer_candidate_t candidates[64];
    int candidate_count = 0;
    for (int p = 0; p < num_peers && candidate_count < 64; p++) {
        const unsigned char *entry = peers + (size_t)p * entry_len;
        uint16_t port = 0;
        dht_peer_candidate_t cand;
        memset(&cand, 0, sizeof(cand));
        if (is_ipv6) {
            memcpy(cand.ip, entry, 16);
            cand.ip_len = 16;
            memcpy(&port, entry + 16, 2);
        } else {
            memcpy(cand.ip, entry, 4);
            cand.ip_len = 4;
            memcpy(&port, entry + 4, 2);
        }
        port = ntohs(port);
        if (port == 0)
            continue;
        cand.port = port;
        cand.order = p;
        cand.priority = 0xFFFFFFFFu;
        /* BEP-40: prioritize peers canonically within this torrent using the
           local address visible on that route and our listening port. */
        uint8_t local_ip[16];
        int local_len = 0;
        if (daemon_local_ip_for_peer(is_ipv6 ? AF_INET6 : AF_INET,
                                     cand.ip, cand.ip_len, port,
                                     local_ip, &local_len) == 0) {
            uint32_t priority = 0;
            if (p2pp_bep40_peer_priority(
                    local_ip, local_len,
                    (uint16_t)d->config.listen_port,
                    cand.ip, cand.ip_len, port, &priority) == 0)
                cand.priority = priority;
        }
        candidates[candidate_count++] = cand;
    }
    if (candidate_count > 1) {
        qsort(candidates, (size_t)candidate_count, sizeof(candidates[0]),
              dht_peer_candidate_cmp);
    }
    for (int p = 0; p < candidate_count; p++) {
        const dht_peer_candidate_t *cand = &candidates[p];
        char ipstr[INET6_ADDRSTRLEN];
        if (p2pp_format_ip(cand->ip, cand->ip_len, ipstr, sizeof(ipstr)) != 0)
            continue;
        P2PP_DEBUG("DHT peer: %s:%u priority=%u", ipstr, (unsigned)cand->port,
                   (unsigned)cand->priority);

        if (d->peer_count >= MAX_PEERS) break;
        if (is_seed && d->downloads[dl].connected_peers >= 8) break;
        p2pp_connect_peer(d, ipstr, cand->port, info_hash);
    }
}

/* DHT callback: called when DHT finds peers or values */
static void dht_event_callback(void *closure, int event,
                                const unsigned char *info_hash,
                                const void *data, size_t data_len)
{
    p2pp_daemon_t *d = closure;

    switch (event) {
    case DHT_EVENT_VALUES:
        dht_handle_values(d, info_hash, data, data_len, 0);
        break;
    case DHT_EVENT_VALUES6:
        dht_handle_values(d, info_hash, data, data_len, 1);
        break;
    case DHT_EVENT_SEARCH_DONE:
        P2PP_INFO("DHT search done for %02x%02x", info_hash[0], info_hash[1]);
        break;
    case DHT_EVENT_SEARCH_DONE6:
        break;
    case DHT_EVENT_MUTABLE_VALUE:
        if (data && data_len >= sizeof(dht_mutable_t))
            p2pp_bep46_on_mutable(info_hash, data);
        break;
    default:
        break;
    }
}

/* Infohash under which a node advertises itself so contacts can find
   it with a plain get_peers lookup. */
static void identity_hash(const uint8_t pk[32], uint8_t out[20])
{
    p2pp_sha1(pk, 32, out);
}

static int addrs_contains(const char *list, const char *addr)
{
    if (!list || !addr || !addr[0])
        return 0;
    size_t want = strlen(addr);
    const char *p = list;
    while (*p) {
        const char *comma = strchr(p, ',');
        size_t len = comma ? (size_t)(comma - p) : strlen(p);
        if (len == want && memcmp(p, addr, len) == 0)
            return 1;
        if (!comma)
            break;
        p = comma + 1;
    }
    return 0;
}

static void addrs_append(char *out, size_t out_len, size_t *alen,
                          const char *addr)
{
    if (!addr || !addr[0] || !alen || *alen >= out_len)
        return;
    if (addrs_contains(out, addr))
        return;
    int n = snprintf(out + *alen, out_len - *alen, "%s%s",
                     *alen ? "," : "", addr);
    if (n < 0)
        return;
    if ((size_t)n >= out_len - *alen) {
        out[out_len - 1] = '\0';
        *alen = out_len - 1;
        return;
    }
    *alen += (size_t)n;
}

static int is_public_ipv6(const struct in6_addr *a)
{
    if (IN6_IS_ADDR_UNSPECIFIED(a) || IN6_IS_ADDR_LOOPBACK(a) ||
        IN6_IS_ADDR_LINKLOCAL(a) || IN6_IS_ADDR_SITELOCAL(a) ||
        IN6_IS_ADDR_MULTICAST(a))
        return 0;
    /* Unique local addresses (fc00::/7) are not globally reachable. */
    if ((a->s6_addr[0] & 0xfe) == 0xfc)
        return 0;
    /* Avoid Teredo tunnels when native IPv6 is present. */
    if (a->s6_addr[0] == 0x20 && a->s6_addr[1] == 0x01 &&
        a->s6_addr[2] == 0x00 && a->s6_addr[3] == 0x00)
        return 0;
    return 1;
}

static int find_primary_ipv6(struct in6_addr *out)
{
    struct ifaddrs *ifaddr = NULL;
    if (!out || getifaddrs(&ifaddr) != 0)
        return -1;
    int found = 0;
    for (struct ifaddrs *ifa = ifaddr; ifa; ifa = ifa->ifa_next) {
        if (!ifa->ifa_addr || ifa->ifa_addr->sa_family != AF_INET6)
            continue;
        if (!(ifa->ifa_flags & IFF_UP) || (ifa->ifa_flags & IFF_LOOPBACK))
            continue;
        const struct sockaddr_in6 *sa6 =
            (const struct sockaddr_in6 *)ifa->ifa_addr;
        if (!is_public_ipv6(&sa6->sin6_addr))
            continue;
        memcpy(out, &sa6->sin6_addr, 16);
        found = 1;
        break;
    }
    freeifaddrs(ifaddr);
    return found ? 0 : -1;
}

/* Reachable "host:port" addresses: explicitly configured advertised
   endpoints first (e.g. companion tunnels or IPv6 endpoints), then the
   primary LAN IPv4 address, one global IPv6 address when available, and
   the UPnP external IPv4 address when known.  IPv6 literals are bracketed. */
static void build_local_addrs(p2pp_daemon_t *d, char *out, size_t out_len)
{
    size_t alen = 0;
    if (out_len == 0) return;
    out[0] = '\0';

    if (d->config.advertise_addrs[0]) {
        char configured[sizeof(d->config.advertise_addrs)];
        snprintf(configured, sizeof(configured), "%s",
                 d->config.advertise_addrs);
        char *saveptr = NULL;
        for (char *tok = strtok_r(configured, ",", &saveptr);
             tok; tok = strtok_r(NULL, ",", &saveptr)) {
            while (*tok == ' ' || *tok == '\t') tok++;
            char *end = tok + strlen(tok);
            while (end > tok && (end[-1] == ' ' || end[-1] == '\t'))
                *--end = '\0';
            if (!*tok)
                continue;
            char host[128];
            uint16_t port = 0;
            if (p2pp_parse_host_port(tok, host, sizeof(host), &port) != 0)
                continue;
            char normalized[160];
            if (p2pp_format_host_port(host, port, normalized,
                                      sizeof(normalized)) == 0)
                addrs_append(out, out_len, &alen, normalized);
        }
    }

    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd >= 0) {
        struct sockaddr_in dst;
        memset(&dst, 0, sizeof(dst));
        dst.sin_family = AF_INET;
        dst.sin_port = htons(53);
        inet_pton(AF_INET, "8.8.8.8", &dst.sin_addr);
        if (connect(fd, (struct sockaddr *)&dst, sizeof(dst)) == 0) {
            struct sockaddr_in me;
            socklen_t mlen = sizeof(me);
            if (getsockname(fd, (struct sockaddr *)&me, &mlen) == 0) {
                char ip[INET_ADDRSTRLEN];
                char addr[96];
                inet_ntop(AF_INET, &me.sin_addr, ip, sizeof(ip));
                snprintf(addr, sizeof(addr), "%s:%d", ip,
                         d->config.listen_port);
                addrs_append(out, out_len, &alen, addr);
            }
        }
        close(fd);
    }

    struct in6_addr v6;
    if (d->tcp6_fd >= 0 && find_primary_ipv6(&v6) == 0) {
        char ip6[INET6_ADDRSTRLEN];
        char addr[96];
        if (inet_ntop(AF_INET6, &v6, ip6, sizeof(ip6)) &&
            p2pp_format_host_port(ip6, (uint16_t)d->config.listen_port,
                                  addr, sizeof(addr)) == 0)
            addrs_append(out, out_len, &alen, addr);
    }

    const char *ext = d->upnp ? p2pp_upnp_external_ip(d->upnp) : NULL;
    if (ext && ext[0]) {
        char addr[96];
        snprintf(addr, sizeof(addr), "%s:%d", ext,
                 d->config.listen_port);
        addrs_append(out, out_len, &alen, addr);
    }
}

/* Issue a DHT search on every enabled address family.  Returns 0 if at
   least one family accepted the search. */
static int daemon_dht_search(p2pp_daemon_t *d, const uint8_t infohash[20],
                             int port)
{
    int rc = dht_search(infohash, port, AF_INET, dht_event_callback, d);
    int ok = rc >= 0;
    if (d->udp6_fd >= 0) {
        int rc6 = dht_search(infohash, port, AF_INET6,
                             dht_event_callback, d);
        if (rc6 >= 0)
            ok = 1;
    }
    return ok ? 0 : rc;
}

/* Start a DHT peer search for an infohash.  A pseudo-download entry is
   registered so dht_event_callback connects to discovered peers. */
static void start_peer_search(p2pp_daemon_t *d, const uint8_t infohash[20])
{
    if (find_download(d, infohash) >= 0) {
        P2PP_DEBUG("already searching %02x%02x...",
                   infohash[0], infohash[1]);
        return;
    }

    int slot = find_download_slot(d);
    if (slot < 0) {
        P2PP_WARN("contact search: no download slot");
        return;
    }

    p2pp_download_t *dl = &d->downloads[slot];
    memset(dl, 0, sizeof(*dl));
    memcpy(dl->infohash, infohash, 20);
    snprintf(dl->name, sizeof(dl->name), "contact");
    dl->active = 1;
    dl->is_seed = 0;
    dl->last_announce = time(NULL);
    d->download_count++;

    P2PP_INFO("contact search for %02x%02x%02x%02x...",
              infohash[0], infohash[1], infohash[2], infohash[3]);

    daemon_dht_search(d, infohash, 0);
}

/* Is there already a connected peer with this identity? */
static int have_peer_for_pk(p2pp_daemon_t *d, const uint8_t pk[32])
{
    for (int i = 0; i < MAX_PEERS; i++) {
        p2pp_bt_peer_t *peer = d->peers[i];
        if (peer && peer->remote_pk_valid &&
            memcmp(peer->remote_pk, pk, 32) == 0)
            return 1;
    }
    return 0;
}

/* Remember a LAN peer we heard about. */
static void disc_remember(p2pp_daemon_t *d, const uint8_t pk[32],
                          struct in_addr ip, uint16_t port)
{
    for (int i = 0; i < d->disc_count; i++) {
        if (memcmp(d->disc_peers[i].pk, pk, 32) == 0) {
            d->disc_peers[i].ip = ip;
            d->disc_peers[i].port = port;
            d->disc_peers[i].last_seen = time(NULL);
            return;
        }
    }
    if (d->disc_count < P2PP_DISC_MAX) {
        p2pp_disc_peer_t *p = &d->disc_peers[d->disc_count++];
        memcpy(p->pk, pk, 32);
        p->ip = ip;
        p->port = port;
        p->last_seen = time(NULL);
    }
}

/* If a pending message targets this peer, connect to it right away. */
static void disc_connect_pending(p2pp_daemon_t *d, const uint8_t pk[32],
                                 struct in_addr ip, uint16_t port)
{
    if (have_peer_for_pk(d, pk))
        return;

    for (int i = 0; i < d->pending_msg_count; i++) {
        if (!d->pending_msgs[i].pending) continue;
        if (memcmp(d->pending_msgs[i].recipient_pk, pk, 32) != 0) continue;

        char ipstr[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &ip, ipstr, sizeof(ipstr));
        uint8_t ih[20];
        identity_hash(pk, ih);
        P2PP_INFO("LAN discovery: %s:%u, connecting", ipstr, port);
        p2pp_connect_peer(d, ipstr, port, ih);
        return;
    }
}

/* Look up a fresh LAN beacon for a peer. */
static int disc_lookup(p2pp_daemon_t *d, const uint8_t pk[32],
                       struct in_addr *ip, uint16_t *port)
{
    time_t now = time(NULL);
    for (int i = 0; i < d->disc_count; i++) {
        if (memcmp(d->disc_peers[i].pk, pk, 32) != 0) continue;
        if (now - d->disc_peers[i].last_seen > 60) return 0;
        *ip = d->disc_peers[i].ip;
        *port = d->disc_peers[i].port;
        return 1;
    }
    return 0;
}

/* Do we already have a connected peer for this torrent? */
static int have_peer_for_infohash(p2pp_daemon_t *d,
                                  const uint8_t infohash[20])
{
    for (int i = 0; i < MAX_PEERS; i++) {
        p2pp_bt_peer_t *peer = d->peers[i];
        if (peer && memcmp(peer->infohash, infohash, 20) == 0)
            return 1;
    }
    return 0;
}

/* A seed behind a strict NAT cannot be reached by leechers, so open a
   connection with the torrent's infohash to each connected contact
   (whose listen address we know from the outgoing connection). */
static void connect_contacts_for_seeds(p2pp_daemon_t *d)
{
    for (int s = 0; s < MAX_DOWNLOADS; s++) {
        p2pp_download_t *seed = &d->downloads[s];
        if (!seed->active || !seed->is_seed || !seed->pieces)
            continue;
        if (seed->connected_peers >= 8)
            continue;
        int planned = seed->connected_peers;

        for (int i = 0; i < MAX_PEERS && planned < 8; i++) {
            p2pp_bt_peer_t *c = d->peers[i];
            if (!c || c->is_incoming || !c->remote_pk_valid ||
                (c->remote_ip_len != 4 && c->remote_ip_len != 16) ||
                c->remote_port == 0)
                continue;

            int exists = 0;
            for (int j = 0; j < MAX_PEERS; j++) {
                p2pp_bt_peer_t *p = d->peers[j];
                if (p && memcmp(p->infohash, seed->infohash, 20) == 0 &&
                    p->remote_pk_valid &&
                    memcmp(p->remote_pk, c->remote_pk, 32) == 0) {
                    exists = 1;
                    break;
                }
            }
            if (exists) continue;

            char ipstr[INET6_ADDRSTRLEN];
            if (p2pp_format_ip(c->remote_ip, c->remote_ip_len,
                               ipstr, sizeof(ipstr)) != 0)
                continue;
            P2PP_INFO("seed %02x%02x... connecting to contact to serve",
                      seed->infohash[0], seed->infohash[1]);
            if (p2pp_connect_peer(d, ipstr, c->remote_port,
                                  seed->infohash) == 0)
                planned++;
        }
    }
}

/* Connect to contacts that announced this torrent so a download can
   start immediately on the LAN without relying on DHT hairpin. */
static void connect_announcers_for(p2pp_daemon_t *d,
                                   const uint8_t infohash[20])
{
    if (have_peer_for_infohash(d, infohash))
        return;

    for (int i = 0; i < d->announced_count; i++) {
        if (memcmp(d->announced[i].infohash, infohash, 20) != 0)
            continue;
        struct in_addr ip;
        uint16_t port;
        if (!disc_lookup(d, d->announced[i].contact_pk, &ip, &port))
            continue;
        char ipstr[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &ip, ipstr, sizeof(ipstr));
        P2PP_INFO("announcer %s:%u has %02x%02x..., connecting",
                  ipstr, port, infohash[0], infohash[1]);
        p2pp_connect_peer(d, ipstr, port, infohash);
    }
}

/* Connect to a peer we already heard on the LAN, if the entry is fresh. */
static void disc_connect_if_known(p2pp_daemon_t *d, const uint8_t pk[32])
{
    time_t now = time(NULL);

    if (have_peer_for_pk(d, pk))
        return;
    for (int i = 0; i < d->disc_count; i++) {
        if (memcmp(d->disc_peers[i].pk, pk, 32) != 0) continue;
        if (now - d->disc_peers[i].last_seen > 60) return;

        char ipstr[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &d->disc_peers[i].ip, ipstr, sizeof(ipstr));
        uint8_t ih[20];
        identity_hash(pk, ih);
        P2PP_INFO("LAN discovery: %s:%u, connecting",
                  ipstr, d->disc_peers[i].port);
        p2pp_connect_peer(d, ipstr, d->disc_peers[i].port, ih);
        return;
    }
}

static void on_disc_data(int fd, uint32_t events, void *userdata)
{
    p2pp_daemon_t *d = userdata;
    (void)events;

    p2pp_disc_pkt_t pkt;
    struct sockaddr_in from;
    socklen_t fromlen = sizeof(from);
    ssize_t n = recvfrom(fd, &pkt, sizeof(pkt), 0,
                         (struct sockaddr *)&from, &fromlen);
    if (n != (ssize_t)sizeof(pkt)) return;
    if (memcmp(pkt.magic, "P2PPD1", 6) != 0) return;
    if (memcmp(pkt.pk, d->device_pk, 32) == 0 ||
        memcmp(pkt.pk, d->identity_pk, 32) == 0) return;

    uint16_t port = (uint16_t)ntohs(pkt.port);
    if (port == 0) return;

    disc_remember(d, pkt.pk, from.sin_addr, port);
    disc_connect_pending(d, pkt.pk, from.sin_addr, port);

    /* Connect to contacts as soon as their beacon arrives so torrent
       announcements and messages can flow. */
    if (d->store) {
        char nm[256];
        if (p2pp_store_get_contact(d->store, pkt.pk, nm, sizeof(nm)) == 0 &&
            !have_peer_for_pk(d, pkt.pk)) {
            char ipstr[INET_ADDRSTRLEN];
            inet_ntop(AF_INET, &from.sin_addr, ipstr, sizeof(ipstr));
            uint8_t ih[20];
            identity_hash(pkt.pk, ih);
            P2PP_INFO("LAN contact %s:%u, connecting", ipstr, port);
            p2pp_connect_peer(d, ipstr, port, ih);
        }
    }
}

static void disc_announce(p2pp_daemon_t *d)
{
    if (d->disc_fd < 0) return;

    p2pp_disc_pkt_t pkt;
    memset(&pkt, 0, sizeof(pkt));
    memcpy(pkt.magic, "P2PPD1", 6);
    memcpy(pkt.pk, d->device_pk, 32);
    pkt.port = htons((uint16_t)d->config.listen_port);

    struct sockaddr_in to;
    memset(&to, 0, sizeof(to));
    to.sin_family = AF_INET;
    to.sin_port = htons(P2PP_DISC_PORT);
    inet_pton(AF_INET, P2PP_DISC_GROUP, &to.sin_addr);

    sendto(d->disc_fd, &pkt, sizeof(pkt), 0,
           (struct sockaddr *)&to, sizeof(to));
}

static void auto_share_scan(p2pp_daemon_t *d);
static void auto_share_load(p2pp_daemon_t *d);
static void maybe_republish_on_network_change(p2pp_daemon_t *d);
static void maybe_download_contact_profile(p2pp_daemon_t *d,
                                           const uint8_t pk[32],
                                           const uint8_t infohash[20]);
static void apply_contact_profile(p2pp_daemon_t *d, const uint8_t pk[32],
                                  const char *path);
static int start_infohash_download(p2pp_daemon_t *d,
                                   const uint8_t infohash[20],
                                   const char *display_name,
                                   const uint8_t contact_pk[32]);

static void peer_endpoint_record(p2pp_daemon_t *d, p2pp_bt_peer_t *peer)
{
    if (!d || !peer || !peer->remote_pk_valid || !peer->remote_device_pk_valid)
        return;
    if (peer->remote_ip_len != 4 && peer->remote_ip_len != 16)
        return;
    int port = peer->remote_listen_port;
    if (port <= 0 && !peer->is_incoming)
        port = peer->remote_port;
    if (port <= 0 || port > 65535) return;

    time_t now = time(NULL);
    int slot = -1;
    int free_slot = -1;
    for (int i = 0; i < P2PP_DISC_MAX; i++) {
        if (d->peer_endpoints[i].valid &&
            memcmp(d->peer_endpoints[i].device_pk, peer->remote_device_pk, 32) == 0 &&
            d->peer_endpoints[i].ip_len == peer->remote_ip_len &&
            memcmp(d->peer_endpoints[i].ip, peer->remote_ip,
                   (size_t)peer->remote_ip_len) == 0) {
            slot = i;
            break;
        }
        if (free_slot < 0 && !d->peer_endpoints[i].valid)
            free_slot = i;
    }
    if (slot < 0) slot = free_slot;
    if (slot < 0) {
        /* Replace the oldest entry. */
        slot = 0;
        for (int i = 1; i < P2PP_DISC_MAX; i++) {
            if (d->peer_endpoints[i].seen < d->peer_endpoints[slot].seen)
                slot = i;
        }
    }
    memcpy(d->peer_endpoints[slot].identity_pk, peer->remote_pk, 32);
    memcpy(d->peer_endpoints[slot].device_pk, peer->remote_device_pk, 32);
    memcpy(d->peer_endpoints[slot].ip, peer->remote_ip,
           (size_t)peer->remote_ip_len);
    d->peer_endpoints[slot].ip_len = (uint8_t)peer->remote_ip_len;
    d->peer_endpoints[slot].port = (uint16_t)port;
    d->peer_endpoints[slot].seen = now;
    d->peer_endpoints[slot].valid = 1;
}

/* BEP-46 lookup result for a contact's published record. */
static void on_contact_lookup(void *ud, const uint8_t pk[32],
                              const uint8_t *value, int value_len, int found)
{
    p2pp_daemon_t *d = ud;
    (void)pk;

    if (!found || !value || value_len <= 0) {
        P2PP_WARN("contact lookup: no published record found");
        return;
    }

    uint8_t ih[20];
    int ih_valid = 0;
    char addrs[512] = {0};

    size_t consumed = 0;
    bencode_t *dict = bencode_decode((const char *)value, (size_t)value_len,
                                     &consumed);
    if (dict && dict->type == BENCODE_DICT) {
        const bencode_t *ihb = bencode_dict_get(dict, "ih");
        const bencode_t *ab = bencode_dict_get(dict, "addrs");
        if (ihb && ihb->type == BENCODE_STRING && ihb->u.string.len == 20) {
            memcpy(ih, ihb->u.string.data, 20);
            ih_valid = 1;
        }
        if (ab && ab->type == BENCODE_STRING &&
            ab->u.string.len < sizeof(addrs)) {
            memcpy(addrs, ab->u.string.data, ab->u.string.len);
            addrs[ab->u.string.len] = '\0';
        }
    }
    bencode_free(dict);

    P2PP_INFO("contact record: ih=%02x%02x addrs=%s",
              ih_valid ? ih[0] : 0, ih_valid ? ih[1] : 0,
              addrs[0] ? addrs : "?");

    uint8_t search_ih[20];
    if (ih_valid)
        memcpy(search_ih, ih, 20);
    else
        identity_hash(pk, search_ih);

    /* Try each advertised address; LAN addresses work without hairpin.
       Cap the attempts to avoid a connection storm. */
    char *saveptr = NULL;
    int tried = 0;
    for (char *tok = strtok_r(addrs, ",", &saveptr); tok && tried < 4;
         tok = strtok_r(NULL, ",", &saveptr)) {
        char host[128];
        uint16_t port = 0;
        if (p2pp_parse_host_port(tok, host, sizeof(host), &port) == 0) {
            P2PP_INFO("contact address %s, connecting", tok);
            daemon_connect_host(d, host, port, search_ih);
            tried++;
        }
    }

    start_peer_search(d, search_ih);

    /* Fetch the contact's profile if we resolved its infohash. */
    if (ih_valid)
        maybe_download_contact_profile(d, pk, ih);
}

typedef struct {
    p2pp_daemon_t *d;
    uint8_t identity_pk[32];
    uint8_t device_pk[32];
} p2pp_device_lookup_ctx_t;

static void on_device_lookup(void *ud, const uint8_t pk[32],
                             const uint8_t *value, int value_len, int found)
{
    p2pp_device_lookup_ctx_t *ctx = ud;
    if (!ctx) return;
    p2pp_daemon_t *d = ctx->d;
    if (!found || !value || value_len <= 0) {
        free(ctx);
        return;
    }
    uint8_t ih[20];
    identity_hash(ctx->identity_pk, ih);
    char addrs[512] = {0};
    size_t consumed = 0;
    bencode_t *dict = bencode_decode((const char *)value, (size_t)value_len,
                                     &consumed);
    if (dict && dict->type == BENCODE_DICT) {
        const bencode_t *ab = bencode_dict_get(dict, "addrs");
        if (ab && ab->type == BENCODE_STRING &&
            ab->u.string.len < sizeof(addrs)) {
            memcpy(addrs, ab->u.string.data, ab->u.string.len);
            addrs[ab->u.string.len] = '\0';
        }
    }
    bencode_free(dict);
    char *saveptr = NULL;
    int tried = 0;
    for (char *tok = strtok_r(addrs, ",", &saveptr); tok && tried < 4;
         tok = strtok_r(NULL, ",", &saveptr)) {
        char host[128];
        uint16_t port = 0;
        if (p2pp_parse_host_port(tok, host, sizeof(host), &port) == 0) {
            P2PP_INFO("device record %02x%02x address %s, connecting",
                      ctx->device_pk[0], ctx->device_pk[1], tok);
            daemon_connect_host(d, host, port, ih);
            tried++;
        }
    }
    (void)pk;
    free(ctx);
}

/* Connect to a specific device of a contact identity.  Uses a recently
   observed endpoint first, then falls back to the device's BEP-46 record. */
int p2pp_daemon_connect_device(p2pp_daemon_t *d, const uint8_t identity_pk[32],
                               const uint8_t device_pk[32])
{
    if (!d || !identity_pk || !device_pk) return -1;
    for (int i = 0; i < MAX_PEERS; i++) {
        p2pp_bt_peer_t *peer = d->peers[i];
        if (!peer || !peer->remote_pk_valid) continue;
        if (memcmp(peer->remote_pk, identity_pk, 32) != 0) continue;
        if (peer->remote_device_pk_valid &&
            memcmp(peer->remote_device_pk, device_pk, 32) == 0)
            return 0;
        if (!peer->remote_device_pk_valid &&
            memcmp(identity_pk, device_pk, 32) == 0)
            return 0;
    }
    time_t now = time(NULL);
    uint8_t ih[20];
    identity_hash(identity_pk, ih);
    int tried[4];
    int tried_count = 0;
    for (int attempt = 0; attempt < 4; attempt++) {
        int best = -1;
        for (int i = 0; i < P2PP_DISC_MAX; i++) {
            if (!d->peer_endpoints[i].valid) continue;
            if (memcmp(d->peer_endpoints[i].device_pk, device_pk, 32) != 0) continue;
            if (now - d->peer_endpoints[i].seen > 900) continue;
            if (d->peer_endpoints[i].ip_len != 4 &&
                d->peer_endpoints[i].ip_len != 16)
                continue;
            int already = 0;
            for (int j = 0; j < tried_count; j++)
                if (tried[j] == i) { already = 1; break; }
            if (already) continue;
            if (best < 0 ||
                d->peer_endpoints[i].seen > d->peer_endpoints[best].seen)
                best = i;
        }
        if (best < 0)
            break;
        tried[tried_count++] = best;
        char ipstr[INET6_ADDRSTRLEN];
        if (p2pp_format_ip(d->peer_endpoints[best].ip,
                           d->peer_endpoints[best].ip_len,
                           ipstr, sizeof(ipstr)) != 0)
            continue;
        char endpoint[160];
        if (p2pp_format_host_port(ipstr, d->peer_endpoints[best].port,
                                  endpoint, sizeof(endpoint)) != 0)
            continue;
        P2PP_INFO("device endpoint %s for %02x%02x, connecting",
                  endpoint, device_pk[0], device_pk[1]);
        if (p2pp_connect_peer(d, ipstr, d->peer_endpoints[best].port, ih) == 0)
            return 0;
    }
    p2pp_device_lookup_ctx_t *ctx = calloc(1, sizeof(*ctx));
    if (!ctx) return -1;
    ctx->d = d;
    memcpy(ctx->identity_pk, identity_pk, 32);
    memcpy(ctx->device_pk, device_pk, 32);
    if (p2pp_bep46_lookup(device_pk, on_device_lookup, ctx) != 0) {
        free(ctx);
        return -1;
    }
    return 0;
}

static int daemon_env_int(const char *name, int def, int min, int max)
{
    const char *v = getenv(name);
    if (!v || !*v) return def;
    char *end = NULL;
    long n = strtol(v, &end, 10);
    if (!end || *end != '\0' || n < min || n > max)
        return def;
    return (int)n;
}

/* UDP data ready: feed to shared uTP (if enabled) or DHT */
static void on_udp_data(int fd, uint32_t events, void *userdata)
{
    p2pp_daemon_t *d = userdata;
    (void)events;

    time_t now = time(NULL);
    if (now != d->udp_rate_window) {
        d->udp_rate_window = now;
        d->udp_rate_count = 0;
    }
    if (++d->udp_rate_count > P2PP_UDP_PACKET_RATE_PER_S)
        return;

    uint8_t buf[4097]; /* +1 for null terminator required by jech/dht */
    struct sockaddr_storage from;
    socklen_t fromlen = sizeof(from);

    ssize_t len = recvfrom(fd, buf, sizeof(buf) - 1, 0,
                           (struct sockaddr *)&from, &fromlen);
    if (len <= 0) return;
    buf[len] = '\0'; /* jech/dht requires null-terminated buffer */

    if (d->utp_shared_dht && d->utp_ctx) {
        if (p2pp_utp_process_udp(d->utp_ctx, buf, (size_t)len,
                                 (struct sockaddr *)&from, fromlen) != 0) {
            p2pp_utp_issue_deferred_acks(d->utp_ctx);
            return;
        }
    }

    time_t tosleep = 0;
    dht_periodic(buf, len, (struct sockaddr *)&from, fromlen,
                 &tosleep, dht_event_callback, d);
    d->dht_next_sleep = tosleep;
}

/* Dedicated uTP UDP socket (when listen_port differs from dht_port). */
static void on_utp_data(int fd, uint32_t events, void *userdata)
{
    p2pp_daemon_t *d = userdata;
    (void)events;
    if (!d->utp_ctx)
        return;
    time_t now = time(NULL);
    if (now != d->utp_rate_window) {
        d->utp_rate_window = now;
        d->utp_rate_count = 0;
    }
    if (++d->utp_rate_count > P2PP_UDP_PACKET_RATE_PER_S)
        return;

    uint8_t buf[4097];
    struct sockaddr_storage from;
    socklen_t fromlen = sizeof(from);
    ssize_t len = recvfrom(fd, buf, sizeof(buf), 0,
                           (struct sockaddr *)&from, &fromlen);
    if (len <= 0)
        return;
    if (p2pp_utp_process_udp(d->utp_ctx, buf, (size_t)len,
                             (struct sockaddr *)&from, fromlen) != 0)
        p2pp_utp_issue_deferred_acks(d->utp_ctx);
}

/* Action pipe readable: drain and execute queued actions */
static void on_action_pipe(int fd, uint32_t events, void *userdata)
{
    p2pp_daemon_t *d = userdata;
    (void)events;

    /* Drain the pipe */
    char drain[64];
    while (read(fd, drain, sizeof(drain)) > 0) {}

    /* Process all queued actions. Both indices wrap modulo MAX_ACTIONS. */
    for (;;) {
        void (*fn)(void *) = NULL;
        void *ud = NULL;
        pthread_mutex_lock(&d->action_lock);
        if (d->action_head != d->action_tail) {
            int idx = d->action_tail;
            fn = d->actions[idx].fn;
            ud = d->actions[idx].userdata;
            d->actions[idx].fn = NULL;
            d->actions[idx].userdata = NULL;
            d->action_tail = (d->action_tail + 1) % MAX_ACTIONS;
        }
        pthread_mutex_unlock(&d->action_lock);
        if (!fn) break;
        fn(ud);
    }
}

/* Forward declarations */
static void on_peer_data(int fd, uint32_t events, void *userdata);
static void on_disc_data(int fd, uint32_t events, void *userdata);
static void on_contact_lookup(void *ud, const uint8_t pk[32],
                              const uint8_t *value, int value_len, int found);
static void publish_identity_item(p2pp_daemon_t *d, uint64_t seq);
static void maybe_download_contact_profile(p2pp_daemon_t *d,
                                           const uint8_t pk[32],
                                           const uint8_t infohash[20]);
static void disconnect_peer_slot(p2pp_daemon_t *d, int slot);
static int daemon_connect_ip_ex(p2pp_daemon_t *d, const uint8_t ip[16],
                                int ip_len, uint16_t port,
                                const uint8_t infohash[20], int allow_utp);

/* ---------------- BEP-29 uTP transport bridge ---------------- */

#define P2PP_UTP_BRIDGE_MAX (1024u * 1024u)

static int utp_buffer_append(uint8_t **buf, size_t *len, size_t *cap,
                             const uint8_t *data, size_t n)
{
    if (n > P2PP_UTP_BRIDGE_MAX || *len > P2PP_UTP_BRIDGE_MAX - n)
        return -1;
    if (*len + n > *cap) {
        size_t new_cap = *cap ? *cap * 2 : 16384;
        while (new_cap < *len + n)
            new_cap *= 2;
        if (new_cap > P2PP_UTP_BRIDGE_MAX)
            new_cap = P2PP_UTP_BRIDGE_MAX;
        uint8_t *grown = realloc(*buf, new_cap);
        if (!grown)
            return -1;
        *buf = grown;
        *cap = new_cap;
    }
    memcpy(*buf + *len, data, n);
    *len += n;
    return 0;
}

static void daemon_utp_unlink(p2pp_utp_link_t *link)
{
    if (!link || !link->d)
        return;
    p2pp_utp_link_t **pp = &link->d->utp_links;
    while (*pp) {
        if (*pp == link) {
            *pp = link->next;
            link->next = NULL;
            return;
        }
        pp = &(*pp)->next;
    }
}

static void daemon_utp_close_pump(p2pp_utp_link_t *link)
{
    if (!link)
        return;
    if (link->pump_fd >= 0) {
        if (link->d && link->d->loop)
            p2pp_event_loop_del(link->d->loop, link->pump_fd);
        close(link->pump_fd);
        link->pump_fd = -1;
    }
    link->pump_events = 0;
    free(link->to_utp);
    link->to_utp = NULL;
    link->to_utp_len = 0;
    link->to_utp_cap = 0;
    free(link->from_utp);
    link->from_utp = NULL;
    link->from_utp_off = 0;
    link->from_utp_len = 0;
    link->from_utp_cap = 0;
}

static void daemon_utp_link_free(p2pp_utp_link_t *link)
{
    if (!link)
        return;
    daemon_utp_close_pump(link);
    if (link->peer_fd >= 0) {
        close(link->peer_fd);
        link->peer_fd = -1;
    }
    daemon_utp_unlink(link);
    free(link);
}

static void daemon_utp_abort_link(p2pp_utp_link_t *link)
{
    if (!link || link->closing)
        return;
    link->closing = 1;
    daemon_utp_close_pump(link);
    if (link->peer_fd >= 0) {
        close(link->peer_fd);
        link->peer_fd = -1;
    }
    if (link->conn)
        p2pp_utp_close(link->conn);
}

static void daemon_utp_update_pump_events(p2pp_utp_link_t *link)
{
    if (!link || !link->d || link->pump_fd < 0)
        return;
    uint32_t ev = P2PP_EV_READ;
    if (link->from_utp_off < link->from_utp_len)
        ev |= P2PP_EV_WRITE;
    if (ev != link->pump_events) {
        p2pp_event_loop_mod(link->d->loop, link->pump_fd, ev);
        link->pump_events = ev;
    }
}

static void daemon_utp_flush_to_utp(p2pp_utp_link_t *link)
{
    if (!link || link->closing || !link->conn || link->to_utp_len == 0)
        return;
    while (link->to_utp_len > 0) {
        ssize_t n = p2pp_utp_write(link->conn, link->to_utp,
                                   link->to_utp_len);
        if (n <= 0)
            break;
        size_t consumed = (size_t)n;
        if (consumed >= link->to_utp_len) {
            link->to_utp_len = 0;
            break;
        }
        memmove(link->to_utp, link->to_utp + consumed,
                link->to_utp_len - consumed);
        link->to_utp_len -= consumed;
    }
}

static void daemon_utp_flush_from_utp(p2pp_utp_link_t *link)
{
    if (!link || link->d == NULL || link->pump_fd < 0)
        return;
    while (link->from_utp_off < link->from_utp_len) {
        ssize_t n = write(link->pump_fd,
                          link->from_utp + link->from_utp_off,
                          link->from_utp_len - link->from_utp_off);
        if (n > 0) {
            link->from_utp_off += (size_t)n;
            continue;
        }
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            break;
        link->need_disconnect = 1;
        break;
    }
    if (link->from_utp_off >= link->from_utp_len) {
        link->from_utp_off = 0;
        link->from_utp_len = 0;
        if (link->conn && !link->closing)
            p2pp_utp_read_drained(link->conn);
        if (link->eof_received)
            link->need_disconnect = 1;
    }
    daemon_utp_update_pump_events(link);
}

static void daemon_utp_on_pump(int fd, uint32_t events, void *userdata)
{
    p2pp_utp_link_t *link = userdata;
    if (!link || link->closing || fd != link->pump_fd)
        return;
    if (events & P2PP_EV_READ) {
        uint8_t tmp[16384];
        for (;;) {
            ssize_t n = read(fd, tmp, sizeof(tmp));
            if (n > 0) {
                if (utp_buffer_append(&link->to_utp, &link->to_utp_len,
                                      &link->to_utp_cap, tmp, (size_t)n) != 0) {
                    link->need_disconnect = 1;
                    break;
                }
            } else if (n == 0) {
                link->need_disconnect = 1;
                break;
            } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;
            } else {
                link->need_disconnect = 1;
                break;
            }
        }
        daemon_utp_flush_to_utp(link);
    }
    if (events & P2PP_EV_WRITE)
        daemon_utp_flush_from_utp(link);
    daemon_utp_update_pump_events(link);
}

static int daemon_utp_sendto_cb(void *userdata, const struct sockaddr *addr,
                                socklen_t addrlen, const uint8_t *buf,
                                size_t len)
{
    p2pp_daemon_t *d = userdata;
    if (!d || !addr || !buf)
        return -1;
    int fd = -1;
    if (addr->sa_family == AF_INET)
        fd = d->utp_fd4;
    else if (addr->sa_family == AF_INET6)
        fd = d->utp_fd6;
    if (fd < 0)
        return -1;
    ssize_t n = sendto(fd, buf, len, 0, addr, addrlen);
    return n < 0 ? -1 : 0;
}

static int daemon_utp_alloc_peer_slot(p2pp_daemon_t *d)
{
    int slot = find_peer_slot(d);
    if (slot >= 0)
        return slot;
    int victim = -1;
    for (int i = 0; i < MAX_PEERS; i++) {
        p2pp_bt_peer_t *other = d->peers[i];
        if (!other) continue;
        if (victim < 0) { victim = i; continue; }
        p2pp_bt_peer_t *v = d->peers[victim];
        int other_handshake = other->state < BT_STATE_BITFIELD;
        int victim_handshake = v->state < BT_STATE_BITFIELD;
        if (other_handshake && !victim_handshake)
            victim = i;
        else if (other_handshake == victim_handshake &&
                 other->last_activity < v->last_activity)
            victim = i;
    }
    if (victim >= 0) {
        P2PP_WARN("peer slots full, evicting least-active peer fd=%d",
                  d->peers[victim]->fd);
        disconnect_peer_slot(d, victim);
        slot = victim;
    }
    return slot;
}

static int daemon_utp_attach_peer(p2pp_daemon_t *d, p2pp_utp_link_t *link,
                                  int is_incoming)
{
    if (!d || !link || link->peer_attached)
        return 0;
    if (d->max_peers_per_ip > 0) {
        int same_ip = 0;
        for (int i = 0; i < MAX_PEERS; i++) {
            p2pp_bt_peer_t *other = d->peers[i];
            if (other && other->remote_ip_len == link->peer_ip_len &&
                memcmp(other->remote_ip, link->peer_ip,
                       (size_t)link->peer_ip_len) == 0)
                same_ip++;
        }
        if (same_ip >= d->max_peers_per_ip) {
            P2PP_WARN("rejecting uTP peer: per-IP peer limit (%d) reached",
                      d->max_peers_per_ip);
            return 0;
        }
    }
    int slot = daemon_utp_alloc_peer_slot(d);
    if (slot < 0)
        return 0;
    if (link->peer_fd < 0)
        return 0;
    int peer_fd = link->peer_fd;
    link->peer_fd = -1;
    p2pp_bt_peer_t *peer = bt_peer_create(
        peer_fd, is_incoming ? NULL : link->infohash, is_incoming);
    if (!peer) {
        close(peer_fd);
        return 0;
    }
    peer->is_utp = 1;
    peer->utp_link = link;
    memcpy(peer->remote_ip, link->peer_ip, (size_t)link->peer_ip_len);
    peer->remote_ip_len = link->peer_ip_len;
    peer->remote_port = link->peer_port;
    link->peer_slot = slot;
    link->peer_attached = 1;
    link->outgoing = 0;
    d->peers[slot] = peer;
    d->peer_count++;
    p2pp_event_loop_add(d->loop, peer_fd, P2PP_EV_READ,
                        on_peer_data, d);
    if (link->pump_fd >= 0) {
        link->pump_events = P2PP_EV_READ;
        p2pp_event_loop_add(d->loop, link->pump_fd, P2PP_EV_READ,
                            daemon_utp_on_pump, link);
    }
    char ipstr[INET6_ADDRSTRLEN];
    char endpoint[160] = "?";
    if (p2pp_format_ip(link->peer_ip, link->peer_ip_len,
                       ipstr, sizeof(ipstr)) == 0)
        p2pp_format_host_port(ipstr, link->peer_port, endpoint,
                              sizeof(endpoint));
    if (!is_incoming) {
        uint8_t our_peer_id[20];
        randombytes_buf(our_peer_id, 20);
        memcpy(our_peer_id, "-p2pp", 5);
        bt_peer_send_handshake(peer, our_peer_id);
        peer->state = BT_STATE_HANDSHAKE_RECV;
        P2PP_INFO("uTP connected to %s (fd=%d)", endpoint, peer_fd);
    } else {
        P2PP_INFO("accepted uTP peer from %s (fd=%d)", endpoint, peer_fd);
    }
    return 1;
}

static p2pp_utp_link_t *daemon_utp_link_new(p2pp_daemon_t *d)
{
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0)
        return NULL;
    int flags = 1;
    ioctl(sv[0], FIONBIO, &flags);
    ioctl(sv[1], FIONBIO, &flags);
    int bufsize = 256 * 1024;
    setsockopt(sv[0], SOL_SOCKET, SO_SNDBUF, &bufsize, sizeof(bufsize));
    setsockopt(sv[0], SOL_SOCKET, SO_RCVBUF, &bufsize, sizeof(bufsize));
    setsockopt(sv[1], SOL_SOCKET, SO_SNDBUF, &bufsize, sizeof(bufsize));
    setsockopt(sv[1], SOL_SOCKET, SO_RCVBUF, &bufsize, sizeof(bufsize));
    p2pp_utp_link_t *link = calloc(1, sizeof(*link));
    if (!link) {
        close(sv[0]);
        close(sv[1]);
        return NULL;
    }
    link->d = d;
    link->peer_fd = sv[0];
    link->pump_fd = sv[1];
    link->peer_slot = -1;
    link->next = d->utp_links;
    d->utp_links = link;
    return link;
}

static int daemon_utp_start_connect(p2pp_daemon_t *d, const uint8_t ip[16],
                                    int ip_len, uint16_t port,
                                    const uint8_t infohash[20])
{
    if (!d || !d->utp_ctx || !ip || !infohash ||
        (ip_len != 4 && ip_len != 16))
        return -1;
    if ((ip_len == 4 && d->utp_fd4 < 0) ||
        (ip_len == 16 && d->utp_fd6 < 0))
        return -1;
    int active = 0;
    for (p2pp_utp_link_t *l = d->utp_links; l; l = l->next)
        if (!l->closing)
            active++;
    if (active >= MAX_PEERS * 2)
        return -1;
    p2pp_utp_link_t *link = daemon_utp_link_new(d);
    if (!link)
        return -1;
    memcpy(link->peer_ip, ip, (size_t)ip_len);
    link->peer_ip_len = ip_len;
    link->peer_port = port;
    memcpy(link->infohash, infohash, 20);
    link->has_infohash = 1;
    link->outgoing = 1;
    link->connect_deadline = time(NULL) + 2;
    struct sockaddr_storage ss;
    socklen_t sslen;
    memset(&ss, 0, sizeof(ss));
    if (ip_len == 4) {
        struct sockaddr_in *sa = (struct sockaddr_in *)&ss;
        sa->sin_family = AF_INET;
        sa->sin_port = htons(port);
        memcpy(&sa->sin_addr, ip, 4);
        sslen = sizeof(*sa);
    } else {
        struct sockaddr_in6 *sa6 = (struct sockaddr_in6 *)&ss;
        sa6->sin6_family = AF_INET6;
        sa6->sin6_port = htons(port);
        memcpy(&sa6->sin6_addr, ip, 16);
        sslen = sizeof(*sa6);
    }
    p2pp_utp_conn_t *conn = p2pp_utp_connect(
        d->utp_ctx, (struct sockaddr *)&ss, sslen, link);
    if (!conn) {
        daemon_utp_link_free(link);
        return -1;
    }
    link->conn = conn;
    p2pp_utp_conn_set_userdata(conn, link);
    char ipstr[INET6_ADDRSTRLEN];
    char endpoint[160] = "?";
    if (p2pp_format_ip(ip, ip_len, ipstr, sizeof(ipstr)) == 0)
        p2pp_format_host_port(ipstr, port, endpoint, sizeof(endpoint));
    P2PP_INFO("uTP connecting to %s", endpoint);
    return 0;
}

static void daemon_utp_on_accept(void *userdata, p2pp_utp_conn_t *conn)
{
    p2pp_daemon_t *d = userdata;
    if (!d || !conn)
        return;
    int active = 0;
    for (p2pp_utp_link_t *l = d->utp_links; l; l = l->next)
        if (!l->closing)
            active++;
    if (active >= MAX_PEERS * 2) {
        p2pp_utp_close(conn);
        return;
    }
    struct sockaddr_storage from;
    socklen_t fromlen = sizeof(from);
    if (p2pp_utp_getpeername(conn, (struct sockaddr *)&from, &fromlen) != 0) {
        p2pp_utp_close(conn);
        return;
    }
    uint8_t ip[16];
    int ip_len = 0;
    uint16_t port = 0;
    if (from.ss_family == AF_INET) {
        struct sockaddr_in *sa = (struct sockaddr_in *)&from;
        memcpy(ip, &sa->sin_addr, 4);
        ip_len = 4;
        port = ntohs(sa->sin_port);
    } else if (from.ss_family == AF_INET6) {
        struct sockaddr_in6 *sa6 = (struct sockaddr_in6 *)&from;
        memcpy(ip, &sa6->sin6_addr, 16);
        ip_len = 16;
        port = ntohs(sa6->sin6_port);
    } else {
        p2pp_utp_close(conn);
        return;
    }
    p2pp_utp_link_t *link = daemon_utp_link_new(d);
    if (!link) {
        p2pp_utp_close(conn);
        return;
    }
    link->conn = conn;
    p2pp_utp_conn_set_userdata(conn, link);
    memcpy(link->peer_ip, ip, (size_t)ip_len);
    link->peer_ip_len = ip_len;
    link->peer_port = port;
    if (daemon_utp_attach_peer(d, link, 1)) {
        d->net_utp_accepts++;
    } else {
        daemon_utp_abort_link(link);
    }
}

static void daemon_utp_on_connect(void *userdata, p2pp_utp_conn_t *conn)
{
    p2pp_daemon_t *d = userdata;
    p2pp_utp_link_t *link = p2pp_utp_conn_get_userdata(conn);
    if (!d || !link || link->closing)
        return;
    if (!link->peer_attached && link->outgoing) {
        if (daemon_utp_attach_peer(d, link, 0)) {
            d->net_utp_connects++;
        } else {
            link->need_fallback = 1;
        }
    }
}

static void daemon_utp_on_read(void *userdata, p2pp_utp_conn_t *conn,
                               const uint8_t *data, size_t len)
{
    (void)userdata;
    p2pp_utp_link_t *link = p2pp_utp_conn_get_userdata(conn);
    if (!link || link->closing || link->pump_fd < 0 || !data || len == 0)
        return;
    if (utp_buffer_append(&link->from_utp, &link->from_utp_len,
                          &link->from_utp_cap, data, len) != 0) {
        link->need_disconnect = 1;
        return;
    }
    daemon_utp_flush_from_utp(link);
}

static void daemon_utp_on_destroying(p2pp_daemon_t *d, p2pp_utp_link_t *link)
{
    if (!d || !link)
        return;
    if (link->peer_attached) {
        int slot = link->peer_slot;
        if (slot >= 0 && slot < MAX_PEERS && d->peers[slot] &&
            d->peers[slot]->utp_link == link) {
            d->peers[slot]->utp_link = NULL;
            link->peer_attached = 0;
            link->peer_slot = -1;
            disconnect_peer_slot(d, slot);
        } else {
            link->peer_attached = 0;
            link->peer_slot = -1;
        }
    }
    daemon_utp_link_free(link);
}

static void daemon_utp_on_state(void *userdata, p2pp_utp_conn_t *conn,
                                int state)
{
    p2pp_daemon_t *d = userdata;
    p2pp_utp_link_t *link = p2pp_utp_conn_get_userdata(conn);
    if (!d || !link)
        return;
    if (state == P2PP_UTP_STATE_DESTROYING) {
        daemon_utp_on_destroying(d, link);
        return;
    }
    if (link->closing)
        return;
    if (state == P2PP_UTP_STATE_WRITABLE) {
        daemon_utp_flush_to_utp(link);
    } else if (state == P2PP_UTP_STATE_EOF) {
        link->eof_received = 1;
        if (link->from_utp_off >= link->from_utp_len)
            link->need_disconnect = 1;
    }
}

static void daemon_utp_on_error(void *userdata, p2pp_utp_conn_t *conn,
                                int error_code)
{
    (void)userdata;
    p2pp_utp_link_t *link = p2pp_utp_conn_get_userdata(conn);
    if (!link || link->closing)
        return;
    P2PP_DEBUG("uTP error %d on link fd=%d", error_code, link->pump_fd);
    if (link->outgoing && !link->peer_attached)
        link->need_fallback = 1;
    else
        link->need_disconnect = 1;
}

static size_t daemon_utp_read_buffer_size(void *userdata,
                                          p2pp_utp_conn_t *conn)
{
    (void)userdata;
    p2pp_utp_link_t *link = p2pp_utp_conn_get_userdata(conn);
    if (!link)
        return 0;
    return link->from_utp_len - link->from_utp_off;
}

static void daemon_utp_sweep(p2pp_daemon_t *d)
{
    if (!d)
        return;
    time_t now = time(NULL);
    p2pp_utp_link_t *link = d->utp_links;
    while (link) {
        p2pp_utp_link_t *next = link->next;
        if (!link->closing) {
            if (!link->fallback_started && link->outgoing &&
                !link->peer_attached &&
                (link->need_fallback || now >= link->connect_deadline)) {
                link->fallback_started = 1;
                P2PP_INFO("uTP connect to peer failed/timed out; falling back to TCP");
                link->outgoing = 0;
                link->need_fallback = 0;
                d->net_utp_fallbacks++;
                daemon_connect_ip_ex(d, link->peer_ip, link->peer_ip_len,
                                     link->peer_port, link->infohash, 0);
                daemon_utp_abort_link(link);
            } else if (link->eof_received &&
                       link->from_utp_off >= link->from_utp_len) {
                link->need_disconnect = 1;
            }
            if (link->need_fallback && !link->fallback_started) {
                link->fallback_started = 1;
                link->outgoing = 0;
                link->need_fallback = 0;
                P2PP_INFO("uTP connection failed; falling back to TCP");
                d->net_utp_fallbacks++;
                daemon_connect_ip_ex(d, link->peer_ip, link->peer_ip_len,
                                     link->peer_port, link->infohash, 0);
                daemon_utp_abort_link(link);
            } else if (link->need_disconnect) {
                link->need_disconnect = 0;
                if (link->peer_attached) {
                    int slot = link->peer_slot;
                    if (slot >= 0 && slot < MAX_PEERS &&
                        d->peers[slot] &&
                        d->peers[slot]->utp_link == link) {
                        disconnect_peer_slot(d, slot);
                    } else {
                        daemon_utp_abort_link(link);
                    }
                } else {
                    daemon_utp_abort_link(link);
                }
            }
        }
        link = next;
    }
}

static void daemon_destroy_peer(p2pp_daemon_t *d, p2pp_bt_peer_t *peer)
{
    if (!peer)
        return;
    if (peer->utp_link) {
        p2pp_utp_link_t *link = peer->utp_link;
        peer->utp_link = NULL;
        if (link) {
            link->peer_attached = 0;
            link->peer_slot = -1;
            daemon_utp_close_pump(link);
            if (link->conn && !link->closing) {
                link->closing = 1;
                p2pp_utp_close(link->conn);
            }
        }
    }
    bt_peer_destroy(peer);
    (void)d;
}

static void daemon_utp_cleanup(p2pp_daemon_t *d)
{
    if (!d)
        return;
    p2pp_utp_link_t *link = d->utp_links;
    while (link) {
        p2pp_utp_link_t *next = link->next;
        daemon_utp_close_pump(link);
        if (link->peer_fd >= 0) {
            close(link->peer_fd);
            link->peer_fd = -1;
        }
        if (link->conn && !link->closing) {
            link->closing = 1;
            p2pp_utp_close(link->conn);
        }
        link = next;
    }
    if (d->utp_ctx) {
        p2pp_utp_destroy(d->utp_ctx);
        d->utp_ctx = NULL;
    }
    while (d->utp_links) {
        p2pp_utp_link_t *l = d->utp_links;
        d->utp_links = l->next;
        free(l->to_utp);
        free(l->from_utp);
        free(l);
    }
}


static int send_chat_message(p2pp_daemon_t *d, p2pp_bt_peer_t *peer,
                             const uint8_t recipient_pk[32],
                             const char *msg, size_t msg_len,
                             const uint8_t mid[16])
{
    if (!peer || !msg || msg_len == 0) return -1;

    bencode_t *dict = bencode_new_dict();
    if (!dict) return -1;

    bencode_dict_insert(dict, "type", bencode_new_string("msg", 3));
    bencode_dict_insert(dict, "from",
        bencode_new_string((const char *)d->identity_pk, 32));
    bencode_dict_insert(dict, "to",
        bencode_new_string((const char *)recipient_pk, 32));
    if (mid)
        bencode_dict_insert(dict, "mid", bencode_new_string((const char *)mid, 16));
    bencode_dict_insert(dict, "text",
        bencode_new_string(msg, msg_len));

    size_t dict_len = 0;
    char *encoded = bencode_encode(dict, &dict_len);
    bencode_free(dict);
    if (!encoded) return -1;

    int rc = bt_peer_send_extended(peer, P2PP_CHAT_EXT_ID,
                                   (const uint8_t *)encoded, dict_len);
    bencode_encode_free(encoded);
    return rc;
}

/* Send the list of torrents we are seeding to a contact. */
static void send_torrent_announce(p2pp_daemon_t *d, p2pp_bt_peer_t *peer)
{
    if (!peer || !peer->extensions_enabled || peer->ut_torrents_id <= 0)
        return;

    bencode_t *dict = bencode_new_dict();
    if (!dict) return;

    bencode_dict_insert(dict, "from",
        bencode_new_string((const char *)d->identity_pk, 32));

    bencode_t *list = bencode_new_list();
    if (!list) { bencode_free(dict); return; }

    for (int i = 0; i < MAX_DOWNLOADS; i++) {
        p2pp_download_t *dl = &d->downloads[i];
        if (!dl->active || !dl->is_seed || !dl->pieces) continue;

        bencode_t *item = bencode_new_dict();
        if (!item) continue;
        bencode_dict_insert(item, "ih",
            bencode_new_string((const char *)dl->infohash, 20));
        bencode_dict_insert(item, "name",
            bencode_new_string(dl->name, strlen(dl->name)));
        bencode_dict_insert(item, "size",
            bencode_new_int((int64_t)dl->total_size));
        bencode_list_append(list, item);
    }

    bencode_dict_insert(dict, "list", list);

    /* Also advertise the profile torrent so contacts can fetch it. */
    if (d->profile_infohash_valid)
        bencode_dict_insert(dict, "profile",
            bencode_new_string((const char *)d->profile_infohash, 20));

    bencode_dict_insert(dict, "type", bencode_new_string("torrents", 8));

    size_t len = 0;
    char *enc = bencode_encode(dict, &len);
    bencode_free(dict);
    if (!enc) return;

    P2PP_DEBUG("announcing %d torrent(s) to contact", d->download_count);
    bt_peer_send_extended(peer, (uint8_t)peer->ut_torrents_id,
                          (const uint8_t *)enc, len);
    bencode_encode_free(enc);
}

/* Push the current seeding list to every connected contact right away
   (called when a new torrent/post is shared or a download completes). */
static void announce_seeds_now(p2pp_daemon_t *d)
{
    if (!d) return;
    for (int i = 0; i < MAX_PEERS; i++) {
        p2pp_bt_peer_t *peer = d->peers[i];
        if (peer && peer->extensions_enabled && peer->remote_pk_valid &&
            peer->ut_torrents_id > 0)
            send_torrent_announce(d, peer);
    }
}

/* Outbox: a small store-and-forward message addressed to a public key,
   used so a leecher can ask a NATed seeder to connect back to it. */
static void outbox_seen_add(p2pp_daemon_t *d, const uint8_t id[16])
{
    int slot = d->outbox_seen_count % MAX_OUTBOX_SEEN;
    memcpy(d->outbox_seen[slot].id, id, 16);
    d->outbox_seen[slot].seen = time(NULL);
    d->outbox_seen_count++;
}

static int outbox_seen_recently(p2pp_daemon_t *d, const uint8_t id[16])
{
    time_t now = time(NULL);
    for (int i = 0; i < MAX_OUTBOX_SEEN; i++) {
        if (d->outbox_seen[i].seen == 0) continue;
        if (now - d->outbox_seen[i].seen > 300) continue;
        if (memcmp(d->outbox_seen[i].id, id, 16) == 0)
            return 1;
    }
    return 0;
}

/* Build and send an outbox message.  from_pk/addrs are the original
   sender's, preserved when a node forwards someone else's request. */
static void outbox_transmit(p2pp_daemon_t *d, const uint8_t to_pk[32],
                            const uint8_t from_pk[32],
                            const uint8_t *ih,
                            const char *text, int text_len,
                            const char *addrs,
                            const uint8_t id[16], int ttl, int skip_fd)
{
    bencode_t *dict = bencode_new_dict();
    if (!dict) return;
    bencode_dict_insert(dict, "from",
        bencode_new_string((const char *)from_pk, 32));
    bencode_dict_insert(dict, "to",
        bencode_new_string((const char *)to_pk, 32));
    bencode_dict_insert(dict, "id", bencode_new_string((const char *)id, 16));
    bencode_dict_insert(dict, "ttl", bencode_new_int(ttl));
    if (ih) {
        bencode_dict_insert(dict, "ih", bencode_new_string((const char *)ih, 20));
        bencode_dict_insert(dict, "type", bencode_new_string("req", 3));
        if (addrs && addrs[0])
            bencode_dict_insert(dict, "addrs",
                                bencode_new_string(addrs, strlen(addrs)));
    } else {
        bencode_dict_insert(dict, "text",
                            bencode_new_string(text, (size_t)text_len));
        bencode_dict_insert(dict, "type", bencode_new_string("msg", 3));
    }

    size_t len = 0;
    char *enc = bencode_encode(dict, &len);
    bencode_free(dict);
    if (!enc) return;

    int fanout = 0;
    for (int i = 0; i < MAX_PEERS && fanout < P2PP_OUTBOX_FANOUT_MAX; i++) {
        p2pp_bt_peer_t *peer = d->peers[i];
        if (!peer || peer->fd == skip_fd) continue;
        if (!peer->extensions_enabled || peer->ut_outbox_id <= 0) continue;
        if (bt_peer_send_extended(peer, (uint8_t)peer->ut_outbox_id,
                                  (const uint8_t *)enc, len) == 0)
            fanout++;
    }
    bencode_encode_free(enc);
}

/* Ask the seeder of a torrent to connect back to us. */
static void outbox_request_torrent(p2pp_daemon_t *d, p2pp_download_t *dl)
{
    if (!dl || !dl->request_pk_valid) return;
    uint8_t id[16];
    randombytes_buf(id, sizeof(id));
    char addrs[512];
    build_local_addrs(d, addrs, sizeof(addrs));
    P2PP_INFO("outbox: requesting %02x%02x... from %02x%02x",
              dl->infohash[0], dl->infohash[1],
              dl->request_pk[0], dl->request_pk[1]);
    outbox_transmit(d, dl->request_pk, d->identity_pk, dl->infohash,
                    NULL, 0, addrs, id, 4, -1);
    dl->last_request_sent = time(NULL);
}

/* Deliver a chat message to a peer we are not directly connected to. */
static void outbox_send_message(p2pp_daemon_t *d, const uint8_t to_pk[32],
                                const uint8_t mid[16],
                                const char *text, size_t text_len)
{
    outbox_transmit(d, to_pk, d->identity_pk, NULL,
                    text, (int)text_len, NULL, mid, 4, -1);
}

static int outbox_payload_has_signed_envelope(const char *text, int text_len)
{
    static const char needle[] = "\"peeria_envelope\"";
    const size_t nlen = sizeof(needle) - 1;
    if (!text || text_len <= 0 || (size_t)text_len < nlen)
        return 0;
    /* Signed envelopes are JSON objects; require the same shape the desktop
       and Node parsers treat as an envelope so plain spoofed text that merely
       mentions the marker cannot bypass this gate. */
    int start = 0;
    while (start < text_len &&
           (text[start] == ' ' || text[start] == '\t' ||
            text[start] == '\r' || text[start] == '\n'))
        start++;
    if (start >= text_len || text[start] != '{')
        return 0;
    for (int i = start; i + (int)nlen <= text_len; ++i) {
        if (memcmp(text + i, needle, nlen) == 0)
            return 1;
    }
    return 0;
}

/* Handle an outbox message: deliver it, or forward it towards the peer
   with the matching public key. */
static void handle_outbox(p2pp_daemon_t *d, int from_fd,
                          const uint8_t *buf, size_t len)
{
    size_t consumed = 0;
    bencode_t *b = bencode_decode((const char *)buf, len, &consumed);
    if (!b || b->type != BENCODE_DICT) { if (b) bencode_free(b); return; }

    const bencode_t *from_b = bencode_dict_get(b, "from");
    const bencode_t *to_b = bencode_dict_get(b, "to");
    const bencode_t *type_b = bencode_dict_get(b, "type");
    const bencode_t *ih_b = bencode_dict_get(b, "ih");
    const bencode_t *id_b = bencode_dict_get(b, "id");
    const bencode_t *ttl_b = bencode_dict_get(b, "ttl");
    const bencode_t *addrs_b = bencode_dict_get(b, "addrs");
    const bencode_t *text_b = bencode_dict_get(b, "text");

    if (!to_b || to_b->type != BENCODE_STRING || to_b->u.string.len != 32 ||
        !from_b || from_b->type != BENCODE_STRING ||
        from_b->u.string.len != 32) {
        bencode_free(b);
        return;
    }

    uint8_t to_pk[32], from_pk[32], id[16];
    memcpy(to_pk, to_b->u.string.data, 32);
    memcpy(from_pk, from_b->u.string.data, 32);
    if (id_b && id_b->type == BENCODE_STRING && id_b->u.string.len == 16)
        memcpy(id, id_b->u.string.data, 16);
    else
        randombytes_buf(id, sizeof(id));

    int ttl = (ttl_b && ttl_b->type == BENCODE_INT) ?
        (int)ttl_b->u.integer : 0;
    if (ttl < 0 || ttl > 4)
        ttl = 0;
    int is_req = type_b && type_b->type == BENCODE_STRING &&
        type_b->u.string.len == 3 &&
        memcmp(type_b->u.string.data, "req", 3) == 0;
    int is_msg = type_b && type_b->type == BENCODE_STRING &&
        type_b->u.string.len == 3 &&
        memcmp(type_b->u.string.data, "msg", 3) == 0;

    uint8_t ih[20];
    int have_ih = is_req && ih_b && ih_b->type == BENCODE_STRING &&
        ih_b->u.string.len == 20;
    if (have_ih)
        memcpy(ih, ih_b->u.string.data, 20);

    const char *text = NULL;
    int text_len = 0;
    if (is_msg && text_b && text_b->type == BENCODE_STRING) {
        text = (const char *)text_b->u.string.data;
        text_len = (int)text_b->u.string.len;
    }

    int for_us = memcmp(to_pk, d->identity_pk, 32) == 0 ||
                 memcmp(to_pk, d->device_pk, 32) == 0;

    if (!for_us) {
        /* Never amplify unsigned or oversized payloads: forwarding is a
           store-and-forward convenience for signed chat envelopes only. */
        if (!is_req) {
            if (!is_msg || !text || text_len <= 0 ||
                text_len > P2PP_OUTBOX_TEXT_MAX ||
                !outbox_payload_has_signed_envelope(text, text_len)) {
                bencode_free(b);
                return;
            }
        } else if (!have_ih) {
            bencode_free(b);
            return;
        }
        if (outbox_seen_recently(d, id)) {
            bencode_free(b);
            return;
        }
        outbox_seen_add(d, id);
        if (ttl > 0) {
            time_t now = time(NULL);
            if (now != d->outbox_forward_window) {
                d->outbox_forward_window = now;
                d->outbox_forward_count = 0;
            }
            if (d->outbox_forward_count >= P2PP_OUTBOX_FORWARD_RATE_PER_S) {
                bencode_free(b);
                return;
            }
            d->outbox_forward_count++;
            char addrs[512] = {0};
            if (have_ih && addrs_b && addrs_b->type == BENCODE_STRING &&
                addrs_b->u.string.len < sizeof(addrs)) {
                memcpy(addrs, addrs_b->u.string.data, addrs_b->u.string.len);
                addrs[addrs_b->u.string.len] = '\0';
            }
            P2PP_DEBUG("outbox: forwarding towards %02x%02x",
                       to_pk[0], to_pk[1]);
            outbox_transmit(d, to_pk, from_pk,
                            have_ih ? ih : NULL,
                            text, text_len,
                            addrs[0] ? addrs : NULL,
                            id, ttl - 1, from_fd);
        }
        bencode_free(b);
        return;
    }

    /* Addressed to us. */
    if (have_ih) {
        int dl = find_download(d, ih);
        if (dl >= 0 && d->downloads[dl].is_seed && d->downloads[dl].pieces) {
            char addrs[512] = {0};
            if (addrs_b && addrs_b->type == BENCODE_STRING &&
                addrs_b->u.string.len < sizeof(addrs)) {
                memcpy(addrs, addrs_b->u.string.data, addrs_b->u.string.len);
                addrs[addrs_b->u.string.len] = '\0';
            }
            P2PP_INFO("outbox: request for %02x%02x..., connecting back",
                      ih[0], ih[1]);
            char *saveptr = NULL;
            int tried = 0;
            for (char *tok = strtok_r(addrs, ",", &saveptr); tok && tried < 4;
                 tok = strtok_r(NULL, ",", &saveptr)) {
                char host[128];
                uint16_t port = 0;
                if (p2pp_parse_host_port(tok, host, sizeof(host), &port) == 0) {
                    daemon_connect_host(d, host, port, ih);
                    tried++;
                }
            }
        }
    } else if (text && text_len > 0) {
        if (text_len > P2PP_OUTBOX_TEXT_MAX ||
            !outbox_payload_has_signed_envelope(text, text_len)) {
            P2PP_WARN("dropping unsigned/oversized outbox message claiming sender %02x%02x",
                      from_pk[0], from_pk[1]);
            bencode_free(b);
            return;
        }
        if (!outbox_seen_recently(d, id)) {
            outbox_seen_add(d, id);
            p2pp_event_t ev = {0};
            ev.type = P2PP_EVENT_MESSAGE_RECEIVED;
            memcpy(ev.u.message.sender_pk, from_pk, 32);
            ev.u.message.msg = text;
            ev.u.message.msg_len = (size_t)text_len;
            emit_event(d, &ev);
            P2PP_INFO("received chat message (%d bytes, via outbox)", text_len);
        }
    }
    bencode_free(b);
}

/* Remember a torrent announced by a contact and notify listeners. */
static void remember_announced(p2pp_daemon_t *d, const uint8_t pk[32],
                               const uint8_t ih[20], const char *name,
                               uint64_t size)
{
    for (int i = 0; i < d->announced_count; i++) {
        p2pp_announced_rec_t *r = &d->announced[i];
        if (memcmp(r->contact_pk, pk, 32) == 0 &&
            memcmp(r->infohash, ih, 20) == 0) {
            snprintf(r->name, sizeof(r->name), "%s", name);
            r->size = size;
            r->last_seen = time(NULL);
            goto emit;
        }
    }

    if (d->announced_count >= MAX_ANNOUNCED) {
        /* Replace the oldest entry. */
        int oldest = 0;
        for (int i = 1; i < d->announced_count; i++)
            if (d->announced[i].last_seen < d->announced[oldest].last_seen)
                oldest = i;
        p2pp_announced_rec_t *r = &d->announced[oldest];
        memset(r, 0, sizeof(*r));
        memcpy(r->contact_pk, pk, 32);
        memcpy(r->infohash, ih, 20);
        snprintf(r->name, sizeof(r->name), "%s", name);
        r->size = size;
        r->last_seen = time(NULL);
        goto emit;
    }

    {
        p2pp_announced_rec_t *r = &d->announced[d->announced_count++];
        memset(r, 0, sizeof(*r));
        memcpy(r->contact_pk, pk, 32);
        memcpy(r->infohash, ih, 20);
        snprintf(r->name, sizeof(r->name), "%s", name);
        r->size = size;
        r->last_seen = time(NULL);
    }

emit:
    {
        p2pp_event_t ev = {0};
        ev.type = P2PP_EVENT_TORRENT_ANNOUNCED;
        memcpy(ev.u.announced.sender_pk, pk, 32);
        memcpy(ev.u.announced.infohash, ih, 20);
        snprintf(ev.u.announced.name, sizeof(ev.u.announced.name), "%s", name);
        ev.u.announced.size = size;
        emit_event(d, &ev);
        P2PP_INFO("contact announced torrent: %s (%02x%02x...)",
                  name[0] ? name : "?", ih[0], ih[1]);

        /* If we are already downloading this torrent, connect now. */
        int dl = find_download(d, ih);
        if (dl >= 0 && !d->downloads[dl].is_seed)
            connect_announcers_for(d, ih);

        /* Auto-download everything this contact shares, if enabled. */
        int auto_dl = 0;
        if (d->store &&
            p2pp_store_get_contact_auto_download(d->store, pk, &auto_dl) == 0 &&
            auto_dl && dl < 0) {
            P2PP_INFO("auto-downloading torrent from contact: %s",
                      name[0] ? name : "?");
            start_infohash_download(d, ih, name, pk);
        }
    }
}

/* ---------------- BEP-55 holepunch extension ---------------- */

static void daemon_send_holepunch_msg(p2pp_daemon_t *d, p2pp_bt_peer_t *peer,
                                      uint8_t msg_type, const uint8_t *ip,
                                      int ip_len, uint16_t port,
                                      uint32_t err_code)
{
    (void)d;
    if (!peer || peer->ut_holepunch_id <= 0 ||
        (ip_len != 4 && ip_len != 16))
        return;
    uint8_t payload[2 + 16 + 2 + 4];
    size_t n = 0;
    payload[n++] = msg_type;
    payload[n++] = ip_len == 4 ? 0 : 1;
    memcpy(payload + n, ip, (size_t)ip_len);
    n += (size_t)ip_len;
    payload[n++] = (uint8_t)((port >> 8) & 0xff);
    payload[n++] = (uint8_t)(port & 0xff);
    payload[n++] = (uint8_t)((err_code >> 24) & 0xff);
    payload[n++] = (uint8_t)((err_code >> 16) & 0xff);
    payload[n++] = (uint8_t)((err_code >> 8) & 0xff);
    payload[n++] = (uint8_t)(err_code & 0xff);
    bt_peer_send_extended(peer, (uint8_t)peer->ut_holepunch_id, payload, n);
}

static int daemon_peer_matches_endpoint(const p2pp_bt_peer_t *peer,
                                        const uint8_t *ip, int ip_len,
                                        uint16_t port)
{
    if (!peer || !ip || peer->remote_ip_len != ip_len ||
        memcmp(peer->remote_ip, ip, (size_t)ip_len) != 0)
        return 0;
    int tport = peer->remote_listen_port > 0 ? peer->remote_listen_port
                                             : (int)peer->remote_port;
    return tport == (int)port;
}

static int daemon_local_endpoint_matches(const p2pp_daemon_t *d,
                                         const uint8_t *ip, int ip_len,
                                         uint16_t port)
{
    if (!d || !ip || port != (uint16_t)d->config.listen_port)
        return 0;
    struct ifaddrs *ifaddr = NULL;
    if (getifaddrs(&ifaddr) != 0)
        return 0;
    int match = 0;
    for (struct ifaddrs *ifa = ifaddr; ifa; ifa = ifa->ifa_next) {
        if (!ifa->ifa_addr)
            continue;
        if (ip_len == 4 && ifa->ifa_addr->sa_family == AF_INET) {
            const struct sockaddr_in *sa =
                (const struct sockaddr_in *)ifa->ifa_addr;
            if (memcmp(&sa->sin_addr, ip, 4) == 0) { match = 1; break; }
        } else if (ip_len == 16 && ifa->ifa_addr->sa_family == AF_INET6) {
            const struct sockaddr_in6 *sa6 =
                (const struct sockaddr_in6 *)ifa->ifa_addr;
            if (memcmp(&sa6->sin6_addr, ip, 16) == 0) { match = 1; break; }
        }
    }
    freeifaddrs(ifaddr);
    return match;
}

static void daemon_handle_holepunch(p2pp_daemon_t *d, p2pp_bt_peer_t *peer,
                                    const uint8_t *buf, size_t len)
{
    if (!d || !peer || !buf || len < 12)
        return;
    /* BEP-55: ignore messages from peers that did not advertise support. */
    if (peer->ut_holepunch_id <= 0)
        return;
    time_t now = time(NULL);
    if (now != d->holepunch_rate_window) {
        d->holepunch_rate_window = now;
        d->holepunch_rate_count = 0;
    }
    if (++d->holepunch_rate_count > 100)
        return;
    uint8_t msg_type = buf[0];
    uint8_t addr_type = buf[1];
    int ip_len = addr_type == 0 ? 4 : (addr_type == 1 ? 16 : -1);
    if (ip_len < 0)
        return;
    const size_t need = 2 + (size_t)ip_len + 2 + 4;
    if (len < need)
        return;
    const uint8_t *ip = buf + 2;
    uint16_t port = (uint16_t)((buf[2 + ip_len] << 8) |
                               buf[2 + ip_len + 1]);
    uint32_t err_code = ((uint32_t)buf[2 + ip_len + 2] << 24) |
                        ((uint32_t)buf[2 + ip_len + 3] << 16) |
                        ((uint32_t)buf[2 + ip_len + 4] << 8) |
                        (uint32_t)buf[2 + ip_len + 5];

    if (msg_type == 0x00) { /* rendezvous */
        d->net_holepunch_rendezvous++;
        if (daemon_local_endpoint_matches(d, ip, ip_len, port)) {
            d->net_holepunch_errors++;
            daemon_send_holepunch_msg(d, peer, 0x02, ip, ip_len, port, 4);
            return;
        }
        p2pp_bt_peer_t *target = NULL;
        for (int i = 0; i < MAX_PEERS; i++) {
            p2pp_bt_peer_t *other = d->peers[i];
            if (!other || other == peer)
                continue;
            if (daemon_peer_matches_endpoint(other, ip, ip_len, port)) {
                target = other;
                break;
            }
        }
        if (!target) {
            d->net_holepunch_errors++;
            daemon_send_holepunch_msg(d, peer, 0x02, ip, ip_len, port, 2);
            return;
        }
        if (target->ut_holepunch_id <= 0) {
            d->net_holepunch_errors++;
            daemon_send_holepunch_msg(d, peer, 0x02, ip, ip_len, port, 3);
            return;
        }
        uint16_t sender_port =
            (uint16_t)(peer->remote_listen_port > 0
                           ? peer->remote_listen_port : peer->remote_port);
        if (peer->remote_ip_len != 4 && peer->remote_ip_len != 16)
            return;
        if (sender_port == 0) {
            d->net_holepunch_errors++;
            daemon_send_holepunch_msg(d, peer, 0x02, ip, ip_len, port, 1);
            return;
        }
        char target_ip[INET6_ADDRSTRLEN] = {0};
        char sender_ip[INET6_ADDRSTRLEN] = {0};
        p2pp_format_ip(ip, ip_len, target_ip, sizeof(target_ip));
        p2pp_format_ip(peer->remote_ip, peer->remote_ip_len,
                       sender_ip, sizeof(sender_ip));
        P2PP_INFO("holepunch rendezvous %s:%u -> %s:%u",
                  sender_ip, (unsigned)sender_port, target_ip, (unsigned)port);
        daemon_send_holepunch_msg(d, peer, 0x01, ip, ip_len, port, 0);
        daemon_send_holepunch_msg(d, target, 0x01, peer->remote_ip,
                                  peer->remote_ip_len, sender_port, 0);
        return;
    }
    if (msg_type == 0x01) { /* connect */
        if (daemon_local_endpoint_matches(d, ip, ip_len, port))
            return;
        for (int i = 0; i < MAX_PEERS; i++) {
            p2pp_bt_peer_t *other = d->peers[i];
            if (other && other != peer &&
                daemon_peer_matches_endpoint(other, ip, ip_len, port))
                return;
        }
        if (!d->utp_ctx)
            return;
        if (daemon_utp_start_connect(d, ip, ip_len, port,
                                     peer->infohash) == 0) {
            d->net_holepunch_connects++;
            char ipstr[INET6_ADDRSTRLEN];
            if (p2pp_format_ip(ip, ip_len, ipstr, sizeof(ipstr)) == 0)
                P2PP_INFO("holepunch connect to %s:%u", ipstr,
                          (unsigned)port);
        } else {
            d->net_holepunch_errors++;
        }
        return;
    }
    if (msg_type == 0x02) { /* error */
        d->net_holepunch_errors++;
        char ipstr[INET6_ADDRSTRLEN] = {0};
        p2pp_format_ip(ip, ip_len, ipstr, sizeof(ipstr));
        P2PP_WARN("holepunch rendezvous error %u for %s:%u",
                  (unsigned)err_code, ipstr, (unsigned)port);
    }
}

/* Extension message callback for metadata exchange and chat */
static void on_peer_ext_msg(int fd, uint8_t ext_id, const uint8_t *ext_buf,
                            size_t ext_len, void *userdata)
{
    p2pp_daemon_t *d = userdata;

    /* Find peer by fd */
    p2pp_bt_peer_t *peer = NULL;
    for (int i = 0; i < MAX_PEERS; i++) {
        if (d->peers[i] && d->peers[i]->fd == fd) {
            peer = d->peers[i];
            break;
        }
    }
    if (!peer) return;

    time_t rate_now = time(NULL);
    if (rate_now != peer->ext_rate_window) {
        peer->ext_rate_window = rate_now;
        peer->ext_rate_count = 0;
    }
    if (++peer->ext_rate_count > P2PP_EXT_MSG_RATE_PER_S)
        return;

    /* Handle chat messages (ext_id == P2PP_CHAT_EXT_ID) */
    if (ext_id == P2PP_CHAT_EXT_ID) {
        if (!peer->remote_pk_valid) return;
        size_t consumed = 0;
        bencode_t *b = bencode_decode((const char *)ext_buf, ext_len, &consumed);
        if (b && b->type == BENCODE_DICT) {
            const bencode_t *type_b = bencode_dict_get(b, "type");
            if (type_b && type_b->type == BENCODE_STRING &&
                type_b->u.string.len == 3 &&
                memcmp(type_b->u.string.data, "msg", 3) == 0) {
                const bencode_t *from_b = bencode_dict_get(b, "from");
                const bencode_t *text_b = bencode_dict_get(b, "text");
                if (from_b && from_b->type == BENCODE_STRING &&
                    from_b->u.string.len == 32 &&
                    memcmp(from_b->u.string.data, peer->remote_pk, 32) == 0 &&
                    text_b && text_b->type == BENCODE_STRING) {

                    const bencode_t *mid_b = bencode_dict_get(b, "mid");
                    if (mid_b && mid_b->type == BENCODE_STRING &&
                        mid_b->u.string.len == 16) {
                        if (outbox_seen_recently(d, mid_b->u.string.data)) {
                            bencode_free(b);
                            return;
                        }
                        outbox_seen_add(d, mid_b->u.string.data);
                    }

                    p2pp_event_t ev = {0};
                    ev.type = P2PP_EVENT_MESSAGE_RECEIVED;
                    memcpy(ev.u.message.sender_pk, from_b->u.string.data, 32);
                    ev.u.message.msg = text_b->u.string.data;
                    ev.u.message.msg_len = text_b->u.string.len;
                    emit_event(d, &ev);

                    P2PP_INFO("received chat message (%zu bytes)", text_b->u.string.len);
                }
            }
        }
        if (b) bencode_free(b);
        return;
    }

    /* Handle torrent announcements from contacts */
    if (ext_id == P2PP_TORRENT_EXT_ID) {
        if (!peer->remote_pk_valid) return;

        size_t consumed = 0;
        bencode_t *b = bencode_decode((const char *)ext_buf, ext_len, &consumed);
        if (b && b->type == BENCODE_DICT) {
            const bencode_t *from_b = bencode_dict_get(b, "from");
            const bencode_t *list_b = bencode_dict_get(b, "list");
            if (from_b && from_b->type == BENCODE_STRING &&
                from_b->u.string.len == 32 &&
                memcmp(from_b->u.string.data, peer->remote_pk, 32) == 0 &&
                list_b && list_b->type == BENCODE_LIST) {
                for (size_t i = 0; i < list_b->u.list.count; i++) {
                    const bencode_t *item = list_b->u.list.items[i];
                    if (!item || item->type != BENCODE_DICT) continue;
                    const bencode_t *ih = bencode_dict_get(item, "ih");
                    const bencode_t *nm = bencode_dict_get(item, "name");
                    const bencode_t *sz = bencode_dict_get(item, "size");
                    if (!ih || ih->type != BENCODE_STRING ||
                        ih->u.string.len != 20)
                        continue;
                    char name[256] = {0};
                    if (nm && nm->type == BENCODE_STRING) {
                        size_t n = nm->u.string.len;
                        if (n > sizeof(name) - 1) n = sizeof(name) - 1;
                        memcpy(name, nm->u.string.data, n);
                        name[n] = '\0';
                    }
                    uint64_t size = 0;
                    if (sz && sz->type == BENCODE_INT && sz->u.integer > 0)
                        size = (uint64_t)sz->u.integer;
                    remember_announced(d, peer->remote_pk,
                                       (const uint8_t *)ih->u.string.data,
                                       name, size);
                }

                /* Fetch the contact's profile automatically. */
                const bencode_t *prof = bencode_dict_get(b, "profile");
                if (prof && prof->type == BENCODE_STRING &&
                    prof->u.string.len == 20)
                    maybe_download_contact_profile(d, peer->remote_pk,
                        (const uint8_t *)prof->u.string.data);
            }
        }
        if (b) bencode_free(b);
        return;
    }

    /* Handle outbox (store-and-forward) messages */
    if (ext_id == P2PP_OUTBOX_EXT_ID) {
        handle_outbox(d, fd, ext_buf, ext_len);
        return;
    }

    /* Handle catalog sync frames (opaque to core; app layer verifies and
       persists signed feed segments/collection manifests). */
    if (ext_id == P2PP_CATALOG_EXT_ID) {
        if (!peer->remote_pk_valid) return;
        p2pp_event_t ev = {0};
        ev.type = P2PP_EVENT_CATALOG_MESSAGE;
        memcpy(ev.u.catalog.sender_pk, peer->remote_pk, 32);
        ev.u.catalog.data = (const char *)ext_buf;
        ev.u.catalog.len = ext_len;
        emit_event(d, &ev);
        return;
    }

    /* Content block-exchange frames are likewise handled by the app layer. */
    if (ext_id == P2PP_CONTENT_EXT_ID) {
        if (!peer->remote_pk_valid) return;
        p2pp_event_t ev = {0};
        ev.type = P2PP_EVENT_CONTENT_MESSAGE;
        memcpy(ev.u.content.sender_pk, peer->remote_pk, 32);
        ev.u.content.data = (const char *)ext_buf;
        ev.u.content.len = ext_len;
        emit_event(d, &ev);
        return;
    }

    /* BEP-55 holepunch extension (rendezvous/connect/error). */
    if (ext_id == P2PP_HOLEPUNCH_EXT_ID) {
        if (!d->utp_ctx) return;
        daemon_handle_holepunch(d, peer, ext_buf, ext_len);
        return;
    }

    /* Handle metadata messages (ext_id matches peer's ut_metadata) */
    int dl = find_download(d, peer->infohash);
    if (dl < 0) return;
    p2pp_download_t *download = &d->downloads[dl];

    /* Serving metadata to remote peers (we're seeding, they want the info dict) */
    if (download->is_seed && download->info_dict && download->info_dict_len > 0 &&
        peer->ut_metadata_id > 0 && ext_id == (uint8_t)peer->ut_metadata_id) {

        /* Parse the metadata request: d8:msg_typei0e5:piecei<index>ee */
        size_t consumed = 0;
        bencode_t *b = bencode_decode((const char *)ext_buf, ext_len, &consumed);
        if (!b || b->type != BENCODE_DICT) { if (b) bencode_free(b); return; }

        const bencode_t *msg_type_b = bencode_dict_get(b, "msg_type");
        const bencode_t *piece_b = bencode_dict_get(b, "piece");
        if (!msg_type_b || msg_type_b->type != BENCODE_INT ||
            !piece_b || piece_b->type != BENCODE_INT) {
            bencode_free(b);
            return;
        }

        int msg_type = (int)msg_type_b->u.integer;
        int piece_idx = (int)piece_b->u.integer;
        bencode_free(b);

        if (msg_type != 0) return; /* 0 = request */

        /* BEP-9: metadata pieces are 16KB */
        size_t piece_size = 16384;
        size_t total = download->info_dict_len;
        size_t offset = (size_t)piece_idx * piece_size;

        if (offset >= total) {
            P2PP_WARN("metadata request for out-of-range piece %d (total %zu)",
                      piece_idx, total);
            return;
        }

        size_t len = total - offset;
        if (len > piece_size) len = piece_size;

        /* BEP-9: dict followed by the raw metadata piece. */
        bencode_t *resp = bencode_new_dict();
        bencode_dict_insert(resp, "msg_type", bencode_new_int(1));
        bencode_dict_insert(resp, "piece", bencode_new_int(piece_idx));
        bencode_dict_insert(resp, "total_size", bencode_new_int((int64_t)total));

        size_t resp_dict_len = 0;
        char *resp_encoded = bencode_encode(resp, &resp_dict_len);
        bencode_free(resp);

        if (resp_encoded) {
            uint8_t *out = malloc(resp_dict_len + len);
            if (out) {
                memcpy(out, resp_encoded, resp_dict_len);
                memcpy(out + resp_dict_len, download->info_dict + offset, len);
                bt_peer_send_extended(peer, peer->ut_metadata_id,
                                      out, resp_dict_len + len);
                free(out);
            }
            bencode_encode_free(resp_encoded);
        }

        P2PP_DEBUG("served metadata piece %d (%zu bytes, total %zu)",
                    piece_idx, len, total);
        return;
    }

    if (!download->meta_fetch) return;

    if (peer->ut_metadata_id > 0 && ext_id == (uint8_t)peer->ut_metadata_id) {
        p2pp_meta_fetch_handle_data(download->meta_fetch, ext_buf, ext_len);

        if (download->meta_fetch->state == META_STATE_COMPLETE) {
            /* Metadata fully received, verify infohash */
            uint8_t computed_ih[20];
            if (p2pp_meta_fetch_verify(download->meta_fetch, computed_ih) == 0) {
                P2PP_INFO("metadata verified for %02x%02x...",
                          computed_ih[0], computed_ih[1]);

                /* Parse the torrent info from metadata */
                size_t meta_len = download->meta_fetch->metadata_received;
                const uint8_t *meta_data = download->meta_fetch->metadata;

                p2pp_torrent_t *t = bt_torrent_parse_info(meta_data, meta_len);
                if (t) {
                    if (!download->profile_download)
                        strncpy(download->name, t->name ? t->name : "",
                                sizeof(download->name) - 1);
                    download->total_size = t->total_size;

                    uint32_t ps = t->piece_size > 0 ? t->piece_size : P2PP_PIECE_SIZE;
                    download->num_pieces = t->total_size > 0 ?
                        (uint32_t)((t->total_size + ps - 1) / ps) : 0;

                    download->info = bt_pieces_info_create(ps, t->total_size,
                        (const uint8_t *)t->pieces, download->num_pieces);

                    download->pieces = bt_piece_state_create(download->num_pieces);
                    strncpy(download->data_dir, d->config.data_dir,
                            sizeof(download->data_dir) - 1);
                    if (download->profile_download &&
                        download->contact_pk_valid) {
                        char phex[65];
                        for (int i = 0; i < 32; i++)
                            snprintf(phex + i * 2, 3, "%02x",
                                     download->contact_pk[i]);
                        char pdir[600];
                        snprintf(pdir, sizeof(pdir), "%s/profiles",
                                 d->config.data_dir);
                        mkdir(pdir, 0755);
                        snprintf(download->filepath,
                                 sizeof(download->filepath),
                                 "%s/profiles/%s.profile",
                                 d->config.data_dir, phex);
                    } else {
                        snprintf(download->filepath,
                                 sizeof(download->filepath),
                                 "%s/%s", d->config.data_dir,
                                 download->name);
                    }

                    /* Keep the info dict so progress can be persisted
                       and the download resumed after a restart. */
                    if (!download->info_dict) {
                        download->info_dict = malloc(meta_len);
                        if (download->info_dict) {
                            memcpy(download->info_dict, meta_data, meta_len);
                            download->info_dict_len = meta_len;
                        }
                    }

                    P2PP_INFO("metadata parsed: %s (%"PRIu64" bytes, %u pieces)",
                              download->name, (uint64_t)t->total_size,
                              download->num_pieces);

                    /* Start requesting from every connected peer for
                       this torrent (including one that connected to us). */
                    kick_download_peers(d, download->infohash);

                    bt_torrent_destroy(t);
                } else {
                    P2PP_ERROR("failed to parse torrent info from metadata");
                }
            } else {
                P2PP_WARN("metadata infohash mismatch");
            }
        } else if (download->meta_fetch->state == META_STATE_FETCHING) {
            /* Still receiving metadata, request the next missing piece */
            uint32_t np = download->meta_fetch->num_pieces;
            for (uint32_t p = 0; p < np; p++) {
                size_t byte = p / 8;
                int bit = 7 - (p % 8);
                if (download->meta_fetch->have_pieces[byte] & (1 << bit))
                    continue;
                uint8_t req_buf[256];
                size_t req_len = 0;
                p2pp_ut_metadata_encode_request(req_buf, sizeof(req_buf),
                                                p, &req_len);
                bt_peer_send_extended(peer, peer->ut_metadata_id,
                                      req_buf + 6, req_len - 6);
                break;
            }
        }
    }
}

/* Try to initiate metadata fetch for a peer that just completed handshake */
static void try_metadata_fetch(p2pp_daemon_t *d, p2pp_bt_peer_t *peer)
{
    int dl = find_download(d, peer->infohash);
    if (dl < 0) return;
    p2pp_download_t *download = &d->downloads[dl];

    /* Only fetch if we don't have pieces yet (magnet-only download) */
    if (download->pieces) return;
    if (download->meta_fetch &&
        download->meta_fetch->state != META_STATE_IDLE) {
        /* Retry if a previous fetch stalled (e.g. the seeder could not
           serve metadata at the time). */
        if (download->meta_fetch->state == META_STATE_FETCHING &&
            time(NULL) - download->meta_fetch->started_at >
                P2PP_META_TIMEOUT_S) {
            download->meta_fetch->state = META_STATE_IDLE;
            download->meta_fetch->started_at = time(NULL);
        } else {
            return;
        }
    }

    /* Only proceed if peer supports extensions (BEP-10: reserved[5] & 0x10) */
    if (!(peer->reserved[5] & 0x10)) {
        P2PP_DEBUG("peer does not support extensions, cannot fetch metadata");
        return;
    }

    /* Create metadata fetch if needed */
    if (!download->meta_fetch) {
        download->meta_fetch = p2pp_meta_fetch_create(peer->infohash);
    }

    /* Set up extension callback */
    bt_peer_set_ext_callback(peer, on_peer_ext_msg, d);

    P2PP_INFO("metadata fetch prepared for peer");
}

/* Try to send metadata request once peer's ext handshake has been received */
static void try_send_metadata_request(p2pp_daemon_t *d, p2pp_bt_peer_t *peer)
{
    int dl = find_download(d, peer->infohash);
    if (dl < 0) return;
    p2pp_download_t *download = &d->downloads[dl];

    if (!download->meta_fetch) return;
    if (download->meta_fetch->state != META_STATE_IDLE) return;
    if (!peer->ut_metadata_id) return;

    download->meta_fetch->state = META_STATE_FETCHING;

    /* Request piece 0 of metadata */
    uint8_t req_buf[256];
    size_t req_len = 0;
    p2pp_ut_metadata_encode_request(req_buf, sizeof(req_buf), 0, &req_len);
    bt_peer_send_extended(peer, peer->ut_metadata_id,
                          req_buf + 6, req_len - 6);

    P2PP_INFO("requesting metadata piece 0 (ut_metadata_id=%d)", peer->ut_metadata_id);
}

/* Peer data ready */
static void on_peer_data(int fd, uint32_t events, void *userdata)
{
    p2pp_daemon_t *d = userdata;

    for (int i = 0; i < MAX_PEERS; i++) {
        p2pp_bt_peer_t *peer = d->peers[i];
        if (!peer || peer->fd != fd) continue;

        /* Flush pending send data when socket is writable */
        if (events & P2PP_EV_WRITE) {
            bt_peer_flush(peer);
            if (peer->send_len == 0)
                p2pp_event_loop_mod(d->loop, fd, P2PP_EV_READ);
        }

        /* Reap peers whose connection failed or hung up with no data to
           read (e.g. an unreachable advertised address). */
        if ((events & (0x8 | 0x10)) && !(events & P2PP_EV_READ)) {
            p2pp_event_t ev = {0};
            ev.type = P2PP_EVENT_PEER_DISCONNECTED;
            memcpy(ev.u.peer.peer_id, peer->peer_id, 20);
            emit_event(d, &ev);
            int dl = find_download(d, peer->infohash);
            if (dl >= 0 && d->downloads[dl].connected_peers > 0)
                d->downloads[dl].connected_peers--;
            daemon_destroy_peer(d, peer);
            d->peers[i] = NULL;
            d->peer_count--;
            p2pp_event_loop_del(d->loop, fd);
            continue;
        }

        if (!(events & P2PP_EV_READ)) break;

        int prev_state = peer->state;
        int had_remote_pk = peer->remote_pk_valid;
        int ret = bt_peer_handle_data(peer);
        if (ret >= 0 && peer->remote_pk_valid)
            peer_endpoint_record(d, peer);
        if (ret >= 0 && !had_remote_pk && peer->remote_pk_valid) {
            p2pp_event_t cev = {0};
            cev.type = P2PP_EVENT_CONTACT_ONLINE;
            memcpy(cev.u.contact.pk, peer->remote_pk, 32);
            if (peer->remote_device_pk_valid) {
                memcpy(cev.u.contact.device_pk, peer->remote_device_pk, 32);
                cev.u.contact.has_device_pk = 1;
            }
            emit_event(d, &cev);
        }
        if (ret < 0) {
            P2PP_INFO("peer disconnected fd=%d (state=%d prev=%d)", fd, peer->state, prev_state);

            p2pp_event_t ev = {0};
            ev.type = P2PP_EVENT_PEER_DISCONNECTED;
            memcpy(ev.u.peer.peer_id, peer->peer_id, 20);
            emit_event(d, &ev);

            /* Track connected peers per torrent */
            {
                int dl = find_download(d, peer->infohash);
                if (dl >= 0 && d->downloads[dl].connected_peers > 0)
                    d->downloads[dl].connected_peers--;
            }

            daemon_destroy_peer(d, peer);
            d->peers[i] = NULL;
            d->peer_count--;
            p2pp_event_loop_del(d->loop, fd);
            continue;
    } else if (prev_state < BT_STATE_BITFIELD &&
               peer->state >= BT_STATE_BITFIELD) {
            /* Peer just sent us their handshake. */
            int dl = find_download(d, peer->infohash);

            if (peer->is_incoming) {
                /* Respond with our handshake */
                uint8_t our_peer_id[20];
                memcpy(our_peer_id, "-p2pp", 5);
                memcpy(our_peer_id + 5, d->device_pk, 15);
                bt_peer_send_handshake(peer, our_peer_id);

                /* Set up extension callback and send ext handshake first
                 * (BEP-10: ext handshake must be first after BT handshake) */
                bt_peer_set_ext_callback(peer, on_peer_ext_msg, d);
                if (peer->reserved[5] & 0x10) {
                    size_t meta_size = 0;
                    if (dl >= 0 && d->downloads[dl].is_seed &&
                        d->downloads[dl].info_dict_len > 0) {
                        meta_size = d->downloads[dl].info_dict_len;
                    }
                    bt_peer_send_ext_handshake_ex2(peer, meta_size, d->device_pk,
                                                   d->identity_pk,
                                                   d->device_cert_token,
                                                   d->root_chain_csv,
                                                   d->conn_status,
                                                   d->config.listen_port,
                                                   d->utp_ctx != NULL);
                    peer->needs_ext_hs = 0;
                    P2PP_DEBUG("sent ext handshake (peer supports extensions)");
                }

                /* Then send bitfield if we're seeding this torrent */
                if (dl >= 0 && d->downloads[dl].is_seed && d->downloads[dl].pieces) {
                    uint32_t np = d->downloads[dl].num_pieces;
                    size_t bf_len = (np + 7) / 8;
                    uint8_t *bf = calloc(1, bf_len);
                    if (bf) {
                        for (uint32_t p = 0; p < np; p++) {
                            if (bt_piece_state_has(d->downloads[dl].pieces, p))
                                bf[p / 8] |= (1 << (7 - (p % 8)));
                        }
                        bt_peer_send_bitfield(peer, bf, bf_len);
                        free(bf);
                    }
                    /* Unchoke the peer so they can request pieces */
                    bt_peer_send_choke(peer, 0);
                }

                /* If magnet-only download, prepare metadata fetch from this peer */
                if (dl >= 0 && !d->downloads[dl].pieces) {
                    try_metadata_fetch(d, peer);
                }
            } else {
                /* Outgoing peer: we already sent handshake, now send bitfield
                 * if we're seeding, plus interested and first request */
                if (dl >= 0 && d->downloads[dl].is_seed && d->downloads[dl].pieces) {
                    uint32_t np = d->downloads[dl].num_pieces;
                    size_t bf_len = (np + 7) / 8;
                    uint8_t *bf = calloc(1, bf_len);
                    if (bf) {
                        for (uint32_t p = 0; p < np; p++) {
                            if (bt_piece_state_has(d->downloads[dl].pieces, p))
                                bf[p / 8] |= (1 << (7 - (p % 8)));
                        }
                        bt_peer_send_bitfield(peer, bf, bf_len);
                        free(bf);
                    }
                    /* Unchoke the peer so they can request pieces */
                    bt_peer_send_choke(peer, 0);
                }

                if (dl >= 0 && d->downloads[dl].pieces) {
                    /* We have torrent info, request pieces directly */
                    bt_peer_send_interested(peer, 1);
                    uint32_t np = d->downloads[dl].num_pieces;
                    for (uint32_t p = 0; p < np; p++) {
                        if (!bt_piece_state_has(d->downloads[dl].pieces, p)) {
                            uint32_t piece_len = P2PP_PIECE_SIZE;
                            if ((uint64_t)p * P2PP_PIECE_SIZE +
                                P2PP_PIECE_SIZE > d->downloads[dl].total_size)
                                piece_len = (uint32_t)(d->downloads[dl].total_size -
                                                       (uint64_t)p * P2PP_PIECE_SIZE);
                            bt_peer_send_request(peer, p, 0, piece_len);
                            break;
                        }
                    }
                } else if (dl >= 0) {
                    /* Magnet-only download: need to fetch metadata first */
                    try_metadata_fetch(d, peer);
                }
            }

            p2pp_event_t ev = {0};
            ev.type = P2PP_EVENT_PEER_CONNECTED;
            memcpy(ev.u.peer.peer_id, peer->peer_id, 20);
            emit_event(d, &ev);

            /* Track connected peers per torrent */
            {
                int dl = find_download(d, peer->infohash);
                if (dl >= 0) d->downloads[dl].connected_peers++;
            }

            /* For outgoing peers, set up ext callback and send ext handshake.
             * Incoming peers handle this in their block above. */
            if (!peer->is_incoming) {
                bt_peer_set_ext_callback(peer, on_peer_ext_msg, d);
                if (peer->reserved[5] & 0x10) {
                    size_t meta_size = 0;
                    if (dl >= 0 && d->downloads[dl].is_seed &&
                        d->downloads[dl].info_dict_len > 0) {
                        meta_size = d->downloads[dl].info_dict_len;
                    }
                     bt_peer_send_ext_handshake_ex2(peer, meta_size, d->device_pk,
                                                    d->identity_pk,
                                                    d->device_cert_token,
                                                    d->root_chain_csv,
                                                    d->conn_status,
                                                    d->config.listen_port,
                                                    d->utp_ctx != NULL);
                    P2PP_DEBUG("sent ext handshake (peer supports extensions)");
                }
            } else {
                /* Incoming: callback already set in incoming block above */
                if (!(peer->reserved[5] & 0x10)) {
                    P2PP_DEBUG("peer does not support extensions, skipping ext handshake");
                }
            }
        }

        /* After ext handshake received, send queued messages */
        if (peer->extensions_enabled && peer->state >= BT_STATE_BITFIELD) {
            for (int m = 0; m < d->pending_msg_count; m++) {
                p2pp_pending_msg_t *pm = &d->pending_msgs[m];
                if (!pm->pending) continue;

                if (!peer->remote_pk_valid)
                    continue;
                if (memcmp(peer->remote_pk, pm->recipient_pk, 32) != 0)
                    continue;
                if (send_chat_message(d, peer, pm->recipient_pk,
                                      pm->msg, strlen(pm->msg),
                                      pm->mid) == 0) {
                    pm->pending = 0;
                    P2PP_INFO("delivered queued message %d", m);
                }
            }

            /* Compact the queue */
            int dst = 0;
            for (int m = 0; m < d->pending_msg_count; m++) {
                if (d->pending_msgs[m].pending) {
                    if (dst != m)
                        d->pending_msgs[dst] = d->pending_msgs[m];
                    dst++;
                }
            }
            d->pending_msg_count = dst;
        }

        /* Share our seeding list once the contact identity is known. */
        if (peer->extensions_enabled && peer->remote_pk_valid &&
            peer->ut_torrents_id > 0 && !peer->torrents_announced) {
            peer->torrents_announced = 1;
            send_torrent_announce(d, peer);
        }

        /* After bt_peer_handle_data, check if ext handshake arrived
         * and we need to send metadata request */
        if (prev_state >= BT_STATE_BITFIELD && peer->ut_metadata_id &&
            peer->state >= BT_STATE_BITFIELD) {
            try_send_metadata_request(d, peer);
        }

        /* Post-MSE: send ext handshake now that we know peer supports extensions */
        if (peer->needs_ext_hs) {
            peer->needs_ext_hs = 0;
            int dl = find_download(d, peer->infohash);
            size_t meta_size = 0;
            if (dl >= 0 && d->downloads[dl].is_seed &&
                d->downloads[dl].info_dict_len > 0) {
                meta_size = d->downloads[dl].info_dict_len;
            }
            P2PP_INFO("sending post-MSE ext handshake (metadata_size=%zu)", meta_size);
            bt_peer_set_ext_callback(peer, on_peer_ext_msg, d);
            bt_peer_send_ext_handshake_ex2(peer, meta_size, d->device_pk,
                                           d->identity_pk, d->device_cert_token,
                                           d->root_chain_csv, d->conn_status,
                                           d->config.listen_port,
                                           d->utp_ctx != NULL);
        }

        /* Handle incoming piece requests */
        if (peer->incoming_request.valid &&
            peer->state >= BT_STATE_BITFIELD) {
            uint32_t idx = peer->incoming_request.index;
            uint32_t begin = peer->incoming_request.begin;
            uint32_t length = peer->incoming_request.length;
            peer->incoming_request.valid = 0;

            int dl = find_download(d, peer->infohash);
            if (dl >= 0 && d->downloads[dl].is_seed &&
                d->downloads[dl].filepath[0]) {
                if (length == 0 || length > P2PP_PIECE_SIZE || begin >= P2PP_PIECE_SIZE ||
                    (length > P2PP_PIECE_SIZE - begin)) {
                    P2PP_WARN("rejecting invalid piece request idx=%u begin=%u len=%u",
                              idx, begin, length);
                } else {
                    FILE *f = fopen(d->downloads[dl].filepath, "rb");
                    if (f) {
                        uint64_t offset = (uint64_t)idx * P2PP_PIECE_SIZE + begin;
                        if (offset < d->downloads[dl].total_size &&
                            fseek(f, offset, SEEK_SET) == 0) {
                            uint8_t *data = malloc(length);
                            if (data) {
                                if (fread(data, 1, length, f) == length) {
                                    P2PP_DEBUG("sending piece %u begin=%u len=%u",
                                               idx, begin, length);
                                    bt_peer_send_piece(peer, idx, begin, data, length);
                                    d->downloads[dl].bytes_served += length;
                                }
                                free(data);
                            }
                        }
                        fclose(f);
                    }
                }
            }
        }

        /* Flush any pending send data; if it cannot be written yet
           (e.g. a non-blocking connect still in progress) register for
           writability so it is flushed once the socket is ready. */
        if (peer->send_len > 0) {
            bt_peer_flush(peer);
            if (peer->send_len > 0)
                p2pp_event_loop_mod(d->loop, fd,
                                    P2PP_EV_READ | P2PP_EV_WRITE);
        }

        /* Handle received piece data (downloading side) */
        if (peer->incoming_piece.valid) {
            uint32_t idx = peer->incoming_piece.index;
            uint32_t begin = peer->incoming_piece.begin;
            uint32_t blen = peer->incoming_piece.length;
            uint8_t *data = peer->incoming_piece.data;
            peer->incoming_piece.valid = 0;
            peer->incoming_piece.data = NULL;

            int dl = find_download(d, peer->infohash);
            if (dl >= 0 && d->downloads[dl].pieces && d->downloads[dl].info) {
                if (data &&
                    bt_verify_piece(d->downloads[dl].info, idx, data, blen) == 0 &&
                    bt_write_piece(d->downloads[dl].info,
                                   d->downloads[dl].filepath,
                                   idx, data, blen) == 0) {
                    bt_piece_state_set(d->downloads[dl].pieces, idx);
                    P2PP_DEBUG("wrote piece %u (%u bytes)", idx, blen);

                    /* Report progress */
                    {
                        uint32_t np = d->downloads[dl].num_pieces;
                        uint64_t done = 0;
                        for (uint32_t p = 0; p < np; p++) {
                            if (!bt_piece_state_has(d->downloads[dl].pieces, p))
                                continue;
                            uint64_t off = (uint64_t)p * P2PP_PIECE_SIZE;
                            uint64_t plen = P2PP_PIECE_SIZE;
                            if (off + plen > d->downloads[dl].total_size)
                                plen = d->downloads[dl].total_size - off;
                            done += plen;
                        }
                        p2pp_event_t pev = {0};
                        pev.type = P2PP_EVENT_DOWNLOAD_PROGRESS;
                        memcpy(pev.u.progress.infohash,
                               d->downloads[dl].infohash, 20);
                        pev.u.progress.downloaded = (size_t)done;
                        pev.u.progress.total =
                            (size_t)d->downloads[dl].total_size;
                        emit_event(d, &pev);
                    }

                    /* Check if download is complete */
                    if (bt_piece_state_all_have(d->downloads[dl].pieces)) {
                        P2PP_INFO("download complete: %s, now seeding",
                                  d->downloads[dl].name);
                        d->downloads[dl].is_seed = 1;
                        d->downloads[dl].seeded_since = time(NULL);
                        d->downloads[dl].last_announce = time(NULL);

                        /* Save to SQLite for persistence */
                        {
                            uint32_t np = d->downloads[dl].num_pieces;
                            uint8_t have_bytes[256];
                            memset(have_bytes, 0xff, sizeof(have_bytes));
                            p2pp_store_save_torrent(d->store, d->downloads[dl].infohash,
                                                    d->downloads[dl].name,
                                                    d->downloads[dl].filepath,
                                                    have_bytes, np,
                                                    d->downloads[dl].info_dict,
                                                    (int)d->downloads[dl].info_dict_len);
                        }

                        /* Announce to DHT as seed */
                        daemon_dht_search(d, d->downloads[dl].infohash,
                                          d->config.listen_port);
                        announce_seeds_now(d);

                        p2pp_event_t ev = {0};
                        ev.type = P2PP_EVENT_DOWNLOAD_COMPLETE;
                        memcpy(ev.u.progress.infohash,
                               d->downloads[dl].infohash, 20);
                        ev.u.progress.total =
                            (size_t)d->downloads[dl].total_size;
                        ev.u.progress.downloaded =
                            (size_t)d->downloads[dl].total_size;
                        emit_event(d, &ev);

                        if (d->downloads[dl].contact_pk_valid)
                            apply_contact_profile(d,
                                d->downloads[dl].contact_pk,
                                d->downloads[dl].filepath);
                    }
                }
            }
            free(data);

            /* Request next piece */
            if (dl >= 0 && d->downloads[dl].pieces) {
                uint32_t np = d->downloads[dl].num_pieces;
                for (uint32_t p = 0; p < np; p++) {
                    if (!bt_piece_state_has(d->downloads[dl].pieces, p)) {
                        uint32_t piece_len = P2PP_PIECE_SIZE;
                        if ((uint64_t)p * P2PP_PIECE_SIZE +
                            P2PP_PIECE_SIZE > d->downloads[dl].total_size)
                            piece_len = (uint32_t)(d->downloads[dl].total_size -
                                                   (uint64_t)p * P2PP_PIECE_SIZE);
                        bt_peer_send_request(peer, p, 0, piece_len);
                        break;
                    }
                }
            }
        }
        break;
    }
}

static void disconnect_peer_slot(p2pp_daemon_t *d, int slot)
{
    p2pp_bt_peer_t *peer = d->peers[slot];
    if (!peer) return;
    p2pp_event_t ev = {0};
    ev.type = P2PP_EVENT_PEER_DISCONNECTED;
    memcpy(ev.u.peer.peer_id, peer->peer_id, 20);
    emit_event(d, &ev);
    int dl = find_download(d, peer->infohash);
    if (dl >= 0 && d->downloads[dl].connected_peers > 0)
        d->downloads[dl].connected_peers--;
    p2pp_event_loop_del(d->loop, peer->fd);
    daemon_destroy_peer(d, peer);
    d->peers[slot] = NULL;
    d->peer_count--;
}

/* Disconnect peers stuck in handshake or idle beyond their timeouts so an
   attacker cannot hold all peer slots open forever. */
static void sweep_peer_timeouts(p2pp_daemon_t *d)
{
    time_t now = time(NULL);
    for (int i = 0; i < MAX_PEERS; i++) {
        p2pp_bt_peer_t *peer = d->peers[i];
        if (!peer) continue;
        int limit = peer->state < BT_STATE_BITFIELD
                        ? d->handshake_timeout_s
                        : d->idle_timeout_s;
        if (limit <= 0) continue;
        if (now - peer->last_activity > limit) {
            P2PP_INFO("disconnecting %s peer fd=%d after %ds idle timeout",
                      peer->state < BT_STATE_BITFIELD ? "handshake" : "idle",
                      peer->fd, limit);
            disconnect_peer_slot(d, i);
        }
    }
}

/* TCP accept (IPv4 or IPv6 listener) */
static void on_tcp_accept(int fd, uint32_t events, void *userdata)
{
    p2pp_daemon_t *d = userdata;
    (void)events;

    struct sockaddr_storage addr;
    socklen_t addrlen = sizeof(addr);
    int client_fd = accept(fd, (struct sockaddr *)&addr, &addrlen);
    if (client_fd < 0) return;

    uint8_t peer_ip[16];
    int peer_ip_len = 0;
    uint16_t peer_port = 0;
    if (addr.ss_family == AF_INET) {
        const struct sockaddr_in *sin = (const struct sockaddr_in *)&addr;
        memcpy(peer_ip, &sin->sin_addr, 4);
        peer_ip_len = 4;
        peer_port = ntohs(sin->sin_port);
    } else if (addr.ss_family == AF_INET6) {
        const struct sockaddr_in6 *sin6 = (const struct sockaddr_in6 *)&addr;
        memcpy(peer_ip, &sin6->sin6_addr, 16);
        peer_ip_len = 16;
        peer_port = ntohs(sin6->sin6_port);
    } else {
        close(client_fd);
        return;
    }

    {
        time_t now = time(NULL);
        if (now != d->accept_rate_window) {
            d->accept_rate_window = now;
            d->accept_rate_count = 0;
        }
        if (++d->accept_rate_count > P2PP_ACCEPT_RATE_PER_S) {
            close(client_fd);
            return;
        }
    }

    char log_ip[INET6_ADDRSTRLEN] = {0};
    char log_endpoint[160] = {0};
    p2pp_format_ip(peer_ip, peer_ip_len, log_ip, sizeof(log_ip));
    p2pp_format_host_port(log_ip, peer_port, log_endpoint,
                          sizeof(log_endpoint));

    if (d->max_peers_per_ip > 0) {
        int same_ip = 0;
        for (int i = 0; i < MAX_PEERS; i++) {
            p2pp_bt_peer_t *other = d->peers[i];
            if (other && other->remote_ip_len == peer_ip_len &&
                memcmp(other->remote_ip, peer_ip, (size_t)peer_ip_len) == 0)
                same_ip++;
        }
        if (same_ip >= d->max_peers_per_ip) {
            P2PP_WARN("rejecting peer from %s: per-IP peer limit (%d) reached",
                      log_ip, d->max_peers_per_ip);
            close(client_fd);
            return;
        }
    }

    int slot = find_peer_slot(d);
    if (slot < 0) {
        /* All slots busy: evict a handshake-phase peer if one exists,
           otherwise the least recently active peer. */
        int victim = -1;
        for (int i = 0; i < MAX_PEERS; i++) {
            p2pp_bt_peer_t *other = d->peers[i];
            if (!other) continue;
            if (victim < 0) {
                victim = i;
                continue;
            }
            p2pp_bt_peer_t *v = d->peers[victim];
            int other_handshake = other->state < BT_STATE_BITFIELD;
            int victim_handshake = v->state < BT_STATE_BITFIELD;
            if (other_handshake && !victim_handshake) {
                victim = i;
            } else if (other_handshake == victim_handshake &&
                       other->last_activity < v->last_activity) {
                victim = i;
            }
        }
        if (victim >= 0) {
            P2PP_WARN("peer slots full, evicting least-active peer fd=%d",
                      d->peers[victim]->fd);
            disconnect_peer_slot(d, victim);
            slot = victim;
        }
    }
    if (slot < 0) {
        P2PP_WARN("no peer slot available, rejecting");
        close(client_fd);
        return;
    }

    p2pp_bt_peer_t *peer = bt_peer_create(client_fd, NULL, 1);
    if (!peer) {
        close(client_fd);
        return;
    }

    int flags = 1;
    ioctl(client_fd, FIONBIO, &flags);

    memcpy(peer->remote_ip, peer_ip, (size_t)peer_ip_len);
    peer->remote_ip_len = peer_ip_len;
    peer->remote_port = peer_port;

    d->peers[slot] = peer;
    d->peer_count++;

    p2pp_event_loop_add(d->loop, client_fd, P2PP_EV_READ, on_peer_data, d);

    P2PP_INFO("accepted peer from %s (fd=%d)", log_endpoint, client_fd);
}

p2pp_config_t *p2pp_config_default(void)
{
    p2pp_config_t *cfg = calloc(1, sizeof(*cfg));
    if (!cfg) return NULL;
    cfg->listen_port = p2pp_random_port(10000, 60000);
    cfg->dht_port = p2pp_random_port(10000, 60000);
    strncpy(cfg->data_dir, "/tmp/p2pp", sizeof(cfg->data_dir) - 1);
    strncpy(cfg->db_path, "/tmp/p2pp/p2pp.db", sizeof(cfg->db_path) - 1);
    strncpy(cfg->log_file, "/tmp/p2pp/p2pp.log", sizeof(cfg->log_file) - 1);
    cfg->max_peers = 200;
    cfg->log_level = P2PP_LOG_DEBUG;
    cfg->use_tor = 0;
    strncpy(cfg->tor_socks_addr, "127.0.0.1:9050",
            sizeof(cfg->tor_socks_addr) - 1);
    return cfg;
}

static int create_udp_socket(int port)
{
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return -1;

    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(port);

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int create_tcp_socket(int port)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(port);

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -1;
    }
    if (listen(fd, 16) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int create_udp_socket6(int port)
{
    int fd = socket(AF_INET6, SOCK_DGRAM, 0);
    if (fd < 0) return -1;

    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &opt, sizeof(opt));

    struct sockaddr_in6 addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin6_family = AF_INET6;
    addr.sin6_addr = in6addr_any;
    addr.sin6_port = htons(port);

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int create_tcp_socket6(int port)
{
    int fd = socket(AF_INET6, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &opt, sizeof(opt));

    struct sockaddr_in6 addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin6_family = AF_INET6;
    addr.sin6_addr = in6addr_any;
    addr.sin6_port = htons(port);

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -1;
    }
    if (listen(fd, 16) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int bootstrap_node_same(const p2pp_bootstrap_node_t *a,
                               const p2pp_bootstrap_node_t *b)
{
    if (a->is_ipv6 != b->is_ipv6 || a->port != b->port)
        return 0;
    size_t len = a->is_ipv6 ? 16 : 4;
    return memcmp(a->ip, b->ip, len) == 0;
}

static void bootstrap_nodes_add(p2pp_bootstrap_node_t *nodes, int *num_nodes,
                                int max_nodes,
                                const p2pp_bootstrap_node_t *candidate)
{
    if (!num_nodes || *num_nodes >= max_nodes)
        return;
    for (int i = 0; i < *num_nodes; i++) {
        if (bootstrap_node_same(&nodes[i], candidate))
            return;
    }
    nodes[(*num_nodes)++] = *candidate;
}

static void daemon_resolve_bootstrap_hosts(p2pp_bootstrap_node_t *nodes,
                                           int *num_nodes, int max_nodes)
{
    static const char *hosts[] = {
        "router.bittorrent.com",
        "router.utorrent.com",
        "dht.transmissionbt.com",
        NULL
    };
    for (int h = 0; hosts[h]; h++) {
        struct addrinfo hints;
        memset(&hints, 0, sizeof(hints));
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_DGRAM;
        struct addrinfo *res = NULL;
        if (getaddrinfo(hosts[h], "6881", &hints, &res) != 0 || !res)
            continue;
        int added_for_host = 0;
        for (struct addrinfo *ai = res; ai && added_for_host < 2;
             ai = ai->ai_next) {
            p2pp_bootstrap_node_t node;
            memset(&node, 0, sizeof(node));
            node.port = 6881;
            if (ai->ai_family == AF_INET) {
                const struct sockaddr_in *sa =
                    (const struct sockaddr_in *)ai->ai_addr;
                memcpy(node.ip, &sa->sin_addr, 4);
                node.is_ipv6 = 0;
            } else if (ai->ai_family == AF_INET6) {
                const struct sockaddr_in6 *sa6 =
                    (const struct sockaddr_in6 *)ai->ai_addr;
                memcpy(node.ip, &sa6->sin6_addr, 16);
                node.is_ipv6 = 1;
            } else {
                continue;
            }
            int before = *num_nodes;
            bootstrap_nodes_add(nodes, num_nodes, max_nodes, &node);
            if (*num_nodes > before)
                added_for_host++;
        }
        freeaddrinfo(res);
    }
}

static void daemon_insert_bootstrap_nodes(p2pp_daemon_t *d,
                                          const p2pp_bootstrap_node_t *nodes,
                                          int num_nodes)
{
    for (int i = 0; i < num_nodes; i++) {
        if (nodes[i].is_ipv6 && d->udp6_fd < 0)
            continue;
        struct sockaddr_storage ss;
        socklen_t sslen;
        memset(&ss, 0, sizeof(ss));
        if (nodes[i].is_ipv6) {
            struct sockaddr_in6 *sa6 = (struct sockaddr_in6 *)&ss;
            sa6->sin6_family = AF_INET6;
            sa6->sin6_port = htons(nodes[i].port);
            memcpy(&sa6->sin6_addr, nodes[i].ip, 16);
            sslen = sizeof(*sa6);
        } else {
            struct sockaddr_in *sa = (struct sockaddr_in *)&ss;
            sa->sin_family = AF_INET;
            sa->sin_port = htons(nodes[i].port);
            memcpy(&sa->sin_addr, nodes[i].ip, 4);
            sslen = sizeof(*sa);
        }

        uint8_t nid[20] = {0};
        if (nodes[i].is_ipv6) {
            memcpy(nid, nodes[i].ip, 16);
            nid[16] = (uint8_t)((nodes[i].port >> 8) & 0xff);
            nid[17] = (uint8_t)(nodes[i].port & 0xff);
            for (int j = 18; j < 20; j++)
                nid[j] = (uint8_t)(j * 0x37 + nodes[i].ip[0]);
        } else {
            memcpy(nid, nodes[i].ip, 4);
            nid[4] = (uint8_t)((nodes[i].port >> 8) & 0xff);
            nid[5] = (uint8_t)(nodes[i].port & 0xff);
            for (int j = 6; j < 20; j++)
                nid[j] = (uint8_t)(j * 0x37 + nodes[i].ip[0]);
        }

        dht_insert_node(nid, (struct sockaddr *)&ss, (int)sslen);
        dht_ping_node((struct sockaddr *)&ss, (int)sslen);
    }
}

static int daemon_read_small_file(const char *path, char *out, size_t cap)
{
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    size_t n = fread(out, 1, cap - 1, f);
    fclose(f);
    out[n] = '\0';
    return (int)n;
}

static int daemon_write_private_file(const char *path, const void *data, size_t len)
{
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    int ok = fwrite(data, 1, len, f) == len;
    fclose(f);
    chmod(path, 0600);
    return ok ? 0 : -1;
}

static int daemon_load_seed(p2pp_daemon_t *d, const char *name,
                            const char *path, uint8_t out[32])
{
    if (d->config.seed_load)
        return d->config.seed_load(d->config.seed_userdata, name, out);
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    size_t got = fread(out, 1, 32, f);
    fclose(f);
    return got == 32 ? 1 : -1;
}

static int daemon_save_seed(p2pp_daemon_t *d, const char *name,
                            const char *path, const uint8_t seed[32])
{
    if (d->config.seed_save)
        return d->config.seed_save(d->config.seed_userdata, name, seed);
    return daemon_write_private_file(path, seed, 32);
}

/* Extract a compact cert token from device_cert.json (object with a
   "token" string, a JSON string, or a raw token file). */
static int daemon_extract_cert_token(const char *path, char *out, size_t cap)
{
    char buf[4096];
    int n = daemon_read_small_file(path, buf, sizeof(buf));
    if (n <= 0) return -1;
    char *start = buf;
    while (*start == ' ' || *start == '\t' || *start == '\r' || *start == '\n')
        start++;
    char *end = start + strlen(start);
    while (end > start && (end[-1] == ' ' || end[-1] == '\t' ||
                           end[-1] == '\r' || end[-1] == '\n'))
        *--end = '\0';
    if (*start == '{') {
        char *tok = strstr(start, "\"token\"");
        if (!tok) return -1;
        tok += strlen("\"token\"");
        while (*tok == ' ' || *tok == '\t') tok++;
        if (*tok != ':') return -1;
        tok++;
        while (*tok == ' ' || *tok == '\t') tok++;
        if (*tok != '"') return -1;
        tok++;
        char *close = strchr(tok, '"');
        if (!close) return -1;
        size_t len = (size_t)(close - tok);
        if (len == 0 || len >= cap) return -1;
        memcpy(out, tok, len);
        out[len] = '\0';
        return 0;
    }
    if (*start == '"') {
        start++;
        char *close = strrchr(start, '"');
        if (!close) return -1;
        *close = '\0';
    }
    size_t len = strlen(start);
    if (len == 0 || len >= cap) return -1;
    memcpy(out, start, len + 1);
    return 0;
}

static void daemon_copy_cert_token(p2pp_daemon_t *d, const char *token)
{
    if (!token) {
        d->device_cert_token[0] = '\0';
        return;
    }
    snprintf(d->device_cert_token, sizeof(d->device_cert_token), "%s", token);
}

static int daemon_save_primary_cert(p2pp_daemon_t *d, const char *token)
{
    char path[600];
    snprintf(path, sizeof(path), "%s/device_cert.json", d->config.data_dir);
    char root_hex[65], dev_hex[65];
    p2pp_bytes_to_hex(d->device_cert.root_pk, 32, root_hex);
    p2pp_bytes_to_hex(d->device_cert.device_pk, 32, dev_hex);
    char buf[2048];
    int n = snprintf(buf, sizeof(buf),
        "{\"v\":1,\"token\":\"%s\",\"root_pk\":\"%s\",\"device_pk\":\"%s\","
        "\"kind\":\"%s\",\"name\":\"%s\",\"issued_at\":%llu,\"expires_at\":%llu,"
        "\"serial\":\"%s\"}\n",
        token, root_hex, dev_hex, d->device_cert.kind, d->device_cert.name,
        (unsigned long long)d->device_cert.issued_at,
        (unsigned long long)d->device_cert.expires_at, d->device_cert.serial);
    if (n <= 0 || (size_t)n >= sizeof(buf)) return -1;
    return daemon_write_private_file(path, buf, (size_t)n);
}

static int daemon_build_device_cert(p2pp_daemon_t *d,
                                    const uint8_t device_pk[32],
                                    const char *name, const char *kind,
                                    const char *capabilities,
                                    uint64_t issued_at, uint64_t expires_at,
                                    p2pp_device_cert_t *cert)
{
    if (!d->has_root_key || !device_pk || !cert) return -1;
    memset(cert, 0, sizeof(*cert));
    snprintf(cert->root_alg, sizeof(cert->root_alg), "%s", P2PP_ALG_ED25519);
    snprintf(cert->device_alg, sizeof(cert->device_alg), "%s", P2PP_ALG_ED25519);
    snprintf(cert->enc_alg, sizeof(cert->enc_alg), "%s", P2PP_ALG_X25519);
    memcpy(cert->root_pk, d->root_pk, 32);
    memcpy(cert->device_pk, device_pk, 32);
    if (crypto_sign_ed25519_pk_to_curve25519(cert->enc_pk, device_pk) != 0)
        return -1;
    snprintf(cert->name, sizeof(cert->name), "%s",
             (name && name[0]) ? name : "Peeria device");
    snprintf(cert->kind, sizeof(cert->kind), "%s",
             (kind && kind[0]) ? kind : "desktop");
    snprintf(cert->capabilities, sizeof(cert->capabilities), "%s",
             (capabilities && capabilities[0]) ? capabilities
                 : "control,endorse,message,post,profile,react,sync,live");
    cert->issued_at = issued_at;
    cert->expires_at = expires_at;
    uint8_t serial[16];
    randombytes_buf(serial, sizeof(serial));
    p2pp_bytes_to_hex(serial, sizeof(serial), cert->serial);
    if (p2pp_device_cert_sign(cert, d->root_sk) != 0) return -1;
    return 0;
}

static int daemon_ensure_primary_cert(p2pp_daemon_t *d, const char *name,
                                      int force_new)
{
    char path[600];
    snprintf(path, sizeof(path), "%s/device_cert.json", d->config.data_dir);
    uint64_t now = (uint64_t)time(NULL);
    if (!force_new) {
        char token[1024];
        if (daemon_extract_cert_token(path, token, sizeof(token)) == 0) {
            p2pp_device_cert_t cert;
            if (p2pp_device_cert_from_token(token, &cert) == 0 &&
                p2pp_device_cert_verify(&cert, now, 0, NULL) &&
                memcmp(cert.root_pk, d->root_pk, 32) == 0 &&
                memcmp(cert.device_pk, d->device_pk, 32) == 0 &&
                p2pp_device_cert_has_capability(&cert, "live")) {
                d->device_cert = cert;
                daemon_copy_cert_token(d, token);
                return 0;
            }
            P2PP_WARN("primary device_cert.json is missing/invalid/expired or lacks live capability; regenerating certificate");
        }
    }
    p2pp_device_cert_t cert;
    if (daemon_build_device_cert(d, d->device_pk, name, "primary",
                                 "control,endorse,message,post,profile,react,sync,live",
                                 now,
                                 now + P2PP_DEVICE_CERT_DEFAULT_LIFETIME,
                                 &cert) != 0) {
        P2PP_ERROR("failed to create primary device certificate");
        return -1;
    }
    char *token = p2pp_device_cert_to_token(&cert);
    if (!token) return -1;
    d->device_cert = cert;
    daemon_copy_cert_token(d, token);
    int rc = daemon_save_primary_cert(d, token);
    free(token);
    if (rc != 0)
        P2PP_WARN("failed to persist device_cert.json");
    return 0;
}

static void daemon_rebuild_chain_csv(p2pp_daemon_t *d)
{
    size_t pos = 0;
    d->root_chain_csv[0] = '\0';
    for (size_t i = 0; i < d->root_chain_count; i++) {
        size_t len = strlen(d->root_chain_tokens[i]);
        if (pos + len + 2 >= sizeof(d->root_chain_csv)) break;
        if (i) d->root_chain_csv[pos++] = ',';
        memcpy(d->root_chain_csv + pos, d->root_chain_tokens[i], len);
        pos += len;
        d->root_chain_csv[pos] = '\0';
    }
}

static int daemon_load_root_chain_file(p2pp_daemon_t *d)
{
    d->root_chain_count = 0;
    d->root_chain_csv[0] = '\0';
    char path[600];
    snprintf(path, sizeof(path), "%s/root_chain.json", d->config.data_dir);
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    char buf[16384];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    char *p = buf;
    while (*p) {
        char *q = strchr(p, '"');
        if (!q) break;
        q++;
        char *e = strchr(q, '"');
        if (!e) return -1;
        if (strncmp(q, "peeria-root-rotation-v1.", 24) == 0) {
            size_t len = (size_t)(e - q);
            if (d->root_chain_count >= P2PP_MAX_ROOT_CHAIN ||
                len == 0 || len >= 1024)
                return -1;
            memcpy(d->root_chain_tokens[d->root_chain_count], q, len);
            d->root_chain_tokens[d->root_chain_count][len] = '\0';
            d->root_chain_count++;
        }
        p = e + 1;
    }
    daemon_rebuild_chain_csv(d);
    return 0;
}

static int daemon_save_root_chain_file(p2pp_daemon_t *d)
{
    char path[600];
    snprintf(path, sizeof(path), "%s/root_chain.json", d->config.data_dir);
    size_t cap = 64 + d->root_chain_count * 1024;
    char *buf = malloc(cap);
    if (!buf) return -1;
    size_t pos = 0;
    buf[pos++] = '[';
    for (size_t i = 0; i < d->root_chain_count; i++) {
        if (i) buf[pos++] = ',';
        buf[pos++] = '"';
        size_t len = strlen(d->root_chain_tokens[i]);
        if (pos + len + 4 >= cap) {
            free(buf);
            return -1;
        }
        memcpy(buf + pos, d->root_chain_tokens[i], len);
        pos += len;
        buf[pos++] = '"';
    }
    buf[pos++] = ']';
    buf[pos++] = '\n';
    int rc = daemon_write_private_file(path, buf, pos);
    free(buf);
    return rc;
}

static int daemon_verify_loaded_root_chain(p2pp_daemon_t *d,
                                           const uint8_t identity_pk[32],
                                           const uint8_t expected_root_pk[32])
{
    uint64_t now = (uint64_t)time(NULL);
    p2pp_root_chain_t chain;
    p2pp_root_chain_init(&chain, identity_pk, 0);
    for (size_t i = 0; i < d->root_chain_count; i++) {
        const char *reason = NULL;
        if (p2pp_root_chain_apply_token(&chain, d->root_chain_tokens[i],
                                        &reason) != 0) {
            P2PP_ERROR("invalid root rotation chain: %s",
                       reason ? reason : "verification failed");
            return -1;
        }
    }
    uint8_t cur_pk[32];
    char cur_alg[16];
    const char *reason = NULL;
    uint64_t not_after = 0;
    if (p2pp_root_chain_current(&chain, now, P2PP_CLOCK_SKEW_SECONDS,
                                cur_pk, cur_alg, &not_after, &reason) != 0) {
        P2PP_ERROR("root rotation chain is not currently valid: %s",
                   reason ? reason : "expired");
        return -1;
    }
    if (memcmp(cur_pk, expected_root_pk, 32) != 0 ||
        strcmp(cur_alg, P2PP_ALG_ED25519) != 0) {
        P2PP_ERROR("root rotation chain does not match current root key");
        return -1;
    }
    return 0;
}

static int daemon_load_identity(p2pp_daemon_t *d)
{
    char device_seed_path[600], device_cert_path[600], seed_path[600];
    char root_seed_path[600];
    snprintf(device_seed_path, sizeof(device_seed_path), "%s/device.seed",
             d->config.data_dir);
    snprintf(device_cert_path, sizeof(device_cert_path), "%s/device_cert.json",
             d->config.data_dir);
    snprintf(seed_path, sizeof(seed_path), "%s/identity.seed",
             d->config.data_dir);
    snprintf(root_seed_path, sizeof(root_seed_path), "%s/root.seed",
             d->config.data_dir);

    uint8_t device_seed_probe[32];
    int device_seed_rc = daemon_load_seed(d, "device.seed", device_seed_path,
                                          device_seed_probe);
    if (device_seed_rc < 0) {
        P2PP_ERROR("device.seed is not a 32-byte Ed25519 seed");
        return -1;
    }
    if (device_seed_rc > 0) {
        uint8_t device_seed[32];
        memcpy(device_seed, device_seed_probe, 32);
        sodium_memzero(device_seed_probe, sizeof(device_seed_probe));
        crypto_sign_seed_keypair(d->device_pk, d->device_sk, device_seed);
        sodium_memzero(device_seed, sizeof(device_seed));

        char token[1024];
        if (daemon_extract_cert_token(device_cert_path, token, sizeof(token)) != 0) {
            P2PP_ERROR("secondary device requires a device_cert.json certificate");
            return -1;
        }
        if (daemon_load_root_chain_file(d) != 0) {
            P2PP_ERROR("invalid root_chain.json");
            return -1;
        }
        p2pp_device_cert_t cert;
        const char *reason = NULL;
        if (p2pp_device_cert_from_token(token, &cert) != 0 ||
            !p2pp_device_cert_verify(&cert, (uint64_t)time(NULL),
                                     P2PP_CLOCK_SKEW_SECONDS, &reason)) {
            P2PP_ERROR("invalid device certificate: %s",
                       reason ? reason : "parse failure");
            return -1;
        }
        if (memcmp(cert.device_pk, d->device_pk, 32) != 0) {
            P2PP_ERROR("device certificate does not match device.seed");
            return -1;
        }
        if (d->root_chain_count == 0) {
            if (strcmp(cert.root_alg, P2PP_ALG_ED25519) != 0) {
                P2PP_ERROR("unsupported device certificate root algorithm");
                return -1;
            }
            memcpy(d->identity_pk, cert.root_pk, 32);
            memcpy(d->root_pk, cert.root_pk, 32);
        } else {
            p2pp_root_rotation_t first;
            const char *r = NULL;
            if (p2pp_root_rotation_from_token(d->root_chain_tokens[0],
                                              &first) != 0) {
                P2PP_ERROR("invalid first root rotation token");
                return -1;
            }
            memcpy(d->identity_pk, first.identity_pk, 32);
            if (daemon_verify_loaded_root_chain(d, d->identity_pk,
                                                cert.root_pk) != 0)
                return -1;
            memcpy(d->root_pk, cert.root_pk, 32);
        }
        d->device_cert = cert;
        daemon_copy_cert_token(d, token);
        d->has_root_key = 0;
        d->delegated_device = 1;
        memset(d->root_sk, 0, sizeof(d->root_sk));
        memset(d->root_seed, 0, sizeof(d->root_seed));
        memset(d->identity_seed, 0, sizeof(d->identity_seed));
        P2PP_INFO("delegated device identity loaded (identity=%02x%02x%02x%02x root=%02x%02x%02x%02x device=%02x%02x%02x%02x chain=%zu)",
                  d->identity_pk[0], d->identity_pk[1], d->identity_pk[2], d->identity_pk[3],
                  d->root_pk[0], d->root_pk[1], d->root_pk[2], d->root_pk[3],
                  d->device_pk[0], d->device_pk[1], d->device_pk[2], d->device_pk[3],
                  d->root_chain_count);
        return 0;
    }

    /* Primary/root mode: identity.seed is the genesis device/anchor key. */
    int seed_rc = daemon_load_seed(d, "identity.seed", seed_path,
                                   d->identity_seed);
    if (seed_rc < 0) {
        P2PP_ERROR("identity.seed could not be loaded");
        return -1;
    }
    int have_seed = seed_rc > 0;
    if (!have_seed) {
        randombytes_buf(d->identity_seed, 32);
        if (daemon_save_seed(d, "identity.seed", seed_path,
                             d->identity_seed) != 0)
            P2PP_WARN("failed to save identity seed: %s", seed_path);
        else
            P2PP_INFO("identity generated and saved to %s", seed_path);
    } else {
        P2PP_INFO("identity loaded from %s", seed_path);
    }
    uint8_t identity_sk[64];
    crypto_sign_seed_keypair(d->identity_pk, identity_sk, d->identity_seed);
    memcpy(d->device_pk, d->identity_pk, 32);
    memcpy(d->device_sk, identity_sk, 64);
    sodium_memzero(identity_sk, sizeof(identity_sk));

    if (daemon_load_root_chain_file(d) != 0) {
        P2PP_ERROR("invalid root_chain.json");
        return -1;
    }
    if (d->root_chain_count == 0) {
        uint8_t persisted_root[32] = {0};
        int persisted_rc = daemon_load_seed(d, "root.seed", root_seed_path,
                                            persisted_root);
        if (persisted_rc < 0) {
            P2PP_ERROR("root.seed could not be loaded");
            return -1;
        }
        int have_persisted = persisted_rc > 0;
        if (!have_persisted) {
            if (daemon_save_seed(d, "root.seed", root_seed_path,
                                 d->identity_seed) != 0)
                return -1;
            memcpy(persisted_root, d->identity_seed, 32);
        } else if (memcmp(persisted_root, d->identity_seed, 32) != 0) {
            P2PP_ERROR("root.seed differs from identity.seed without a root rotation chain");
            sodium_memzero(persisted_root, sizeof(persisted_root));
            return -1;
        }
        memcpy(d->root_seed, persisted_root, 32);
        sodium_memzero(persisted_root, sizeof(persisted_root));
        uint8_t root_sk[64];
        crypto_sign_seed_keypair(d->root_pk, root_sk, d->root_seed);
        memcpy(d->root_sk, root_sk, 64);
        sodium_memzero(root_sk, sizeof(root_sk));
        if (memcmp(d->root_pk, d->identity_pk, 32) != 0) {
            P2PP_ERROR("initial root key mismatch");
            return -1;
        }
    } else {
        int root_rc = daemon_load_seed(d, "root.seed", root_seed_path,
                                       d->root_seed);
        if (root_rc < 0) {
            P2PP_ERROR("root.seed is not a 32-byte seed");
            return -1;
        }
        if (root_rc == 0) {
            P2PP_ERROR("root.seed is required with a rotated root chain");
            return -1;
        }
        crypto_sign_seed_keypair(d->root_pk, d->root_sk, d->root_seed);
        if (daemon_verify_loaded_root_chain(d, d->identity_pk, d->root_pk) != 0)
            return -1;
    }
    d->has_root_key = 1;
    d->delegated_device = 0;
    if (daemon_ensure_primary_cert(d, "Primary device", 0) != 0)
        return -1;
    return 0;
}

p2pp_daemon_t *p2pp_daemon_create(const p2pp_config_t *config)
{
    if (sodium_init() < 0) {
        P2PP_FATAL("sodium_init failed");
        return NULL;
    }

    p2pp_daemon_t *d = calloc(1, sizeof(*d));
    if (!d) return NULL;

    pthread_mutex_init(&d->action_lock, NULL);
    d->config = *config;
    d->running = 0;
    d->stop_requested = 0;
    d->disc_fd = -1;
    d->udp_fd = -1;
    d->tcp_fd = -1;
    d->udp6_fd = -1;
    d->tcp6_fd = -1;
    d->utp_fd4 = -1;
    d->utp_fd6 = -1;
    d->utp_own_fd4 = -1;
    d->utp_own_fd6 = -1;
    d->action_pipe[0] = -1;
    d->action_pipe[1] = -1;
    d->max_peers_per_ip = daemon_env_int(
        "P2PP_MAX_PEERS_PER_IP", P2PP_MAX_PEERS_PER_IP_DEFAULT, 1, MAX_PEERS);
    d->handshake_timeout_s = daemon_env_int(
        "P2PP_PEER_HANDSHAKE_TIMEOUT_S", P2PP_HANDSHAKE_TIMEOUT_S_DEFAULT,
        1, 3600);
    d->idle_timeout_s = daemon_env_int(
        "P2PP_PEER_IDLE_TIMEOUT_S", P2PP_IDLE_TIMEOUT_S_DEFAULT,
        1, 86400);

    /* Ensure data directory exists (recursive) and open log file early */
    mkdir(d->config.data_dir, 0755);
    /* Try to create a subdirectory for logs if data_dir has no /p2pp suffix */
    p2pp_log_set_level(d->config.log_level);
    if (d->config.log_file[0]) {
        /* Ensure parent directory of log file exists */
        char log_dir[256];
        strncpy(log_dir, d->config.log_file, sizeof(log_dir) - 1);
        log_dir[sizeof(log_dir) - 1] = '\0';
        char *last_slash = strrchr(log_dir, '/');
        if (last_slash) {
            *last_slash = '\0';
            mkdir(log_dir, 0755);
        }
        p2pp_log_set_file(d->config.log_file);
    }

    d->loop = p2pp_event_loop_create();
    if (!d->loop) goto fail;

    d->bep44_store = p2pp_bep44_create(4096);
    if (!d->bep44_store) goto fail;

    d->store = p2pp_store_create(d->config.db_path);
    if (!d->store) goto fail;

    /* Generate node ID using BEP-42-like scheme */
    uint8_t ip[4] = {0};
    p2pp_compute_node_id(d->node_id, ip);

    /* Load or generate identity (primary root mode or delegated device). */
    if (daemon_load_identity(d) != 0)
        goto fail;
    {
        /* Load profile name */
        char name_path[512];
        snprintf(name_path, sizeof(name_path), "%s/profile_name",
                 d->config.data_dir);
        FILE *nf = fopen(name_path, "r");
        if (nf) {
            if (fgets(d->profile_name, sizeof(d->profile_name), nf)) {
                /* strip trailing newline */
                size_t len = strlen(d->profile_name);
                if (len > 0 && d->profile_name[len - 1] == '\n')
                    d->profile_name[len - 1] = '\0';
            }
            fclose(nf);
        }

        auto_share_load(d);
    }

    /* Create action pipe for cross-thread posting */
    if (pipe(d->action_pipe) < 0) {
        P2PP_ERROR("pipe failed: %s", strerror(errno));
        goto fail;
    }
    /* Set read end non-blocking */
    int flags = fcntl(d->action_pipe[0], F_GETFL, 0);
    fcntl(d->action_pipe[0], F_SETFL, flags | O_NONBLOCK);

    g_daemon = d;

    P2PP_INFO("daemon created, listen_port=%d dht_port=%d",
              config->listen_port, config->dht_port);
    return d;

fail:
    p2pp_daemon_destroy(d);
    return NULL;
}

void p2pp_daemon_destroy(p2pp_daemon_t *d)
{
    if (!d) return;

    /* Remove UPnP mappings */
    if (d->upnp) {
        p2pp_upnp_remove_mapping(d->upnp, d->config.listen_port, "TCP");
        p2pp_upnp_remove_mapping(d->upnp, d->config.dht_port, "UDP");
        p2pp_upnp_destroy(d->upnp);
    }

    dht_uninit();

    for (int i = 0; i < MAX_PEERS; i++) {
        if (d->peers[i]) {
            daemon_destroy_peer(d, d->peers[i]);
            d->peers[i] = NULL;
        }
    }
    daemon_utp_cleanup(d);
    for (int i = 0; i < MAX_DOWNLOADS; i++) {
        if (d->downloads[i].active) {
            bt_piece_state_destroy(d->downloads[i].pieces);
            bt_pieces_info_destroy(d->downloads[i].info);
            free(d->downloads[i].info_dict);
            if (d->downloads[i].meta_fetch)
                p2pp_meta_fetch_destroy(d->downloads[i].meta_fetch);
            memset(&d->downloads[i], 0, sizeof(d->downloads[i]));
        }
    }
    if (d->udp_fd >= 0) close(d->udp_fd);
    if (d->tcp_fd >= 0) close(d->tcp_fd);
    if (d->udp6_fd >= 0) close(d->udp6_fd);
    if (d->tcp6_fd >= 0) close(d->tcp6_fd);
    if (d->utp_own_fd4 >= 0) close(d->utp_own_fd4);
    if (d->utp_own_fd6 >= 0) close(d->utp_own_fd6);
    if (d->disc_fd >= 0) close(d->disc_fd);
    if (d->action_pipe[0] >= 0) close(d->action_pipe[0]);
    if (d->action_pipe[1] >= 0) close(d->action_pipe[1]);
    pthread_mutex_destroy(&d->action_lock);
    p2pp_event_loop_destroy(d->loop);
    p2pp_bep44_destroy(d->bep44_store);
    p2pp_bootstrap_destroy(d->bootstrap);
    p2pp_store_destroy(d->store);
    sodium_memzero(d->root_sk, sizeof(d->root_sk));
    sodium_memzero(d->device_sk, sizeof(d->device_sk));
    sodium_memzero(d->identity_seed, sizeof(d->identity_seed));
    if (g_daemon == d) g_daemon = NULL;
    free(d);
}

int p2pp_daemon_run(p2pp_daemon_t *d)
{
    P2PP_INFO("daemon starting");

    d->udp_fd = create_udp_socket(d->config.dht_port);
    if (d->udp_fd < 0) {
        P2PP_ERROR("failed to create UDP socket on port %d", d->config.dht_port);
        return -1;
    }

    d->tcp_fd = create_tcp_socket(d->config.listen_port);
    if (d->tcp_fd < 0) {
        P2PP_ERROR("failed to create TCP socket on port %d", d->config.listen_port);
        return -1;
    }

    d->udp6_fd = create_udp_socket6(d->config.dht_port);
    if (d->udp6_fd >= 0)
        P2PP_INFO("IPv6 DHT socket enabled on UDP port %d", d->config.dht_port);
    else
        P2PP_INFO("IPv6 DHT unavailable; continuing IPv4-only");
    d->tcp6_fd = create_tcp_socket6(d->config.listen_port);
    if (d->tcp6_fd >= 0)
        P2PP_INFO("IPv6 TCP listener enabled on port %d", d->config.listen_port);
    else
        P2PP_INFO("IPv6 TCP listener unavailable; continuing IPv4-only");

    /* BEP-29 uTP transport (opt-in). uTP uses the TCP listening port over
       UDP; when it matches dht_port the DHT UDP socket is shared. */
    if (d->config.utp_enabled) {
        p2pp_utp_callbacks_t ucb;
        memset(&ucb, 0, sizeof(ucb));
        ucb.userdata = d;
        ucb.sendto = daemon_utp_sendto_cb;
        ucb.on_accept = daemon_utp_on_accept;
        ucb.on_connect = daemon_utp_on_connect;
        ucb.on_read = daemon_utp_on_read;
        ucb.on_state = daemon_utp_on_state;
        ucb.on_error = daemon_utp_on_error;
        ucb.read_buffer_size = daemon_utp_read_buffer_size;
        d->utp_ctx = p2pp_utp_create(&ucb);
        if (!d->utp_ctx) {
            P2PP_WARN("uTP initialization failed; continuing TCP-only");
        } else {
            p2pp_utp_set_target_delay(d->utp_ctx, 100 * 1000);
            p2pp_utp_set_buffers(d->utp_ctx, 512 * 1024, 512 * 1024);
            if (d->config.listen_port == d->config.dht_port) {
                d->utp_fd4 = d->udp_fd;
                d->utp_fd6 = d->udp6_fd;
                d->utp_shared_dht = 1;
            } else {
                d->utp_fd4 = create_udp_socket(d->config.listen_port);
                if (d->utp_fd4 >= 0)
                    d->utp_own_fd4 = d->utp_fd4;
                d->utp_fd6 = create_udp_socket6(d->config.listen_port);
                if (d->utp_fd6 >= 0)
                    d->utp_own_fd6 = d->utp_fd6;
                d->utp_shared_dht = 0;
            }
            if (d->utp_fd4 < 0 && d->utp_fd6 < 0) {
                P2PP_WARN("no uTP UDP socket available; continuing TCP-only");
                p2pp_utp_destroy(d->utp_ctx);
                d->utp_ctx = NULL;
            } else {
                P2PP_INFO("uTP transport enabled on UDP port %d%s",
                          d->config.listen_port,
                          d->utp_shared_dht ? " (shared with DHT socket)" : "");
            }
        }
    }

    /* LAN discovery socket (multicast) */
    d->disc_fd = -1;
    if (!d->config.skip_lan_discovery) {
        int dfd = socket(AF_INET, SOCK_DGRAM, 0);
        if (dfd >= 0) {
            int reuse = 1;
            setsockopt(dfd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));
            struct sockaddr_in addr;
            memset(&addr, 0, sizeof(addr));
            addr.sin_family = AF_INET;
            addr.sin_addr.s_addr = htonl(INADDR_ANY);
            addr.sin_port = htons(P2PP_DISC_PORT);
            if (bind(dfd, (struct sockaddr *)&addr, sizeof(addr)) == 0) {
                struct ip_mreq mreq;
                inet_pton(AF_INET, P2PP_DISC_GROUP, &mreq.imr_multiaddr);
                mreq.imr_interface.s_addr = INADDR_ANY;
                setsockopt(dfd, IPPROTO_IP, IP_ADD_MEMBERSHIP,
                           &mreq, sizeof(mreq));
                int flags = fcntl(dfd, F_GETFL, 0);
                fcntl(dfd, F_SETFL, flags | O_NONBLOCK);
                d->disc_fd = dfd;
                p2pp_event_loop_add(d->loop, dfd, P2PP_EV_READ,
                                    on_disc_data, d);
                disc_announce(d);
                d->disc_next_announce = time(NULL) + 10;
                P2PP_INFO("LAN discovery enabled on port %d", P2PP_DISC_PORT);
            } else {
                close(dfd);
            }
        }
    }

    /* Keep the process alive on SIGINT/SIGTERM when no handler has been
       installed by the host application.  A host (e.g. the headless server)
       may install its own graceful-shutdown handler before calling
       p2pp_daemon_run(); do not clobber that. */
    {
        struct sigaction sa;
        if (sigaction(SIGINT, NULL, &sa) == 0 && sa.sa_handler == SIG_DFL)
            signal(SIGINT, signal_handler);
        if (sigaction(SIGTERM, NULL, &sa) == 0 && sa.sa_handler == SIG_DFL)
            signal(SIGTERM, signal_handler);
    }
    /* Writes to sockets the peer has already closed must not kill the
       process; handle EPIPE as a normal error instead. */
    signal(SIGPIPE, SIG_IGN);

    d->running = d->stop_requested ? 0 : 1;

    /* jech/dht debug output suppressed — periodic status log provides DHT info */

    /* UPnP: attempt to map external ports for NAT traversal (optional). */
    d->upnp = NULL;
    d->upnp_next_refresh = 0;
    if (!d->config.skip_upnp) {
        d->upnp = p2pp_upnp_create();
        if (d->upnp) {
            P2PP_INFO("UPnP: discovering IGD...");
            if (p2pp_upnp_add_mapping(d->upnp, d->config.listen_port,
                                       "TCP", "p2pp TCP") == 0 &&
                p2pp_upnp_add_mapping(d->upnp, d->config.dht_port,
                                       "UDP", "p2pp DHT") == 0) {
                P2PP_INFO("UPnP: NAT port mapping established");
                const char *ext_ip = p2pp_upnp_external_ip(d->upnp);
                if (ext_ip)
                    P2PP_INFO("UPnP: external IP = %s", ext_ip);
                d->upnp_next_refresh = time(NULL) + 1800;
                if (ext_ip && ext_ip[0])
                    d->conn_status = 1;  /* NAT with opened incoming ports */
            } else {
                P2PP_WARN("UPnP: port mapping failed, may be behind strict NAT");
                d->upnp_next_refresh = time(NULL) + 300;  /* retry later */
                d->conn_status = 0;
            }
        }
    }

    /* Initialize DHT (IPv4 always, IPv6 when the dual-stack socket is up) */
    int rc = dht_init(d->udp_fd, d->udp6_fd, d->node_id,
                      (const unsigned char *)"p2pp");
    if (rc < 0) {
        P2PP_ERROR("dht_init failed: %d", rc);
        return -1;
    }
    dht_set_read_only(d->config.dht_read_only ? 1 : 0);
    P2PP_INFO("DHT initialized, node_id=%02x%02x%02x%02x%s%s...",
              d->node_id[0], d->node_id[1], d->node_id[2], d->node_id[3],
              d->udp6_fd >= 0 ? " (dual-stack)" : " (IPv4-only)",
              d->config.dht_read_only ? " (read-only)" : "");

    /* Load persisted seeded torrents from SQLite */
    {
        uint8_t ih_list[64 * 20];
        int ih_count = 0;
        if (p2pp_store_list_torrents(d->store, ih_list, 64, &ih_count) == 0) {
            for (int i = 0; i < ih_count; i++) {
                uint8_t *ih = ih_list + i * 20;
                char name[256] = {0};
                char path[1024] = {0};
                uint8_t have_bits[4096] = {0};
                uint8_t info_dict_buf[65536] = {0};
                int np = 0;
                int idict_len = 0;
                if (p2pp_store_load_torrent(d->store, ih, name, sizeof(name),
                                            path, sizeof(path),
                                            have_bits, &np,
                                            info_dict_buf, &idict_len) == 0 && np > 0) {
                    int slot = find_download_slot(d);
                    if (slot < 0) continue;
                    p2pp_download_t *dl = &d->downloads[slot];
                    memset(dl, 0, sizeof(*dl));
                    memcpy(dl->infohash, ih, 20);
                    strncpy(dl->name, name, sizeof(dl->name) - 1);
                    strncpy(dl->filepath, path, sizeof(dl->filepath) - 1);
                    strncpy(dl->data_dir, d->config.data_dir, sizeof(dl->data_dir) - 1);
                    dl->num_pieces = (uint32_t)np;
                    dl->active = 1;
                    dl->last_announce = 0; /* will re-announce below */
                    dl->seeded_since = time(NULL);

                    /* Restore info_dict for BEP-9 metadata serving */
                    if (idict_len > 0) {
                        dl->info_dict = malloc((size_t)idict_len);
                        if (dl->info_dict) {
                            memcpy(dl->info_dict, info_dict_buf, (size_t)idict_len);
                            dl->info_dict_len = (size_t)idict_len;
                            P2PP_DEBUG("restored info_dict: %d bytes", idict_len);
                        }
                    }

                    /* Get file size from disk */
                    struct stat st;
                    if (stat(dl->filepath, &st) == 0)
                        dl->total_size = (uint64_t)st.st_size;

                    /* Restore piece state */
                    dl->pieces = bt_piece_state_create((uint32_t)np);
                    if (dl->pieces) {
                        int bytes = (np + 7) / 8;
                        if (bytes > (int)sizeof(have_bits)) bytes = (int)sizeof(have_bits);
                        for (int b = 0; b < bytes; b++) {
                            for (int bit = 0; bit < 8; bit++) {
                                if (have_bits[b] & (1 << (7 - bit))) {
                                    uint32_t pidx = (uint32_t)b * 8 + (uint32_t)bit;
                                    if (pidx < (uint32_t)np)
                                        bt_piece_state_set(dl->pieces, pidx);
                                }
                            }
                        }
                    }

                    /* Determine whether this torrent is complete. */
                    int have_count = 0;
                    {
                        int bytes = (np + 7) / 8;
                        if (bytes > (int)sizeof(have_bits))
                            bytes = (int)sizeof(have_bits);
                        for (int b = 0; b < bytes; b++)
                            for (int bit = 0; bit < 8; bit++)
                                if ((have_bits[b] & (1 << (7 - bit))) &&
                                    (uint32_t)(b * 8 + bit) < (uint32_t)np)
                                    have_count++;
                    }
                    dl->is_seed = (have_count >= np);

                    /* Use the torrent metadata for the real size and the
                       piece info (needed to resume an incomplete download). */
                    if (dl->info_dict) {
                        p2pp_torrent_t *t = bt_torrent_parse_info(
                            dl->info_dict, dl->info_dict_len);
                        if (t) {
                            uint32_t ps = t->piece_size > 0 ?
                                t->piece_size : P2PP_PIECE_SIZE;
                            dl->total_size = t->total_size;
                            dl->num_pieces = t->total_size > 0 ?
                                (uint32_t)((t->total_size + ps - 1) / ps) : 0;
                            dl->info = bt_pieces_info_create(ps, t->total_size,
                                (const uint8_t *)t->pieces,
                                dl->num_pieces);
                            bt_torrent_destroy(t);
                        }
                    }

                    d->download_count++;

                    if (!dl->is_seed) {
                        /* Resume an interrupted download. */
                        P2PP_INFO("resuming download: %s (%02x%02x...) %d/%d pieces",
                                  dl->name, ih[0], ih[1], have_count, np);
                        daemon_dht_search(d, ih, 0);
                        connect_announcers_for(d, ih);
                        emit_download_started(d, dl);
                        {
                            uint64_t piece_sz = dl->num_pieces ?
                                (dl->total_size + dl->num_pieces - 1) /
                                    dl->num_pieces : 0;
                            uint64_t done = (uint64_t)have_count * piece_sz;
                            if (done > dl->total_size) done = dl->total_size;
                            p2pp_event_t pev = {0};
                            pev.type = P2PP_EVENT_DOWNLOAD_PROGRESS;
                            memcpy(pev.u.progress.infohash, ih, 20);
                            pev.u.progress.downloaded = (size_t)done;
                            pev.u.progress.total = (size_t)dl->total_size;
                            emit_event(d, &pev);
                        }
                        dl->last_announce = time(NULL);
                        continue;
                    }

                    /* Complete torrent: make sure we can serve metadata.
                       Older shares may lack the stored info dict. */
                    if (!dl->info_dict && dl->filepath[0]) {
                        struct stat st2;
                        if (stat(dl->filepath, &st2) == 0 && st2.st_size > 0) {
                            p2pp_torrent_t *rt =
                                bt_torrent_create_single(dl->name,
                                    dl->filepath,
                                    (uint64_t)st2.st_size, 0);
                            if (rt && bt_torrent_compute_pieces(rt, dl->filepath) == 0) {
                                uint8_t cih[20];
                                bt_torrent_infohash(rt, cih);
                                P2PP_DEBUG("rebuild check %s: stored=%02x%02x rebuilt=%02x%02x",
                                           dl->name, ih[0], ih[1], cih[0], cih[1]);
                                if (memcmp(cih, ih, 20) == 0) {
                                    size_t ml = 0;
                                    char *meta = bt_torrent_encode_info(rt, &ml);
                                    if (meta && ml > 0) {
                                        dl->info_dict = (uint8_t *)meta;
                                        dl->info_dict_len = ml;
                                        p2pp_store_save_torrent(d->store, ih,
                                            dl->name, dl->filepath,
                                            have_bits, np,
                                            dl->info_dict,
                                            (int)dl->info_dict_len);
                                        P2PP_INFO("rebuilt info_dict for %s (%zu bytes)",
                                                  dl->name, ml);
                                    }
                                }
                            }
                            if (rt) bt_torrent_destroy(rt);
                        }
                    }
                    if (!dl->info_dict) {
                        P2PP_WARN("seed %s (%02x%02x...) has no metadata to serve; "
                                  "re-share the file to enable downloads",
                                  dl->name, ih[0], ih[1]);
                    }

                    P2PP_INFO("restored seed: %s (%02x%02x...) %d pieces",
                              dl->name, ih[0], ih[1], np);

                    if (strcmp(dl->name, "profile") == 0) {
                        memcpy(d->profile_infohash, ih, 20);
                        d->profile_infohash_valid = 1;
                    }

                    /* Re-announce to DHT */
                    daemon_dht_search(d, ih, d->config.listen_port);
                    dl->last_announce = time(NULL);
                }
            }
        }
    }

    /* Bootstrap DHT by inserting hardcoded bootstrap nodes */
    {
        p2pp_bootstrap_config_t bcfg = {0};
        snprintf(bcfg.tor_data_dir, sizeof(bcfg.tor_data_dir), "%s",
                 d->config.db_path);
        p2pp_bootstrap_ctx_t *bctx = p2pp_bootstrap_create(&bcfg);
        if (bctx) {
            p2pp_bootstrap_node_t nodes[64];
            int num_nodes = 0;
            /* Always try to get hardcoded nodes, don't gate on try_connect */
            p2pp_bootstrap_discover(bctx, nodes, &num_nodes, 64);

            /* Also resolve hardcoded hosts directly (A and AAAA). */
            daemon_resolve_bootstrap_hosts(nodes, &num_nodes, 64);

            P2PP_INFO("bootstrap: inserting %d nodes into DHT", num_nodes);
            daemon_insert_bootstrap_nodes(d, nodes, num_nodes);
            p2pp_bootstrap_destroy(bctx);
        }
    }

    /* Register fds with event loop */
    p2pp_event_loop_add(d->loop, d->tcp_fd, P2PP_EV_READ, on_tcp_accept, d);
    p2pp_event_loop_add(d->loop, d->udp_fd, P2PP_EV_READ, on_udp_data, d);
    if (d->tcp6_fd >= 0)
        p2pp_event_loop_add(d->loop, d->tcp6_fd, P2PP_EV_READ,
                            on_tcp_accept, d);
    if (d->udp6_fd >= 0)
        p2pp_event_loop_add(d->loop, d->udp6_fd, P2PP_EV_READ,
                            on_udp_data, d);
    if (d->utp_own_fd4 >= 0)
        p2pp_event_loop_add(d->loop, d->utp_own_fd4, P2PP_EV_READ,
                            on_utp_data, d);
    if (d->utp_own_fd6 >= 0)
        p2pp_event_loop_add(d->loop, d->utp_own_fd6, P2PP_EV_READ,
                            on_utp_data, d);
    p2pp_event_loop_add(d->loop, d->action_pipe[0], P2PP_EV_READ, on_action_pipe, d);

    P2PP_INFO("daemon running, TCP port=%d UDP port=%d",
              d->config.listen_port, d->config.dht_port);

    while (d->running) {
        int good = 0, dubious = 0, cached = 0, incoming = 0;
        {
            int g = 0, dbt = 0, c = 0, in = 0;
            dht_nodes(AF_INET, &g, &dbt, &c, &in);
            good = g; dubious = dbt; cached = c; incoming = in;
            if (d->udp6_fd >= 0) {
                dht_nodes(AF_INET6, &g, &dbt, &c, &in);
                good += g; dubious += dbt; cached += c; incoming += in;
            }
        }

        int timeout = 100;
        if (d->dht_next_sleep > 0 && d->dht_next_sleep < 10)
            timeout = (int)(d->dht_next_sleep * 1000);
        if (timeout < 10) timeout = 10;
        if (timeout > 500) timeout = 500;

        p2pp_event_loop_run(d->loop, timeout);

        if (d->utp_ctx) {
            p2pp_utp_check_timeouts(d->utp_ctx);
            p2pp_utp_issue_deferred_acks(d->utp_ctx);
            daemon_utp_sweep(d);
        }

        /* Periodic DHT maintenance */
        time_t tosleep = 0;
        dht_periodic(NULL, 0, NULL, 0, &tosleep, dht_event_callback, d);
        d->dht_next_sleep = tosleep;

        {
            time_t now = time(NULL);
            if (now != d->last_peer_sweep) {
                d->last_peer_sweep = now;
                sweep_peer_timeouts(d);
            }
        }

        /* Periodically log DHT status (every 10 seconds) */
        static time_t last_dht_log = 0;
        if (time(NULL) - last_dht_log >= 10) {
            last_dht_log = time(NULL);
            P2PP_INFO("DHT nodes: good=%d dubious=%d cached=%d incoming=%d",
                      good, dubious, cached, incoming);

            /* Emit DHT stats event for UI */
            {
                p2pp_event_t ev = {0};
                ev.type = P2PP_EVENT_DHT_STATS;
                ev.u.dht.good = good;
                ev.u.dht.dubious = dubious;
                ev.u.dht.cached = cached;
                ev.u.dht.incoming = incoming;
                emit_event(d, &ev);
            }
            if (good + dubious + cached + incoming == 0) {
                P2PP_WARN("DHT has no nodes, re-bootstrapping...");
                p2pp_bootstrap_node_t re_nodes[16];
                int re_count = 0;
                daemon_resolve_bootstrap_hosts(re_nodes, &re_count, 16);
                daemon_insert_bootstrap_nodes(d, re_nodes, re_count);
            }
        }

        /* Announce ourselves on the LAN so contacts can connect directly. */
        if (d->disc_fd >= 0 && time(NULL) >= d->disc_next_announce) {
            disc_announce(d);
            d->disc_next_announce = time(NULL) + 10;
        }

        /* Refresh UPnP mappings periodically (they typically expire in ~2h) */
        if (d->upnp && time(NULL) >= d->upnp_next_refresh) {
            P2PP_INFO("UPnP: refreshing port mappings");
            int ok = (p2pp_upnp_add_mapping(d->upnp, d->config.listen_port,
                                            "TCP", "p2pp TCP") == 0 &&
                      p2pp_upnp_add_mapping(d->upnp, d->config.dht_port,
                                            "UDP", "p2pp DHT") == 0);
            const char *e = p2pp_upnp_external_ip(d->upnp);
            int new_conn = (ok && e && e[0]) ? 1 : 0;
            if (new_conn != d->conn_status) {
                P2PP_INFO("UPnP: connectivity status now %d", new_conn);
                d->conn_status = new_conn;
            }
            d->upnp_next_refresh = time(NULL) + (ok ? 1800 : 300);
        }

        /* Periodic re-announce / re-search (every 2 minutes) */
        {
            time_t now = time(NULL);
            static time_t last_reannounce = 0;
            if (now - last_reannounce >= 120) {
                last_reannounce = now;
                for (int i = 0; i < MAX_DOWNLOADS; i++) {
                    p2pp_download_t *dl = &d->downloads[i];
                    if (!dl->active) continue;
                    if (dl->is_seed && dl->pieces && now - dl->last_announce >= 120) {
                        /* Re-announce seed to DHT */
                        daemon_dht_search(d, dl->infohash,
                                          d->config.listen_port);
                        dl->last_announce = now;
                        P2PP_INFO("re-announced seed: %02x%02x...",
                                  dl->infohash[0], dl->infohash[1]);
                    } else if (!dl->is_seed &&
                               now - dl->last_announce >= 120) {
                        /* Re-announce non-seed downloads to DHT */
                        daemon_dht_search(d, dl->infohash,
                                          d->config.listen_port);
                        dl->last_announce = now;
                        P2PP_INFO("re-searching peers: %02x%02x...",
                                  dl->infohash[0], dl->infohash[1]);
                    }
                }

                {
                    d->profile_seq = (uint64_t)now;
                    publish_identity_item(d, (uint64_t)now);
                    P2PP_DEBUG("bep46: re-announced identity record");
                }

                /* Advertise our listening address under our pk-derived
                   infohash so contacts can find us via get_peers. */
                {
                    uint8_t pkh[20];
                    identity_hash(d->identity_pk, pkh);
                    P2PP_DEBUG("announcing self under %02x%02x%02x%02x...",
                               pkh[0], pkh[1], pkh[2], pkh[3]);
                    daemon_dht_search(d, pkh, d->config.listen_port);
                    if (memcmp(d->device_pk, d->identity_pk, 32) != 0) {
                        uint8_t dkh[20];
                        identity_hash(d->device_pk, dkh);
                        daemon_dht_search(d, dkh, d->config.listen_port);
                    }
                }
            }
        }

        /* Persist in-progress downloads so they survive restarts. */
        {
            static time_t last_dl_save = 0;
            time_t now = time(NULL);
            if (now - last_dl_save >= 5) {
                last_dl_save = now;
                for (int i = 0; i < MAX_DOWNLOADS; i++) {
                    p2pp_download_t *dl = &d->downloads[i];
                    if (!dl->active || dl->is_seed || !dl->pieces ||
                        !dl->info_dict || dl->num_pieces == 0)
                        continue;
                    uint8_t have_bytes[256];
                    int bytes = ((int)dl->num_pieces + 7) / 8;
                    if (bytes > (int)sizeof(have_bytes))
                        bytes = (int)sizeof(have_bytes);
                    memset(have_bytes, 0, sizeof(have_bytes));
                    for (uint32_t p = 0; p < dl->num_pieces; p++) {
                        if (bt_piece_state_has(dl->pieces, p) &&
                            (int)(p / 8) < bytes)
                            have_bytes[p / 8] |= (1 << (7 - (p % 8)));
                    }
                    p2pp_store_save_torrent(d->store, dl->infohash, dl->name,
                                            dl->filepath, have_bytes,
                                            (int)dl->num_pieces,
                                            dl->info_dict,
                                            (int)dl->info_dict_len);
                }
            }
        }

        /* Republish the identity record if the network changed (30s). */
        {
            static time_t last_net_check = 0;
            time_t now = time(NULL);
            if (now - last_net_check >= 30) {
                last_net_check = now;
                maybe_republish_on_network_change(d);
            }
        }

        /* Scan the auto-share folder for new files (30s). */
        {
            static time_t last_autoshare = 0;
            time_t now = time(NULL);
            if (d->auto_share_enabled && now - last_autoshare >= 30) {
                last_autoshare = now;
                auto_share_scan(d);
            }
        }

        /* Nudge active downloads that have connected peers (10s), so a
           NATed seed that connected to us keeps serving pieces. */
        {
            static time_t last_kick = 0;
            time_t now = time(NULL);
            if (now - last_kick >= 10) {
                last_kick = now;
                for (int i = 0; i < MAX_DOWNLOADS; i++) {
                    p2pp_download_t *dl = &d->downloads[i];
                    if (!dl->active || dl->is_seed) continue;
                    if (dl->info && dl->connected_peers > 0) {
                        kick_download_peers(d, dl->infohash);
                    } else if (dl->request_pk_valid &&
                               now - dl->last_request_sent >= 60) {
                        /* Still no peers: ask the seeder to connect back. */
                        outbox_request_torrent(d, dl);
                    }
                }
            }
        }

        /* Keep connections to contacts so announcements can flow (30s). */
        {
            static time_t last_contact_connect = 0;
            time_t now = time(NULL);
            if (now - last_contact_connect >= 30 && d->store) {
                last_contact_connect = now;
                p2pp_store_contact_t contacts[64];
                int nc = 0;
                if (p2pp_store_list_contacts(d->store, contacts, 64,
                                             &nc) == 0) {
                    for (int i = 0; i < nc; i++) {
                        disc_connect_if_known(d, contacts[i].pk);
                        uint8_t ih[20];
                        identity_hash(contacts[i].pk, ih);
                        start_peer_search(d, ih);
                    }
                }
                /* Retry downloads whose announcer may be reachable. */
                for (int i = 0; i < MAX_DOWNLOADS; i++) {
                    if (d->downloads[i].active && !d->downloads[i].is_seed)
                        connect_announcers_for(d, d->downloads[i].infohash);
                }

                /* Let a NATed seed serve its contacts. */
                connect_contacts_for_seeds(d);
            }
        }

        /* Re-share our seeding list with connected contacts (every 60s). */
        {
            static time_t last_share = 0;
            time_t now = time(NULL);
            if (now - last_share >= 60) {
                last_share = now;
                for (int i = 0; i < MAX_PEERS; i++) {
                    p2pp_bt_peer_t *peer = d->peers[i];
                    if (peer && peer->extensions_enabled &&
                        peer->remote_pk_valid && peer->ut_torrents_id > 0)
                        send_torrent_announce(d, peer);
                }
            }
        }

        /* Retry contact discovery for pending messages (every 30s). */
        {
            time_t now = time(NULL);
            static time_t last_contact_lookup = 0;
            if (d->pending_msg_count > 0 &&
                now - last_contact_lookup >= 30) {
                last_contact_lookup = now;
                for (int i = 0; i < d->pending_msg_count; i++) {
                    if (d->pending_msgs[i].pending) {
                        uint8_t ih[20];
                        identity_hash(d->pending_msgs[i].recipient_pk, ih);
                        start_peer_search(d, ih);
                        p2pp_bep46_lookup(d->pending_msgs[i].recipient_pk,
                                          on_contact_lookup, d);
                    }
                }
            }
        }

        /* Emit seeding stats periodically (every 5 seconds) */
        {
            static time_t last_stats = 0;
            time_t now = time(NULL);
            if (now - last_stats >= 5) {
                last_stats = now;
                for (int i = 0; i < MAX_DOWNLOADS; i++) {
                    p2pp_download_t *dl = &d->downloads[i];
                    if (dl->active && dl->is_seed && dl->pieces) {
                        p2pp_event_t ev = {0};
                        ev.type = P2PP_EVENT_SEEDING_STATS;
                        memset(ev.u.seeding.infohash, 0, sizeof(ev.u.seeding.infohash));
                        char hex[41] = {0};
                        for (int j = 0; j < 20; j++)
                            snprintf(hex + j * 2, 3, "%02x", dl->infohash[j]);
                        strncpy(ev.u.seeding.infohash, hex, sizeof(ev.u.seeding.infohash) - 1);
                        strncpy(ev.u.seeding.name, dl->name, sizeof(ev.u.seeding.name) - 1);
                        ev.u.seeding.total_size = dl->total_size;
                        ev.u.seeding.num_pieces = dl->num_pieces;
                        ev.u.seeding.bytes_served = dl->bytes_served;
                        ev.u.seeding.connected_peers = dl->connected_peers;
                        ev.u.seeding.times_completed = dl->times_completed;
                        ev.u.seeding.speed_bps = 0;
                        emit_event(d, &ev);
                    }
                }
            }
        }
    }

    P2PP_INFO("daemon stopped");
    return 0;
}

void p2pp_daemon_stop(p2pp_daemon_t *d)
{
    if (!d) return;
    d->stop_requested = 1;
    d->running = 0;
    /* Wake the event loop immediately instead of waiting for its poll
       timeout.  The action pipe is also safe to write from another thread. */
    if (d->action_pipe[1] >= 0) {
        char one = 1;
        ssize_t rc = write(d->action_pipe[1], &one, 1);
        (void)rc;
    }
}

void p2pp_daemon_set_event_cb(p2pp_daemon_t *d, p2pp_event_cb cb, void *userdata)
{
    if (!d) return;
    d->event_cb = cb;
    d->event_userdata = userdata;
}

int p2pp_daemon_post(p2pp_daemon_t *d, void (*fn)(void *), void *userdata)
{
    if (!d || !fn) return -1;

    pthread_mutex_lock(&d->action_lock);
    int head = d->action_head;
    int next = (head + 1) % MAX_ACTIONS;
    if (next == d->action_tail) {
        pthread_mutex_unlock(&d->action_lock);
        P2PP_WARN("action queue full");
        return -1;
    }
    d->actions[head].fn = fn;
    d->actions[head].userdata = userdata;
    __sync_synchronize();
    d->action_head = next;
    pthread_mutex_unlock(&d->action_lock);

    /* Wake up the event loop */
    char one = 1;
    if (write(d->action_pipe[1], &one, 1) < 0) {
        /* pipe full or closed: action remains queued, loop will wake or stop */
    }
    return 0;
}

int p2pp_publish(p2pp_daemon_t *d, const char *path,
                 const p2pp_identity_t *author,
                 char *magnet_out, size_t magnet_len)
{
    if (magnet_out && magnet_len > 0) magnet_out[0] = 0;

    int rc = p2pp_torrent_create(d, path, NULL, magnet_out, magnet_len);
    if (rc < 0) return -1;

    /* TODO: sign and publish via BEP-44 mutable item */
    return 0;
}

static int start_infohash_download(p2pp_daemon_t *d,
                                   const uint8_t infohash[20],
                                   const char *display_name,
                                   const uint8_t contact_pk[32])
{
    if (find_download(d, infohash) >= 0) {
        P2PP_INFO("download already active for %02x%02x%02x%02x",
                  infohash[0], infohash[1], infohash[2], infohash[3]);
        return 0;
    }

    int slot = find_download_slot(d);
    if (slot < 0) {
        P2PP_ERROR("no download slot available");
        return -1;
    }

    p2pp_download_t *dl = &d->downloads[slot];
    memset(dl, 0, sizeof(*dl));
    memcpy(dl->infohash, infohash, 20);
    if (display_name && display_name[0])
        snprintf(dl->name, sizeof(dl->name), "%s", display_name);
    if (contact_pk) {
        memcpy(dl->contact_pk, contact_pk, 32);
        dl->contact_pk_valid = 1;
        memcpy(dl->request_pk, contact_pk, 32);
        dl->request_pk_valid = 1;
    }
    dl->active = 1;
    dl->is_seed = 0;
    d->download_count++;

    P2PP_INFO("download started: %02x%02x%02x%02x (%s)",
              infohash[0], infohash[1], infohash[2], infohash[3],
              dl->name[0] ? dl->name : "?");

    emit_download_started(d, dl);
    daemon_dht_search(d, infohash, d->config.listen_port);
    connect_announcers_for(d, infohash);
    kick_download_peers(d, infohash);

    /* Ask the seeder to connect back (works for NATed seeders). */
    outbox_request_torrent(d, dl);
    return 0;
}

/* Download a contact's profile torrent into a per-contact file. */
static void maybe_download_contact_profile(p2pp_daemon_t *d,
                                           const uint8_t pk[32],
                                           const uint8_t infohash[20])
{
    if (!d || !pk || !infohash) return;
    if (d->profile_infohash_valid &&
        memcmp(infohash, d->profile_infohash, 20) == 0)
        return;

    char hex[17];
    for (int i = 0; i < 8; i++)
        snprintf(hex + i * 2, 3, "%02x", pk[i]);
    hex[16] = '\0';

    char label[64];
    snprintf(label, sizeof(label), "profile (%s)", hex);
    if (start_infohash_download(d, infohash, label, pk) == 0) {
        int slot = find_download(d, infohash);
        if (slot >= 0)
            d->downloads[slot].profile_download = 1;
    }
}

/* Parse a downloaded contact profile and adopt its display name. */
static void apply_contact_profile(p2pp_daemon_t *d, const uint8_t pk[32],
                                  const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return;
    char buf[512];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';

    const char *p = strstr(buf, "4:name");
    if (!p) return;
    p += 6;
    char *q = NULL;
    long len = strtol(p, &q, 10);
    if (!q || *q != ':' || len <= 0 ||
        (size_t)(q + 1 - buf) + (size_t)len > n)
        return;

    char name[256];
    size_t nl = (size_t)len < sizeof(name) - 1 ? (size_t)len : sizeof(name) - 1;
    memcpy(name, q + 1, nl);
    name[nl] = '\0';
    P2PP_INFO("contact profile: %s", name);

    if (d->store) {
        char cur[256] = {0};
        if (p2pp_store_get_contact(d->store, pk, cur, sizeof(cur)) == 0 &&
            cur[0] == '\0')
            p2pp_store_add_contact(d->store, pk, name);
    }
}

int p2pp_download(p2pp_daemon_t *d, const char *magnet,
                  p2pp_progress_cb *cb, void *ud)
{
    if (!d || !magnet) return -1;

    /* Parse infohash from magnet link */
    uint8_t infohash[20] = {0};
    const char *ih = strstr(magnet, "xt=urn:btih:");
    if (!ih) {
        P2PP_ERROR("invalid magnet link: %s", magnet);
        return -1;
    }
    ih += 12;

    /* Try hex encoding (40 chars) */
    if (strlen(ih) >= 40) {
        for (int i = 0; i < 20; i++) {
            unsigned int byte;
            if (sscanf(ih + i * 2, "%2x", &byte) != 1) {
                P2PP_ERROR("invalid infohash hex");
                return -1;
            }
            infohash[i] = (uint8_t)byte;
        }
    }

    int rc = start_infohash_download(d, infohash, NULL, NULL);
    if (rc == 0) {
        int slot = find_download(d, infohash);
        if (slot >= 0) {
            d->downloads[slot].progress_cb = cb;
            d->downloads[slot].progress_userdata = ud;
        }
    }
    return rc;
}

int p2pp_download_from(p2pp_daemon_t *d, const uint8_t seeder_pk[32],
                       const char *magnet, p2pp_progress_cb *cb, void *ud)
{
    int rc = p2pp_download(d, magnet, cb, ud);
    if (rc != 0 || !seeder_pk || !magnet)
        return rc;

    const char *ihs = strstr(magnet, "xt=urn:btih:");
    if (!ihs) return rc;
    ihs += 12;
    uint8_t infohash[20];
    for (int i = 0; i < 20; i++) {
        unsigned int byte;
        if (sscanf(ihs + i * 2, "%2x", &byte) != 1)
            return rc;
        infohash[i] = (uint8_t)byte;
    }

    int slot = find_download(d, infohash);
    if (slot >= 0) {
        p2pp_download_t *dl = &d->downloads[slot];
        memcpy(dl->request_pk, seeder_pk, 32);
        dl->request_pk_valid = 1;
        if (!dl->is_seed)
            outbox_request_torrent(d, dl);
    }
    return rc;
}

int p2pp_send_message(p2pp_daemon_t *d, const uint8_t recipient_pk[32],
                      const char *msg, size_t msg_len)
{
    if (!d || !recipient_pk || !msg || msg_len == 0) return -1;

    uint8_t mid[16];
    randombytes_buf(mid, sizeof(mid));

    /* Fan out to all connected devices of the recipient identity. Receivers
       deduplicate by the 16-byte message id. */
    int sent = 0;
    for (int i = 0; i < MAX_PEERS; i++) {
        p2pp_bt_peer_t *peer = d->peers[i];
        if (!peer || peer->state < BT_STATE_BITFIELD) continue;
        if (!peer->extensions_enabled) continue;
        if (!peer->remote_pk_valid) continue;
        if (memcmp(peer->remote_pk, recipient_pk, 32) != 0)
            continue;

        if (send_chat_message(d, peer, recipient_pk, msg, msg_len, mid) == 0)
            sent = 1;
    }

    if (!sent) {
        /* Own-device messages (e.g. directory/profile announcements or sealed
           state sync) are delivered to linked devices when connected; do not
           queue or look up ourselves, which would loop back to this node. */
        if (memcmp(recipient_pk, d->identity_pk, 32) == 0) {
            P2PP_DEBUG("no linked device connected; skipping own-identity queue");
            return 0;
        }
        /* Queue for later delivery when a peer connects */
        if (d->pending_msg_count < MAX_MESSAGES) {
            p2pp_pending_msg_t *pm = &d->pending_msgs[d->pending_msg_count++];
            memcpy(pm->recipient_pk, recipient_pk, 32);
            memcpy(pm->mid, mid, 16);
            size_t copy_len = msg_len < sizeof(pm->msg) - 1 ? msg_len : sizeof(pm->msg) - 1;
            memcpy(pm->msg, msg, copy_len);
            pm->msg[copy_len] = '\0';
            pm->pending = 1;
            P2PP_INFO("message queued for delivery (%d pending)", d->pending_msg_count);
            /* No matching peer connected: discover the contact's address
               through the DHT so a connection can be established.  The
               primary path uses the contact's pk-derived infohash via
               get_peers; BEP-46 resolves their current profile infohash
               as a secondary path. */
            {
                uint8_t ih[20];
                identity_hash(recipient_pk, ih);
                start_peer_search(d, ih);
            }
            disc_connect_if_known(d, recipient_pk);
            p2pp_bep46_lookup(recipient_pk, on_contact_lookup, d);

            /* Also deliver via the outbox, which reaches a recipient we
               cannot connect to (strict NAT). */
            P2PP_INFO("outbox: sending message to %02x%02x",
                      recipient_pk[0], recipient_pk[1]);
            outbox_send_message(d, recipient_pk, mid, msg, msg_len);
            outbox_seen_add(d, mid);
        } else {
            P2PP_WARN("message queue full, dropping message");
            return -1;
        }
    }

    return 0;
}

static int daemon_is_identity_session(const p2pp_bt_peer_t *peer,
                                      const uint8_t recipient_pk[32])
{
    uint8_t ih[20];
    identity_hash(recipient_pk, ih);
    return memcmp(peer->infohash, ih, 20) == 0;
}

static int daemon_send_ext_frame(p2pp_daemon_t *d, p2pp_bt_peer_t *peer,
                                  int ext_id, const uint8_t *data, size_t len)
{
    int rc = bt_peer_send_extended(peer, (uint8_t)ext_id, data, len);
    if (rc == 0 && peer->send_len > 0 && d && d->loop) {
        /* Ensure queued bytes are flushed even if the socket hit EAGAIN
           while this frame was sent from an action/content callback. */
        p2pp_event_loop_mod(d->loop, peer->fd,
                            P2PP_EV_READ | P2PP_EV_WRITE);
    }
    return rc;
}

int p2pp_send_catalog_message(p2pp_daemon_t *d,
                              const uint8_t recipient_pk[32],
                              const char *data, size_t len)
{
    if (!d || !recipient_pk || !data || len == 0 ||
        len > P2PP_CATALOG_FRAME_MAX)
        return -1;
    int sent_identity = 0;
    int sent_any = 0;
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < MAX_PEERS; i++) {
            p2pp_bt_peer_t *peer = d->peers[i];
            if (!peer || !peer->extensions_enabled || !peer->remote_pk_valid)
                continue;
            if (memcmp(peer->remote_pk, recipient_pk, 32) != 0)
                continue;
            if (peer->ut_catalog_id <= 0)
                continue;
            if (peer->state == BT_STATE_ERROR || peer->state == BT_STATE_DONE ||
                peer->state == BT_STATE_CONNECTING)
                continue;
            const int is_identity = daemon_is_identity_session(peer, recipient_pk);
            if (pass == 0 && !is_identity)
                continue;
            if (pass == 1 && (sent_identity || is_identity))
                continue;
            if (daemon_send_ext_frame(d, peer, peer->ut_catalog_id,
                                      (const uint8_t *)data, len) == 0) {
                sent_any++;
                if (is_identity)
                    sent_identity++;
            }
        }
        if (sent_identity || sent_any)
            break;
    }
    return (sent_identity || sent_any) ? 0 : -1;
}

int p2pp_send_content_message(p2pp_daemon_t *d,
                              const uint8_t recipient_pk[32],
                              const char *data, size_t len)
{
    if (!d || !recipient_pk || !data || len == 0 ||
        len > P2PP_CONTENT_FRAME_MAX)
        return -1;
    /* Content frames are session-oriented: use one authenticated peer session
       per identity to avoid duplicate block streams when both sides opened a
       connection (or a contact has multiple devices). Prefer the dedicated
       identity connection over torrent-specific connections, and among those
       prefer a fully established session with an empty send queue. */
    p2pp_bt_peer_t *best_identity = NULL;
    p2pp_bt_peer_t *best_any = NULL;
    for (int i = 0; i < MAX_PEERS; i++) {
        p2pp_bt_peer_t *peer = d->peers[i];
        if (!peer || !peer->extensions_enabled || !peer->remote_pk_valid)
            continue;
        if (memcmp(peer->remote_pk, recipient_pk, 32) != 0)
            continue;
        if (peer->ut_content_id <= 0)
            continue;
        if (peer->state == BT_STATE_ERROR || peer->state == BT_STATE_DONE ||
            peer->state == BT_STATE_CONNECTING)
            continue;
        if (peer->state < BT_STATE_BITFIELD || peer->send_len != 0)
            continue;
        const int is_identity = daemon_is_identity_session(peer, recipient_pk);
        p2pp_bt_peer_t **slot = is_identity ? &best_identity : &best_any;
        if (!*slot || peer->last_activity > (*slot)->last_activity)
            *slot = peer;
    }
    p2pp_bt_peer_t *best = best_identity ? best_identity : best_any;
    if (best && daemon_send_ext_frame(d, best, best->ut_content_id,
                                      (const uint8_t *)data, len) == 0)
        return 0;
    for (int i = 0; i < MAX_PEERS; i++) {
        p2pp_bt_peer_t *peer = d->peers[i];
        if (!peer || !peer->extensions_enabled || !peer->remote_pk_valid)
            continue;
        if (memcmp(peer->remote_pk, recipient_pk, 32) != 0)
            continue;
        if (peer->ut_content_id <= 0 || peer == best)
            continue;
        if (peer->state == BT_STATE_ERROR || peer->state == BT_STATE_DONE ||
            peer->state == BT_STATE_CONNECTING)
            continue;
        if (daemon_send_ext_frame(d, peer, peer->ut_content_id,
                                  (const uint8_t *)data, len) == 0)
            return 0;
    }
    return -1;
}

int p2pp_get_messages(p2pp_daemon_t *d, const uint8_t sender_pk[32],
                      p2pp_message_cb *cb, void *ud)
{
    (void)d; (void)sender_pk; (void)cb; (void)ud;
    return 0;
}

int p2pp_torrent_create(p2pp_daemon_t *d, const char *filepath,
                        const char *name, char *magnet_out, size_t magnet_len)
{
    if (magnet_out && magnet_len > 0) magnet_out[0] = 0;

    struct stat st;
    if (stat(filepath, &st) < 0) {
        P2PP_ERROR("stat failed: %s", filepath);
        return -1;
    }

    p2pp_torrent_t *t = bt_torrent_create_single(name, filepath, st.st_size, 0);
    if (!t) return -1;

    if (bt_torrent_compute_pieces(t, filepath) < 0) {
        bt_torrent_destroy(t);
        return -1;
    }

    uint8_t infohash[20];
    bt_torrent_infohash(t, infohash);

    if (magnet_out && magnet_len > 0) {
        bt_magnet_link(infohash, t->name, magnet_out, magnet_len);
    }

    /* Register as a seed */
    int slot = find_download_slot(d);
    if (slot >= 0) {
        p2pp_download_t *dl = &d->downloads[slot];
        memset(dl, 0, sizeof(*dl));
        memcpy(dl->infohash, infohash, 20);
        strncpy(dl->name, t->name ? t->name : "", sizeof(dl->name) - 1);
        strncpy(dl->data_dir, d->config.data_dir, sizeof(dl->data_dir) - 1);
        strncpy(dl->filepath, filepath, sizeof(dl->filepath) - 1);
        dl->total_size = t->total_size;
        dl->num_pieces = t->piece_size > 0 ? (uint32_t)((t->total_size + t->piece_size - 1) / t->piece_size) : 0;
        dl->active = 1;
        dl->is_seed = 1;
        dl->last_announce = time(NULL);
        dl->seeded_since = time(NULL);

        /* Create pieces info from torrent */
        uint32_t ps = t->piece_size > 0 ? t->piece_size : P2PP_PIECE_SIZE;
        dl->info = bt_pieces_info_create(ps, t->total_size,
                                          (const uint8_t *)t->pieces,
                                          dl->num_pieces);
        if (dl->info) {
            /* Mark all pieces as have (we're seeding) */
            dl->pieces = bt_piece_state_create(dl->num_pieces);
            if (dl->pieces) {
                for (uint32_t i = 0; i < dl->num_pieces; i++)
                    bt_piece_state_set(dl->pieces, i);
            }
        }

        d->download_count++;
        P2PP_INFO("seeding torrent: %s (%02x%02x...) %"PRIu64" bytes, %u pieces",
                  dl->name, infohash[0], infohash[1],
                  (uint64_t)t->total_size, dl->num_pieces);

        /* Store info dict (metadata) for BEP-9 serving */
        {
            size_t meta_len = 0;
            char *meta = bt_torrent_encode_info(t, &meta_len);
            if (meta && meta_len > 0) {
                dl->info_dict = (uint8_t *)meta;
                dl->info_dict_len = meta_len;
                P2PP_DEBUG("stored metadata: %zu bytes for BEP-9 serving", meta_len);
            }
        }

        /* Save to SQLite for persistence */
        {
            uint8_t have_bytes[256];
            memset(have_bytes, 0xff, sizeof(have_bytes));
            p2pp_store_save_torrent(d->store, infohash, dl->name,
                                    dl->filepath, have_bytes, dl->num_pieces,
                                    dl->info_dict, (int)dl->info_dict_len);
        }

        /* Announce to DHT */
        daemon_dht_search(d, infohash, d->config.listen_port);
        /* Notify connected contacts immediately (new media/post). */
        announce_seeds_now(d);
    }

    bt_torrent_destroy(t);
    return 0;
}

int p2pp_torrent_seed(p2pp_daemon_t *d, const char *magnet,
                      const char *data_dir, p2pp_progress_cb *cb, void *ud)
{
    if (!d || !magnet) return -1;

    /* Parse infohash from magnet link */
    uint8_t infohash[20] = {0};
    const char *ih = strstr(magnet, "xt=urn:btih:");
    if (!ih) return -1;
    ih += 12;

    if (strlen(ih) >= 40) {
        for (int i = 0; i < 20; i++) {
            unsigned int byte;
            if (sscanf(ih + i * 2, "%2x", &byte) != 1) return -1;
            infohash[i] = (uint8_t)byte;
        }
    }

    int slot = find_download_slot(d);
    if (slot < 0) return -1;

    p2pp_download_t *dl = &d->downloads[slot];
    memset(dl, 0, sizeof(*dl));
    memcpy(dl->infohash, infohash, 20);
    strncpy(dl->data_dir, data_dir ? data_dir : d->config.data_dir,
            sizeof(dl->data_dir) - 1);
    dl->progress_cb = cb;
    dl->progress_userdata = ud;
    dl->active = 1;
    dl->is_seed = 1;
    d->download_count++;

    /* Announce to DHT */
    daemon_dht_search(d, infohash, d->config.listen_port);

    P2PP_INFO("seeding: %02x%02x%02x%02x...", infohash[0], infohash[1],
              infohash[2], infohash[3]);
    return 0;
}

int p2pp_set_mse_enabled(p2pp_daemon_t *d, int enabled)
{
    d->mse_enabled = enabled;
    if (enabled) {
        mse_init(&d->mse_state);
        mse_generate_keypair(&d->mse_state);
    }
    return 0;
}

int p2pp_daemon_get_network_stats(const p2pp_daemon_t *d,
                                  p2pp_network_stats_t *out)
{
    if (!d || !out)
        return -1;
    memset(out, 0, sizeof(*out));
    out->utp_enabled = d->utp_ctx != NULL;
    out->utp_shared_dht = d->utp_shared_dht;
    out->dht_read_only = d->config.dht_read_only;
    out->listen_port = d->config.listen_port;
    out->dht_port = d->config.dht_port;
    uint32_t active = 0;
    for (const p2pp_utp_link_t *l = d->utp_links; l; l = l->next)
        if (!l->closing)
            active++;
    out->utp_active_links = active;
    out->utp_connects = d->net_utp_connects;
    out->utp_accepts = d->net_utp_accepts;
    out->utp_fallbacks = d->net_utp_fallbacks;
    out->holepunch_rendezvous = d->net_holepunch_rendezvous;
    out->holepunch_connects = d->net_holepunch_connects;
    out->holepunch_errors = d->net_holepunch_errors;
    return 0;
}

int p2pp_get_peer_count(p2pp_daemon_t *d)
{
    return d->peer_count;
}

const uint8_t *p2pp_daemon_get_identity_pk(const p2pp_daemon_t *d)
{
    return d ? d->identity_pk : NULL;
}

const uint8_t *p2pp_daemon_get_root_pk(const p2pp_daemon_t *d)
{
    return d ? d->root_pk : NULL;
}

const uint8_t *p2pp_daemon_get_device_pk(const p2pp_daemon_t *d)
{
    return d ? d->device_pk : NULL;
}

int p2pp_daemon_get_device_cert_token(const p2pp_daemon_t *d,
                                      char *out, size_t out_len)
{
    if (!d || !out || out_len == 0) return -1;
    if (!d->device_cert_token[0]) return -1;
    size_t len = strlen(d->device_cert_token);
    if (len >= out_len) return -1;
    memcpy(out, d->device_cert_token, len + 1);
    return 0;
}

int p2pp_daemon_is_delegated_device(const p2pp_daemon_t *d)
{
    return d ? d->delegated_device : 0;
}

int p2pp_daemon_has_root_key(const p2pp_daemon_t *d)
{
    return d ? d->has_root_key : 0;
}

int p2pp_daemon_should_sign_v4(const p2pp_daemon_t *d)
{
    /* Always sign chat messages: unsigned primary-device messages could be
       relayed through the outbox and spoofed by any forwarding peer. */
    return d != NULL ? 1 : 0;
}

size_t p2pp_daemon_root_chain_count(const p2pp_daemon_t *d)
{
    return d ? d->root_chain_count : 0;
}

int p2pp_daemon_root_chain_token(const p2pp_daemon_t *d, size_t index,
                                 char *out, size_t out_len)
{
    if (!d || !out || out_len == 0 || index >= d->root_chain_count)
        return -1;
    size_t len = strlen(d->root_chain_tokens[index]);
    if (len >= out_len) return -1;
    memcpy(out, d->root_chain_tokens[index], len + 1);
    return 0;
}

int p2pp_daemon_sign_root(p2pp_daemon_t *d, const unsigned char *msg,
                          size_t len, unsigned char sig[64])
{
    if (!d || !msg || !sig || !d->has_root_key) return -1;
    if (crypto_sign_detached(sig, NULL, msg, len, d->root_sk) != 0)
        return -1;
    return 0;
}

int p2pp_daemon_sign_device_cert(p2pp_daemon_t *d,
                                 const uint8_t device_pk[32],
                                 const char *name, const char *kind,
                                 const char *capabilities,
                                 uint64_t issued_at, uint64_t expires_at,
                                 char *out_token, size_t out_cap)
{
    if (!d || !device_pk || !out_token || out_cap == 0)
        return -1;
    if (!d->has_root_key)
        return -2;
    uint64_t now = (uint64_t)time(NULL);
    if (issued_at == 0) issued_at = now;
    if (expires_at == 0)
        expires_at = issued_at + P2PP_DEVICE_CERT_DEFAULT_LIFETIME;
    if (expires_at <= issued_at ||
        expires_at - issued_at > P2PP_DEVICE_CERT_MAX_LIFETIME)
        return -3;
    p2pp_device_cert_t cert;
    if (daemon_build_device_cert(d, device_pk, name, kind, capabilities,
                                 issued_at, expires_at, &cert) != 0)
        return -4;
    const char *reason = NULL;
    if (!p2pp_device_cert_verify(&cert, now, P2PP_CLOCK_SKEW_SECONDS, &reason))
        return -5;
    char *token = p2pp_device_cert_to_token(&cert);
    if (!token) return -6;
    size_t len = strlen(token);
    if (len >= out_cap) {
        free(token);
        return -7;
    }
    memcpy(out_token, token, len + 1);
    free(token);
    return 0;
}

int p2pp_daemon_rotate_root(p2pp_daemon_t *d, uint64_t now,
                            const char *reason,
                            char *out_rotation_token, size_t out_cap)
{
    if (!d || !out_rotation_token || out_cap == 0 || !d->has_root_key)
        return -1;
    if (d->root_chain_count >= P2PP_MAX_ROOT_CHAIN)
        return -2;
    if (now == 0) now = (uint64_t)time(NULL);
    char clean_reason[32];
    snprintf(clean_reason, sizeof(clean_reason), "%s",
             (reason && reason[0]) ? reason : "planned");

    uint8_t new_seed[32];
    uint8_t new_pk[32];
    uint8_t new_sk[64];
    randombytes_buf(new_seed, sizeof(new_seed));
    crypto_sign_seed_keypair(new_pk, new_sk, new_seed);

    p2pp_root_rotation_t rot;
    memset(&rot, 0, sizeof(rot));
    memcpy(rot.identity_pk, d->identity_pk, 32);
    rot.seq = (uint64_t)d->root_chain_count + 1;
    snprintf(rot.prev_root_alg, sizeof(rot.prev_root_alg), "%s", P2PP_ALG_ED25519);
    memcpy(rot.prev_root_pk, d->root_pk, 32);
    snprintf(rot.new_root_alg, sizeof(rot.new_root_alg), "%s", P2PP_ALG_ED25519);
    memcpy(rot.new_root_pk, new_pk, 32);
    rot.issued_at = now;
    rot.effective_at = now;
    rot.new_not_after = now + P2PP_ROOT_KEY_DEFAULT_LIFETIME;
    rot.old_retire_at = now + 90ULL * 86400ULL;
    if (rot.old_retire_at > rot.new_not_after)
        rot.old_retire_at = rot.new_not_after;
    snprintf(rot.reason, sizeof(rot.reason), "%s", clean_reason);
    if (p2pp_root_rotation_sign(&rot, d->root_sk, new_sk) != 0) {
        sodium_memzero(new_seed, sizeof(new_seed));
        sodium_memzero(new_sk, sizeof(new_sk));
        return -3;
    }
    char *rot_token = p2pp_root_rotation_to_token(&rot);
    if (!rot_token) {
        sodium_memzero(new_seed, sizeof(new_seed));
        sodium_memzero(new_sk, sizeof(new_sk));
        return -4;
    }
    if (strlen(rot_token) >= out_cap) {
        free(rot_token);
        sodium_memzero(new_seed, sizeof(new_seed));
        sodium_memzero(new_sk, sizeof(new_sk));
        return -5;
    }
    size_t new_chain_count = d->root_chain_count + 1;
    /* Validate before mutating persisted state. */
    snprintf(d->root_chain_tokens[d->root_chain_count], 1024, "%s", rot_token);
    d->root_chain_count = new_chain_count;
    daemon_rebuild_chain_csv(d);
    if (daemon_verify_loaded_root_chain(d, d->identity_pk, new_pk) != 0) {
        d->root_chain_count--;
        d->root_chain_tokens[d->root_chain_count][0] = '\0';
        daemon_rebuild_chain_csv(d);
        free(rot_token);
        sodium_memzero(new_seed, sizeof(new_seed));
        sodium_memzero(new_sk, sizeof(new_sk));
        return -6;
    }
    memcpy(d->root_seed, new_seed, 32);
    memcpy(d->root_pk, new_pk, 32);
    memcpy(d->root_sk, new_sk, 64);
    sodium_memzero(new_seed, sizeof(new_seed));
    sodium_memzero(new_sk, sizeof(new_sk));
    char root_seed_path[600];
    snprintf(root_seed_path, sizeof(root_seed_path), "%s/root.seed",
             d->config.data_dir);
    if (daemon_save_seed(d, "root.seed", root_seed_path, d->root_seed) != 0 ||
        daemon_save_root_chain_file(d) != 0) {
        free(rot_token);
        return -7;
    }
    if (daemon_ensure_primary_cert(d, "Primary device", 1) != 0) {
        free(rot_token);
        return -8;
    }
    memcpy(out_rotation_token, rot_token, strlen(rot_token) + 1);
    free(rot_token);
    P2PP_INFO("root key rotated: seq=%zu new_root=%02x%02x%02x%02x",
              d->root_chain_count, d->root_pk[0], d->root_pk[1],
              d->root_pk[2], d->root_pk[3]);
    return 0;
}

int p2pp_daemon_export_identity_backup(const p2pp_daemon_t *d,
                                       const char *passphrase,
                                       char *out_token, size_t out_cap)
{
    if (!d || !passphrase || !passphrase[0] || !out_token || out_cap == 0)
        return -1;
    if (!d->has_root_key) return -2;
    char *token = p2pp_identity_backup_export(d->root_seed, passphrase);
    if (!token) return -3;
    size_t len = strlen(token);
    if (len >= out_cap) {
        free(token);
        return -4;
    }
    memcpy(out_token, token, len + 1);
    free(token);
    return 0;
}

int p2pp_daemon_export_identity_recovery(const p2pp_daemon_t *d,
                                         const char *passphrase,
                                         char *out_token, size_t out_cap)
{
    if (!d || !passphrase || !passphrase[0] || !out_token || out_cap == 0)
        return -1;
    if (!d->has_root_key) return -2;
    char *token = p2pp_identity_recovery_export(d->identity_seed, d->root_seed,
                                                passphrase);
    if (!token) return -3;
    size_t len = strlen(token);
    if (len >= out_cap) {
        free(token);
        return -4;
    }
    memcpy(out_token, token, len + 1);
    free(token);
    return 0;
}

int p2pp_daemon_open_device_sealed(const p2pp_daemon_t *d,
                                   const uint8_t *cipher, size_t cipher_len,
                                   uint8_t **plain_out, size_t *plain_len)
{
    if (!d || !cipher || !plain_out || !plain_len) return -1;
    if (sodium_init() < 0) return -2;
    if (cipher_len < crypto_box_SEALBYTES) return -3;
    uint8_t curve_sk[crypto_box_SECRETKEYBYTES];
    uint8_t curve_pk[crypto_box_PUBLICKEYBYTES];
    if (crypto_sign_ed25519_sk_to_curve25519(curve_sk, d->device_sk) != 0)
        return -4;
    crypto_scalarmult_curve25519_base(curve_pk, curve_sk);
    size_t out_len = cipher_len - crypto_box_SEALBYTES;
    uint8_t *plain = malloc(out_len ? out_len : 1);
    if (!plain) {
        sodium_memzero(curve_sk, sizeof(curve_sk));
        return -5;
    }
    if (crypto_box_seal_open(plain, cipher, cipher_len,
                             curve_pk, curve_sk) != 0) {
        sodium_memzero(curve_sk, sizeof(curve_sk));
        free(plain);
        return -6;
    }
    sodium_memzero(curve_sk, sizeof(curve_sk));
    *plain_out = plain;
    *plain_len = out_len;
    return 0;
}

int p2pp_daemon_create_rotation_witness(p2pp_daemon_t *d,
                                        const char *rotation_token,
                                        uint64_t issued_at,
                                        char *out_token, size_t out_cap)
{
    if (!d || !rotation_token || !out_token || out_cap == 0) return -1;
    if (!d->has_root_key) return -2;
    p2pp_root_rotation_t rotation;
    if (p2pp_root_rotation_from_token(rotation_token, &rotation) != 0)
        return -3;
    p2pp_rotation_witness_t witness;
    if (p2pp_rotation_witness_create(&witness, &rotation, d->identity_pk,
                                     d->root_sk, issued_at) != 0)
        return -4;
    char *token = p2pp_rotation_witness_to_token(&witness);
    if (!token) return -5;
    size_t len = strlen(token);
    if (len >= out_cap) {
        free(token);
        return -6;
    }
    memcpy(out_token, token, len + 1);
    free(token);
    return 0;
}

static int daemon_connect_ip_ex(p2pp_daemon_t *d, const uint8_t ip[16],
                                int ip_len, uint16_t port,
                                const uint8_t infohash[20], int allow_utp)
{
    if (!d || !ip || !infohash || port == 0 ||
        (ip_len != 4 && ip_len != 16))
        return -1;

    if (allow_utp && d->config.utp_enabled && d->utp_ctx) {
        if (daemon_utp_start_connect(d, ip, ip_len, port, infohash) == 0)
            return 0;
    }

    int slot = find_peer_slot(d);
    if (slot < 0) {
        P2PP_ERROR("no peer slot available");
        return -1;
    }

    int family = ip_len == 4 ? AF_INET : AF_INET6;
    int fd = socket(family, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    int flags = 1;
    ioctl(fd, FIONBIO, &flags);

    struct sockaddr_storage addr;
    socklen_t addrlen;
    memset(&addr, 0, sizeof(addr));
    if (ip_len == 4) {
        struct sockaddr_in *sa = (struct sockaddr_in *)&addr;
        sa->sin_family = AF_INET;
        sa->sin_port = htons(port);
        memcpy(&sa->sin_addr, ip, 4);
        addrlen = sizeof(*sa);
    } else {
        struct sockaddr_in6 *sa6 = (struct sockaddr_in6 *)&addr;
        sa6->sin6_family = AF_INET6;
        sa6->sin6_port = htons(port);
        memcpy(&sa6->sin6_addr, ip, 16);
        addrlen = sizeof(*sa6);
    }

    if (connect(fd, (struct sockaddr *)&addr, addrlen) < 0) {
        if (errno != EINPROGRESS) {
            close(fd);
            return -1;
        }
    }

    p2pp_bt_peer_t *peer = bt_peer_create(fd, infohash, 0);
    if (!peer) {
        close(fd);
        return -1;
    }

    memcpy(peer->remote_ip, ip, (size_t)ip_len);
    peer->remote_ip_len = ip_len;
    peer->remote_port = port;

    d->peers[slot] = peer;
    d->peer_count++;

    uint8_t our_peer_id[20];
    randombytes_buf(our_peer_id, 20);
    memcpy(our_peer_id, "-p2pp", 5);
    bt_peer_send_handshake(peer, our_peer_id);
    peer->state = BT_STATE_HANDSHAKE_RECV;

    p2pp_event_loop_add(d->loop, fd,
                        P2PP_EV_READ |
                        (peer->send_len > 0 ? P2PP_EV_WRITE : 0),
                        on_peer_data, d);

    char ipstr[INET6_ADDRSTRLEN];
    char endpoint[160];
    if (p2pp_format_ip(ip, ip_len, ipstr, sizeof(ipstr)) == 0 &&
        p2pp_format_host_port(ipstr, port, endpoint, sizeof(endpoint)) == 0)
        P2PP_INFO("connecting to %s (fd=%d)", endpoint, fd);
    else
        P2PP_INFO("connecting to port %u (fd=%d)", (unsigned)port, fd);
    return 0;
}

static int daemon_connect_ip(p2pp_daemon_t *d, const uint8_t ip[16],
                             int ip_len, uint16_t port,
                             const uint8_t infohash[20])
{
    return daemon_connect_ip_ex(d, ip, ip_len, port, infohash, 1);
}

int p2pp_connect_peer(p2pp_daemon_t *d, const char *ip, uint16_t port,
                      const uint8_t infohash[20])
{
    if (!ip || !infohash)
        return -1;
    uint8_t bytes[16];
    int len = 0;
    if (p2pp_parse_ip(ip, bytes, &len) != 0)
        return -1;
    return daemon_connect_ip(d, bytes, len, port, infohash);
}

static int daemon_connect_host(p2pp_daemon_t *d, const char *host,
                               uint16_t port, const uint8_t infohash[20])
{
    if (!d || !host || !host[0] || port == 0 || !infohash)
        return -1;

    uint8_t bytes[16];
    int len = 0;
    if (p2pp_parse_ip(host, bytes, &len) == 0)
        return daemon_connect_ip(d, bytes, len, port, infohash);

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo *res = NULL;
    char port_str[16];
    snprintf(port_str, sizeof(port_str), "%u", (unsigned)port);
    if (getaddrinfo(host, port_str, &hints, &res) != 0 || !res)
        return -1;

    int rc = -1;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        if (ai->ai_family == AF_INET && ai->ai_addrlen >= sizeof(struct sockaddr_in)) {
            const struct sockaddr_in *sa =
                (const struct sockaddr_in *)ai->ai_addr;
            memcpy(bytes, &sa->sin_addr, 4);
            len = 4;
        } else if (ai->ai_family == AF_INET6 &&
                   ai->ai_addrlen >= sizeof(struct sockaddr_in6)) {
            const struct sockaddr_in6 *sa6 =
                (const struct sockaddr_in6 *)ai->ai_addr;
            memcpy(bytes, &sa6->sin6_addr, 16);
            len = 16;
        } else {
            continue;
        }
        if (daemon_connect_ip(d, bytes, len, port, infohash) == 0) {
            rc = 0;
            break;
        }
    }
    freeaddrinfo(res);
    return rc;
}

int p2pp_daemon_get_peer_endpoint(const p2pp_daemon_t *d, const uint8_t pk[32],
                                  char *host_out, size_t host_len,
                                  uint16_t *port_out)
{
    if (!d || !pk || !host_out || host_len == 0 || !port_out)
        return -1;
    for (int i = 0; i < MAX_PEERS; i++) {
        const p2pp_bt_peer_t *peer = d->peers[i];
        if (!peer || !peer->remote_pk_valid ||
            (peer->remote_ip_len != 4 && peer->remote_ip_len != 16) ||
            memcmp(peer->remote_pk, pk, 32) != 0)
            continue;
        int port = peer->remote_listen_port > 0 ? peer->remote_listen_port
                                                : peer->remote_port;
        if (port <= 0 || port > 65535)
            continue;
        if (p2pp_format_ip(peer->remote_ip, peer->remote_ip_len,
                           host_out, host_len) != 0)
            continue;
        *port_out = (uint16_t)port;
        return 0;
    }
    int best = -1;
    for (int i = 0; i < P2PP_DISC_MAX; i++) {
        if (!d->peer_endpoints[i].valid || d->peer_endpoints[i].port == 0 ||
            memcmp(d->peer_endpoints[i].identity_pk, pk, 32) != 0)
            continue;
        if (d->peer_endpoints[i].ip_len != 4 &&
            d->peer_endpoints[i].ip_len != 16)
            continue;
        if (best < 0 ||
            d->peer_endpoints[i].seen > d->peer_endpoints[best].seen)
            best = i;
    }
    if (best >= 0 &&
        p2pp_format_ip(d->peer_endpoints[best].ip,
                       d->peer_endpoints[best].ip_len,
                       host_out, host_len) == 0) {
        *port_out = d->peer_endpoints[best].port;
        return 0;
    }
    return -1;
}

int p2pp_daemon_connect_contact_addr(p2pp_daemon_t *d, const uint8_t pk[32],
                                     const char *host, uint16_t port)
{
    if (!d || !pk || !host || !host[0] || port == 0)
        return -1;

    uint8_t ih[20];
    identity_hash(pk, ih);
    return daemon_connect_host(d, host, port, ih);
}

int p2pp_daemon_holepunch_via(p2pp_daemon_t *d, const uint8_t relay_pk[32],
                              const char *target_host, uint16_t target_port)
{
    if (!d || !relay_pk || !target_host || !target_host[0] ||
        target_port == 0 || !d->utp_ctx)
        return -1;
    uint8_t ip[16];
    int ip_len = 0;
    if (p2pp_parse_ip(target_host, ip, &ip_len) != 0)
        return -1;
    p2pp_bt_peer_t *relay = NULL;
    for (int i = 0; i < MAX_PEERS; i++) {
        p2pp_bt_peer_t *peer = d->peers[i];
        if (peer && peer->remote_pk_valid &&
            memcmp(peer->remote_pk, relay_pk, 32) == 0 &&
            peer->ut_holepunch_id > 0) {
            relay = peer;
            break;
        }
    }
    if (!relay)
        return -1;
    daemon_send_holepunch_msg(d, relay, 0x00, ip, ip_len, target_port, 0);
    return 0;
}

int p2pp_daemon_announce_endpoint(p2pp_daemon_t *d, const uint8_t pk[32],
                                  uint16_t port)
{
    if (!d || !pk || port == 0)
        return -1;
    uint8_t ih[20];
    identity_hash(pk, ih);
    P2PP_INFO("DHT assist: announcing %02x%02x%02x%02x... at TCP port %u",
              pk[0], pk[1], pk[2], pk[3], (unsigned)port);
    if (daemon_dht_search(d, ih, (int)port) < 0)
        return -1;
    return 0;
}

int p2pp_daemon_has_peer_identity(const p2pp_daemon_t *d,
                                  const uint8_t identity_pk[32])
{
    if (!d || !identity_pk)
        return 0;
    for (int i = 0; i < MAX_PEERS; i++) {
        const p2pp_bt_peer_t *peer = d->peers[i];
        if (peer && peer->remote_pk_valid &&
            memcmp(peer->remote_pk, identity_pk, 32) == 0)
            return 1;
    }
    return 0;
}

int p2pp_daemon_sign(p2pp_daemon_t *d, const unsigned char *msg, size_t len,
                     unsigned char sig[64])
{
    if (!d || !msg || !sig) return -1;
    crypto_sign_detached(sig, NULL, msg, len, d->device_sk);
    return 0;
}

int p2pp_daemon_regenerate_identity(p2pp_daemon_t *d)
{
    if (!d) return -1;
    if (!d->has_root_key) {
        P2PP_WARN("identity regeneration requires the root identity on the primary device");
        return -1;
    }

    randombytes_buf(d->identity_seed, 32);
    uint8_t identity_sk[64];
    crypto_sign_seed_keypair(d->identity_pk, identity_sk, d->identity_seed);
    memcpy(d->device_pk, d->identity_pk, 32);
    memcpy(d->device_sk, identity_sk, 64);
    memcpy(d->root_seed, d->identity_seed, 32);
    memcpy(d->root_pk, d->identity_pk, 32);
    memcpy(d->root_sk, identity_sk, 64);
    sodium_memzero(identity_sk, sizeof(identity_sk));
    d->root_chain_count = 0;
    d->root_chain_tokens[0][0] = '\0';
    daemon_rebuild_chain_csv(d);

    char seed_path[512];
    snprintf(seed_path, sizeof(seed_path), "%s/identity.seed",
             d->config.data_dir);
    if (daemon_save_seed(d, "identity.seed", seed_path,
                         d->identity_seed) != 0) {
        P2PP_ERROR("failed to save identity seed: %s", seed_path);
        return -1;
    }
    char root_seed_path[600];
    snprintf(root_seed_path, sizeof(root_seed_path), "%s/root.seed",
             d->config.data_dir);
    if (daemon_save_seed(d, "root.seed", root_seed_path,
                         d->root_seed) != 0 ||
        daemon_save_root_chain_file(d) != 0) {
        P2PP_ERROR("failed to save root identity state");
        return -1;
    }
    if (daemon_ensure_primary_cert(d, "Primary device", 1) != 0)
        return -1;

    P2PP_INFO("identity regenerated and saved to %s", seed_path);
    return 0;
}

const char *p2pp_daemon_get_profile_name(const p2pp_daemon_t *d)
{
    return d ? d->profile_name : NULL;
}

int p2pp_daemon_set_profile_name(p2pp_daemon_t *d, const char *name)
{
    if (!d) return -1;
    strncpy(d->profile_name, name ? name : "", sizeof(d->profile_name) - 1);
    d->profile_name[sizeof(d->profile_name) - 1] = '\0';

    char name_path[512];
    snprintf(name_path, sizeof(name_path), "%s/profile_name",
             d->config.data_dir);
    FILE *nf = fopen(name_path, "w");
    if (nf) {
        fprintf(nf, "%s", d->profile_name);
        fclose(nf);
    }
    return 0;
}

/* Auto-share: create and seed a torrent for a file, unless we already
   share that exact path. */
static void auto_share_add_file(p2pp_daemon_t *d, const char *path)
{
    size_t dirlen = strlen(d->config.data_dir);
    if (dirlen > 0 && strncmp(path, d->config.data_dir, dirlen) == 0)
        return;

    for (int i = 0; i < MAX_DOWNLOADS; i++) {
        if (d->downloads[i].active &&
            strcmp(d->downloads[i].filepath, path) == 0)
            return;
    }

    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    if (!base[0] || base[0] == '.') return;

    char magnet[512] = {0};
    if (p2pp_torrent_create(d, path, base, magnet, sizeof(magnet)) == 0)
        P2PP_INFO("auto-shared: %s", base);
}

static void auto_share_scan_dir(p2pp_daemon_t *d, const char *dir, int depth)
{
    if (depth > 8) return;
    DIR *dp = opendir(dir);
    if (!dp) return;

    struct dirent *de;
    while ((de = readdir(dp)) != NULL) {
        if (de->d_name[0] == '.') continue;

        char path[1280];
        snprintf(path, sizeof(path), "%s/%s", dir, de->d_name);

        struct stat st;
        if (stat(path, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            if (d->auto_share_recursive)
                auto_share_scan_dir(d, path, depth + 1);
        } else if (S_ISREG(st.st_mode) && st.st_size > 0) {
            auto_share_add_file(d, path);
        }
    }
    closedir(dp);
}

static void auto_share_scan(p2pp_daemon_t *d)
{
    if (!d->auto_share_enabled || !d->auto_share_folder[0])
        return;
    auto_share_scan_dir(d, d->auto_share_folder, 0);
}

static void auto_share_save(p2pp_daemon_t *d)
{
    char path[600];
    snprintf(path, sizeof(path), "%s/autoshare.conf", d->config.data_dir);
    FILE *f = fopen(path, "w");
    if (!f) return;
    fprintf(f, "enabled=%d\nrecursive=%d\nfolder=%s\n",
            d->auto_share_enabled ? 1 : 0,
            d->auto_share_recursive ? 1 : 0,
            d->auto_share_folder);
    fclose(f);
}

static void auto_share_load(p2pp_daemon_t *d)
{
    char path[600];
    snprintf(path, sizeof(path), "%s/autoshare.conf", d->config.data_dir);
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[1200];
    while (fgets(line, sizeof(line), f)) {
        size_t n = strlen(line);
        while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r'))
            line[--n] = '\0';
        if (strncmp(line, "enabled=", 8) == 0)
            d->auto_share_enabled = atoi(line + 8);
        else if (strncmp(line, "recursive=", 10) == 0)
            d->auto_share_recursive = atoi(line + 10);
        else if (strncmp(line, "folder=", 7) == 0)
            snprintf(d->auto_share_folder,
                     sizeof(d->auto_share_folder), "%s", line + 7);
    }
    fclose(f);
}

/* Publish this node's current record as a BEP-46 mutable item keyed by
   our identity.  Because the sequence number increases, consumers always
   see the latest address even though the TCP port changes each start. */
static void publish_identity_item(p2pp_daemon_t *d, uint64_t seq)
{
    bencode_t *dict = bencode_new_dict();
    if (!dict) return;

    /* Reachable "ip:port" addresses: the primary LAN address (works
       without NAT hairpin) and the external address.  Other interfaces
       such as docker or VPN bridges are intentionally omitted. */
    char addrs[512];
    build_local_addrs(d, addrs, sizeof(addrs));

    if (addrs[0])
        bencode_dict_insert(dict, "addrs",
                            bencode_new_string(addrs, strlen(addrs)));

    snprintf(d->published_addrs, sizeof(d->published_addrs), "%s", addrs);
    d->published_conn = d->conn_status;
    d->published_valid = 1;

    if (d->profile_infohash_valid)
        bencode_dict_insert(dict, "ih",
            bencode_new_string((const char *)d->profile_infohash, 20));

    bencode_dict_insert(dict, "port",
        bencode_new_int((int64_t)d->config.listen_port));
    bencode_dict_insert(dict, "conn",
        bencode_new_int((int64_t)d->conn_status));
    bencode_dict_insert(dict, "identity",
        bencode_new_string((const char *)d->identity_pk, 32));

    size_t len = 0;
    char *enc = bencode_encode(dict, &len);
    bencode_free(dict);
    if (!enc) return;

    P2PP_DEBUG("bep46: publishing identity record addrs=%s conn=%d",
               addrs[0] ? addrs : "?", d->conn_status);

    dht_put_mutable(NULL, 0, (const unsigned char *)enc, (int)len,
                    (long long)seq, d->device_sk);
    bencode_encode_free(enc);
}

/* Republish the identity record when the network changes (roaming
   between Wi-Fi and mobile, VPN up/down, NAT mapping gained/lost). */
static void maybe_republish_on_network_change(p2pp_daemon_t *d)
{
    char addrs[512];
    build_local_addrs(d, addrs, sizeof(addrs));

    int conn = d->conn_status;
    const char *ext = d->upnp ? p2pp_upnp_external_ip(d->upnp) : NULL;
    if (conn == 1 && (!ext || !ext[0]))
        conn = 0;

    int addr_changed = !d->published_valid ||
        strcmp(addrs, d->published_addrs) != 0;
    int conn_changed = !d->published_valid || conn != d->published_conn;

    if (!addr_changed && !conn_changed)
        return;

    P2PP_INFO("network change: addrs=%s conn=%d (was conn=%d)",
              addrs[0] ? addrs : "?", conn,
              d->published_valid ? d->published_conn : -1);

    d->conn_status = conn;
    uint64_t seq = (uint64_t)time(NULL);
    d->profile_seq = seq;
    publish_identity_item(d, seq);

    /* Re-announce our identity/device hashes so contacts can find the new address. */
    uint8_t pkh[20];
    identity_hash(d->identity_pk, pkh);
    daemon_dht_search(d, pkh, d->config.listen_port);
    if (memcmp(d->device_pk, d->identity_pk, 32) != 0) {
        identity_hash(d->device_pk, pkh);
        daemon_dht_search(d, pkh, d->config.listen_port);
    }
}

int p2pp_daemon_publish_profile(p2pp_daemon_t *d, uint64_t seq,
                                char *magnet_out, size_t magnet_len)
{
    if (!d) return -1;
    if (magnet_out && magnet_len > 0) magnet_out[0] = 0;
    if (!d->has_root_key) {
        P2PP_WARN("profile publishing requires the root identity on the primary device");
        return -2;
    }

    /* Build bencoded profile value: d4:name<name>2:pk32<sk>3:seqi<seq>e */
    size_t name_len = strlen(d->profile_name);
    size_t vlen = 8 + name_len + 4 + 32 + 8 + 20;
    uint8_t *v = malloc(vlen);
    if (!v) return -1;

    size_t pos = 0;
    v[pos++] = 'd';
    v[pos++] = '4'; v[pos++] = ':';
    v[pos++] = 'n'; v[pos++] = 'a'; v[pos++] = 'm'; v[pos++] = 'e';
    char name_len_str[16];
    int nls = snprintf(name_len_str, sizeof(name_len_str), "%zu", name_len);
    memcpy(v + pos, name_len_str, nls); pos += nls;
    v[pos++] = ':';
    memcpy(v + pos, d->profile_name, name_len); pos += name_len;
    v[pos++] = '2'; v[pos++] = ':';
    v[pos++] = 'p'; v[pos++] = 'k';
    v[pos++] = '3'; v[pos++] = '2'; v[pos++] = ':';
    memcpy(v + pos, d->identity_pk, 32); pos += 32;
    v[pos++] = 'e';

    int ret = p2pp_bep44_put_mutable(d->bep44_store, d->device_sk,
                                      v, pos, seq, NULL, 0);
    free(v);

    if (ret == 0) {
        P2PP_INFO("profile published (seq=%lu)", (unsigned long)seq);

        /* Create a torrent for the profile so others can download it */
        char profile_file[512];
        snprintf(profile_file, sizeof(profile_file), "%s/profile.dat",
                 d->config.data_dir);
        FILE *pf = fopen(profile_file, "wb");
        if (pf) {
            fprintf(pf, "d4:name%zu:%s2:pk32:", name_len, d->profile_name);
            fwrite(d->identity_pk, 1, 32, pf);
            fprintf(pf, "e");
            fclose(pf);

            /* Drop any previous profile torrent so we do not keep
               seeding an outdated profile. */
            for (int i = 0; i < MAX_DOWNLOADS; i++) {
                if (d->downloads[i].active &&
                    strcmp(d->downloads[i].name, "profile") == 0) {
                    uint8_t old_ih[20];
                    memcpy(old_ih, d->downloads[i].infohash, 20);
                    p2pp_daemon_remove_torrent(d, old_ih, 0);
                }
            }

            if (p2pp_torrent_create(d, profile_file, "profile",
                                    magnet_out, magnet_len) == 0 &&
                magnet_out && magnet_out[0]) {
                uint8_t ih[20];
                char pname[128];
                if (p2pp_parse_magnet(magnet_out, ih, pname,
                                      sizeof(pname)) == 0) {
                    memcpy(d->profile_infohash, ih, 20);
                    d->profile_infohash_valid = 1;
                    d->profile_seq = seq;
                    publish_identity_item(d, seq);
                    P2PP_INFO("profile record published (bep46)");
                }
            }
        }
    }
    return ret;
}

int p2pp_daemon_get_profile_magnet(p2pp_daemon_t *d, char *magnet_out,
                                   size_t magnet_len)
{
    if (!d || !magnet_out || magnet_len == 0) return -1;
    magnet_out[0] = '\0';
    if (!d->profile_infohash_valid) return -1;

    const char *name = d->profile_name[0] ? d->profile_name : "profile";
    bt_magnet_link(d->profile_infohash, name, magnet_out, magnet_len);
    return magnet_out[0] ? 0 : -1;
}

int p2pp_daemon_remove_torrent(p2pp_daemon_t *d, const uint8_t infohash[20],
                               int delete_file)
{
    if (!d || !infohash) return -1;

    int slot = find_download(d, infohash);
    if (slot < 0) return -1;

    p2pp_download_t *dl = &d->downloads[slot];
    char path[1024];
    char name[256];
    snprintf(path, sizeof(path), "%s", dl->filepath);
    snprintf(name, sizeof(name), "%s", dl->name);

    int was_profile = d->profile_infohash_valid &&
        memcmp(d->profile_infohash, infohash, 20) == 0;

    /* Disconnect peers that belong to this torrent. */
    for (int i = 0; i < MAX_PEERS; i++) {
        p2pp_bt_peer_t *peer = d->peers[i];
        if (peer && memcmp(peer->infohash, infohash, 20) == 0) {
            daemon_destroy_peer(d, peer);
            d->peers[i] = NULL;
            if (d->peer_count > 0) d->peer_count--;
        }
    }

    bt_piece_state_destroy(dl->pieces);
    bt_pieces_info_destroy(dl->info);
    free(dl->info_dict);
    if (dl->meta_fetch)
        p2pp_meta_fetch_destroy(dl->meta_fetch);
    memset(dl, 0, sizeof(*dl));

    if (d->download_count > 0) d->download_count--;

    p2pp_store_remove_torrent(d->store, infohash);
    if (was_profile) d->profile_infohash_valid = 0;

    P2PP_INFO("removed torrent %s (%02x%02x...)",
              name[0] ? name : "?", infohash[0], infohash[1]);

    {
        p2pp_event_t ev = {0};
        ev.type = P2PP_EVENT_TORRENT_REMOVED;
        for (int j = 0; j < 20; j++)
            snprintf(ev.u.removed.infohash + j * 2, 3, "%02x", infohash[j]);
        emit_event(d, &ev);
    }

    if (delete_file && path[0] && strcmp(name, "profile") != 0)
        unlink(path);

    return 0;
}

int p2pp_daemon_add_contact(p2pp_daemon_t *d, const uint8_t pk[32],
                            const char *name)
{
    if (!d || !d->store) return -1;
    int rc = p2pp_store_add_contact(d->store, pk, name);
    if (rc != 0) return rc;

    /* Start discovery immediately instead of waiting for the next
       periodic pass: connect if the LAN beacon is already known, look
       the contact up over the DHT, and announce ourselves so they can
       connect back. */
    disc_connect_if_known(d, pk);
    {
        uint8_t ih[20];
        identity_hash(pk, ih);
        start_peer_search(d, ih);
    }
    disc_announce(d);

    /* Resolve and fetch the contact's profile right away. */
    p2pp_bep46_lookup(pk, on_contact_lookup, d);
    return 0;
}

int p2pp_daemon_remove_contact(p2pp_daemon_t *d, const uint8_t pk[32])
{
    if (!d || !d->store) return -1;
    return p2pp_store_remove_contact(d->store, pk);
}

int p2pp_daemon_list_announced(p2pp_daemon_t *d, p2pp_announced_t *out,
                               int max_count, int *out_count)
{
    if (!d || !out) return -1;
    int n = 0;
    for (int i = 0; i < d->announced_count && n < max_count; i++) {
        memcpy(out[n].contact_pk, d->announced[i].contact_pk, 32);
        memcpy(out[n].infohash, d->announced[i].infohash, 20);
        snprintf(out[n].name, sizeof(out[n].name), "%s",
                 d->announced[i].name);
        out[n].size = d->announced[i].size;
        out[n].last_seen = (uint64_t)d->announced[i].last_seen;
        n++;
    }
    if (out_count) *out_count = n;
    return 0;
}

int p2pp_daemon_list_torrents(p2pp_daemon_t *d, p2pp_torrent_info_t *out,
                              int max_count, int *out_count)
{
    if (out_count) *out_count = 0;
    if (!d || !out || max_count <= 0) return -1;

    int n = 0;
    for (int i = 0; i < MAX_DOWNLOADS && n < max_count; i++) {
        p2pp_download_t *dl = &d->downloads[i];
        if (!dl->active) continue;
        /* Skip internal contact-lookup pseudo-downloads. */
        if (strcmp(dl->name, "contact") == 0 && !dl->filepath[0] &&
            !dl->info_dict)
            continue;

        p2pp_torrent_info_t *t = &out[n++];
        memset(t, 0, sizeof(*t));
        memcpy(t->infohash, dl->infohash, 20);
        snprintf(t->name, sizeof(t->name), "%s", dl->name);
        snprintf(t->filepath, sizeof(t->filepath), "%s", dl->filepath);
        t->added_at = (uint64_t)(dl->seeded_since ? dl->seeded_since
                                                  : dl->last_announce);
        t->total_size = dl->total_size;
        t->num_pieces = dl->num_pieces;
        t->bytes_served = dl->bytes_served;
        t->connected_peers = dl->connected_peers;
        t->availability = dl->connected_peers + (dl->is_seed ? 1 : 0);
        t->times_completed = dl->times_completed;
        t->is_seed = dl->is_seed ? 1 : 0;
        t->active = 1;
        t->is_profile = (strcmp(dl->name, "profile") == 0) ? 1 : 0;

        if (dl->is_seed) {
            t->downloaded = dl->total_size;
        } else if (dl->pieces && dl->num_pieces > 0) {
            uint32_t have = 0;
            for (uint32_t p = 0; p < dl->num_pieces; p++) {
                if (bt_piece_state_has(dl->pieces, p))
                    have++;
            }
            uint64_t piece_size = (dl->total_size + dl->num_pieces - 1) /
                                  dl->num_pieces;
            uint64_t done = (uint64_t)have * piece_size;
            if (done > dl->total_size) done = dl->total_size;
            t->downloaded = done;
        }
    }
    if (out_count) *out_count = n;
    return 0;
}

int p2pp_daemon_list_contacts(p2pp_daemon_t *d, p2pp_contact_t *contacts,
                              int max_count, int *out_count)
{
    if (!d || !d->store) { if (out_count) *out_count = 0; return -1; }

    p2pp_store_contact_t *sc = calloc(max_count, sizeof(*sc));
    if (!sc) { *out_count = 0; return -1; }

    int store_count = 0;
    int ret = p2pp_store_list_contacts(d->store, sc, max_count, &store_count);

    for (int i = 0; i < store_count; i++) {
        memcpy(contacts[i].pk, sc[i].pk, 32);
        strncpy(contacts[i].name, sc[i].name, sizeof(contacts[i].name) - 1);
        contacts[i].name[sizeof(contacts[i].name) - 1] = '\0';
        contacts[i].auto_download = sc[i].auto_download;
    }
    *out_count = store_count;

    free(sc);
    return ret;
}

int p2pp_daemon_set_contact_auto_download(p2pp_daemon_t *d,
                                          const uint8_t pk[32], int enabled)
{
    if (!d || !d->store || !pk) return -1;
    return p2pp_store_set_contact_auto_download(d->store, pk, enabled);
}

int p2pp_daemon_set_dht_read_only(p2pp_daemon_t *d, int enabled)
{
    if (!d) return -1;
    d->config.dht_read_only = enabled ? 1 : 0;
    dht_set_read_only(enabled ? 1 : 0);
    return 0;
}

int p2pp_daemon_get_dht_read_only(const p2pp_daemon_t *d)
{
    if (!d) return 0;
    return d->config.dht_read_only ? 1 : 0;
}

int p2pp_daemon_set_auto_share(p2pp_daemon_t *d, int enabled,
                               const char *folder, int recursive)
{
    if (!d) return -1;
    d->auto_share_enabled = enabled ? 1 : 0;
    d->auto_share_recursive = recursive ? 1 : 0;
    if (folder)
        snprintf(d->auto_share_folder, sizeof(d->auto_share_folder),
                 "%s", folder);
    auto_share_save(d);
    if (d->auto_share_enabled)
        auto_share_scan(d);
    return 0;
}

int p2pp_daemon_get_auto_share(p2pp_daemon_t *d, int *enabled,
                               char *folder, size_t folder_len,
                               int *recursive)
{
    if (!d) return -1;
    if (enabled) *enabled = d->auto_share_enabled;
    if (recursive) *recursive = d->auto_share_recursive;
    if (folder && folder_len > 0)
        snprintf(folder, folder_len, "%s", d->auto_share_folder);
    return 0;
}
