#include "p2pp/bt_wire.h"
#include "p2pp/bt_metadata.h"
#include "p2pp/bencode.h"
#include "p2pp/identity.h"
#include "p2pp/log.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <errno.h>
#include <sodium.h>
#include "sha1_compat.h"

static const uint8_t BT_PROTOCOL[] = "BitTorrent protocol";
static const size_t BT_PROTOCOL_LEN = 19;

static int ensure_recv_capacity(p2pp_bt_peer_t *peer, size_t need)
{
    if (need > P2PP_BT_RECV_MAX || peer->recv_len > P2PP_BT_RECV_MAX - need)
        return -1;
    if (peer->recv_len + need <= peer->recv_cap) return 0;
    size_t new_cap = (peer->recv_len + need) * 2;
    if (new_cap < 4096) new_cap = 4096;
    if (new_cap > P2PP_BT_RECV_MAX) new_cap = P2PP_BT_RECV_MAX;
    if (new_cap < peer->recv_len + need)
        new_cap = peer->recv_len + need;
    uint8_t *grown = realloc(peer->recv_buf, new_cap);
    if (!grown) return -1;
    peer->recv_buf = grown;
    peer->recv_cap = new_cap;
    return 0;
}

static int ensure_send_capacity(p2pp_bt_peer_t *peer, size_t need)
{
    if (peer->send_overflow) return -1;
    if (need > P2PP_BT_SEND_MAX || peer->send_len > P2PP_BT_SEND_MAX - need) {
        peer->send_overflow = 1;
        peer->state = BT_STATE_ERROR;
        return -1;
    }
    if (peer->send_len + need <= peer->send_cap) return 0;
    size_t new_cap = (peer->send_len + need) * 2;
    if (new_cap < 4096) new_cap = 4096;
    if (new_cap > P2PP_BT_SEND_MAX) new_cap = P2PP_BT_SEND_MAX;
    if (new_cap < peer->send_len + need)
        new_cap = peer->send_len + need;
    uint8_t *grown = realloc(peer->send_buf, new_cap);
    if (!grown) {
        peer->send_overflow = 1;
        peer->state = BT_STATE_ERROR;
        return -1;
    }
    peer->send_buf = grown;
    peer->send_cap = new_cap;
    return 0;
}

static void enqueue_send(p2pp_bt_peer_t *peer, const uint8_t *data, size_t len)
{
    if (ensure_send_capacity(peer, len) < 0)
        return;

    if (peer->mse.send_final) {
        uint8_t *dst = peer->send_buf + peer->send_len;
        memcpy(dst, data, len);
        mse_rc4_crypt(&peer->mse.rc4_send, dst, len);
    } else {
        memcpy(peer->send_buf + peer->send_len, data, len);
    }
    peer->send_len += len;
}

static void enqueue_send_u32(p2pp_bt_peer_t *peer, uint32_t val)
{
    uint8_t buf[4];
    buf[0] = (val >> 24) & 0xFF;
    buf[1] = (val >> 16) & 0xFF;
    buf[2] = (val >> 8) & 0xFF;
    buf[3] = val & 0xFF;
    enqueue_send(peer, buf, 4);
}

static uint32_t read_u32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

static int flush_send_buf(p2pp_bt_peer_t *peer)
{
    if (peer->send_overflow) return -1;
    while (peer->send_len > 0) {
        ssize_t n = write(peer->fd, peer->send_buf, peer->send_len);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK ||
                errno == EINPROGRESS || errno == ENOTCONN)
                return 0;
            return -1;
        }
        if (n == 0) return -1;
        memmove(peer->send_buf, peer->send_buf + n, peer->send_len - n);
        peer->send_len -= n;
    }
    return 0;
}

p2pp_bt_peer_t *bt_peer_create(int fd, const uint8_t infohash[20],
                                int is_incoming)
{
    p2pp_bt_peer_t *peer = calloc(1, sizeof(*peer));
    if (!peer) return NULL;

    peer->fd = fd;
    peer->state = is_incoming ? BT_STATE_HANDSHAKE_RECV : BT_STATE_CONNECTING;
    peer->is_incoming = is_incoming;
    peer->am_choking = 1;
    peer->am_interested = 0;
    peer->peer_choking = 1;
    peer->peer_interested = 0;
    peer->last_activity = time(NULL);

    if (infohash) memcpy(peer->infohash, infohash, 20);

    /* Generate random peer ID: -p2pp + 15 random bytes */
    randombytes_buf(peer->peer_id, 20);
    memcpy(peer->peer_id, "-p2pp", 5);

    return peer;
}

