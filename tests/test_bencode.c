#include "p2pp/bencode.h"
#include <stdio.h>
#include <string.h>
#include <assert.h>

static void test_int(void)
{
    bencode_t *b = bencode_new_int(42);
    assert(b != NULL);
    assert(b->type == BENCODE_INT);
    assert(b->u.integer == 42);

    size_t len;
    char *enc = bencode_encode(b, &len);
    assert(strcmp(enc, "i42e") == 0);

    size_t consumed;
    bencode_t *dec = bencode_decode(enc, len, &consumed);
    assert(dec != NULL);
    assert(dec->type == BENCODE_INT);
    assert(dec->u.integer == 42);

    bencode_encode_free(enc);
    bencode_free(dec);
    bencode_free(b);
    printf("PASS: test_int\n");
}

static void test_string(void)
{
    bencode_t *b = bencode_new_string("hello", 5);
    assert(b != NULL);
    assert(b->type == BENCODE_STRING);
    assert(b->u.string.len == 5);
    assert(memcmp(b->u.string.data, "hello", 5) == 0);

    size_t len;
    char *enc = bencode_encode(b, &len);
    assert(strcmp(enc, "5:hello") == 0);

    bencode_encode_free(enc);
    bencode_free(b);
    printf("PASS: test_string\n");
}

static void test_list(void)
{
    bencode_t *list = bencode_new_list();
    bencode_list_append(list, bencode_new_int(1));
    bencode_list_append(list, bencode_new_int(2));
    bencode_list_append(list, bencode_new_int(3));

    assert(list->u.list.count == 3);

    size_t len;
    char *enc = bencode_encode(list, &len);
    assert(strcmp(enc, "li1ei2ei3ee") == 0);

    size_t consumed;
    bencode_t *dec = bencode_decode(enc, len, &consumed);
    assert(dec != NULL);
    assert(dec->type == BENCODE_LIST);
    assert(dec->u.list.count == 3);

    bencode_encode_free(enc);
    bencode_free(dec);
    bencode_free(list);
    printf("PASS: test_list\n");
}

static void test_dict(void)
{
    bencode_t *dict = bencode_new_dict();
    bencode_dict_insert(dict, "foo", bencode_new_int(42));
    bencode_dict_insert(dict, "bar", bencode_new_string("baz", 3));

    assert(dict->u.dict.count == 2);
    assert(bencode_dict_get_int(dict, "foo") == 42);

    const bencode_t *v = bencode_dict_get(dict, "bar");
    assert(v != NULL);
    assert(v->type == BENCODE_STRING);
    assert(v->u.string.len == 3);

    size_t len;
    char *enc = bencode_encode(dict, &len);
    assert(enc != NULL);

    size_t consumed;
    bencode_t *dec = bencode_decode(enc, len, &consumed);
    assert(dec != NULL);
    assert(dec->type == BENCODE_DICT);
    assert(bencode_dict_get_int(dec, "foo") == 42);

    bencode_encode_free(enc);
    bencode_free(dec);
    bencode_free(dict);
    printf("PASS: test_dict\n");
}

static void test_decode_complex(void)
{
    const char *data = "d8:announce35:http://tracker.example.com/announce4:infod6:lengthi12345e4:name11:example.txt12:piece lengthi262144eee";
    size_t len = strlen(data);
    size_t consumed;
    bencode_t *b = bencode_decode(data, len, &consumed);
    assert(b != NULL);
    assert(b->type == BENCODE_DICT);

    const char *ann = bencode_dict_get_string(b, "announce", NULL);
    assert(ann != NULL);
    assert(strncmp(ann, "http://tracker.example.com/announce", 35) == 0);

    const bencode_t *info = bencode_dict_get(b, "info");
    assert(info != NULL);
    assert(info->type == BENCODE_DICT);
    assert(bencode_dict_get_int(info, "length") == 12345);

    bencode_free(b);
    printf("PASS: test_decode_complex\n");
}

static void test_nesting_depth_limit(void)
{
    char deep[256];
    memset(deep, 'l', 200);
    size_t consumed = 0;
    bencode_t *rejected = bencode_decode(deep, sizeof(deep), &consumed);
    assert(rejected == NULL);
    if (rejected) bencode_free(rejected);

    char valid[64];
    size_t pos = 0;
    for (int i = 0; i < 16; ++i) valid[pos++] = 'l';
    valid[pos++] = 'i';
    valid[pos++] = '1';
    valid[pos++] = 'e';
    for (int i = 0; i < 16; ++i) valid[pos++] = 'e';
    bencode_t *ok = bencode_decode(valid, pos, &consumed);
    assert(ok != NULL);
    if (ok) bencode_free(ok);
    printf("PASS: test_nesting_depth_limit\n");
}

int main(void)
{
    test_int();
    test_string();
    test_list();
    test_dict();
    test_decode_complex();
    test_nesting_depth_limit();
    printf("All bencode tests passed.\n");
    return 0;
}
