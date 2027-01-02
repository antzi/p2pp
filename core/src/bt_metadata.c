#include "p2pp/bt_metadata.h"
#include "p2pp/bt_wire.h"
#include "p2pp/bencode.h"
#include "p2pp/log.h"
#include <stdlib.h>
#include <string.h>
#include <sodium.h>
#include "sha1_compat.h"

int p2pp_parse_magnet(const char *magnet, uint8_t infohash_out[20],
                      char *name_out, size_t name_len)
{
    if (!magnet || strncmp(magnet, "magnet:", 7) != 0) return -1;

    memset(infohash_out, 0, 20);
    if (name_out && name_len > 0) name_out[0] = 0;

    const char *xt = strstr(magnet, "xt=urn:btih:");
    if (!xt) return -1;
    xt += 12;

    if (strlen(xt) >= 40) {
        for (int i = 0; i < 20; i++) {
            unsigned int byte;
            if (sscanf(xt + i * 2, "%2x", &byte) != 1) return -1;
            infohash_out[i] = (uint8_t)byte;
        }
    } else if (strlen(xt) >= 32) {
        /* Base32 encoded */
        static const char b32[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";
        uint8_t tmp[32];
        size_t len = strlen(xt);
        memset(tmp, 0, sizeof(tmp));
        for (size_t i = 0; i < len; i++) {
            const char *p = strchr(b32, xt[i]);
            if (!p) return -1;
            tmp[i] = (uint8_t)(p - b32);
        }
        for (int i = 0; i < 20; i++) {
            int byte_pos = i * 8 / 5;
            int bit_pos = i * 8 % 5;
            infohash_out[i] = (tmp[byte_pos] >> (3 - bit_pos)) & 0xFF;
            if (bit_pos > 3 && byte_pos + 1 < 32) {
                infohash_out[i] |= tmp[byte_pos + 1] << (8 - bit_pos);
            }
        }
    } else {
        return -1;
    }

    const char *dn = strstr(magnet, "dn=");
    if (dn && name_out && name_len > 0) {
        dn += 3;
        size_t i = 0;
        while (*dn && *dn != '&' && i < name_len - 1) {
            if (*dn == '%' && dn[1] && dn[2]) {
                unsigned int ch;
                if (sscanf(dn + 1, "%2x", &ch) == 1) {
                    name_out[i++] = (char)ch;
                    dn += 3;
                } else {
                    name_out[i++] = *dn++;
                }
            } else {
                name_out[i++] = *dn++;
            }
        }
        name_out[i] = 0;
    }

    return 0;
}

int p2pp_ext_handshake_encode(uint8_t *buf, size_t buf_cap,
                              size_t metadata_size,
                              const uint8_t identity_pk[32],
                              const char *our_extensions,
                              int conn_status,
                              size_t *out_len)
{
    return p2pp_ext_handshake_encode_ex(buf, buf_cap, metadata_size,
                                        identity_pk, NULL, NULL, NULL,
                                        our_extensions, conn_status, 0, out_len);
}

int p2pp_ext_handshake_encode_ex(uint8_t *buf, size_t buf_cap,
                                 size_t metadata_size,
                                 const uint8_t identity_pk[32],
                                 const uint8_t root_pk[32],
                                 const char *cert_token,
                                 const char *root_chain_csv,
                                 const char *our_extensions,
                                 int conn_status,
                                 int listen_port,
                                 size_t *out_len)
{
    /* BEP-10 extension handshake: bencoded dict with "m" dict
     * e.g. d1:mi1e5:ut_metadatai1e6:chati3ee
     * message type = 20 (extended) */
    bencode_t *dict = bencode_new_dict();

    /* Extension message mapping */
    bencode_t *m = bencode_new_dict();
    if (our_extensions) {
        const char *ext = our_extensions;
        int next_id = 1;
        while (*ext) {
            size_t nlen = 0;
            const char *next = ext;
            while (*next && *next != ',') { next++; nlen++; }
            char key[64];
            if (nlen < sizeof(key)) {
                memcpy(key, ext, nlen);
                key[nlen] = '\0';
                /* Keep stable IDs for Peeria's custom extensions even when
                   optional standard extensions (e.g. ut_pex) are not
                   advertised. IDs 1-7 match the daemon extension handlers. */
                int id = next_id;
                if (strcmp(key, "ut_metadata") == 0)
                    id = 1;
                else if (strcmp(key, "ut_pex") == 0)
                    id = 2;
                else if (strcmp(key, "chat") == 0)
                    id = 3;
                else if (strcmp(key, "torrents") == 0)
                    id = 4;
                else if (strcmp(key, "outbox") == 0)
                    id = 5;
                else if (strcmp(key, "catalog") == 0)
                    id = 6;
                else if (strcmp(key, "content") == 0)
                    id = 7;
                else if (strcmp(key, "ut_holepunch") == 0)
                    id = 8;
                bencode_dict_insert(m, key, bencode_new_int(id));
                if (id >= next_id)
                    next_id = id + 1;
            }
            ext = next;
            if (*ext == ',') ext++;
        }
    } else {
        bencode_dict_insert(m, "ut_metadata", bencode_new_int(1));
    }
    bencode_dict_insert(dict, "m", m);

    if (metadata_size > 0) {
        bencode_dict_insert(dict, "metadata_size",
                            bencode_new_int((int64_t)metadata_size));
    }

    if (identity_pk) {
        bencode_dict_insert(dict, "p2pp_pk",
                            bencode_new_string((const char *)identity_pk, 32));
        bencode_dict_insert(dict, "p2pp_conn",
                            bencode_new_int((int64_t)conn_status));
        if (listen_port > 0)
            bencode_dict_insert(dict, "p2pp_port",
                                bencode_new_int((int64_t)listen_port));
        if (root_pk)
            bencode_dict_insert(dict, "p2pp_root",
                                bencode_new_string((const char *)root_pk, 32));
        if (cert_token && cert_token[0])
            bencode_dict_insert(dict, "p2pp_cert",
                                bencode_new_string(cert_token, strlen(cert_token)));
        if (root_chain_csv && root_chain_csv[0])
            bencode_dict_insert(dict, "p2pp_chain",
                                bencode_new_string(root_chain_csv, strlen(root_chain_csv)));
    }

    size_t dict_len;
    char *encoded = bencode_encode(dict, &dict_len);
    bencode_free(dict);

    if (!encoded) return -1;
    if (dict_len > buf_cap) { bencode_encode_free(encoded); return -1; }

    /* Prepend BT message: [4-byte length][type=20][ext_id=0][dict] */
    uint32_t payload_len = (uint32_t)dict_len + 2; /* type(20) + ext_id(0) + dict */
    buf[0] = (payload_len >> 24) & 0xFF;
    buf[1] = (payload_len >> 16) & 0xFF;
    buf[2] = (payload_len >> 8) & 0xFF;
    buf[3] = payload_len & 0xFF;
    buf[4] = P2PP_BT_MSG_EXTENDED; /* msg type 20 */
    buf[5] = 0;                     /* ext_id 0 = extension handshake */
    memcpy(buf + 6, encoded, dict_len);

    *out_len = 4 + payload_len;
    bencode_encode_free(encoded);
    return 0;
}

int p2pp_ext_handshake_decode(const uint8_t *buf, size_t len,
                              p2pp_peer_ext_t *ext)
{
    memset(ext, 0, sizeof(*ext));

    size_t consumed = 0;
    bencode_t *b = bencode_decode((const char *)buf, len, &consumed);
    if (!b) return -1;

    if (b->type != BENCODE_DICT) { bencode_free(b); return -1; }

    const bencode_t *m = bencode_dict_get(b, "m");
    if (m && m->type == BENCODE_DICT) {
        const bencode_t *ut_meta = bencode_dict_get(m, "ut_metadata");
        if (ut_meta && ut_meta->type == BENCODE_INT) {
            ext->ut_metadata = (int)ut_meta->u.integer;
        }
        const bencode_t *ut_pex = bencode_dict_get(m, "ut_pex");
        if (ut_pex && ut_pex->type == BENCODE_INT) {
            ext->ut_pex = (int)ut_pex->u.integer;
        }
        const bencode_t *hp = bencode_dict_get(m, "ut_holepunch");
        if (hp && hp->type == BENCODE_INT) {
            ext->ut_holepunch = (int)hp->u.integer;
        }
        const bencode_t *tor = bencode_dict_get(m, "torrents");
        if (tor && tor->type == BENCODE_INT) {
            ext->torrents = (int)tor->u.integer;
        }
        const bencode_t *ob = bencode_dict_get(m, "outbox");
        if (ob && ob->type == BENCODE_INT) {
            ext->outbox = (int)ob->u.integer;
        }
    }

    const bencode_t *conn = bencode_dict_get(b, "p2pp_conn");
    if (conn && conn->type == BENCODE_INT)
        ext->conn_status = (int)conn->u.integer;

    ext->supports_extensions = 1;
    bencode_free(b);
    return 0;
}

int p2pp_ut_metadata_encode_request(uint8_t *buf, size_t buf_cap,
                                    uint32_t piece, size_t *out_len)
{
    /* BEP-9: request is bencode dict: d8:msg_typei0e5:piecei{piece}ee
     * Wrapped in extended message: len + 20 + ext_id + bencoded_dict */
    bencode_t *dict = bencode_new_dict();
    bencode_dict_insert(dict, "msg_type", bencode_new_int(P2PP_UT_METADATA_REQUEST));
    bencode_dict_insert(dict, "piece", bencode_new_int((int64_t)piece));

    size_t dict_len;
    char *encoded = bencode_encode(dict, &dict_len);
    bencode_free(dict);
    if (!encoded) return -1;

    /* Extended message: 4-byte len + type(20) + ext_id + dict */
    uint32_t payload_len = 1 + 1 + (uint32_t)dict_len;  /* type_byte + ext_id + dict */
    if (4 + payload_len > buf_cap) { bencode_encode_free(encoded); return -1; }

    buf[0] = (payload_len >> 24) & 0xFF;
    buf[1] = (payload_len >> 16) & 0xFF;
    buf[2] = (payload_len >> 8) & 0xFF;
    buf[3] = payload_len & 0xFF;
    buf[4] = P2PP_EXT_MSG_HANDSHAKE;  /* extended */
    buf[5] = 1;  /* ext_id for ut_metadata (default) */
    memcpy(buf + 6, encoded, dict_len);

    *out_len = 4 + payload_len;
    bencode_encode_free(encoded);
    return 0;
}

int p2pp_ut_metadata_encode_data(uint8_t *buf, size_t buf_cap,
                                 uint32_t piece, const uint8_t *data,
                                 size_t data_len, size_t *out_len)
{
    bencode_t *dict = bencode_new_dict();
    bencode_dict_insert(dict, "msg_type", bencode_new_int(P2PP_UT_METADATA_DATA));
    bencode_dict_insert(dict, "piece", bencode_new_int((int64_t)piece));
    bencode_dict_insert(dict, "total_size", bencode_new_int((int64_t)data_len));

    size_t dict_len;
    char *encoded = bencode_encode(dict, &dict_len);
    bencode_free(dict);
    if (!encoded) return -1;

    uint32_t payload_len = 1 + 1 + (uint32_t)dict_len + (uint32_t)data_len;
    if (4 + payload_len > buf_cap) { bencode_encode_free(encoded); return -1; }

    buf[0] = (payload_len >> 24) & 0xFF;
    buf[1] = (payload_len >> 16) & 0xFF;
    buf[2] = (payload_len >> 8) & 0xFF;
    buf[3] = payload_len & 0xFF;
    buf[4] = P2PP_EXT_MSG_HANDSHAKE;
    buf[5] = 1;  /* ext_id */
    memcpy(buf + 6, encoded, dict_len);
    memcpy(buf + 6 + dict_len, data, data_len);

    *out_len = 4 + payload_len;
    bencode_encode_free(encoded);
    return 0;
}

int p2pp_ut_metadata_encode_reject(uint8_t *buf, size_t buf_cap,
                                   uint32_t piece, size_t *out_len)
{
    bencode_t *dict = bencode_new_dict();
    bencode_dict_insert(dict, "msg_type", bencode_new_int(P2PP_UT_METADATA_REJECT));
    bencode_dict_insert(dict, "piece", bencode_new_int((int64_t)piece));

    size_t dict_len;
    char *encoded = bencode_encode(dict, &dict_len);
    bencode_free(dict);
    if (!encoded) return -1;

    uint32_t payload_len = 1 + 1 + (uint32_t)dict_len;
    if (4 + payload_len > buf_cap) { bencode_encode_free(encoded); return -1; }

    buf[0] = (payload_len >> 24) & 0xFF;
    buf[1] = (payload_len >> 16) & 0xFF;
    buf[2] = (payload_len >> 8) & 0xFF;
    buf[3] = payload_len & 0xFF;
    buf[4] = P2PP_EXT_MSG_HANDSHAKE;
    buf[5] = 1;
    memcpy(buf + 6, encoded, dict_len);

    *out_len = 4 + payload_len;
    bencode_encode_free(encoded);
    return 0;
}

int p2pp_ut_metadata_decode(const uint8_t *buf, size_t len,
                            int *msg_type, uint32_t *piece,
                            const uint8_t **data, size_t *data_len)
{
    if (len < 1) return -1;

    size_t consumed = 0;
    bencode_t *b = bencode_decode((const char *)buf, len, &consumed);
    if (!b) return -1;
    if (b->type != BENCODE_DICT) { bencode_free(b); return -1; }

    const bencode_t *mt = bencode_dict_get(b, "msg_type");
    const bencode_t *pc = bencode_dict_get(b, "piece");
    if (!mt || !pc) { bencode_free(b); return -1; }

    *msg_type = (int)mt->u.integer;
    *piece = (uint32_t)pc->u.integer;

    /* total_size is present in metadata_data responses (msg_type=1) */
    /* Callers can check total_size field of fetch struct */

    if (data) *data = buf + consumed;
    if (data_len) *data_len = len - consumed;

    bencode_free(b);
    return 0;
}

p2pp_meta_fetch_t *p2pp_meta_fetch_create(const uint8_t infohash[20])
{
    p2pp_meta_fetch_t *fetch = calloc(1, sizeof(*fetch));
    if (!fetch) return NULL;

    memcpy(fetch->infohash, infohash, 20);
    fetch->state = META_STATE_IDLE;
    fetch->active = 1;
    fetch->started_at = time(NULL);

    return fetch;
}

void p2pp_meta_fetch_destroy(p2pp_meta_fetch_t *fetch)
{
    if (!fetch) return;
    free(fetch->metadata);
    free(fetch);
}

int p2pp_meta_fetch_handle_data(p2pp_meta_fetch_t *fetch,
                                const uint8_t *metadata_buf,
                                size_t buf_len)
{
    if (!fetch || fetch->state == META_STATE_COMPLETE) return -1;

    int msg_type;
    uint32_t piece;
    const uint8_t *data;
    size_t data_len;

    if (p2pp_ut_metadata_decode(metadata_buf, buf_len, &msg_type,
                                 &piece, &data, &data_len) < 0) {
        return -1;
    }

    switch (msg_type) {
    case P2PP_UT_METADATA_DATA: {
        /* Extract total_size from the bencoded dict */
        size_t consumed = 0;
        bencode_t *b = bencode_decode((const char *)metadata_buf, buf_len, &consumed);
        if (b && b->type == BENCODE_DICT) {
            const bencode_t *ts = bencode_dict_get(b, "total_size");
            if (ts && ts->type == BENCODE_INT) {
                fetch->metadata_size = (size_t)ts->u.integer;
            }
        }
        if (b) bencode_free(b);

        if (!fetch->metadata) {
            fetch->metadata = calloc(1, P2PP_META_MAX_PIECES * P2PP_META_PIECE_SIZE);
            if (!fetch->metadata) return -1;
        }

        if (piece < P2PP_META_MAX_PIECES) {
            size_t offset = (size_t)piece * P2PP_META_PIECE_SIZE;
            size_t copy_len = data_len;
            if (offset + copy_len > P2PP_META_MAX_PIECES * P2PP_META_PIECE_SIZE) {
                copy_len = P2PP_META_MAX_PIECES * P2PP_META_PIECE_SIZE - offset;
            }
            memcpy(fetch->metadata + offset, data, copy_len);

            if (!(fetch->have_pieces[piece / 8] & (1 << (7 - (piece % 8))))) {
                fetch->have_pieces[piece / 8] |= (1 << (7 - (piece % 8)));
                fetch->metadata_received += copy_len;
            }
        }

        P2PP_DEBUG("metadata piece %u received (%zu bytes, total %zu/%zu)",
                    piece, data_len, fetch->metadata_received, fetch->metadata_size);

        if (fetch->metadata_size > 0 && fetch->metadata_received >= fetch->metadata_size) {
            fetch->state = META_STATE_COMPLETE;
            P2PP_DEBUG("metadata fetch complete (%zu bytes)", fetch->metadata_received);
        }
        break;
    }
    case P2PP_UT_METADATA_REJECT:
        P2PP_DEBUG("metadata piece %u rejected", piece);
        break;
    default:
        break;
    }

    return 0;
}

int p2pp_meta_fetch_verify(const p2pp_meta_fetch_t *fetch,
                           uint8_t infohash[20])
{
    if (!fetch || !fetch->metadata) return -1;

    /* Compute SHA-1 of metadata to verify it matches infohash */
    uint8_t hash[20];
    p2pp_sha1(fetch->metadata, fetch->metadata_received, hash);

    memcpy(infohash, hash, 20);
    return memcmp(hash, fetch->infohash, 20) == 0 ? 0 : -1;
}

int p2pp_meta_fetch_complete(const p2pp_meta_fetch_t *fetch)
{
    return fetch && fetch->state == META_STATE_COMPLETE;
}
