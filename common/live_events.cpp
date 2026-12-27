#include "live_events.h"

#include "collection.h"
#include "json.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>

extern "C" {
#include "p2pp/identity.h"
}

namespace peeria {
namespace live {

namespace {

std::string lowerCopy(std::string s)
{
    for (char &c : s) {
        if (c >= 'A' && c <= 'Z')
            c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

bool parseObject(const std::string &raw, json::Value &out, std::string &error,
                 const char *what)
{
    if (!json::parse(raw, out) || !out.isObject()) {
        error = std::string(what) + " must be a JSON object";
        return false;
    }
    return true;
}

bool readU64(const json::Value &obj, const char *key, uint64_t &out,
             bool required, std::string &error, const char *what)
{
    const json::Value *v = obj.get(key);
    if (!v) {
        if (required) {
            error = std::string(what) + " is missing " + key;
            return false;
        }
        out = 0;
        return true;
    }
    if (v->isNumber()) {
        if (v->number < 0 || v->number > 9.0e15) {
            error = std::string(what) + " has invalid " + key;
            return false;
        }
        out = static_cast<uint64_t>(v->number);
        return true;
    }
    if (v->isString() && !v->string.empty()) {
        char *end = nullptr;
        unsigned long long n = std::strtoull(v->string.c_str(), &end, 10);
        if (!end || *end != '\0') {
            error = std::string(what) + " has invalid " + key;
            return false;
        }
        out = static_cast<uint64_t>(n);
        return true;
    }
    error = std::string(what) + " has invalid " + key;
    return false;
}

std::string serializeReplay(const LiveReplayRef &replay)
{
    std::ostringstream out;
    out << "{\"collection\":" << json::quote(lowerCopy(replay.collection))
        << ",\"path\":" << json::quote(replay.path)
        << ",\"name\":" << json::quote(replay.name)
        << ",\"size\":" << replay.size
        << ",\"mime\":" << json::quote(replay.mime)
        << ",\"kind\":" << json::quote(replay.kind)
        << ",\"duration_ms\":" << replay.duration_ms
        << ",\"chunk_count\":" << replay.chunk_count
        << ",\"final_chunk_hash\":" << json::quote(replay.final_chunk_hash)
        << "}";
    return out.str();
}

bool parseReplay(const json::Value &obj, LiveReplayRef &out,
                 std::string &error)
{
    out = LiveReplayRef();
    if (!obj.isObject()) {
        error = "live replay reference must be an object";
        return false;
    }
    out.collection = lowerCopy(obj.getString("collection", ""));
    out.path = obj.getString("path", "");
    out.name = obj.getString("name", "");
    out.mime = obj.getString("mime", "");
    out.kind = obj.getString("kind", "video");
    out.final_chunk_hash = lowerCopy(obj.getString("final_chunk_hash", ""));
    out.present = !out.collection.empty();
    if (!out.present) {
        error = "live replay reference is missing collection";
        return false;
    }
    if (!catalog::isHex(out.collection, 64)) {
        error = "live replay collection must be 64 hex";
        return false;
    }
    if (!catalog::isSafeCollectionPath(out.path) || out.path.empty()) {
        error = "live replay path is unsafe";
        return false;
    }
    if (out.name.empty() || out.name.size() > 512 || out.mime.size() > 128 ||
        out.kind.size() > 32) {
        error = "invalid live replay metadata";
        return false;
    }
    if (!readU64(obj, "size", out.size, false, error, "live replay") ||
        !readU64(obj, "duration_ms", out.duration_ms, false, error,
                 "live replay") ||
        !readU64(obj, "chunk_count", out.chunk_count, false, error,
                 "live replay"))
        return false;
    if (!out.final_chunk_hash.empty() &&
        !catalog::isHex(out.final_chunk_hash, 64)) {
        error = "live replay final_chunk_hash must be 64 hex";
        return false;
    }
    return true;
}

bool validLiveStateName(const std::string &state)
{
    return state == "scheduled" || state == "live" || state == "ended" ||
           state == "cancelled" || state == "replay_removed";
}

bool writeFileAtomic(const std::filesystem::path &path,
                     const std::string &data, std::string &error)
{
    std::filesystem::path tmp = path;
    tmp += ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) {
            error = "cannot write " + tmp.string();
            return false;
        }
        f.write(data.data(), static_cast<std::streamsize>(data.size()));
        if (!f) {
            error = "failed writing " + tmp.string();
            return false;
        }
    }
    std::error_code ec;
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::filesystem::remove(tmp, ec);
        error = "cannot finalize " + path.string();
        return false;
    }
    return true;
}

} // namespace

bool parseLiveAudienceName(const std::string &name_in, LiveAudience &out,
                           std::string &error)
{
    error.clear();
    const std::string name = lowerCopy(name_in.empty() ? "anyone" : name_in);
    if (name == "anyone" || name == "nobody" || name == "followers" ||
        name == "following" || name == "followers+following" ||
        name == "friends") {
        peer::AudiencePolicy policy;
        if (!peer::parseAudiencePolicyName(name, policy, error)) {
            error = "invalid live audience policy";
            return false;
        }
        out.name = name;
        return true;
    }
    if (name == "contacts") {
        out.name = name;
        return true;
    }
    error = "unsupported live audience: " + name_in;
    return false;
}

bool liveAudienceAllows(const LiveAudience &audience,
                        const std::string &author,
                        const std::string &viewer, bool viewer_is_contact,
                        const std::vector<std::string> &proof_envelopes,
                        uint64_t now, peer::FollowStateLookup lookup,
                        void *lookup_ctx, std::string &error)
{
    error.clear();
    if (!catalog::isHex(author, 64) || !catalog::isHex(viewer, 64)) {
        error = "live audience requires valid author and viewer identities";
        return false;
    }
    if (lowerCopy(author) == lowerCopy(viewer))
        return true;
    const std::string name = lowerCopy(audience.name.empty() ? "anyone"
                                                             : audience.name);
    if (name == "anyone")
        return true;
    if (name == "nobody") {
        error = "live event audience is nobody";
        return false;
    }
    if (name == "contacts") {
        if (!viewer_is_contact) {
            error = "live event audience is contacts only";
            return false;
        }
        return true;
    }
    peer::AudiencePolicy policy;
    if (!peer::parseAudiencePolicyName(name, policy, error))
        return false;
    const std::string a = lowerCopy(author);
    const std::string v = lowerCopy(viewer);
    bool viewer_follows_author = false;
    bool author_follows_viewer = false;
    for (const std::string &raw : proof_envelopes) {
        peer::VerifiedFollowRecord verified;
        std::string perr;
        if (!peer::verifyFollowEnvelopeJson(raw, now, 300, verified, perr))
            continue;
        const peer::FollowRecord &r = verified.record;
        if (r.action != "follow")
            continue;
        if (lookup) {
            peer::FollowRecord latest;
            bool found = false;
            (void)lookup(lookup_ctx, r.follower, r.followee, latest, found);
            if (found && (latest.action != "follow" || latest.seq > r.seq))
                continue;
        }
        if (lowerCopy(r.follower) == v && lowerCopy(r.followee) == a)
            viewer_follows_author = true;
        if (lowerCopy(r.follower) == a && lowerCopy(r.followee) == v)
            author_follows_viewer = true;
    }
    peer::RelationState state;
    state.follower = viewer_follows_author;
    state.following = author_follows_viewer;
    state.friend_ = state.follower && state.following;
    if (!peer::audienceAllows(policy, state, false)) {
        error = "live event audience does not allow this viewer";
        return false;
    }
    return true;
}

bool validateLiveConfig(const LiveConfig &config, std::string &error)
{
    error.clear();
    if (config.version != 1) {
        error = "unsupported live configuration version";
        return false;
    }
    if (config.media != "video" && config.media != "audio") {
        error = "live media must be video or audio";
        return false;
    }
    LiveAudience audience;
    if (!parseLiveAudienceName(config.audience.name, audience, error))
        return false;
    if (config.chunk_ms < 100 || config.chunk_ms > 60000) {
        error = "live chunk_ms is out of range";
        return false;
    }
    if (config.codec.size() > 64) {
        error = "live codec name is too long";
        return false;
    }
    if (config.encryption != "none") {
        error = "encrypted live chunks are not enabled yet";
        return false;
    }
    return true;
}

bool parseLiveConfigExtra(const std::string &extra, LiveConfig &out,
                          bool &present, std::string &error)
{
    error.clear();
    present = false;
    out = LiveConfig();
    if (extra.empty())
        return true;
    json::Value root;
    if (!json::parse(extra, root) || !root.isObject()) {
        error = "post extra must be a JSON object";
        return false;
    }
    const json::Value *live = root.get("live");
    if (!live)
        return true;
    if (!live->isObject()) {
        error = "live post metadata must be an object";
        return false;
    }
    present = true;
    LiveConfig cfg;
    if (live->getInt("v", 0) != 1) {
        error = "unsupported live metadata version";
        return false;
    }
    cfg.media = lowerCopy(live->getString("media", "video"));
    if (cfg.media != "video" && cfg.media != "audio") {
        error = "live media must be video or audio";
        return false;
    }
    LiveAudience audience;
    if (!parseLiveAudienceName(live->getString("audience", "anyone"), audience,
                               error))
        return false;
    cfg.audience = audience;
    uint64_t chunk_ms = 0;
    if (!readU64(*live, "scheduled_at", cfg.scheduled_at, false, error,
                 "live metadata") ||
        !readU64(*live, "chunk_ms", chunk_ms, false, error,
                 "live metadata"))
        return false;
    cfg.chunk_ms = chunk_ms == 0 ? kDefaultLiveChunkMs
                                 : static_cast<uint32_t>(
                                       std::min<uint64_t>(chunk_ms, 60000));
    cfg.codec = live->getString("codec", "");
    if (cfg.codec.empty())
        cfg.codec = cfg.media == "audio" ? "webm-opus" : "webm-vp8-opus";
    cfg.encryption = lowerCopy(live->getString("encryption", "none"));
    if (!validateLiveConfig(cfg, error))
        return false;
    out = cfg;
    return true;
}

std::string buildLiveConfigExtra(const std::string &base_extra,
                                 const LiveConfig &config,
                                 std::string &error)
{
    error.clear();
    if (!validateLiveConfig(config, error))
        return std::string();
    json::Value root;
    if (!base_extra.empty()) {
        if (!json::parse(base_extra, root) || !root.isObject()) {
            error = "post extra must be a JSON object";
            return std::string();
        }
    } else {
        root.type = json::Type::Object;
    }
    json::Value live;
    live.type = json::Type::Object;
    auto setStr = [&](const char *key, const std::string &value) {
        json::Value v;
        v.type = json::Type::String;
        v.string = value;
        live.object[key] = std::move(v);
    };
    auto setNum = [&](const char *key, double value) {
        json::Value v;
        v.type = json::Type::Number;
        v.number = value;
        live.object[key] = std::move(v);
    };
    setNum("v", 1);
    setStr("media", config.media);
    setStr("audience", config.audience.name);
    setNum("scheduled_at", static_cast<double>(config.scheduled_at));
    setNum("chunk_ms", static_cast<double>(config.chunk_ms));
    setStr("codec", config.codec);
    setStr("encryption", config.encryption);
    root.object["live"] = std::move(live);
    return json::serialize(root);
}

bool validateLiveStateRecord(const LiveStateRecord &record, std::string &error)
{
    error.clear();
    if (record.version != 1) {
        error = "unsupported live state version";
        return false;
    }
    if (!catalog::isHex(record.event_id, 64) ||
        !catalog::isHex(record.author, 64)) {
        error = "live state event_id/author must be 64 hex";
        return false;
    }
    if (!validLiveStateName(record.state)) {
        error = "unsupported live state";
        return false;
    }
    if (record.seq == 0 || record.issued_at == 0) {
        error = "live state requires seq and issued_at";
        return false;
    }
    if (!record.media.empty() && record.media != "video" &&
        record.media != "audio") {
        error = "live state media must be video or audio";
        return false;
    }
    if (record.has_audience) {
        LiveAudience audience;
        if (!parseLiveAudienceName(record.audience.name, audience, error))
            return false;
    }
    if (record.reason.size() > 280) {
        error = "live state reason is too long";
        return false;
    }
    if (!record.final_chunk_hash.empty() &&
        !catalog::isHex(record.final_chunk_hash, 64)) {
        error = "live state final_chunk_hash must be 64 hex";
        return false;
    }
    if (record.replay.present) {
        if (record.state != "ended" &&
            !(record.state == "replay_removed" && record.replay_removed)) {
            error = "live replay is only valid in ended state";
            return false;
        }
        if (!catalog::isHex(record.replay.collection, 64) ||
            !catalog::isSafeCollectionPath(record.replay.path) ||
            record.replay.path.empty() || record.replay.name.empty() ||
            record.replay.mime.size() > 128 ||
            record.replay.kind.size() > 32) {
            error = "invalid live replay reference";
            return false;
        }
        if (record.replay.name.size() > 512) {
            error = "live replay name is too long";
            return false;
        }
        if (!record.replay.final_chunk_hash.empty() &&
            !catalog::isHex(record.replay.final_chunk_hash, 64)) {
            error = "invalid live replay final chunk hash";
            return false;
        }
    }
    if (record.state == "replay_removed" && !record.replay_removed) {
        error = "replay_removed state requires tombstone flag";
        return false;
    }
    return true;
}

std::string buildLiveStateExtra(const LiveStateRecord &record)
{
    std::ostringstream out;
    out << "{\"live_state\":{\"v\":1,\"event_id\":"
        << json::quote(lowerCopy(record.event_id))
        << ",\"author\":" << json::quote(lowerCopy(record.author))
        << ",\"state\":" << json::quote(record.state)
        << ",\"seq\":" << record.seq
        << ",\"issued_at\":" << record.issued_at
        << ",\"scheduled_at\":" << record.scheduled_at
        << ",\"started_at\":" << record.started_at
        << ",\"ended_at\":" << record.ended_at
        << ",\"replay_removed\":"
        << (record.replay_removed ? "true" : "false")
        << ",\"chunk_count\":" << record.chunk_count
        << ",\"final_chunk_hash\":" << json::quote(record.final_chunk_hash);
    if (!record.media.empty())
        out << ",\"media\":" << json::quote(record.media);
    if (record.has_audience)
        out << ",\"audience\":" << json::quote(record.audience.name);
    if (record.replay.present)
        out << ",\"replay\":" << serializeReplay(record.replay);
    if (!record.reason.empty())
        out << ",\"reason\":" << json::quote(record.reason);
    out << "}}";
    return out.str();
}

bool parseLiveStateExtra(const std::string &extra, LiveStateRecord &out,
                         bool &present, std::string &error)
{
    error.clear();
    present = false;
    out = LiveStateRecord();
    if (extra.empty())
        return true;
    json::Value root;
    if (!json::parse(extra, root) || !root.isObject()) {
        error = "live_state extra must be a JSON object";
        return false;
    }
    const json::Value *ls = root.get("live_state");
    if (!ls)
        return true;
    if (!ls->isObject()) {
        error = "live_state metadata must be an object";
        return false;
    }
    present = true;
    LiveStateRecord r;
    if (ls->getInt("v", 0) != 1) {
        error = "unsupported live_state version";
        return false;
    }
    r.event_id = lowerCopy(ls->getString("event_id", ""));
    r.author = lowerCopy(ls->getString("author", ""));
    r.state = lowerCopy(ls->getString("state", ""));
    r.media = lowerCopy(ls->getString("media", ""));
    r.final_chunk_hash = lowerCopy(ls->getString("final_chunk_hash", ""));
    r.reason = ls->getString("reason", "");
    r.replay_removed = ls->getBool("replay_removed", false);
    if (r.state == "replay_removed")
        r.replay_removed = true;
    if (const json::Value *aud = ls->get("audience")) {
        if (!aud->isString()) {
            error = "live_state audience must be a string";
            return false;
        }
        LiveAudience parsed;
        if (!parseLiveAudienceName(aud->string, parsed, error))
            return false;
        r.audience = parsed;
        r.has_audience = true;
    }
    if (!readU64(*ls, "seq", r.seq, true, error, "live_state") ||
        !readU64(*ls, "issued_at", r.issued_at, true, error, "live_state") ||
        !readU64(*ls, "scheduled_at", r.scheduled_at, false, error,
                 "live_state") ||
        !readU64(*ls, "started_at", r.started_at, false, error, "live_state") ||
        !readU64(*ls, "ended_at", r.ended_at, false, error, "live_state") ||
        !readU64(*ls, "chunk_count", r.chunk_count, false, error,
                 "live_state"))
        return false;
    if (const json::Value *rep = ls->get("replay")) {
        if (!parseReplay(*rep, r.replay, error))
            return false;
    }
    if (!validateLiveStateRecord(r, error))
        return false;
    out = std::move(r);
    return true;
}

LiveEffectiveState mergeLiveState(const std::string &event_id,
                                  const std::string &author,
                                  const LiveConfig &config,
                                  const std::vector<LiveStateRecord> &records)
{
    LiveEffectiveState effective;
    effective.configured = true;
    effective.config = config;
    effective.state = "scheduled";
    effective.scheduled_at = config.scheduled_at;
    const std::string rid = lowerCopy(event_id);
    const std::string ra = lowerCopy(author);
    std::vector<const LiveStateRecord *> sorted;
    for (const LiveStateRecord &r : records) {
        if (lowerCopy(r.event_id) == rid && lowerCopy(r.author) == ra)
            sorted.push_back(&r);
    }
    std::sort(sorted.begin(), sorted.end(),
              [](const LiveStateRecord *a, const LiveStateRecord *b) {
                  if (a->seq != b->seq)
                      return a->seq < b->seq;
                  return a->issued_at < b->issued_at;
              });
    for (const LiveStateRecord *r : sorted) {
        if (r->seq < effective.state_seq)
            continue;
        if (r->seq == effective.state_seq &&
            effective.state_seq != 0 && r->state == effective.state)
            continue;
        effective.state = r->state;
        effective.state_seq = r->seq;
        if (r->media == "video" || r->media == "audio")
            effective.config.media = r->media;
        if (r->has_audience)
            effective.config.audience = r->audience;
        if (r->scheduled_at)
            effective.scheduled_at = r->scheduled_at;
        if (r->started_at)
            effective.started_at = r->started_at;
        if (r->ended_at)
            effective.ended_at = r->ended_at;
        effective.chunk_count = r->chunk_count;
        if (!r->final_chunk_hash.empty())
            effective.final_chunk_hash = r->final_chunk_hash;
        effective.reason = r->reason;
        if (r->replay_removed) {
            effective.replay_removed = true;
            effective.replay = LiveReplayRef();
        } else if (r->replay.present) {
            effective.replay_removed = false;
            effective.replay = r->replay;
        }
    }
    return effective;
}

std::string effectiveLiveStateJson(const LiveEffectiveState &state)
{
    std::ostringstream out;
    out << "{\"configured\":" << (state.configured ? "true" : "false")
        << ",\"state\":" << json::quote(state.state)
        << ",\"seq\":" << state.state_seq
        << ",\"media\":" << json::quote(state.config.media)
        << ",\"audience\":" << json::quote(state.config.audience.name)
        << ",\"scheduled_at\":" << state.scheduled_at
        << ",\"started_at\":" << state.started_at
        << ",\"ended_at\":" << state.ended_at
        << ",\"replay_removed\":"
        << (state.replay_removed ? "true" : "false")
        << ",\"chunk_count\":" << state.chunk_count
        << ",\"chunk_ms\":" << state.config.chunk_ms
        << ",\"codec\":" << json::quote(state.config.codec)
        << ",\"encryption\":" << json::quote(state.config.encryption)
        << ",\"final_chunk_hash\":"
        << json::quote(state.final_chunk_hash)
        << ",\"reason\":" << json::quote(state.reason)
        << ",\"replay\":";
    if (state.replay.present)
        out << serializeReplay(state.replay);
    else
        out << "null";
    out << "}";
    return out.str();
}

std::string liveMimeForMedia(const std::string &media)
{
    return media == "audio" ? "audio/webm" : "video/webm";
}

bool liveMimeAllowed(const std::string &mime)
{
    return mime == "video/webm" || mime == "audio/webm" || mime == "audio/ogg" ||
           mime == "video/mp4" || mime == "audio/mp4";
}

std::string liveChunkPayload(const LiveChunk &chunk)
{
    std::string out = "peeria-live-chunk-v1\n";
    catalog::appendField(out, static_cast<int>(chunk.version));
    catalog::appendField(out, lowerCopy(chunk.event_id));
    catalog::appendField(out, lowerCopy(chunk.author));
    catalog::appendField(out, chunk.seq);
    catalog::appendField(out, chunk.ts);
    catalog::appendField(out, lowerCopy(chunk.prev_hash));
    catalog::appendField(out, chunk.final ? 1 : 0);
    catalog::appendField(out, chunk.mime);
    catalog::appendField(out, chunk.data);
    return out;
}

std::string computeLiveChunkHash(const LiveChunk &chunk)
{
    return catalog::sha256Hex(liveChunkPayload(chunk));
}

static bool validateLiveChunkFields(const LiveChunk &chunk, std::string &error)
{
    error.clear();
    if (chunk.version != 1) {
        error = "unsupported live chunk version";
        return false;
    }
    if (!catalog::isHex(chunk.event_id, 64) ||
        !catalog::isHex(chunk.author, 64)) {
        error = "live chunk event_id/author must be 64 hex";
        return false;
    }
    if (chunk.seq == 0 || chunk.ts == 0) {
        error = "live chunk requires seq and ts";
        return false;
    }
    if (!catalog::isHex(chunk.prev_hash, 64)) {
        error = "live chunk prev_hash must be 64 hex";
        return false;
    }
    if (!liveMimeAllowed(chunk.mime)) {
        error = "live chunk MIME type is not allowed";
        return false;
    }
    if (chunk.data.empty() || chunk.data.size() > kMaxLiveChunkBytes) {
        error = "live chunk data is empty or too large";
        return false;
    }
    if (chunk.auth.root_pk.empty() || chunk.auth.device_pk.empty() ||
        chunk.auth.device_cert.empty()) {
        error = "live chunk auth fields are incomplete";
        return false;
    }
    return true;
}

bool prepareLiveChunk(LiveChunk &chunk, std::string &signing_bytes,
                      std::string &error)
{
    signing_bytes.clear();
    chunk.version = 1;
    chunk.event_id = lowerCopy(chunk.event_id);
    chunk.author = lowerCopy(chunk.author);
    chunk.prev_hash = lowerCopy(chunk.prev_hash);
    if (!validateLiveChunkFields(chunk, error))
        return false;
    chunk.hash = computeLiveChunkHash(chunk);
    return catalog::envelopeSigningBytes(
        kChunkEnvelopeKind, liveChunkPayload(chunk), chunk.author,
        chunk.auth.root_pk, chunk.auth.device_pk, chunk.auth.device_cert,
        chunk.auth.root_chain, signing_bytes, error);
}

bool verifyLiveChunk(const LiveChunk &chunk, uint64_t now,
                     uint64_t skew_seconds, std::string &error)
{
    if (!validateLiveChunkFields(chunk, error))
        return false;
    if (!catalog::isHex(chunk.hash, 64)) {
        error = "live chunk hash is missing";
        return false;
    }
    if (computeLiveChunkHash(chunk) != chunk.hash) {
        error = "live chunk hash mismatch";
        return false;
    }
    if (chunk.ts > now + skew_seconds) {
        error = "live chunk timestamp is in the future";
        return false;
    }
    const std::string payload = liveChunkPayload(chunk);
    if (!catalog::verifyEnvelopePayload(
            kChunkEnvelopeKind, payload, chunk.author, chunk.auth.root_pk,
            chunk.auth.device_pk, chunk.auth.device_cert,
            chunk.auth.root_chain, chunk.auth.sig, "live", now, skew_seconds,
            error))
        return false;
    return true;
}

std::string buildLiveChunkJson(const LiveChunk &chunk)
{
    std::ostringstream out;
    out << "{\"v\":1,\"type\":\"live_chunk\",\"event_id\":"
        << json::quote(lowerCopy(chunk.event_id))
        << ",\"author\":" << json::quote(lowerCopy(chunk.author))
        << ",\"seq\":" << chunk.seq
        << ",\"ts\":" << chunk.ts
        << ",\"prev_hash\":" << json::quote(lowerCopy(chunk.prev_hash))
        << ",\"hash\":" << json::quote(lowerCopy(chunk.hash))
        << ",\"final\":" << (chunk.final ? "true" : "false")
        << ",\"mime\":" << json::quote(chunk.mime)
        << ",\"root_pk\":" << json::quote(chunk.auth.root_pk)
        << ",\"device_pk\":" << json::quote(chunk.auth.device_pk)
        << ",\"device_cert\":" << json::quote(chunk.auth.device_cert)
        << ",\"root_chain\":[";
    bool first = true;
    for (const std::string &tok : chunk.auth.root_chain) {
        if (!first) out << ",";
        first = false;
        out << json::quote(tok);
    }
    out << "],\"sig\":" << json::quote(chunk.auth.sig)
        << ",\"data\":";
    if (chunk.data.empty()) {
        out << "\"\"";
    } else {
        char *b64 = p2pp_base64url_encode(
            reinterpret_cast<const uint8_t *>(chunk.data.data()),
            chunk.data.size());
        if (!b64)
            return std::string();
        out << json::quote(b64);
        std::free(b64);
    }
    out << "}";
    return out.str();
}

bool parseLiveChunkJson(const std::string &raw, LiveChunk &out,
                        std::string &error)
{
    error.clear();
    json::Value root;
    if (!parseObject(raw, root, error, "live chunk"))
        return false;
    if (root.getInt("v", 0) != 1 ||
        root.getString("type", "live_chunk") != "live_chunk") {
        error = "unsupported live chunk format";
        return false;
    }
    LiveChunk chunk;
    chunk.event_id = lowerCopy(root.getString("event_id", ""));
    chunk.author = lowerCopy(root.getString("author", ""));
    if (!readU64(root, "seq", chunk.seq, true, error, "live chunk") ||
        !readU64(root, "ts", chunk.ts, true, error, "live chunk"))
        return false;
    chunk.prev_hash = lowerCopy(root.getString("prev_hash", ""));
    chunk.hash = lowerCopy(root.getString("hash", ""));
    chunk.final = root.getBool("final", false);
    chunk.mime = lowerCopy(root.getString("mime", ""));
    chunk.auth.root_pk = lowerCopy(root.getString("root_pk", ""));
    chunk.auth.device_pk = lowerCopy(root.getString("device_pk", ""));
    chunk.auth.device_cert = root.getString("device_cert", "");
    chunk.auth.sig = lowerCopy(root.getString("sig", ""));
    if (const json::Value *chain = root.get("root_chain")) {
        if (chain->isArray()) {
            for (const json::Value &v : chain->array)
                if (v.isString() && !v.string.empty())
                    chunk.auth.root_chain.push_back(v.string);
        }
    }
    const std::string encoded = root.getString("data", "");
    if (encoded.empty()) {
        error = "live chunk data is empty";
        return false;
    }
    uint8_t *decoded = nullptr;
    size_t decodedLen = 0;
    if (p2pp_base64url_decode(encoded.c_str(), &decoded, &decodedLen) != 0 ||
        !decoded) {
        error = "live chunk data encoding is invalid";
        return false;
    }
    if (decodedLen == 0 || decodedLen > kMaxLiveChunkBytes) {
        std::free(decoded);
        error = "live chunk data is empty or too large";
        return false;
    }
    chunk.data.assign(reinterpret_cast<const char *>(decoded), decodedLen);
    std::free(decoded);
    out = std::move(chunk);
    return true;
}

const char *liveWireTypeName(LiveWireType type)
{
    switch (type) {
    case LiveWireType::Announce: return "announce";
    case LiveWireType::Join: return "join";
    case LiveWireType::Deny: return "deny";
    case LiveWireType::Want: return "want";
    case LiveWireType::Chunk: return "chunk";
    case LiveWireType::Have: return "have";
    case LiveWireType::Stop: return "stop";
    }
    return "announce";
}

bool liveWireTypeFromName(const std::string &name, LiveWireType &out)
{
    if (name == "announce") { out = LiveWireType::Announce; return true; }
    if (name == "join") { out = LiveWireType::Join; return true; }
    if (name == "deny") { out = LiveWireType::Deny; return true; }
    if (name == "want") { out = LiveWireType::Want; return true; }
    if (name == "chunk") { out = LiveWireType::Chunk; return true; }
    if (name == "have") { out = LiveWireType::Have; return true; }
    if (name == "stop") { out = LiveWireType::Stop; return true; }
    return false;
}

bool isLiveWireFrame(const std::string &raw)
{
    const std::string prefix = std::string(kWireProtocol) + "\n";
    return raw.rfind(prefix, 0) == 0;
}

bool encodeLiveWireMessage(const LiveWireMessage &message, std::string &out,
                           std::string &error)
{
    error.clear();
    out.clear();
    json::Value root;
    root.type = json::Type::Object;
    auto setStr = [&](const char *key, const std::string &value) {
        json::Value v;
        v.type = json::Type::String;
        v.string = value;
        root.object[key] = std::move(v);
    };
    auto setNum = [&](const char *key, double value) {
        json::Value v;
        v.type = json::Type::Number;
        v.number = value;
        root.object[key] = std::move(v);
    };
    auto setBool = [&](const char *key, bool value) {
        json::Value v;
        v.type = json::Type::Bool;
        v.boolean = value;
        root.object[key] = std::move(v);
    };
    setNum("v", 1);
    setStr("type", liveWireTypeName(message.type));
    if (!message.event_id.empty())
        setStr("event_id", lowerCopy(message.event_id));
    if (!message.author.empty())
        setStr("author", lowerCopy(message.author));
    if (!message.media.empty())
        setStr("media", message.media);
    if (!message.audience.empty())
        setStr("audience", message.audience);
    if (message.scheduled_at)
        setNum("scheduled_at", static_cast<double>(message.scheduled_at));
    if (message.live)
        setBool("live", true);
    if (message.seq)
        setNum("seq", static_cast<double>(message.seq));
    if (message.ts)
        setNum("ts", static_cast<double>(message.ts));
    if (message.from_seq)
        setNum("from_seq", static_cast<double>(message.from_seq));
    if (message.max_chunks)
        setNum("max_chunks", static_cast<double>(message.max_chunks));
    if (message.has_replay)
        setStr("replay", serializeReplay(message.replay));
    if (message.replay_removed)
        setBool("replay_removed", true);
    if (message.active)
        setBool("active", true);
    if (!message.reason.empty())
        setStr("reason", message.reason);
    if (!message.have_ranges.empty()) {
        json::Value arr;
        arr.type = json::Type::Array;
        for (const auto &range : message.have_ranges) {
            json::Value pair;
            pair.type = json::Type::Array;
            json::Value a;
            a.type = json::Type::Number;
            a.number = static_cast<double>(range.first);
            pair.array.push_back(a);
            json::Value b;
            b.type = json::Type::Number;
            b.number = static_cast<double>(range.second);
            pair.array.push_back(b);
            arr.array.push_back(std::move(pair));
        }
        root.object["have_ranges"] = std::move(arr);
    }
    if (!message.proof_envelopes.empty()) {
        json::Value arr;
        arr.type = json::Type::Array;
        for (const std::string &proof : message.proof_envelopes) {
            json::Value v;
            v.type = json::Type::String;
            v.string = proof;
            arr.array.push_back(std::move(v));
        }
        root.object["proof_envelopes"] = std::move(arr);
    }
    if (message.has_chunk) {
        const std::string chunkJson = buildLiveChunkJson(message.chunk);
        if (chunkJson.empty()) {
            error = "failed to encode live chunk";
            return false;
        }
        setStr("chunk", chunkJson);
    }
    const std::string prefix = std::string(kWireProtocol) + "\n";
    out = prefix + json::serialize(root) + "\n";
    if (out.size() > 1024 * 1024) {
        error = "live wire frame is too large";
        out.clear();
        return false;
    }
    return true;
}

bool decodeLiveWireMessage(const std::string &raw, LiveWireMessage &out,
                           std::string &error)
{
    error.clear();
    out = LiveWireMessage();
    const std::string prefix = std::string(kWireProtocol) + "\n";
    if (raw.rfind(prefix, 0) != 0) {
        error = "not a live wire frame";
        return false;
    }
    json::Value root;
    if (!parseObject(raw.substr(prefix.size()), root, error, "live wire frame"))
        return false;
    if (root.getInt("v", 0) != 1) {
        error = "unsupported live wire version";
        return false;
    }
    if (!liveWireTypeFromName(root.getString("type", ""), out.type)) {
        error = "unknown live wire type";
        return false;
    }
    out.event_id = lowerCopy(root.getString("event_id", ""));
    out.author = lowerCopy(root.getString("author", ""));
    uint64_t max_chunks = 0;
    out.media = lowerCopy(root.getString("media", ""));
    out.audience = lowerCopy(root.getString("audience", ""));
    out.replay_removed = root.getBool("replay_removed", false);
    out.live = root.getBool("live", false);
    out.active = root.getBool("active", false);
    out.reason = root.getString("reason", "");
    if (!readU64(root, "scheduled_at", out.scheduled_at, false, error,
                 "live wire frame") ||
        !readU64(root, "seq", out.seq, false, error, "live wire frame") ||
        !readU64(root, "ts", out.ts, false, error, "live wire frame") ||
        !readU64(root, "from_seq", out.from_seq, false, error,
                 "live wire frame") ||
        !readU64(root, "max_chunks", max_chunks, false, error,
                 "live wire frame"))
        return false;
    out.max_chunks = static_cast<uint32_t>(
        std::min<uint64_t>(max_chunks, 1024));
    if (!out.event_id.empty() && !catalog::isHex(out.event_id, 64)) {
        error = "live wire event_id must be 64 hex";
        return false;
    }
    if (const json::Value *rep = root.get("replay")) {
        std::string rerr;
        if (rep->isString()) {
            json::Value rv;
            if (!json::parse(rep->string, rv) || !rv.isObject() ||
                !parseReplay(rv, out.replay, rerr)) {
                error = rerr.empty() ? "invalid live wire replay" : rerr;
                return false;
            }
        } else if (!parseReplay(*rep, out.replay, rerr)) {
            error = rerr;
            return false;
        }
        out.has_replay = true;
    }
    if (const json::Value *proofs = root.get("proof_envelopes")) {
        if (proofs->isArray()) {
            for (const json::Value &v : proofs->array) {
                if (!v.isString() || v.string.size() > 16 * 1024) {
                    error = "invalid live proof envelope";
                    return false;
                }
                if (out.proof_envelopes.size() >= kMaxReplayProofs) {
                    error = "too many live proof envelopes";
                    return false;
                }
                out.proof_envelopes.push_back(v.string);
            }
        }
    }
    if (const json::Value *ranges = root.get("have_ranges")) {
        if (ranges->isArray()) {
            for (const json::Value &v : ranges->array) {
                if (!v.isArray() || v.array.size() != 2 ||
                    !v.array[0].isNumber() || !v.array[1].isNumber()) {
                    error = "invalid live have_ranges";
                    return false;
                }
                const double a = v.array[0].number;
                const double b = v.array[1].number;
                if (a < 0 || b < a || b > 1e12) {
                    error = "invalid live have range bounds";
                    return false;
                }
                out.have_ranges.emplace_back(
                    static_cast<uint64_t>(a), static_cast<uint64_t>(b));
            }
        }
    }
    if (out.type == LiveWireType::Chunk || root.has("chunk")) {
        const std::string chunkRaw = root.getString("chunk", "");
        if (chunkRaw.empty() || !parseLiveChunkJson(chunkRaw, out.chunk, error))
            return false;
        out.has_chunk = true;
    }
    return true;
}

LiveChunkStore::LiveChunkStore(const std::string &dir) : data_dir(dir) {}

std::string LiveChunkStore::eventDir(const std::string &event_id) const
{
    if (data_dir.empty() || !catalog::isHex(event_id, 64))
        return std::string();
    return (std::filesystem::path(data_dir) / "live" / lowerCopy(event_id))
        .string();
}

bool LiveChunkStore::writeChunk(const LiveChunk &chunk, std::string &error) const
{
    error.clear();
    if (!catalog::isHex(chunk.event_id, 64) || chunk.seq == 0) {
        error = "invalid live chunk store key";
        return false;
    }
    const std::filesystem::path dir = eventDir(chunk.event_id);
    if (dir.empty()) {
        error = "live chunk store is not configured";
        return false;
    }
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec) {
        error = "cannot create live chunk directory";
        return false;
    }
    const std::string base = std::to_string(chunk.seq);
    const std::string raw = buildLiveChunkJson(chunk);
    if (raw.empty()) {
        error = "failed to encode live chunk";
        return false;
    }
    if (!writeFileAtomic(dir / (base + ".json"), raw, error))
        return false;
    if (!writeFileAtomic(dir / (base + ".bin"), chunk.data, error))
        return false;
    return true;
}

