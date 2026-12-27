#include "p2pp/bt_create.h"
#include "p2pp/bencode.h"
#include "p2pp/log.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <sodium.h>
#include "sha1_compat.h"

#define BT_DEFAULT_PIECE_SIZE (256 * 1024)

static void write_u8(char *buf, uint8_t val)
{
    buf[0] = val;
}

static void write_u32_be(char *buf, uint32_t val)
{
    buf[0] = (val >> 24) & 0xFF;
    buf[1] = (val >> 16) & 0xFF;
    buf[2] = (val >> 8) & 0xFF;
    buf[3] = val & 0xFF;
}

static uint32_t read_u32_be(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | p[3];
}

p2pp_torrent_t *bt_torrent_create_single(const char *name,
                                          const char *filepath,
                                          uint64_t file_size,
                                          uint32_t piece_size)
{
    p2pp_torrent_t *t = calloc(1, sizeof(*t));
    if (!t) return NULL;

    t->name = strdup(name);
    t->piece_size = piece_size ? piece_size : BT_DEFAULT_PIECE_SIZE;
    t->total_size = file_size;
    t->num_files = 1;
    t->files = calloc(1, sizeof(p2pp_torrent_file_t));
    t->files[0].name = strdup(name);
    t->files[0].length = file_size;
    t->files[0].path = strdup(filepath);

    return t;
}

static int torrent_name_is_safe(const char *name, size_t len)
{
    if (!name || len == 0 || len > 255) return 0;
    if ((len == 1 && name[0] == '.') ||
        (len == 2 && name[0] == '.' && name[1] == '.'))
        return 0;
    for (size_t i = 0; i < len; ++i) {
        const unsigned char c = (unsigned char)name[i];
        if (c == '/' || c == '\\' || c == 0 || c < 0x20 || c == 0x7f)
            return 0;
    }
    return 1;
}

p2pp_torrent_t *bt_torrent_parse_info(const uint8_t *info_data, size_t info_len)
{
    if (!info_data || info_len == 0) return NULL;

    size_t consumed = 0;
    bencode_t *info = bencode_decode((const char *)info_data, info_len, &consumed);
    if (!info || info->type != BENCODE_DICT) {
        if (info) bencode_free(info);
        return NULL;
    }

    p2pp_torrent_t *t = calloc(1, sizeof(*t));
    if (!t) { bencode_free(info); return NULL; }

    const bencode_t *name_b = bencode_dict_get(info, "name");
    if (name_b && name_b->type == BENCODE_STRING) {
        if (!torrent_name_is_safe((const char *)name_b->u.string.data,
                                  name_b->u.string.len)) {
            bencode_free(info);
            bt_torrent_destroy(t);
            return NULL;
        }
        t->name = malloc(name_b->u.string.len + 1);
        if (t->name) {
            memcpy(t->name, name_b->u.string.data, name_b->u.string.len);
            t->name[name_b->u.string.len] = '\0';
        }
    }

    t->piece_size = (uint32_t)bencode_dict_get_int(info, "piece length");

    const bencode_t *pieces_b = bencode_dict_get(info, "pieces");
    if (pieces_b && pieces_b->type == BENCODE_STRING && pieces_b->u.string.len > 0) {
        t->pieces = malloc(pieces_b->u.string.len);
        if (t->pieces)
            memcpy(t->pieces, pieces_b->u.string.data, pieces_b->u.string.len);
    }

    const bencode_t *length_b = bencode_dict_get(info, "length");
    if (length_b && length_b->type == BENCODE_INT) {
        t->total_size = (uint64_t)length_b->u.integer;
        t->num_files = 1;
        t->files = calloc(1, sizeof(p2pp_torrent_file_t));
        if (t->files) {
            t->files[0].name = t->name ? strdup(t->name) : NULL;
            t->files[0].length = t->total_size;
        }
    }

    bencode_free(info);
    return t;
}

void bt_torrent_destroy(p2pp_torrent_t *t)
{
    if (!t) return;
    free(t->name);
    free(t->announce);
    free(t->pieces);
    if (t->files) {
        for (uint32_t i = 0; i < t->num_files; i++) {
            free(t->files[i].name);
            free(t->files[i].path);
        }
        free(t->files);
    }
    free(t);
}

