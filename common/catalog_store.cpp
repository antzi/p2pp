#include "catalog_store.h"
#include "hashtags.h"
#include "collection_content.h"
#include "json.h"
#include "moderation.h"
#include "post_update.h"
#include "live_events.h"
#include "channel_manifest.h"
#include "channel_block.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <ctime>

#include <sqlite3.h>

namespace peeria {
namespace catalog {

namespace {

/* Per-author/global row caps prevent signed spam or collector abuse from
   growing the catalog database without bound. */
constexpr uint64_t kMaxSegmentsPerAuthor = 4096;
constexpr uint64_t kMaxEntriesPerAuthor = 50000;
constexpr uint64_t kMaxCollectionsPerAuthor = 5000;
constexpr uint64_t kMaxPostActivityPerPost = 5000;
constexpr uint64_t kMaxPostActivityPerAuthor = 10000;
constexpr uint64_t kMaxPostActivityTotal = 200000;
constexpr uint64_t kMaxChannelEntriesPerAuthor = 2000;
constexpr uint64_t kMaxChannelEntriesTotal = 200000;

struct Stmt {
    sqlite3_stmt *stmt = nullptr;
    ~Stmt()
    {
        if (stmt)
            sqlite3_finalize(stmt);
    }
};

bool prepare(sqlite3 *db, const char *sql, Stmt &out, std::string &error)
{
    if (sqlite3_prepare_v2(db, sql, -1, &out.stmt, nullptr) != SQLITE_OK) {
        error = sqlite3_errmsg(db);
        return false;
    }
    return true;
}

void bindText(sqlite3_stmt *stmt, int idx, const std::string &value)
{
    sqlite3_bind_text(stmt, idx, value.c_str(),
                      static_cast<int>(value.size()), SQLITE_TRANSIENT);
}

std::string colText(sqlite3_stmt *stmt, int idx)
{
    const unsigned char *p = sqlite3_column_text(stmt, idx);
    return p ? std::string(reinterpret_cast<const char *>(p),
                           static_cast<size_t>(sqlite3_column_bytes(stmt, idx)))
             : std::string();
}

uint64_t colInt64(sqlite3_stmt *stmt, int idx)
{
    return static_cast<uint64_t>(sqlite3_column_int64(stmt, idx));
}

SegmentMeta readSegmentMeta(sqlite3_stmt *stmt)
{
    SegmentMeta meta;
    meta.id = colText(stmt, 0);
    meta.author = colText(stmt, 1);
    meta.first_seq = colInt64(stmt, 2);
    meta.last_seq = colInt64(stmt, 3);
    meta.prev_hash = colText(stmt, 4);
    meta.created_at = colInt64(stmt, 5);
    meta.size = colInt64(stmt, 6);
    meta.received_at = colInt64(stmt, 7);
    return meta;
}

bool loadEntryRawById(sqlite3 *db, const std::string &id, std::string &raw)
{
    raw.clear();
    for (const char *sql : {
             "SELECT raw FROM entries WHERE id = ? LIMIT 1;",
             "SELECT raw FROM pending_entries WHERE id = ? LIMIT 1;",
             "SELECT raw FROM channel_entries WHERE entry_id = ? LIMIT 1;",
         }) {
        Stmt sel;
        std::string err;
        if (!prepare(db, sql, sel, err))
            return false;
        bindText(sel.stmt, 1, id);
        if (sqlite3_step(sel.stmt) == SQLITE_ROW) {
            raw = colText(sel.stmt, 0);
            return true;
        }
    }
    return false;
}

struct StoredPostOverlayRow {
    std::string author;
    std::string action;
    uint64_t seq = 0;
    uint64_t issued_at = 0;
    std::string hashtags;
    bool discoverable = false;
    bool has_comment_policy = false;
    std::string comment_policy;
    std::string reason;
    std::string raw;
    bool exists = false;
};

bool loadPostOverlayRowLocked(sqlite3 *db, const std::string &post_id,
                              StoredPostOverlayRow &out, std::string &error)
{
    out = StoredPostOverlayRow();
    Stmt sel;
    if (!prepare(db,
                 "SELECT author, action, seq, issued_at, hashtags, discoverable, "
                 "has_comment_policy, comment_policy, reason, raw "
                 "FROM post_overlays WHERE post_id = ? LIMIT 1;",
                 sel, error))
        return false;
    bindText(sel.stmt, 1, post_id);
    int rc = sqlite3_step(sel.stmt);
    if (rc == SQLITE_ROW) {
        out.exists = true;
        out.author = colText(sel.stmt, 0);
        out.action = colText(sel.stmt, 1);
        out.seq = colInt64(sel.stmt, 2);
        out.issued_at = colInt64(sel.stmt, 3);
        out.hashtags = colText(sel.stmt, 4);
        out.discoverable = colInt64(sel.stmt, 5) != 0;
        out.has_comment_policy = colInt64(sel.stmt, 6) != 0;
        out.comment_policy = colText(sel.stmt, 7);
        out.reason = colText(sel.stmt, 8);
        out.raw = colText(sel.stmt, 9);
        return true;
    }
    if (rc == SQLITE_DONE)
        return true;
    error = sqlite3_errmsg(db);
    return false;
}

std::vector<std::string> splitOverlayTags(const std::string &joined)
{
    std::vector<std::string> tags;
    size_t start = 0;
    while (start < joined.size()) {
        size_t end = joined.find(' ', start);
        if (end == std::string::npos)
            end = joined.size();
        if (end > start)
            tags.push_back(joined.substr(start, end - start));
        start = end + 1;
    }
    return tags;
}

std::string joinOverlayTags(const std::vector<std::string> &tags)
{
    std::string out;
    for (const std::string &tag : tags) {
        if (out.empty())
            out = tag;
        else {
            out.push_back(' ');
            out += tag;
        }
    }
    return out;
}

bool computeEffectivePostMetadataLocked(sqlite3 *db, const FeedEntry &entry,
                                        PostMetadata &out, bool &retracted,
                                        bool *overlay_updated,
                                        std::string &error)
{
    out = PostMetadata();
    retracted = false;
    if (overlay_updated)
        *overlay_updated = false;
    if (!entry.extra.empty() &&
        !parsePostMetadataExtra(entry.extra, out, error))
        return false;
    StoredPostOverlayRow overlay;
    if (!loadPostOverlayRowLocked(db, entry.id, overlay, error))
        return false;
    if (!overlay.exists)
        return true;
    if (overlay.action == "retract") {
        retracted = true;
        return true;
    }
    if (overlay.action == "update") {
        out.hashtags = splitOverlayTags(overlay.hashtags);
        out.has_discoverable = true;
        out.discoverable = overlay.discoverable;
        if (overlay.has_comment_policy) {
            peer::AudiencePolicy policy;
            if (!peer::parseAudiencePolicyName(overlay.comment_policy, policy,
                                               error))
                return false;
            out.has_comment_policy = true;
            out.comment_policy = policy;
        }
        if (overlay_updated)
            *overlay_updated = true;
    }
    return true;
}

bool loadChannelModerationStateLocked(sqlite3 *db, const std::string &tag,
                                      std::vector<std::string> &hidden_posts,
                                      std::vector<std::string> &banned_authors,
                                      std::string &error)
{
    hidden_posts.clear();
    banned_authors.clear();
    {
        Stmt sel;
        if (!prepare(db,
                     "SELECT post_id, action FROM channel_actions "
                     "WHERE channel_tag = ? AND post_id != '' "
                     "AND action IN ('hide_post','unhide_post') "
                     "ORDER BY post_id ASC, issued_at DESC, seq DESC, "
                     "rowid DESC;",
                     sel, error))
            return false;
        bindText(sel.stmt, 1, tag);
        std::string last_post;
        while (true) {
            int rc = sqlite3_step(sel.stmt);
            if (rc == SQLITE_ROW) {
                const std::string post_id = colText(sel.stmt, 0);
                if (post_id == last_post)
                    continue;
                last_post = post_id;
                if (colText(sel.stmt, 1) == "hide_post")
                    hidden_posts.push_back(post_id);
            } else if (rc == SQLITE_DONE) {
                break;
            } else {
                error = sqlite3_errmsg(db);
                return false;
            }
        }
    }
    {
        Stmt sel;
        if (!prepare(db,
                     "SELECT target_author, action FROM channel_actions "
                     "WHERE channel_tag = ? AND target_author != '' "
                     "AND action IN ('ban_author','unban_author') "
                     "ORDER BY target_author ASC, issued_at DESC, seq DESC, "
                     "rowid DESC;",
                     sel, error))
            return false;
        bindText(sel.stmt, 1, tag);
        std::string last_author;
        while (true) {
            int rc = sqlite3_step(sel.stmt);
            if (rc == SQLITE_ROW) {
                const std::string author = colText(sel.stmt, 0);
                if (author == last_author)
                    continue;
                last_author = author;
                if (colText(sel.stmt, 1) == "ban_author")
                    banned_authors.push_back(author);
            } else if (rc == SQLITE_DONE) {
                break;
            } else {
                error = sqlite3_errmsg(db);
                return false;
            }
        }
    }
    return true;
}

bool loadChannelBlockedTargetsLocked(sqlite3 *db, const std::string &owner,
                                     std::vector<std::string> &blocked_tags,
                                     std::vector<std::string> &blocked_authors,
                                     std::string &error)
{
    blocked_tags.clear();
    blocked_authors.clear();
    if (owner.empty())
        return true;
    Stmt sel;
    if (!prepare(db,
                 "SELECT target_type, target FROM channel_blocks "
                 "WHERE owner = ? AND action = 'block' "
                 "ORDER BY target_type ASC, target ASC;",
                 sel, error))
        return false;
    bindText(sel.stmt, 1, owner);
    while (true) {
        int rc = sqlite3_step(sel.stmt);
        if (rc == SQLITE_ROW) {
            const std::string type = colText(sel.stmt, 0);
            const std::string target = colText(sel.stmt, 1);
            if (type == "tag")
                blocked_tags.push_back(target);
            else if (type == "author")
                blocked_authors.push_back(target);
        } else if (rc == SQLITE_DONE) {
            break;
        } else {
            error = sqlite3_errmsg(db);
            return false;
        }
    }
    return true;
}

bool lookupFollowStateCb(void *ctx, const std::string &follower,
                         const std::string &followee, peer::FollowRecord &latest,
                         bool &found)
{
    found = false;
    sqlite3 *db = static_cast<sqlite3 *>(ctx);
    Stmt sel;
    std::string err;
    if (!prepare(db,
                 "SELECT seq, action FROM follow_records "
                 "WHERE follower = ? AND followee = ?;",
                 sel, err))
        return false;
    bindText(sel.stmt, 1, follower);
    bindText(sel.stmt, 2, followee);
    if (sqlite3_step(sel.stmt) == SQLITE_ROW) {
        found = true;
        latest = peer::FollowRecord();
        latest.follower = follower;
        latest.followee = followee;
        latest.seq = colInt64(sel.stmt, 0);
        latest.action = colText(sel.stmt, 1);
    }
    return true;
}

bool upsertFollowRecordLocked(sqlite3 *db, const std::string &follower_in,
                              const std::string &followee_in, uint64_t seq,
                              const std::string &action,
                              const std::string &raw, uint64_t now,
                              bool &changed, std::string &error)
{
    error.clear();
    changed = false;
    const std::string follower = [&]() {
        std::string v = follower_in;
        std::transform(v.begin(), v.end(), v.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        return v;
    }();
    const std::string followee = [&]() {
        std::string v = followee_in;
        std::transform(v.begin(), v.end(), v.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        return v;
    }();
    Stmt sel;
    if (!prepare(db,
                 "SELECT seq, action FROM follow_records "
                 "WHERE follower = ? AND followee = ?;",
                 sel, error))
        return false;
    bindText(sel.stmt, 1, follower);
    bindText(sel.stmt, 2, followee);
    int rc = sqlite3_step(sel.stmt);
    if (rc == SQLITE_ROW) {
        const uint64_t existing_seq = colInt64(sel.stmt, 0);
        const std::string existing_action = colText(sel.stmt, 1);
        if (existing_seq > seq) {
            error = "stale follow record (lower sequence)";
            return false;
        }
        if (existing_seq == seq) {
            if (existing_action != action) {
                error = "conflicting follow record at same sequence";
                return false;
            }
            return true;
        }
    } else if (rc != SQLITE_DONE) {
        error = sqlite3_errmsg(db);
        return false;
    }
    Stmt ins;
    if (!prepare(db,
                 "INSERT INTO follow_records(follower, followee, seq, action, "
                 "raw, updated_at) VALUES(?, ?, ?, ?, ?, ?) "
                 "ON CONFLICT(follower, followee) DO UPDATE SET "
                 "seq = excluded.seq, action = excluded.action, "
                 "raw = excluded.raw, updated_at = excluded.updated_at;",
                 ins, error))
        return false;
    bindText(ins.stmt, 1, follower);
    bindText(ins.stmt, 2, followee);
    sqlite3_bind_int64(ins.stmt, 3, static_cast<sqlite3_int64>(seq));
    bindText(ins.stmt, 4, action);
    bindText(ins.stmt, 5, raw);
    sqlite3_bind_int64(ins.stmt, 6, static_cast<sqlite3_int64>(now));
    if (sqlite3_step(ins.stmt) != SQLITE_DONE) {
        error = sqlite3_errmsg(db);
        return false;
    }
    changed = true;
    return true;
}

bool moderationAllowsCommentLocked(sqlite3 *db, const std::string &post_author,
                                   const std::string &post_id,
                                   const std::string &activity_id,
                                   const std::string &commenter,
                                   std::string &error)
{
    auto latestAction = [&](const std::string &sql,
                            const std::vector<std::string> &params)
        -> std::string {
        Stmt sel;
        std::string qerr;
        if (!prepare(db, sql.c_str(), sel, qerr))
            return std::string();
        for (size_t i = 0; i < params.size(); ++i)
            bindText(sel.stmt, static_cast<int>(i + 1), params[i]);
        if (sqlite3_step(sel.stmt) == SQLITE_ROW)
            return colText(sel.stmt, 0);
        return std::string();
    };
    const std::string comment_action = latestAction(
        "SELECT action FROM moderation_actions "
        "WHERE post_id = ? AND activity_id = ? "
        "AND action IN ('hide_comment','unhide_comment') "
        "ORDER BY issued_at DESC, seq DESC, rowid DESC LIMIT 1;",
        {post_id, activity_id});
    if (comment_action == "hide_comment") {
        error = "comment hidden by moderation";
        return false;
    }
    const std::string global_ban = latestAction(
        "SELECT action FROM moderation_actions "
        "WHERE author = ? AND target_author = ? AND post_id = '' "
        "AND action IN ('ban_author','unban_author') "
        "ORDER BY issued_at DESC, seq DESC, rowid DESC LIMIT 1;",
        {post_author, commenter});
    if (global_ban == "ban_author") {
        error = "comment author banned by moderation";
        return false;
    }
    const std::string post_ban = latestAction(
        "SELECT action FROM moderation_actions "
        "WHERE author = ? AND target_author = ? AND post_id = ? "
        "AND action IN ('ban_author','unban_author') "
        "ORDER BY issued_at DESC, seq DESC, rowid DESC LIMIT 1;",
        {post_author, commenter, post_id});
    if (post_ban == "ban_author") {
        error = "comment author banned by moderation";
        return false;
    }
    {
        Stmt sel;
        std::string qerr;
        if (prepare(db,
                    "SELECT action FROM user_bans "
                    "WHERE owner = ? AND target = ? AND scope IN ('all','comments') "
                    "ORDER BY issued_at DESC, seq DESC, rowid DESC LIMIT 1;",
                    sel, qerr)) {
            bindText(sel.stmt, 1, post_author);
            bindText(sel.stmt, 2, commenter);
            if (sqlite3_step(sel.stmt) == SQLITE_ROW &&
                colText(sel.stmt, 0) == "ban") {
                error = "comment author blocked by signed user ban";
                return false;
            }
        }
    }
    return true;
}

bool verifyCommentAllowedLocked(sqlite3 *db, const std::string &post_id,
                                const PostActivity &activity, uint64_t now,
                                bool store_proofs, std::string &error)
{
    error.clear();
    if (activity.kind != "comment")
        return true;
    std::string target_raw;
    if (!loadEntryRawById(db, post_id, target_raw))
        return true; /* target not held locally; keep for later validation */
    FeedEntry target;
    std::string perr;
    if (!parseFeedEntryJson(target_raw, target, perr))
        return true;
    PostMetadata meta;
    bool retracted = false;
    if (!computeEffectivePostMetadataLocked(db, target, meta, retracted,
                                            nullptr, perr)) {
        error = perr;
        return false;
    }
    if (retracted) {
        error = "post has been retracted";
        return false;
    }
    std::vector<std::string> proofs;
    if (!peer::parseCommentProofs(activity.extra, proofs, error))
        return false;
    if (store_proofs) {
        for (const std::string &raw : proofs) {
            peer::VerifiedFollowRecord verified;
            std::string verr;
            if (!peer::verifyFollowEnvelopeJson(raw, now, 300, verified, verr))
                continue;
            bool changed = false;
            std::string uerr;
            (void)upsertFollowRecordLocked(db, verified.record.follower,
                                           verified.record.followee,
                                           verified.record.seq,
                                           verified.record.action,
                                           verified.raw_envelope, now, changed,
                                           uerr);
        }
    }
    if (!peer::verifyCommentPolicy(meta.comment_policy,
                                   !meta.has_comment_policy, target.author,
                                   activity.author, proofs, now, 300,
                                   lookupFollowStateCb, db, error))
        return false;
    return moderationAllowsCommentLocked(db, target.author, post_id,
                                         activity.id, activity.author, error);
}

} // namespace

CatalogStore::CatalogStore(const std::string &path)
{
    if (sqlite3_open_v2(path.c_str(), &m_db,
                        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) !=
        SQLITE_OK) {
        m_error = m_db ? sqlite3_errmsg(m_db) : "cannot open catalog database";
        if (m_db) {
            sqlite3_close(m_db);
            m_db = nullptr;
        }
        return;
    }
    sqlite3_busy_timeout(m_db, 5000);
    std::string err;
    exec("PRAGMA journal_mode=WAL;", err);
    exec("PRAGMA synchronous=NORMAL;", err);
    exec("PRAGMA foreign_keys=ON;", err);
    if (!initSchema()) {
        sqlite3_close(m_db);
        m_db = nullptr;
        return;
    }
    m_init_ok = true;
}

CatalogStore::~CatalogStore()
{
    if (m_db)
        sqlite3_close(m_db);
}

bool CatalogStore::exec(const char *sql, std::string &error)
{
    char *msg = nullptr;
    if (sqlite3_exec(m_db, sql, nullptr, nullptr, &msg) != SQLITE_OK) {
        error = msg ? msg : "sqlite error";
        if (msg)
            sqlite3_free(msg);
        return false;
    }
    return true;
}

bool CatalogStore::initSchema()
{
    const char *schema =
        "CREATE TABLE IF NOT EXISTS catalog_meta ("
        "  key TEXT PRIMARY KEY, value TEXT NOT NULL);"
        "CREATE TABLE IF NOT EXISTS feeds ("
        "  author TEXT PRIMARY KEY,"
        "  head_seq INTEGER NOT NULL DEFAULT 0,"
        "  head_segment TEXT NOT NULL DEFAULT '',"
        "  next_seq INTEGER NOT NULL DEFAULT 0,"
        "  updated_at INTEGER NOT NULL DEFAULT 0);"
        "CREATE TABLE IF NOT EXISTS segments ("
        "  id TEXT PRIMARY KEY,"
        "  author TEXT NOT NULL,"
        "  first_seq INTEGER NOT NULL,"
        "  last_seq INTEGER NOT NULL,"
        "  prev_hash TEXT NOT NULL,"
        "  created_at INTEGER NOT NULL,"
        "  raw TEXT NOT NULL,"
        "  size INTEGER NOT NULL,"
        "  received_at INTEGER NOT NULL,"
        "  UNIQUE(author, first_seq),"
        "  UNIQUE(author, last_seq));"
        "CREATE INDEX IF NOT EXISTS idx_segments_author ON segments(author, first_seq);"
        "CREATE TABLE IF NOT EXISTS entries ("
        "  author TEXT NOT NULL,"
        "  seq INTEGER NOT NULL,"
        "  id TEXT NOT NULL,"
        "  kind TEXT NOT NULL,"
        "  ts INTEGER NOT NULL,"
        "  raw TEXT NOT NULL,"
        "  received_at INTEGER NOT NULL,"
        "  PRIMARY KEY(author, seq),"
        "  UNIQUE(author, id));"
        "CREATE INDEX IF NOT EXISTS idx_entries_ts ON entries(ts DESC, id DESC);"
        "CREATE INDEX IF NOT EXISTS idx_entries_kind_ts ON entries(kind, ts DESC, id DESC);"
        "CREATE INDEX IF NOT EXISTS idx_entries_author_ts ON entries(author, ts DESC, id DESC);"
        "CREATE TABLE IF NOT EXISTS pending_entries ("
        "  author TEXT NOT NULL,"
        "  seq INTEGER NOT NULL,"
        "  id TEXT NOT NULL,"
        "  kind TEXT NOT NULL,"
        "  ts INTEGER NOT NULL,"
        "  raw TEXT NOT NULL,"
        "  created_at INTEGER NOT NULL,"
        "  PRIMARY KEY(author, seq));"
        "CREATE INDEX IF NOT EXISTS idx_pending_entries_author_seq "
        "  ON pending_entries(author, seq);"
        "CREATE TABLE IF NOT EXISTS post_activity ("
        "  id TEXT PRIMARY KEY,"
        "  post_id TEXT NOT NULL,"
        "  parent_id TEXT NOT NULL DEFAULT '',"
        "  author TEXT NOT NULL,"
        "  kind TEXT NOT NULL,"
        "  ts INTEGER NOT NULL,"
        "  raw TEXT NOT NULL,"
        "  received_at INTEGER NOT NULL);"
        "CREATE INDEX IF NOT EXISTS idx_post_activity_post "
        "  ON post_activity(post_id, ts ASC, id ASC);"
        "CREATE TABLE IF NOT EXISTS post_activity_peers ("
        "  post_id TEXT NOT NULL,"
        "  peer_pk TEXT NOT NULL,"
        "  last_seen INTEGER NOT NULL,"
        "  PRIMARY KEY(post_id, peer_pk));"
        "CREATE TABLE IF NOT EXISTS post_activity_retractions ("
        "  target_id TEXT PRIMARY KEY,"
        "  post_id TEXT NOT NULL,"
        "  author TEXT NOT NULL,"
        "  retract_id TEXT NOT NULL,"
        "  ts INTEGER NOT NULL,"
        "  reason TEXT NOT NULL DEFAULT '');"
        "CREATE INDEX IF NOT EXISTS idx_post_activity_retractions_post "
        "  ON post_activity_retractions(post_id);"
        "CREATE TABLE IF NOT EXISTS collections ("
        "  id TEXT PRIMARY KEY,"
        "  author TEXT NOT NULL,"
        "  infohash TEXT NOT NULL,"
        "  title TEXT NOT NULL DEFAULT '',"
        "  ts INTEGER NOT NULL,"
        "  block_size INTEGER NOT NULL,"
        "  total_size INTEGER NOT NULL,"
        "  manifest_raw TEXT NOT NULL,"
        "  received_at INTEGER NOT NULL);"
        "CREATE INDEX IF NOT EXISTS idx_collections_author ON collections(author, ts DESC, id DESC);"
        "CREATE TABLE IF NOT EXISTS collection_files ("
        "  collection_id TEXT NOT NULL,"
        "  path TEXT NOT NULL,"
        "  name TEXT NOT NULL,"
        "  size INTEGER NOT NULL,"
        "  mime TEXT NOT NULL,"
        "  kind TEXT NOT NULL,"
        "  offset INTEGER NOT NULL,"
        "  block_start INTEGER NOT NULL,"
        "  block_end INTEGER NOT NULL,"
        "  PRIMARY KEY(collection_id, path),"
        "  FOREIGN KEY(collection_id) REFERENCES collections(id));"
        "CREATE TABLE IF NOT EXISTS collection_block_hashes ("
        "  collection_id TEXT PRIMARY KEY,"
        "  raw TEXT NOT NULL,"
        "  block_count INTEGER NOT NULL,"
        "  received_at INTEGER NOT NULL,"
        "  FOREIGN KEY(collection_id) REFERENCES collections(id));"
        "CREATE TABLE IF NOT EXISTS collection_sources ("
        "  collection_id TEXT NOT NULL,"
        "  path TEXT NOT NULL,"
        "  source_path TEXT NOT NULL,"
        "  PRIMARY KEY(collection_id, path),"
        "  FOREIGN KEY(collection_id) REFERENCES collections(id));"
        "CREATE TABLE IF NOT EXISTS collection_have_blocks ("
        "  collection_id TEXT NOT NULL,"
        "  block_index INTEGER NOT NULL,"
        "  PRIMARY KEY(collection_id, block_index),"
        "  FOREIGN KEY(collection_id) REFERENCES collections(id));"
        "CREATE TABLE IF NOT EXISTS collection_pins ("
        "  collection_id TEXT PRIMARY KEY,"
        "  pinned_at INTEGER NOT NULL,"
        "  FOREIGN KEY(collection_id) REFERENCES collections(id));"
        "CREATE TABLE IF NOT EXISTS collection_public_exports ("
        "  collection_id TEXT PRIMARY KEY,"
        "  infohash TEXT NOT NULL,"
        "  webseed_url TEXT NOT NULL,"
        "  exported_at INTEGER NOT NULL,"
        "  format TEXT NOT NULL DEFAULT 'v1',"
        "  infohash_v1 TEXT NOT NULL DEFAULT '',"
        "  infohash_v2 TEXT NOT NULL DEFAULT '',"
        "  FOREIGN KEY(collection_id) REFERENCES collections(id));"
        "CREATE TABLE IF NOT EXISTS hashtags ("
        "  tag TEXT NOT NULL,"
        "  entry_id TEXT NOT NULL,"
        "  author TEXT NOT NULL,"
        "  ts INTEGER NOT NULL,"
        "  kind TEXT NOT NULL,"
        "  discoverable INTEGER NOT NULL DEFAULT 0,"
        "  PRIMARY KEY(tag, entry_id));"
        "CREATE INDEX IF NOT EXISTS idx_hashtags_tag_ts "
        "  ON hashtags(tag, ts DESC, entry_id DESC);"
        "CREATE INDEX IF NOT EXISTS idx_hashtags_discoverable "
        "  ON hashtags(discoverable, tag, ts DESC);"
        "CREATE VIRTUAL TABLE IF NOT EXISTS entries_fts USING fts5("
        "  entry_id UNINDEXED, author UNINDEXED, kind UNINDEXED, ts UNINDEXED,"
        "  text, tags, tokenize='unicode61 remove_diacritics 2');"
        "CREATE VIRTUAL TABLE IF NOT EXISTS post_activity_fts USING fts5("
        "  activity_id UNINDEXED, post_id UNINDEXED, author UNINDEXED,"
        "  kind UNINDEXED, ts UNINDEXED, text,"
        "  tokenize='unicode61 remove_diacritics 2');"
        "CREATE VIRTUAL TABLE IF NOT EXISTS collections_fts USING fts5("
        "  collection_id UNINDEXED, author UNINDEXED, ts UNINDEXED,"
        "  title, files, tokenize='unicode61 remove_diacritics 2');"
        "CREATE TABLE IF NOT EXISTS follow_records ("
        "  follower TEXT NOT NULL,"
        "  followee TEXT NOT NULL,"
        "  seq INTEGER NOT NULL,"
        "  action TEXT NOT NULL,"
        "  raw TEXT NOT NULL,"
        "  updated_at INTEGER NOT NULL,"
        "  PRIMARY KEY(follower, followee));"
        "CREATE TABLE IF NOT EXISTS channel_entries ("
        "  entry_id TEXT PRIMARY KEY,"
        "  author TEXT NOT NULL,"
        "  ts INTEGER NOT NULL,"
        "  raw TEXT NOT NULL,"
        "  source TEXT NOT NULL DEFAULT '',"
        "  received_at INTEGER NOT NULL);"
        "CREATE INDEX IF NOT EXISTS idx_channel_entries_ts "
        "  ON channel_entries(ts DESC, entry_id DESC);"
        "CREATE TABLE IF NOT EXISTS moderation_grants ("
        "  grant_id TEXT PRIMARY KEY,"
        "  delegator TEXT NOT NULL,"
        "  moderator TEXT NOT NULL,"
        "  scope TEXT NOT NULL,"
        "  post_id TEXT NOT NULL DEFAULT '',"
        "  issued_at INTEGER NOT NULL,"
        "  expires_at INTEGER NOT NULL DEFAULT 0,"
        "  seq INTEGER NOT NULL,"
        "  raw TEXT NOT NULL,"
        "  updated_at INTEGER NOT NULL);"
        "CREATE TABLE IF NOT EXISTS moderation_revokes ("
        "  grant_id TEXT PRIMARY KEY,"
        "  delegator TEXT NOT NULL,"
        "  issued_at INTEGER NOT NULL,"
        "  seq INTEGER NOT NULL,"
        "  raw TEXT NOT NULL,"
        "  updated_at INTEGER NOT NULL);"
        "CREATE TABLE IF NOT EXISTS moderation_actions ("
        "  id TEXT PRIMARY KEY,"
        "  action TEXT NOT NULL,"
        "  author TEXT NOT NULL,"
        "  actor TEXT NOT NULL,"
        "  post_id TEXT NOT NULL DEFAULT '',"
        "  activity_id TEXT NOT NULL DEFAULT '',"
        "  target_author TEXT NOT NULL DEFAULT '',"
        "  issued_at INTEGER NOT NULL,"
        "  seq INTEGER NOT NULL,"
        "  raw TEXT NOT NULL,"
        "  received_at INTEGER NOT NULL);"
        "CREATE INDEX IF NOT EXISTS idx_moderation_actions_post "
        "  ON moderation_actions(post_id, activity_id, author, target_author);"
        "CREATE TABLE IF NOT EXISTS user_bans ("
        "  id TEXT PRIMARY KEY,"
        "  owner TEXT NOT NULL,"
        "  target TEXT NOT NULL,"
        "  action TEXT NOT NULL,"
        "  scope TEXT NOT NULL,"
        "  issued_at INTEGER NOT NULL,"
        "  seq INTEGER NOT NULL,"
        "  raw TEXT NOT NULL,"
        "  received_at INTEGER NOT NULL);"
        "CREATE INDEX IF NOT EXISTS idx_user_bans_owner_target "
        "  ON user_bans(owner, target, scope, issued_at DESC, seq DESC);"
        "CREATE TABLE IF NOT EXISTS post_overlays ("
        "  post_id TEXT PRIMARY KEY,"
        "  author TEXT NOT NULL,"
        "  action TEXT NOT NULL,"
        "  seq INTEGER NOT NULL,"
        "  issued_at INTEGER NOT NULL,"
        "  hashtags TEXT NOT NULL DEFAULT '',"
        "  discoverable INTEGER NOT NULL DEFAULT 0,"
        "  has_comment_policy INTEGER NOT NULL DEFAULT 0,"
        "  comment_policy TEXT NOT NULL DEFAULT '',"
        "  reason TEXT NOT NULL DEFAULT '',"
        "  raw TEXT NOT NULL,"
        "  received_at INTEGER NOT NULL);"
        "CREATE TABLE IF NOT EXISTS live_states ("
        "  event_id TEXT PRIMARY KEY,"
        "  author TEXT NOT NULL,"
        "  seq INTEGER NOT NULL,"
        "  state TEXT NOT NULL,"
        "  issued_at INTEGER NOT NULL,"
        "  raw TEXT NOT NULL,"
        "  received_at INTEGER NOT NULL);"
        "CREATE TABLE IF NOT EXISTS channel_manifests ("
        "  tag TEXT NOT NULL,"
        "  owner TEXT NOT NULL,"
        "  seq INTEGER NOT NULL,"
        "  issued_at INTEGER NOT NULL,"
        "  title TEXT NOT NULL,"
        "  description TEXT NOT NULL DEFAULT '',"
        "  rules TEXT NOT NULL DEFAULT '',"
        "  moderators TEXT NOT NULL DEFAULT '',"
        "  raw TEXT NOT NULL,"
        "  updated_at INTEGER NOT NULL,"
        "  PRIMARY KEY(tag, owner));"
        "CREATE INDEX IF NOT EXISTS idx_channel_manifests_tag "
        "  ON channel_manifests(tag, updated_at DESC);"
        "CREATE TABLE IF NOT EXISTS channel_actions ("
        "  id TEXT PRIMARY KEY,"
        "  channel_tag TEXT NOT NULL,"
        "  owner TEXT NOT NULL,"
        "  actor TEXT NOT NULL,"
        "  action TEXT NOT NULL,"
        "  post_id TEXT NOT NULL DEFAULT '',"
        "  target_author TEXT NOT NULL DEFAULT '',"
        "  issued_at INTEGER NOT NULL,"
        "  seq INTEGER NOT NULL,"
        "  raw TEXT NOT NULL,"
        "  received_at INTEGER NOT NULL);"
        "CREATE INDEX IF NOT EXISTS idx_channel_actions_tag "
        "  ON channel_actions(channel_tag, post_id, target_author, "
        "  issued_at DESC, seq DESC);"
        "CREATE TABLE IF NOT EXISTS channel_blocks ("
        "  owner TEXT NOT NULL,"
        "  target_type TEXT NOT NULL,"
        "  target TEXT NOT NULL,"
        "  action TEXT NOT NULL,"
        "  seq INTEGER NOT NULL,"
        "  issued_at INTEGER NOT NULL,"
        "  raw TEXT NOT NULL,"
        "  updated_at INTEGER NOT NULL,"
        "  PRIMARY KEY(owner, target_type, target));"
        "CREATE INDEX IF NOT EXISTS idx_channel_blocks_owner_action "
        "  ON channel_blocks(owner, action, target_type);"
        "CREATE TABLE IF NOT EXISTS channel_push_subscribers ("
        "  tag TEXT NOT NULL,"
        "  peer_pk TEXT NOT NULL,"
        "  updated_at INTEGER NOT NULL,"
        "  PRIMARY KEY(tag, peer_pk));";
    std::string err;
    if (!exec(schema, err)) {
        m_error = "catalog schema: " + err;
        return false;
    }
    /* Additive migrations for existing databases (ignore duplicate-column). */
    {
        const char *alters[] = {
            "ALTER TABLE collection_public_exports "
            "ADD COLUMN format TEXT NOT NULL DEFAULT 'v1';",
            "ALTER TABLE collection_public_exports "
            "ADD COLUMN infohash_v1 TEXT NOT NULL DEFAULT '';",
            "ALTER TABLE collection_public_exports "
            "ADD COLUMN infohash_v2 TEXT NOT NULL DEFAULT '';"
        };
        for (const char *sql : alters) {
            char *msg = nullptr;
            if (sqlite3_exec(m_db, sql, nullptr, nullptr, &msg) != SQLITE_OK) {
                if (msg)
                    sqlite3_free(msg);
            }
        }
        exec("UPDATE collection_public_exports SET infohash_v1 = infohash "
             "WHERE format = 'v1' AND infohash_v1 = '';", err);
    }
    if (!exec("INSERT OR IGNORE INTO catalog_meta(key, value) "
              "VALUES('schema_version', '1');",
              err)) {
        m_error = "catalog schema version: " + err;
        return false;
    }
    if (!ensureSearchIndex()) {
        m_error = err.empty() ? "catalog search index migration failed" : err;
        return false;
    }
    return true;
}

bool CatalogStore::allocateSeq(const std::string &author, uint64_t &out_seq,
                               std::string &error)
{
    error.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    if (!isHex(author, 64)) {
        error = "author must be 32-byte hex identity";
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!exec("BEGIN IMMEDIATE;", error)) {
        exec("ROLLBACK;", error);
        return false;
    }
    {
        Stmt ins;
        if (!prepare(m_db,
                     "INSERT OR IGNORE INTO feeds(author, head_seq, head_segment, next_seq, updated_at) "
                     "VALUES(?, 0, ?, 0, 0);",
                     ins, error)) {
            exec("ROLLBACK;", error);
            return false;
        }
        bindText(ins.stmt, 1, author);
        bindText(ins.stmt, 2, genesisFeedHash());
        if (sqlite3_step(ins.stmt) != SQLITE_DONE) {
            error = sqlite3_errmsg(m_db);
            exec("ROLLBACK;", error);
            return false;
        }
    }
    {
        Stmt upd;
        if (!prepare(m_db, "UPDATE feeds SET next_seq = next_seq + 1 "
                           "WHERE author = ?;",
                     upd, error)) {
            exec("ROLLBACK;", error);
            return false;
        }
        bindText(upd.stmt, 1, author);
        if (sqlite3_step(upd.stmt) != SQLITE_DONE) {
            error = sqlite3_errmsg(m_db);
            exec("ROLLBACK;", error);
            return false;
        }
    }
    {
        Stmt sel;
        if (!prepare(m_db, "SELECT next_seq FROM feeds WHERE author = ?;",
                     sel, error)) {
            exec("ROLLBACK;", error);
            return false;
        }
        bindText(sel.stmt, 1, author);
        if (sqlite3_step(sel.stmt) != SQLITE_ROW) {
            error = "failed to read allocated sequence";
            exec("ROLLBACK;", error);
            return false;
        }
        out_seq = colInt64(sel.stmt, 0);
    }
    if (!exec("COMMIT;", error)) {
        exec("ROLLBACK;", error);
        return false;
    }
    return true;
}

bool CatalogStore::head(const std::string &author, FeedHead &out,
                        std::string &error) const
{
    error.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    out = FeedHead();
    out.author = author;
    out.head_segment = genesisFeedHash();
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT head_seq, head_segment, next_seq, updated_at "
                 "FROM feeds WHERE author = ?;",
                 sel, error))
        return false;
    bindText(sel.stmt, 1, author);
    int rc = sqlite3_step(sel.stmt);
    if (rc == SQLITE_ROW) {
        out.head_seq = colInt64(sel.stmt, 0);
        out.head_segment = colText(sel.stmt, 1);
        out.next_seq = colInt64(sel.stmt, 2);
        out.updated_at = colInt64(sel.stmt, 3);
        return true;
    }
    if (rc != SQLITE_DONE) {
        error = sqlite3_errmsg(m_db);
        return false;
    }
    return true;
}

bool CatalogStore::listFeeds(size_t limit, std::vector<FeedHead> &out,
                             std::string &error) const
{
    error.clear();
    out.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    if (limit == 0)
        return true;
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT author, head_seq, head_segment, next_seq, updated_at "
                 "FROM feeds WHERE head_seq > 0 ORDER BY updated_at DESC, author ASC LIMIT ?;",
                 sel, error))
        return false;
    sqlite3_bind_int64(sel.stmt, 1, static_cast<sqlite3_int64>(limit));
    while (true) {
        int rc = sqlite3_step(sel.stmt);
        if (rc == SQLITE_ROW) {
            FeedHead h;
            h.author = colText(sel.stmt, 0);
            h.head_seq = colInt64(sel.stmt, 1);
            h.head_segment = colText(sel.stmt, 2);
            h.next_seq = colInt64(sel.stmt, 3);
            h.updated_at = colInt64(sel.stmt, 4);
            out.push_back(std::move(h));
        } else if (rc == SQLITE_DONE) {
            break;
        } else {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    return true;
}

bool CatalogStore::addSegment(const FeedSegment &segment, uint64_t now,
                              std::string &error)
{
    error.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    if (!verifyFeedSegment(segment, now, 300, error))
        return false;

    std::vector<FeedEntry> entries;
    entries.reserve(segment.entries_raw.size());
    for (const std::string &raw : segment.entries_raw) {
        FeedEntry e;
        if (!parseFeedEntryJson(raw, e, error))
            return false;
        entries.push_back(std::move(e));
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    {
        Stmt exists;
        if (!prepare(m_db, "SELECT 1 FROM segments WHERE id = ?;", exists,
                     error))
            return false;
        bindText(exists.stmt, 1, segment.id);
        if (sqlite3_step(exists.stmt) == SQLITE_ROW)
            return true;
    }
    {
        Stmt cnt;
        if (!prepare(m_db, "SELECT COUNT(*) FROM segments WHERE author = ?;",
                     cnt, error))
            return false;
        bindText(cnt.stmt, 1, segment.author);
        if (sqlite3_step(cnt.stmt) == SQLITE_ROW &&
            colInt64(cnt.stmt, 0) >= kMaxSegmentsPerAuthor) {
            error = "feed segment storage quota exceeded for author";
            return false;
        }
        Stmt ecnt;
        if (!prepare(m_db, "SELECT COUNT(*) FROM entries WHERE author = ?;",
                     ecnt, error))
            return false;
        bindText(ecnt.stmt, 1, segment.author);
        if (sqlite3_step(ecnt.stmt) == SQLITE_ROW &&
            colInt64(ecnt.stmt, 0) + entries.size() > kMaxEntriesPerAuthor) {
            error = "feed entry storage quota exceeded for author";
            return false;
        }
    }
    FeedHead h;
    {
        Stmt sel;
        if (!prepare(m_db,
                     "SELECT head_seq, head_segment, next_seq, updated_at "
                     "FROM feeds WHERE author = ?;",
                     sel, error))
            return false;
        bindText(sel.stmt, 1, segment.author);
        int rc = sqlite3_step(sel.stmt);
        if (rc == SQLITE_ROW) {
            h.author = segment.author;
            h.head_seq = colInt64(sel.stmt, 0);
            h.head_segment = colText(sel.stmt, 1);
            h.next_seq = colInt64(sel.stmt, 2);
            h.updated_at = colInt64(sel.stmt, 3);
        } else if (rc != SQLITE_DONE) {
            error = sqlite3_errmsg(m_db);
            return false;
        } else {
            h.author = segment.author;
            h.head_segment = genesisFeedHash();
        }
    }
    if (h.head_seq == 0) {
        if (segment.first_seq != 1) {
            error = "segment does not start at feed sequence 1";
            return false;
        }
        if (segment.prev_hash != genesisFeedHash()) {
            error = "first segment prev_hash must be the genesis hash";
            return false;
        }
    } else {
        if (segment.first_seq != h.head_seq + 1) {
            error = "segment is not contiguous with feed head";
            return false;
        }
        if (segment.prev_hash != h.head_segment) {
            error = "segment prev_hash does not match feed head";
            return false;
        }
    }

    if (!exec("BEGIN IMMEDIATE;", error)) {
        exec("ROLLBACK;", error);
        return false;
    }
    {
        Stmt insSeg;
        if (!prepare(m_db,
                     "INSERT INTO segments(id, author, first_seq, last_seq, prev_hash, "
                     "created_at, raw, size, received_at) "
                     "VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?);",
                     insSeg, error)) {
            exec("ROLLBACK;", error);
            return false;
        }
        bindText(insSeg.stmt, 1, segment.id);
        bindText(insSeg.stmt, 2, segment.author);
        sqlite3_bind_int64(insSeg.stmt, 3, static_cast<sqlite3_int64>(segment.first_seq));
        sqlite3_bind_int64(insSeg.stmt, 4, static_cast<sqlite3_int64>(segment.last_seq));
        bindText(insSeg.stmt, 5, segment.prev_hash);
        sqlite3_bind_int64(insSeg.stmt, 6, static_cast<sqlite3_int64>(segment.created_at));
        bindText(insSeg.stmt, 7, buildFeedSegmentJson(segment));
        sqlite3_bind_int64(insSeg.stmt, 8, static_cast<sqlite3_int64>(
            buildFeedSegmentJson(segment).size()));
        sqlite3_bind_int64(insSeg.stmt, 9, static_cast<sqlite3_int64>(now));
        if (sqlite3_step(insSeg.stmt) != SQLITE_DONE) {
            error = sqlite3_errmsg(m_db);
            exec("ROLLBACK;", error);
            return false;
        }
    }
    for (size_t i = 0; i < entries.size(); ++i) {
        Stmt insEntry;
        if (!prepare(m_db,
                     "INSERT INTO entries(author, seq, id, kind, ts, raw, received_at) "
                     "VALUES(?, ?, ?, ?, ?, ?, ?);",
                     insEntry, error)) {
            exec("ROLLBACK;", error);
            return false;
        }
        bindText(insEntry.stmt, 1, entries[i].author);
        sqlite3_bind_int64(insEntry.stmt, 2,
                           static_cast<sqlite3_int64>(entries[i].seq));
        bindText(insEntry.stmt, 3, entries[i].id);
        bindText(insEntry.stmt, 4, entries[i].kind);
        sqlite3_bind_int64(insEntry.stmt, 5,
                           static_cast<sqlite3_int64>(entries[i].ts));
        bindText(insEntry.stmt, 6, segment.entries_raw[i]);
        sqlite3_bind_int64(insEntry.stmt, 7, static_cast<sqlite3_int64>(now));
        if (sqlite3_step(insEntry.stmt) != SQLITE_DONE) {
            error = sqlite3_errmsg(m_db);
            exec("ROLLBACK;", error);
            return false;
        }
        if (!indexEntryLocked(entries[i], segment.entries_raw[i], error)) {
            exec("ROLLBACK;", error);
            return false;
        }
    }
    {
        Stmt upsert;
        if (!prepare(m_db,
                     "INSERT INTO feeds(author, head_seq, head_segment, next_seq, updated_at) "
                     "VALUES(?, ?, ?, MAX(?, ?), ?) "
                     "ON CONFLICT(author) DO UPDATE SET "
                     "head_seq=excluded.head_seq, head_segment=excluded.head_segment, "
                     "next_seq=MAX(feeds.next_seq, excluded.next_seq), "
                     "updated_at=excluded.updated_at;",
                     upsert, error)) {
            exec("ROLLBACK;", error);
            return false;
        }
        bindText(upsert.stmt, 1, segment.author);
        sqlite3_bind_int64(upsert.stmt, 2, static_cast<sqlite3_int64>(segment.last_seq));
        bindText(upsert.stmt, 3, segment.id);
        sqlite3_bind_int64(upsert.stmt, 4, static_cast<sqlite3_int64>(h.next_seq));
        sqlite3_bind_int64(upsert.stmt, 5, static_cast<sqlite3_int64>(segment.last_seq));
        sqlite3_bind_int64(upsert.stmt, 6, static_cast<sqlite3_int64>(now));
        if (sqlite3_step(upsert.stmt) != SQLITE_DONE) {
            error = sqlite3_errmsg(m_db);
            exec("ROLLBACK;", error);
            return false;
        }
    }
    if (!exec("COMMIT;", error)) {
        exec("ROLLBACK;", error);
        return false;
    }
    return true;
}

bool CatalogStore::importSegmentRaw(const std::string &raw, uint64_t now,
                                    FeedSegment *parsed, std::string &error)
{
    FeedSegment segment;
    if (!parseFeedSegmentJson(raw, segment, error))
        return false;
    if (!addSegment(segment, now, error))
        return false;
    if (parsed)
        *parsed = std::move(segment);
    return true;
}

bool CatalogStore::getSegmentRaw(const std::string &id, std::string &raw,
                                 std::string &error) const
{
    error.clear();
    raw.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db, "SELECT raw FROM segments WHERE id = ?;", sel, error))
        return false;
    bindText(sel.stmt, 1, id);
    int rc = sqlite3_step(sel.stmt);
    if (rc == SQLITE_ROW) {
        raw = colText(sel.stmt, 0);
        return true;
    }
    error = rc == SQLITE_DONE ? "segment not found" : sqlite3_errmsg(m_db);
    return false;
}

bool CatalogStore::getSegmentMeta(const std::string &id, SegmentMeta &out,
                                  std::string &error) const
{
    error.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT id, author, first_seq, last_seq, prev_hash, created_at, size, received_at "
                 "FROM segments WHERE id = ?;",
                 sel, error))
        return false;
    bindText(sel.stmt, 1, id);
    int rc = sqlite3_step(sel.stmt);
    if (rc == SQLITE_ROW) {
        out = readSegmentMeta(sel.stmt);
        return true;
    }
    error = rc == SQLITE_DONE ? "segment not found" : sqlite3_errmsg(m_db);
    return false;
}

