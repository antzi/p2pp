#include "p2pp/store.h"
#include "p2pp/log.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <time.h>
#include <arpa/inet.h>
#include <sqlite3.h>

struct p2pp_store {
    sqlite3 *db;
};

static int exec_sql(sqlite3 *db, const char *sql)
{
    char *err = NULL;
    sqlite3_exec(db, sql, NULL, NULL, &err);
    if (err) {
        P2PP_ERROR("sqlite: %s", err);
        sqlite3_free(err);
        return -1;
    }
    return 0;
}

p2pp_store_t *p2pp_store_create(const char *path)
{
    p2pp_store_t *store = calloc(1, sizeof(*store));
    if (!store) return NULL;

    if (sqlite3_open(path, &store->db) != SQLITE_OK) {
        P2PP_ERROR("failed to open db: %s", path);
        free(store);
        return NULL;
    }

    exec_sql(store->db, "PRAGMA journal_mode=WAL");
    exec_sql(store->db, "PRAGMA synchronous=NORMAL");

    exec_sql(store->db,
        "CREATE TABLE IF NOT EXISTS bootstrap_cache ("
        "  ip TEXT NOT NULL,"
        "  port INTEGER NOT NULL,"
        "  node_id BLOB,"
        "  last_seen INTEGER NOT NULL,"
        "  response_ms INTEGER,"
        "  fail_count INTEGER DEFAULT 0,"
        "  PRIMARY KEY (ip, port)"
        ")");

    exec_sql(store->db,
        "CREATE TABLE IF NOT EXISTS torrent_state ("
        "  infohash BLOB PRIMARY KEY,"
        "  name TEXT,"
        "  path TEXT,"
        "  pieces BLOB,"
        "  num_pieces INTEGER,"
        "  info_dict BLOB,"
        "  created_at INTEGER"
        ")");

    /* Add info_dict column for existing databases (ignore if already exists) */
    {
        char *alter_err = NULL;
        sqlite3_exec(store->db,
            "ALTER TABLE torrent_state ADD COLUMN info_dict BLOB",
            NULL, NULL, &alter_err);
        if (alter_err) sqlite3_free(alter_err);
    }

    exec_sql(store->db,
        "CREATE TABLE IF NOT EXISTS contacts ("
        "  pk BLOB PRIMARY KEY,"
        "  name TEXT NOT NULL DEFAULT '',"
        "  auto_download INTEGER NOT NULL DEFAULT 0,"
        "  added_at INTEGER NOT NULL"
        ")");

    /* Add auto_download column for existing databases. */
    {
        char *alter_err = NULL;
        sqlite3_exec(store->db,
            "ALTER TABLE contacts ADD COLUMN auto_download INTEGER NOT NULL DEFAULT 0",
            NULL, NULL, &alter_err);
        if (alter_err) sqlite3_free(alter_err);
    }

    P2PP_INFO("store opened: %s", path);
    return store;
}

void p2pp_store_destroy(p2pp_store_t *store)
{
    if (!store) return;
    sqlite3_close(store->db);
    free(store);
}

int p2pp_store_save_bootstrap_node(p2pp_store_t *store,
                                   const uint8_t ip[16], uint16_t port,
                                   int is_ipv6, int response_ms)
{
    char ip_str[64];
    if (is_ipv6) {
        inet_ntop(AF_INET6, ip, ip_str, sizeof(ip_str));
    } else {
        inet_ntop(AF_INET, ip, ip_str, sizeof(ip_str));
    }

    char sql[256];
    snprintf(sql, sizeof(sql),
        "INSERT OR REPLACE INTO bootstrap_cache "
        "(ip, port, last_seen, response_ms, fail_count) "
        "VALUES ('%s', %d, %ld, %d, 0)",
        ip_str, port, (long)time(NULL), response_ms);

    return exec_sql(store->db, sql);
}

int p2pp_store_get_bootstrap_nodes(p2pp_store_t *store,
                                   p2pp_bootstrap_node_t *nodes,
                                   int max_nodes)
{
    sqlite3_stmt *stmt;
    const char *sql = "SELECT ip, port FROM bootstrap_cache "
                      "WHERE fail_count < 3 "
                      "ORDER BY last_seen DESC LIMIT ?";

    if (sqlite3_prepare_v2(store->db, sql, -1, &stmt, NULL) != SQLITE_OK)
        return 0;

    sqlite3_bind_int(stmt, 1, max_nodes);

    int count = 0;
    while (sqlite3_step(stmt) == SQLITE_ROW && count < max_nodes) {
        const char *ip_str = (const char *)sqlite3_column_text(stmt, 0);
        int port = sqlite3_column_int(stmt, 1);

        if (ip_str && strchr(ip_str, ':')) {
            inet_pton(AF_INET6, ip_str, nodes[count].ip);
            nodes[count].is_ipv6 = 1;
        } else if (ip_str) {
            inet_pton(AF_INET, ip_str, nodes[count].ip);
            nodes[count].is_ipv6 = 0;
        }
        nodes[count].port = (uint16_t)port;
        count++;
    }

    sqlite3_finalize(stmt);
    return count;
}