void bt_peer_destroy(p2pp_bt_peer_t *peer)
{
    if (!peer) return;
    if (peer->fd >= 0) close(peer->fd);
    free(peer->recv_buf);
    free(peer->send_buf);
    free(peer->bitfield);
    free(peer->incoming_piece.data);
    free(peer);
}

int bt_peer_send_handshake(p2pp_bt_peer_t *peer, const uint8_t our_peer_id[20])
{
    uint8_t hs[P2PP_BT_HANDSHAKE_LEN];
    memset(hs, 0, sizeof(hs));
    hs[0] = BT_PROTOCOL_LEN;
    memcpy(hs + 1, BT_PROTOCOL, BT_PROTOCOL_LEN);
    /* Reserved bytes: set extension protocol bit (BEP-10: reserved[5] & 0x10) */
    hs[20 + 5] = 0x10;
    memcpy(hs + 28, peer->infohash, 20);
    memcpy(hs + 48, our_peer_id, 20);

    P2PP_INFO("handshake send: ih=%02x%02x%02x%02x.. peer_id=%c%c%c%c%c",
              peer->infohash[0], peer->infohash[1], peer->infohash[2], peer->infohash[3],
              our_peer_id[0], our_peer_id[1], our_peer_id[2],
              our_peer_id[3], our_peer_id[4]);

    enqueue_send(peer, hs, sizeof(hs));

    flush_send_buf(peer);
    return 0;
}

static int handle_mse_infohash(p2pp_bt_peer_t *peer);

static int handle_handshake_recv(p2pp_bt_peer_t *peer)
{
    if (peer->recv_len < P2PP_BT_HANDSHAKE_LEN) {
        if (peer->is_incoming && peer->recv_len >= MSE_DH_KEY_LEN &&
            peer->recv_buf[0] != BT_PROTOCOL_LEN) {
            goto mse_start;
        }
        return 0;
    }

    if (peer->recv_buf[0] != BT_PROTOCOL_LEN ||
        memcmp(peer->recv_buf + 1, BT_PROTOCOL, BT_PROTOCOL_LEN) != 0) {
        if (peer->recv_len >= MSE_DH_KEY_LEN) {
mse_start:
            P2PP_INFO("MSE/PE handshake detected (first byte=0x%02x), "
                      "starting DH exchange", peer->recv_buf[0]);
            mse_peer_init(&peer->mse);

            uint8_t our_dh[MSE_DH_KEY_LEN];
            if (mse_peer_responder_handshake(&peer->mse, peer->recv_buf, our_dh) < 0) {
                P2PP_ERROR("MSE DH handshake failed");
                peer->state = BT_STATE_ERROR;
                return -1;
            }

            enqueue_send(peer, our_dh, MSE_DH_KEY_LEN);
            flush_send_buf(peer);

            size_t consumed = MSE_DH_KEY_LEN;
            if (peer->recv_len > consumed) {
                memmove(peer->recv_buf, peer->recv_buf + consumed,
                        peer->recv_len - consumed);
                peer->recv_len -= consumed;
            } else {
                peer->recv_len = 0;
            }

            peer->state = BT_STATE_MSE_INFOHASH;
            peer->last_activity = time(NULL);

            if (peer->recv_len >= 20)
                return handle_mse_infohash(peer);
            return 0;
        }

        P2PP_INFO("non-BT handshake detected (first byte=0x%02x), "
                  "closing connection", peer->recv_buf[0]);
        peer->state = BT_STATE_ERROR;
        return -1;
    }

    memcpy(peer->reserved, peer->recv_buf + 20, 8);
    memcpy(peer->infohash, peer->recv_buf + 28, 20);
    memcpy(peer->peer_id, peer->recv_buf + 48, 20);

    P2PP_INFO("handshake recv: ih=%02x%02x%02x%02x.. res=%02x%02x%02x%02x%02x%02x%02x%02x"
              " peer_id=%c%c%c%c%c",
              peer->infohash[0], peer->infohash[1], peer->infohash[2], peer->infohash[3],
              peer->reserved[0], peer->reserved[1], peer->reserved[2], peer->reserved[3],
              peer->reserved[4], peer->reserved[5], peer->reserved[6], peer->reserved[7],
              peer->peer_id[0], peer->peer_id[1], peer->peer_id[2],
              peer->peer_id[3], peer->peer_id[4]);

    memmove(peer->recv_buf, peer->recv_buf + P2PP_BT_HANDSHAKE_LEN,
            peer->recv_len - P2PP_BT_HANDSHAKE_LEN);
    peer->recv_len -= P2PP_BT_HANDSHAKE_LEN;

    peer->state = BT_STATE_BITFIELD;
    peer->last_activity = time(NULL);
    return 0;
}