bool CatalogStore::listSegments(const std::string &author,
                                std::vector<SegmentMeta> &out,
                                std::string &error) const
{
    error.clear();
    out.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT id, author, first_seq, last_seq, prev_hash, created_at, size, received_at "
                 "FROM segments WHERE author = ? ORDER BY first_seq ASC;",
                 sel, error))
        return false;
    bindText(sel.stmt, 1, author);
    while (true) {
        int rc = sqlite3_step(sel.stmt);
        if (rc == SQLITE_ROW) {
            out.push_back(readSegmentMeta(sel.stmt));
        } else if (rc == SQLITE_DONE) {
            break;
        } else {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    return true;
}

bool CatalogStore::getEntry(const std::string &author, uint64_t seq,
                            FeedEntry &out, std::string &error) const
{
    error.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db, "SELECT raw FROM entries WHERE author = ? AND seq = ?;",
                 sel, error))
        return false;
    bindText(sel.stmt, 1, author);
    sqlite3_bind_int64(sel.stmt, 2, static_cast<sqlite3_int64>(seq));
    int rc = sqlite3_step(sel.stmt);
    if (rc != SQLITE_ROW) {
        error = rc == SQLITE_DONE ? "entry not found" : sqlite3_errmsg(m_db);
        return false;
    }
    return parseFeedEntryJson(colText(sel.stmt, 0), out, error);
}