int p2pp_store_save_torrent(p2pp_store_t *store, const uint8_t infohash[20],
                            const char *name, const char *path,
                            const uint8_t *have_bits, int num_pieces,
                            const uint8_t *info_dict, int info_dict_len)
{
    char sql[512];
    snprintf(sql, sizeof(sql),
        "INSERT OR REPLACE INTO torrent_state "
        "(infohash, name, path, pieces, num_pieces, info_dict, created_at) "
        "VALUES (?, ?, ?, ?, ?, ?, %ld)",
        (long)time(NULL));

    sqlite3_stmt *stmt;
    if (sqlite3_prepare_v2(store->db, sql, -1, &stmt, NULL) != SQLITE_OK)
        return -1;

    sqlite3_bind_blob(stmt, 1, infohash, 20, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, name ? name : "", -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 3, path ? path : "", -1, SQLITE_TRANSIENT);
    if (have_bits && num_pieces > 0) {
        sqlite3_bind_blob(stmt, 4, have_bits, (num_pieces + 7) / 8, SQLITE_TRANSIENT);
    } else {
        sqlite3_bind_null(stmt, 4);
    }
    sqlite3_bind_int(stmt, 5, num_pieces);
    if (info_dict && info_dict_len > 0) {
        sqlite3_bind_blob(stmt, 6, info_dict, info_dict_len, SQLITE_TRANSIENT);
    } else {
        sqlite3_bind_null(stmt, 6);
    }

    int ret = sqlite3_step(stmt) == SQLITE_DONE ? 0 : -1;
    sqlite3_finalize(stmt);
    return ret;
}

int p2pp_store_load_torrent(p2pp_store_t *store, const uint8_t infohash[20],
                            char *name, size_t name_len,
                            char *path, size_t path_len,
                            uint8_t *have_bits, int *num_pieces,
                            uint8_t *info_dict_out, int *info_dict_len_out)
{
    sqlite3_stmt *stmt;
    const char *sql = "SELECT name, path, pieces, num_pieces, info_dict "
                      "FROM torrent_state WHERE infohash = ?";

    if (sqlite3_prepare_v2(store->db, sql, -1, &stmt, NULL) != SQLITE_OK)
        return -1;

    sqlite3_bind_blob(stmt, 1, infohash, 20, SQLITE_TRANSIENT);

    if (sqlite3_step(stmt) != SQLITE_ROW) {
        sqlite3_finalize(stmt);
        return -1;
    }

    const char *n = (const char *)sqlite3_column_text(stmt, 0);
    const char *p = (const char *)sqlite3_column_text(stmt, 1);
    const void *pieces = sqlite3_column_blob(stmt, 2);
    int np = sqlite3_column_int(stmt, 3);
    const void *idict = sqlite3_column_blob(stmt, 4);
    int idict_len = sqlite3_column_bytes(stmt, 4);

    if (n && name) strncpy(name, n, name_len - 1);
    if (p && path) strncpy(path, p, path_len - 1);
    *num_pieces = np;

    if (pieces && have_bits) {
        int bytes = (np + 7) / 8;
        memcpy(have_bits, pieces, bytes);
    }

    if (idict && idict_len > 0 && info_dict_out && info_dict_len_out) {
        int copy_len = idict_len;
        memcpy(info_dict_out, idict, copy_len);
        *info_dict_len_out = copy_len;
    } else if (info_dict_len_out) {
        *info_dict_len_out = 0;
    }

    sqlite3_finalize(stmt);
    return 0;
}

int p2pp_store_remove_torrent(p2pp_store_t *store, const uint8_t infohash[20])
{
    sqlite3_stmt *stmt;
    const char *sql = "DELETE FROM torrent_state WHERE infohash = ?";

    if (sqlite3_prepare_v2(store->db, sql, -1, &stmt, NULL) != SQLITE_OK)
        return -1;

    sqlite3_bind_blob(stmt, 1, infohash, 20, SQLITE_TRANSIENT);
    int ret = sqlite3_step(stmt) == SQLITE_DONE ? 0 : -1;
    sqlite3_finalize(stmt);
    return ret;
}

