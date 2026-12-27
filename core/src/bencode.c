#include "p2pp/bencode.h"
#include "p2pp/log.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <inttypes.h>
#include <ctype.h>

bencode_t *bencode_new_int(int64_t value)
{
    bencode_t *b = calloc(1, sizeof(*b));
    if (!b) return NULL;
    b->type = BENCODE_INT;
    b->u.integer = value;
    return b;
}

bencode_t *bencode_new_string(const char *data, size_t len)
{
    bencode_t *b = calloc(1, sizeof(*b));
    if (!b) return NULL;
    b->type = BENCODE_STRING;
    b->u.string.data = malloc(len);
    if (!b->u.string.data) { free(b); return NULL; }
    memcpy((char *)b->u.string.data, data, len);
    b->u.string.len = len;
    return b;
}

bencode_t *bencode_new_list(void)
{
    bencode_t *b = calloc(1, sizeof(*b));
    if (!b) return NULL;
    b->type = BENCODE_LIST;
    return b;
}

bencode_t *bencode_new_dict(void)
{
    bencode_t *b = calloc(1, sizeof(*b));
    if (!b) return NULL;
    b->type = BENCODE_DICT;
    return b;
}

int bencode_list_append(bencode_t *list, bencode_t *item)
{
    if (!list || list->type != BENCODE_LIST || !item) return -1;
    size_t n = list->u.list.count;
    list->u.list.items = realloc(list->u.list.items, (n + 1) * sizeof(bencode_t *));
    if (!list->u.list.items) return -1;
    list->u.list.items[n] = item;
    list->u.list.count++;
    return 0;
}

int bencode_dict_insert(bencode_t *dict, const char *key, bencode_t *value)
{
    if (!dict || dict->type != BENCODE_DICT || !key || !value) return -1;
    size_t n = dict->u.dict.count;
    dict->u.dict.keys = realloc(dict->u.dict.keys, (n + 1) * sizeof(bencode_t *));
    dict->u.dict.values = realloc(dict->u.dict.values, (n + 1) * sizeof(bencode_t *));
    if (!dict->u.dict.keys || !dict->u.dict.values) return -1;
    dict->u.dict.keys[n] = bencode_new_string(key, strlen(key));
    dict->u.dict.values[n] = value;
    dict->u.dict.count++;
    return 0;
}

void bencode_free(bencode_t *b)
{
    if (!b) return;
    switch (b->type) {
    case BENCODE_STRING:
        free((char *)b->u.string.data);
        break;
    case BENCODE_LIST:
        for (size_t i = 0; i < b->u.list.count; i++)
            bencode_free(b->u.list.items[i]);
        free(b->u.list.items);
        break;
    case BENCODE_DICT:
        for (size_t i = 0; i < b->u.dict.count; i++) {
            bencode_free(b->u.dict.keys[i]);
            bencode_free(b->u.dict.values[i]);
        }
        free(b->u.dict.keys);
        free(b->u.dict.values);
        break;
    case BENCODE_INT:
        break;
    }
    free(b);
}

static bencode_t *decode_int(const char *data, size_t len, size_t *pos)
{
    if (data[*pos] != 'i') return NULL;
    (*pos)++;
    size_t start = *pos;
    while (*pos < len && data[*pos] != 'e') (*pos)++;
    if (*pos >= len) return NULL;
    char buf[32];
    size_t n = *pos - start;
    if (n >= sizeof(buf)) return NULL;
    memcpy(buf, data + start, n);
    buf[n] = 0;
    (*pos)++;
    return bencode_new_int(strtoll(buf, NULL, 10));
}

static bencode_t *decode_string(const char *data, size_t len, size_t *pos)
{
    size_t start = *pos;
    while (*pos < len && data[*pos] != ':') (*pos)++;
    if (*pos >= len) return NULL;
    size_t slen = 0;
    for (size_t i = start; i < *pos; i++) {
        if (!isdigit((unsigned char)data[i])) return NULL;
        slen = slen * 10 + (data[i] - '0');
    }
    (*pos)++;
    if (*pos + slen > len) return NULL;
    bencode_t *b = bencode_new_string(data + *pos, slen);
    *pos += slen;
    return b;
}

