#ifndef PEERIA_COMMON_LIVE_EVENTS_H
#define PEERIA_COMMON_LIVE_EVENTS_H

#include "catalog_protocol.h"
#include "feed.h"
#include "peer_policy.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace peeria {
namespace live {

/* Live event protocol helpers shared by desktop, Android and Peeria Node.
   An event's id is the signed announcement post's feed entry id. Immutable
   configuration lives in the announcement's `extra.live` JSON object; state
   transitions are separate author-signed `live_state` feed entries merged by
   monotonic seq. */

constexpr const char *kStateEnvelopeKind = "peeria-live-state-v1";
constexpr const char *kChunkEnvelopeKind = "peeria-live-chunk-v1";
constexpr const char *kWireProtocol = "peeria-live-v1";
constexpr size_t kMaxLiveChunkBytes = 64 * 1024;
constexpr uint32_t kDefaultLiveChunkMs = 2000;
constexpr size_t kMaxReplayProofs = 4;

struct LiveAudience {
    /* anyone | contacts | followers | following | followers+following |
       friends | nobody */
    std::string name = "anyone";
};

bool parseLiveAudienceName(const std::string &name, LiveAudience &out,
                           std::string &error);
bool liveAudienceAllows(const LiveAudience &audience,
                        const std::string &author,
                        const std::string &viewer, bool viewer_is_contact,
                        const std::vector<std::string> &proof_envelopes,
                        uint64_t now, peer::FollowStateLookup lookup,
                        void *lookup_ctx, std::string &error);

struct LiveConfig {
    int version = 1;
    std::string media = "video"; /* video | audio */
    LiveAudience audience;
    uint64_t scheduled_at = 0; /* unix seconds; 0 = start immediately */
    uint32_t chunk_ms = kDefaultLiveChunkMs;
    std::string codec;     /* e.g. webm-vp8-opus, webm-opus */
    std::string encryption = "none"; /* AEAD chunks deferred to a later phase */
};

bool validateLiveConfig(const LiveConfig &config, std::string &error);
bool parseLiveConfigExtra(const std::string &extra, LiveConfig &out,
                          bool &present, std::string &error);
std::string buildLiveConfigExtra(const std::string &base_extra,
                                 const LiveConfig &config,
                                 std::string &error);

struct LiveReplayRef {
    bool present = false;
    std::string collection; /* 64 hex catalog collection id */
    std::string path;
    std::string name;
    uint64_t size = 0;
    std::string mime;
    std::string kind;
    uint64_t duration_ms = 0;
    uint64_t chunk_count = 0;
    std::string final_chunk_hash;
};

struct LiveStateRecord {
    int version = 1;
    std::string event_id; /* 64 hex = announcement post id */
    std::string author;   /* 64 hex identity */
    std::string state;    /* scheduled | live | ended | cancelled | replay_removed */
    uint64_t seq = 0;
    uint64_t issued_at = 0;
    uint64_t scheduled_at = 0;
    uint64_t started_at = 0;
    uint64_t ended_at = 0;
    std::string media;
    LiveAudience audience;
    bool has_audience = false;
    bool replay_removed = false;
    LiveReplayRef replay;
    uint64_t chunk_count = 0;
    std::string final_chunk_hash;
    std::string reason;
};

bool validateLiveStateRecord(const LiveStateRecord &record, std::string &error);
std::string buildLiveStateExtra(const LiveStateRecord &record);
bool parseLiveStateExtra(const std::string &extra, LiveStateRecord &out,
                         bool &present, std::string &error);

struct LiveEffectiveState {
    bool configured = false;
    LiveConfig config;
    std::string state = "scheduled";
    uint64_t state_seq = 0;
    uint64_t scheduled_at = 0;
    uint64_t started_at = 0;
    uint64_t ended_at = 0;
    LiveReplayRef replay;
    bool replay_removed = false;
    uint64_t chunk_count = 0;
    std::string final_chunk_hash;
    std::string reason;
};

LiveEffectiveState mergeLiveState(const std::string &event_id,
                                  const std::string &author,
                                  const LiveConfig &config,
                                  const std::vector<LiveStateRecord> &records);
std::string effectiveLiveStateJson(const LiveEffectiveState &state);

struct LiveChunk {
    int version = 1;
    std::string event_id; /* 64 hex */
    std::string author;   /* 64 hex */
    uint64_t seq = 0;
    uint64_t ts = 0;
    std::string prev_hash; /* 64 hex; zeros for seq 1 */
    std::string hash;      /* 64 hex SHA-256 of canonical chunk payload */
    bool final = false;
    std::string mime;
    std::string data;      /* bounded encoded chunk bytes */
    catalog::AuthFields auth;
};

std::string liveChunkPayload(const LiveChunk &chunk);
std::string computeLiveChunkHash(const LiveChunk &chunk);
bool prepareLiveChunk(LiveChunk &chunk, std::string &signing_bytes,
                      std::string &error);
bool verifyLiveChunk(const LiveChunk &chunk, uint64_t now,
                     uint64_t skew_seconds, std::string &error);
std::string buildLiveChunkJson(const LiveChunk &chunk);
bool parseLiveChunkJson(const std::string &raw, LiveChunk &out,
                        std::string &error);
std::string liveMimeForMedia(const std::string &media);
bool liveMimeAllowed(const std::string &mime);

enum class LiveWireType { Announce, Join, Deny, Want, Chunk, Have, Stop };

const char *liveWireTypeName(LiveWireType type);
bool liveWireTypeFromName(const std::string &name, LiveWireType &out);

struct LiveWireMessage {
    LiveWireType type = LiveWireType::Announce;
    std::string event_id;
    std::string author;
    std::string media;
    std::string audience;
    uint64_t scheduled_at = 0;
    bool live = false;
    uint64_t seq = 0;
    uint64_t ts = 0;
    uint64_t from_seq = 0;
    uint32_t max_chunks = 0;
    bool has_replay = false;
    LiveReplayRef replay;
    bool replay_removed = false;
    bool active = false;
    std::vector<std::pair<uint64_t, uint64_t>> have_ranges;
    std::vector<std::string> proof_envelopes;
    std::string reason;
    LiveChunk chunk;
    bool has_chunk = false;
};

bool isLiveWireFrame(const std::string &raw);
bool encodeLiveWireMessage(const LiveWireMessage &message, std::string &out,
                           std::string &error);
bool decodeLiveWireMessage(const std::string &raw, LiveWireMessage &out,
                           std::string &error);

/* Local chunk files live under <data_dir>/live/<event_id>/<seq>.json|.bin. */
struct LiveChunkStore {
    std::string data_dir;
    explicit LiveChunkStore(const std::string &dir = std::string());

    std::string eventDir(const std::string &event_id) const;
    bool writeChunk(const LiveChunk &chunk, std::string &error) const;
    bool readChunk(const std::string &event_id, uint64_t seq, LiveChunk &out,
                   std::string &error) const;
    bool readChunkPayload(const std::string &event_id, uint64_t seq,
                          std::string &out, std::string &error) const;
    std::vector<uint64_t> listChunkSeqs(const std::string &event_id,
                                        std::string &error) const;
    uint64_t chunkCount(const std::string &event_id) const;
    uint64_t totalBytes(const std::string &event_id) const;
    bool assembleFile(const std::string &event_id,
                      const std::string &output_path, uint64_t &total_bytes,
                      std::string &error) const;
    bool purgeEvent(const std::string &event_id, std::string &error) const;
};

} // namespace live
} // namespace peeria

#endif
