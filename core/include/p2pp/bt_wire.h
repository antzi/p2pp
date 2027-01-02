#ifndef P2PP_BT_WIRE_H
#define P2PP_BT_WIRE_H

#include "p2pp/mse.h"
#include <stdint.h>
#include <stddef.h>
#include <time.h>

#define P2PP_BT_MSG_CHOKE       0
#define P2PP_BT_MSG_UNCHOKE     1
#define P2PP_BT_MSG_INTERESTED  2
#define P2PP_BT_MSG_NOT_INTER   3
#define P2PP_BT_MSG_HAVE        4
#define P2PP_BT_MSG_BITFIELD    5
#define P2PP_BT_MSG_REQUEST     6
#define P2PP_BT_MSG_PIECE       7
#define P2PP_BT_MSG_CANCEL      8
#define P2PP_BT_MSG_EXTENDED    20

#define P2PP_BT_HANDSHAKE_LEN   68
#define P2PP_BT_BLOCK_SIZE      16384
#define P2PP_BT_PIECE_HASH_LEN  20

/* Hard per-peer buffer caps. These bound memory used by slow/greedy peers
   that never finish a frame or stop reading responses. */
#define P2PP_BT_RECV_MAX        (2u * 1024u * 1024u)
#define P2PP_BT_SEND_MAX        (4u * 1024u * 1024u)

typedef void (*p2pp_ext_msg_cb)(int fd, uint8_t ext_id, const uint8_t *ext_buf,
                                size_t ext_len, void *userdata);

typedef enum {
    BT_STATE_CONNECTING,
    BT_STATE_HANDSHAKE_SEND,
    BT_STATE_HANDSHAKE_RECV,
    BT_STATE_MSE_DH,
    BT_STATE_MSE_INFOHASH,
    BT_STATE_BITFIELD,
    BT_STATE_IDLE,
    BT_STATE_TRANSFER,
    BT_STATE_DONE,
    BT_STATE_ERROR,
} bt_peer_state_t;

typedef struct {
    int fd;
    bt_peer_state_t state;
    uint8_t infohash[20];
    uint8_t peer_id[20];
    uint8_t reserved[8];

    int am_choking;
    int am_interested;
    int peer_choking;
    int peer_interested;

    uint8_t *bitfield;
    size_t bitfield_len;
    size_t num_pieces;

    /* Extension protocol state */
    int extensions_enabled;
    int peer_supports_extensions;
    int ut_metadata_id;
    int ut_pex_id;
    int ut_torrents_id;
    int ut_outbox_id;
    int ut_catalog_id;
    int ut_content_id;
    int ut_holepunch_id;
    int remote_conn_status;     /* 0 strict, 1 NAT with ports, 2 direct */
    int remote_listen_port;     /* advertised TCP listen port (p2pp_port) */
    p2pp_ext_msg_cb ext_cb;
    void *ext_userdata;

    /* Outgoing request queue */
    struct {
        uint32_t index;
        uint32_t begin;
        uint32_t length;
    } pending_request;

    /* Pending incoming request from peer */
    struct {
        int valid;
        uint32_t index;
        uint32_t begin;
        uint32_t length;
    } incoming_request;

    /* Pending received piece data */
    struct {
        int valid;
        uint32_t index;
        uint32_t begin;
        uint8_t *data;
        uint32_t length;
    } incoming_piece;

    /* Receive buffer */
    uint8_t *recv_buf;
    size_t recv_len;
    size_t recv_cap;

    /* Send buffer */
    uint8_t *send_buf;
    size_t send_len;
    size_t send_cap;
    int send_overflow;

    /* Inbound extension message rate accounting. */
    time_t ext_rate_window;
    uint32_t ext_rate_count;

    time_t last_activity;
    int is_incoming;

    /* MSE state */
    p2pp_mse_peer_t mse;
    int needs_ext_hs;           /* need to send ext handshake after post-MSE BT handshake */

    /* Remote identity (from extension handshake). remote_pk is the contact /
       person identity (root pk); remote_device_pk is the transport device pk. */
    uint8_t remote_pk[32];
    int remote_pk_valid;
    uint8_t remote_device_pk[32];
    int remote_device_pk_valid;
    char remote_cert_token[1024];
    int remote_cert_valid;

    /* Remote address, for connecting back for other torrents. */
    uint8_t remote_ip[16];
    int remote_ip_len;
    uint16_t remote_port;

    /* Whether we have sent our seeding list to this peer. */
    int torrents_announced;

    /* BEP-29 uTP bridged transport state (owned by core daemon). */
    int is_utp;
    void *utp_link;
} p2pp_bt_peer_t;

p2pp_bt_peer_t *bt_peer_create(int fd, const uint8_t infohash[20],
                                int is_incoming);
void bt_peer_destroy(p2pp_bt_peer_t *peer);

int bt_peer_send_handshake(p2pp_bt_peer_t *peer, const uint8_t our_peer_id[20]);
int bt_peer_handle_data(p2pp_bt_peer_t *peer);
int bt_peer_send_choke(p2pp_bt_peer_t *peer, int choke);
int bt_peer_send_interested(p2pp_bt_peer_t *peer, int interested);
int bt_peer_send_have(p2pp_bt_peer_t *peer, uint32_t piece);
int bt_peer_send_bitfield(p2pp_bt_peer_t *peer, const uint8_t *bf, size_t len);
int bt_peer_send_request(p2pp_bt_peer_t *peer, uint32_t index,
                         uint32_t begin, uint32_t length);
int bt_peer_send_piece(p2pp_bt_peer_t *peer, uint32_t index,
                       uint32_t begin, const uint8_t *data, uint32_t len);
int bt_peer_send_cancel(p2pp_bt_peer_t *peer, uint32_t index,
                        uint32_t begin, uint32_t length);

int bt_peer_has_piece(const p2pp_bt_peer_t *peer, uint32_t piece);

int bt_peer_flush(p2pp_bt_peer_t *peer);

void bt_peer_set_ext_callback(p2pp_bt_peer_t *peer, p2pp_ext_msg_cb cb,
                              void *userdata);

int bt_peer_send_ext_handshake(p2pp_bt_peer_t *peer, size_t metadata_size,
                               const uint8_t identity_pk[32],
                               int conn_status);
int bt_peer_send_ext_handshake_ex(p2pp_bt_peer_t *peer, size_t metadata_size,
                                  const uint8_t identity_pk[32],
                                  const uint8_t root_pk[32],
                                  const char *cert_token,
                                  const char *root_chain_csv,
                                  int conn_status,
                                  int listen_port);
int bt_peer_send_ext_handshake_ex2(p2pp_bt_peer_t *peer, size_t metadata_size,
                                   const uint8_t identity_pk[32],
                                   const uint8_t root_pk[32],
                                   const char *cert_token,
                                   const char *root_chain_csv,
                                   int conn_status,
                                   int listen_port,
                                   int advertise_holepunch);
int bt_peer_send_extended(p2pp_bt_peer_t *peer, uint8_t ext_id,
                          const uint8_t *data, size_t len);

#endif
