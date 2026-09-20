#ifndef P2PP_BENCODE_H
#define P2PP_BENCODE_H

#include <stdint.h>
#include <stddef.h>

typedef enum {
    BENCODE_INT,
    BENCODE_STRING,
    BENCODE_LIST,
    BENCODE_DICT,
} bencode_type_t;

typedef struct bencode {
    bencode_type_t type;
    union {
        int64_t integer;
        struct {
            const char *data;
            size_t len;
        } string;
        struct {
            struct bencode **items;
            size_t count;
        } list;
        struct {
            struct bencode **keys;
            struct bencode **values;
            size_t count;
        } dict;
    } u;
} bencode_t;

bencode_t *bencode_decode(const char *data, size_t len, size_t *consumed);
void bencode_free(bencode_t *b);

int64_t bencode_dict_get_int(const bencode_t *d, const char *key);
const bencode_t *bencode_dict_get(const bencode_t *d, const char *key);
const char *bencode_dict_get_string(const bencode_t *d, const char *key, size_t *len);
int bencode_dict_has_key(const bencode_t *d, const char *key);

char *bencode_encode(const bencode_t *b, size_t *out_len);
void bencode_encode_free(char *data);

bencode_t *bencode_new_int(int64_t value);
bencode_t *bencode_new_string(const char *data, size_t len);
bencode_t *bencode_new_list(void);
bencode_t *bencode_new_dict(void);

int bencode_list_append(bencode_t *list, bencode_t *item);
int bencode_dict_insert(bencode_t *dict, const char *key, bencode_t *value);

#endif
