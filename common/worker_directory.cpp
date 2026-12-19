#include "worker_directory.h"
#include "json.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <set>
#include <sstream>

extern "C" {
#include "p2pp/identity.h"
}

namespace peeria {
namespace catalog {

namespace {

bool hasRoleToken(const std::string &roles, const std::string &wanted)
{
    size_t start = 0;
    while (start <= roles.size()) {
        size_t comma = roles.find(',', start);
        std::string token = roles.substr(
            start, comma == std::string::npos ? std::string::npos : comma - start);
        while (!token.empty() && token.front() == ' ')
            token.erase(token.begin());
        while (!token.empty() && token.back() == ' ')
            token.pop_back();
        if (token == wanted)
            return true;
        if (comma == std::string::npos)
            break;
        start = comma + 1;
    }
    return false;
}

bool validStatus(const std::string &status)
{
    return status == "online" || status == "draining" || status == "offline";
}

} // namespace

bool validateWorkerDirectory(const WorkerDirectory &directory,
                             std::string &error)
{
    error.clear();
    if (directory.version != 1) {
        error = "unsupported worker directory version";
        return false;
    }
    if (!isHex(directory.identity, 64)) {
        error = "worker directory identity must be 32-byte hex";
        return false;
    }
    if (directory.epoch == 0 || directory.updated_at == 0) {
        error = "worker directory epoch and timestamp are required";
        return false;
    }
    if (directory.workers.size() > 4096) {
        error = "worker directory has too many workers";
        return false;
    }
    std::set<std::string> ids;
    std::string previous_id;
    for (const WorkerEntry &w : directory.workers) {
        if (w.id.empty() || w.id.size() > 128) {
            error = "worker id is invalid";
            return false;
        }
        if (!ids.insert(w.id).second) {
            error = "duplicate worker id: " + w.id;
            return false;
        }
        if (!previous_id.empty() && w.id <= previous_id) {
            error = "workers must be sorted by id";
            return false;
        }
        previous_id = w.id;
        if ((!w.identity_pk.empty() && !isHex(w.identity_pk, 64)) ||
            !isHex(w.device_pk, 64) || w.device_cert.empty()) {
            error = "worker has invalid transport identity";
            return false;
        }
        if (w.endpoints.empty() || w.endpoints.size() > 16) {
            error = "worker must have 1..16 endpoints";
            return false;
        }
        for (const std::string &ep : w.endpoints) {
            if (ep.empty() || ep.size() > 512) {
                error = "worker endpoint is invalid";
                return false;
            }
        }
        if (w.roles.empty() || w.roles.size() > 128) {
            error = "worker roles are invalid";
            return false;
        }
        if (!(w.weight > 0.0) || w.weight > 1e6) {
            error = "worker weight must be positive";
            return false;
        }
        if (w.host.size() > 128 || w.provider.size() > 128 ||
            w.asn.size() > 128 || w.region.size() > 128) {
            error = "worker failure-domain field is too long";
            return false;
        }
        if (!validStatus(w.status)) {
            error = "unknown worker status: " + w.status;
            return false;
        }
    }
    return true;
}

std::string workerDirectoryPayload(const WorkerDirectory &directory)
{
    std::string out = "peeria-worker-directory-v1\n";
    appendField(out, static_cast<int>(directory.version));
    appendField(out, directory.identity);
    appendField(out, directory.epoch);
    appendField(out, directory.updated_at);
    appendField(out, static_cast<uint64_t>(directory.workers.size()));
    for (const WorkerEntry &w : directory.workers) {
        appendField(out, w.id);
        appendField(out, w.identity_pk);
        appendField(out, w.device_pk);
        appendField(out, w.device_cert);
        appendField(out, static_cast<uint64_t>(w.endpoints.size()));
        for (const std::string &ep : w.endpoints)
            appendField(out, ep);
        appendField(out, w.roles);
        appendField(out, w.host);
        appendField(out, w.provider);
        appendField(out, w.asn);
        appendField(out, w.region);
        appendField(out, std::to_string(w.weight));
        appendField(out, w.capacity_bytes);
        appendField(out, w.status);
    }
    return out;
}

std::string computeWorkerDirectoryHash(const WorkerDirectory &directory)
{
    return sha256Hex(workerDirectoryPayload(directory));
}

bool prepareWorkerDirectory(WorkerDirectory &directory, uint64_t now,
                            std::string &signing_bytes, std::string &error)
{
    error.clear();
    signing_bytes.clear();
    directory.version = 1;
    directory.updated_at = now;
    if (directory.epoch == 0) {
        error = "worker directory epoch must be positive";
        return false;
    }
    std::sort(directory.workers.begin(), directory.workers.end(),
              [](const WorkerEntry &a, const WorkerEntry &b) {
                  return a.id < b.id;
              });
    if (!validateWorkerDirectory(directory, error))
        return false;
    if (!isHex(directory.auth.root_pk, 64) ||
        !isHex(directory.auth.device_pk, 64) ||
        directory.auth.device_cert.empty()) {
        error = "worker directory auth fields are incomplete";
        return false;
    }
    directory.hash = computeWorkerDirectoryHash(directory);
    directory.auth.sig.clear();
    const std::string payload = workerDirectoryPayload(directory);
    return envelopeSigningBytes("peeria-worker-directory-v1", payload,
                                directory.identity, directory.auth.root_pk,
                                directory.auth.device_pk,
                                directory.auth.device_cert,
                                directory.auth.root_chain, signing_bytes,
                                error);
}

bool buildWorkerDirectory(WorkerDirectory &directory,
                          const uint8_t signing_sk[64],
                          uint64_t now,
                          std::string &error)
{
    std::string signing_bytes;
    if (!prepareWorkerDirectory(directory, now, signing_bytes, error))
        return false;
    return signBytesDetached(signing_bytes, signing_sk, directory.auth.sig,
                             error);
}

std::string buildWorkerDirectoryJson(const WorkerDirectory &directory)
{
    std::ostringstream out;
    out << "{\"v\":1,\"type\":\"worker_directory\",\"hash\":"
        << json::quote(directory.hash)
        << ",\"identity\":" << json::quote(directory.identity)
        << ",\"root_pk\":" << json::quote(directory.auth.root_pk)
        << ",\"device_pk\":" << json::quote(directory.auth.device_pk)
        << ",\"device_cert\":" << json::quote(directory.auth.device_cert)
        << ",\"root_chain\":[";
    bool first = true;
    for (const std::string &tok : directory.auth.root_chain) {
        if (!first) out << ",";
        first = false;
        out << json::quote(tok);
    }
    out << "],\"epoch\":" << directory.epoch
        << ",\"updated_at\":" << directory.updated_at
        << ",\"workers\":[";
    first = true;
    for (const WorkerEntry &w : directory.workers) {
        if (!first) out << ",";
        first = false;
        out << "{\"id\":" << json::quote(w.id)
            << ",\"identity_pk\":" << json::quote(w.identity_pk)
            << ",\"device_pk\":" << json::quote(w.device_pk)
            << ",\"device_cert\":" << json::quote(w.device_cert)
            << ",\"endpoints\":[";
        bool ep_first = true;
        for (const std::string &ep : w.endpoints) {
            if (!ep_first) out << ",";
            ep_first = false;
            out << json::quote(ep);
        }
        out << "],\"roles\":" << json::quote(w.roles)
            << ",\"host\":" << json::quote(w.host)
            << ",\"provider\":" << json::quote(w.provider)
            << ",\"asn\":" << json::quote(w.asn)
            << ",\"region\":" << json::quote(w.region)
            << ",\"weight\":" << w.weight
            << ",\"capacity_bytes\":" << w.capacity_bytes
            << ",\"status\":" << json::quote(w.status) << "}";
    }
    out << "],\"sig\":" << json::quote(directory.auth.sig) << "}\n";
    return out.str();
}

bool parseWorkerDirectoryJson(const std::string &raw, WorkerDirectory &out,
                              std::string &error)
{
    error.clear();
    json::Value root;
    if (!json::parse(raw, root) || !root.isObject()) {
        error = "invalid worker directory JSON";
        return false;
    }
    if (root.getInt("v", 0) != 1 ||
        root.getString("type", "") != "worker_directory") {
        error = "unsupported worker directory format";
        return false;
    }
    WorkerDirectory d;
    d.version = 1;
    d.hash = root.getString("hash", "");
    d.identity = root.getString("identity", "");
    d.auth.root_pk = root.getString("root_pk", "");
    d.auth.device_pk = root.getString("device_pk", "");
    d.auth.device_cert = root.getString("device_cert", "");
    if (const json::Value *chain = root.get("root_chain")) {
        if (chain->isArray()) {
            for (const json::Value &v : chain->array)
                if (v.isString() && !v.string.empty())
                    d.auth.root_chain.push_back(v.string);
        }
    }
    d.epoch = static_cast<uint64_t>(root.getInt("epoch", 0));
    d.updated_at = static_cast<uint64_t>(root.getInt("updated_at", 0));
    d.auth.sig = root.getString("sig", "");
    const json::Value *workers = root.get("workers");
    if (!workers || !workers->isArray()) {
        error = "worker directory workers array is missing";
        return false;
    }
    for (const json::Value &wv : workers->array) {
        if (!wv.isObject()) {
            error = "worker entry is not an object";
            return false;
        }
        WorkerEntry w;
        w.id = wv.getString("id", "");
        w.identity_pk = wv.getString("identity_pk", "");
        w.device_pk = wv.getString("device_pk", "");
        w.device_cert = wv.getString("device_cert", "");
        if (const json::Value *eps = wv.get("endpoints")) {
            if (eps->isArray()) {
                for (const json::Value &ev : eps->array)
                    if (ev.isString())
                        w.endpoints.push_back(ev.string);
            }
        }
        w.roles = wv.getString("roles", "");
        w.host = wv.getString("host", "");
        w.provider = wv.getString("provider", "");
        w.asn = wv.getString("asn", "");
        w.region = wv.getString("region", "");
        w.weight = static_cast<double>(wv.getInt("weight", 1));
        const json::Value *weight_v = wv.get("weight");
        if (weight_v && weight_v->isNumber())
            w.weight = weight_v->number;
        w.capacity_bytes = static_cast<uint64_t>(wv.getInt("capacity_bytes", 0));
        w.status = wv.getString("status", "online");
        d.workers.push_back(std::move(w));
    }
    if (!validateWorkerDirectory(d, error))
        return false;
    if (d.hash != computeWorkerDirectoryHash(d)) {
        error = "worker directory hash does not match payload";
        return false;
    }
    out = std::move(d);
    return true;
}

bool verifyWorkerDirectory(const WorkerDirectory &directory, uint64_t now,
                           uint64_t skew_seconds, std::string &error)
{
    error.clear();
    if (!validateWorkerDirectory(directory, error))
        return false;
    if (directory.hash != computeWorkerDirectoryHash(directory)) {
        error = "worker directory hash mismatch";
        return false;
    }
    const std::string payload = workerDirectoryPayload(directory);
    if (!verifyEnvelopePayload("peeria-worker-directory-v1", payload,
                               directory.identity, directory.auth.root_pk,
                               directory.auth.device_pk,
                               directory.auth.device_cert,
                               directory.auth.root_chain, directory.auth.sig,
                               "control", now, skew_seconds, error))
        return false;
    uint8_t root_pk[32];
    if (!fromHex(directory.auth.root_pk, root_pk, 32)) {
        error = "invalid directory root key";
        return false;
    }
    std::set<std::string> ids;
    for (const WorkerEntry &w : directory.workers) {
        if (!ids.insert(w.id).second) {
            error = "duplicate worker id";
            return false;
        }
        p2pp_device_cert_t cert;
        if (p2pp_device_cert_from_token(w.device_cert.c_str(), &cert) != 0) {
            error = "invalid worker certificate for " + w.id;
            return false;
        }
        if (p2pp_device_cert_verify(&cert, now, skew_seconds, nullptr) == 0) {
            error = "expired or invalid worker certificate for " + w.id;
            return false;
        }
        uint8_t wpk[32];
        if (!fromHex(w.device_pk, wpk, 32) ||
            std::memcmp(cert.device_pk, wpk, 32) != 0) {
            error = "worker certificate key mismatch for " + w.id;
            return false;
        }
        if (!w.identity_pk.empty()) {
            /* Independently rooted worker authorized by the signed directory. */
            uint8_t wid_pk[32];
            if (!fromHex(w.identity_pk, wid_pk, 32) ||
                std::memcmp(cert.root_pk, wid_pk, 32) != 0) {
                error = "worker certificate root mismatch for " + w.id;
                return false;
            }
        } else {
            if (std::memcmp(cert.root_pk, root_pk, 32) != 0) {
                error = "worker certificate root mismatch for " + w.id;
                return false;
            }
            if (hasRoleToken(w.roles, "content") &&
                !p2pp_device_cert_has_capability(&cert, "serve-content")) {
                error = "content worker lacks serve-content capability: " + w.id;
                return false;
            }
            if (hasRoleToken(w.roles, "catalog") &&
                !p2pp_device_cert_has_capability(&cert, "serve-catalog")) {
                error = "catalog worker lacks serve-catalog capability: " + w.id;
                return false;
            }
        }
    }
    return true;
}

std::vector<WorkerInfo> workerDirectoryToPlacement(
    const WorkerDirectory &directory)
{
    std::vector<WorkerInfo> out;
    out.reserve(directory.workers.size());
    for (const WorkerEntry &w : directory.workers) {
        WorkerInfo info;
        info.id = w.id;
        info.weight = w.weight;
        info.host = w.host;
        info.provider = w.provider;
        info.asn = w.asn;
        info.region = w.region;
        info.role = w.roles;
        info.healthy = w.status == "online";
        out.push_back(std::move(info));
    }
    return out;
}

} // namespace catalog
} // namespace peeria
