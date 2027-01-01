/*
Copyright (c) 2009-2011 by Juliusz Chroboczek

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
THE SOFTWARE.
*/

#ifdef __cplusplus
extern "C" {
#endif

typedef void
dht_callback_t(void *closure, int event,
               const unsigned char *info_hash,
               const void *data, size_t data_len);

#define DHT_EVENT_NONE 0
#define DHT_EVENT_VALUES 1
#define DHT_EVENT_VALUES6 2
#define DHT_EVENT_SEARCH_DONE 3
#define DHT_EVENT_SEARCH_DONE6 4
#define DHT_EVENT_MUTABLE_VALUE 5

/* BEP-44 mutable item, delivered with DHT_EVENT_MUTABLE_VALUE.  The
   value pointer is only valid for the duration of the callback. */
typedef struct {
    unsigned char target[20];
    const unsigned char *salt;
    int salt_len;
    const unsigned char *value;
    int value_len;
    unsigned char k[32];
    unsigned char sig[64];
    long long seq;
} dht_mutable_t;

extern FILE *dht_debug;

int dht_init(int s, int s6, const unsigned char *id, const unsigned char *v);
/* BEP-43: when enabled, outgoing queries carry ro=1 and incoming queries
   are ignored (no responses, no routing-table insertion for queries). */
void dht_set_read_only(int enabled);
int dht_get_read_only(void);
int dht_insert_node(const unsigned char *id, struct sockaddr *sa, int salen);
int dht_ping_node(const struct sockaddr *sa, int salen);
int dht_periodic(const void *buf, size_t buflen,
                 const struct sockaddr *from, int fromlen, time_t *tosleep,
                 dht_callback_t *callback, void *closure);
int dht_search(const unsigned char *id, int port, int af,
               dht_callback_t *callback, void *closure);
/* BEP-44 / BEP-46 mutable items. */
int dht_mutable_target(unsigned char target[20],
                       const unsigned char pk[32],
                       const unsigned char *salt, int salt_len);
int dht_get_mutable(const unsigned char *target,
                    const unsigned char *salt, int salt_len,
                    dht_callback_t *callback, void *closure);
int dht_put_mutable(const unsigned char *salt, int salt_len,
                    const unsigned char *value, int value_len,
                    long long seq, const unsigned char *sk);
/* Re-announce a previously stored mutable item to the closest nodes. */
int dht_announce_mutable(const unsigned char *target,
                         const unsigned char *salt, int salt_len);
int dht_nodes(int af,
              int *good_return, int *dubious_return, int *cached_return,
              int *incoming_return);
void dht_dump_tables(FILE *f);
int dht_get_nodes(struct sockaddr_in *sin, int *num,
                  struct sockaddr_in6 *sin6, int *num6);
int dht_uninit(void);

/* This must be provided by the user. */
int dht_sendto(int sockfd, const void *buf, int len, int flags,
               const struct sockaddr *to, int tolen);
int dht_blacklisted(const struct sockaddr *sa, int salen);
void dht_hash(void *hash_return, int hash_size,
              const void *v1, int len1,
              const void *v2, int len2,
              const void *v3, int len3);
int dht_random_bytes(void *buf, size_t size);

#ifdef __cplusplus
}
#endif
