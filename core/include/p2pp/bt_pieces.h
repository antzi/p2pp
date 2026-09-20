#ifndef P2PP_BT_PIECES_H
#define P2PP_BT_PIECES_H

#include <stdint.h>
#include <stddef.h>

#define P2PP_PIECE_SIZE_DEFAULT  (256 * 1024)
#define P2PP_BLOCK_SIZE          16384

typedef struct {
    uint8_t **piece_hashes;     /* [num_pieces][20] */
    uint32_t num_pieces;
    uint32_t piece_size;
    uint64_t total_size;
    int piece_size_last;        /* size of last piece (may be smaller) */
} p2pp_pieces_info_t;

typedef struct {
    uint8_t *have;              /* bitfield: which pieces we have */
    size_t have_len;
    uint32_t num_pieces;
    uint32_t num_have;          /* count of pieces we have */
} p2pp_piece_state_t;

p2pp_pieces_info_t *bt_pieces_info_create(uint32_t piece_size,
                                          uint64_t total_size,
                                          const uint8_t *piece_hashes,
                                          uint32_t num_hashes);
void bt_pieces_info_destroy(p2pp_pieces_info_t *info);

p2pp_piece_state_t *bt_piece_state_create(uint32_t num_pieces);
void bt_piece_state_destroy(p2pp_piece_state_t *state);

int bt_piece_state_has(const p2pp_piece_state_t *state, uint32_t piece);
void bt_piece_state_set(p2pp_piece_state_t *state, uint32_t piece);
int bt_piece_state_all_have(const p2pp_piece_state_t *state);

int bt_verify_piece(const p2pp_pieces_info_t *info, uint32_t piece_index,
                    const uint8_t *data, uint32_t len);

uint32_t bt_select_rarest(const p2pp_piece_state_t *local,
                          const uint8_t *peer_bitfield,
                          size_t bf_len);

int bt_write_piece(const p2pp_pieces_info_t *info, const char *base_path,
                   uint32_t piece_index, const uint8_t *data, uint32_t len);

#endif
