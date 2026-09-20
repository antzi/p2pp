#ifndef P2PP_BT_CREATE_H
#define P2PP_BT_CREATE_H

#include <stdint.h>
#include <stddef.h>

typedef struct {
    char *name;
    uint64_t length;
    char *path;
} p2pp_torrent_file_t;

typedef struct {
    char *announce;
    char *name;
    uint32_t piece_size;
    uint64_t total_size;
    p2pp_torrent_file_t *files;
    uint32_t num_files;
    uint8_t *pieces;           /* dynamically allocated: num_pieces * 20 bytes */
} p2pp_torrent_t;

p2pp_torrent_t *bt_torrent_create_single(const char *name,
                                          const char *filepath,
                                          uint64_t file_size,
                                          uint32_t piece_size);
p2pp_torrent_t *bt_torrent_parse_info(const uint8_t *info_data, size_t info_len);
void bt_torrent_destroy(p2pp_torrent_t *t);

int bt_torrent_compute_pieces(p2pp_torrent_t *t, const char *filepath);

char *bt_torrent_encode(const p2pp_torrent_t *t, size_t *out_len);
void bt_torrent_encode_free(char *data);

char *bt_magnet_link(const uint8_t infohash[20], const char *name,
                     char *out, size_t out_len);

int bt_torrent_infohash(const p2pp_torrent_t *t, uint8_t infohash[20]);

char *bt_torrent_encode_info(const p2pp_torrent_t *t, size_t *out_len);

#endif
