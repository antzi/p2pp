#include "node.h"
#include "companion.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>

#include <sodium.h>

#include "json.h"

extern "C" {
#include "p2pp/identity.h"
#include "p2pp/log.h"
}

namespace {

using peeria::json::quote;
using peeria::json::Value;

std::string hexOf(const uint8_t *data, size_t len)
{
    static const char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; i++) {
        out.push_back(hex[data[i] >> 4]);
        out.push_back(hex[data[i] & 0x0F]);
    }
    return out;
}

std::string lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

uint64_t nowUnix()
{
    return static_cast<uint64_t>(std::time(nullptr));
}

bool isHex(const std::string &s, size_t len)
{
    if (s.size() != len) return false;
    for (unsigned char c : s)
        if (!std::isxdigit(c)) return false;
    return true;
}

bool parseHex(const std::string &s, uint8_t *out, size_t bytes)
{
    if (s.size() != bytes * 2) return false;
    auto nib = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < bytes; i++) {
        int hi = nib(s[i * 2]), lo = nib(s[i * 2 + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return true;
}

std::string makeOkFields(const std::string &fields)
{
    return fields.empty() ? std::string("{\"ok\":true}\n")
                          : std::string("{\"ok\":true,") + fields + "}\n";
}

std::string readTextFile(const std::string &path)
{
    std::ifstream f(path, std::ios::binary);
    if (!f) return std::string();
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

bool writeTextFile(const std::string &path, const std::string &data)
{
    const std::string tmp = path + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f.write(data.data(), static_cast<std::streamsize>(data.size()));
        if (!f) return false;
    }
    std::error_code ec;
    std::filesystem::rename(tmp, path, ec);
    return !ec;
}

bool validText(const std::string &s, size_t max_len, bool allow_empty)
{
    if (s.size() > max_len) return false;
    if (!allow_empty && s.empty()) return false;
    for (unsigned char c : s)
        if (c < 0x20 || c == 0x7f) return false;
    return true;
}

bool validClaimType(const std::string &type)
{
    if (type == "identity_verified" || type == "name" || type == "role")
        return true;
    return type.rfind("custom.", 0) == 0 && type.size() > 7 && type.size() <= 63;
}

struct SignerFields {
    char root_alg[16];
    uint8_t root_pk[32];
    char chain_tokens[P2PP_MAX_ROOT_CHAIN][1024];
    size_t chain_count = 0;
    char cert_token[1024];
    char signer_alg[16];
    bool device_signed = false;
};

bool fillSignerFields(p2pp_daemon_t *d, SignerFields &sf,
                      std::string &error)
{
    if (!d) {
        error = "daemon unavailable";
        return false;
    }
    const bool has_root = p2pp_daemon_has_root_key(d) != 0;
    const bool delegated = p2pp_daemon_is_delegated_device(d) != 0;
    if (!has_root || delegated) {
        char cert[1024] = {0};
        if (p2pp_daemon_get_device_cert_token(d, cert, sizeof(cert)) != 0) {
            error = "device certificate unavailable";
            return false;
        }
        p2pp_device_cert_t parsed;
        const char *reason = nullptr;
        if (p2pp_device_cert_from_token(cert, &parsed) != 0 ||
            !p2pp_device_cert_verify(&parsed, nowUnix(),
                                     P2PP_CLOCK_SKEW_SECONDS, &reason)) {
            error = reason ? reason : "invalid device certificate";
            return false;
        }
        if (!p2pp_device_cert_has_capability(&parsed, "endorse")) {
            error = "device certificate lacks endorse capability";
            return false;
        }
        snprintf(sf.root_alg, sizeof(sf.root_alg), "%s", parsed.root_alg);
        memcpy(sf.root_pk, parsed.root_pk, 32);
        snprintf(sf.cert_token, sizeof(sf.cert_token), "%s", cert);
        snprintf(sf.signer_alg, sizeof(sf.signer_alg), "%s", P2PP_ALG_ED25519);
        sf.device_signed = true;
    } else {
        const uint8_t *root_pk = p2pp_daemon_get_root_pk(d);
        if (!root_pk) {
            error = "root key unavailable";
            return false;
        }
        snprintf(sf.root_alg, sizeof(sf.root_alg), "%s", P2PP_ALG_ED25519);
        memcpy(sf.root_pk, root_pk, 32);
        sf.cert_token[0] = '\0';
        snprintf(sf.signer_alg, sizeof(sf.signer_alg), "%s", P2PP_ALG_ED25519);
        sf.device_signed = false;
    }
    const size_t chain_count = p2pp_daemon_root_chain_count(d);
    for (size_t i = 0; i < chain_count && i < P2PP_MAX_ROOT_CHAIN; i++) {
        if (p2pp_daemon_root_chain_token(d, i, sf.chain_tokens[sf.chain_count],
                                         sizeof(sf.chain_tokens[sf.chain_count])) == 0)
            sf.chain_count++;
    }
    return true;
}

std::string endorsementBasicJson(const p2pp_endorsement_t &e,
                                 const std::string &token)
{
    std::ostringstream out;
    out << "{\"id\":" << quote(e.id)
        << ",\"endorser_identity\":" << quote(hexOf(e.endorser_identity, 32))
        << ",\"endorser_root\":" << quote(hexOf(e.endorser_root_pk, 32))
        << ",\"subject_identity\":" << quote(hexOf(e.subject_identity, 32))
        << ",\"subject_root\":" << quote(hexOf(e.subject_root_pk, 32))
        << ",\"subject_chain_seq\":" << e.subject_chain_seq
        << ",\"issued_at\":" << e.issued_at
        << ",\"expires_at\":" << e.expires_at
        << ",\"visibility\":" << quote(e.visibility)
        << ",\"note\":" << quote(e.note)
        << ",\"claims\":[";
    bool first = true;
    for (size_t i = 0; i < e.claim_count; i++) {
        if (!first) out << ",";
        first = false;
        out << "{\"type\":" << quote(e.claims[i].type)
            << ",\"value\":" << quote(e.claims[i].value) << "}";
    }
    out << "],\"token\":" << quote(token) << "}";
    return out.str();
}

} // namespace

void Node::loadEndorsements()
{
    std::string raw = readTextFile(m_cfg.data_dir + "/endorsements.json");
    if (raw.empty()) return;
    Value root;
    if (!peeria::json::parse(raw, root) || !root.isObject()) return;
    const Value *arr = root.get("endorsements");
    if (!arr || !arr->isArray()) return;
    const uint64_t now = nowUnix();
    std::lock_guard<std::mutex> lock(m_endorsements_mutex);
    for (const Value &rec : arr->array) {
        if (!rec.isObject()) continue;
        const std::string token = rec.getString("token", "");
        const std::string withdrawal = rec.getString("withdrawal_token", "");
        if (token.empty() && withdrawal.empty()) continue;
        std::string key;
        StoredEndorsementRecord stored;
        stored.received_at = static_cast<uint64_t>(rec.getInt("received_at", 0));
        bool valid = false;
        if (!token.empty()) {
            p2pp_endorsement_t e;
            const char *reason = nullptr;
            if (p2pp_endorsement_verify(token.c_str(), now,
                                        P2PP_CLOCK_SKEW_SECONDS, &e, &reason)) {
                key = e.id;
                stored.token = token;
                valid = true;
            } else {
                P2PP_WARN("ignoring stored endorsement: %s",
                          reason ? reason : "invalid");
            }
        }
        if (!withdrawal.empty()) {
            p2pp_endorsement_withdrawal_t w;
            const char *reason = nullptr;
            if (p2pp_endorsement_withdrawal_verify(
                    withdrawal.c_str(), now, P2PP_CLOCK_SKEW_SECONDS, &w,
                    &reason)) {
                if (!key.empty() && key != w.endorsement_id) {
                    P2PP_WARN("ignoring withdrawal for mismatched endorsement");
                } else if (!stored.token.empty()) {
                    p2pp_endorsement_t e;
                    if (p2pp_endorsement_from_token(stored.token.c_str(), &e) == 0 &&
                        memcmp(e.endorser_identity, w.endorser_identity, 32) == 0 &&
                        memcmp(e.subject_identity, w.subject_identity, 32) == 0) {
                        stored.withdrawal_token = withdrawal;
                        if (key.empty()) key = e.id;
                    }
                } else if (!key.empty()) {
                    stored.withdrawal_token = withdrawal;
                    valid = true;
                }
            } else {
                P2PP_WARN("ignoring stored endorsement withdrawal: %s",
                          reason ? reason : "invalid");
            }
        }
        if (valid && !key.empty())
            m_endorsements[key] = std::move(stored);
    }
}

void Node::saveEndorsementsLocked()
{
    std::ostringstream out;
    out << "{\"endorsements\":[";
    bool first = true;
    for (const auto &kv : m_endorsements) {
        if (kv.second.token.empty() && kv.second.withdrawal_token.empty())
            continue;
        if (!first) out << ",";
        first = false;
        out << "{\"token\":" << quote(kv.second.token)
            << ",\"withdrawal_token\":" << quote(kv.second.withdrawal_token)
            << ",\"received_at\":" << kv.second.received_at << "}";
    }
    out << "]}\n";
    writeTextFile(m_cfg.data_dir + "/endorsements.json", out.str());
}

bool Node::applyEndorsementTokenLocked(const std::string &token,
                                       const std::string &withdrawal_token,
                                       bool &changed)
{
    changed = false;
    const uint64_t now = nowUnix();
    const char *reason = nullptr;
    if (!token.empty()) {
        p2pp_endorsement_t e;
        if (!p2pp_endorsement_verify(token.c_str(), now,
                                     P2PP_CLOCK_SKEW_SECONDS, &e, &reason)) {
            P2PP_WARN("rejecting endorsement: %s",
                      reason ? reason : "invalid");
            return false;
        }
        StoredEndorsementRecord &rec = m_endorsements[e.id];
        if (rec.token.empty()) {
            rec.token = token;
            rec.received_at = now;
            changed = true;
        } else if (rec.token != token) {
            P2PP_WARN("ignoring conflicting endorsement for id %s",
                      e.id);
            return false;
        }
        if (!rec.withdrawal_token.empty()) {
            p2pp_endorsement_withdrawal_t w;
            if (p2pp_endorsement_withdrawal_from_token(
                    rec.withdrawal_token.c_str(), &w) != 0 ||
                memcmp(e.endorser_identity, w.endorser_identity, 32) != 0 ||
                memcmp(e.subject_identity, w.subject_identity, 32) != 0) {
                rec.withdrawal_token.clear();
                changed = true;
            }
        }
    }
    if (!withdrawal_token.empty()) {
        p2pp_endorsement_withdrawal_t w;
        if (!p2pp_endorsement_withdrawal_verify(
                withdrawal_token.c_str(), now, P2PP_CLOCK_SKEW_SECONDS, &w,
                &reason)) {
            P2PP_WARN("rejecting endorsement withdrawal: %s",
                      reason ? reason : "invalid");
            return false;
        }
        StoredEndorsementRecord &rec = m_endorsements[w.endorsement_id];
        if (!rec.token.empty()) {
            p2pp_endorsement_t e;
            if (p2pp_endorsement_from_token(rec.token.c_str(), &e) != 0 ||
                memcmp(e.endorser_identity, w.endorser_identity, 32) != 0 ||
                memcmp(e.subject_identity, w.subject_identity, 32) != 0) {
                P2PP_WARN("withdrawal does not match stored endorsement %s",
                          w.endorsement_id);
                return false;
            }
        }
        if (rec.withdrawal_token.empty()) {
            rec.withdrawal_token = withdrawal_token;
            rec.received_at = now;
            changed = true;
        } else if (rec.withdrawal_token != withdrawal_token) {
            P2PP_WARN("ignoring conflicting withdrawal for endorsement %s",
                      w.endorsement_id);
            return false;
        }
    }
    return true;
}

void Node::sendEndorsementEnvelope(const std::string &kind,
                                   const std::string &payload,
                                   const std::string &subject_hex,
                                   const std::string &exclude_pk,
                                   bool daemon_thread)
{
    if (!m_daemon || m_cfg.companion_enabled) return;
    auto send = [&](p2pp_daemon_t *d) {
        const uint8_t *identity = p2pp_daemon_get_identity_pk(d);
        if (!identity) return;
        const std::string identity_hex = hexOf(identity, 32);
        char cert_token[1024] = {0};
        if (p2pp_daemon_get_device_cert_token(d, cert_token,
                                              sizeof(cert_token)) != 0)
            return;
        const std::string wire = buildSignedEnvelopeJson(
            d, kind, identity_hex, cert_token, payload);
        if (wire.empty()) return;
        p2pp_contact_t contacts[128];
        int count = 0;
        if (p2pp_daemon_list_contacts(d, contacts, 128, &count) != 0)
            count = 0;
        std::set<std::string> targets;
        for (int i = 0; i < count; i++)
            targets.insert(hexOf(contacts[i].pk, 32));
        const std::string subject = lower(subject_hex);
        if (isHex(subject, 64)) targets.insert(subject);
        targets.insert(identity_hex);
        if (!exclude_pk.empty()) targets.erase(lower(exclude_pk));
        for (const std::string &pk_hex : targets) {
            uint8_t pk[32];
            if (!parseHex(pk_hex, pk, 32)) continue;
            p2pp_send_message(d, pk, wire.data(), wire.size());
        }
    };
    if (daemon_thread) {
        send(m_daemon);
    } else {
        callSync([&](p2pp_daemon_t *d) { send(d); }, 10000);
    }
}

bool Node::createEndorsement(const std::string &subject_hex,
                             const std::vector<std::pair<std::string, std::string>> &claims,
                             const std::string &note,
                             const std::string &visibility,
                             int expires_days,
                             const std::string &subject_root_hex,
                             uint64_t subject_chain_seq,
                             std::string &response_json, std::string &error)
{
    const std::string subject = lower(subject_hex);
    if (!isHex(subject, 64)) {
        error = "subject must be 64 hexadecimal characters";
        return false;
    }
    if (claims.empty() || claims.size() > P2PP_ENDORSEMENT_MAX_CLAIMS) {
        error = "one to 16 claims are required";
        return false;
    }
    for (const auto &claim : claims) {
        if (!validClaimType(claim.first)) {
            error = "unsupported claim type: " + claim.first;
            return false;
        }
        if (!validText(claim.second, 255, claim.first == "identity_verified")) {
            error = "invalid claim value for " + claim.first;
            return false;
        }
        if (claim.first != "identity_verified" && claim.second.empty()) {
            error = "claim value required for " + claim.first;
            return false;
        }
    }
    if (!validText(note, 511, true)) {
        error = "invalid endorsement note";
        return false;
    }
    std::string vis = visibility.empty() ? "public" : lower(visibility);
    if (vis != "public" && vis != "contacts") {
        error = "visibility must be public or contacts";
        return false;
    }
    if (expires_days < 0) expires_days = 0;
    if (expires_days > 3650) expires_days = 3650;

    std::string subject_root = lower(subject_root_hex);
    if (!subject_root.empty() && !isHex(subject_root, 64)) {
        error = "subject_root must be 64 hexadecimal characters";
        return false;
    }
    if (subject_root.empty()) {
        std::string own_identity;
        {
            std::lock_guard<std::mutex> lock(m_state_mutex);
            own_identity = m_identity_pk_hex;
        }
        if (subject == own_identity) {
            std::lock_guard<std::mutex> lock(m_state_mutex);
            subject_root = m_root_pk_hex;
        } else {
            std::lock_guard<std::mutex> lock(m_sync_mutex);
            auto it = m_contact_directories.find(subject);
            if (it != m_contact_directories.end()) {
                subject_root = it->second.root_pk_hex;
                subject_chain_seq = it->second.root_chain_tokens.size();
            } else {
                subject_root = subject;
            }
        }
    }

    const uint64_t now = nowUnix();
    const uint64_t expires_at =
        expires_days > 0 ? now + static_cast<uint64_t>(expires_days) * 86400ULL : 0;
    std::string token;
    p2pp_endorsement_t verified;
    bool ok = callSync([&](p2pp_daemon_t *d) {
        const uint8_t *identity = p2pp_daemon_get_identity_pk(d);
        if (!identity) {
            error = "identity unavailable";
            return;
        }
        const std::string own_hex = hexOf(identity, 32);
        if (own_hex == subject) {
            error = "cannot endorse your own identity";
            return;
        }
        SignerFields sf;
        if (!fillSignerFields(d, sf, error))
            return;
        p2pp_endorsement_t e;
        memset(&e, 0, sizeof(e));
        memcpy(e.endorser_identity, identity, 32);
        snprintf(e.endorser_root_alg, sizeof(e.endorser_root_alg), "%s",
                 sf.root_alg);
        memcpy(e.endorser_root_pk, sf.root_pk, 32);
        if (!parseHex(subject, e.subject_identity, 32) ||
            !parseHex(subject_root, e.subject_root_pk, 32)) {
            error = "invalid subject key";
            return;
        }
        snprintf(e.subject_root_alg, sizeof(e.subject_root_alg), "%s",
                 P2PP_ALG_ED25519);
        e.subject_chain_seq = subject_chain_seq;
        e.issued_at = now;
        e.expires_at = expires_at;
        snprintf(e.visibility, sizeof(e.visibility), "%s", vis.c_str());
        snprintf(e.note, sizeof(e.note), "%s", note.c_str());
        e.claim_count = claims.size();
        for (size_t i = 0; i < claims.size(); i++) {
            snprintf(e.claims[i].type, sizeof(e.claims[i].type), "%s",
                     claims[i].first.c_str());
            snprintf(e.claims[i].value, sizeof(e.claims[i].value), "%s",
                     claims[i].second.c_str());
        }
        e.root_chain_count = sf.chain_count;
        for (size_t i = 0; i < sf.chain_count; i++)
            memcpy(e.root_chain_tokens[i], sf.chain_tokens[i], 1024);
        snprintf(e.cert_token, sizeof(e.cert_token), "%s", sf.cert_token);
        snprintf(e.signer_alg, sizeof(e.signer_alg), "%s", sf.signer_alg);
        char *bytes = nullptr;
        size_t bytes_len = 0;
        if (p2pp_endorsement_signing_bytes(&e, &bytes, &bytes_len) != 0) {
            error = "failed to encode endorsement";
            return;
        }
        uint8_t sig[64];
        int rc = sf.device_signed
                     ? p2pp_daemon_sign(d, reinterpret_cast<const unsigned char *>(bytes),
                                        bytes_len, sig)
                     : p2pp_daemon_sign_root(d,
                                             reinterpret_cast<const unsigned char *>(bytes),
                                             bytes_len, sig);
        free(bytes);
        if (rc != 0) {
            error = "failed to sign endorsement";
            return;
        }
        char *tok = p2pp_endorsement_token_with_sig(&e, sig);
        if (!tok) {
            error = "failed to encode endorsement token";
            return;
        }
        token = tok;
        free(tok);
        const char *reason = nullptr;
        if (!p2pp_endorsement_verify(token.c_str(), now, P2PP_CLOCK_SKEW_SECONDS,
                                     &verified, &reason)) {
            error = reason ? reason : "created endorsement failed verification";
            token.clear();
        }
    }, 15000);
    if (!ok) {
        if (error.empty()) error = "daemon unavailable";
        return false;
    }
    if (token.empty())
        return false;
    std::vector<std::string> superseded;
    {
        std::lock_guard<std::mutex> lock(m_endorsements_mutex);
        for (const auto &kv : m_endorsements) {
            if (kv.first == verified.id || kv.second.token.empty())
                continue;
            p2pp_endorsement_t old;
            if (p2pp_endorsement_from_token(kv.second.token.c_str(), &old) != 0)
                continue;
            if (memcmp(old.endorser_identity, verified.endorser_identity, 32) != 0 ||
                memcmp(old.subject_identity, verified.subject_identity, 32) != 0)
                continue;
            if (old.expires_at != 0 && now > old.expires_at + P2PP_CLOCK_SKEW_SECONDS)
                continue;
            bool withdrawn = false;
            if (!kv.second.withdrawal_token.empty()) {
                p2pp_endorsement_withdrawal_t w;
                if (p2pp_endorsement_withdrawal_from_token(
                        kv.second.withdrawal_token.c_str(), &w) == 0 &&
                    strcmp(w.endorsement_id, old.id) == 0 &&
                    memcmp(w.endorser_identity, old.endorser_identity, 32) == 0 &&
                    memcmp(w.subject_identity, old.subject_identity, 32) == 0)
                    withdrawn = true;
            }
            if (!withdrawn)
                superseded.push_back(kv.first);
        }
        StoredEndorsementRecord &rec = m_endorsements[verified.id];
        rec.token = token;
        rec.received_at = now;
        saveEndorsementsLocked();
    }
    /* Signing again replaces previous active claims by this identity. */
    for (const std::string &oldId : superseded) {
        std::string ignored, werr;
        withdrawEndorsement(oldId, "superseded", ignored, werr);
    }
    sendEndorsementEnvelope("endorsement", token, subject, "", false);
    addActivity("endorsement", "Endorsed " + subject.substr(0, 8) +
                                   " (" + claims[0].first + ")");
    response_json = makeOkFields(
        "\"endorsement\":" + endorsementBasicJson(verified, token) +
        ",\"token\":" + quote(token) +
        ",\"delivered_to_subject\":true");
    return true;
}

bool Node::withdrawEndorsement(const std::string &endorsement_id,
                               const std::string &reason_text,
                               std::string &response_json, std::string &error)
{
    const std::string id = lower(endorsement_id);
    if (!isHex(id, 64)) {
        error = "endorsement id must be 64 hexadecimal characters";
        return false;
    }
    if (!validText(reason_text, 255, true)) {
        error = "invalid withdrawal reason";
        return false;
    }
    std::string token;
    {
        std::lock_guard<std::mutex> lock(m_endorsements_mutex);
        auto it = m_endorsements.find(id);
        if (it != m_endorsements.end())
            token = it->second.token;
    }
    if (token.empty()) {
        error = "endorsement not found";
        return false;
    }
    p2pp_endorsement_t target;
    if (p2pp_endorsement_from_token(token.c_str(), &target) != 0) {
        error = "stored endorsement is invalid";
        return false;
    }
    const uint64_t now = nowUnix();
    std::string withdrawal_token;
    p2pp_endorsement_withdrawal_t verified;
    bool ok = callSync([&](p2pp_daemon_t *d) {
        const uint8_t *identity = p2pp_daemon_get_identity_pk(d);
        if (!identity) {
            error = "identity unavailable";
            return;
        }
        if (memcmp(target.endorser_identity, identity, 32) != 0) {
            error = "only the endorser can withdraw this endorsement";
            return;
        }
        SignerFields sf;
        if (!fillSignerFields(d, sf, error))
            return;
        p2pp_endorsement_withdrawal_t w;
        memset(&w, 0, sizeof(w));
        snprintf(w.endorsement_id, sizeof(w.endorsement_id), "%s", id.c_str());
        memcpy(w.endorser_identity, identity, 32);
        snprintf(w.endorser_root_alg, sizeof(w.endorser_root_alg), "%s",
                 sf.root_alg);
        memcpy(w.endorser_root_pk, sf.root_pk, 32);
        memcpy(w.subject_identity, target.subject_identity, 32);
        w.issued_at = now;
        snprintf(w.reason, sizeof(w.reason), "%s", reason_text.c_str());
        w.root_chain_count = sf.chain_count;
        for (size_t i = 0; i < sf.chain_count; i++)
            memcpy(w.root_chain_tokens[i], sf.chain_tokens[i], 1024);
        snprintf(w.cert_token, sizeof(w.cert_token), "%s", sf.cert_token);
        snprintf(w.signer_alg, sizeof(w.signer_alg), "%s", sf.signer_alg);
        char *bytes = nullptr;
        size_t bytes_len = 0;
        if (p2pp_endorsement_withdrawal_signing_bytes(&w, &bytes, &bytes_len) != 0) {
            error = "failed to encode withdrawal";
            return;
        }
        uint8_t sig[64];
        int rc = sf.device_signed
                     ? p2pp_daemon_sign(d, reinterpret_cast<const unsigned char *>(bytes),
                                        bytes_len, sig)
                     : p2pp_daemon_sign_root(d,
                                             reinterpret_cast<const unsigned char *>(bytes),
                                             bytes_len, sig);
        free(bytes);
        if (rc != 0) {
            error = "failed to sign withdrawal";
            return;
        }
        char *tok = p2pp_endorsement_withdrawal_token_with_sig(&w, sig);
        if (!tok) {
            error = "failed to encode withdrawal token";
            return;
        }
        withdrawal_token = tok;
        free(tok);
        const char *reason = nullptr;
        if (!p2pp_endorsement_withdrawal_verify(
                withdrawal_token.c_str(), now, P2PP_CLOCK_SKEW_SECONDS,
                &verified, &reason)) {
            error = reason ? reason : "withdrawal failed verification";
            withdrawal_token.clear();
        }
    }, 15000);
    if (!ok) {
        if (error.empty()) error = "daemon unavailable";
        return false;
    }
    if (withdrawal_token.empty())
        return false;
    {
        std::lock_guard<std::mutex> lock(m_endorsements_mutex);
        m_endorsements[id].withdrawal_token = withdrawal_token;
        m_endorsements[id].received_at = now;
        saveEndorsementsLocked();
    }
    sendEndorsementEnvelope("withdrawal", withdrawal_token,
                            hexOf(target.subject_identity, 32), "", false);
    addActivity("endorsement", "Withdrew endorsement " + id.substr(0, 8));
    response_json = makeOkFields(
        "\"endorsement_id\":" + quote(id) +
        ",\"withdrawal_token\":" + quote(withdrawal_token) +
        ",\"withdrawn\":true");
    return true;
}

bool Node::handleEndorsementEnvelope(const std::string &kind,
                                     const std::string &payload,
                                     bool from_daemon_thread)
{
    if (!m_daemon || payload.empty()) return false;
    const uint64_t now = nowUnix();
    const char *reason = nullptr;
    bool changed = false;
    std::string subject_hex;
    std::string endorser_hex;
    std::string record_id;
    if (kind == "endorsement") {
        p2pp_endorsement_t parsed;
        if (!p2pp_endorsement_verify(payload.c_str(), now,
                                     P2PP_CLOCK_SKEW_SECONDS, &parsed, &reason)) {
            P2PP_WARN("rejecting endorsement: %s",
                      reason ? reason : "invalid");
            return false;
        }
        {
            std::lock_guard<std::mutex> lock(m_endorsements_mutex);
            if (!applyEndorsementTokenLocked(payload, "", changed))
                return false;
            if (changed)
                saveEndorsementsLocked();
        }
        subject_hex = hexOf(parsed.subject_identity, 32);
        endorser_hex = hexOf(parsed.endorser_identity, 32);
        record_id = parsed.id;
        if (changed) {
            addActivity("endorsement", "Received endorsement from " +
                                           endorser_hex.substr(0, 8) + " for " +
                                           subject_hex.substr(0, 8));
            if (strcmp(parsed.visibility, "public") == 0)
                sendEndorsementEnvelope("endorsement", payload, subject_hex, "",
                                        from_daemon_thread);
            if (m_cfg.companion_enabled && m_companion &&
                m_companion->hasCapability("mailbox")) {
                const std::string parent = m_companion->parentPkHex();
                if (!parent.empty() && endorser_hex != parent) {
                    const std::string mb_payload =
                        "{\"kind\":\"endorsement\",\"token\":" + quote(payload) + "}";
                    enqueueMailbox("endorsement", mb_payload,
                                   "endorsement|" + record_id);
                }
            }
        }
        return true;
    }
    if (kind == "withdrawal") {
        p2pp_endorsement_withdrawal_t parsed;
        if (!p2pp_endorsement_withdrawal_verify(
                payload.c_str(), now, P2PP_CLOCK_SKEW_SECONDS, &parsed, &reason)) {
            P2PP_WARN("rejecting endorsement withdrawal: %s",
                      reason ? reason : "invalid");
            return false;
        }
        {
            std::lock_guard<std::mutex> lock(m_endorsements_mutex);
            if (!applyEndorsementTokenLocked("", payload, changed))
                return false;
            if (changed)
                saveEndorsementsLocked();
        }
        subject_hex = hexOf(parsed.subject_identity, 32);
        endorser_hex = hexOf(parsed.endorser_identity, 32);
        record_id = parsed.endorsement_id;
        if (changed) {
            addActivity("endorsement", "Received endorsement withdrawal from " +
                                           endorser_hex.substr(0, 8));
            sendEndorsementEnvelope("withdrawal", payload, subject_hex, "", from_daemon_thread);
            if (m_cfg.companion_enabled && m_companion &&
                m_companion->hasCapability("mailbox")) {
                const std::string parent = m_companion->parentPkHex();
                if (!parent.empty() && endorser_hex != parent) {
                    const std::string mb_payload =
                        "{\"kind\":\"endorsement_withdrawal\",\"token\":" + quote(payload) + "}";
                    enqueueMailbox("withdrawal", mb_payload,
                                   "withdrawal|" + record_id);
                }
            }
        }
        return true;
    }
    return false;
}

void Node::fillEndorsementSnapshot(NodeSnapshot &s) const
{
    std::map<std::string, StoredEndorsementRecord> records;
    {
        std::lock_guard<std::mutex> lock(m_endorsements_mutex);
        records = m_endorsements;
    }
    const uint64_t now = nowUnix();
    std::set<std::string> contact_set;
    std::map<std::string, const ContactItem *> contact_by_pk;
    for (const ContactItem &c : s.contacts) {
        contact_set.insert(c.pk_hex);
        contact_by_pk[c.pk_hex] = &c;
    }
    std::set<std::string> forked;
    for (const ForkWarningItem &fw : s.fork_warnings)
        forked.insert(fw.identity_pk);
    const std::string own = s.identity_pk_hex;

    std::vector<EndorsementViewItem> views;
    for (const auto &kv : records) {
        if (kv.second.token.empty()) continue;
        p2pp_endorsement_t e;
        if (p2pp_endorsement_from_token(kv.second.token.c_str(), &e) != 0)
            continue;
        const char *reason = nullptr;
        if (!p2pp_endorsement_verify(kv.second.token.c_str(), e.issued_at,
                                     P2PP_CLOCK_SKEW_SECONDS, &e, &reason))
            continue;
        EndorsementViewItem v;
        v.id = e.id;
        v.token = kv.second.token;
        v.withdrawal_token = kv.second.withdrawal_token;
        v.endorser_identity = hexOf(e.endorser_identity, 32);
        v.endorser_root = hexOf(e.endorser_root_pk, 32);
        v.subject_identity = hexOf(e.subject_identity, 32);
        v.subject_root = hexOf(e.subject_root_pk, 32);
        v.subject_chain_seq = e.subject_chain_seq;
        v.issued_at = e.issued_at;
        v.expires_at = e.expires_at;
        v.visibility = e.visibility;
        v.note = e.note;
        v.claims.reserve(e.claim_count);
        for (size_t i = 0; i < e.claim_count; i++)
            v.claims.push_back({e.claims[i].type, e.claims[i].value});
        v.self = v.endorser_identity == own;
        v.from_contact = contact_set.count(v.endorser_identity) > 0;
        const bool forked_endorser = forked.count(v.endorser_identity) > 0;
        v.trusted = v.self || (v.from_contact && !forked_endorser);
        v.relation = v.self ? "self" : (v.from_contact ? "contact" : "other");
        if (v.self) {
            v.endorser_name = "You";
        } else {
            auto cit = contact_by_pk.find(v.endorser_identity);
            if (cit != contact_by_pk.end() && cit->second) {
                v.endorser_name = !cit->second->name.empty()
                                      ? cit->second->name
                                      : (!cit->second->profile_name.empty()
                                             ? cit->second->profile_name
                                             : v.endorser_identity.substr(0, 8));
            } else {
                v.endorser_name = v.endorser_identity.substr(0, 8);
            }
        }
        v.expired = v.expires_at != 0 && now > v.expires_at + P2PP_CLOCK_SKEW_SECONDS;
        if (!kv.second.withdrawal_token.empty()) {
            p2pp_endorsement_withdrawal_t w;
            if (p2pp_endorsement_withdrawal_from_token(
                    kv.second.withdrawal_token.c_str(), &w) == 0 &&
                memcmp(w.endorser_identity, e.endorser_identity, 32) == 0 &&
                memcmp(w.subject_identity, e.subject_identity, 32) == 0 &&
                strcmp(w.endorsement_id, e.id) == 0) {
                v.withdrawn = true;
                v.withdrawal_reason = w.reason;
            }
        }
        v.verified = true;
        views.push_back(std::move(v));
    }
    std::sort(views.begin(), views.end(),
              [](const EndorsementViewItem &a, const EndorsementViewItem &b) {
                  if (a.issued_at != b.issued_at) return a.issued_at > b.issued_at;
                  return a.id < b.id;
              });
    std::map<std::string, std::pair<std::set<std::string>, bool>> summary;
    for (const EndorsementViewItem &v : views) {
        const bool active = !v.withdrawn && !v.expired;
        if (!active) continue;
        auto &entry = summary[v.subject_identity];
        if (v.self) {
            entry.second = true;
        } else if (v.trusted && v.from_contact) {
            /* Trusted contact support is counted once per endorser identity,
               even if an older peer still holds duplicate claims. */
            entry.first.insert(v.endorser_identity);
        }
    }
    for (ContactItem &c : s.contacts) {
        auto it = summary.find(c.pk_hex);
        if (it != summary.end()) {
            c.endorsement_count = static_cast<int>(it->second.first.size());
            c.endorsed_by_me = it->second.second;
        }
    }
    s.endorsements = std::move(views);
}