static uint32_t compute_num_pieces(uint64_t total_size, uint32_t piece_size)
{
    if (total_size == 0) return 0;
    return (uint32_t)((total_size + piece_size - 1) / piece_size);
}

int bt_torrent_compute_pieces(p2pp_torrent_t *t, const char *filepath)
{
    if (!t || !filepath) return -1;

    FILE *f = fopen(filepath, "rb");
    if (!f) return -1;

    uint64_t total = 0;
    uint32_t num_pieces = compute_num_pieces(t->total_size, t->piece_size);
    if (num_pieces == 0) { fclose(f); return -1; }

    /* Allocate pieces array */
    free(t->pieces);
    uint8_t *new_buf = calloc(num_pieces, 20);
    if (!new_buf) { fclose(f); return -1; }
    t->pieces = new_buf;

    uint8_t piece_buf[BT_DEFAULT_PIECE_SIZE];

    for (uint32_t i = 0; i < num_pieces; i++) {
        uint32_t to_read = t->piece_size;
        if (i == num_pieces - 1 && t->total_size % t->piece_size != 0) {
            to_read = t->total_size % t->piece_size;
        }

        size_t got = fread(piece_buf, 1, to_read, f);
        if (got != to_read) {
            fclose(f);
            return -1;
        }

        p2pp_sha1(piece_buf, got, new_buf + i * 20);
        total += got;
    }

    fclose(f);

    P2PP_INFO("computed %u pieces for %s", num_pieces, t->name);
    return 0;
}

char *bt_torrent_encode(const p2pp_torrent_t *t, size_t *out_len)
{
    if (!t || !out_len) return NULL;

    /* Build bencoded dictionary manually — keys must be in alphabetical
     * order per BEP-3, otherwise the infohash won't match other clients.
     *
     * Outer dict: d[announce]4:info<info_dict>e
     * Info dict keys (alphabetical): 6:length 4:name 12:piece length 6:pieces
     */
    uint32_t num_pieces = compute_num_pieces(t->total_size, t->piece_size);
    size_t pieces_bytes = (size_t)num_pieces * 20;
    size_t name_len = strlen(t->name);
    /* header: d + announce + 4:info d + 6:length i...e + 4:name + 12:piece length i...e + 6:pieces ... + e + e */
    size_t header = 1 + (t->announce ? (10 + strlen(t->announce)) : 0)
                  + 6 + 1 + 9 + 10 + 14 + (size_t)(name_len < 10 ? 1 : name_len < 100 ? 2 : name_len < 1000 ? 3 : 4) + name_len
                  + 16 + 12 + 10
                  + 9 + (size_t)(pieces_bytes < 10 ? 1 : pieces_bytes < 100 ? 2 : pieces_bytes < 1000 ? 3 : pieces_bytes < 10000 ? 4 : pieces_bytes < 100000 ? 5 : pieces_bytes < 1000000 ? 6 : 7) + 2;
    size_t buf_size = header + pieces_bytes + 32;
    char *buf = malloc(buf_size);
    if (!buf) return NULL;
    size_t pos = 0;

    buf[pos++] = 'd';

    /* announce (outer dict key, before info) */
    if (t->announce) {
        pos += snprintf(buf + pos, buf_size - pos, "8:announce");
        pos += snprintf(buf + pos, buf_size - pos, "%zu:%s",
                        strlen(t->announce), t->announce);
    }

    /* info dictionary — keys in alphabetical order */
    pos += snprintf(buf + pos, buf_size - pos, "4:infod");

    /* 6:length */
    pos += snprintf(buf + pos, buf_size - pos, "6:length");
    pos += snprintf(buf + pos, buf_size - pos, "i%llue",
                    (unsigned long long)t->total_size);

    /* 4:name */
    pos += snprintf(buf + pos, buf_size - pos, "4:name");
    pos += snprintf(buf + pos, buf_size - pos, "%zu:%s",
                    strlen(t->name), t->name);

    /* 12:piece length */
    pos += snprintf(buf + pos, buf_size - pos, "12:piece length");
    pos += snprintf(buf + pos, buf_size - pos, "i%ue", t->piece_size);

    /* 6:pieces (raw binary) */
    pos += snprintf(buf + pos, buf_size - pos, "6:pieces");
    pos += snprintf(buf + pos, buf_size - pos, "%u:", num_pieces * 20);
    memcpy(buf + pos, t->pieces, num_pieces * 20);
    pos += num_pieces * 20;

    /* close info dict */
    pos += snprintf(buf + pos, buf_size - pos, "e");

    /* close outer dict */
    buf[pos++] = 'e';

    *out_len = pos;
    return buf;
}