#define BENCODE_MAX_DEPTH 32
#define BENCODE_MAX_CONTAINER_ITEMS 100000

static bencode_t *decode_list(const char *data, size_t len, size_t *pos, int depth);

static bencode_t *decode_dict(const char *data, size_t len, size_t *pos, int depth);

static bencode_t *decode_value(const char *data, size_t len, size_t *pos, int depth)
{
    if (*pos >= len) return NULL;
    if (depth > BENCODE_MAX_DEPTH) return NULL;
    char c = data[*pos];
    if (c == 'i') return decode_int(data, len, pos);
    if (c == 'l') return decode_list(data, len, pos, depth + 1);
    if (c == 'd') return decode_dict(data, len, pos, depth + 1);
    if (isdigit((unsigned char)c)) return decode_string(data, len, pos);
    return NULL;
}

static bencode_t *decode_list(const char *data, size_t len, size_t *pos, int depth)
{
    if (*pos >= len || data[*pos] != 'l') return NULL;
    (*pos)++;
    bencode_t *list = bencode_new_list();
    while (*pos < len && data[*pos] != 'e') {
        if (list->u.list.count >= BENCODE_MAX_CONTAINER_ITEMS) {
            bencode_free(list);
            return NULL;
        }
        bencode_t *item = decode_value(data, len, pos, depth);
        if (!item) { bencode_free(list); return NULL; }
        bencode_list_append(list, item);
    }
    if (*pos >= len) { bencode_free(list); return NULL; }
    (*pos)++;
    return list;
}

static bencode_t *decode_dict(const char *data, size_t len, size_t *pos, int depth)
{
    if (*pos >= len || data[*pos] != 'd') return NULL;
    (*pos)++;
    bencode_t *dict = bencode_new_dict();
    while (*pos < len && data[*pos] != 'e') {
        if (dict->u.dict.count >= BENCODE_MAX_CONTAINER_ITEMS) {
            bencode_free(dict);
            return NULL;
        }
        bencode_t *key = decode_string(data, len, pos);
        if (!key) { bencode_free(dict); return NULL; }
        bencode_t *val = decode_value(data, len, pos, depth);
        if (!val) { bencode_free(key); bencode_free(dict); return NULL; }
        size_t n = dict->u.dict.count;
        bencode_t **new_keys = realloc(dict->u.dict.keys, (n + 1) * sizeof(bencode_t *));
        if (!new_keys) {
            bencode_free(key);
            bencode_free(val);
            bencode_free(dict);
            return NULL;
        }
        dict->u.dict.keys = new_keys;
        bencode_t **new_values = realloc(dict->u.dict.values, (n + 1) * sizeof(bencode_t *));
        if (!new_values) {
            bencode_free(key);
            bencode_free(val);
            bencode_free(dict);
            return NULL;
        }
        dict->u.dict.values = new_values;
        dict->u.dict.keys[n] = key;
        dict->u.dict.values[n] = val;
        dict->u.dict.count++;
    }
    if (*pos >= len) { bencode_free(dict); return NULL; }
    (*pos)++;
    return dict;
}

bencode_t *bencode_decode(const char *data, size_t len, size_t *consumed)
{
    if (!data) return NULL;
    size_t pos = 0;
    bencode_t *b = decode_value(data, len, &pos, 0);
    if (consumed) *consumed = pos;
    return b;
}

const bencode_t *bencode_dict_get(const bencode_t *d, const char *key)
{
    if (!d || d->type != BENCODE_DICT) return NULL;
    for (size_t i = 0; i < d->u.dict.count; i++) {
        const bencode_t *k = d->u.dict.keys[i];
        if (k->type == BENCODE_STRING && k->u.string.len == strlen(key) &&
            memcmp(k->u.string.data, key, k->u.string.len) == 0)
            return d->u.dict.values[i];
    }
    return NULL;
}

