#include "collection.h"
#include "json.h"

#include <algorithm>
#include <cctype>
#include <sstream>

namespace peeria {
namespace catalog {

namespace {
/* Bound peer-supplied manifests so a single signed collection cannot demand
   unbounded disk/IO or metadata processing. */
constexpr size_t kMaxCollectionFiles = 10000;
constexpr uint64_t kMaxCollectionTotalBytes = 16ULL * 1024ULL * 1024ULL * 1024ULL;
constexpr uint64_t kMaxCollectionBlocks = 65536;
} // namespace

bool isSafeCollectionPath(const std::string &path)
{
    if (path.empty() || path.size() > 1024)
        return false;
    if (path[0] == '/' || path.find('\\') != std::string::npos ||
        path.find('\0') != std::string::npos)
        return false;
    size_t start = 0;
    while (start <= path.size()) {
        size_t slash = path.find('/', start);
        std::string part = path.substr(
            start, slash == std::string::npos ? std::string::npos : slash - start);
        if (part.empty() || part == "." || part == "..")
            return false;
        if (slash == std::string::npos)
            break;
        start = slash + 1;
    }
    return true;
}

bool isValidMimeString(const std::string &mime)
{
    if (mime.size() > 128)
        return false;
    for (unsigned char c : mime) {
        if (c < 0x20 || c == 0x7f || c == '"' || c == '\\')
            return false;
    }
    return true;
}

std::string safeInlineContentType(const std::string &mime)
{
    if (!isValidMimeString(mime))
        return "application/octet-stream";
    std::string base = mime;
    const size_t semi = base.find(';');
    if (semi != std::string::npos)
        base = base.substr(0, semi);
    size_t a = 0, b = base.size();
    while (a < b && (base[a] == ' ' || base[a] == '\t')) ++a;
    while (b > a && (base[b - 1] == ' ' || base[b - 1] == '\t')) --b;
    base = base.substr(a, b - a);
    std::transform(base.begin(), base.end(), base.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    static const char *const kInline[] = {
        "image/jpeg", "image/png", "image/gif", "image/webp",
        "image/bmp", "image/avif",
        "video/mp4", "video/webm", "video/ogg", "video/quicktime",
        "video/x-matroska",
        "audio/mpeg", "audio/mp4", "audio/wav", "audio/flac",
        "audio/ogg", "audio/opus",
    };
    for (const char *allowed : kInline) {
        if (base == allowed)
            return base;
    }
    if (base == "text/plain")
        return "text/plain; charset=utf-8";
    return "application/octet-stream";
}

bool validateCollectionFiles(const CollectionManifest &manifest,
                             std::string &error)
{
    error.clear();
    if (manifest.block_size == 0) {
        error = "collection block_size must be non-zero";
        return false;
    }
    if (manifest.block_size > (1ULL << 30)) {
        error = "collection block_size is too large";
        return false;
    }
    if (manifest.files.empty()) {
        error = "collection must contain at least one file";
        return false;
    }
    if (manifest.files.size() > kMaxCollectionFiles) {
        error = "collection contains too many files";
        return false;
    }
    if (manifest.total_size > kMaxCollectionTotalBytes) {
        error = "collection total size is too large";
        return false;
    }
    std::vector<std::string> paths;
    paths.reserve(manifest.files.size());
    uint64_t expected_offset = 0;
    std::string previous_path;
    for (const CollectionFile &f : manifest.files) {
        if (!isSafeCollectionPath(f.path)) {
            error = "unsafe collection file path: " + f.path;
            return false;
        }
        if (f.name.empty()) {
            error = "collection file name is empty";
            return false;
        }
        if (f.size == 0) {
            error = "collection files must be non-empty";
            return false;
        }
        if (!f.mime.empty() && !isValidMimeString(f.mime)) {
            error = "unsafe collection file MIME type: " + f.path;
            return false;
        }
        if (f.offset != expected_offset) {
            error = "collection file offsets are not contiguous";
            return false;
        }
        if (expected_offset > UINT64_MAX - f.size) {
            error = "collection total size overflow";
            return false;
        }
        const uint64_t expected_start = f.offset / manifest.block_size;
        const uint64_t expected_end =
            (f.offset + f.size - 1) / manifest.block_size;
        if (f.block_start != expected_start || f.block_end != expected_end) {
            error = "collection block range does not match file layout";
            return false;
        }
        expected_offset += f.size;
        if (!previous_path.empty() && f.path <= previous_path) {
            if (f.path == previous_path) {
                error = "duplicate collection file path: " + f.path;
                return false;
            }
            error = "collection files must be sorted by path";
            return false;
        }
        previous_path = f.path;
        paths.push_back(f.path);
    }
    if (manifest.total_size != expected_offset) {
        error = "collection total_size does not match files";
        return false;
    }
    if (manifest.total_size > kMaxCollectionTotalBytes) {
        error = "collection total size is too large";
        return false;
    }
    const uint64_t block_count =
        (manifest.total_size + manifest.block_size - 1) / manifest.block_size;
    if (block_count == 0 || block_count > kMaxCollectionBlocks) {
        error = "collection has too many blocks";
        return false;
    }
    if (!isHex(manifest.author, 64)) {
        error = "collection author must be a 32-byte hex identity";
        return false;
    }
    if (!isHex(manifest.infohash, 40) && !isHex(manifest.infohash, 64)) {
        error = "collection infohash must be 20 or 32 bytes hex";
        return false;
    }
    if (manifest.title.size() > 1024) {
        error = "collection title is too long";
        return false;
    }
    if (manifest.ts == 0) {
        error = "collection timestamp is missing";
        return false;
    }
    return true;
}

bool layoutCollectionFiles(CollectionManifest &manifest, std::string &error)
{
    if (manifest.block_size == 0) {
        error = "collection block_size must be non-zero";
        return false;
    }
    std::sort(manifest.files.begin(), manifest.files.end(),
              [](const CollectionFile &a, const CollectionFile &b) {
                  return a.path < b.path;
              });
    uint64_t offset = 0;
    for (CollectionFile &f : manifest.files) {
        if (!isSafeCollectionPath(f.path)) {
            error = "unsafe collection file path: " + f.path;
            return false;
        }
        if (f.name.empty()) {
            const size_t slash = f.path.rfind('/');
            f.name = slash == std::string::npos ? f.path : f.path.substr(slash + 1);
        }
        if (f.kind.empty())
            f.kind = "file";
        if (f.size == 0) {
            error = "collection files must be non-empty";
            return false;
        }
        if (offset > UINT64_MAX - f.size) {
            error = "collection total size overflow";
            return false;
        }
        f.offset = offset;
        f.block_start = offset / manifest.block_size;
        f.block_end = (offset + f.size - 1) / manifest.block_size;
        offset += f.size;
    }
    manifest.total_size = offset;
    if (manifest.files.empty()) {
        error = "collection must contain at least one file";
        return false;
    }
    if (offset == 0) {
        error = "collection must contain non-empty files";
        return false;
    }
    return true;
}

std::string collectionPayload(const CollectionManifest &manifest)
{
    std::string out = "peeria-collection-v1\n";
    appendField(out, static_cast<int>(manifest.version));
    appendField(out, manifest.author);
    appendField(out, manifest.ts);
    appendField(out, manifest.title);
    appendField(out, manifest.infohash);
    appendField(out, manifest.block_size);
    appendField(out, manifest.total_size);
    appendField(out, static_cast<uint64_t>(manifest.files.size()));
    for (const CollectionFile &f : manifest.files) {
        appendField(out, f.path);
        appendField(out, f.name);
        appendField(out, f.size);
        appendField(out, f.mime);
        appendField(out, f.kind);
        appendField(out, f.offset);
        appendField(out, f.block_start);
        appendField(out, f.block_end);
    }
    return out;
}

std::string computeCollectionId(const CollectionManifest &manifest)
{
    return sha256Hex(collectionPayload(manifest));
}

const char *collectionPublishCapability()
{
    return "post";
}

bool prepareCollectionManifest(CollectionManifest &manifest,
                               std::string &signing_bytes,
                               std::string &error)
{
    error.clear();
    signing_bytes.clear();
    manifest.version = 1;
    if (!isHex(manifest.author, 64) ||
        !isHex(manifest.auth.root_pk, 64) ||
        !isHex(manifest.auth.device_pk, 64) ||
        manifest.auth.device_cert.empty()) {
        error = "collection auth fields are incomplete";
        return false;
    }
    if (!validateCollectionFiles(manifest, error))
        return false;
    manifest.id = computeCollectionId(manifest);
    const std::string payload = collectionPayload(manifest);
    manifest.auth.sig.clear();
    return envelopeSigningBytes("peeria-collection-v1", payload,
                                manifest.author, manifest.auth.root_pk,
                                manifest.auth.device_pk,
                                manifest.auth.device_cert,
                                manifest.auth.root_chain, signing_bytes, error);
}

bool buildCollectionManifest(CollectionManifest &manifest,
                             const uint8_t signing_sk[64],
                             uint64_t now,
                             std::string &error)
{
    error.clear();
    manifest.version = 1;
    manifest.ts = now;
    std::string signing_bytes;
    if (!prepareCollectionManifest(manifest, signing_bytes, error))
        return false;
    return signBytesDetached(signing_bytes, signing_sk, manifest.auth.sig,
                             error);
}

std::string buildCollectionJson(const CollectionManifest &manifest)
{
    std::ostringstream out;
    out << "{\"v\":1,\"type\":\"collection\",\"id\":" << json::quote(manifest.id)
        << ",\"author\":" << json::quote(manifest.author)
        << ",\"root_pk\":" << json::quote(manifest.auth.root_pk)
        << ",\"device_pk\":" << json::quote(manifest.auth.device_pk)
        << ",\"device_cert\":" << json::quote(manifest.auth.device_cert)
        << ",\"root_chain\":[";
    bool first = true;
    for (const std::string &tok : manifest.auth.root_chain) {
        if (!first) out << ",";
        first = false;
        out << json::quote(tok);
    }
    out << "],\"ts\":" << manifest.ts
        << ",\"title\":" << json::quote(manifest.title)
        << ",\"infohash\":" << json::quote(manifest.infohash)
        << ",\"block_size\":" << manifest.block_size
        << ",\"total_size\":" << manifest.total_size
        << ",\"files\":[";
    first = true;
    for (const CollectionFile &f : manifest.files) {
        if (!first) out << ",";
        first = false;
        out << "{\"path\":" << json::quote(f.path)
            << ",\"name\":" << json::quote(f.name)
            << ",\"size\":" << f.size
            << ",\"mime\":" << json::quote(f.mime)
            << ",\"kind\":" << json::quote(f.kind)
            << ",\"offset\":" << f.offset
            << ",\"block_start\":" << f.block_start
            << ",\"block_end\":" << f.block_end << "}";
    }
    out << "],\"sig\":" << json::quote(manifest.auth.sig) << "}\n";
    return out.str();
}

bool parseCollectionJson(const std::string &raw,
                         CollectionManifest &out,
                         std::string &error)
{
    error.clear();
    json::Value root;
    if (!json::parse(raw, root) || !root.isObject()) {
        error = "invalid collection JSON";
        return false;
    }
    CollectionManifest m;
    if (root.getInt("v", 0) != 1 || root.getString("type", "") != "collection") {
        error = "unsupported collection format";
        return false;
    }
    m.version = 1;
    m.id = root.getString("id", "");
    m.author = root.getString("author", "");
    m.auth.root_pk = root.getString("root_pk", "");
    m.auth.device_pk = root.getString("device_pk", "");
    m.auth.device_cert = root.getString("device_cert", "");
    if (const json::Value *chain = root.get("root_chain")) {
        if (chain->isArray()) {
            for (const json::Value &v : chain->array)
                if (v.isString() && !v.string.empty())
                    m.auth.root_chain.push_back(v.string);
        }
    }
    m.ts = static_cast<uint64_t>(root.getInt("ts", 0));
    m.title = root.getString("title", "");
    m.infohash = root.getString("infohash", "");
    m.block_size = static_cast<uint64_t>(root.getInt("block_size", 0));
    m.total_size = static_cast<uint64_t>(root.getInt("total_size", 0));
    m.auth.sig = root.getString("sig", "");
    const json::Value *files = root.get("files");
    if (!files || !files->isArray()) {
        error = "collection files array is missing";
        return false;
    }
    for (const json::Value &fv : files->array) {
        if (!fv.isObject()) {
            error = "collection file entry is not an object";
            return false;
        }
        CollectionFile f;
        f.path = fv.getString("path", "");
        f.name = fv.getString("name", "");
        f.size = static_cast<uint64_t>(fv.getInt("size", 0));
        f.mime = fv.getString("mime", "");
        f.kind = fv.getString("kind", "");
        f.offset = static_cast<uint64_t>(fv.getInt("offset", 0));
        f.block_start = static_cast<uint64_t>(fv.getInt("block_start", 0));
        f.block_end = static_cast<uint64_t>(fv.getInt("block_end", 0));
        m.files.push_back(std::move(f));
    }
    if (!validateCollectionFiles(m, error))
        return false;
    const std::string expected = computeCollectionId(m);
    if (m.id != expected) {
        error = "collection id does not match canonical payload";
        return false;
    }
    out = std::move(m);
    return true;
}

bool verifyCollectionManifest(const CollectionManifest &manifest,
                              uint64_t now,
                              uint64_t skew_seconds,
                              const char *required_capability,
                              std::string &error)
{
    error.clear();
    if (!validateCollectionFiles(manifest, error))
        return false;
    if (manifest.id != computeCollectionId(manifest)) {
        error = "collection id mismatch";
        return false;
    }
    const std::string payload = collectionPayload(manifest);
    const char *cap = required_capability ? required_capability
                                          : collectionPublishCapability();
    return verifyEnvelopePayload("peeria-collection-v1", payload, manifest.author,
                                 manifest.auth.root_pk, manifest.auth.device_pk,
                                 manifest.auth.device_cert, manifest.auth.root_chain,
                                 manifest.auth.sig, cap, now, skew_seconds, error);
}

} // namespace catalog
} // namespace peeria