bool LiveChunkStore::readChunk(const std::string &event_id, uint64_t seq,
                               LiveChunk &out, std::string &error) const
{
    error.clear();
    const std::filesystem::path dir = eventDir(event_id);
    if (dir.empty()) {
        error = "live chunk store is not configured";
        return false;
    }
    const std::filesystem::path p =
        std::filesystem::path(dir) / (std::to_string(seq) + ".json");
    std::ifstream f(p, std::ios::binary);
    if (!f) {
        error = "live chunk not found";
        return false;
    }
    std::ostringstream ss;
    ss << f.rdbuf();
    return parseLiveChunkJson(ss.str(), out, error);
}

bool LiveChunkStore::readChunkPayload(const std::string &event_id, uint64_t seq,
                                      std::string &out, std::string &error) const
{
    error.clear();
    out.clear();
    const std::filesystem::path dir = eventDir(event_id);
    if (dir.empty()) {
        error = "live chunk store is not configured";
        return false;
    }
    const std::filesystem::path p =
        std::filesystem::path(dir) / (std::to_string(seq) + ".bin");
    std::ifstream f(p, std::ios::binary);
    if (!f) {
        error = "live chunk payload not found";
        return false;
    }
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}

std::vector<uint64_t> LiveChunkStore::listChunkSeqs(const std::string &event_id,
                                                     std::string &error) const
{
    error.clear();
    std::vector<uint64_t> seqs;
    const std::filesystem::path dir = eventDir(event_id);
    if (dir.empty())
        return seqs;
    std::error_code ec;
    if (!std::filesystem::is_directory(dir, ec))
        return seqs;
    for (const auto &entry : std::filesystem::directory_iterator(dir, ec)) {
        if (ec)
            break;
        if (!entry.is_regular_file(ec))
            continue;
        if (entry.path().extension() != ".json")
            continue;
        const std::string stem = entry.path().stem().string();
        if (stem.empty())
            continue;
        char *end = nullptr;
        unsigned long long n = std::strtoull(stem.c_str(), &end, 10);
        if (!end || *end != '\0' || n == 0)
            continue;
        seqs.push_back(static_cast<uint64_t>(n));
    }
    std::sort(seqs.begin(), seqs.end());
    return seqs;
}

