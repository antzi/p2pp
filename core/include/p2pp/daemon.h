#ifndef P2PP_DAEMON_H
#define P2PP_DAEMON_H

#include <stdint.h>
#include <stddef.h>

typedef struct p2pp_daemon p2pp_daemon_t;
typedef struct p2pp_config p2pp_config_t;
typedef struct p2pp_identity p2pp_identity_t;

typedef enum {
    P2PP_EVENT_PEER_CONNECTED,
    P2PP_EVENT_PEER_DISCONNECTED,
    P2PP_EVENT_DOWNLOAD_COMPLETE,
    P2PP_EVENT_DOWNLOAD_PROGRESS,
    P2PP_EVENT_MESSAGE_RECEIVED,
    P2PP_EVENT_SEEDING_STATS,
    P2PP_EVENT_DHT_STATS,
    P2PP_EVENT_TORRENT_REMOVED,
    P2PP_EVENT_TORRENT_ANNOUNCED,
    P2PP_EVENT_DOWNLOAD_STARTED,
    P2PP_EVENT_ERROR,
    P2PP_EVENT_CONTACT_ONLINE,
    P2PP_EVENT_CATALOG_MESSAGE,
    P2PP_EVENT_CONTENT_MESSAGE,
} p2pp_event_type_t;

typedef struct {
    p2pp_event_type_t type;
    union {
        struct { char peer_id[40]; } peer;
        struct { char infohash[40]; size_t downloaded; size_t total; } progress;
        struct { uint8_t sender_pk[32]; const char *msg; size_t msg_len; } message;
        struct {
            char infohash[41];
            char name[256];
            uint64_t total_size;
            uint32_t num_pieces;
            uint64_t bytes_served;
            int connected_peers;
            int times_completed;
            double speed_bps;
        } seeding;
        struct {
            int good;
            int dubious;
            int cached;
            int incoming;
        } dht;
        struct { char infohash[41]; } removed;
        struct {
            char infohash[41];
            char name[256];
            uint64_t total;
        } dl;
        struct {
            uint8_t sender_pk[32];
            uint8_t infohash[20];
            char name[256];
            uint64_t size;
        } announced;
        struct { const char *error; } error;
        struct {
            uint8_t pk[32];        /* contact/root identity */
            uint8_t device_pk[32]; /* transport device identity */
            int has_device_pk;
        } contact;
        struct {
            uint8_t sender_pk[32];
            const char *data;      /* valid only during the callback */
            size_t len;
        } catalog;
        struct {
            uint8_t sender_pk[32];
            const char *data;      /* valid only during the callback */
            size_t len;
        } content;
    } u;
} p2pp_event_t;

typedef void (*p2pp_event_cb)(const p2pp_event_t *event, void *userdata);
typedef void (*p2pp_progress_cb)(size_t downloaded, size_t total, void *userdata);
typedef void (*p2pp_message_cb)(const uint8_t *sender_pk, const char *msg,
                                size_t msg_len, void *userdata);

typedef struct {
    uint8_t pk[32];
    char name[256];
    int auto_download;
} p2pp_contact_t;

/* A torrent announced by a contact. */
typedef struct {
    uint8_t contact_pk[32];
    uint8_t infohash[20];
    char name[256];
    uint64_t size;
    uint64_t last_seen;       /* epoch seconds when last announced */
} p2pp_announced_t;

/* Snapshot of an active seed or download (for headless server / UI). */
typedef struct {
    uint8_t infohash[20];
    char name[256];
    char filepath[1024];      /* local path of the seeded/downloaded file */
    uint64_t total_size;
    uint64_t downloaded;      /* bytes present locally */
    uint64_t bytes_served;    /* bytes uploaded to peers */
    uint64_t added_at;        /* epoch seconds when seeding/download started */
    uint32_t num_pieces;
    int connected_peers;
    int availability;         /* estimated holders: self seed + connected peers */
    int times_completed;
    int is_seed;
    int active;
    int is_profile;           /* generated profile torrent */
} p2pp_torrent_info_t;