bool CatalogStore::getEntryById(const std::string &id, FeedEntry &out,
                                std::string &error) const
{
    error.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    if (!isHex(id, 64)) {
        error = "entry id must be 64 hex";
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    for (const char *sql : {
             "SELECT raw FROM entries WHERE id = ? LIMIT 1;",
             "SELECT raw FROM pending_entries WHERE id = ? LIMIT 1;",
             "SELECT raw FROM channel_entries WHERE entry_id = ? LIMIT 1;",
         }) {
        Stmt sel;
        if (!prepare(m_db, sql, sel, error))
            return false;
        bindText(sel.stmt, 1, id);
        int rc = sqlite3_step(sel.stmt);
        if (rc == SQLITE_ROW)
            return parseFeedEntryJson(colText(sel.stmt, 0), out, error);
        if (rc != SQLITE_DONE) {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    error = "entry not found";
    return false;
}

bool CatalogStore::latestEntryOfKind(const std::string &author,
                                     const std::string &kind, FeedEntry &out,
                                     std::string &error) const
{
    error.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    if (!isHex(author, 64) || kind.empty()) {
        error = "latest entry lookup requires author and kind";
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    for (const char *sql : {
             "SELECT raw FROM entries WHERE author = ? AND kind = ? "
             "ORDER BY ts DESC, id DESC LIMIT 1;",
             "SELECT raw FROM pending_entries WHERE author = ? AND kind = ? "
             "ORDER BY ts DESC, id DESC LIMIT 1;",
         }) {
        Stmt sel;
        if (!prepare(m_db, sql, sel, error))
            return false;
        bindText(sel.stmt, 1, author);
        bindText(sel.stmt, 2, kind);
        int rc = sqlite3_step(sel.stmt);
        if (rc == SQLITE_ROW)
            return parseFeedEntryJson(colText(sel.stmt, 0), out, error);
        if (rc != SQLITE_DONE) {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    error = "entry not found";
    return false;
}

bool CatalogStore::validateCommentMediaReferences(
    const std::vector<FeedMediaRef> &media, bool require_known,
    std::string &error) const
{
    error.clear();
    if (media.size() > kMaxCommentMediaRefs) {
        error = "comment has too many media attachments";
        return false;
    }
    uint64_t claimed_total = 0;
    for (const FeedMediaRef &m : media) {
        if (!isHex(m.collection, 64) || !isSafeCollectionPath(m.path) ||
            m.name.empty() || m.name.size() > 512 || m.kind.size() > 32 ||
            m.mime.empty() || !isValidMimeString(m.mime)) {
            error = "invalid comment attachment reference";
            return false;
        }
        if (m.kind != "image" && m.kind != "video" && m.kind != "audio" &&
            m.kind != "text" && m.kind != "file") {
            error = "comment attachment has unsupported kind metadata";
            return false;
        }
        if (m.size > kMaxCommentMediaFileBytes) {
            error = "comment attachment is too large";
            return false;
        }
        if (m.size > kMaxCommentMediaTotalBytes - claimed_total) {
            error = "comment attachments exceed total size limit";
            return false;
        }
        claimed_total += m.size;
    }
    uint64_t actual_total = 0;
    for (const FeedMediaRef &m : media) {
        bool exists = false;
        std::string lerr;
        if (!hasCollection(m.collection, exists, lerr))
            return false;
        if (!exists) {
            if (require_known) {
                error = "comment attachment collection not found locally";
                return false;
            }
            continue;
        }
        CollectionManifest manifest;
        if (!getCollection(m.collection, manifest, lerr))
            return false;
        const CollectionFile *file = nullptr;
        for (const CollectionFile &f : manifest.files) {
            if (f.path == m.path) {
                file = &f;
                break;
            }
        }
        if (!file) {
            error = "comment attachment path not found in collection";
            return false;
        }
        if (file->size > kMaxCommentMediaFileBytes) {
            error = "comment attachment is too large";
            return false;
        }
        if (m.size != 0 && m.size != file->size) {
            error = "comment attachment size does not match collection";
            return false;
        }
        if (file->size > kMaxCommentMediaTotalBytes - actual_total) {
            error = "comment attachments exceed total size limit";
            return false;
        }
        actual_total += file->size;
    }
    return true;
}

bool CatalogStore::addPostActivity(const std::string &raw, uint64_t now,
                                   PostActivity *parsed, bool &inserted,
                                   std::string &error)
{
    error.clear();
    inserted = false;
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    PostActivity activity;
    if (!parsePostActivityJson(raw, activity, error))
        return false;
    if (!verifyPostActivity(activity, now, 300, error))
        return false;
    if (activity.kind == "comment" &&
        !validateCommentMediaReferences(activity.media, false, error))
        return false;
    std::string retract_target;
    std::string retract_reason;
    if (activity.kind == "comment_retract" &&
        !parseCommentRetractExtra(activity.extra, retract_target, retract_reason,
                                  error))
        return false;
    std::lock_guard<std::mutex> lock(m_mutex);
    if (activity.kind == "comment" &&
        !verifyCommentAllowedLocked(m_db, activity.post_id, activity, now,
                                    true, error))
        return false;
    if (activity.kind == "comment") {
        /* A previously accepted retraction tombstones any late replay of the
           original comment (same author only). */
        Stmt retr;
        if (!prepare(m_db,
                     "SELECT author FROM post_activity_retractions "
                     "WHERE target_id = ?;",
                     retr, error))
            return false;
        bindText(retr.stmt, 1, activity.id);
        const int rc = sqlite3_step(retr.stmt);
        if (rc == SQLITE_ROW) {
            if (colText(retr.stmt, 0) == activity.author) {
                if (parsed)
                    *parsed = std::move(activity);
                return true;
            }
        } else if (rc != SQLITE_DONE) {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    if (activity.kind == "comment_retract") {
        Stmt existing;
        if (!prepare(m_db,
                     "SELECT author FROM post_activity_retractions "
                     "WHERE target_id = ?;",
                     existing, error))
            return false;
        bindText(existing.stmt, 1, retract_target);
        const int erc = sqlite3_step(existing.stmt);
        if (erc == SQLITE_ROW) {
            if (colText(existing.stmt, 0) != activity.author) {
                error = "comment retraction author does not match comment author";
                return false;
            }
            if (parsed)
                *parsed = std::move(activity);
            return true;
        }
        if (erc != SQLITE_DONE) {
            error = sqlite3_errmsg(m_db);
            return false;
        }
        Stmt target;
        if (!prepare(m_db,
                     "SELECT author, post_id, kind FROM post_activity "
                     "WHERE id = ?;",
                     target, error))
            return false;
        bindText(target.stmt, 1, retract_target);
        const int trc = sqlite3_step(target.stmt);
        if (trc == SQLITE_ROW) {
            if (colText(target.stmt, 2) != "comment" ||
                colText(target.stmt, 1) != activity.post_id) {
                error = "comment retraction target does not match post";
                return false;
            }
            if (colText(target.stmt, 0) != activity.author) {
                error = "only the comment author can retract a comment";
                return false;
            }
            Stmt del_fts;
            if (!prepare(m_db,
                         "DELETE FROM post_activity_fts WHERE activity_id = ?;",
                         del_fts, error))
                return false;
            bindText(del_fts.stmt, 1, retract_target);
            if (sqlite3_step(del_fts.stmt) != SQLITE_DONE) {
                error = sqlite3_errmsg(m_db);
                return false;
            }
            if (target.stmt) {
                sqlite3_finalize(target.stmt);
                target.stmt = nullptr;
            }
            Stmt del;
            if (!prepare(m_db, "DELETE FROM post_activity WHERE id = ?;", del,
                         error))
                return false;
            bindText(del.stmt, 1, retract_target);
            if (sqlite3_step(del.stmt) != SQLITE_DONE) {
                error = sqlite3_errmsg(m_db);
                return false;
            }
        } else if (trc != SQLITE_DONE) {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    {
        Stmt exists;
        if (!prepare(m_db, "SELECT raw FROM post_activity WHERE id = ?;",
                     exists, error))
            return false;
        bindText(exists.stmt, 1, activity.id);
        int rc = sqlite3_step(exists.stmt);
        if (rc == SQLITE_ROW) {
            if (parsed)
                *parsed = std::move(activity);
            return true;
        }
        if (rc != SQLITE_DONE) {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    {
        Stmt pcnt;
        if (!prepare(m_db,
                     "SELECT COUNT(*) FROM post_activity WHERE post_id = ?;",
                     pcnt, error))
            return false;
        bindText(pcnt.stmt, 1, activity.post_id);
        if (sqlite3_step(pcnt.stmt) == SQLITE_ROW &&
            colInt64(pcnt.stmt, 0) >= kMaxPostActivityPerPost) {
            error = "post activity quota exceeded for post";
            return false;
        }
        Stmt acnt;
        if (!prepare(m_db,
                     "SELECT COUNT(*) FROM post_activity WHERE author = ?;",
                     acnt, error))
            return false;
        bindText(acnt.stmt, 1, activity.author);
        if (sqlite3_step(acnt.stmt) == SQLITE_ROW &&
            colInt64(acnt.stmt, 0) >= kMaxPostActivityPerAuthor) {
            error = "post activity quota exceeded for author";
            return false;
        }
        Stmt tcnt;
        if (!prepare(m_db, "SELECT COUNT(*) FROM post_activity;", tcnt,
                     error))
            return false;
        if (sqlite3_step(tcnt.stmt) == SQLITE_ROW &&
            colInt64(tcnt.stmt, 0) >= kMaxPostActivityTotal) {
            error = "post activity storage quota exceeded";
            return false;
        }
    }
    Stmt ins;
    if (!prepare(m_db,
                 "INSERT INTO post_activity(id, post_id, parent_id, author, "
                 "kind, ts, raw, received_at) VALUES(?, ?, ?, ?, ?, ?, ?, ?);",
                 ins, error))
        return false;
    bindText(ins.stmt, 1, activity.id);
    bindText(ins.stmt, 2, activity.post_id);
    bindText(ins.stmt, 3, activity.parent_id);
    bindText(ins.stmt, 4, activity.author);
    bindText(ins.stmt, 5, activity.kind);
    sqlite3_bind_int64(ins.stmt, 6, static_cast<sqlite3_int64>(activity.ts));
    bindText(ins.stmt, 7, raw);
    sqlite3_bind_int64(ins.stmt, 8, static_cast<sqlite3_int64>(now));
    if (sqlite3_step(ins.stmt) != SQLITE_DONE) {
        error = sqlite3_errmsg(m_db);
        return false;
    }
    if (activity.kind == "comment_retract") {
        Stmt rins;
        if (!prepare(m_db,
                     "INSERT OR REPLACE INTO post_activity_retractions("
                     "target_id, post_id, author, retract_id, ts, reason) "
                     "VALUES(?, ?, ?, ?, ?, ?);",
                     rins, error))
            return false;
        bindText(rins.stmt, 1, retract_target);
        bindText(rins.stmt, 2, activity.post_id);
        bindText(rins.stmt, 3, activity.author);
        bindText(rins.stmt, 4, activity.id);
        sqlite3_bind_int64(rins.stmt, 5, static_cast<sqlite3_int64>(activity.ts));
        bindText(rins.stmt, 6, retract_reason);
        if (sqlite3_step(rins.stmt) != SQLITE_DONE) {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    inserted = true;
    if (!indexActivityLocked(activity, error))
        return false;
    if (parsed)
        *parsed = std::move(activity);
    return true;
}

bool CatalogStore::getPostActivityRaw(const std::string &id, std::string &raw,
                                      std::string &error) const
{
    error.clear();
    raw.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT raw FROM post_activity WHERE id = ? "
                 "AND id NOT IN (SELECT target_id FROM post_activity_retractions);",
                 sel, error))
        return false;
    bindText(sel.stmt, 1, id);
    int rc = sqlite3_step(sel.stmt);
    if (rc == SQLITE_ROW) {
        raw = colText(sel.stmt, 0);
        return true;
    }
    error = rc == SQLITE_DONE ? "post activity not found" : sqlite3_errmsg(m_db);
    return false;
}

bool CatalogStore::listPostActivity(const std::string &post_id, size_t limit,
                                    std::vector<StoredPostActivity> &out,
                                    std::string &error) const
{
    error.clear();
    out.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    if (!isHex(post_id, 64)) {
        error = "post id must be 64 hex";
        return false;
    }
    if (limit == 0)
        limit = 200;
    if (limit > 2048)
        limit = 2048;
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT raw FROM post_activity WHERE post_id = ? "
                 "AND (kind != 'comment' OR id NOT IN "
                 "  (SELECT target_id FROM post_activity_retractions)) "
                 "ORDER BY ts ASC, id ASC LIMIT ?;",
                 sel, error))
        return false;
    bindText(sel.stmt, 1, post_id);
    sqlite3_bind_int64(sel.stmt, 2, static_cast<sqlite3_int64>(limit));
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    std::string policy_error;
    while (true) {
        int rc = sqlite3_step(sel.stmt);
        if (rc == SQLITE_ROW) {
            StoredPostActivity item;
            item.raw = colText(sel.stmt, 0);
            if (!parsePostActivityJson(item.raw, item.activity, error))
                return false;
            if (item.activity.kind == "comment" &&
                !verifyCommentAllowedLocked(m_db, post_id, item.activity, now,
                                            false, policy_error)) {
                policy_error.clear();
                continue;
            }
            out.push_back(std::move(item));
        } else if (rc == SQLITE_DONE) {
            break;
        } else {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    return true;
}

bool CatalogStore::recordPostActivityPeer(const std::string &post_id,
                                          const std::string &peer_pk,
                                          uint64_t now, std::string &error)
{
    error.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    if (!isHex(post_id, 64) || !isHex(peer_pk, 64)) {
        error = "post id and peer pk must be 64 hex";
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt ins;
    if (!prepare(m_db,
                 "INSERT INTO post_activity_peers(post_id, peer_pk, last_seen) "
                 "VALUES(?, ?, ?) ON CONFLICT(post_id, peer_pk) DO UPDATE SET "
                 "last_seen = excluded.last_seen;",
                 ins, error))
        return false;
    bindText(ins.stmt, 1, post_id);
    bindText(ins.stmt, 2, peer_pk);
    sqlite3_bind_int64(ins.stmt, 3, static_cast<sqlite3_int64>(now));
    if (sqlite3_step(ins.stmt) != SQLITE_DONE) {
        error = sqlite3_errmsg(m_db);
        return false;
    }
    return true;
}

bool CatalogStore::listPostActivityPeers(const std::string &post_id,
                                         std::vector<std::string> &peers,
                                         std::string &error) const
{
    error.clear();
    peers.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    if (!isHex(post_id, 64)) {
        error = "post id must be 64 hex";
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT peer_pk FROM post_activity_peers WHERE post_id = ? "
                 "ORDER BY last_seen DESC, peer_pk ASC;",
                 sel, error))
        return false;
    bindText(sel.stmt, 1, post_id);
    while (true) {
        int rc = sqlite3_step(sel.stmt);
        if (rc == SQLITE_ROW) {
            peers.push_back(colText(sel.stmt, 0));
        } else if (rc == SQLITE_DONE) {
            break;
        } else {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    return true;
}

bool CatalogStore::entriesAfter(const std::string &author, uint64_t after_seq,
                                size_t limit, std::vector<FeedEntry> &out,
                                std::string &error) const
{
    error.clear();
    out.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    if (limit == 0)
        return true;
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT raw FROM entries WHERE author = ? AND seq > ? "
                 "ORDER BY seq ASC LIMIT ?;",
                 sel, error))
        return false;
    bindText(sel.stmt, 1, author);
    sqlite3_bind_int64(sel.stmt, 2, static_cast<sqlite3_int64>(after_seq));
    sqlite3_bind_int64(sel.stmt, 3, static_cast<sqlite3_int64>(limit));
    while (true) {
        int rc = sqlite3_step(sel.stmt);
        if (rc == SQLITE_ROW) {
            FeedEntry e;
            if (!parseFeedEntryJson(colText(sel.stmt, 0), e, error))
                return false;
            out.push_back(std::move(e));
        } else if (rc == SQLITE_DONE) {
            break;
        } else {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    return true;
}

bool CatalogStore::addPendingEntry(const FeedEntry &entry,
                                   const std::string &raw, uint64_t now,
                                   std::string &error)
{
    error.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    if (!isHex(entry.author, 64) || entry.seq == 0 || raw.empty()) {
        error = "invalid pending entry";
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt ins;
    if (!prepare(m_db,
                 "INSERT INTO pending_entries(author, seq, id, kind, ts, raw, created_at) "
                 "VALUES(?, ?, ?, ?, ?, ?, ?);",
                 ins, error))
        return false;
    bindText(ins.stmt, 1, entry.author);
    sqlite3_bind_int64(ins.stmt, 2, static_cast<sqlite3_int64>(entry.seq));
    bindText(ins.stmt, 3, entry.id);
    bindText(ins.stmt, 4, entry.kind);
    sqlite3_bind_int64(ins.stmt, 5, static_cast<sqlite3_int64>(entry.ts));
    bindText(ins.stmt, 6, raw);
    sqlite3_bind_int64(ins.stmt, 7, static_cast<sqlite3_int64>(now));
    if (sqlite3_step(ins.stmt) != SQLITE_DONE) {
        error = sqlite3_errmsg(m_db);
        return false;
    }
    return true;
}

bool CatalogStore::listPendingEntries(const std::string &author,
                                      std::vector<PendingEntry> &out,
                                      std::string &error) const
{
    error.clear();
    out.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT raw, created_at FROM pending_entries "
                 "WHERE author = ? ORDER BY seq ASC;",
                 sel, error))
        return false;
    bindText(sel.stmt, 1, author);
    while (true) {
        int rc = sqlite3_step(sel.stmt);
        if (rc == SQLITE_ROW) {
            PendingEntry p;
            p.raw = colText(sel.stmt, 0);
            p.created_at = colInt64(sel.stmt, 1);
            if (!parseFeedEntryJson(p.raw, p.entry, error))
                return false;
            out.push_back(std::move(p));
        } else if (rc == SQLITE_DONE) {
            break;
        } else {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    return true;
}

bool CatalogStore::removePendingEntriesThrough(const std::string &author,
                                               uint64_t seq,
                                               std::string &error)
{
    error.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt del;
    if (!prepare(m_db,
                 "DELETE FROM pending_entries WHERE author = ? AND seq <= ?;",
                 del, error))
        return false;
    bindText(del.stmt, 1, author);
    sqlite3_bind_int64(del.stmt, 2, static_cast<sqlite3_int64>(seq));
    if (sqlite3_step(del.stmt) != SQLITE_DONE) {
        error = sqlite3_errmsg(m_db);
        return false;
    }
    return true;
}

bool CatalogStore::pageFeed(const std::vector<std::string> &authors,
                            size_t limit, const FeedCursor &before,
                            std::vector<FeedEntry> &out, FeedCursor &next,
                            std::string &error) const
{
    error.clear();
    out.clear();
    const FeedCursor before_copy = before;
    next = FeedCursor();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    if (authors.empty() || limit == 0)
        return true;
    std::string sql = "SELECT raw FROM entries WHERE author IN (";
    for (size_t i = 0; i < authors.size(); ++i) {
        if (i) sql += ",";
        sql += "?";
    }
    sql += ") AND id NOT IN (SELECT post_id FROM post_overlays WHERE action = 'retract')";
    if (before_copy.valid)
        sql += " AND (ts < ? OR (ts = ? AND id < ?))";
    sql += " ORDER BY ts DESC, id DESC LIMIT ?;";

    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db, sql.c_str(), sel, error))
        return false;
    int idx = 1;
    for (const std::string &a : authors)
        bindText(sel.stmt, idx++, a);
    if (before_copy.valid) {
        sqlite3_bind_int64(sel.stmt, idx++,
                           static_cast<sqlite3_int64>(before_copy.ts));
        sqlite3_bind_int64(sel.stmt, idx++,
                           static_cast<sqlite3_int64>(before_copy.ts));
        bindText(sel.stmt, idx++, before_copy.id);
    }
    sqlite3_bind_int64(sel.stmt, idx, static_cast<sqlite3_int64>(limit + 1));
    while (true) {
        int rc = sqlite3_step(sel.stmt);
        if (rc == SQLITE_ROW) {
            FeedEntry e;
            if (!parseFeedEntryJson(colText(sel.stmt, 0), e, error))
                return false;
            out.push_back(std::move(e));
        } else if (rc == SQLITE_DONE) {
            break;
        } else {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    if (out.size() > limit) {
        out.resize(limit);
        next.valid = true;
        next.ts = out.back().ts;
        next.id = out.back().id;
    }
    return true;
}

bool CatalogStore::pageFeedKind(const std::string &kind, size_t limit,
                                const FeedCursor &before,
                                std::vector<FeedEntry> &out, FeedCursor &next,
                                std::string &error) const
{
    error.clear();
    out.clear();
    const FeedCursor before_copy = before;
    next = FeedCursor();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    if (kind.empty() || limit == 0)
        return true;
    std::string sql = "SELECT raw FROM entries WHERE kind = ?"
                      " AND id NOT IN (SELECT post_id FROM post_overlays WHERE action = 'retract')";
    if (before_copy.valid)
        sql += " AND (ts < ? OR (ts = ? AND id < ?))";
    sql += " ORDER BY ts DESC, id DESC LIMIT ?;";

    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db, sql.c_str(), sel, error))
        return false;
    int idx = 1;
    bindText(sel.stmt, idx++, kind);
    if (before_copy.valid) {
        sqlite3_bind_int64(sel.stmt, idx++,
                           static_cast<sqlite3_int64>(before_copy.ts));
        sqlite3_bind_int64(sel.stmt, idx++,
                           static_cast<sqlite3_int64>(before_copy.ts));
        bindText(sel.stmt, idx++, before_copy.id);
    }
    sqlite3_bind_int64(sel.stmt, idx, static_cast<sqlite3_int64>(limit + 1));
    while (true) {
        int rc = sqlite3_step(sel.stmt);
        if (rc == SQLITE_ROW) {
            FeedEntry e;
            if (!parseFeedEntryJson(colText(sel.stmt, 0), e, error))
                return false;
            out.push_back(std::move(e));
        } else if (rc == SQLITE_DONE) {
            break;
        } else {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    if (out.size() > limit) {
        out.resize(limit);
        next.valid = true;
        next.ts = out.back().ts;
        next.id = out.back().id;
    }
    return true;
}

bool CatalogStore::applyFollowRecordEnvelope(
    const std::string &raw_envelope, uint64_t now, bool &changed,
    peer::VerifiedFollowRecord *parsed, std::string &error)
{
    changed = false;
    error.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    peer::VerifiedFollowRecord verified;
    if (!peer::verifyFollowEnvelopeJson(raw_envelope, now, 300, verified, error))
        return false;
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!upsertFollowRecordLocked(m_db, verified.record.follower,
                                  verified.record.followee, verified.record.seq,
                                  verified.record.action, verified.raw_envelope,
                                  now, changed, error))
        return false;
    if (parsed)
        *parsed = std::move(verified);
    return true;
}

bool CatalogStore::getFollowRecord(const std::string &follower_in,
                                   const std::string &followee_in,
                                   peer::FollowRecord &out, bool &found,
                                   std::string &error) const
{
    error.clear();
    found = false;
    out = peer::FollowRecord();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    auto lower_copy = [](std::string v) {
        std::transform(v.begin(), v.end(), v.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        return v;
    };
    const std::string follower = lower_copy(follower_in);
    const std::string followee = lower_copy(followee_in);
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT seq, action, raw FROM follow_records "
                 "WHERE follower = ? AND followee = ?;",
                 sel, error))
        return false;
    bindText(sel.stmt, 1, follower);
    bindText(sel.stmt, 2, followee);
    int rc = sqlite3_step(sel.stmt);
    if (rc == SQLITE_ROW) {
        found = true;
        out.follower = follower;
        out.followee = followee;
        out.seq = colInt64(sel.stmt, 0);
        out.action = colText(sel.stmt, 1);
        return true;
    }
    if (rc != SQLITE_DONE) {
        error = sqlite3_errmsg(m_db);
        return false;
    }
    return true;
}

bool CatalogStore::getFollowRecordRaw(const std::string &follower_in,
                                      const std::string &followee_in,
                                      std::string &raw, bool &found,
                                      std::string &error) const
{
    error.clear();
    raw.clear();
    found = false;
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    auto lower_copy = [](std::string v) {
        std::transform(v.begin(), v.end(), v.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        return v;
    };
    const std::string follower = lower_copy(follower_in);
    const std::string followee = lower_copy(followee_in);
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT raw FROM follow_records WHERE follower = ? AND followee = ?;",
                 sel, error))
        return false;
    bindText(sel.stmt, 1, follower);
    bindText(sel.stmt, 2, followee);
    int rc = sqlite3_step(sel.stmt);
    if (rc == SQLITE_ROW) {
        found = true;
        raw = colText(sel.stmt, 0);
        return true;
    }
    if (rc != SQLITE_DONE) {
        error = sqlite3_errmsg(m_db);
        return false;
    }
    return true;
}

bool CatalogStore::listFollowing(const std::string &follower_in,
                                 std::vector<std::string> &out,
                                 std::string &error) const
{
    error.clear();
    out.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::string follower = follower_in;
    std::transform(follower.begin(), follower.end(), follower.begin(),
                   [](unsigned char c) {
                       return static_cast<char>(std::tolower(c));
                   });
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT followee FROM follow_records "
                 "WHERE follower = ? AND action = 'follow' "
                 "ORDER BY followee ASC;",
                 sel, error))
        return false;
    bindText(sel.stmt, 1, follower);
    while (true) {
        int rc = sqlite3_step(sel.stmt);
        if (rc == SQLITE_ROW)
            out.push_back(colText(sel.stmt, 0));
        else if (rc == SQLITE_DONE)
            break;
        else {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    return true;
}

bool CatalogStore::listFollowers(const std::string &followee_in,
                                 std::vector<std::string> &out,
                                 std::string &error) const
{
    error.clear();
    out.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::string followee = followee_in;
    std::transform(followee.begin(), followee.end(), followee.begin(),
                   [](unsigned char c) {
                       return static_cast<char>(std::tolower(c));
                   });
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT follower FROM follow_records "
                 "WHERE followee = ? AND action = 'follow' "
                 "ORDER BY follower ASC;",
                 sel, error))
        return false;
    bindText(sel.stmt, 1, followee);
    while (true) {
        int rc = sqlite3_step(sel.stmt);
        if (rc == SQLITE_ROW)
            out.push_back(colText(sel.stmt, 0));
        else if (rc == SQLITE_DONE)
            break;
        else {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    return true;
}

bool CatalogStore::listFollowRecordEntries(
    std::vector<peer::FollowRecord> &records,
    std::vector<std::string> &raws, std::string &error) const
{
    error.clear();
    records.clear();
    raws.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT follower, followee, seq, action, raw FROM follow_records "
                 "ORDER BY follower ASC, followee ASC;",
                 sel, error))
        return false;
    while (true) {
        int rc = sqlite3_step(sel.stmt);
        if (rc == SQLITE_ROW) {
            peer::FollowRecord rec;
            rec.follower = colText(sel.stmt, 0);
            rec.followee = colText(sel.stmt, 1);
            rec.seq = colInt64(sel.stmt, 2);
            rec.action = colText(sel.stmt, 3);
            records.push_back(std::move(rec));
            raws.push_back(colText(sel.stmt, 4));
        } else if (rc == SQLITE_DONE) {
            break;
        } else {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    return true;
}

bool CatalogStore::applyModerationRecordEnvelope(
    const std::string &raw_envelope, uint64_t now, bool &changed,
    std::string &error)
{
    changed = false;
    error.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::string kind;
    if (!peeria::moderation::parseModerationEnvelopeKind(raw_envelope, kind,
                                                         error))
        return false;
    if (kind == peeria::moderation::kGrantEnvelopeKind) {
        peeria::moderation::ModerationGrant grant;
        if (!peeria::moderation::verifyModerationGrantEnvelope(
                raw_envelope, now, 300, grant, error))
            return false;
        std::lock_guard<std::mutex> lock(m_mutex);
        Stmt exists;
        if (!prepare(m_db,
                     "SELECT seq, raw FROM moderation_grants WHERE grant_id = ?;",
                     exists, error))
            return false;
        bindText(exists.stmt, 1, grant.id);
        int rc = sqlite3_step(exists.stmt);
        if (rc == SQLITE_ROW) {
            const uint64_t old_seq = colInt64(exists.stmt, 0);
            const std::string old_raw = colText(exists.stmt, 1);
            if (old_seq > grant.seq) {
                error = "stale moderation grant";
                return false;
            }
            if (old_seq == grant.seq && old_raw == raw_envelope)
                return true;
        } else if (rc != SQLITE_DONE) {
            error = sqlite3_errmsg(m_db);
            return false;
        }
        Stmt ins;
        if (!prepare(m_db,
                     "INSERT INTO moderation_grants(grant_id, delegator, moderator, "
                     "scope, post_id, issued_at, expires_at, seq, raw, updated_at) "
                     "VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "
                     "ON CONFLICT(grant_id) DO UPDATE SET "
                     "delegator=excluded.delegator, moderator=excluded.moderator, "
                     "scope=excluded.scope, post_id=excluded.post_id, "
                     "issued_at=excluded.issued_at, expires_at=excluded.expires_at, "
                     "seq=excluded.seq, raw=excluded.raw, updated_at=excluded.updated_at;",
                     ins, error))
            return false;
        bindText(ins.stmt, 1, grant.id);
        bindText(ins.stmt, 2, grant.delegator);
        bindText(ins.stmt, 3, grant.moderator);
        bindText(ins.stmt, 4, grant.scope);
        bindText(ins.stmt, 5, grant.post_id);
        sqlite3_bind_int64(ins.stmt, 6, static_cast<sqlite3_int64>(grant.issued_at));
        sqlite3_bind_int64(ins.stmt, 7, static_cast<sqlite3_int64>(grant.expires_at));
        sqlite3_bind_int64(ins.stmt, 8, static_cast<sqlite3_int64>(grant.seq));
        bindText(ins.stmt, 9, raw_envelope);
        sqlite3_bind_int64(ins.stmt, 10, static_cast<sqlite3_int64>(now));
        if (sqlite3_step(ins.stmt) != SQLITE_DONE) {
            error = sqlite3_errmsg(m_db);
            return false;
        }
        changed = true;
        return true;
    }
    if (kind == peeria::moderation::kRevokeEnvelopeKind) {
        peeria::moderation::ModerationRevoke revoke;
        if (!peeria::moderation::verifyModerationRevokeEnvelope(
                raw_envelope, now, 300, revoke, error))
            return false;
        std::lock_guard<std::mutex> lock(m_mutex);
        {
            Stmt gsel;
            if (!prepare(m_db,
                         "SELECT delegator FROM moderation_grants WHERE grant_id = ? LIMIT 1;",
                         gsel, error))
                return false;
            bindText(gsel.stmt, 1, revoke.grant_id);
            if (sqlite3_step(gsel.stmt) == SQLITE_ROW &&
                colText(gsel.stmt, 0) != revoke.delegator) {
                error = "moderation revoke delegator does not match grant";
                return false;
            }
        }
        Stmt ins;
        if (!prepare(m_db,
                     "INSERT INTO moderation_revokes(grant_id, delegator, issued_at, "
                     "seq, raw, updated_at) VALUES(?, ?, ?, ?, ?, ?) "
                     "ON CONFLICT(grant_id) DO UPDATE SET "
                     "delegator=excluded.delegator, issued_at=excluded.issued_at, "
                     "seq=excluded.seq, raw=excluded.raw, updated_at=excluded.updated_at;",
                     ins, error))
            return false;
        bindText(ins.stmt, 1, revoke.grant_id);
        bindText(ins.stmt, 2, revoke.delegator);
        sqlite3_bind_int64(ins.stmt, 3, static_cast<sqlite3_int64>(revoke.issued_at));
        sqlite3_bind_int64(ins.stmt, 4, static_cast<sqlite3_int64>(revoke.seq));
        bindText(ins.stmt, 5, raw_envelope);
        sqlite3_bind_int64(ins.stmt, 6, static_cast<sqlite3_int64>(now));
        if (sqlite3_step(ins.stmt) != SQLITE_DONE) {
            error = sqlite3_errmsg(m_db);
            return false;
        }
        changed = true;
        return true;
    }
    if (kind == peeria::moderation::kUserBanEnvelopeKind) {
        peeria::moderation::UserBanRecord ban;
        if (!peeria::moderation::verifyUserBanEnvelope(raw_envelope, now, 300,
                                                       ban, error))
            return false;
        std::lock_guard<std::mutex> lock(m_mutex);
        Stmt exists;
        if (!prepare(m_db, "SELECT 1 FROM user_bans WHERE id = ? LIMIT 1;",
                     exists, error))
            return false;
        bindText(exists.stmt, 1, ban.id);
        if (sqlite3_step(exists.stmt) == SQLITE_ROW)
            return true;
        Stmt ins;
        if (!prepare(m_db,
                     "INSERT INTO user_bans(id, owner, target, action, scope, "
                     "issued_at, seq, raw, received_at) VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?);",
                     ins, error))
            return false;
        bindText(ins.stmt, 1, ban.id);
        bindText(ins.stmt, 2, ban.owner);
        bindText(ins.stmt, 3, ban.target);
        bindText(ins.stmt, 4, ban.action);
        bindText(ins.stmt, 5, ban.scope);
        sqlite3_bind_int64(ins.stmt, 6, static_cast<sqlite3_int64>(ban.issued_at));
        sqlite3_bind_int64(ins.stmt, 7, static_cast<sqlite3_int64>(ban.seq));
        bindText(ins.stmt, 8, raw_envelope);
        sqlite3_bind_int64(ins.stmt, 9, static_cast<sqlite3_int64>(now));
        if (sqlite3_step(ins.stmt) != SQLITE_DONE) {
            error = sqlite3_errmsg(m_db);
            return false;
        }
        changed = true;
        return true;
    }
    peeria::moderation::ModerationAction action;
    peeria::moderation::ModerationGrant delegation;
    if (!peeria::moderation::verifyModerationActionEnvelope(
            raw_envelope, now, 300, action, &delegation, error))
        return false;
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!delegation.id.empty()) {
        Stmt gexists;
        if (!prepare(m_db,
                     "SELECT seq FROM moderation_grants WHERE grant_id = ? LIMIT 1;",
                     gexists, error))
            return false;
        bindText(gexists.stmt, 1, delegation.id);
        int grc = sqlite3_step(gexists.stmt);
        bool store_grant = true;
        if (grc == SQLITE_ROW) {
            if (colInt64(gexists.stmt, 0) > delegation.seq) {
                error = "stale moderation grant";
                return false;
            }
            if (colInt64(gexists.stmt, 0) == delegation.seq)
                store_grant = false;
        } else if (grc != SQLITE_DONE) {
            error = sqlite3_errmsg(m_db);
            return false;
        }
        if (store_grant) {
            Stmt gins;
            if (!prepare(m_db,
                         "INSERT INTO moderation_grants(grant_id, delegator, moderator, "
                         "scope, post_id, issued_at, expires_at, seq, raw, updated_at) "
                         "VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "
                         "ON CONFLICT(grant_id) DO UPDATE SET "
                         "delegator=excluded.delegator, moderator=excluded.moderator, "
                         "scope=excluded.scope, post_id=excluded.post_id, "
                         "issued_at=excluded.issued_at, expires_at=excluded.expires_at, "
                         "seq=excluded.seq, raw=excluded.raw, updated_at=excluded.updated_at;",
                         gins, error))
                return false;
            bindText(gins.stmt, 1, delegation.id);
            bindText(gins.stmt, 2, delegation.delegator);
            bindText(gins.stmt, 3, delegation.moderator);
            bindText(gins.stmt, 4, delegation.scope);
            bindText(gins.stmt, 5, delegation.post_id);
            sqlite3_bind_int64(gins.stmt, 6,
                               static_cast<sqlite3_int64>(delegation.issued_at));
            sqlite3_bind_int64(gins.stmt, 7,
                               static_cast<sqlite3_int64>(delegation.expires_at));
            sqlite3_bind_int64(gins.stmt, 8,
                               static_cast<sqlite3_int64>(delegation.seq));
            bindText(gins.stmt, 9, action.delegation);
            sqlite3_bind_int64(gins.stmt, 10, static_cast<sqlite3_int64>(now));
            if (sqlite3_step(gins.stmt) != SQLITE_DONE) {
                error = sqlite3_errmsg(m_db);
                return false;
            }
            changed = true;
        }
        Stmt rev;
        if (!prepare(m_db,
                     "SELECT delegator FROM moderation_revokes WHERE grant_id = ? LIMIT 1;",
                     rev, error))
            return false;
        bindText(rev.stmt, 1, delegation.id);
        if (sqlite3_step(rev.stmt) == SQLITE_ROW &&
            colText(rev.stmt, 0) == delegation.delegator) {
            error = "delegated moderator grant has been revoked";
            return false;
        }
        Stmt gsel;
        if (!prepare(m_db,
                     "SELECT seq FROM moderation_grants WHERE grant_id = ? LIMIT 1;",
                     gsel, error))
            return false;
        bindText(gsel.stmt, 1, delegation.id);
        if (sqlite3_step(gsel.stmt) == SQLITE_ROW &&
            colInt64(gsel.stmt, 0) > delegation.seq) {
            error = "stale moderation grant";
            return false;
        }
    }
    {
        Stmt exists;
        if (!prepare(m_db, "SELECT 1 FROM moderation_actions WHERE id = ? LIMIT 1;",
                     exists, error))
            return false;
        bindText(exists.stmt, 1, action.id);
        if (sqlite3_step(exists.stmt) == SQLITE_ROW)
            return true;
    }
    Stmt ins;
    if (!prepare(m_db,
                 "INSERT INTO moderation_actions(id, action, author, actor, post_id, "
                 "activity_id, target_author, issued_at, seq, raw, received_at) "
                 "VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?);",
                 ins, error))
        return false;
    bindText(ins.stmt, 1, action.id);
    bindText(ins.stmt, 2, action.action);
    bindText(ins.stmt, 3, action.author);
    bindText(ins.stmt, 4, action.actor);
    bindText(ins.stmt, 5, action.post_id);
    bindText(ins.stmt, 6, action.activity_id);
    bindText(ins.stmt, 7, action.target_author);
    sqlite3_bind_int64(ins.stmt, 8, static_cast<sqlite3_int64>(action.issued_at));
    sqlite3_bind_int64(ins.stmt, 9, static_cast<sqlite3_int64>(action.seq));
    bindText(ins.stmt, 10, raw_envelope);
    sqlite3_bind_int64(ins.stmt, 11, static_cast<sqlite3_int64>(now));
    if (sqlite3_step(ins.stmt) != SQLITE_DONE) {
        error = sqlite3_errmsg(m_db);
        return false;
    }
    changed = true;
    return true;
}

bool CatalogStore::listModerationRecordsForPost(
    const std::string &post_id, size_t limit, std::vector<std::string> &raws,
    std::string &error) const
{
    error.clear();
    raws.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    if (!isHex(post_id, 64)) {
        error = "post id must be 64 hex";
        return false;
    }
    if (limit == 0 || limit > 256)
        limit = 128;
    std::lock_guard<std::mutex> lock(m_mutex);
    std::string post_author;
    {
        std::string raw;
        if (loadEntryRawById(m_db, post_id, raw)) {
            FeedEntry entry;
            std::string perr;
            if (parseFeedEntryJson(raw, entry, perr))
                post_author = entry.author;
        }
    }
    {
        Stmt grants;
        if (!prepare(m_db,
                     "SELECT raw FROM moderation_grants "
                     "WHERE post_id = ? OR (scope = 'all' AND delegator = ?) "
                     "ORDER BY issued_at ASC, grant_id ASC LIMIT ?;",
                     grants, error))
            return false;
        bindText(grants.stmt, 1, post_id);
        bindText(grants.stmt, 2, post_author);
        sqlite3_bind_int64(grants.stmt, 3,
                           static_cast<sqlite3_int64>(limit - raws.size()));
        while (sqlite3_step(grants.stmt) == SQLITE_ROW) {
            raws.push_back(colText(grants.stmt, 0));
            if (raws.size() >= limit)
                break;
        }
    }
    Stmt sel;
    if (raws.size() < limit) {
        if (!prepare(m_db,
                     "SELECT raw FROM moderation_actions "
                     "WHERE post_id = ? OR (post_id = '' AND author = ?) "
                     "ORDER BY issued_at ASC, id ASC LIMIT ?;",
                     sel, error))
            return false;
        bindText(sel.stmt, 1, post_id);
        bindText(sel.stmt, 2, post_author);
        sqlite3_bind_int64(sel.stmt, 3,
                           static_cast<sqlite3_int64>(limit - raws.size()));
        while (true) {
            int rc = sqlite3_step(sel.stmt);
            if (rc == SQLITE_ROW) {
                raws.push_back(colText(sel.stmt, 0));
                if (raws.size() >= limit)
                    break;
            } else if (rc == SQLITE_DONE) {
                break;
            } else {
                error = sqlite3_errmsg(m_db);
                return false;
            }
        }
    }
    if (raws.size() < limit) {
        Stmt rev;
        if (!prepare(m_db,
                     "SELECT raw FROM moderation_revokes "
                     "ORDER BY issued_at ASC, grant_id ASC LIMIT ?;",
                     rev, error))
            return false;
        sqlite3_bind_int64(rev.stmt, 1,
                           static_cast<sqlite3_int64>(limit - raws.size()));
        while (sqlite3_step(rev.stmt) == SQLITE_ROW) {
            raws.push_back(colText(rev.stmt, 0));
            if (raws.size() >= limit)
                break;
        }
    }
    if (!post_author.empty() && raws.size() < limit) {
        Stmt bans;
        if (!prepare(m_db,
                     "SELECT raw FROM user_bans "
                     "WHERE owner = ? AND scope IN ('all','comments') "
                     "ORDER BY issued_at ASC, id ASC LIMIT ?;",
                     bans, error))
            return false;
        bindText(bans.stmt, 1, post_author);
        sqlite3_bind_int64(bans.stmt, 2,
                           static_cast<sqlite3_int64>(limit - raws.size()));
        while (sqlite3_step(bans.stmt) == SQLITE_ROW) {
            raws.push_back(colText(bans.stmt, 0));
            if (raws.size() >= limit)
                break;
        }
    }
    return true;
}

bool CatalogStore::listModerationActionsForPost(
    const std::string &post_id_in, size_t limit,
    std::vector<peeria::moderation::ModerationAction> &out,
    std::string &error) const
{
    error.clear();
    out.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::string post_id = post_id_in;
    std::transform(post_id.begin(), post_id.end(), post_id.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (!isHex(post_id, 64)) {
        error = "post id must be 64 hex";
        return false;
    }
    if (limit == 0 || limit > 500)
        limit = 100;
    std::lock_guard<std::mutex> lock(m_mutex);
    std::string post_author;
    {
        std::string raw;
        if (loadEntryRawById(m_db, post_id, raw)) {
            FeedEntry entry;
            std::string perr;
            if (parseFeedEntryJson(raw, entry, perr))
                post_author = entry.author;
        }
    }
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT id, action, author, actor, post_id, activity_id, "
                 "target_author, issued_at, seq FROM moderation_actions "
                 "WHERE post_id = ? OR (post_id = '' AND author = ?) "
                 "ORDER BY issued_at ASC, id ASC LIMIT ?;",
                 sel, error))
        return false;
    bindText(sel.stmt, 1, post_id);
    bindText(sel.stmt, 2, post_author);
    sqlite3_bind_int64(sel.stmt, 3, static_cast<sqlite3_int64>(limit));
    while (true) {
        int rc = sqlite3_step(sel.stmt);
        if (rc == SQLITE_ROW) {
            peeria::moderation::ModerationAction a;
            a.id = colText(sel.stmt, 0);
            a.action = colText(sel.stmt, 1);
            a.author = colText(sel.stmt, 2);
            a.actor = colText(sel.stmt, 3);
            a.post_id = colText(sel.stmt, 4);
            a.activity_id = colText(sel.stmt, 5);
            a.target_author = colText(sel.stmt, 6);
            a.issued_at = colInt64(sel.stmt, 7);
            a.seq = colInt64(sel.stmt, 8);
            out.push_back(std::move(a));
        } else if (rc == SQLITE_DONE) {
            break;
        } else {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    return true;
}

bool CatalogStore::listModerationGrantsForPost(
    const std::string &post_id_in,
    std::vector<ModerationGrantStatus> &out, std::string &error) const
{
    error.clear();
    out.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::string post_id = post_id_in;
    std::transform(post_id.begin(), post_id.end(), post_id.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (!isHex(post_id, 64)) {
        error = "post id must be 64 hex";
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    std::string post_author;
    {
        std::string raw;
        if (loadEntryRawById(m_db, post_id, raw)) {
            FeedEntry entry;
            std::string perr;
            if (parseFeedEntryJson(raw, entry, perr))
                post_author = entry.author;
        }
    }
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT g.grant_id, g.delegator, g.moderator, g.scope, "
                 "g.post_id, g.issued_at, g.expires_at, g.seq, "
                 "CASE WHEN r.grant_id IS NULL THEN 0 ELSE 1 END "
                 "FROM moderation_grants g "
                 "LEFT JOIN moderation_revokes r ON r.grant_id = g.grant_id "
                 "  AND r.delegator = g.delegator "
                 "WHERE g.post_id = ? OR (g.scope = 'all' AND g.delegator = ?) "
                 "ORDER BY g.issued_at ASC, g.grant_id ASC LIMIT 256;",
                 sel, error))
        return false;
    bindText(sel.stmt, 1, post_id);
    bindText(sel.stmt, 2, post_author);
    while (true) {
        int rc = sqlite3_step(sel.stmt);
        if (rc == SQLITE_ROW) {
            ModerationGrantStatus st;
            st.grant.id = colText(sel.stmt, 0);
            st.grant.delegator = colText(sel.stmt, 1);
            st.grant.moderator = colText(sel.stmt, 2);
            st.grant.scope = colText(sel.stmt, 3);
            st.grant.post_id = colText(sel.stmt, 4);
            st.grant.issued_at = colInt64(sel.stmt, 5);
            st.grant.expires_at = colInt64(sel.stmt, 6);
            st.grant.seq = colInt64(sel.stmt, 7);
            st.revoked = colInt64(sel.stmt, 8) != 0;
            out.push_back(std::move(st));
        } else if (rc == SQLITE_DONE) {
            break;
        } else {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    return true;
}

bool CatalogStore::getModerationGrant(
    const std::string &grant_id_in, peeria::moderation::ModerationGrant &out,
    std::string &error) const
{
    error.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::string grant_id = grant_id_in;
    std::transform(grant_id.begin(), grant_id.end(), grant_id.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (!isHex(grant_id, 64)) {
        error = "grant_id must be 64 hex";
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT grant_id, delegator, moderator, scope, post_id, "
                 "issued_at, expires_at, seq FROM moderation_grants "
                 "WHERE grant_id = ? LIMIT 1;",
                 sel, error))
        return false;
    bindText(sel.stmt, 1, grant_id);
    int rc = sqlite3_step(sel.stmt);
    if (rc == SQLITE_ROW) {
        out.id = colText(sel.stmt, 0);
        out.delegator = colText(sel.stmt, 1);
        out.moderator = colText(sel.stmt, 2);
        out.scope = colText(sel.stmt, 3);
        out.post_id = colText(sel.stmt, 4);
        out.issued_at = colInt64(sel.stmt, 5);
        out.expires_at = colInt64(sel.stmt, 6);
        out.seq = colInt64(sel.stmt, 7);
        return true;
    }
    if (rc == SQLITE_DONE) {
        error = "moderation grant not found";
        return false;
    }
    error = sqlite3_errmsg(m_db);
    return false;
}

bool CatalogStore::listUserBanRecords(const std::string &owner_in,
                                      size_t limit,
                                      std::vector<std::string> &raws,
                                      std::string &error) const
{
    error.clear();
    raws.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::string owner = owner_in;
    std::transform(owner.begin(), owner.end(), owner.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (!isHex(owner, 64)) {
        error = "owner must be 64 hex";
        return false;
    }
    if (limit == 0 || limit > 500)
        limit = 100;
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT raw FROM user_bans WHERE owner = ? "
                 "ORDER BY issued_at ASC, id ASC LIMIT ?;",
                 sel, error))
        return false;
    bindText(sel.stmt, 1, owner);
    sqlite3_bind_int64(sel.stmt, 2, static_cast<sqlite3_int64>(limit));
    while (sqlite3_step(sel.stmt) == SQLITE_ROW) {
        raws.push_back(colText(sel.stmt, 0));
        if (raws.size() >= limit)
            break;
    }
    return true;
}

bool CatalogStore::applyPostOverlayEnvelope(
    const std::string &raw_envelope, uint64_t now, bool &changed,
    peeria::post::PostOverlayRecord *parsed, std::string &error)
{
    changed = false;
    error.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    peeria::post::PostOverlayRecord record;
    if (!peeria::post::verifyPostOverlayEnvelope(raw_envelope, now, 300,
                                                 record, error))
        return false;
    std::lock_guard<std::mutex> lock(m_mutex);
    std::string entry_raw;
    if (!loadEntryRawById(m_db, record.post_id, entry_raw)) {
        error = "post not found";
        return false;
    }
    FeedEntry entry;
    if (!parseFeedEntryJson(entry_raw, entry, error))
        return false;
    if (entry.author != record.author) {
        error = "post overlay author does not match post author";
        return false;
    }
    StoredPostOverlayRow existing;
    if (!loadPostOverlayRowLocked(m_db, record.post_id, existing, error))
        return false;
    if (existing.exists) {
        if (existing.author != record.author) {
            error = "post overlay author does not match post author";
            return false;
        }
        if (existing.action == "retract" && record.action == "update") {
            error = "post has been retracted";
            return false;
        }
        if (existing.seq > record.seq) {
            error = "stale post overlay";
            return false;
        }
        if (existing.seq == record.seq) {
            if (existing.raw == raw_envelope &&
                existing.action == record.action)
                return true;
            error = "conflicting post overlay at the same sequence";
            return false;
        }
    }
    Stmt ins;
    if (!prepare(m_db,
                 "INSERT INTO post_overlays(post_id, author, action, seq, "
                 "issued_at, hashtags, discoverable, has_comment_policy, "
                 "comment_policy, reason, raw, received_at) "
                 "VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "
                 "ON CONFLICT(post_id) DO UPDATE SET "
                 "author=excluded.author, action=excluded.action, "
                 "seq=excluded.seq, issued_at=excluded.issued_at, "
                 "hashtags=excluded.hashtags, discoverable=excluded.discoverable, "
                 "has_comment_policy=excluded.has_comment_policy, "
                 "comment_policy=excluded.comment_policy, reason=excluded.reason, "
                 "raw=excluded.raw, received_at=excluded.received_at;",
                 ins, error))
        return false;
    bindText(ins.stmt, 1, record.post_id);
    bindText(ins.stmt, 2, record.author);
    bindText(ins.stmt, 3, record.action);
    sqlite3_bind_int64(ins.stmt, 4, static_cast<sqlite3_int64>(record.seq));
    sqlite3_bind_int64(ins.stmt, 5, static_cast<sqlite3_int64>(record.issued_at));
    bindText(ins.stmt, 6, joinOverlayTags(record.hashtags));
    sqlite3_bind_int(ins.stmt, 7, record.discoverable ? 1 : 0);
    sqlite3_bind_int(ins.stmt, 8, record.has_comment_policy ? 1 : 0);
    bindText(ins.stmt, 9,
             record.has_comment_policy
                 ? peer::audiencePolicyName(record.comment_policy)
                 : std::string());
    bindText(ins.stmt, 10, record.reason);
    bindText(ins.stmt, 11, raw_envelope);
    sqlite3_bind_int64(ins.stmt, 12, static_cast<sqlite3_int64>(now));
    if (sqlite3_step(ins.stmt) != SQLITE_DONE) {
        error = sqlite3_errmsg(m_db);
        return false;
    }
    if (!indexEntryLocked(entry, entry_raw, error))
        return false;
    changed = true;
    if (parsed)
        *parsed = record;
    return true;
}

bool CatalogStore::getPostOverlay(const std::string &post_id_in,
                                  peeria::post::PostOverlayRecord &out,
                                  bool &exists, std::string &error) const
{
    error.clear();
    out = peeria::post::PostOverlayRecord();
    exists = false;
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::string post_id = post_id_in;
    std::transform(post_id.begin(), post_id.end(), post_id.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (!isHex(post_id, 64)) {
        error = "post id must be 64 hex";
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    StoredPostOverlayRow row;
    if (!loadPostOverlayRowLocked(m_db, post_id, row, error))
        return false;
    if (!row.exists)
        return true;
    exists = true;
    out.action = row.action;
    out.post_id = post_id;
    out.author = row.author;
    out.seq = row.seq;
    out.issued_at = row.issued_at;
    out.hashtags = splitOverlayTags(row.hashtags);
    out.discoverable = row.discoverable;
    out.has_comment_policy = row.has_comment_policy;
    if (row.has_comment_policy) {
        if (!peer::parseAudiencePolicyName(row.comment_policy,
                                           out.comment_policy, error))
            return false;
    }
    out.reason = row.reason;
    return true;
}

bool CatalogStore::getPostOverlayRaw(const std::string &post_id_in,
                                     std::string &raw, bool &exists,
                                     std::string &error) const
{
    error.clear();
    raw.clear();
    exists = false;
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::string post_id = post_id_in;
    std::transform(post_id.begin(), post_id.end(), post_id.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (!isHex(post_id, 64)) {
        error = "post id must be 64 hex";
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    StoredPostOverlayRow row;
    if (!loadPostOverlayRowLocked(m_db, post_id, row, error))
        return false;
    if (!row.exists)
        return true;
    exists = true;
    raw = row.raw;
    return true;
}

bool CatalogStore::isPostRetracted(const std::string &post_id, bool &retracted,
                                   std::string &error) const
{
    peeria::post::PostOverlayRecord record;
    bool exists = false;
    if (!getPostOverlay(post_id, record, exists, error))
        return false;
    retracted = exists && record.action == "retract";
    return true;
}

bool CatalogStore::effectivePostMetadata(const std::string &post_id_in,
                                         PostMetadata &out, bool &retracted,
                                         std::string &error) const
{
    error.clear();
    out = PostMetadata();
    retracted = false;
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::string post_id = post_id_in;
    std::transform(post_id.begin(), post_id.end(), post_id.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (!isHex(post_id, 64)) {
        error = "post id must be 64 hex";
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    std::string entry_raw;
    if (!loadEntryRawById(m_db, post_id, entry_raw)) {
        error = "entry not found";
        return false;
    }
    FeedEntry entry;
    if (!parseFeedEntryJson(entry_raw, entry, error))
        return false;
    return computeEffectivePostMetadataLocked(m_db, entry, out, retracted,
                                              nullptr, error);
}

bool CatalogStore::getLiveStateRecord(const std::string &event_id_in,
                                      live::LiveStateRecord &out, bool &found,
                                      std::string &error) const
{
    error.clear();
    out = live::LiveStateRecord();
    found = false;
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::string event_id = event_id_in;
    std::transform(event_id.begin(), event_id.end(), event_id.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (!isHex(event_id, 64)) {
        error = "live event id must be 64 hex";
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db, "SELECT raw FROM live_states WHERE event_id = ? LIMIT 1;",
                 sel, error))
        return false;
    bindText(sel.stmt, 1, event_id);
    int rc = sqlite3_step(sel.stmt);
    if (rc == SQLITE_DONE)
        return true;
    if (rc != SQLITE_ROW) {
        error = sqlite3_errmsg(m_db);
        return false;
    }
    const std::string raw = colText(sel.stmt, 0);
    bool present = false;
    if (!live::parseLiveStateExtra(raw, out, present, error))
        return false;
    if (!present) {
        error = "stored live_state record is invalid";
        return false;
    }
    found = true;
    return true;
}

bool CatalogStore::liveAudienceAllows(
    const std::string &author, const live::LiveAudience &audience,
    const std::string &viewer, bool viewer_is_contact,
    const std::vector<std::string> &proof_envelopes, uint64_t now,
    std::string &error) const
{
    error.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    return live::liveAudienceAllows(audience, author, viewer, viewer_is_contact,
                                    proof_envelopes, now, lookupFollowStateCb,
                                    m_db, error);
}

bool CatalogStore::purgeCollection(const std::string &id_in,
                                   std::string &error)
{
    error.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::string id = id_in;
    std::transform(id.begin(), id.end(), id.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (!isHex(id, 64)) {
        error = "collection id must be 64 hex";
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!exec("BEGIN IMMEDIATE;", error)) {
        exec("ROLLBACK;", error);
        return false;
    }
    const char *tables[] = {
        "collection_have_blocks", "collection_sources",
        "collection_block_hashes", "collection_files",
        "collection_pins", "collections_fts",
    };
    for (const char *table : tables) {
        const bool fts = std::strcmp(table, "collections_fts") == 0;
        const std::string sql = std::string("DELETE FROM ") + table +
            (fts ? " WHERE collection_id = ?;" : " WHERE collection_id = ?;");
        Stmt del;
        if (!prepare(m_db, sql.c_str(), del, error)) {
            exec("ROLLBACK;", error);
            return false;
        }
        bindText(del.stmt, 1, id);
        if (sqlite3_step(del.stmt) != SQLITE_DONE) {
            error = sqlite3_errmsg(m_db);
            exec("ROLLBACK;", error);
            return false;
        }
    }
    {
        Stmt del;
        if (!prepare(m_db, "DELETE FROM collections WHERE id = ?;", del,
                     error)) {
            exec("ROLLBACK;", error);
            return false;
        }
        bindText(del.stmt, 1, id);
        if (sqlite3_step(del.stmt) != SQLITE_DONE) {
            error = sqlite3_errmsg(m_db);
            exec("ROLLBACK;", error);
            return false;
        }
    }
    if (!exec("COMMIT;", error)) {
        exec("ROLLBACK;", error);
        return false;
    }
    return true;
}

bool CatalogStore::applyChannelManifestEnvelope(
    const std::string &raw_envelope, uint64_t now, bool &changed,
    peeria::channel::ChannelManifest *parsed, std::string &error)
{
    changed = false;
    error.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    peeria::channel::ChannelManifest manifest;
    if (!peeria::channel::verifyManifestEnvelope(raw_envelope, now, 300,
                                                 manifest, error))
        return false;
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT seq, raw FROM channel_manifests "
                 "WHERE tag = ? AND owner = ? LIMIT 1;",
                 sel, error))
        return false;
    bindText(sel.stmt, 1, manifest.tag);
    bindText(sel.stmt, 2, manifest.owner);
    int rc = sqlite3_step(sel.stmt);
    if (rc == SQLITE_ROW) {
        const uint64_t old_seq = colInt64(sel.stmt, 0);
        const std::string old_raw = colText(sel.stmt, 1);
        if (old_seq > manifest.seq) {
            error = "stale channel manifest";
            return false;
        }
        if (old_seq == manifest.seq) {
            if (old_raw == raw_envelope)
                return true;
            error = "conflicting channel manifest at the same sequence";
            return false;
        }
    } else if (rc != SQLITE_DONE) {
        error = sqlite3_errmsg(m_db);
        return false;
    }
    Stmt ins;
    if (!prepare(m_db,
                 "INSERT INTO channel_manifests(tag, owner, seq, issued_at, "
                 "title, description, rules, moderators, raw, updated_at) "
                 "VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, ?) "
                 "ON CONFLICT(tag, owner) DO UPDATE SET "
                 "seq=excluded.seq, issued_at=excluded.issued_at, "
                 "title=excluded.title, description=excluded.description, "
                 "rules=excluded.rules, moderators=excluded.moderators, "
                 "raw=excluded.raw, updated_at=excluded.updated_at;",
                 ins, error))
        return false;
    bindText(ins.stmt, 1, manifest.tag);
    bindText(ins.stmt, 2, manifest.owner);
    sqlite3_bind_int64(ins.stmt, 3, static_cast<sqlite3_int64>(manifest.seq));
    sqlite3_bind_int64(ins.stmt, 4,
                       static_cast<sqlite3_int64>(manifest.issued_at));
    bindText(ins.stmt, 5, manifest.title);
    bindText(ins.stmt, 6, manifest.description);
    bindText(ins.stmt, 7, manifest.rules);
    bindText(ins.stmt, 8, joinOverlayTags(manifest.moderators));
    bindText(ins.stmt, 9, raw_envelope);
    sqlite3_bind_int64(ins.stmt, 10, static_cast<sqlite3_int64>(now));
    if (sqlite3_step(ins.stmt) != SQLITE_DONE) {
        error = sqlite3_errmsg(m_db);
        return false;
    }
    changed = true;
    if (parsed)
        *parsed = manifest;
    return true;
}

bool CatalogStore::getChannelManifest(const std::string &tag_in,
                                      const std::string &owner_in,
                                      peeria::channel::ChannelManifest &out,
                                      bool &exists, std::string &error) const
{
    error.clear();
    out = peeria::channel::ChannelManifest();
    exists = false;
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    const std::string tag = hashtags::canonicalize(tag_in);
    const std::string owner = [&]() {
        std::string s = owner_in;
        std::transform(s.begin(), s.end(), s.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return s;
    }();
    if (!hashtags::isValidCanonical(tag) || !isHex(owner, 64)) {
        error = "channel manifest requires canonical tag and 64-hex owner";
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT owner, tag, title, description, rules, moderators, "
                 "seq, issued_at FROM channel_manifests "
                 "WHERE tag = ? AND owner = ? LIMIT 1;",
                 sel, error))
        return false;
    bindText(sel.stmt, 1, tag);
    bindText(sel.stmt, 2, owner);
    int rc = sqlite3_step(sel.stmt);
    if (rc == SQLITE_DONE)
        return true;
    if (rc != SQLITE_ROW) {
        error = sqlite3_errmsg(m_db);
        return false;
    }
    exists = true;
    out.owner = colText(sel.stmt, 0);
    out.tag = colText(sel.stmt, 1);
    out.title = colText(sel.stmt, 2);
    out.description = colText(sel.stmt, 3);
    out.rules = colText(sel.stmt, 4);
    out.moderators = splitOverlayTags(colText(sel.stmt, 5));
    out.seq = colInt64(sel.stmt, 6);
    out.issued_at = colInt64(sel.stmt, 7);
    return true;
}

bool CatalogStore::listChannelManifests(
    const std::string &tag_filter_in, const std::string &owner_filter_in,
    size_t limit, std::vector<StoredChannelManifest> &out,
    std::string &error) const
{
    error.clear();
    out.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    if (limit == 0 || limit > 200)
        limit = 100;
    std::string tag_filter;
    if (!tag_filter_in.empty()) {
        tag_filter = hashtags::canonicalize(tag_filter_in);
        if (!hashtags::isValidCanonical(tag_filter)) {
            error = "invalid channel tag";
            return false;
        }
    }
    std::string owner_filter;
    if (!owner_filter_in.empty()) {
        owner_filter = owner_filter_in;
        std::transform(owner_filter.begin(), owner_filter.end(),
                       owner_filter.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (!isHex(owner_filter, 64)) {
            error = "owner filter must be 64 hex";
            return false;
        }
    }
    std::string sql =
        "SELECT tag, owner, title, description, rules, moderators, seq, "
        "issued_at, raw FROM channel_manifests WHERE 1 = 1";
    if (!tag_filter.empty())
        sql += " AND tag = ?";
    if (!owner_filter.empty())
        sql += " AND owner = ?";
    sql += " ORDER BY updated_at DESC, tag ASC, owner ASC LIMIT ?;";
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db, sql.c_str(), sel, error))
        return false;
    int idx = 1;
    if (!tag_filter.empty())
        bindText(sel.stmt, idx++, tag_filter);
    if (!owner_filter.empty())
        bindText(sel.stmt, idx++, owner_filter);
    sqlite3_bind_int64(sel.stmt, idx, static_cast<sqlite3_int64>(limit));
    while (true) {
        int rc = sqlite3_step(sel.stmt);
        if (rc == SQLITE_ROW) {
            StoredChannelManifest item;
            item.manifest.tag = colText(sel.stmt, 0);
            item.manifest.owner = colText(sel.stmt, 1);
            item.manifest.title = colText(sel.stmt, 2);
            item.manifest.description = colText(sel.stmt, 3);
            item.manifest.rules = colText(sel.stmt, 4);
            item.manifest.moderators = splitOverlayTags(colText(sel.stmt, 5));
            item.manifest.seq = colInt64(sel.stmt, 6);
            item.manifest.issued_at = colInt64(sel.stmt, 7);
            item.raw = colText(sel.stmt, 8);
            out.push_back(std::move(item));
        } else if (rc == SQLITE_DONE) {
            break;
        } else {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    return true;
}

bool CatalogStore::getChannelManifestRaw(const std::string &tag_in,
                                         const std::string &owner_in,
                                         std::string &raw, bool &exists,
                                         std::string &error) const
{
    error.clear();
    raw.clear();
    exists = false;
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    const std::string tag = hashtags::canonicalize(tag_in);
    std::string owner = owner_in;
    std::transform(owner.begin(), owner.end(), owner.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (!hashtags::isValidCanonical(tag) || !isHex(owner, 64)) {
        error = "channel manifest requires canonical tag and 64-hex owner";
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT raw FROM channel_manifests "
                 "WHERE tag = ? AND owner = ? LIMIT 1;",
                 sel, error))
        return false;
    bindText(sel.stmt, 1, tag);
    bindText(sel.stmt, 2, owner);
    int rc = sqlite3_step(sel.stmt);
    if (rc == SQLITE_ROW) {
        exists = true;
        raw = colText(sel.stmt, 0);
        return true;
    }
    if (rc == SQLITE_DONE)
        return true;
    error = sqlite3_errmsg(m_db);
    return false;
}

bool CatalogStore::applyChannelActionEnvelope(
    const std::string &raw_envelope, uint64_t now, bool &changed,
    peeria::channel::ChannelAction *parsed, std::string &error)
{
    changed = false;
    error.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    peeria::channel::ChannelAction action;
    peeria::channel::ChannelManifest proof_manifest;
    if (!peeria::channel::verifyActionEnvelope(raw_envelope, now, 300, action,
                                               &proof_manifest, error))
        return false;
    if (!action.manifest.empty()) {
        bool manifest_changed = false;
        std::string manifest_error;
        /* Best-effort persist the embedded manifest proof; if it is stale a
           newer local manifest remains and is checked below. */
        (void)applyChannelManifestEnvelope(action.manifest, now,
                                           manifest_changed, nullptr,
                                           manifest_error);
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    if (action.actor != action.owner) {
        Stmt sel;
        if (!prepare(m_db,
                     "SELECT owner, tag, title, description, rules, "
                     "moderators, seq, issued_at FROM channel_manifests "
                     "WHERE tag = ? AND owner = ? LIMIT 1;",
                     sel, error))
            return false;
        bindText(sel.stmt, 1, action.channel_tag);
        bindText(sel.stmt, 2, action.owner);
        int rc = sqlite3_step(sel.stmt);
        if (rc != SQLITE_ROW) {
            error = "channel manifest required for moderator action";
            return false;
        }
        peeria::channel::ChannelManifest current;
        current.owner = colText(sel.stmt, 0);
        current.tag = colText(sel.stmt, 1);
        current.title = colText(sel.stmt, 2);
        current.description = colText(sel.stmt, 3);
        current.rules = colText(sel.stmt, 4);
        current.moderators = splitOverlayTags(colText(sel.stmt, 5));
        current.seq = colInt64(sel.stmt, 6);
        current.issued_at = colInt64(sel.stmt, 7);
        if (!peeria::channel::manifestModeratorAuthorized(current,
                                                          action.actor)) {
            error = "channel moderator is no longer authorized";
            return false;
        }
    }
    const std::string id = sha256Hex(raw_envelope);
    {
        Stmt exists;
        if (!prepare(m_db, "SELECT 1 FROM channel_actions WHERE id = ? LIMIT 1;",
                     exists, error))
            return false;
        bindText(exists.stmt, 1, id);
        if (sqlite3_step(exists.stmt) == SQLITE_ROW)
            return true;
    }
    Stmt ins;
    if (!prepare(m_db,
                 "INSERT INTO channel_actions(id, channel_tag, owner, actor, "
                 "action, post_id, target_author, issued_at, seq, raw, "
                 "received_at) VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?);",
                 ins, error))
        return false;
    bindText(ins.stmt, 1, id);
    bindText(ins.stmt, 2, action.channel_tag);
    bindText(ins.stmt, 3, action.owner);
    bindText(ins.stmt, 4, action.actor);
    bindText(ins.stmt, 5, action.action);
    bindText(ins.stmt, 6, action.post_id);
    bindText(ins.stmt, 7, action.target_author);
    sqlite3_bind_int64(ins.stmt, 8, static_cast<sqlite3_int64>(action.issued_at));
    sqlite3_bind_int64(ins.stmt, 9, static_cast<sqlite3_int64>(action.seq));
    bindText(ins.stmt, 10, raw_envelope);
    sqlite3_bind_int64(ins.stmt, 11, static_cast<sqlite3_int64>(now));
    if (sqlite3_step(ins.stmt) != SQLITE_DONE) {
        error = sqlite3_errmsg(m_db);
        return false;
    }
    changed = true;
    if (parsed)
        *parsed = action;
    return true;
}

bool CatalogStore::listChannelActions(
    const std::string &tag_filter_in, const std::string &owner_filter_in,
    size_t limit, std::vector<StoredChannelAction> &out,
    std::string &error) const
{
    error.clear();
    out.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    if (limit == 0 || limit > 500)
        limit = 200;
    std::string tag_filter;
    if (!tag_filter_in.empty()) {
        tag_filter = hashtags::canonicalize(tag_filter_in);
        if (!hashtags::isValidCanonical(tag_filter)) {
            error = "invalid channel tag";
            return false;
        }
    }
    std::string owner_filter;
    if (!owner_filter_in.empty()) {
        owner_filter = owner_filter_in;
        std::transform(owner_filter.begin(), owner_filter.end(),
                       owner_filter.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (!isHex(owner_filter, 64)) {
            error = "owner filter must be 64 hex";
            return false;
        }
    }
    std::string sql =
        "SELECT channel_tag, owner, actor, action, post_id, target_author, "
        "issued_at, seq, raw FROM channel_actions WHERE 1 = 1";
    if (!tag_filter.empty())
        sql += " AND channel_tag = ?";
    if (!owner_filter.empty())
        sql += " AND owner = ?";
    sql += " ORDER BY issued_at DESC, seq DESC, rowid DESC LIMIT ?;";
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db, sql.c_str(), sel, error))
        return false;
    int idx = 1;
    if (!tag_filter.empty())
        bindText(sel.stmt, idx++, tag_filter);
    if (!owner_filter.empty())
        bindText(sel.stmt, idx++, owner_filter);
    sqlite3_bind_int64(sel.stmt, idx, static_cast<sqlite3_int64>(limit));
    while (true) {
        int rc = sqlite3_step(sel.stmt);
        if (rc == SQLITE_ROW) {
            StoredChannelAction item;
            item.action.channel_tag = colText(sel.stmt, 0);
            item.action.owner = colText(sel.stmt, 1);
            item.action.actor = colText(sel.stmt, 2);
            item.action.action = colText(sel.stmt, 3);
            item.action.post_id = colText(sel.stmt, 4);
            item.action.target_author = colText(sel.stmt, 5);
            item.action.issued_at = colInt64(sel.stmt, 6);
            item.action.seq = colInt64(sel.stmt, 7);
            item.raw = colText(sel.stmt, 8);
            out.push_back(std::move(item));
        } else if (rc == SQLITE_DONE) {
            break;
        } else {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    return true;
}

bool CatalogStore::listModerationAudit(
    size_t limit, const std::string &action_filter,
    const std::string &actor_filter, const std::string &post_id_filter,
    const std::string &channel_filter,
    std::vector<ModerationAuditEntry> &out, std::string &error) const
{
    error.clear();
    out.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    if (limit == 0 || limit > 500)
        limit = 100;
    std::string post_filter = post_id_filter;
    std::transform(post_filter.begin(), post_filter.end(), post_filter.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (!post_filter.empty() && !isHex(post_filter, 64)) {
        error = "post_id must be 64 hex";
        return false;
    }
    std::string channel = channel_filter;
    if (!channel.empty()) {
        channel = hashtags::canonicalize(channel);
        if (!hashtags::isValidCanonical(channel)) {
            error = "invalid channel tag";
            return false;
        }
    }
    std::string actor = actor_filter;
    std::transform(actor.begin(), actor.end(), actor.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    std::string action = action_filter;
    std::transform(action.begin(), action.end(), action.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    std::string sql =
        "SELECT kind, action, actor, post_id, activity_id, target_author, "
        "channel_tag, issued_at, seq, raw FROM ("
        " SELECT 'grant' AS kind, 'grant' AS action, delegator AS actor, "
        " post_id, '' AS activity_id, moderator AS target_author, "
        " '' AS channel_tag, issued_at, seq, raw FROM moderation_grants"
        " UNION ALL SELECT 'revoke','revoke',delegator,'','','','',issued_at,seq,raw "
        " FROM moderation_revokes"
        " UNION ALL SELECT 'action',action,actor,post_id,activity_id,"
        " target_author,'',issued_at,seq,raw FROM moderation_actions"
        " UNION ALL SELECT 'user_ban',action,owner,'','',target,'',issued_at,seq,raw "
        " FROM user_bans"
        " UNION ALL SELECT 'channel_action',action,actor,post_id,'',"
        " target_author,channel_tag,issued_at,seq,raw FROM channel_actions"
        " UNION ALL SELECT 'channel_manifest','manifest',owner,'','','',tag,"
        " issued_at,seq,raw FROM channel_manifests"
        " UNION ALL SELECT 'channel_block',action,owner,'','',"
        " CASE WHEN target_type = 'author' THEN target ELSE '' END,"
        " CASE WHEN target_type = 'tag' THEN target ELSE '' END,"
        " issued_at,seq,raw FROM channel_blocks"
        ") WHERE 1 = 1";
    if (!action.empty())
        sql += " AND (action = ? OR kind = ?)";
    if (!actor.empty())
        sql += " AND actor = ?";
    if (!post_filter.empty())
        sql += " AND post_id = ?";
    if (!channel.empty())
        sql += " AND channel_tag = ?";
    sql += " ORDER BY issued_at DESC, seq DESC, kind ASC, action ASC LIMIT ?;";
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db, sql.c_str(), sel, error))
        return false;
    int idx = 1;
    if (!action.empty()) {
        bindText(sel.stmt, idx++, action);
        bindText(sel.stmt, idx++, action);
    }
    if (!actor.empty())
        bindText(sel.stmt, idx++, actor);
    if (!post_filter.empty())
        bindText(sel.stmt, idx++, post_filter);
    if (!channel.empty())
        bindText(sel.stmt, idx++, channel);
    sqlite3_bind_int64(sel.stmt, idx, static_cast<sqlite3_int64>(limit));
    while (true) {
        int rc = sqlite3_step(sel.stmt);
        if (rc == SQLITE_ROW) {
            ModerationAuditEntry e;
            e.kind = colText(sel.stmt, 0);
            e.action = colText(sel.stmt, 1);
            e.actor = colText(sel.stmt, 2);
            e.post_id = colText(sel.stmt, 3);
            e.activity_id = colText(sel.stmt, 4);
            e.target_author = colText(sel.stmt, 5);
            e.channel_tag = colText(sel.stmt, 6);
            e.issued_at = colInt64(sel.stmt, 7);
            e.seq = colInt64(sel.stmt, 8);
            e.raw = colText(sel.stmt, 9);
            out.push_back(std::move(e));
        } else if (rc == SQLITE_DONE) {
            break;
        } else {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    return true;
}

bool CatalogStore::applyChannelBlockEnvelope(
    const std::string &raw_envelope, uint64_t now, bool &changed,
    peeria::channel::ChannelBlockRecord *parsed, std::string &error)
{
    changed = false;
    error.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    peeria::channel::ChannelBlockRecord record;
    if (!peeria::channel::verifyBlockEnvelope(raw_envelope, now, 300, record,
                                              error))
        return false;
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT seq, raw FROM channel_blocks "
                 "WHERE owner = ? AND target_type = ? AND target = ? LIMIT 1;",
                 sel, error))
        return false;
    bindText(sel.stmt, 1, record.owner);
    bindText(sel.stmt, 2, record.target_type);
    bindText(sel.stmt, 3, record.target);
    int rc = sqlite3_step(sel.stmt);
    if (rc == SQLITE_ROW) {
        const uint64_t old_seq = colInt64(sel.stmt, 0);
        const std::string old_raw = colText(sel.stmt, 1);
        if (old_seq > record.seq) {
            error = "stale channel block";
            return false;
        }
        if (old_seq == record.seq) {
            if (old_raw == raw_envelope)
                return true;
            error = "conflicting channel block at the same sequence";
            return false;
        }
    } else if (rc != SQLITE_DONE) {
        error = sqlite3_errmsg(m_db);
        return false;
    }
    Stmt ins;
    if (!prepare(m_db,
                 "INSERT INTO channel_blocks(owner, target_type, target, action, "
                 "seq, issued_at, raw, updated_at) VALUES(?, ?, ?, ?, ?, ?, ?, ?) "
                 "ON CONFLICT(owner, target_type, target) DO UPDATE SET "
                 "action=excluded.action, seq=excluded.seq, "
                 "issued_at=excluded.issued_at, raw=excluded.raw, "
                 "updated_at=excluded.updated_at;",
                 ins, error))
        return false;
    bindText(ins.stmt, 1, record.owner);
    bindText(ins.stmt, 2, record.target_type);
    bindText(ins.stmt, 3, record.target);
    bindText(ins.stmt, 4, record.action);
    sqlite3_bind_int64(ins.stmt, 5, static_cast<sqlite3_int64>(record.seq));
    sqlite3_bind_int64(ins.stmt, 6,
                       static_cast<sqlite3_int64>(record.issued_at));
    bindText(ins.stmt, 7, raw_envelope);
    sqlite3_bind_int64(ins.stmt, 8, static_cast<sqlite3_int64>(now));
    if (sqlite3_step(ins.stmt) != SQLITE_DONE) {
        error = sqlite3_errmsg(m_db);
        return false;
    }
    changed = true;
    if (parsed)
        *parsed = record;
    return true;
}

bool CatalogStore::getChannelBlock(const std::string &owner_in,
                                   const std::string &target_type_in,
                                   const std::string &target_in,
                                   peeria::channel::ChannelBlockRecord &out,
                                   bool &exists, std::string &error) const
{
    error.clear();
    out = peeria::channel::ChannelBlockRecord();
    exists = false;
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::string owner = owner_in;
    std::transform(owner.begin(), owner.end(), owner.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    std::string target_type = target_type_in;
    std::transform(target_type.begin(), target_type.end(), target_type.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    std::string target = target_in;
    if (target_type == "tag")
        target = hashtags::canonicalize(target);
    else
        std::transform(target.begin(), target.end(), target.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (!isHex(owner, 64) ||
        (target_type != "tag" && target_type != "author")) {
        error = "invalid channel block lookup";
        return false;
    }
    if (target_type == "tag" ? !hashtags::isValidCanonical(target)
                             : !isHex(target, 64)) {
        error = "invalid channel block target";
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT owner, action, target_type, target, seq, issued_at "
                 "FROM channel_blocks WHERE owner = ? AND target_type = ? "
                 "AND target = ? LIMIT 1;",
                 sel, error))
        return false;
    bindText(sel.stmt, 1, owner);
    bindText(sel.stmt, 2, target_type);
    bindText(sel.stmt, 3, target);
    int rc = sqlite3_step(sel.stmt);
    if (rc == SQLITE_DONE)
        return true;
    if (rc != SQLITE_ROW) {
        error = sqlite3_errmsg(m_db);
        return false;
    }
    exists = true;
    out.owner = colText(sel.stmt, 0);
    out.action = colText(sel.stmt, 1);
    out.target_type = colText(sel.stmt, 2);
    out.target = colText(sel.stmt, 3);
    out.seq = colInt64(sel.stmt, 4);
    out.issued_at = colInt64(sel.stmt, 5);
    return true;
}

bool CatalogStore::listChannelBlocks(
    const std::string &owner_in, size_t limit,
    std::vector<StoredChannelBlock> &out, std::string &error) const
{
    error.clear();
    out.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::string owner = owner_in;
    std::transform(owner.begin(), owner.end(), owner.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (!isHex(owner, 64)) {
        error = "owner must be 64 hex";
        return false;
    }
    if (limit == 0 || limit > 500)
        limit = 200;
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT owner, action, target_type, target, seq, issued_at, raw "
                 "FROM channel_blocks WHERE owner = ? "
                 "ORDER BY target_type ASC, target ASC LIMIT ?;",
                 sel, error))
        return false;
    bindText(sel.stmt, 1, owner);
    sqlite3_bind_int64(sel.stmt, 2, static_cast<sqlite3_int64>(limit));
    while (true) {
        int rc = sqlite3_step(sel.stmt);
        if (rc == SQLITE_ROW) {
            StoredChannelBlock item;
            item.record.owner = colText(sel.stmt, 0);
            item.record.action = colText(sel.stmt, 1);
            item.record.target_type = colText(sel.stmt, 2);
            item.record.target = colText(sel.stmt, 3);
            item.record.seq = colInt64(sel.stmt, 4);
            item.record.issued_at = colInt64(sel.stmt, 5);
            item.raw = colText(sel.stmt, 6);
            out.push_back(std::move(item));
        } else if (rc == SQLITE_DONE) {
            break;
        } else {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    return true;
}

bool CatalogStore::addChannelPushSubscriber(const std::string &tag_in,
                                             const std::string &peer_pk_in,
                                             uint64_t now, std::string &error)
{
    error.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    const std::string tag = hashtags::canonicalize(tag_in);
    std::string peer = peer_pk_in;
    std::transform(peer.begin(), peer.end(), peer.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (!hashtags::isValidCanonical(tag) || !isHex(peer, 64)) {
        error = "channel push subscription requires canonical tag and 64-hex peer";
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt ins;
    if (!prepare(m_db,
                 "INSERT INTO channel_push_subscribers(tag, peer_pk, updated_at) "
                 "VALUES(?, ?, ?) ON CONFLICT(tag, peer_pk) DO UPDATE SET "
                 "updated_at=excluded.updated_at;",
                 ins, error))
        return false;
    bindText(ins.stmt, 1, tag);
    bindText(ins.stmt, 2, peer);
    sqlite3_bind_int64(ins.stmt, 3, static_cast<sqlite3_int64>(now));
    if (sqlite3_step(ins.stmt) != SQLITE_DONE) {
        error = sqlite3_errmsg(m_db);
        return false;
    }
    return true;
}

bool CatalogStore::removeChannelPushSubscriber(const std::string &tag_in,
                                                const std::string &peer_pk_in,
                                                std::string &error)
{
    error.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    const std::string tag = hashtags::canonicalize(tag_in);
    std::string peer = peer_pk_in;
    std::transform(peer.begin(), peer.end(), peer.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (!hashtags::isValidCanonical(tag) || !isHex(peer, 64)) {
        error = "channel push subscription requires canonical tag and 64-hex peer";
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt del;
    if (!prepare(m_db,
                 "DELETE FROM channel_push_subscribers "
                 "WHERE tag = ? AND peer_pk = ?;",
                 del, error))
        return false;
    bindText(del.stmt, 1, tag);
    bindText(del.stmt, 2, peer);
    if (sqlite3_step(del.stmt) != SQLITE_DONE) {
        error = sqlite3_errmsg(m_db);
        return false;
    }
    return true;
}

bool CatalogStore::listChannelPushSubscribers(
    const std::string &tag_in, std::vector<std::string> &out,
    std::string &error) const
{
    error.clear();
    out.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    const std::string tag = hashtags::canonicalize(tag_in);
    if (!hashtags::isValidCanonical(tag)) {
        error = "invalid hashtag";
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT peer_pk FROM channel_push_subscribers "
                 "WHERE tag = ? ORDER BY peer_pk ASC;",
                 sel, error))
        return false;
    bindText(sel.stmt, 1, tag);
    while (true) {
        int rc = sqlite3_step(sel.stmt);
        if (rc == SQLITE_ROW) {
            out.push_back(colText(sel.stmt, 0));
            if (out.size() >= 256)
                break;
        } else if (rc == SQLITE_DONE) {
            break;
        } else {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    return true;
}

bool CatalogStore::addChannelEntry(const FeedEntry &entry_in,
                                   const std::string &raw,
                                   const std::string &source,
                                   bool require_discoverable, uint64_t now,
                                   bool &inserted, std::string &error)
{
    error.clear();
    inserted = false;
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    FeedEntry entry;
    if (!parseFeedEntryJson(raw, entry, error))
        return false;
    if (entry_in.id != entry.id) {
        error = "channel entry does not match raw payload";
        return false;
    }
    if (!verifyFeedEntry(entry, now, 300, error))
        return false;
    if (!(entry.kind == "post" || entry.kind == "repost" ||
          entry.kind.empty())) {
        error = "only signed post entries can be cached for channels";
        return false;
    }
    PostMetadata meta;
    if (!entry.extra.empty() &&
        !parsePostMetadataExtra(entry.extra, meta, error))
        return false;
    const bool discoverable = meta.has_discoverable && meta.discoverable;
    if (require_discoverable &&
        (!discoverable || meta.hashtags.empty())) {
        error = "post is not signed as discoverable in hashtag channels";
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    {
        Stmt exists;
        if (!prepare(m_db,
                     "SELECT 1 FROM channel_entries WHERE entry_id = ?;",
                     exists, error))
            return false;
        bindText(exists.stmt, 1, entry.id);
        if (sqlite3_step(exists.stmt) == SQLITE_ROW)
            return true;
    }
    {
        Stmt acnt;
        if (!prepare(m_db,
                     "SELECT COUNT(*) FROM channel_entries WHERE author = ?;",
                     acnt, error))
            return false;
        bindText(acnt.stmt, 1, entry.author);
        if (sqlite3_step(acnt.stmt) == SQLITE_ROW &&
            colInt64(acnt.stmt, 0) >= kMaxChannelEntriesPerAuthor) {
            error = "channel cache quota exceeded for author";
            return false;
        }
        Stmt tcnt;
        if (!prepare(m_db, "SELECT COUNT(*) FROM channel_entries;", tcnt,
                     error))
            return false;
        if (sqlite3_step(tcnt.stmt) == SQLITE_ROW &&
            colInt64(tcnt.stmt, 0) >= kMaxChannelEntriesTotal) {
            error = "channel cache storage quota exceeded";
            return false;
        }
    }
    if (!exec("BEGIN IMMEDIATE;", error))
        return false;
    {
        Stmt ins;
        if (!prepare(m_db,
                     "INSERT OR IGNORE INTO channel_entries(entry_id, author, ts, "
                     "raw, source, received_at) VALUES(?, ?, ?, ?, ?, ?);",
                     ins, error)) {
            exec("ROLLBACK;", error);
            return false;
        }
        bindText(ins.stmt, 1, entry.id);
        bindText(ins.stmt, 2, entry.author);
        sqlite3_bind_int64(ins.stmt, 3, static_cast<sqlite3_int64>(entry.ts));
        bindText(ins.stmt, 4, raw);
        bindText(ins.stmt, 5, source);
        sqlite3_bind_int64(ins.stmt, 6, static_cast<sqlite3_int64>(now));
        if (sqlite3_step(ins.stmt) != SQLITE_DONE) {
            error = sqlite3_errmsg(m_db);
            exec("ROLLBACK;", error);
            return false;
        }
        if (sqlite3_changes(m_db) > 0)
            inserted = true;
    }
    if (inserted && !indexEntryLocked(entry, raw, error)) {
        exec("ROLLBACK;", error);
        return false;
    }
    if (!exec("COMMIT;", error)) {
        exec("ROLLBACK;", error);
        return false;
    }
    return true;
}

bool CatalogStore::channelCacheCount(const std::string &tag, uint64_t &count,
                                     std::string &error) const
{
    error.clear();
    count = 0;
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    const std::string canon = peeria::hashtags::canonicalize(tag);
    if (!peeria::hashtags::isValidCanonical(canon)) {
        error = "invalid hashtag";
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT COUNT(DISTINCT h.entry_id) FROM hashtags h "
                 "JOIN channel_entries c ON c.entry_id = h.entry_id "
                 "WHERE h.tag = ? AND h.discoverable = 1;",
                 sel, error))
        return false;
    bindText(sel.stmt, 1, canon);
    if (sqlite3_step(sel.stmt) == SQLITE_ROW) {
        count = colInt64(sel.stmt, 0);
        return true;
    }
    error = sqlite3_errmsg(m_db);
    return false;
}

bool CatalogStore::purgeChannelEntries(const std::string &tag,
                                       size_t keep_newest, uint64_t now,
                                       size_t &removed, std::string &error)
{
    (void)now;
    error.clear();
    removed = 0;
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    const std::string canon = peeria::hashtags::canonicalize(tag);
    if (!peeria::hashtags::isValidCanonical(canon)) {
        error = "invalid hashtag";
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<std::string> ids;
    {
        Stmt sel;
        if (!prepare(m_db,
                     "SELECT c.entry_id FROM channel_entries c "
                     "JOIN hashtags h ON h.entry_id = c.entry_id "
                     "WHERE h.tag = ? AND h.discoverable = 1 "
                     "ORDER BY c.ts DESC, c.entry_id DESC;",
                     sel, error))
            return false;
        bindText(sel.stmt, 1, canon);
        size_t index = 0;
        while (sqlite3_step(sel.stmt) == SQLITE_ROW) {
            if (index++ >= keep_newest)
                ids.push_back(colText(sel.stmt, 0));
        }
    }
    for (const std::string &id : ids) {
        bool in_feed = false;
        {
            Stmt sel;
            if (!prepare(m_db, "SELECT 1 FROM entries WHERE id = ? LIMIT 1;",
                         sel, error))
                return false;
            bindText(sel.stmt, 1, id);
            in_feed = sqlite3_step(sel.stmt) == SQLITE_ROW;
        }
        Stmt del;
        if (!prepare(m_db, "DELETE FROM channel_entries WHERE entry_id = ?;",
                     del, error))
            return false;
        bindText(del.stmt, 1, id);
        if (sqlite3_step(del.stmt) != SQLITE_DONE) {
            error = sqlite3_errmsg(m_db);
            return false;
        }
        if (!in_feed) {
            Stmt dh;
            if (!prepare(m_db, "DELETE FROM hashtags WHERE entry_id = ?;", dh,
                         error))
                return false;
            bindText(dh.stmt, 1, id);
            if (sqlite3_step(dh.stmt) != SQLITE_DONE) {
                error = sqlite3_errmsg(m_db);
                return false;
            }
            Stmt df;
            if (!prepare(m_db, "DELETE FROM entries_fts WHERE entry_id = ?;", df,
                         error))
                return false;
            bindText(df.stmt, 1, id);
            if (sqlite3_step(df.stmt) != SQLITE_DONE) {
                error = sqlite3_errmsg(m_db);
                return false;
            }
        }
        ++removed;
    }
    return true;
}

bool CatalogStore::addCollection(const CollectionManifest &manifest,
                                 uint64_t now, std::string &error)
{
    error.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    if (!verifyCollectionManifest(manifest, now, 300,
                                  collectionPublishCapability(), error))
        return false;
    const std::string raw = buildCollectionJson(manifest);
    std::lock_guard<std::mutex> lock(m_mutex);
    {
        Stmt sel;
        if (!prepare(m_db, "SELECT manifest_raw FROM collections WHERE id = ?;",
                     sel, error))
            return false;
        bindText(sel.stmt, 1, manifest.id);
        int rc = sqlite3_step(sel.stmt);
        if (rc == SQLITE_ROW) {
            if (colText(sel.stmt, 0) == raw)
                return true;
            error = "collection id already exists with different content";
            return false;
        }
        if (rc != SQLITE_DONE) {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    {
        Stmt cnt;
        if (!prepare(m_db,
                     "SELECT COUNT(*) FROM collections WHERE author = ?;",
                     cnt, error))
            return false;
        bindText(cnt.stmt, 1, manifest.author);
        if (sqlite3_step(cnt.stmt) == SQLITE_ROW &&
            colInt64(cnt.stmt, 0) >= kMaxCollectionsPerAuthor) {
            error = "collection storage quota exceeded for author";
            return false;
        }
    }
    if (!exec("BEGIN IMMEDIATE;", error)) {
        exec("ROLLBACK;", error);
        return false;
    }
    {
        Stmt ins;
        if (!prepare(m_db,
                     "INSERT INTO collections(id, author, infohash, title, ts, block_size, "
                     "total_size, manifest_raw, received_at) "
                     "VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?);",
                     ins, error)) {
            exec("ROLLBACK;", error);
            return false;
        }
        bindText(ins.stmt, 1, manifest.id);
        bindText(ins.stmt, 2, manifest.author);
        bindText(ins.stmt, 3, manifest.infohash);
        bindText(ins.stmt, 4, manifest.title);
        sqlite3_bind_int64(ins.stmt, 5, static_cast<sqlite3_int64>(manifest.ts));
        sqlite3_bind_int64(ins.stmt, 6, static_cast<sqlite3_int64>(manifest.block_size));
        sqlite3_bind_int64(ins.stmt, 7, static_cast<sqlite3_int64>(manifest.total_size));
        bindText(ins.stmt, 8, raw);
        sqlite3_bind_int64(ins.stmt, 9, static_cast<sqlite3_int64>(now));
        if (sqlite3_step(ins.stmt) != SQLITE_DONE) {
            error = sqlite3_errmsg(m_db);
            exec("ROLLBACK;", error);
            return false;
        }
    }
    for (const CollectionFile &f : manifest.files) {
        Stmt ins;
        if (!prepare(m_db,
                     "INSERT INTO collection_files(collection_id, path, name, size, mime, kind, "
                     "offset, block_start, block_end) VALUES(?, ?, ?, ?, ?, ?, ?, ?, ?);",
                     ins, error)) {
            exec("ROLLBACK;", error);
            return false;
        }
        bindText(ins.stmt, 1, manifest.id);
        bindText(ins.stmt, 2, f.path);
        bindText(ins.stmt, 3, f.name);
        sqlite3_bind_int64(ins.stmt, 4, static_cast<sqlite3_int64>(f.size));
        bindText(ins.stmt, 5, f.mime);
        bindText(ins.stmt, 6, f.kind);
        sqlite3_bind_int64(ins.stmt, 7, static_cast<sqlite3_int64>(f.offset));
        sqlite3_bind_int64(ins.stmt, 8, static_cast<sqlite3_int64>(f.block_start));
        sqlite3_bind_int64(ins.stmt, 9, static_cast<sqlite3_int64>(f.block_end));
        if (sqlite3_step(ins.stmt) != SQLITE_DONE) {
            error = sqlite3_errmsg(m_db);
            exec("ROLLBACK;", error);
            return false;
        }
    }
    if (!indexCollectionLocked(manifest, error)) {
        exec("ROLLBACK;", error);
        return false;
    }
    if (!exec("COMMIT;", error)) {
        exec("ROLLBACK;", error);
        return false;
    }
    return true;
}

bool CatalogStore::importCollectionRaw(const std::string &raw, uint64_t now,
                                       CollectionManifest *parsed,
                                       std::string &error)
{
    CollectionManifest manifest;
    if (!parseCollectionJson(raw, manifest, error))
        return false;
    if (!addCollection(manifest, now, error))
        return false;
    if (parsed)
        *parsed = std::move(manifest);
    return true;
}

bool CatalogStore::getCollectionRaw(const std::string &id, std::string &raw,
                                    std::string &error) const
{
    error.clear();
    raw.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db, "SELECT manifest_raw FROM collections WHERE id = ?;",
                 sel, error))
        return false;
    bindText(sel.stmt, 1, id);
    int rc = sqlite3_step(sel.stmt);
    if (rc == SQLITE_ROW) {
        raw = colText(sel.stmt, 0);
        return true;
    }
    error = rc == SQLITE_DONE ? "collection not found" : sqlite3_errmsg(m_db);
    return false;
}

bool CatalogStore::hasCollection(const std::string &id, bool &exists,
                                 std::string &error) const
{
    error.clear();
    exists = false;
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db, "SELECT 1 FROM collections WHERE id = ?;", sel, error))
        return false;
    bindText(sel.stmt, 1, id);
    int rc = sqlite3_step(sel.stmt);
    if (rc == SQLITE_ROW) {
        exists = true;
        return true;
    }
    if (rc == SQLITE_DONE)
        return true;
    error = sqlite3_errmsg(m_db);
    return false;
}

bool CatalogStore::getCollection(const std::string &id,
                                 CollectionManifest &out,
                                 std::string &error) const
{
    std::string raw;
    if (!getCollectionRaw(id, raw, error))
        return false;
    return parseCollectionJson(raw, out, error);
}

bool CatalogStore::listCollections(const std::string &author, size_t limit,
                                   std::vector<CollectionMeta> &out,
                                   std::string &error) const
{
    error.clear();
    out.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT c.id, c.author, c.infohash, c.title, c.ts, c.block_size, "
                 "c.total_size, "
                 "(SELECT COUNT(*) FROM collection_files f WHERE f.collection_id = c.id), "
                 "c.received_at "
                 "FROM collections c WHERE c.author = ? "
                 "ORDER BY c.ts DESC, c.id DESC LIMIT ?;",
                 sel, error))
        return false;
    bindText(sel.stmt, 1, author);
    sqlite3_bind_int64(sel.stmt, 2, static_cast<sqlite3_int64>(limit));
    while (true) {
        int rc = sqlite3_step(sel.stmt);
        if (rc == SQLITE_ROW) {
            CollectionMeta m;
            m.id = colText(sel.stmt, 0);
            m.author = colText(sel.stmt, 1);
            m.infohash = colText(sel.stmt, 2);
            m.title = colText(sel.stmt, 3);
            m.ts = colInt64(sel.stmt, 4);
            m.block_size = colInt64(sel.stmt, 5);
            m.total_size = colInt64(sel.stmt, 6);
            m.file_count = static_cast<size_t>(colInt64(sel.stmt, 7));
            m.received_at = colInt64(sel.stmt, 8);
            out.push_back(std::move(m));
        } else if (rc == SQLITE_DONE) {
            break;
        } else {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    return true;
}

bool CatalogStore::listAllCollections(size_t limit,
                                      std::vector<CollectionMeta> &out,
                                      std::string &error) const
{
    error.clear();
    out.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT c.id, c.author, c.infohash, c.title, c.ts, c.block_size, "
                 "c.total_size, "
                 "(SELECT COUNT(*) FROM collection_files f WHERE f.collection_id = c.id), "
                 "c.received_at "
                 "FROM collections c "
                 "ORDER BY c.ts DESC, c.id DESC LIMIT ?;",
                 sel, error))
        return false;
    sqlite3_bind_int64(sel.stmt, 1, static_cast<sqlite3_int64>(limit));
    while (true) {
        int rc = sqlite3_step(sel.stmt);
        if (rc == SQLITE_ROW) {
            CollectionMeta m;
            m.id = colText(sel.stmt, 0);
            m.author = colText(sel.stmt, 1);
            m.infohash = colText(sel.stmt, 2);
            m.title = colText(sel.stmt, 3);
            m.ts = colInt64(sel.stmt, 4);
            m.block_size = colInt64(sel.stmt, 5);
            m.total_size = colInt64(sel.stmt, 6);
            m.file_count = static_cast<size_t>(colInt64(sel.stmt, 7));
            m.received_at = colInt64(sel.stmt, 8);
            out.push_back(std::move(m));
        } else if (rc == SQLITE_DONE) {
            break;
        } else {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    return true;
}

bool CatalogStore::collectionFiles(const std::string &id,
                                   std::vector<CollectionFile> &out,
                                   std::string &error) const
{
    error.clear();
    out.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT path, name, size, mime, kind, offset, block_start, block_end "
                 "FROM collection_files WHERE collection_id = ? ORDER BY path ASC;",
                 sel, error))
        return false;
    bindText(sel.stmt, 1, id);
    while (true) {
        int rc = sqlite3_step(sel.stmt);
        if (rc == SQLITE_ROW) {
            CollectionFile f;
            f.path = colText(sel.stmt, 0);
            f.name = colText(sel.stmt, 1);
            f.size = colInt64(sel.stmt, 2);
            f.mime = colText(sel.stmt, 3);
            f.kind = colText(sel.stmt, 4);
            f.offset = colInt64(sel.stmt, 5);
            f.block_start = colInt64(sel.stmt, 6);
            f.block_end = colInt64(sel.stmt, 7);
            out.push_back(std::move(f));
        } else if (rc == SQLITE_DONE) {
            break;
        } else {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    return true;
}


bool CatalogStore::setCollectionBlockHashes(const std::string &id,
                                            const std::string &raw,
                                            uint64_t now,
                                            std::string &error)
{
    error.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    CollectionManifest manifest;
    if (!getCollection(id, manifest, error))
        return false;
    std::string declared_id;
    std::vector<std::string> hashes;
    if (!parseCollectionBlockHashesJson(raw, declared_id, hashes, error))
        return false;
    if (declared_id != id) {
        error = "block-hash collection id mismatch";
        return false;
    }
    CollectionContent content;
    content.manifest = manifest;
    content.block_hashes = hashes;
    if (manifest.infohash.size() != 64) {
        error = "collection manifest does not use a 64-hex Merkle root";
        return false;
    }
    if (!verifyCollectionContent(content, error))
        return false;
    std::lock_guard<std::mutex> lock(m_mutex);
    {
        Stmt sel;
        if (!prepare(m_db,
                     "SELECT raw FROM collection_block_hashes WHERE collection_id = ?;",
                     sel, error))
            return false;
        bindText(sel.stmt, 1, id);
        int rc = sqlite3_step(sel.stmt);
        if (rc == SQLITE_ROW) {
            if (colText(sel.stmt, 0) == raw)
                return true;
            error = "collection block hashes already exist with different content";
            return false;
        }
        if (rc != SQLITE_DONE) {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    Stmt ins;
    if (!prepare(m_db,
                 "INSERT INTO collection_block_hashes(collection_id, raw, block_count, received_at) "
                 "VALUES(?, ?, ?, ?);",
                 ins, error))
        return false;
    bindText(ins.stmt, 1, id);
    bindText(ins.stmt, 2, raw);
    sqlite3_bind_int64(ins.stmt, 3, static_cast<sqlite3_int64>(hashes.size()));
    sqlite3_bind_int64(ins.stmt, 4, static_cast<sqlite3_int64>(now));
    if (sqlite3_step(ins.stmt) != SQLITE_DONE) {
        error = sqlite3_errmsg(m_db);
        return false;
    }
    return true;
}

bool CatalogStore::getCollectionBlockHashesRaw(const std::string &id,
                                               std::string &raw,
                                               std::string &error) const
{
    error.clear();
    raw.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT raw FROM collection_block_hashes WHERE collection_id = ?;",
                 sel, error))
        return false;
    bindText(sel.stmt, 1, id);
    int rc = sqlite3_step(sel.stmt);
    if (rc == SQLITE_ROW) {
        raw = colText(sel.stmt, 0);
        return true;
    }
    error = rc == SQLITE_DONE ? "collection block hashes not found"
                              : sqlite3_errmsg(m_db);
    return false;
}

bool CatalogStore::getCollectionBlockHashes(const std::string &id,
                                            std::vector<std::string> &out,
                                            std::string &error) const
{
    error.clear();
    out.clear();
    std::string raw;
    if (!getCollectionBlockHashesRaw(id, raw, error))
        return false;
    return parseCollectionBlockHashesJson(raw, out, error);
}

bool CatalogStore::hasCollectionBlockHashes(const std::string &id,
                                            bool &exists,
                                            std::string &error) const
{
    error.clear();
    exists = false;
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT 1 FROM collection_block_hashes WHERE collection_id = ?;",
                 sel, error))
        return false;
    bindText(sel.stmt, 1, id);
    int rc = sqlite3_step(sel.stmt);
    if (rc == SQLITE_ROW) {
        exists = true;
        return true;
    }
    if (rc == SQLITE_DONE)
        return true;
    error = sqlite3_errmsg(m_db);
    return false;
}

bool CatalogStore::setCollectionSources(
    const std::string &id, const std::map<std::string, std::string> &sources,
    std::string &error)
{
    error.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    CollectionManifest manifest;
    if (!getCollection(id, manifest, error))
        return false;
    if (sources.size() != manifest.files.size()) {
        error = "collection source map does not match manifest files";
        return false;
    }
    for (const CollectionFile &f : manifest.files) {
        auto it = sources.find(f.path);
        if (it == sources.end() || it->second.empty()) {
            error = "missing local source for " + f.path;
            return false;
        }
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!exec("BEGIN IMMEDIATE;", error)) {
        exec("ROLLBACK;", error);
        return false;
    }
    {
        Stmt del;
        if (!prepare(m_db,
                     "DELETE FROM collection_sources WHERE collection_id = ?;",
                     del, error)) {
            exec("ROLLBACK;", error);
            return false;
        }
        bindText(del.stmt, 1, id);
        if (sqlite3_step(del.stmt) != SQLITE_DONE) {
            error = sqlite3_errmsg(m_db);
            exec("ROLLBACK;", error);
            return false;
        }
    }
    for (const auto &kv : sources) {
        Stmt ins;
        if (!prepare(m_db,
                     "INSERT INTO collection_sources(collection_id, path, source_path) "
                     "VALUES(?, ?, ?);",
                     ins, error)) {
            exec("ROLLBACK;", error);
            return false;
        }
        bindText(ins.stmt, 1, id);
        bindText(ins.stmt, 2, kv.first);
        bindText(ins.stmt, 3, kv.second);
        if (sqlite3_step(ins.stmt) != SQLITE_DONE) {
            error = sqlite3_errmsg(m_db);
            exec("ROLLBACK;", error);
            return false;
        }
    }
    if (!exec("COMMIT;", error)) {
        exec("ROLLBACK;", error);
        return false;
    }
    return true;
}

bool CatalogStore::getCollectionSources(
    const std::string &id, std::map<std::string, std::string> &out,
    std::string &error) const
{
    error.clear();
    out.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT path, source_path FROM collection_sources "
                 "WHERE collection_id = ?;",
                 sel, error))
        return false;
    bindText(sel.stmt, 1, id);
    while (true) {
        int rc = sqlite3_step(sel.stmt);
        if (rc == SQLITE_ROW) {
            out[colText(sel.stmt, 0)] = colText(sel.stmt, 1);
        } else if (rc == SQLITE_DONE) {
            break;
        } else {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    return true;
}

bool CatalogStore::markBlockPresent(const std::string &id,
                                    uint64_t block_index,
                                    std::string &error)
{
    error.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt ins;
    if (!prepare(m_db,
                 "INSERT OR IGNORE INTO collection_have_blocks(collection_id, block_index) "
                 "VALUES(?, ?);",
                 ins, error))
        return false;
    bindText(ins.stmt, 1, id);
    sqlite3_bind_int64(ins.stmt, 2, static_cast<sqlite3_int64>(block_index));
    if (sqlite3_step(ins.stmt) != SQLITE_DONE) {
        error = sqlite3_errmsg(m_db);
        return false;
    }
    return true;
}

bool CatalogStore::blockPresent(const std::string &id, uint64_t block_index,
                                bool &present, std::string &error) const
{
    error.clear();
    present = false;
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT 1 FROM collection_have_blocks "
                 "WHERE collection_id = ? AND block_index = ?;",
                 sel, error))
        return false;
    bindText(sel.stmt, 1, id);
    sqlite3_bind_int64(sel.stmt, 2, static_cast<sqlite3_int64>(block_index));
    int rc = sqlite3_step(sel.stmt);
    if (rc == SQLITE_ROW) {
        present = true;
        return true;
    }
    if (rc == SQLITE_DONE)
        return true;
    error = sqlite3_errmsg(m_db);
    return false;
}

bool CatalogStore::countPresentBlocks(const std::string &id, uint64_t &count,
                                      std::string &error) const
{
    error.clear();
    count = 0;
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT COUNT(*) FROM collection_have_blocks WHERE collection_id = ?;",
                 sel, error))
        return false;
    bindText(sel.stmt, 1, id);
    if (sqlite3_step(sel.stmt) != SQLITE_ROW) {
        error = sqlite3_errmsg(m_db);
        return false;
    }
    count = colInt64(sel.stmt, 0);
    return true;
}


bool CatalogStore::listPresentBlocks(const std::string &id,
                                     std::vector<uint64_t> &blocks,
                                     std::string &error) const
{
    error.clear();
    blocks.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT block_index FROM collection_have_blocks "
                 "WHERE collection_id = ? ORDER BY block_index ASC;",
                 sel, error))
        return false;
    bindText(sel.stmt, 1, id);
    while (true) {
        int rc = sqlite3_step(sel.stmt);
        if (rc == SQLITE_ROW) {
            blocks.push_back(colInt64(sel.stmt, 0));
        } else if (rc == SQLITE_DONE) {
            break;
        } else {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    return true;
}


bool CatalogStore::listCollectionsWithPresentBlocks(
    size_t limit, std::vector<std::string> &ids, std::string &error) const
{
    error.clear();
    ids.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    if (limit == 0)
        return true;
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT DISTINCT collection_id FROM collection_have_blocks "
                 "ORDER BY collection_id ASC LIMIT ?;",
                 sel, error))
        return false;
    sqlite3_bind_int64(sel.stmt, 1, static_cast<sqlite3_int64>(limit));
    while (true) {
        int rc = sqlite3_step(sel.stmt);
        if (rc == SQLITE_ROW) {
            ids.push_back(colText(sel.stmt, 0));
        } else if (rc == SQLITE_DONE) {
            break;
        } else {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    return true;
}

bool CatalogStore::collectionPresentBytes(const std::string &id_in,
                                          uint64_t &bytes,
                                          std::string &error) const
{
    error.clear();
    bytes = 0;
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::string id = id_in;
    std::transform(id.begin(), id.end(), id.begin(),
                   [](unsigned char c) {
                       return static_cast<char>(std::tolower(c));
                   });
    if (!isHex(id, 64)) {
        error = "collection id must be 64 hex";
        return false;
    }
    CollectionManifest manifest;
    if (!getCollection(id, manifest, error))
        return false;
    if (manifest.block_size == 0 || manifest.total_size == 0)
        return true;
    std::vector<uint64_t> blocks;
    if (!listPresentBlocks(id, blocks, error))
        return false;
    const uint64_t block_count =
        (manifest.total_size + manifest.block_size - 1) / manifest.block_size;
    for (uint64_t block : blocks) {
        if (block >= block_count)
            continue;
        const uint64_t start = block * manifest.block_size;
        bytes += std::min<uint64_t>(manifest.block_size,
                                    manifest.total_size - start);
    }
    return true;
}

bool CatalogStore::clearPresentBlocks(const std::string &id,
                                      std::string &error)
{
    error.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt del;
    if (!prepare(m_db,
                 "DELETE FROM collection_have_blocks WHERE collection_id = ?;",
                 del, error))
        return false;
    bindText(del.stmt, 1, id);
    if (sqlite3_step(del.stmt) != SQLITE_DONE) {
        error = sqlite3_errmsg(m_db);
        return false;
    }
    return true;
}

bool CatalogStore::setCollectionPinned(const std::string &id, bool pinned,
                                       uint64_t now, std::string &error)
{
    error.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    bool exists = false;
    if (!hasCollection(id, exists, error))
        return false;
    if (!exists) {
        error = "collection not found";
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    if (pinned) {
        Stmt ins;
        if (!prepare(m_db,
                     "INSERT INTO collection_pins(collection_id, pinned_at) "
                     "VALUES(?, ?) ON CONFLICT(collection_id) DO UPDATE SET "
                     "pinned_at = excluded.pinned_at;",
                     ins, error))
            return false;
        bindText(ins.stmt, 1, id);
        sqlite3_bind_int64(ins.stmt, 2, static_cast<sqlite3_int64>(now));
        if (sqlite3_step(ins.stmt) != SQLITE_DONE) {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    } else {
        Stmt del;
        if (!prepare(m_db,
                     "DELETE FROM collection_pins WHERE collection_id = ?;",
                     del, error))
            return false;
        bindText(del.stmt, 1, id);
        if (sqlite3_step(del.stmt) != SQLITE_DONE) {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    return true;
}

bool CatalogStore::isCollectionPinned(const std::string &id, bool &pinned,
                                      std::string &error) const
{
    error.clear();
    pinned = false;
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT 1 FROM collection_pins WHERE collection_id = ?;",
                 sel, error))
        return false;
    bindText(sel.stmt, 1, id);
    int rc = sqlite3_step(sel.stmt);
    if (rc == SQLITE_ROW) {
        pinned = true;
        return true;
    }
    if (rc == SQLITE_DONE)
        return true;
    error = sqlite3_errmsg(m_db);
    return false;
}

bool CatalogStore::listPinnedCollections(std::vector<std::string> &ids,
                                         std::string &error) const
{
    error.clear();
    ids.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT collection_id FROM collection_pins "
                 "ORDER BY pinned_at ASC, collection_id ASC;",
                 sel, error))
        return false;
    while (true) {
        int rc = sqlite3_step(sel.stmt);
        if (rc == SQLITE_ROW) {
            ids.push_back(colText(sel.stmt, 0));
        } else if (rc == SQLITE_DONE) {
            break;
        } else {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    return true;
}

bool CatalogStore::setCollectionPublicExport(
    const std::string &id, const std::string &infohash,
    const std::string &webseed_url, uint64_t now, std::string &error)
{
    return setCollectionPublicExportEx(id, infohash, webseed_url, "v1",
                                       infohash, "", now, error);
}

bool CatalogStore::setCollectionPublicExportEx(
    const std::string &id, const std::string &infohash,
    const std::string &webseed_url, const std::string &format,
    const std::string &infohash_v1, const std::string &infohash_v2,
    uint64_t now, std::string &error)
{
    error.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    const bool primary_ok =
        (isHex(infohash, 40) || isHex(infohash, 64));
    if (!isHex(id, 64) || !primary_ok || webseed_url.empty() ||
        (format != "v1" && format != "v2" && format != "hybrid") ||
        (!infohash_v1.empty() && !isHex(infohash_v1, 40)) ||
        (!infohash_v2.empty() && !isHex(infohash_v2, 64))) {
        error = "invalid public export metadata";
        return false;
    }
    bool exists = false;
    if (!hasCollection(id, exists, error))
        return false;
    if (!exists) {
        error = "collection not found";
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt ins;
    if (!prepare(m_db,
                 "INSERT INTO collection_public_exports(collection_id, infohash, "
                 "webseed_url, exported_at, format, infohash_v1, infohash_v2) "
                 "VALUES(?, ?, ?, ?, ?, ?, ?) "
                 "ON CONFLICT(collection_id) DO UPDATE SET "
                 "infohash=excluded.infohash, "
                 "webseed_url=excluded.webseed_url, "
                 "exported_at=excluded.exported_at, "
                 "format=excluded.format, "
                 "infohash_v1=excluded.infohash_v1, "
                 "infohash_v2=excluded.infohash_v2;",
                 ins, error))
        return false;
    bindText(ins.stmt, 1, id);
    bindText(ins.stmt, 2, infohash);
    bindText(ins.stmt, 3, webseed_url);
    sqlite3_bind_int64(ins.stmt, 4, static_cast<sqlite3_int64>(now));
    bindText(ins.stmt, 5, format);
    bindText(ins.stmt, 6, infohash_v1);
    bindText(ins.stmt, 7, infohash_v2);
    if (sqlite3_step(ins.stmt) != SQLITE_DONE) {
        error = sqlite3_errmsg(m_db);
        return false;
    }
    return true;
}

bool CatalogStore::getCollectionPublicExport(
    const std::string &id, CollectionPublicExport &out, bool &exists,
    std::string &error) const
{
    error.clear();
    out = CollectionPublicExport();
    exists = false;
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT collection_id, infohash, webseed_url, exported_at, "
                 "format, infohash_v1, infohash_v2 "
                 "FROM collection_public_exports WHERE collection_id = ?;",
                 sel, error))
        return false;
    bindText(sel.stmt, 1, id);
    int rc = sqlite3_step(sel.stmt);
    if (rc == SQLITE_ROW) {
        out.collection_id = colText(sel.stmt, 0);
        out.infohash = colText(sel.stmt, 1);
        out.webseed_url = colText(sel.stmt, 2);
        out.exported_at = colInt64(sel.stmt, 3);
        out.format = colText(sel.stmt, 4);
        if (out.format.empty())
            out.format = "v1";
        out.infohash_v1 = colText(sel.stmt, 5);
        out.infohash_v2 = colText(sel.stmt, 6);
        if (out.format == "v1" && out.infohash_v1.empty())
            out.infohash_v1 = out.infohash;
        exists = true;
        return true;
    }
    if (rc == SQLITE_DONE)
        return true;
    error = sqlite3_errmsg(m_db);
    return false;
}

bool CatalogStore::getCollectionReferences(const std::string &id_in,
                                           CollectionReferences &out,
                                           std::string &error) const
{
    error.clear();
    out = CollectionReferences();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::string id = id_in;
    std::transform(id.begin(), id.end(), id.begin(),
                   [](unsigned char c) {
                       return static_cast<char>(std::tolower(c));
                   });
    if (!isHex(id, 64)) {
        error = "collection id must be 64 hex";
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    auto rawExists = [&](const char *sql, bool &found) -> bool {
        found = false;
        Stmt sel;
        if (!prepare(m_db, sql, sel, error))
            return false;
        bindText(sel.stmt, 1, id);
        const int rc = sqlite3_step(sel.stmt);
        if (rc == SQLITE_ROW)
            found = colInt64(sel.stmt, 0) > 0;
        else if (rc != SQLITE_DONE) {
            error = sqlite3_errmsg(m_db);
            return false;
        }
        return true;
    };
    if (!rawExists("SELECT COUNT(*) FROM entries WHERE instr(raw, ?) > 0;",
                   out.feed_entry) ||
        !rawExists("SELECT COUNT(*) FROM pending_entries "
                   "WHERE instr(raw, ?) > 0;",
                   out.pending_entry))
        return false;
    {
        Stmt sel;
        if (!prepare(m_db,
                     "SELECT raw FROM post_activity "
                     "WHERE kind = 'comment' AND instr(raw, ?) > 0 "
                     "AND id NOT IN (SELECT target_id FROM "
                     "post_activity_retractions) "
                     "ORDER BY ts ASC, id ASC LIMIT 4096;",
                     sel, error))
            return false;
        bindText(sel.stmt, 1, id);
        while (true) {
            const int rc = sqlite3_step(sel.stmt);
            if (rc == SQLITE_DONE)
                break;
            if (rc != SQLITE_ROW) {
                error = sqlite3_errmsg(m_db);
                return false;
            }
            PostActivity activity;
            std::string rerr;
            if (!parsePostActivityJson(colText(sel.stmt, 0), activity, rerr))
                continue;
            bool references = false;
            for (const FeedMediaRef &m : activity.media) {
                if (m.collection == id) {
                    references = true;
                    break;
                }
            }
            if (!references)
                continue;
            ++out.comment_count;
            out.latest_comment_ts =
                std::max(out.latest_comment_ts, activity.ts);
            if (out.comments.size() < 128) {
                CollectionCommentRef ref;
                ref.activity_id = activity.id;
                ref.post_id = activity.post_id;
                ref.author = activity.author;
                ref.ts = activity.ts;
                out.comments.push_back(std::move(ref));
            }
        }
    }
    const char *key_queries[] = {
        "SELECT COUNT(*) FROM collection_pins WHERE collection_id = ?;",
        "SELECT COUNT(*) FROM collection_public_exports "
        "WHERE collection_id = ?;",
    };
    bool *flags[] = {&out.pinned, &out.public_export};
    for (size_t i = 0; i < 2; ++i) {
        if (!rawExists(key_queries[i], *flags[i]))
            return false;
    }
    return true;
}

bool CatalogStore::isCollectionReferenced(const std::string &id_in,
                                          bool &referenced,
                                          std::string &error) const
{
    CollectionReferences refs;
    if (!getCollectionReferences(id_in, refs, error))
        return false;
    referenced = refs.referenced();
    return true;
}

bool CatalogStore::removeCollectionPublicExport(const std::string &id,
                                                bool &removed,
                                                std::string &error)
{
    error.clear();
    removed = false;
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt del;
    if (!prepare(m_db,
                 "DELETE FROM collection_public_exports WHERE collection_id = ?;",
                 del, error))
        return false;
    bindText(del.stmt, 1, id);
    if (sqlite3_step(del.stmt) != SQLITE_DONE) {
        error = sqlite3_errmsg(m_db);
        return false;
    }
    removed = sqlite3_changes(m_db) > 0;
    return true;
}

bool CatalogStore::listCollectionPublicExports(
    size_t limit, std::vector<CollectionPublicExport> &out,
    std::string &error) const
{
    error.clear();
    out.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    if (limit == 0)
        return true;
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT collection_id, infohash, webseed_url, exported_at, "
                 "format, infohash_v1, infohash_v2 "
                 "FROM collection_public_exports "
                 "ORDER BY exported_at ASC, collection_id ASC LIMIT ?;",
                 sel, error))
        return false;
    sqlite3_bind_int64(sel.stmt, 1, static_cast<sqlite3_int64>(limit));
    while (true) {
        int rc = sqlite3_step(sel.stmt);
        if (rc == SQLITE_ROW) {
            CollectionPublicExport e;
            e.collection_id = colText(sel.stmt, 0);
            e.infohash = colText(sel.stmt, 1);
            e.webseed_url = colText(sel.stmt, 2);
            e.exported_at = colInt64(sel.stmt, 3);
            e.format = colText(sel.stmt, 4);
            if (e.format.empty())
                e.format = "v1";
            e.infohash_v1 = colText(sel.stmt, 5);
            e.infohash_v2 = colText(sel.stmt, 6);
            if (e.format == "v1" && e.infohash_v1.empty())
                e.infohash_v1 = e.infohash;
            out.push_back(std::move(e));
        } else if (rc == SQLITE_DONE) {
            break;
        } else {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    return true;
}

bool CatalogStore::listDownloadedCollectionsWithBlocks(
    std::vector<std::pair<std::string, uint64_t>> &out,
    std::string &error) const
{
    error.clear();
    out.clear();
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT c.id, c.received_at FROM collections c "
                 "WHERE EXISTS (SELECT 1 FROM collection_have_blocks b "
                 "              WHERE b.collection_id = c.id) "
                 "AND NOT EXISTS (SELECT 1 FROM collection_sources s "
                 "                WHERE s.collection_id = c.id) "
                 "ORDER BY c.received_at ASC, c.id ASC;",
                 sel, error))
        return false;
    while (true) {
        int rc = sqlite3_step(sel.stmt);
        if (rc == SQLITE_ROW) {
            out.emplace_back(colText(sel.stmt, 0), colInt64(sel.stmt, 1));
        } else if (rc == SQLITE_DONE) {
            break;
        } else {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    return true;
}


bool CatalogStore::countCollections(uint64_t &count, std::string &error) const
{
    error.clear();
    count = 0;
    if (!ok()) {
        error = m_error.empty() ? "catalog store is not open" : m_error;
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db, "SELECT COUNT(*) FROM collections;", sel, error))
        return false;
    if (sqlite3_step(sel.stmt) != SQLITE_ROW) {
        error = sqlite3_errmsg(m_db);
        return false;
    }
    count = colInt64(sel.stmt, 0);
    return true;
}


namespace {

std::string ftsQuotedQuery(const std::string &query)
{
    std::string out;
    size_t i = 0;
    while (i < query.size()) {
        while (i < query.size() &&
               std::isspace(static_cast<unsigned char>(query[i])))
            ++i;
        if (i >= query.size())
            break;
        size_t start = i;
        bool quoted = false;
        if (query[i] == '"') {
            quoted = true;
            ++i;
        }
        std::string term;
        if (quoted) {
            while (i < query.size()) {
                if (query[i] == '"') {
                    if (i + 1 < query.size() && query[i + 1] == '"') {
                        term.push_back('"');
                        i += 2;
                        continue;
                    }
                    ++i;
                    break;
                }
                term.push_back(query[i++]);
            }
        } else {
            while (i < query.size() &&
                   !std::isspace(static_cast<unsigned char>(query[i])))
                term.push_back(query[i++]);
        }
        (void)start;
        if (term.empty())
            continue;
        if (term[0] == '#')
            term.erase(term.begin());
        if (term.empty())
            continue;
        if (!out.empty())
            out.push_back(' ');
        out.push_back('"');
        for (char c : term) {
            if (c == '"')
                out += "\"\"";
            else
                out.push_back(c);
        }
        out.push_back('"');
    }
    return out;
}

} // namespace

bool CatalogStore::indexEntryLocked(const FeedEntry &entry,
                                    const std::string &raw,
                                    std::string &error)
{
    if (entry.kind == "live_state") {
        live::LiveStateRecord record;
        bool present = false;
        if (!live::parseLiveStateExtra(entry.extra, record, present, error))
            return false;
        if (!present) {
            error = "live_state entry is missing live_state metadata";
            return false;
        }
        if (record.author != entry.author) {
            error = "live_state author does not match feed entry author";
            return false;
        }
        Stmt sel;
        if (!prepare(m_db,
                     "SELECT seq FROM live_states WHERE event_id = ? LIMIT 1;",
                     sel, error))
            return false;
        bindText(sel.stmt, 1, record.event_id);
        int rc = sqlite3_step(sel.stmt);
        if (rc == SQLITE_ROW && colInt64(sel.stmt, 0) >= record.seq)
            return true;
        if (rc != SQLITE_ROW && rc != SQLITE_DONE) {
            error = sqlite3_errmsg(m_db);
            return false;
        }
        Stmt ins;
        if (!prepare(m_db,
                     "INSERT INTO live_states(event_id, author, seq, state, "
                     "issued_at, raw, received_at) VALUES(?, ?, ?, ?, ?, ?, ?) "
                     "ON CONFLICT(event_id) DO UPDATE SET "
                     "author=excluded.author, seq=excluded.seq, "
                     "state=excluded.state, issued_at=excluded.issued_at, "
                     "raw=excluded.raw, received_at=excluded.received_at;",
                     ins, error))
            return false;
        bindText(ins.stmt, 1, record.event_id);
        bindText(ins.stmt, 2, record.author);
        sqlite3_bind_int64(ins.stmt, 3, static_cast<sqlite3_int64>(record.seq));
        bindText(ins.stmt, 4, record.state);
        sqlite3_bind_int64(ins.stmt, 5,
                           static_cast<sqlite3_int64>(record.issued_at));
        bindText(ins.stmt, 6, entry.extra);
        sqlite3_bind_int64(ins.stmt, 7,
                           static_cast<sqlite3_int64>(std::time(nullptr)));
        if (sqlite3_step(ins.stmt) != SQLITE_DONE) {
            error = sqlite3_errmsg(m_db);
            return false;
        }
        return true;
    }
    if (!(entry.kind == "post" || entry.kind == "repost" ||
          entry.kind.empty()))
        return true;
    PostMetadata meta;
    bool retracted = false;
    bool overlay_updated = false;
    if (!computeEffectivePostMetadataLocked(m_db, entry, meta, retracted,
                                            &overlay_updated, error))
        return false;
    if (retracted) {
        {
            Stmt del;
            if (!prepare(m_db, "DELETE FROM entries_fts WHERE entry_id = ?;",
                         del, error))
                return false;
            bindText(del.stmt, 1, entry.id);
            if (sqlite3_step(del.stmt) != SQLITE_DONE) {
                error = sqlite3_errmsg(m_db);
                return false;
            }
        }
        {
            Stmt del;
            if (!prepare(m_db, "DELETE FROM hashtags WHERE entry_id = ?;", del,
                         error))
                return false;
            bindText(del.stmt, 1, entry.id);
            if (sqlite3_step(del.stmt) != SQLITE_DONE) {
                error = sqlite3_errmsg(m_db);
                return false;
            }
        }
        return true;
    }
    std::vector<std::string> tags = meta.hashtags;
    if (tags.empty() && !overlay_updated)
        tags = peeria::hashtags::extractCanonical(entry.text, 32);
    std::string tags_join;
    for (const std::string &tag : tags) {
        if (!tags_join.empty())
            tags_join.push_back(' ');
        tags_join += tag;
    }
    {
        Stmt del;
        if (!prepare(m_db, "DELETE FROM entries_fts WHERE entry_id = ?;", del,
                     error))
            return false;
        bindText(del.stmt, 1, entry.id);
        if (sqlite3_step(del.stmt) != SQLITE_DONE) {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    {
        Stmt ins;
        if (!prepare(m_db,
                     "INSERT INTO entries_fts(entry_id, author, kind, ts, text, tags) "
                     "VALUES(?, ?, ?, ?, ?, ?);",
                     ins, error))
            return false;
        bindText(ins.stmt, 1, entry.id);
        bindText(ins.stmt, 2, entry.author);
        bindText(ins.stmt, 3, entry.kind);
        sqlite3_bind_int64(ins.stmt, 4, static_cast<sqlite3_int64>(entry.ts));
        bindText(ins.stmt, 5, entry.text);
        bindText(ins.stmt, 6, tags_join);
        if (sqlite3_step(ins.stmt) != SQLITE_DONE) {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    {
        Stmt del;
        if (!prepare(m_db, "DELETE FROM hashtags WHERE entry_id = ?;", del,
                     error))
            return false;
        bindText(del.stmt, 1, entry.id);
        if (sqlite3_step(del.stmt) != SQLITE_DONE) {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    for (const std::string &tag : tags) {
        Stmt ins;
        if (!prepare(m_db,
                     "INSERT OR REPLACE INTO hashtags(tag, entry_id, author, ts, "
                     "kind, discoverable) VALUES(?, ?, ?, ?, ?, ?);",
                     ins, error))
            return false;
        bindText(ins.stmt, 1, tag);
        bindText(ins.stmt, 2, entry.id);
        bindText(ins.stmt, 3, entry.author);
        sqlite3_bind_int64(ins.stmt, 4, static_cast<sqlite3_int64>(entry.ts));
        bindText(ins.stmt, 5, entry.kind);
        sqlite3_bind_int(ins.stmt, 6,
                         (meta.has_discoverable && meta.discoverable) ? 1 : 0);
        if (sqlite3_step(ins.stmt) != SQLITE_DONE) {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    (void)raw;
    return true;
}

bool CatalogStore::indexActivityLocked(const PostActivity &activity,
                                       std::string &error)
{
    if (activity.kind != "comment")
        return true;
    {
        Stmt del;
        if (!prepare(m_db, "DELETE FROM post_activity_fts WHERE activity_id = ?;",
                     del, error))
            return false;
        bindText(del.stmt, 1, activity.id);
        if (sqlite3_step(del.stmt) != SQLITE_DONE) {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    Stmt ins;
    if (!prepare(m_db,
                 "INSERT INTO post_activity_fts(activity_id, post_id, author, "
                 "kind, ts, text) VALUES(?, ?, ?, ?, ?, ?);",
                 ins, error))
        return false;
    bindText(ins.stmt, 1, activity.id);
    bindText(ins.stmt, 2, activity.post_id);
    bindText(ins.stmt, 3, activity.author);
    bindText(ins.stmt, 4, activity.kind);
    sqlite3_bind_int64(ins.stmt, 5, static_cast<sqlite3_int64>(activity.ts));
    bindText(ins.stmt, 6, activity.text);
    if (sqlite3_step(ins.stmt) != SQLITE_DONE) {
        error = sqlite3_errmsg(m_db);
        return false;
    }
    return true;
}

bool CatalogStore::indexCollectionLocked(const CollectionManifest &manifest,
                                         std::string &error)
{
    std::string files;
    for (const CollectionFile &f : manifest.files) {
        if (!files.empty())
            files.push_back('\n');
        files += f.name;
        if (!f.path.empty() && f.path != f.name) {
            files.push_back(' ');
            files += f.path;
        }
    }
    {
        Stmt del;
        if (!prepare(m_db, "DELETE FROM collections_fts WHERE collection_id = ?;",
                     del, error))
            return false;
        bindText(del.stmt, 1, manifest.id);
        if (sqlite3_step(del.stmt) != SQLITE_DONE) {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    Stmt ins;
    if (!prepare(m_db,
                 "INSERT INTO collections_fts(collection_id, author, ts, title, files) "
                 "VALUES(?, ?, ?, ?, ?);",
                 ins, error))
        return false;
    bindText(ins.stmt, 1, manifest.id);
    bindText(ins.stmt, 2, manifest.author);
    sqlite3_bind_int64(ins.stmt, 3, static_cast<sqlite3_int64>(manifest.ts));
    bindText(ins.stmt, 4, manifest.title);
    bindText(ins.stmt, 5, files);
    if (sqlite3_step(ins.stmt) != SQLITE_DONE) {
        error = sqlite3_errmsg(m_db);
        return false;
    }
    return true;
}

bool CatalogStore::ensureSearchIndex()
{
    std::string error;
    {
        Stmt sel;
        if (!prepare(m_db, "SELECT value FROM catalog_meta WHERE key = ?;", sel,
                     error))
            return false;
        bindText(sel.stmt, 1, "search_index_version");
        if (sqlite3_step(sel.stmt) == SQLITE_ROW &&
            colText(sel.stmt, 0) == "1")
            return true;
    }
    {
        Stmt sel;
        if (!prepare(m_db, "SELECT raw FROM entries;", sel, error))
            return false;
        while (sqlite3_step(sel.stmt) == SQLITE_ROW) {
            std::string raw = colText(sel.stmt, 0);
            FeedEntry entry;
            if (!parseFeedEntryJson(raw, entry, error))
                return false;
            if (!indexEntryLocked(entry, raw, error))
                return false;
        }
    }
    {
        Stmt sel;
        if (!prepare(m_db, "SELECT raw FROM post_activity WHERE kind = 'comment';",
                     sel, error))
            return false;
        while (sqlite3_step(sel.stmt) == SQLITE_ROW) {
            std::string raw = colText(sel.stmt, 0);
            PostActivity activity;
            if (!parsePostActivityJson(raw, activity, error))
                return false;
            if (!indexActivityLocked(activity, error))
                return false;
        }
    }
    {
        Stmt sel;
        if (!prepare(m_db, "SELECT manifest_raw FROM collections;", sel, error))
            return false;
        while (sqlite3_step(sel.stmt) == SQLITE_ROW) {
            std::string raw = colText(sel.stmt, 0);
            CollectionManifest manifest;
            if (!parseCollectionJson(raw, manifest, error))
                return false;
            if (!indexCollectionLocked(manifest, error))
                return false;
        }
    }
    Stmt ins;
    if (!prepare(m_db,
                 "INSERT OR REPLACE INTO catalog_meta(key, value) VALUES(?, ?);",
                 ins, error))
        return false;
    bindText(ins.stmt, 1, "search_index_version");
    bindText(ins.stmt, 2, "1");
    if (sqlite3_step(ins.stmt) != SQLITE_DONE) {
        error = sqlite3_errmsg(m_db);
        return false;
    }
    return true;
}

bool CatalogStore::getEntryRawById(const std::string &id, std::string &raw,
                                   std::string &error) const
{
    error.clear();
    raw.clear();
    if (!ok() || !isHex(id, 64)) {
        error = "entry id must be 64 hex";
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    for (const char *sql : {
             "SELECT raw FROM entries WHERE id = ? LIMIT 1;",
             "SELECT raw FROM pending_entries WHERE id = ? LIMIT 1;",
             "SELECT raw FROM channel_entries WHERE entry_id = ? LIMIT 1;",
         }) {
        Stmt sel;
        if (!prepare(m_db, sql, sel, error))
            return false;
        bindText(sel.stmt, 1, id);
        int rc = sqlite3_step(sel.stmt);
        if (rc == SQLITE_ROW) {
            raw = colText(sel.stmt, 0);
            return true;
        }
        if (rc != SQLITE_DONE) {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    error = "entry not found";
    return false;
}

bool CatalogStore::searchEntries(const std::string &query, size_t limit,
                                 std::vector<SearchResult> &out,
                                 std::string &error) const
{
    error.clear();
    out.clear();
    if (!ok())
        return false;
    std::string match = ftsQuotedQuery(query);
    if (match.empty() || limit == 0)
        return true;
    if (limit > 200)
        limit = 200;
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT entry_id, author, kind, ts, "
                 "snippet(entries_fts, 4, '[[', ']]', '…', 24), "
                 "bm25(entries_fts) FROM entries_fts "
                 "WHERE entries_fts MATCH ? "
                 "AND kind IN ('', 'post', 'repost') "
                 "ORDER BY bm25(entries_fts) ASC, ts DESC, entry_id DESC LIMIT ?;",
                 sel, error))
        return false;
    bindText(sel.stmt, 1, match);
    sqlite3_bind_int64(sel.stmt, 2, static_cast<sqlite3_int64>(limit));
    while (true) {
        int rc = sqlite3_step(sel.stmt);
        if (rc == SQLITE_ROW) {
            SearchResult r;
            r.id = colText(sel.stmt, 0);
            r.author = colText(sel.stmt, 1);
            r.kind = colText(sel.stmt, 2);
            r.ts = colInt64(sel.stmt, 3);
            r.snippet = colText(sel.stmt, 4);
            r.score = sqlite3_column_double(sel.stmt, 5);
            out.push_back(std::move(r));
        } else if (rc == SQLITE_DONE) {
            break;
        } else {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    return true;
}

bool CatalogStore::searchComments(const std::string &query, size_t limit,
                                  std::vector<SearchResult> &out,
                                  std::string &error) const
{
    error.clear();
    out.clear();
    if (!ok())
        return false;
    std::string match = ftsQuotedQuery(query);
    if (match.empty() || limit == 0)
        return true;
    if (limit > 200)
        limit = 200;
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT activity_id, post_id, author, kind, ts, "
                 "snippet(post_activity_fts, 5, '[[', ']]', '…', 24), "
                 "bm25(post_activity_fts) FROM post_activity_fts "
                 "WHERE post_activity_fts MATCH ? AND kind = 'comment' "
                 "ORDER BY bm25(post_activity_fts) ASC, ts DESC, activity_id DESC "
                 "LIMIT ?;",
                 sel, error))
        return false;
    bindText(sel.stmt, 1, match);
    sqlite3_bind_int64(sel.stmt, 2, static_cast<sqlite3_int64>(limit));
    const uint64_t now = static_cast<uint64_t>(std::time(nullptr));
    while (true) {
        int rc = sqlite3_step(sel.stmt);
        if (rc == SQLITE_ROW) {
            SearchResult r;
            r.id = colText(sel.stmt, 0);
            r.post_id = colText(sel.stmt, 1);
            r.author = colText(sel.stmt, 2);
            r.kind = "comment";
            r.ts = colInt64(sel.stmt, 4);
            r.snippet = colText(sel.stmt, 5);
            r.score = sqlite3_column_double(sel.stmt, 6);
            if (out.size() >= limit)
                continue;
            Stmt aq;
            std::string qerr;
            bool allowed = true;
            if (prepare(m_db, "SELECT raw FROM post_activity WHERE id = ? LIMIT 1;",
                        aq, qerr)) {
                bindText(aq.stmt, 1, r.id);
                if (sqlite3_step(aq.stmt) == SQLITE_ROW) {
                    PostActivity activity;
                    if (parsePostActivityJson(colText(aq.stmt, 0), activity, qerr)) {
                        std::string perr;
                        if (!verifyCommentAllowedLocked(m_db, r.post_id, activity,
                                                        now, false, perr))
                            allowed = false;
                    }
                }
            }
            if (!allowed)
                continue;
            out.push_back(std::move(r));
        } else if (rc == SQLITE_DONE) {
            break;
        } else {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    return true;
}

bool CatalogStore::searchCollections(const std::string &query, size_t limit,
                                     std::vector<CollectionMeta> &out,
                                     std::string &error) const
{
    error.clear();
    out.clear();
    if (!ok())
        return false;
    std::string match = ftsQuotedQuery(query);
    if (match.empty() || limit == 0)
        return true;
    if (limit > 200)
        limit = 200;
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db,
                 "SELECT c.id, c.author, c.infohash, c.title, c.ts, "
                 "c.block_size, c.total_size, c.received_at "
                 "FROM collections_fts f JOIN collections c "
                 "ON c.id = f.collection_id "
                 "WHERE collections_fts MATCH ? "
                 "ORDER BY bm25(collections_fts) ASC, c.ts DESC, c.id DESC LIMIT ?;",
                 sel, error))
        return false;
    bindText(sel.stmt, 1, match);
    sqlite3_bind_int64(sel.stmt, 2, static_cast<sqlite3_int64>(limit));
    while (true) {
        int rc = sqlite3_step(sel.stmt);
        if (rc == SQLITE_ROW) {
            CollectionMeta m;
            m.id = colText(sel.stmt, 0);
            m.author = colText(sel.stmt, 1);
            m.infohash = colText(sel.stmt, 2);
            m.title = colText(sel.stmt, 3);
            m.ts = colInt64(sel.stmt, 4);
            m.block_size = colInt64(sel.stmt, 5);
            m.total_size = colInt64(sel.stmt, 6);
            m.received_at = colInt64(sel.stmt, 7);
            out.push_back(std::move(m));
        } else if (rc == SQLITE_DONE) {
            break;
        } else {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    return true;
}

bool CatalogStore::listHashtags(size_t limit, bool discoverable_only,
                                std::vector<HashtagCount> &out,
                                std::string &error,
                                const std::string &viewer_owner) const
{
    error.clear();
    out.clear();
    if (!ok())
        return false;
    if (limit == 0)
        return true;
    if (limit > 500)
        limit = 500;
    std::string viewer = viewer_owner;
    std::transform(viewer.begin(), viewer.end(), viewer.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (!viewer.empty() && !isHex(viewer, 64)) {
        error = "viewer owner must be 64 hex";
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<std::string> blocked_tags;
    std::vector<std::string> blocked_authors;
    if (!loadChannelBlockedTargetsLocked(m_db, viewer, blocked_tags,
                                         blocked_authors, error))
        return false;
    std::string sql = "SELECT tag, COUNT(*) FROM hashtags WHERE 1 = 1";
    if (discoverable_only)
        sql += " AND discoverable = 1";
    for (size_t i = 0; i < blocked_tags.size(); ++i)
        sql += " AND tag != ?";
    for (size_t i = 0; i < blocked_authors.size(); ++i)
        sql += " AND author != ?";
    sql += " GROUP BY tag ORDER BY COUNT(*) DESC, tag ASC LIMIT ?;";
    Stmt sel;
    if (!prepare(m_db, sql.c_str(), sel, error))
        return false;
    int idx = 1;
    for (const std::string &tag : blocked_tags)
        bindText(sel.stmt, idx++, tag);
    for (const std::string &author : blocked_authors)
        bindText(sel.stmt, idx++, author);
    sqlite3_bind_int64(sel.stmt, idx, static_cast<sqlite3_int64>(limit));
    while (true) {
        int rc = sqlite3_step(sel.stmt);
        if (rc == SQLITE_ROW) {
            HashtagCount c;
            c.tag = colText(sel.stmt, 0);
            c.count = colInt64(sel.stmt, 1);
            out.push_back(std::move(c));
        } else if (rc == SQLITE_DONE) {
            break;
        } else {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    return true;
}

bool CatalogStore::entriesByHashtag(const std::string &tag,
                                    bool discoverable_only, size_t limit,
                                    const FeedCursor &before,
                                    std::vector<FeedEntry> &out,
                                    FeedCursor &next, bool &more,
                                    std::string &error,
                                    const std::string &viewer_owner) const
{
    error.clear();
    out.clear();
    next = FeedCursor();
    more = false;
    if (!ok())
        return false;
    std::string canon = peeria::hashtags::canonicalize(tag);
    if (!peeria::hashtags::isValidCanonical(canon)) {
        error = "invalid hashtag";
        return false;
    }
    std::string viewer = viewer_owner;
    std::transform(viewer.begin(), viewer.end(), viewer.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    if (!viewer.empty() && !isHex(viewer, 64)) {
        error = "viewer owner must be 64 hex";
        return false;
    }
    if (limit == 0 || limit > 200)
        limit = 200;
    const FeedCursor before_copy = before;
    std::string sql =
        "SELECT e.raw, h.ts, h.entry_id FROM hashtags h "
        "JOIN (SELECT id, raw FROM entries "
        "UNION SELECT entry_id AS id, raw FROM channel_entries) e "
        "ON e.id = h.entry_id "
        "WHERE h.tag = ?";
    if (discoverable_only)
        sql += " AND h.discoverable = 1";
    sql += " AND NOT EXISTS (SELECT 1 FROM post_overlays o "
           "WHERE o.post_id = h.entry_id AND o.action = 'retract')";
    std::lock_guard<std::mutex> lock(m_mutex);
    std::vector<std::string> blocked_tags;
    std::vector<std::string> blocked_authors;
    if (!loadChannelBlockedTargetsLocked(m_db, viewer, blocked_tags,
                                         blocked_authors, error))
        return false;
    if (std::find(blocked_tags.begin(), blocked_tags.end(), canon) !=
        blocked_tags.end())
        return true;
    std::vector<std::string> hidden_posts;
    std::vector<std::string> banned_authors;
    if (!loadChannelModerationStateLocked(m_db, canon, hidden_posts,
                                          banned_authors, error))
        return false;
    for (size_t i = 0; i < hidden_posts.size(); ++i)
        sql += " AND h.entry_id != ?";
    for (const std::string &author : banned_authors)
        blocked_authors.push_back(author);
    std::sort(blocked_authors.begin(), blocked_authors.end());
    blocked_authors.erase(std::unique(blocked_authors.begin(),
                                      blocked_authors.end()),
                          blocked_authors.end());
    for (size_t i = 0; i < blocked_authors.size(); ++i)
        sql += " AND h.author != ?";
    if (before_copy.valid)
        sql += " AND (h.ts < ? OR (h.ts = ? AND h.entry_id < ?))";
    sql += " ORDER BY h.ts DESC, h.entry_id DESC LIMIT ?;";
    Stmt sel;
    if (!prepare(m_db, sql.c_str(), sel, error))
        return false;
    int idx = 1;
    bindText(sel.stmt, idx++, canon);
    for (const std::string &pid : hidden_posts)
        bindText(sel.stmt, idx++, pid);
    for (const std::string &author : blocked_authors)
        bindText(sel.stmt, idx++, author);
    if (before_copy.valid) {
        sqlite3_bind_int64(sel.stmt, idx++,
                           static_cast<sqlite3_int64>(before_copy.ts));
        sqlite3_bind_int64(sel.stmt, idx++,
                           static_cast<sqlite3_int64>(before_copy.ts));
        bindText(sel.stmt, idx++, before_copy.id);
    }
    sqlite3_bind_int64(sel.stmt, idx, static_cast<sqlite3_int64>(limit + 1));
    while (true) {
        int rc = sqlite3_step(sel.stmt);
        if (rc == SQLITE_ROW) {
            FeedEntry e;
            if (!parseFeedEntryJson(colText(sel.stmt, 0), e, error))
                return false;
            out.push_back(std::move(e));
        } else if (rc == SQLITE_DONE) {
            break;
        } else {
            error = sqlite3_errmsg(m_db);
            return false;
        }
    }
    if (out.size() > limit) {
        out.resize(limit);
        more = true;
        next.valid = true;
        next.ts = out.back().ts;
        next.id = out.back().id;
    }
    return true;
}

} // namespace catalog
} // namespace peeria