static int handle_mse_infohash(p2pp_bt_peer_t *peer)
{
    /* Infohash block minimum is 40 bytes (20 xor_hash + 20 infohash, no pad) */
    if (peer->recv_len < 40) return 0;

    uint8_t infohash[MSE_INFOHASH_LEN];
    if (mse_peer_find_infohash(&peer->mse, peer->recv_buf, peer->recv_len,
                               infohash) < 0) {
        P2PP_ERROR("MSE: failed to find infohash");
        peer->state = BT_STATE_ERROR;
        return -1;
    }

    memcpy(peer->infohash, infohash, MSE_INFOHASH_LEN);

    mse_peer_derive_final_keys(&peer->mse, infohash);

    /* Preserve any data after the 40-byte infohash block.
     * This data was read before recv_final was set, so it's still raw
     * (encrypted). Decrypt it now with the final rc4_recv key. */
    if (peer->recv_len > 40) {
        size_t remaining = peer->recv_len - 40;
        memmove(peer->recv_buf, peer->recv_buf + 40, remaining);
        peer->recv_len = remaining;
        mse_rc4_crypt(&peer->mse.rc4_recv, peer->recv_buf, remaining);
    } else {
        peer->recv_len = 0;
    }

    peer->state = BT_STATE_BITFIELD;
    peer->last_activity = time(NULL);

    return 0;
}