struct p2pp_config {
    int listen_port;
    int dht_port;
    char data_dir[256];
    char db_path[256];
    char log_file[256];
    int max_peers;
    int log_level;
    int use_tor;
    char tor_socks_addr[64];
    int skip_upnp;            /* non-zero: do not attempt UPnP discovery */
    int dht_read_only;        /* BEP-43: read-only DHT mode (ro=1, no replies) */
    int utp_enabled;          /* BEP-29 uTP transport (opt-in; TCP fallback) */
    char advertise_addrs[512]; /* optional comma-separated public host:port list */
    int skip_lan_discovery;   /* non-zero: do not join LAN discovery multicast */
    /* Optional seed storage callbacks (e.g. Android Keystore). When unset,
       identity.seed/root.seed/device.seed use private files in data_dir.
       seed_load: 1 loaded, 0 missing, -1 error. seed_save: 0 ok, -1 error. */
    void *seed_userdata;
    int (*seed_load)(void *userdata, const char *name, uint8_t out[32]);
    int (*seed_save)(void *userdata, const char *name, const uint8_t seed[32]);
};

p2pp_config_t *p2pp_config_default(void);

p2pp_daemon_t *p2pp_daemon_create(const p2pp_config_t *config);
void p2pp_daemon_destroy(p2pp_daemon_t *d);

int p2pp_daemon_run(p2pp_daemon_t *d);
void p2pp_daemon_stop(p2pp_daemon_t *d);

void p2pp_daemon_set_event_cb(p2pp_daemon_t *d, p2pp_event_cb cb, void *userdata);

int p2pp_publish(p2pp_daemon_t *d, const char *path,
                 const p2pp_identity_t *author,
                 char *magnet_out, size_t magnet_len);

int p2pp_download(p2pp_daemon_t *d, const char *magnet,
                  p2pp_progress_cb *cb, void *ud);

/* Like p2pp_download(), but records the seeder to ask (via the outbox)
   to connect back when it is behind a NAT. */
int p2pp_download_from(p2pp_daemon_t *d, const uint8_t seeder_pk[32],
                       const char *magnet, p2pp_progress_cb *cb, void *ud);

int p2pp_send_message(p2pp_daemon_t *d, const uint8_t recipient_pk[32],
                      const char *msg, size_t msg_len);

/* Send a catalog sync frame to all currently connected devices of the
   recipient identity. Returns 0 if sent to at least one peer, -1 otherwise.
   Catalog sync is pull/anti-entropy based; delivery is retried on reconnect. */
int p2pp_send_catalog_message(p2pp_daemon_t *d,
                              const uint8_t recipient_pk[32],
                              const char *data, size_t len);

/* Send a content block-exchange frame over one connected peer session of the
   recipient identity (content sessions avoid duplicate streams when both sides
   opened connections or multiple devices are present). */
int p2pp_send_content_message(p2pp_daemon_t *d,
                              const uint8_t recipient_pk[32],
                              const char *data, size_t len);

int p2pp_get_messages(p2pp_daemon_t *d, const uint8_t sender_pk[32],
                      p2pp_message_cb *cb, void *ud);

p2pp_identity_t *p2pp_identity_create(void);
p2pp_identity_t *p2pp_identity_load(const char *path, const char *password);
int p2pp_identity_save(const p2pp_identity_t *id, const char *path,
                       const char *password);
void p2pp_identity_destroy(p2pp_identity_t *id);
const uint8_t *p2pp_identity_get_pk(const p2pp_identity_t *id);

int p2pp_trust_author(p2pp_daemon_t *d, const uint8_t pk[32], const char *name);
int p2pp_block_author(p2pp_daemon_t *d, const uint8_t pk[32]);

int p2pp_torrent_create(p2pp_daemon_t *d, const char *filepath,
                        const char *name, char *magnet_out, size_t magnet_len);

int p2pp_torrent_seed(p2pp_daemon_t *d, const char *magnet,
                      const char *data_dir, p2pp_progress_cb *cb, void *ud);

/* Stop seeding/downloading a torrent and forget it.  If delete_file is
   non-zero the underlying file is removed from disk (never done for the
   generated profile torrent).  Returns 0 on success. */
int p2pp_daemon_remove_torrent(p2pp_daemon_t *d, const uint8_t infohash[20],
                               int delete_file);

