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

/* Signed envelopes (`peeria_message`/profile/directory/sync/endorsement
   payloads) used when operating as a delegated device. */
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