static int handle_message(p2pp_bt_peer_t *peer)
{
    if (peer->recv_len < 4) return 0;

    /* After MSE, the initiator may send a BT handshake (encrypted).
     * Detect it: first byte would be 0x13 (protocol name length)
     * which looks like a 319M message to the normal parser. */
    if (peer->recv_buf[0] == BT_PROTOCOL_LEN &&
        peer->recv_len >= P2PP_BT_HANDSHAKE_LEN &&
        memcmp(peer->recv_buf + 1, BT_PROTOCOL, BT_PROTOCOL_LEN) == 0) {
        P2PP_INFO("MSE: received post-MSE BT handshake");
        memcpy(peer->reserved, peer->recv_buf + 20, 8);
        memcpy(peer->infohash, peer->recv_buf + 28, 20);
        memcpy(peer->peer_id, peer->recv_buf + 48, 20);
        P2PP_INFO("post-MSE handshake: ih=%02x%02x%02x%02x.. res=%02x%02x%02x%02x "
                  "%02x%02x%02x%02x peer_id=%c%c%c%c%c",
                  peer->infohash[0], peer->infohash[1], peer->infohash[2], peer->infohash[3],
                  peer->reserved[0], peer->reserved[1], peer->reserved[2], peer->reserved[3],
                  peer->reserved[4], peer->reserved[5], peer->reserved[6], peer->reserved[7],
                  peer->peer_id[0], peer->peer_id[1], peer->peer_id[2],
                  peer->peer_id[3], peer->peer_id[4]);
        memmove(peer->recv_buf, peer->recv_buf + P2PP_BT_HANDSHAKE_LEN,
                peer->recv_len - P2PP_BT_HANDSHAKE_LEN);
        peer->recv_len -= P2PP_BT_HANDSHAKE_LEN;
        peer->last_activity = time(NULL);

        /* If peer supports extensions, flag for ext handshake in on_peer_data */
        if (peer->reserved[5] & 0x10) {
            P2PP_INFO("post-MSE: peer supports extensions, scheduling ext handshake");
            peer->peer_supports_extensions = 1;
            peer->needs_ext_hs = 1;
        }

        return 0;
    }

    uint32_t msg_len = read_u32(peer->recv_buf);
    if (msg_len > 1024 * 1024) {
        P2PP_ERROR("message too large: %u", msg_len);
        peer->state = BT_STATE_ERROR;
        return -1;
    }

    if (peer->recv_len < 4 + msg_len) return 0;

    uint8_t *msg = peer->recv_buf + 4;
    peer->last_activity = time(NULL);

    if (msg_len == 0) {
        /* Keep-alive */
        memmove(peer->recv_buf, peer->recv_buf + 4, peer->recv_len - 4);
        peer->recv_len -= 4;
        return 0;
    }

    uint8_t type = msg[0];

    switch (type) {
    case P2PP_BT_MSG_CHOKE:
        peer->peer_choking = 1;
        P2PP_DEBUG("peer choked us");
        break;

    case P2PP_BT_MSG_UNCHOKE:
        peer->peer_choking = 0;
        P2PP_DEBUG("peer unchoked us");
        break;

    case P2PP_BT_MSG_INTERESTED:
        peer->peer_interested = 1;
        P2PP_DEBUG("peer interested");
        break;

    case P2PP_BT_MSG_NOT_INTER:
        peer->peer_interested = 0;
        P2PP_DEBUG("peer not interested");
        break;

    case P2PP_BT_MSG_HAVE:
        if (msg_len != 5) break;
        {
            uint32_t piece = read_u32(msg + 1);
            if (peer->bitfield && piece / 8 < peer->bitfield_len) {
                peer->bitfield[piece / 8] |= (1 << (7 - (piece % 8)));
            }
            P2PP_DEBUG("peer have piece %u", piece);
        }
        break;

    case P2PP_BT_MSG_BITFIELD:
        free(peer->bitfield);
        peer->bitfield_len = msg_len - 1;
        peer->bitfield = malloc(peer->bitfield_len);
        memcpy(peer->bitfield, msg + 1, peer->bitfield_len);
        peer->state = BT_STATE_IDLE;
        P2PP_DEBUG("received bitfield %zu bytes", peer->bitfield_len);
        break;

    case P2PP_BT_MSG_REQUEST:
        if (msg_len != 13) break;
        {
            uint32_t idx = read_u32(msg + 1);
            uint32_t begin = read_u32(msg + 5);
            uint32_t length = read_u32(msg + 9);
            peer->incoming_request.valid = 1;
            peer->incoming_request.index = idx;
            peer->incoming_request.begin = begin;
            peer->incoming_request.length = length;
            P2PP_DEBUG("peer request piece=%u begin=%u len=%u", idx, begin, length);
        }
        break;

    case P2PP_BT_MSG_PIECE:
        if (msg_len < 9) break;
        {
            uint32_t idx = read_u32(msg + 1);
            uint32_t begin = read_u32(msg + 5);
            uint32_t blen = msg_len - 9;
            free(peer->incoming_piece.data);
            peer->incoming_piece.data = malloc(blen);
            if (peer->incoming_piece.data) {
                memcpy(peer->incoming_piece.data, msg + 9, blen);
                peer->incoming_piece.index = idx;
                peer->incoming_piece.begin = begin;
                peer->incoming_piece.length = blen;
                peer->incoming_piece.valid = 1;
            }
            P2PP_DEBUG("peer piece=%u begin=%u datalen=%u", idx, begin, blen);
        }
        break;

    case P2PP_BT_MSG_CANCEL:
        if (msg_len != 13) break;
        P2PP_DEBUG("peer cancel");
        break;

    case P2PP_BT_MSG_EXTENDED:
        if (msg_len < 2) break;
        {
            uint8_t ext_id = msg[1];
            const uint8_t *ext_data = msg + 2;
            size_t ext_len = msg_len - 2;

            if (ext_id == 0) {
                /* Extension handshake */
                p2pp_peer_ext_t peer_ext;
                memset(&peer_ext, 0, sizeof(peer_ext));
                peer->peer_supports_extensions = 1;

                P2PP_DEBUG("ext_id=0 msg_len=%zu ext_len=%zu", msg_len, ext_len);
                {
                    size_t n = ext_len < 64 ? ext_len : 64;
                    char hex[193];
                    for (size_t i = 0; i < n; i++)
                        snprintf(hex + i * 3, 4, "%02x ", ext_data[i]);
                    hex[n * 3] = '\0';
                    P2PP_DEBUG("ext_data [%zu]: %s", n, hex);
                }

                size_t consumed = 0;
                bencode_t *b = bencode_decode((const char *)ext_data, ext_len, &consumed);
                P2PP_DEBUG("bencode_decode: b=%p consumed=%zu ext_len=%zu",
                           (void *)b, consumed, ext_len);
                if (b && b->type == BENCODE_DICT) {
                    const bencode_t *m = bencode_dict_get(b, "m");
                    if (m && m->type == BENCODE_DICT) {
                        const bencode_t *ut = bencode_dict_get(m, "ut_metadata");
                        if (ut && ut->type == BENCODE_INT) {
                            peer->ut_metadata_id = (int)ut->u.integer;
                        }
                        const bencode_t *pex = bencode_dict_get(m, "ut_pex");
                        if (pex && pex->type == BENCODE_INT) {
                            peer->ut_pex_id = (int)pex->u.integer;
                        }
                        const bencode_t *tor = bencode_dict_get(m, "torrents");
                        if (tor && tor->type == BENCODE_INT) {
                            peer->ut_torrents_id = (int)tor->u.integer;
                        }
                        const bencode_t *ob = bencode_dict_get(m, "outbox");
                        if (ob && ob->type == BENCODE_INT) {
                            peer->ut_outbox_id = (int)ob->u.integer;
                        }
                        const bencode_t *cat = bencode_dict_get(m, "catalog");
                        if (cat && cat->type == BENCODE_INT) {
                            peer->ut_catalog_id = (int)cat->u.integer;
                        }
                        const bencode_t *cont = bencode_dict_get(m, "content");
                        if (cont && cont->type == BENCODE_INT) {
                            peer->ut_content_id = (int)cont->u.integer;
                        }
                        const bencode_t *hp = bencode_dict_get(m, "ut_holepunch");
                        if (hp && hp->type == BENCODE_INT && hp->u.integer > 0) {
                            peer->ut_holepunch_id = (int)hp->u.integer;
                        }
                    }

                    const bencode_t *pk = bencode_dict_get(b, "p2pp_pk");
                    if (pk && pk->type == BENCODE_STRING && pk->u.string.len == 32) {
                        const bencode_t *root = bencode_dict_get(b, "p2pp_root");
                        const bencode_t *cert_b = bencode_dict_get(b, "p2pp_cert");
                        int identity_ok = 0;
                        if (root && root->type == BENCODE_STRING &&
                            root->u.string.len == 32 &&
                            cert_b && cert_b->type == BENCODE_STRING &&
                            cert_b->u.string.len > 0 &&
                            cert_b->u.string.len < sizeof(peer->remote_cert_token)) {
                            char token[1024];
                            memcpy(token, cert_b->u.string.data, cert_b->u.string.len);
                            token[cert_b->u.string.len] = '\0';
                            p2pp_device_cert_t cert;
                            const char *reason = NULL;
                            uint64_t now_unix = (uint64_t)time(NULL);
                            int cert_ok = 0;
                            if (p2pp_device_cert_from_token(token, &cert) == 0 &&
                                p2pp_device_cert_verify(&cert, now_unix,
                                                        P2PP_CLOCK_SKEW_SECONDS, &reason) &&
                                memcmp(cert.device_pk, pk->u.string.data, 32) == 0) {
                                const bencode_t *chain_b =
                                    bencode_dict_get(b, "p2pp_chain");
                                if (chain_b && chain_b->type == BENCODE_STRING &&
                                    chain_b->u.string.len > 0) {
                                    char chain_buf[8192];
                                    if (chain_b->u.string.len < sizeof(chain_buf)) {
                                        memcpy(chain_buf, chain_b->u.string.data,
                                               chain_b->u.string.len);
                                        chain_buf[chain_b->u.string.len] = '\0';
                                        const char *ptrs[P2PP_MAX_ROOT_CHAIN];
                                        size_t ntok = 0;
                                        char *save = NULL;
                                        for (char *tok = strtok_r(chain_buf, ",", &save);
                                             tok && ntok < P2PP_MAX_ROOT_CHAIN;
                                             tok = strtok_r(NULL, ",", &save)) {
                                            ptrs[ntok++] = tok;
                                        }
                                        if (ntok > 0) {
                                            p2pp_root_chain_t chain;
                                            if (p2pp_root_chain_from_tokens(
                                                    root->u.string.data, 0,
                                                    ptrs, ntok, now_unix,
                                                    P2PP_CLOCK_SKEW_SECONDS,
                                                    &chain, &reason) == 0) {
                                                uint8_t cur_pk[32];
                                                char cur_alg[16];
                                                if (p2pp_root_chain_current(
                                                        &chain, now_unix,
                                                        P2PP_CLOCK_SKEW_SECONDS,
                                                        cur_pk, cur_alg,
                                                        NULL, &reason) == 0 &&
                                                    memcmp(cur_pk, cert.root_pk, 32) == 0 &&
                                                    strcmp(cur_alg, cert.root_alg) == 0) {
                                                    cert_ok = 1;
                                                }
                                            }
                                        }
                                    }
                                } else if (memcmp(cert.root_pk, root->u.string.data, 32) == 0) {
                                    cert_ok = 1;
                                }
                            }
                            if (cert_ok) {
                                memcpy(peer->remote_device_pk, pk->u.string.data, 32);
                                peer->remote_device_pk_valid = 1;
                                memcpy(peer->remote_pk, root->u.string.data, 32);
                                peer->remote_pk_valid = 1;
                                memcpy(peer->remote_cert_token, token, cert_b->u.string.len + 1);
                                peer->remote_cert_valid = 1;
                                identity_ok = 1;
                            } else {
                                P2PP_WARN("peer %d presented invalid device certificate/chain: %s",
                                          peer->fd, reason ? reason : "verification failure");
                            }
                        } else {
                            /* Legacy peers without a signed device certificate
                               are no longer allowed to claim a person identity. */
                            P2PP_WARN("peer %d missing signed device certificate/root chain; "
                                      "refusing identity claim",
                                      peer->fd);
                        }
                        const bencode_t *conn = bencode_dict_get(b, "p2pp_conn");
                        if (conn && conn->type == BENCODE_INT)
                            peer->remote_conn_status = (int)conn->u.integer;
                        const bencode_t *port_b = bencode_dict_get(b, "p2pp_port");
                        if (port_b && port_b->type == BENCODE_INT &&
                            port_b->u.integer > 0 && port_b->u.integer < 65536)
                            peer->remote_listen_port = (int)port_b->u.integer;
                        if (identity_ok) {
                            P2PP_INFO("peer %d reported identity %02x%02x%02x%02x "
                                      "device %02x%02x%02x%02x conn=%d cert=%d",
                                      peer->fd,
                                      peer->remote_pk[0], peer->remote_pk[1],
                                      peer->remote_pk[2], peer->remote_pk[3],
                                      peer->remote_device_pk[0], peer->remote_device_pk[1],
                                      peer->remote_device_pk[2], peer->remote_device_pk[3],
                                      peer->remote_conn_status, peer->remote_cert_valid);
                        }
                    }

                    bencode_free(b);
                }
                P2PP_DEBUG("peer ext handshake: ut_metadata=%d ut_pex=%d holepunch=%d",
                           peer->ut_metadata_id, peer->ut_pex_id,
                           peer->ut_holepunch_id);
            } else {
                /* Extension message - dispatch to callback */
                if (peer->ext_cb) {
                    peer->ext_cb(peer->fd, ext_id, ext_data, ext_len, peer->ext_userdata);
                }
            }
        }
        break;

    default:
        P2PP_WARN("unknown message type %d", type);
        break;
    }

    size_t total = 4 + msg_len;
    memmove(peer->recv_buf, peer->recv_buf + total, peer->recv_len - total);
    peer->recv_len -= total;
    return 0;
}