int p2pp_store_list_torrents(p2pp_store_t *store, uint8_t *infohashes,
                             int max_count, int *out_count)
{
    sqlite3_stmt *stmt;
    const char *sql = "SELECT infohash FROM torrent_state LIMIT ?";

    if (sqlite3_prepare_v2(store->db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        *out_count = 0;
        return -1;
    }

    sqlite3_bind_int(stmt, 1, max_count);

    int count = 0;
    while (sqlite3_step(stmt) == SQLITE_ROW && count < max_count) {
        const void *ih = sqlite3_column_blob(stmt, 0);
        if (ih) {
            memcpy(infohashes + count * 20, ih, 20);
            count++;
        }
    }

    *out_count = count;
    sqlite3_finalize(stmt);
    return 0;
}

int p2pp_store_add_contact(p2pp_store_t *store, const uint8_t pk[32],
                           const char *name)
{
    sqlite3_stmt *stmt;
    const char *sql =
        "INSERT INTO contacts (pk, name, added_at) VALUES (?, ?, ?) "
        "ON CONFLICT(pk) DO UPDATE SET name = excluded.name";

    if (sqlite3_prepare_v2(store->db, sql, -1, &stmt, NULL) != SQLITE_OK)
        return -1;

    sqlite3_bind_blob(stmt, 1, pk, 32, SQLITE_TRANSIENT);
    sqlite3_bind_text(stmt, 2, name ? name : "", -1, SQLITE_TRANSIENT);
    sqlite3_bind_int64(stmt, 3, (int64_t)time(NULL));

    int ret = sqlite3_step(stmt) == SQLITE_DONE ? 0 : -1;
    sqlite3_finalize(stmt);
    if (ret == 0)
        P2PP_INFO("contact added: %02x%02x%02x%02x", pk[0], pk[1], pk[2], pk[3]);
    return ret;
}

int p2pp_store_set_contact_auto_download(p2pp_store_t *store,
                                         const uint8_t pk[32], int enabled)
{
    sqlite3_stmt *stmt;
    const char *sql = "UPDATE contacts SET auto_download = ? WHERE pk = ?";

    if (sqlite3_prepare_v2(store->db, sql, -1, &stmt, NULL) != SQLITE_OK)
        return -1;

    sqlite3_bind_int(stmt, 1, enabled ? 1 : 0);
    sqlite3_bind_blob(stmt, 2, pk, 32, SQLITE_TRANSIENT);

    int ret = sqlite3_step(stmt) == SQLITE_DONE ? 0 : -1;
    sqlite3_finalize(stmt);
    return ret;
}

int p2pp_store_get_contact_auto_download(p2pp_store_t *store,
                                         const uint8_t pk[32], int *enabled)
{
    sqlite3_stmt *stmt;
    const char *sql = "SELECT auto_download FROM contacts WHERE pk = ?";

    if (sqlite3_prepare_v2(store->db, sql, -1, &stmt, NULL) != SQLITE_OK)
        return -1;

    sqlite3_bind_blob(stmt, 1, pk, 32, SQLITE_TRANSIENT);

    if (sqlite3_step(stmt) != SQLITE_ROW) {
        sqlite3_finalize(stmt);
        return -1;
    }

    if (enabled) *enabled = sqlite3_column_int(stmt, 0);
    sqlite3_finalize(stmt);
    return 0;
}

int p2pp_store_remove_contact(p2pp_store_t *store, const uint8_t pk[32])
{
    sqlite3_stmt *stmt;
    const char *sql = "DELETE FROM contacts WHERE pk = ?";

    if (sqlite3_prepare_v2(store->db, sql, -1, &stmt, NULL) != SQLITE_OK)
        return -1;

    sqlite3_bind_blob(stmt, 1, pk, 32, SQLITE_TRANSIENT);
    int ret = sqlite3_step(stmt) == SQLITE_DONE ? 0 : -1;
    sqlite3_finalize(stmt);
    return ret;
}

int p2pp_store_list_contacts(p2pp_store_t *store,
                             p2pp_store_contact_t *contacts,
                             int max_count, int *out_count)
{
    sqlite3_stmt *stmt;
    const char *sql = "SELECT pk, name, auto_download FROM contacts "
                      "ORDER BY added_at DESC LIMIT ?";

    if (sqlite3_prepare_v2(store->db, sql, -1, &stmt, NULL) != SQLITE_OK) {
        *out_count = 0;
        return -1;
    }

    sqlite3_bind_int(stmt, 1, max_count);

    int count = 0;
    while (sqlite3_step(stmt) == SQLITE_ROW && count < max_count) {
        const void *pk = sqlite3_column_blob(stmt, 0);
        const char *name = (const char *)sqlite3_column_text(stmt, 1);
        if (pk) {
            memcpy(contacts[count].pk, pk, 32);
            if (name)
                strncpy(contacts[count].name, name, sizeof(contacts[count].name) - 1);
            else
                contacts[count].name[0] = '\0';
            contacts[count].auto_download = sqlite3_column_int(stmt, 2);
            count++;
        }
    }

    *out_count = count;
    sqlite3_finalize(stmt);
    return 0;
}

int p2pp_store_get_contact(p2pp_store_t *store, const uint8_t pk[32],
                           char *name, size_t name_len)
{
    sqlite3_stmt *stmt;
    const char *sql = "SELECT name FROM contacts WHERE pk = ?";

    if (sqlite3_prepare_v2(store->db, sql, -1, &stmt, NULL) != SQLITE_OK)
        return -1;

    sqlite3_bind_blob(stmt, 1, pk, 32, SQLITE_TRANSIENT);

    if (sqlite3_step(stmt) != SQLITE_ROW) {
        sqlite3_finalize(stmt);
        return -1;
    }

    const char *n = (const char *)sqlite3_column_text(stmt, 0);
    if (n && name)
        strncpy(name, n, name_len - 1);

    sqlite3_finalize(stmt);
    return 0;
}