int64_t bencode_dict_get_int(const bencode_t *d, const char *key)
{
    const bencode_t *v = bencode_dict_get(d, key);
    if (!v || v->type != BENCODE_INT) return -1;
    return v->u.integer;
}

const char *bencode_dict_get_string(const bencode_t *d, const char *key,
                                    size_t *len)
{
    const bencode_t *v = bencode_dict_get(d, key);
    if (!v || v->type != BENCODE_STRING) return NULL;
    if (len) *len = v->u.string.len;
    return v->u.string.data;
}

int bencode_dict_has_key(const bencode_t *d, const char *key)
{
    return bencode_dict_get(d, key) != NULL;
}

static int encode_int(char **out, size_t *cap, size_t *pos, int64_t val)
{
    char buf[32];
    int n = snprintf(buf, sizeof(buf), "i%" PRId64 "e", val);
    if (*pos + n >= *cap) {
        *cap = (*cap + n) * 2;
        *out = realloc(*out, *cap);
    }
    memcpy(*out + *pos, buf, n);
    *pos += n;
    return 0;
}

static int encode_string(char **out, size_t *cap, size_t *pos,
                         const char *data, size_t len)
{
    char hdr[32];
    int n = snprintf(hdr, sizeof(hdr), "%zu:", len);
    size_t need = n + len;
    if (*pos + need >= *cap) {
        *cap = (*cap + need) * 2;
        *out = realloc(*out, *cap);
    }
    memcpy(*out + *pos, hdr, n);
    *pos += n;
    memcpy(*out + *pos, data, len);
    *pos += len;
    return 0;
}

static int encode_value(char **out, size_t *cap, size_t *pos, const bencode_t *b);

static int encode_list(char **out, size_t *cap, size_t *pos, const bencode_t *b)
{
    if (*pos + 1 >= *cap) { *cap *= 2; *out = realloc(*out, *cap); }
    (*out)[(*pos)++] = 'l';
    for (size_t i = 0; i < b->u.list.count; i++)
        encode_value(out, cap, pos, b->u.list.items[i]);
    if (*pos + 1 >= *cap) { *cap *= 2; *out = realloc(*out, *cap); }
    (*out)[(*pos)++] = 'e';
    return 0;
}

static int encode_dict(char **out, size_t *cap, size_t *pos, const bencode_t *b)
{
    if (*pos + 1 >= *cap) { *cap *= 2; *out = realloc(*out, *cap); }
    (*out)[(*pos)++] = 'd';
    for (size_t i = 0; i < b->u.dict.count; i++) {
        encode_value(out, cap, pos, b->u.dict.keys[i]);
        encode_value(out, cap, pos, b->u.dict.values[i]);
    }
    if (*pos + 1 >= *cap) { *cap *= 2; *out = realloc(*out, *cap); }
    (*out)[(*pos)++] = 'e';
    return 0;
}

static int encode_value(char **out, size_t *cap, size_t *pos, const bencode_t *b)
{
    switch (b->type) {
    case BENCODE_INT:
        return encode_int(out, cap, pos, b->u.integer);
    case BENCODE_STRING:
        return encode_string(out, cap, pos, b->u.string.data, b->u.string.len);
    case BENCODE_LIST:
        return encode_list(out, cap, pos, b);
    case BENCODE_DICT:
        return encode_dict(out, cap, pos, b);
    }
    return -1;
}

char *bencode_encode(const bencode_t *b, size_t *out_len)
{
    size_t cap = 256;
    size_t pos = 0;
    char *out = malloc(cap);
    if (!out) return NULL;
    encode_value(&out, &cap, &pos, b);
    if (out_len) *out_len = pos;
    return out;
}

void bencode_encode_free(char *data)
{
    free(data);
}