int bt_peer_handle_data(p2pp_bt_peer_t *peer)
{
    if (!peer->recv_buf) {
        if (ensure_recv_capacity(peer, 4096) < 0) {
            peer->state = BT_STATE_ERROR;
            return -1;
        }
    }

    /* Grow buffer if full (large messages like piece data need room) */
    if (peer->recv_len >= peer->recv_cap) {
        if (ensure_recv_capacity(peer, 256 * 1024) < 0) {
            P2PP_WARN("peer recv buffer limit exceeded (%zu bytes)", peer->recv_len);
            peer->state = BT_STATE_ERROR;
            return -1;
        }
    }

    size_t avail = peer->recv_cap - peer->recv_len;
    ssize_t n = read(peer->fd, peer->recv_buf + peer->recv_len, avail);
    if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
        peer->state = BT_STATE_ERROR;
        return -1;
    }
    if (n == 0) {
        peer->state = BT_STATE_DONE;
        return -1;
    }

    peer->recv_len += n;

    P2PP_DEBUG("bt_peer_handle_data: read %zd bytes (total %zu, state=%d, recv_final=%d)",
               n, peer->recv_len, peer->state, peer->mse.recv_final);

    if (peer->mse.recv_final && n > 0) {
        mse_rc4_crypt(&peer->mse.rc4_recv,
                      peer->recv_buf + peer->recv_len - (size_t)n, (size_t)n);
    }

    int ret = 0;
    while (ret == 0) {
        size_t prev_len = peer->recv_len;
        switch (peer->state) {
        case BT_STATE_HANDSHAKE_RECV:
            ret = handle_handshake_recv(peer);
            break;
        case BT_STATE_MSE_INFOHASH:
            ret = handle_mse_infohash(peer);
            break;
        case BT_STATE_BITFIELD:
        case BT_STATE_IDLE:
        case BT_STATE_TRANSFER:
            ret = handle_message(peer);
            break;
        default:
            return 0;
        }
        if (ret == 0 && peer->recv_len == prev_len)
            break;
    }

    if (peer->send_len > 0 && flush_send_buf(peer) < 0)
        return -1;
    if (peer->send_overflow) {
        peer->state = BT_STATE_ERROR;
        return -1;
    }
    return ret;
}

