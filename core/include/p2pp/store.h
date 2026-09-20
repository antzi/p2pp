#ifndef P2PP_STORE_H
#define P2PP_STORE_H

#include "p2pp/bootstrap.h"
#include <stdint.h>
#include <time.h>

typedef struct p2pp_store p2pp_store_t;

typedef struct {
    uint8_t pk[32];
    char name[256];
    int auto_download;
} p2pp_store_contact_t;

p2pp_store_t *p2pp_store_create(const char *path);
void p2pp_store_destroy(p2pp_store_t *store);

int p2pp_store_save_bootstrap_node(p2pp_store_t *store,
                                   const uint8_t ip[16], uint16_t port,
                                   int is_ipv6, int response_ms);
int p2pp_store_get_bootstrap_nodes(p2pp_store_t *store,
                                   p2pp_bootstrap_node_t *nodes,
                                   int max_nodes);

int p2pp_store_save_torrent(p2pp_store_t *store, const uint8_t infohash[20],
                            const char *name, const char *path,
                            const uint8_t *have_bits, int num_pieces,
                            const uint8_t *info_dict, int info_dict_len);
int p2pp_store_load_torrent(p2pp_store_t *store, const uint8_t infohash[20],
                            char *name, size_t name_len,
                            char *path, size_t path_len,
                            uint8_t *have_bits, int *num_pieces,
                            uint8_t *info_dict_out, int *info_dict_len_out);
int p2pp_store_remove_torrent(p2pp_store_t *store, const uint8_t infohash[20]);
int p2pp_store_list_torrents(p2pp_store_t *store, uint8_t *infohashes,
                             int max_count, int *out_count);

int p2pp_store_add_contact(p2pp_store_t *store, const uint8_t pk[32],
                           const char *name);
int p2pp_store_remove_contact(p2pp_store_t *store, const uint8_t pk[32]);
int p2pp_store_set_contact_auto_download(p2pp_store_t *store,
                                         const uint8_t pk[32], int enabled);
int p2pp_store_get_contact_auto_download(p2pp_store_t *store,
                                         const uint8_t pk[32], int *enabled);
int p2pp_store_list_contacts(p2pp_store_t *store,
                             p2pp_store_contact_t *contacts,
                             int max_count, int *out_count);
int p2pp_store_get_contact(p2pp_store_t *store, const uint8_t pk[32],
                           char *name, size_t name_len);

#endif
