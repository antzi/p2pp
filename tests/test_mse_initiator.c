#include "p2pp/mse.h"
#include "p2pp/bt_metadata.h"
#include "p2pp/bt_pieces.h"
#include "p2pp/bencode.h"
#include "p2pp/log.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <openssl/bn.h>
#include <openssl/sha.h>
#include <sys/stat.h>

#define BT_PROTOCOL "BitTorrent protocol"
#define BT_PROTOCOL_LEN 19
#define BT_HANDSHAKE_LEN (1 + BT_PROTOCOL_LEN + 8 + 20 + 20)
#define PIECE_SIZE (256 * 1024)

static const uint8_t DH_G = 2;
static const uint8_t DH_P[MSE_DH_KEY_LEN] = {
    0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,
    0xC9,0x0F,0xDA,0xA2,0x21,0x68,0xC2,0x34,
    0xC4,0xC6,0x62,0x8B,0x80,0xDC,0x1C,0xD1,
    0x29,0x02,0x4E,0x08,0x8A,0x67,0xCC,0x74,
    0x02,0x0B,0xBE,0xA6,0x3B,0x13,0x9B,0x22,
    0x51,0x4A,0x08,0x79,0x8E,0x34,0x04,0xDD,
    0xEF,0x95,0x19,0xB3,0xCD,0x3A,0x43,0x1B,
    0x30,0x2B,0x0A,0x6D,0xF2,0x5F,0x14,0x37,
    0x4F,0xE1,0x35,0x6D,0x6D,0x51,0xC2,0x45,
    0xE4,0x85,0xB5,0x76,0x62,0x5E,0x7E,0xC6,
    0xF4,0x4C,0x42,0xE9,0xA6,0x37,0xED,0x6B,
    0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF
};

static int dh_generate_keypair(uint8_t pub_out[MSE_DH_KEY_LEN],
                                uint8_t priv_out[MSE_DH_KEY_LEN])
{
    BN_CTX *ctx = BN_CTX_new();
    BIGNUM *p = BN_bin2bn(DH_P, MSE_DH_KEY_LEN, NULL);
    BIGNUM *g = BN_new();
    BIGNUM *priv = BN_new();
    BIGNUM *pub = BN_new();
    BN_set_word(g, DH_G);
    BN_priv_rand(priv, 768, -1, -1);
    BN_mod_exp(pub, g, priv, p, ctx);
    memset(pub_out, 0, MSE_DH_KEY_LEN);
    int len = BN_num_bytes(pub);
    BN_bn2bin(pub, pub_out + (MSE_DH_KEY_LEN - len));
    memset(priv_out, 0, MSE_DH_KEY_LEN);
    int slen = BN_num_bytes(priv);
    BN_bn2bin(priv, priv_out + (MSE_DH_KEY_LEN - slen));
    BN_free(pub); BN_free(priv); BN_free(g); BN_free(p); BN_CTX_free(ctx);
    return 0;
}

static int dh_compute_shared(const uint8_t peer_pub[MSE_DH_KEY_LEN],
                              const uint8_t our_priv[MSE_DH_KEY_LEN],
                              uint8_t shared_out[MSE_DH_KEY_LEN])
{
    BN_CTX *ctx = BN_CTX_new();
    BIGNUM *p = BN_bin2bn(DH_P, MSE_DH_KEY_LEN, NULL);
    BIGNUM *pub = BN_bin2bn(peer_pub, MSE_DH_KEY_LEN, NULL);
    BIGNUM *priv = BN_bin2bn(our_priv, MSE_DH_KEY_LEN, NULL);
    BIGNUM *result = BN_new();
    BN_mod_exp(result, pub, priv, p, ctx);
    memset(shared_out, 0, MSE_DH_KEY_LEN);
    int len = BN_num_bytes(result);
    BN_bn2bin(result, shared_out + (MSE_DH_KEY_LEN - len));
    BN_free(result); BN_free(priv); BN_free(pub); BN_free(p); BN_CTX_free(ctx);
    return 0;
}

static int exact_read(int fd, uint8_t *buf, size_t len)
{
    size_t done = 0;
    while (done < len) {
        ssize_t n = read(fd, buf + done, len - done);
        if (n < 0) { if (errno == EAGAIN || errno == EWOULDBLOCK) { usleep(1000); continue; } return -1; }
        if (n == 0) return -1;
        done += n;
    }
    return 0;
}

