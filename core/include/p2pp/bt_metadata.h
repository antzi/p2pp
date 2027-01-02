#ifndef P2PP_BT_METADATA_H
#define P2PP_BT_METADATA_H

#include <stdint.h>
#include <stddef.h>
#include <time.h>

#define P2PP_META_PIECE_SIZE  16384
#define P2PP_META_MAX_PIECES  256

#define P2PP_EXT_MSG_HANDSHAKE  20

#define P2PP_UT_METADATA_REQUEST  0
#define P2PP_UT_METADATA_DATA     1
#define P2PP_UT_METADATA_REJECT   2

#define P2PP_MAX_META_PEERS  64
#define P2PP_META_TIMEOUT_S  30

typedef enum {
    META_STATE_IDLE,
    META_STATE_FETCHING,
    META_STATE_COMPLETE,
    META_STATE_FAILED,
} p2pp_meta_state_t;

typedef struct {
    uint8_t infohash[20];
    p2pp_meta_state_t state;

    uint8_t *metadata;
    size_t metadata_size;
    size_t metadata_received;
    uint32_t num_pieces;
    uint8_t have_pieces[P2PP_META_MAX_PIECES / 8];

    time_t started_at;
    int active;
} p2pp_meta_fetch_t;

typedef struct {
    int ut_metadata;
    int ut_pex;
    int ut_holepunch;
    int torrents;
    int outbox;
    int conn_status;
    int supports_extensions;
} p2pp_peer_ext_t;

int p2pp_parse_magnet(const char *magnet, uint8_t infohash_out[20],
                      char *name_out, size_t name_len);

/* conn_status: 0 = strict NAT, 1 = NAT with opened ports, 2 = direct. */
int p2pp_ext_handshake_encode(uint8_t *buf, size_t buf_cap,
                              size_t metadata_size,
                              const uint8_t identity_pk[32],
                              const char *our_extensions,
                              int conn_status,
                              size_t *out_len);

/* Phase 7.6: includes root identity pk and compact device certificate token
   alongside the transport/device identity pk. */
int p2pp_ext_handshake_encode_ex(uint8_t *buf, size_t buf_cap,
                                 size_t metadata_size,
                                 const uint8_t identity_pk[32],
                                 const uint8_t root_pk[32],
                                 const char *cert_token,
                                 const char *root_chain_csv,
                                 const char *our_extensions,
                                 int conn_status,
                                 int listen_port,
                                 size_t *out_len);

int p2pp_ext_handshake_decode(const uint8_t *buf, size_t len,
                              p2pp_peer_ext_t *ext);

int p2pp_ut_metadata_encode_request(uint8_t *buf, size_t buf_cap,
                                    uint32_t piece, size_t *out_len);

int p2pp_ut_metadata_encode_data(uint8_t *buf, size_t buf_cap,
                                 uint32_t piece, const uint8_t *data,
                                 size_t data_len, size_t *out_len);

int p2pp_ut_metadata_encode_reject(uint8_t *buf, size_t buf_cap,
                                   uint32_t piece, size_t *out_len);

int p2pp_ut_metadata_decode(const uint8_t *buf, size_t len,
                            int *msg_type, uint32_t *piece,
                            const uint8_t **data, size_t *data_len);

p2pp_meta_fetch_t *p2pp_meta_fetch_create(const uint8_t infohash[20]);
void p2pp_meta_fetch_destroy(p2pp_meta_fetch_t *fetch);

int p2pp_meta_fetch_handle_data(p2pp_meta_fetch_t *fetch,
                                const uint8_t *metadata_buf,
                                size_t buf_len);

int p2pp_meta_fetch_verify(const p2pp_meta_fetch_t *fetch,
                           uint8_t infohash[20]);

int p2pp_meta_fetch_complete(const p2pp_meta_fetch_t *fetch);

#endif
