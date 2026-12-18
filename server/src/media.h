#ifndef PEERIA_SERVER_MEDIA_H
#define PEERIA_SERVER_MEDIA_H

#include <cstdint>
#include <string>
#include <vector>

/* Note: signs raw bytes with libsodium in media.cpp. */

struct MediaRef {
    std::string infohash;
    std::string name;
    std::string mime;
    std::string kind; /* image | video | audio | text | file */
    uint64_t size = 0;
};

struct EmbeddedPostRef {
    std::string id;
    std::string infohash;
    std::string author_pk_hex;
    std::string author_name;
    uint64_t timestamp = 0;
    std::string text;
    std::vector<MediaRef> media;
};

struct ParsedPost {
    int version = 2;
    std::string id;
    std::string author_pk_hex;
    uint64_t timestamp = 0;
    std::string text;
    std::vector<MediaRef> media;
    std::string repost_of;
    std::string repost_infohash;
    std::vector<EmbeddedPostRef> embedded;
    std::string sig_hex;
};

std::string mediaExtension(const std::string &name);
std::string mediaMime(const std::string &name);
std::string mediaKind(const std::string &name);
bool looksLikeHex(const std::string &text, size_t hex_chars);

std::string makePostId();
std::string buildPostJson(const ParsedPost &post);
bool parsePostJson(const std::string &text, ParsedPost &out);
/* Deterministic v3 post signature payload (without the sig field). */
std::string postSigningBytes(const ParsedPost &post);
/* Sign a post descriptor with the author's Ed25519 secret key. */
bool signPostDescriptor(ParsedPost &post, const uint8_t sk[64]);
/* Verify the descriptor signature against its author public key. */
bool verifyPostSignature(const ParsedPost &post);

/* Structured chat messages with embedded media (plain text stays plain). */
bool parseMessagePayload(const std::string &raw, std::string &text,
                         std::vector<MediaRef> &media);
std::string buildMessagePayload(const std::string &text,
                                const std::vector<MediaRef> &media);

std::string readTextFileLimited(const std::string &path, size_t max_bytes);

#endif
