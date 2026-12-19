#ifndef PEERIA_SERVER_MEDIA_H
#define PEERIA_SERVER_MEDIA_H

#include <cstdint>
#include <string>
#include <vector>

extern "C" {
#include "p2pp/daemon.h"
}

/* Note: signs raw bytes with libsodium in media.cpp. */

struct MediaRef {
    std::string infohash;
    std::string collection; /* catalog collection id (new media refs) */
    std::string path;       /* path inside collection */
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
    std::string author_pk_hex; /* stable identity_id */
    std::string root_pk_hex;   /* current root key (v4) */
    std::string device_pk_hex; /* signing device key (v4) */
    std::string device_cert_token; /* peeria-device-cert-v1 token (v4) */
    std::vector<std::string> root_chain_tokens; /* peeria-root-rotation-v1 tokens */
    uint64_t timestamp = 0;
    std::string text;
    std::vector<MediaRef> media;
    std::string repost_of;
    std::string repost_infohash;
    std::vector<EmbeddedPostRef> embedded;
    std::string sig_hex;
};

struct SignedEnvelope {
    int version = 1;
    std::string kind;
    std::string author_hex; /* identity_id (root) */
    std::string root_hex;
    std::string device_cert_token;
    std::vector<std::string> root_chain_tokens;
    std::string payload;
    std::string sig_alg;
    std::string sig_hex;
};

struct DeviceDirectoryEntry {
    std::string cert_token;
    std::string name;
    std::string kind;
    std::string device_pk;
    std::string serial;
    uint64_t issued_at = 0;
    uint64_t expires_at = 0;
    bool revoked = false;
    uint64_t revoked_at = 0;
};

struct DeviceDirectory {
    int version = 1;
    std::string identity_pk_hex;
    std::string root_pk_hex;
    uint64_t revision = 0;
    uint64_t issued_at = 0;
    std::vector<std::string> root_chain_tokens;
    std::vector<DeviceDirectoryEntry> devices;
    std::vector<std::string> revoked_serials;
    std::string sig_alg = "ed25519";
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
/* Deterministic v4 post signature payload (delegated device signature). */
std::string postSigningBytesV4(const ParsedPost &post);
/* Sign a post descriptor with the author's Ed25519 secret key (v3). */
bool signPostDescriptor(ParsedPost &post, const uint8_t sk[64]);
/* Sign a v4 descriptor with the delegated device key. Caller fills
   author_pk_hex/root_pk_hex/device_pk_hex/device_cert_token first. */
bool signPostDescriptorV4(ParsedPost &post, const uint8_t device_sk[64]);
/* Verify the descriptor signature (v3 direct or v4 device certificate chain). */
bool verifyPostSignature(const ParsedPost &post);

/* Signed v2 envelopes (`peeria_event`/`peeria_message`/profile payloads)
   used when operating as a delegated device. */
std::string buildSignedEnvelopeJson(p2pp_daemon_t *d,
                                    const std::string &kind,
                                    const std::string &author_root_hex,
                                    const std::string &cert_token,
                                    const std::string &payload);
bool parseSignedEnvelopeJson(const std::string &raw, SignedEnvelope &out);
bool verifySignedEnvelopeJson(const std::string &raw,
                              const std::string &expected_kind,
                              const char *required_capability,
                              SignedEnvelope &out,
                              std::string &error);

/* Root-signed device directory (Phase 7.6 M2). */
std::string deviceDirectorySigningBytes(const DeviceDirectory &dir);
std::string buildDeviceDirectoryJson(const DeviceDirectory &dir);
bool verifyDeviceDirectoryJson(const std::string &raw,
                               const std::string &expected_identity_hex,
                               DeviceDirectory &out, std::string &error);
bool deviceDirectoryRejectsSerial(const DeviceDirectory &dir,
                                  const std::string &serial);

/* Structured chat messages with embedded media (plain text stays plain). */
bool parseMessagePayload(const std::string &raw, std::string &text,
                         std::vector<MediaRef> &media);
std::string buildMessagePayload(const std::string &text,
                                const std::vector<MediaRef> &media);

std::string readTextFileLimited(const std::string &path, size_t max_bytes);

#endif
