#include "p2pp/bt_pieces.h"
#include "p2pp/log.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <sodium.h>
#include "sha1_compat.h"

p2pp_pieces_info_t *bt_pieces_info_create(uint32_t piece_size,
                                          uint64_t total_size,
                                          const uint8_t *piece_hashes,
                                          uint32_t num_hashes)
{
    p2pp_pieces_info_t *info = calloc(1, sizeof(*info));
    if (!info) return NULL;

    info->piece_size = piece_size;
    info->total_size = total_size;
    info->num_pieces = num_hashes;
    info->piece_size_last = total_size % piece_size;
    if (info->piece_size_last == 0 && total_size > 0) {
        info->piece_size_last = piece_size;
    }

    info->piece_hashes = calloc(num_hashes, sizeof(uint8_t *));
    if (!info->piece_hashes) {
        free(info);
        return NULL;
    }

    for (uint32_t i = 0; i < num_hashes; i++) {
        info->piece_hashes[i] = malloc(20);
        memcpy(info->piece_hashes[i], piece_hashes + i * 20, 20);
    }

    return info;
}

void bt_pieces_info_destroy(p2pp_pieces_info_t *info)
{
    if (!info) return;
    if (info->piece_hashes) {
        for (uint32_t i = 0; i < info->num_pieces; i++) {
            free(info->piece_hashes[i]);
        }
        free(info->piece_hashes);
    }
    free(info);
}

p2pp_piece_state_t *bt_piece_state_create(uint32_t num_pieces)
{
    p2pp_piece_state_t *state = calloc(1, sizeof(*state));
    if (!state) return NULL;

    state->num_pieces = num_pieces;
    state->num_have = 0;
    state->have_len = (num_pieces + 7) / 8;
    state->have = calloc(1, state->have_len);
    if (!state->have) {
        free(state);
        return NULL;
    }

    return state;
}

void bt_piece_state_destroy(p2pp_piece_state_t *state)
{
    if (!state) return;
    free(state->have);
    free(state);
}

int bt_piece_state_has(const p2pp_piece_state_t *state, uint32_t piece)
{
    if (piece >= state->num_pieces) return 0;
    return (state->have[piece / 8] >> (7 - (piece % 8))) & 1;
}

void bt_piece_state_set(p2pp_piece_state_t *state, uint32_t piece)
{
    if (piece >= state->num_pieces) return;
    if (bt_piece_state_has(state, piece)) return;
    state->have[piece / 8] |= (1 << (7 - (piece % 8)));
    state->num_have++;
}

int bt_piece_state_all_have(const p2pp_piece_state_t *state)
{
    return state->num_have >= state->num_pieces;
}

int bt_verify_piece(const p2pp_pieces_info_t *info, uint32_t piece_index,
                    const uint8_t *data, uint32_t len)
{
    if (piece_index >= info->num_pieces) return -1;

    uint32_t expected = info->piece_size;
    if (piece_index == info->num_pieces - 1) {
        expected = info->piece_size_last;
    }

    if (len != expected) {
        P2PP_ERROR("piece %u: size mismatch %u vs %u", piece_index, len, expected);
        return -1;
    }

    uint8_t hash[20];
    p2pp_sha1(data, len, hash);

    if (memcmp(hash, info->piece_hashes[piece_index], 20) != 0) {
        P2PP_ERROR("piece %u: hash mismatch", piece_index);
        return -1;
    }

    return 0;
}

uint32_t bt_select_rarest(const p2pp_piece_state_t *local,
                          const uint8_t *peer_bitfield,
                          size_t bf_len)
{
    uint32_t rarest = UINT32_MAX;
    for (uint32_t i = 0; i < local->num_pieces; i++) {
        if (bt_piece_state_has(local, i)) continue;
        size_t byte_idx = i / 8;
        if (byte_idx >= bf_len) continue;
        if (!(peer_bitfield[byte_idx] >> (7 - (i % 8)) & 1)) continue;
        rarest = i;
        break;
    }
    return rarest;
}

int bt_write_piece(const p2pp_pieces_info_t *info, const char *filepath,
                   uint32_t piece_index, const uint8_t *data, uint32_t len)
{
    if (piece_index >= info->num_pieces || !filepath || !filepath[0]) return -1;

    FILE *f = fopen(filepath, "r+b");
    if (!f) {
        f = fopen(filepath, "wb");
        if (!f) return -1;
    }

    uint64_t offset = (uint64_t)piece_index * info->piece_size;
    if (fseek(f, (long)offset, SEEK_SET) != 0) {
        fclose(f);
        return -1;
    }

    size_t written = fwrite(data, 1, len, f);
    fclose(f);
    return (written == len) ? 0 : -1;
}