void bt_torrent_encode_free(char *data)
{
    free(data);
}

char *bt_magnet_link(const uint8_t infohash[20], const char *name,
                     char *out, size_t out_len)
{
    char hex[41];
    for (int i = 0; i < 20; i++) {
        snprintf(hex + i * 2, 3, "%02x", infohash[i]);
    }

    size_t written = snprintf(out, out_len,
                              "magnet:?xt=urn:btih:%s", hex);

    if (name && written < out_len) {
        char *encoded_name = calloc(1, strlen(name) * 3 + 1);
        if (encoded_name) {
            size_t j = 0;
            for (size_t i = 0; name[i] && j < strlen(name) * 3; i++) {
                if ((name[i] >= 'a' && name[i] <= 'z') ||
                    (name[i] >= 'A' && name[i] <= 'Z') ||
                    (name[i] >= '0' && name[i] <= '9') ||
                    name[i] == '-' || name[i] == '_' || name[i] == '.' || name[i] == '~') {
                    encoded_name[j++] = name[i];
                } else {
                    j += snprintf(encoded_name + j, 4, "%%%02X", (uint8_t)name[i]);
                }
            }
            snprintf(out + written, out_len - written, "&dn=%s", encoded_name);
            free(encoded_name);
        }
    }

    return out;
}

int bt_torrent_infohash(const p2pp_torrent_t *t, uint8_t infohash[20])
{
    size_t encoded_len;
    char *encoded = bt_torrent_encode(t, &encoded_len);
    if (!encoded) return -1;

    /* Find the info dict value — skip "4:info" prefix (6 bytes) */
    const char *info_start = strstr(encoded, "4:info");
    if (!info_start) { free(encoded); return -1; }

    const char *value_start = info_start + 6;
    /* Exclude the trailing outer-dict closing 'e' (last byte of encoded) */
    size_t info_len = encoded_len - (value_start - encoded) - 1;

    p2pp_sha1((const unsigned char *)value_start, info_len, infohash);

    free(encoded);
    return 0;
}

char *bt_torrent_encode_info(const p2pp_torrent_t *t, size_t *out_len)
{
    if (!t || !out_len) return NULL;

    uint32_t num_pieces = compute_num_pieces(t->total_size, t->piece_size);
    size_t pieces_bytes = (size_t)num_pieces * 20;
    size_t name_len = strlen(t->name);

    size_t buf_size = 6 + 1 + 9 + 10 + 14
        + (name_len < 10 ? 1 : name_len < 100 ? 2 : name_len < 1000 ? 3 : 4) + name_len
        + 16 + 12 + 10
        + 9 + (pieces_bytes < 10 ? 1 : pieces_bytes < 100 ? 2 : pieces_bytes < 1000 ? 3 : pieces_bytes < 10000 ? 4 : pieces_bytes < 100000 ? 5 : pieces_bytes < 1000000 ? 6 : 7) + 2
        + pieces_bytes + 32;

    char *buf = malloc(buf_size);
    if (!buf) return NULL;
    size_t pos = 0;

    buf[pos++] = 'd';

    pos += snprintf(buf + pos, buf_size - pos, "6:length");
    pos += snprintf(buf + pos, buf_size - pos, "i%llue",
                    (unsigned long long)t->total_size);

    pos += snprintf(buf + pos, buf_size - pos, "4:name");
    pos += snprintf(buf + pos, buf_size - pos, "%zu:%s",
                    strlen(t->name), t->name);

    pos += snprintf(buf + pos, buf_size - pos, "12:piece length");
    pos += snprintf(buf + pos, buf_size - pos, "i%ue", t->piece_size);

    pos += snprintf(buf + pos, buf_size - pos, "6:pieces");
    pos += snprintf(buf + pos, buf_size - pos, "%u:", num_pieces * 20);
    memcpy(buf + pos, t->pieces, num_pieces * 20);
    pos += num_pieces * 20;

    buf[pos++] = 'e';

    *out_len = pos;
    return buf;
}