int bt_peer_send_choke(p2pp_bt_peer_t *peer, int choke)
{
    peer->am_choking = choke;
    uint8_t msg[5] = {0, 0, 0, 1, (uint8_t)(choke ? 0 : 1)};
    enqueue_send(peer, msg, 5);
    return flush_send_buf(peer);
}

int bt_peer_send_interested(p2pp_bt_peer_t *peer, int interested)
{
    peer->am_interested = interested;
    uint8_t msg[5] = {0, 0, 0, 1, (uint8_t)(interested ? 2 : 3)};
    enqueue_send(peer, msg, 5);
    return flush_send_buf(peer);
}

int bt_peer_send_have(p2pp_bt_peer_t *peer, uint32_t piece)
{
    uint8_t msg[9] = {0, 0, 0, 5, P2PP_BT_MSG_HAVE};
    msg[5] = (piece >> 24) & 0xFF;
    msg[6] = (piece >> 16) & 0xFF;
    msg[7] = (piece >> 8) & 0xFF;
    msg[8] = piece & 0xFF;
    enqueue_send(peer, msg, 9);
    return flush_send_buf(peer);
}

int bt_peer_send_bitfield(p2pp_bt_peer_t *peer, const uint8_t *bf, size_t len)
{
    ensure_send_capacity(peer, 5 + len);
    uint8_t hdr[5] = {0, 0, 0, 0, P2PP_BT_MSG_BITFIELD};
    uint32_t total = 1 + len;
    hdr[0] = (total >> 24) & 0xFF;
    hdr[1] = (total >> 16) & 0xFF;
    hdr[2] = (total >> 8) & 0xFF;
    hdr[3] = total & 0xFF;
    enqueue_send(peer, hdr, 5);
    enqueue_send(peer, bf, len);
    return flush_send_buf(peer);
}

