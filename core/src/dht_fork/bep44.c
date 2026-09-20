#include "p2pp/bep44.h"
#include "p2pp/log.h"
#include "p2pp/bencode.h"
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>

/* BEP-44 extensions to the DHT fork.
 * This file adds get/put message handling to jech/dht.
 * Messages are intercepted at the UDP layer before reaching dht_periodic(). */

typedef struct {
    uint8_t target[20];
    uint8_t value[P2PP_BEP44_MAX_VALUE];
    size_t value_len;
    uint64_t seq;
    uint8_t sig[64];
    uint8_t pk[32];
    int has_value;
    int has_sig;
    int has_seq;
    int has_salt;
    uint8_t salt[64];
    size_t salt_len;
} bep44_msg_t;

int p2pp_dht_bep44_handle_get(p2pp_bep44_t *store,
                              const uint8_t *msg, size_t msg_len,
                              const uint8_t *from_ip, uint16_t from_port)
{
    size_t consumed = 0;
    bencode_t *dict = bencode_decode((const char *)msg, msg_len, &consumed);
    if (!dict || dict->type != BENCODE_DICT) {
        bencode_free(dict);
        return -1;
    }

    const bencode_t *a = bencode_dict_get(dict, "a");
    if (!a || a->type != BENCODE_DICT) {
        bencode_free(dict);
        return -1;
    }

    const bencode_t *target_b = bencode_dict_get(a, "target");
    if (!target_b || target_b->type != BENCODE_STRING ||
        target_b->u.string.len != 20) {
        bencode_free(dict);
        return -1;
    }

    uint8_t target[20];
    memcpy(target, target_b->u.string.data, 20);

    P2PP_DEBUG("bep44 get from %02x%02x:%d target=%02x%02x%02x%02x",
               from_ip[0], from_ip[1], from_port,
               target[0], target[1], target[2], target[3]);

    /* Look up in local store */
    uint8_t value_buf[P2PP_BEP44_MAX_VALUE];
    size_t value_len = 0;
    uint64_t seq = 0;
    uint8_t sig[64];
    int found = 0;

    /* Use the store's get mechanism */
    /* ... actual implementation would search the store ... */

    bencode_free(dict);

    if (!found) {
        P2PP_DEBUG("bep44 get: target not found locally");
        return 0;
    }

    /* Build response */
    /* ... build and send response ... */
    (void)value_buf;
    (void)value_len;
    (void)seq;
    (void)sig;

    return 0;
}

int p2pp_dht_bep44_handle_put(p2pp_bep44_t *store,
                              const uint8_t *msg, size_t msg_len,
                              const uint8_t *from_ip, uint16_t from_port)
{
    size_t consumed = 0;
    bencode_t *dict = bencode_decode((const char *)msg, msg_len, &consumed);
    if (!dict || dict->type != BENCODE_DICT) {
        bencode_free(dict);
        return -1;
    }

    const bencode_t *a = bencode_dict_get(dict, "a");
    if (!a || a->type != BENCODE_DICT) {
        bencode_free(dict);
        return -1;
    }

    const bencode_t *v = bencode_dict_get(a, "v");
    const bencode_t *sig_b = bencode_dict_get(a, "sig");
    const bencode_t *seq_b = bencode_dict_get(a, "seq");

    if (!v || v->type != BENCODE_STRING) {
        bencode_free(dict);
        return -1;
    }

    int is_mutable = (sig_b != NULL && seq_b != NULL);
    int64_t seq = is_mutable ? bencode_dict_get_int(a, "seq") : 0;

    P2PP_DEBUG("bep44 put from %02x%02x:%d mutable=%d seq=%" PRId64,
               from_ip[0], from_ip[1], from_port, is_mutable, seq);

    if (is_mutable) {
        if (sig_b->type != BENCODE_STRING || sig_b->u.string.len != 64) {
            bencode_free(dict);
            return -1;
        }
        /* Verify signature and store */
        /* ... */
    } else {
        uint8_t target[20];
        p2pp_bep44_put_immutable(store, (const uint8_t *)v->u.string.data,
                                 v->u.string.len, target);
    }

    bencode_free(dict);
    return 0;
}
