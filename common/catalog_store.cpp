#include "catalog_store.h"
#include "hashtags.h"
#include "collection_content.h"
#include "json.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <ctime>

#include <sqlite3.h>

namespace peeria {
namespace catalog {

namespace {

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
    if (!target.extra.empty() &&
        !parsePostMetadataExtra(target.extra, meta, perr)) {
        error = perr;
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
    return peer::verifyCommentPolicy(meta.comment_policy,
                                     !meta.has_comment_policy, target.author,
                                     activity.author, proofs, now, 300,
                                     lookupFollowStateCb, db, error);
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
        "  ON channel_entries(ts DESC, entry_id DESC);";
    std::string err;
    if (!exec(schema, err)) {
        m_error = "catalog schema: " + err;
        return false;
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
    std::lock_guard<std::mutex> lock(m_mutex);
    if (activity.kind == "comment" &&
        !verifyCommentAllowedLocked(m_db, activity.post_id, activity, now,
                                    true, error))
        return false;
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
    if (!prepare(m_db, "SELECT raw FROM post_activity WHERE id = ?;", sel,
                 error))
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
    sql += ")";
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
    std::string sql = "SELECT raw FROM entries WHERE kind = ?";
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
    if (!(entry.kind == "post" || entry.kind == "repost" ||
          entry.kind.empty()))
        return true;
    PostMetadata meta;
    if (!entry.extra.empty() &&
        !parsePostMetadataExtra(entry.extra, meta, error))
        return false;
    std::vector<std::string> tags = meta.hashtags;
    if (tags.empty())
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
                                std::string &error) const
{
    error.clear();
    out.clear();
    if (!ok())
        return false;
    if (limit == 0)
        return true;
    if (limit > 500)
        limit = 500;
    std::lock_guard<std::mutex> lock(m_mutex);
    const char *sql = discoverable_only
        ? "SELECT tag, COUNT(*) FROM hashtags WHERE discoverable = 1 "
          "GROUP BY tag ORDER BY COUNT(*) DESC, tag ASC LIMIT ?;"
        : "SELECT tag, COUNT(*) FROM hashtags "
          "GROUP BY tag ORDER BY COUNT(*) DESC, tag ASC LIMIT ?;";
    Stmt sel;
    if (!prepare(m_db, sql, sel, error))
        return false;
    sqlite3_bind_int64(sel.stmt, 1, static_cast<sqlite3_int64>(limit));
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
                                    std::string &error) const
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
    if (before_copy.valid)
        sql += " AND (h.ts < ? OR (h.ts = ? AND h.entry_id < ?))";
    sql += " ORDER BY h.ts DESC, h.entry_id DESC LIMIT ?;";
    std::lock_guard<std::mutex> lock(m_mutex);
    Stmt sel;
    if (!prepare(m_db, sql.c_str(), sel, error))
        return false;
    int idx = 1;
    bindText(sel.stmt, idx++, canon);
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