static int exact_write(int fd, const uint8_t *buf, size_t len)
{
    size_t done = 0;
    while (done < len) {
        ssize_t n = write(fd, buf + done, len - done);
        if (n < 0) { if (errno == EAGAIN || errno == EWOULDBLOCK) { usleep(1000); continue; } return -1; }
        done += n;
    }
    return 0;
}

static void hex_dump(const char *label, const uint8_t *data, size_t len)
{
    fprintf(stderr, "[MSE-INIT] %s: ", label);
    for (size_t i = 0; i < len && i < 8; i++) fprintf(stderr, "%02x", data[i]);
    if (len > 8) fprintf(stderr, "...");
    fprintf(stderr, "\n");
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "Usage: %s <ip:port> <infohash_hex>\n", argv[0]);
        fprintf(stderr, "  Connects to a p2pp daemon via MSE/PE, downloads metadata + pieces.\n");
        return 1;
    }

    const char *addr_port = argv[1];
    const char *ih_hex = argv[2];

    uint8_t infohash[20];
    for (int i = 0; i < 20; i++) {
        unsigned int byte;
        if (sscanf(ih_hex + i * 2, "%2x", &byte) != 1) {
            fprintf(stderr, "ERROR: invalid infohash hex\n");
            return 1;
        }
        infohash[i] = (uint8_t)byte;
    }

    char ip[64];
    uint16_t port;
    const char *colon = strrchr(addr_port, ':');
    if (!colon) { fprintf(stderr, "ERROR: need ip:port\n"); return 1; }
    size_t iplen = colon - addr_port;
    if (iplen >= sizeof(ip)) iplen = sizeof(ip) - 1;
    memcpy(ip, addr_port, iplen);
    ip[iplen] = 0;
    port = (uint16_t)atoi(colon + 1);

    fprintf(stderr, "[MSE-INIT] connecting to %s:%d\n", ip, port);
    fprintf(stderr, "[MSE-INIT] infohash: "); hex_dump("", infohash, 20);

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { perror("socket"); return 1; }

    struct sockaddr_in sa = {0};
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    if (inet_pton(AF_INET, ip, &sa.sin_addr) != 1) {
        fprintf(stderr, "ERROR: invalid IP %s\n", ip);
        return 1;
    }
    if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
        perror("connect");
        return 1;
    }
    fprintf(stderr, "[MSE-INIT] TCP connected\n");

    /* ===== Phase 1: MSE/PE DH Exchange ===== */
    uint8_t my_pub[MSE_DH_KEY_LEN], my_priv[MSE_DH_KEY_LEN];
    dh_generate_keypair(my_pub, my_priv);
    fprintf(stderr, "[MSE-INIT] DH keypair generated\n");

    if (exact_write(fd, my_pub, MSE_DH_KEY_LEN) < 0) {
        fprintf(stderr, "ERROR: failed to send DH key\n");
        return 1;
    }
    fprintf(stderr, "[MSE-INIT] sent DH public key\n");

    uint8_t peer_pub[MSE_DH_KEY_LEN];
    if (exact_read(fd, peer_pub, MSE_DH_KEY_LEN) < 0) {
        fprintf(stderr, "ERROR: failed to receive DH key\n");
        return 1;
    }
    fprintf(stderr, "[MSE-INIT] received DH public key\n");

    uint8_t dh_shared[MSE_DH_KEY_LEN];
    dh_compute_shared(peer_pub, my_priv, dh_shared);
    fprintf(stderr, "[MSE-INIT] DH shared secret computed\n");

    uint8_t int_key[20];
    SHA1(dh_shared, MSE_DH_KEY_LEN, int_key);
    hex_dump("int_key", int_key, 5);

    /* ===== Phase 2: Infohash Block (encrypted with int_key[:5]) ===== */
    {
        /* hash = SHA1(padA(0) || DH_shared || my_pub) */
        uint8_t hash_input[MSE_DH_KEY_LEN + MSE_DH_KEY_LEN];
        memcpy(hash_input, dh_shared, MSE_DH_KEY_LEN);
        memcpy(hash_input + MSE_DH_KEY_LEN, my_pub, MSE_DH_KEY_LEN);
        uint8_t sha1_out[20];
        SHA1(hash_input, sizeof(hash_input), sha1_out);

        uint8_t block[40];
        for (int i = 0; i < 20; i++) block[i] = sha1_out[i] ^ infohash[i];
        memcpy(block + 20, infohash, 20);

        mse_rc4_t rc4;
        mse_rc4_init(&rc4, int_key, 5);
        mse_rc4_crypt(&rc4, block, sizeof(block));

        if (exact_write(fd, block, sizeof(block)) < 0) {
            fprintf(stderr, "ERROR: failed to send infohash block\n");
            return 1;
        }
        fprintf(stderr, "[MSE-INIT] sent infohash block (40 bytes, encrypted)\n");
    }

    /* ===== Phase 3: Derive Final Keys ===== */
    uint8_t combined[40];
    memcpy(combined, int_key, 20);
    memcpy(combined + 20, infohash, 20);
    uint8_t final_key[20];
    SHA1(combined, sizeof(combined), final_key);
    hex_dump("final_key", final_key, 5);

    mse_rc4_t rc4_send, rc4_recv;
    mse_rc4_init(&rc4_send, final_key, 5);
    mse_rc4_init(&rc4_recv, final_key, 5);

    /* ===== Phase 4: Send BT Handshake (encrypted) ===== */
    {
        uint8_t hs[BT_HANDSHAKE_LEN];
        memset(hs, 0, sizeof(hs));
        hs[0] = BT_PROTOCOL_LEN;
        memcpy(hs + 1, BT_PROTOCOL, BT_PROTOCOL_LEN);
        /* Reserved bytes: set extension bit (byte 5, bit 0x10) */
        hs[25] = 0x10;
        memcpy(hs + 28, infohash, 20);
        /* Peer ID: "-p2ppinit-test" */
        memcpy(hs + 48, "-p2ppmse_init00000000", 20);

        mse_rc4_crypt(&rc4_send, hs, sizeof(hs));
        if (exact_write(fd, hs, sizeof(hs)) < 0) {
            fprintf(stderr, "ERROR: failed to send BT handshake\n");
            return 1;
        }
        fprintf(stderr, "[MSE-INIT] sent BT handshake (encrypted)\n");
    }

    /* ===== Phase 5: Read daemon's response (encrypted) ===== */
    uint8_t recv_buf[256 * 1024];
    size_t recv_len = 0;

    /* Read from daemon - loop until we have enough for BT handshake */
    {
        while (recv_len < BT_HANDSHAKE_LEN) {
            ssize_t n = read(fd, recv_buf + recv_len, sizeof(recv_buf) - recv_len);
            if (n <= 0) { fprintf(stderr, "ERROR: no response from daemon\n"); return 1; }
            fprintf(stderr, "[MSE-INIT] read %zd bytes from daemon (total=%zu)\n", n, recv_len + n);
            mse_rc4_crypt(&rc4_recv, recv_buf + recv_len, n);
            recv_len += n;
        }
    }

    /* Parse daemon's BT handshake */
    if (recv_len < BT_HANDSHAKE_LEN) {
        fprintf(stderr, "ERROR: incomplete daemon handshake (%zu bytes)\n", recv_len);
        return 1;
    }
    if (recv_buf[0] != BT_PROTOCOL_LEN ||
        memcmp(recv_buf + 1, BT_PROTOCOL, BT_PROTOCOL_LEN) != 0) {
        fprintf(stderr, "ERROR: invalid daemon BT handshake (first byte=0x%02x)\n", recv_buf[0]);
        return 1;
    }
    fprintf(stderr, "[MSE-INIT] daemon BT handshake OK\n");
    hex_dump("daemon_peer_id", recv_buf + 48, 20);

    memmove(recv_buf, recv_buf + BT_HANDSHAKE_LEN, recv_len - BT_HANDSHAKE_LEN);
    recv_len -= BT_HANDSHAKE_LEN;

    /* ===== Phase 6: Send ext handshake + bitfield + interested ===== */
    {
        /* Extension handshake: d1:md11:ut_metadatai1eee
         * BT extended msg: [4-byte len][type=20][ext_id=0][payload]
         * length includes type byte: 1 (type) + 1 (ext_id) + payload */
        const char *ext_hs = "d1:md11:ut_metadatai1eee";
        size_t ext_hs_len = strlen(ext_hs);
        uint32_t total = 2 + ext_hs_len;
        uint8_t msg[256];
        msg[0] = (total >> 24); msg[1] = (total >> 16); msg[2] = (total >> 8); msg[3] = total;
        msg[4] = 20;
        msg[5] = 0;
        memcpy(msg + 6, ext_hs, ext_hs_len);

        mse_rc4_crypt(&rc4_send, msg, 6 + ext_hs_len);
        if (exact_write(fd, msg, 6 + ext_hs_len) < 0) {
            fprintf(stderr, "ERROR: failed to send ext handshake\n");
            return 1;
        }
        fprintf(stderr, "[MSE-INIT] sent ext handshake\n");
    }
    {
        /* Empty bitfield */
        uint8_t bf[5] = {0, 0, 0, 1, 5};
        mse_rc4_crypt(&rc4_send, bf, 5);
        if (exact_write(fd, bf, 5) < 0) return 1;
        fprintf(stderr, "[MSE-INIT] sent empty bitfield\n");
    }
    {
        /* Interested */
        uint8_t msg[5] = {0, 0, 0, 1, 2};
        mse_rc4_crypt(&rc4_send, msg, 5);
        if (exact_write(fd, msg, 5) < 0) return 1;
        fprintf(stderr, "[MSE-INIT] sent interested\n");
    }

    /* ===== Phase 7: Parse daemon messages (ext handshake, bitfield, unchoke) ===== */
    int ext_handshake_done = 0;
    int ut_metadata_id = 0;
    int bitfield_done = 0;
    int unchoke_done = 0;
    uint8_t *info_dict = NULL;
    size_t info_dict_len = 0;

    while (!ext_handshake_done || !bitfield_done || !unchoke_done || !info_dict) {
        /* Read more data if buffer exhausted */
        if (recv_len < 4) {
            ssize_t n = read(fd, recv_buf + recv_len, sizeof(recv_buf) - recv_len);
            if (n <= 0) { fprintf(stderr, "ERROR: connection closed\n"); break; }
            mse_rc4_crypt(&rc4_recv, recv_buf + recv_len, n);
            recv_len += n;
        }

        while (recv_len >= 4) {
            uint32_t mlen = ((uint32_t)recv_buf[0] << 24) | ((uint32_t)recv_buf[1] << 16) |
                            ((uint32_t)recv_buf[2] << 8) | recv_buf[3];
            if (mlen > 10 * 1024 * 1024) { fprintf(stderr, "ERROR: msg too large %u\n", mlen); return 1; }
            if (recv_len < 4 + mlen) {
                ssize_t n = read(fd, recv_buf + recv_len, sizeof(recv_buf) - recv_len);
                if (n <= 0) { fprintf(stderr, "ERROR: connection closed mid-msg\n"); goto done_read; }
                mse_rc4_crypt(&rc4_recv, recv_buf + recv_len, n);
                recv_len += n;
                continue;
            }

            uint8_t mtype = recv_buf[4];
            uint8_t *payload = recv_buf + 5;
            uint32_t plen = mlen - 1;

            if (mtype == 20 && plen > 0) {
                uint8_t ext_type = payload[0];
                const uint8_t *ext_data = payload + 1;
                size_t ext_len = plen - 1;

                if (ext_type == 0) {
                    fprintf(stderr, "[MSE-INIT] ext handshake received (%zu bytes)\n", ext_len);
                    ext_handshake_done = 1;

                    /* Parse bencoded dict */
                    size_t consumed = 0;
                    bencode_t *b = bencode_decode((const char *)ext_data, ext_len, &consumed);
                    if (b && b->type == BENCODE_DICT) {
                        const bencode_t *m = bencode_dict_get(b, "m");
                        if (m && m->type == BENCODE_DICT) {
                            const bencode_t *ut = bencode_dict_get(m, "ut_metadata");
                            if (ut && ut->type == BENCODE_INT) {
                                ut_metadata_id = (int)ut->u.integer;
                                fprintf(stderr, "[MSE-INIT] ut_metadata_id = %d\n", ut_metadata_id);
                            }
                        }
                        bencode_free(b);
                    }
                } else if (ext_type == ut_metadata_id && ut_metadata_id > 0) {
                    int msg_type = -1, piece_idx = -1;
                    const uint8_t *data_ptr = NULL;
                    size_t data_len = 0;

                    size_t consumed = 0;
                    bencode_t *b = bencode_decode((const char *)ext_data, ext_len, &consumed);
                    if (b && b->type == BENCODE_DICT) {
                        const bencode_t *mt = bencode_dict_get(b, "msg_type");
                        if (mt && mt->type == BENCODE_INT) msg_type = (int)mt->u.integer;
                        const bencode_t *pc = bencode_dict_get(b, "piece");
                        if (pc && pc->type == BENCODE_INT) piece_idx = (int)pc->u.integer;
                        const bencode_t *dt = bencode_dict_get(b, "data");
                        if (dt && dt->type == BENCODE_STRING && dt->u.string.len > 0) {
                            info_dict = malloc(dt->u.string.len);
                            if (info_dict) {
                                memcpy(info_dict, dt->u.string.data, dt->u.string.len);
                                info_dict_len = dt->u.string.len;
                            }
                        }
                        bencode_free(b);
                    }

                    fprintf(stderr, "[MSE-INIT] ut_metadata: type=%d piece=%d data_len=%zu\n",
                            msg_type, piece_idx, info_dict_len);

                    if (info_dict && info_dict_len > 0) {
                        fprintf(stderr, "[MSE-INIT] metadata received: %zu bytes\n", info_dict_len);
                    }
                }
            } else if (mtype == 5) {
                fprintf(stderr, "[MSE-INIT] bitfield (%u bytes)\n", plen);
                bitfield_done = 1;
            } else if (mtype == 1) {
                fprintf(stderr, "[MSE-INIT] unchoke\n");
                unchoke_done = 1;
            } else if (mtype == 4) {
                uint32_t idx = ((uint32_t)payload[0] << 24) | ((uint32_t)payload[1] << 16) |
                               ((uint32_t)payload[2] << 8) | payload[3];
                fprintf(stderr, "[MSE-INIT] have piece %u\n", idx);
            } else if (mtype == 0) {
                fprintf(stderr, "[MSE-INIT] choke\n");
            } else {
                fprintf(stderr, "[MSE-INIT] msg type=%d len=%u\n", mtype, mlen);
            }

            memmove(recv_buf, recv_buf + 4 + mlen, recv_len - (4 + mlen));
            recv_len -= (4 + mlen);
        }
        done_read:;

        /* Request metadata after ext handshake */
        if (ext_handshake_done && ut_metadata_id > 0 && !info_dict) {
            fprintf(stderr, "[MSE-INIT] requesting metadata piece 0...\n");
            const char *meta_req = "d8:msg_typei0e5:piecei0ee";
            size_t meta_req_len = strlen(meta_req);
            uint32_t total = 2 + meta_req_len;  /* type(1) + ext_id(1) + payload */
            uint8_t msg[256];
            msg[0] = (total >> 24); msg[1] = (total >> 16); msg[2] = (total >> 8); msg[3] = total;
            msg[4] = 20;
            msg[5] = (uint8_t)ut_metadata_id;
            memcpy(msg + 6, meta_req, meta_req_len);
            mse_rc4_crypt(&rc4_send, msg, 6 + meta_req_len);
            if (exact_write(fd, msg, 6 + meta_req_len) < 0) {
                fprintf(stderr, "ERROR: failed to send metadata request\n");
                return 1;
            }
        }

        /* If we have everything, break */
        if (ext_handshake_done && bitfield_done && unchoke_done && info_dict) break;
    }

    if (!info_dict) {
        fprintf(stderr, "[MSE-RESULT] FAIL - no metadata received\n");
        close(fd);
        return 1;
    }

    /* ===== Phase 8: Parse metadata and download pieces ===== */
    size_t consumed = 0;
    bencode_t *b = bencode_decode((const char *)info_dict, info_dict_len, &consumed);
    if (!b) {
        fprintf(stderr, "ERROR: failed to parse info dict\n");
        return 1;
    }

    int64_t piece_length = 0, file_length = 0;
    const char *pieces_data = NULL;
    size_t pieces_len = 0;

    const bencode_t *pl = bencode_dict_get(b, "piece length");
    if (pl && pl->type == BENCODE_INT) piece_length = pl->u.integer;
    const bencode_t *fl = bencode_dict_get(b, "length");
    if (fl && fl->type == BENCODE_INT) file_length = fl->u.integer;
    const bencode_t *pc = bencode_dict_get(b, "pieces");
    if (pc && pc->type == BENCODE_STRING) {
        pieces_data = pc->u.string.data;
        pieces_len = pc->u.string.len;
    }

    fprintf(stderr, "[MSE-INIT] piece_length=%ld, file_length=%ld, pieces=%zu\n",
            (long)piece_length, (long)file_length, pieces_len);

    if (piece_length <= 0 || pieces_len == 0 || file_length <= 0) {
        fprintf(stderr, "ERROR: invalid torrent info\n");
        bencode_free(b);
        return 1;
    }

    uint32_t num_pieces = pieces_len / 20;
    fprintf(stderr, "[MSE-INIT] num_pieces=%u\n", num_pieces);

    p2pp_pieces_info_t *pi = bt_pieces_info_create((uint32_t)piece_length, (uint64_t)file_length,
                                                    (const uint8_t *)pieces_data, num_pieces);
    p2pp_piece_state_t *ps = bt_piece_state_create(num_pieces);

    /* Request all pieces (one at a time) */
    const char *outpath = "/tmp/mse_initiator_test.bin";
    for (uint32_t p = 0; p < num_pieces; p++) {
        uint32_t plen = (uint32_t)piece_length;
        if ((uint64_t)p * piece_length + piece_length > (uint64_t)file_length)
            plen = (uint32_t)(file_length - (uint64_t)p * piece_length);

        uint8_t req[17];
        req[0] = 0; req[1] = 0; req[2] = 0; req[3] = 13;
        req[4] = 6;
        req[5] = (p >> 24) & 0xFF; req[6] = (p >> 16) & 0xFF;
        req[7] = (p >> 8) & 0xFF; req[8] = p & 0xFF;
        req[9] = 0; req[10] = 0; req[11] = 0; req[12] = 0;
        req[13] = (plen >> 24) & 0xFF; req[14] = (plen >> 16) & 0xFF;
        req[15] = (plen >> 8) & 0xFF; req[16] = plen & 0xFF;

        mse_rc4_crypt(&rc4_send, req, sizeof(req));
        if (exact_write(fd, req, sizeof(req)) < 0) {
            fprintf(stderr, "ERROR: failed to send request for piece %u\n", p);
            break;
        }
    }
    fprintf(stderr, "[MSE-INIT] requested %u pieces\n", num_pieces);

    /* Receive all pieces */
    uint8_t raw[256 * 1024];
    while (!bt_piece_state_all_have(ps)) {
        ssize_t n = read(fd, raw, sizeof(raw));
        if (n <= 0) { fprintf(stderr, "ERROR: connection lost during download\n"); break; }
        mse_rc4_crypt(&rc4_recv, raw, n);

        if (recv_len + n > sizeof(recv_buf)) {
            fprintf(stderr, "ERROR: recv buffer overflow\n");
            break;
        }
        memcpy(recv_buf + recv_len, raw, n);
        recv_len += n;

        while (recv_len >= 4) {
            uint32_t mlen = ((uint32_t)recv_buf[0] << 24) | ((uint32_t)recv_buf[1] << 16) |
                            ((uint32_t)recv_buf[2] << 8) | recv_buf[3];
            if (recv_len < 4 + mlen) break;

            uint8_t mtype = recv_buf[4];

            if (mtype == 7 && mlen >= 13) {
                uint32_t idx = ((uint32_t)recv_buf[5] << 24) | ((uint32_t)recv_buf[6] << 16) |
                               ((uint32_t)recv_buf[7] << 8) | recv_buf[8];
                uint8_t *data = recv_buf + 13;
                uint32_t dlen = mlen - 9;

                if (bt_verify_piece(pi, idx, data, dlen) == 0) {
                    bt_write_piece(pi, outpath, idx, data, dlen);
                    bt_piece_state_set(ps, idx);
                    fprintf(stderr, "\r[MSE-INIT] piece %u/%u OK (%u bytes)", idx + 1, num_pieces, dlen);
                } else {
                    fprintf(stderr, "\n[MSE-INIT] piece %u hash mismatch!\n", idx);
                }
            } else if (mtype != 7) {
                fprintf(stderr, "[MSE-INIT] msg type=%d len=%u\n", mtype, mlen);
            }

            memmove(recv_buf, recv_buf + 4 + mlen, recv_len - (4 + mlen));
            recv_len -= (4 + mlen);
        }
    }

    fprintf(stderr, "\n");

    /* Verify output file */
    struct stat st;
    if (stat(outpath, &st) == 0 && (uint64_t)st.st_size == (uint64_t)file_length) {
        fprintf(stderr, "[MSE-RESULT] PASS - MSE/PE download complete (%zu bytes)\n", (size_t)st.st_size);
        fprintf(stderr, "[RESULT] PASS\n");
    } else {
        fprintf(stderr, "[MSE-RESULT] FAIL - file size mismatch (got %zu, expected %ld)\n",
                st.st_size, (long)file_length);
        fprintf(stderr, "[RESULT] FAIL\n");
    }

    bt_pieces_info_destroy(pi);
    bt_piece_state_destroy(ps);
    bencode_free(b);
    free(info_dict);
    close(fd);
    return 0;
}