int p2pp_set_mse_enabled(p2pp_daemon_t *d, int enabled);

int p2pp_get_peer_count(p2pp_daemon_t *d);
/* Runtime transport/holepunch diagnostics for `/api/network/diagnostics`. */
typedef struct {
    int utp_enabled;
    int utp_shared_dht;
    int dht_read_only;
    int listen_port;
    int dht_port;
    uint32_t utp_active_links;
    uint64_t utp_connects;
    uint64_t utp_accepts;
    uint64_t utp_fallbacks;
    uint64_t holepunch_rendezvous;
    uint64_t holepunch_connects;
    uint64_t holepunch_errors;
} p2pp_network_stats_t;
int p2pp_daemon_get_network_stats(const p2pp_daemon_t *d,
                                  p2pp_network_stats_t *out);

const uint8_t *p2pp_daemon_get_identity_pk(const p2pp_daemon_t *d);
const uint8_t *p2pp_daemon_get_root_pk(const p2pp_daemon_t *d);
const uint8_t *p2pp_daemon_get_device_pk(const p2pp_daemon_t *d);
/* Compact peeria-device-cert-v1 token for this daemon's device key. */
int p2pp_daemon_get_device_cert_token(const p2pp_daemon_t *d,
                                      char *out, size_t out_len);
int p2pp_daemon_is_delegated_device(const p2pp_daemon_t *d);
int p2pp_daemon_has_root_key(const p2pp_daemon_t *d);
int p2pp_daemon_should_sign_v4(const p2pp_daemon_t *d);
size_t p2pp_daemon_root_chain_count(const p2pp_daemon_t *d);
int p2pp_daemon_root_chain_token(const p2pp_daemon_t *d, size_t index,
                                 char *out, size_t out_len);
int p2pp_daemon_sign_root(p2pp_daemon_t *d, const unsigned char *msg,
                          size_t len, unsigned char sig[64]);
/* Issue a root-signed device certificate (primary/root mode only). */
int p2pp_daemon_sign_device_cert(p2pp_daemon_t *d,
                                 const uint8_t device_pk[32],
                                 const char *name, const char *kind,
                                 const char *capabilities,
                                 uint64_t issued_at, uint64_t expires_at,
                                 char *out_token, size_t out_cap);
/* Rotate the current root key, persisting root.seed + root_chain.json and
   reissuing the primary device certificate. Returns the rotation token. */
int p2pp_daemon_rotate_root(p2pp_daemon_t *d, uint64_t now,
                            const char *reason,
                            char *out_rotation_token, size_t out_cap);
/* Export a passphrase-encrypted recovery backup of the current root seed. */
int p2pp_daemon_export_identity_backup(const p2pp_daemon_t *d,
                                       const char *passphrase,
                                       char *out_token, size_t out_cap);
/* Export a passphrase-encrypted full recovery token with genesis identity
   seed and current root seed together (primary/root mode only). */
int p2pp_daemon_export_identity_recovery(const p2pp_daemon_t *d,
                                         const char *passphrase,
                                         char *out_token, size_t out_cap);
/* Decrypt a crypto_box_seal ciphertext addressed to this device's enc_pk
   using the device secret key. Caller frees *plain_out with free(). */
int p2pp_daemon_open_device_sealed(const p2pp_daemon_t *d,
                                   const uint8_t *cipher, size_t cipher_len,
                                   uint8_t **plain_out, size_t *plain_len);
/* Create a root-signed witness record for a rotation token (primary only). */
int p2pp_daemon_create_rotation_witness(p2pp_daemon_t *d,
                                        const char *rotation_token,
                                        uint64_t issued_at,
                                        char *out_token, size_t out_cap);

/* Connect to a peer at an IPv4 or IPv6 literal address (IPv6 may be
   bracketed). */
int p2pp_connect_peer(p2pp_daemon_t *d, const char *ip, uint16_t port,
                      const uint8_t infohash[20]);

/* Look up a known reachable endpoint (IPv4 or IPv6 host string + TCP port)
   for an identity from active peers or the learned endpoint cache. The host
   string is unbracketed for IPv6; format with brackets when adding a port. */