uint64_t LiveChunkStore::chunkCount(const std::string &event_id) const
{
    std::string err;
    const std::vector<uint64_t> seqs = listChunkSeqs(event_id, err);
    uint64_t count = 0;
    for (uint64_t seq : seqs) {
        if (seq != count + 1)
            break;
        ++count;
    }
    return count;
}

uint64_t LiveChunkStore::totalBytes(const std::string &event_id) const
{
    uint64_t total = 0;
    const std::filesystem::path dir = eventDir(event_id);
    if (dir.empty())
        return 0;
    std::error_code ec;
    for (const auto &entry :
         std::filesystem::directory_iterator(dir, ec)) {
        if (ec)
            break;
        if (entry.is_regular_file(ec) &&
            entry.path().extension() == ".bin")
            total += entry.file_size(ec);
    }
    return total;
}

bool LiveChunkStore::assembleFile(const std::string &event_id,
                                  const std::string &output_path,
                                  uint64_t &total_bytes,
                                  std::string &error) const
{
    error.clear();
    total_bytes = 0;
    std::string lerr;
    const std::vector<uint64_t> seqs = listChunkSeqs(event_id, lerr);
    if (seqs.empty()) {
        error = "live event has no recorded chunks";
        return false;
    }
    std::ofstream out(output_path, std::ios::binary | std::ios::trunc);
    if (!out) {
        error = "cannot create replay file";
        return false;
    }
    uint64_t expected = 1;
    for (uint64_t seq : seqs) {
        if (seq != expected) {
            error = "live recording has a missing chunk";
            return false;
        }
        std::string payload;
        if (!readChunkPayload(event_id, seq, payload, error))
            return false;
        out.write(payload.data(), static_cast<std::streamsize>(payload.size()));
        if (!out) {
            error = "failed writing replay file";
            return false;
        }
        total_bytes += payload.size();
        ++expected;
    }
    out.close();
    return true;
}

bool LiveChunkStore::purgeEvent(const std::string &event_id,
                                std::string &error) const
{
    error.clear();
    const std::string dir = eventDir(event_id);
    if (dir.empty())
        return true;
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    if (ec) {
        error = "cannot purge live chunks: " + ec.message();
        return false;
    }
    return true;
}

} // namespace live
} // namespace peeria
