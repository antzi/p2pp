#ifndef P2PP_BEP46_H
#define P2PP_BEP46_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Deliver a mutable value received from the DHT to any pending lookup.
   Called by the daemon's DHT callback for DHT_EVENT_MUTABLE_VALUE. */
void p2pp_bep46_on_mutable(const uint8_t target[20],
                           const void *mutable_value);

/* BEP-46: updating torrents via DHT mutable items.
 *
 * An author publishes the infohash of a torrent (e.g. their profile
 * torrent) as a BEP-44 mutable item keyed by their Ed25519 public key.
 * Peers look it up asynchronously over the DHT. */

typedef void (*p2pp_bep46_lookup_cb)(void *ud,
                                     const uint8_t author_pk[32],
                                     const uint8_t *value,
                                     int value_len,
                                     int found);

/* Publish infohash under the author's key.  Returns 0 on success. */
int p2pp_bep46_publish(const uint8_t sk[64],
                       const uint8_t infohash[20],
                       uint64_t seq);

/* Asynchronously look up the infohash published under author_pk.
   The callback fires once, from the DHT event loop, with found=1 and
   the infohash, or found=0 on failure.  Returns 0 if the lookup was
   started. */
int p2pp_bep46_lookup(const uint8_t author_pk[32],
                      p2pp_bep46_lookup_cb cb, void *ud);

#ifdef __cplusplus
}
#endif

#endif
