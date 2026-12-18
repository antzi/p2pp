#ifndef PEERIA_SERVER_MEDIA_H
#define PEERIA_SERVER_MEDIA_H

#include <cstdint>
#include <string>
#include <vector>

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
    std::string id;
    std::string author_pk_hex;
    uint64_t timestamp = 0;
    std::string text;
    std::vector<MediaRef> media;
    std::string repost_of;
    std::string repost_infohash;
    std::vector<EmbeddedPostRef> embedded;
};

std::string mediaExtension(const std::string &name);
std::string mediaMime(const std::string &name);
std::string mediaKind(const std::string &name);
bool looksLikeHex(const std::string &text, size_t hex_chars);

std::string makePostId();
std::string buildPostJson(const ParsedPost &post);
bool parsePostJson(const std::string &text, ParsedPost &out);

/* Structured chat messages with embedded media (plain text stays plain). */
bool parseMessagePayload(const std::string &raw, std::string &text,
                         std::vector<MediaRef> &media);
std::string buildMessagePayload(const std::string &text,
                                const std::vector<MediaRef> &media);

std::string readTextFileLimited(const std::string &path, size_t max_bytes);

#endif