int bt_peer_send_request(p2pp_bt_peer_t *peer, uint32_t index,
                         uint32_t begin, uint32_t length)
{
    uint8_t msg[17] = {0, 0, 0, 13, P2PP_BT_MSG_REQUEST};
    msg[5] = (index >> 24) & 0xFF;
    msg[6] = (index >> 16) & 0xFF;
    msg[7] = (index >> 8) & 0xFF;
    msg[8] = index & 0xFF;
    msg[9] = (begin >> 24) & 0xFF;
    msg[10] = (begin >> 16) & 0xFF;
    msg[11] = (begin >> 8) & 0xFF;
    msg[12] = begin & 0xFF;
    msg[13] = (length >> 24) & 0xFF;
    msg[14] = (length >> 16) & 0xFF;
    msg[15] = (length >> 8) & 0xFF;
    msg[16] = length & 0xFF;

    peer->pending_request.index = index;
    peer->pending_request.begin = begin;
    peer->pending_request.length = length;

    enqueue_send(peer, msg, 17);
    return flush_send_buf(peer);
}

int bt_peer_send_piece(p2pp_bt_peer_t *peer, uint32_t index,
                       uint32_t begin, const uint8_t *data, uint32_t len)
{
    uint32_t payload = 9 + len;
    ensure_send_capacity(peer, 4 + payload);

    uint8_t hdr[4];
    hdr[0] = (payload >> 24) & 0xFF;
    hdr[1] = (payload >> 16) & 0xFF;
    hdr[2] = (payload >> 8) & 0xFF;
    hdr[3] = payload & 0xFF;
    enqueue_send(peer, hdr, 4);

    uint8_t type = P2PP_BT_MSG_PIECE;
    enqueue_send(peer, &type, 1);

    uint8_t ibuf[12];
    ibuf[0] = (index >> 24) & 0xFF;
    ibuf[1] = (index >> 16) & 0xFF;
    ibuf[2] = (index >> 8) & 0xFF;
    ibuf[3] = index & 0xFF;
    ibuf[4] = (begin >> 24) & 0xFF;
    ibuf[5] = (begin >> 16) & 0xFF;
    ibuf[6] = (begin >> 8) & 0xFF;
    ibuf[7] = begin & 0xFF;
    enqueue_send(peer, ibuf, 8);
    enqueue_send(peer, data, len);

    return flush_send_buf(peer);
}