int p2pp_daemon_get_peer_endpoint(const p2pp_daemon_t *d, const uint8_t pk[32],
                                  char *host_out, size_t host_len,
                                  uint16_t *port_out);

/* Connect to a contact by public key at an explicit host:port (IPv4, IPv6
   literal, or hostname resolved via AF_UNSPEC). Uses the identity-derived
   infohash for the BitTorrent handshake; useful for LAN tests and
   tunnel/forwarded endpoints. */
int p2pp_daemon_connect_contact_addr(p2pp_daemon_t *d, const uint8_t pk[32],
                                     const char *host, uint16_t port);
/* Node-assisted DHT reachability: announce through this daemon's DHT
   socket that identity `pk` is reachable at TCP port `port` from this
   node's public IP (for example a companion node forwarding a parent's
   reverse SSH tunnel).  Returns 0 when the announcement was scheduled. */
int p2pp_daemon_announce_endpoint(p2pp_daemon_t *d, const uint8_t pk[32],
                                  uint16_t port);
/* Returns 1 if any connected peer authenticates as `identity_pk`. */
int p2pp_daemon_has_peer_identity(const p2pp_daemon_t *d,
                                  const uint8_t identity_pk[32]);
/* Resolve/connect one device of a contact identity (cached endpoint or
   BEP-46 device record keyed by device_pk). */
int p2pp_daemon_connect_device(p2pp_daemon_t *d, const uint8_t identity_pk[32],
                               const uint8_t device_pk[32]);
/* BEP-55: ask connected holepunch-capable relay `relay_pk` to introduce us to
   target_host:target_port. Returns 0 if a rendezvous message was sent. */
int p2pp_daemon_holepunch_via(p2pp_daemon_t *d, const uint8_t relay_pk[32],
                              const char *target_host, uint16_t target_port);

int p2pp_daemon_post(p2pp_daemon_t *d, void (*fn)(void *), void *userdata);

int p2pp_daemon_regenerate_identity(p2pp_daemon_t *d);

/* Sign arbitrary bytes with this node's Ed25519 identity key (64-byte sig). */
int p2pp_daemon_sign(p2pp_daemon_t *d, const unsigned char *msg, size_t len,
                     unsigned char sig[64]);

const char *p2pp_daemon_get_profile_name(const p2pp_daemon_t *d);
int p2pp_daemon_set_profile_name(p2pp_daemon_t *d, const char *name);
int p2pp_daemon_publish_profile(p2pp_daemon_t *d, uint64_t seq,
                                char *magnet_out, size_t magnet_len);

/* Magnet link of the currently shared profile, if any.  Returns 0 and
   fills magnet_out, or -1 when no profile is published. */
int p2pp_daemon_get_profile_magnet(p2pp_daemon_t *d, char *magnet_out,
                                   size_t magnet_len);

int p2pp_daemon_add_contact(p2pp_daemon_t *d, const uint8_t pk[32],
                            const char *name);
int p2pp_daemon_remove_contact(p2pp_daemon_t *d, const uint8_t pk[32]);
int p2pp_daemon_set_contact_auto_download(p2pp_daemon_t *d,
                                          const uint8_t pk[32], int enabled);

/* Automatically share every file in a folder (optionally recursing). */
int p2pp_daemon_set_dht_read_only(p2pp_daemon_t *d, int enabled);
int p2pp_daemon_get_dht_read_only(const p2pp_daemon_t *d);
int p2pp_daemon_set_auto_share(p2pp_daemon_t *d, int enabled,
                               const char *folder, int recursive);
int p2pp_daemon_get_auto_share(p2pp_daemon_t *d, int *enabled,
                               char *folder, size_t folder_len,
                               int *recursive);
int p2pp_daemon_list_contacts(p2pp_daemon_t *d, p2pp_contact_t *contacts,
                              int max_count, int *out_count);

/* Torrents announced by contacts. */
int p2pp_daemon_list_announced(p2pp_daemon_t *d, p2pp_announced_t *out,
                               int max_count, int *out_count);

/* Active downloads and seeds with progress/transfer stats. */
int p2pp_daemon_list_torrents(p2pp_daemon_t *d, p2pp_torrent_info_t *out,
                              int max_count, int *out_count);

#endif