int bt_peer_send_cancel(p2pp_bt_peer_t *peer, uint32_t index,
                        uint32_t begin, uint32_t length)
{
    uint8_t msg[17] = {0, 0, 0, 13, P2PP_BT_MSG_CANCEL};
    msg[5] = (index >> 24) & 0xFF;
    msg[6] = (index >> 16) & 0xFF;
    msg[7] = (index >> 8) & 0xFF;
    msg[8] = index & 0xFF;
    msg[9] = (begin >> 24) & 0xFF;
    msg[10] = (begin >> 16) & 0xFF;
    msg[11] = (begin >> 8) & 0xFF;
    msg[12] = begin & 0xFF;
    msg[13] = (length >> 24) & 0xFF;
    msg[14] = (length >> 16) & 0xFF;
    msg[15] = (length >> 8) & 0xFF;
    msg[16] = length & 0xFF;
    enqueue_send(peer, msg, 17);
    return flush_send_buf(peer);
}

int bt_peer_has_piece(const p2pp_bt_peer_t *peer, uint32_t piece)
{
    if (!peer->bitfield) return 0;
    size_t byte_idx = piece / 8;
    if (byte_idx >= peer->bitfield_len) return 0;
    return (peer->bitfield[byte_idx] >> (7 - (piece % 8))) & 1;
}

int bt_peer_flush(p2pp_bt_peer_t *peer)
{
    if (!peer || peer->send_len == 0) return 0;
    return flush_send_buf(peer);
}

void bt_peer_set_ext_callback(p2pp_bt_peer_t *peer, p2pp_ext_msg_cb cb,
                              void *userdata)
{
    peer->ext_cb = cb;
    peer->ext_userdata = userdata;
}

int bt_peer_send_ext_handshake(p2pp_bt_peer_t *peer, size_t metadata_size,
                               const uint8_t identity_pk[32],
                               int conn_status)
{
    return bt_peer_send_ext_handshake_ex(peer, metadata_size, identity_pk,
                                         NULL, NULL, NULL, conn_status, 0);
}

int bt_peer_send_ext_handshake_ex(p2pp_bt_peer_t *peer, size_t metadata_size,
                                  const uint8_t identity_pk[32],
                                  const uint8_t root_pk[32],
                                  const char *cert_token,
                                  const char *root_chain_csv,
                                  int conn_status,
                                  int listen_port)
{
    return bt_peer_send_ext_handshake_ex2(
        peer, metadata_size, identity_pk, root_pk, cert_token,
        root_chain_csv, conn_status, listen_port, 0);
}

int bt_peer_send_ext_handshake_ex2(p2pp_bt_peer_t *peer, size_t metadata_size,
                                   const uint8_t identity_pk[32],
                                   const uint8_t root_pk[32],
                                   const char *cert_token,
                                   const char *root_chain_csv,
                                   int conn_status,
                                   int listen_port,
                                   int advertise_holepunch)
{
    uint8_t buf[8192];
    size_t out_len = 0;
    const char *extensions = advertise_holepunch
        ? "ut_metadata,chat,torrents,outbox,catalog,content,ut_holepunch"
        : "ut_metadata,chat,torrents,outbox,catalog,content";

    if (p2pp_ext_handshake_encode_ex(buf, sizeof(buf), metadata_size,
                                     identity_pk, root_pk, cert_token,
                                     root_chain_csv,
                                     extensions,
                                     conn_status, listen_port,
                                     &out_len) < 0) {
        return -1;
    }

    P2PP_DEBUG("sending ext handshake (%zu bytes)", out_len);
    enqueue_send(peer, buf, out_len);
    peer->extensions_enabled = 1;
    return flush_send_buf(peer);
}

int bt_peer_send_extended(p2pp_bt_peer_t *peer, uint8_t ext_id,
                          const uint8_t *data, size_t len)
{
    P2PP_DEBUG("bt_peer_send_extended ext_id=%u len=%zu", ext_id, len);
    uint8_t hdr[5];
    uint32_t payload = 1 + 1 + (uint32_t)len;
    hdr[0] = (payload >> 24) & 0xFF;
    hdr[1] = (payload >> 16) & 0xFF;
    hdr[2] = (payload >> 8) & 0xFF;
    hdr[3] = payload & 0xFF;
    hdr[4] = P2PP_BT_MSG_EXTENDED;

    ensure_send_capacity(peer, 5 + 1 + len);
    enqueue_send(peer, hdr, 5);
    uint8_t eid = ext_id;
    enqueue_send(peer, &eid, 1);
    enqueue_send(peer, data, len);
    return flush_send_buf(peer);
}
