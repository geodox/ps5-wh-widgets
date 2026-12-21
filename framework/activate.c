/* Show the Welcome Hub on Home (see activate.h).
 *
 * The app database keeps one icon table per user, tbl_iconinfo_<user id>, and the
 * hub's row (title NPXS40063) has a `visible` column: Home lists the hub only when
 * it is 1. Each run checks the database read-only with ?immutable=1 first so an
 * already-activated console never opens the live app.db read-write or takes locks
 * against SceShellUI. When activation is needed, it sets visible = 1 for every
 * user table that has NPXS40063, adds two triggers per table to keep it 1, and
 * inserts the tbl_contentinfo row if missing (without overwriting an existing
 * one). Before the first change it saves a consistent copy (SQLite backup API) to
 * WH_ACTIVATE_BACKUP, once. */
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include "sqlite3.h"
#include "activate.h"
#include "util.h"

#define APP_DB             "/system_data/priv/mms/app.db"
#define APP_DB_RO_URI      "file:" APP_DB "?immutable=1"
#define HUB_TITLE          "NPXS40063"
#define ICON_TABLE_PREFIX  "tbl_iconinfo_"
#define WH_ACTIVATE_BACKUP WH_WIDGETS_DIR "/app.db.before-whbridge"
#define MAX_USERS          16
#define BUSY_MS            5000

/* tbl_iconinfo_ followed by digits only: the name goes into SQL text. */
static int icon_table_name(const char* n){
  size_t p = sizeof ICON_TABLE_PREFIX - 1, len = strlen(n);
  if (len <= p || len >= 48 || strncmp(n, ICON_TABLE_PREFIX, p)) return 0;
  for (size_t i = p; i < len; i++) if (n[i] < '0' || n[i] > '9') return 0;
  return 1;
}

/* First column of a one-row query as an int (-1 on error). */
static int query_int(sqlite3* db, const char* sql){
  sqlite3_stmt* st = NULL;
  int v = -1;
  if (sqlite3_prepare_v2(db, sql, -1, &st, NULL) == SQLITE_OK && sqlite3_step(st) == SQLITE_ROW)
    v = sqlite3_column_int(st, 0);
  sqlite3_finalize(st);
  return v;
}

static int exec(sqlite3* db, const char* sql){
  char* err = NULL;
  int rc = sqlite3_exec(db, sql, NULL, NULL, &err);
  if (rc != SQLITE_OK) wh_flog("activator", "SQL failed (%s): %.200s", err ? err : sqlite3_errstr(rc), sql);
  sqlite3_free(err);
  return rc == SQLITE_OK ? 0 : -1;
}

struct hub_state {
  char tables[MAX_USERS][48];   /* user icon tables that contain HUB_TITLE */
  int total_tables;             /* all tbl_iconinfo_<digits> tables found */
  int n;                        /* tables with a HUB_TITLE row */
  int hidden;                   /* tables where HUB_TITLE has visible != 1 */
  int triggers;                 /* existing whbridge_hub_{u,i}_* triggers for those n tables */
  int missing_contentinfo;      /* 1 if tbl_contentinfo exists without a HUB_TITLE row */
};

/* Inspect icon tables and tbl_contentinfo. Returns 0 on success, -1 on read error. */
static int inspect(sqlite3* db, struct hub_state* s){
  memset(s, 0, sizeof *s);
  char all[MAX_USERS][48];
  int total = 0;
  sqlite3_stmt* st = NULL;
  int rc = sqlite3_prepare_v2(db, "SELECT name FROM sqlite_master WHERE type = 'table' AND name GLOB '"
                              ICON_TABLE_PREFIX "[0-9]*'", -1, &st, NULL);
  if (rc != SQLITE_OK) return -1;
  while ((rc = sqlite3_step(st)) == SQLITE_ROW) {
    const char* name = (const char*)sqlite3_column_text(st, 0);
    if (name && icon_table_name(name) && total < MAX_USERS)
      snprintf(all[total++], sizeof all[0], "%s", name);
  }
  sqlite3_finalize(st);
  if (rc != SQLITE_DONE) return -1;
  s->total_tables = total;

  char sql[640];
  for (int i = 0; i < total; i++) {
    snprintf(sql, sizeof sql, "SELECT count(*) FROM \"%s\" WHERE titleId = '" HUB_TITLE "'", all[i]);
    int present = query_int(db, sql);
    if (present < 0) return -1;
    if (!present) continue;     /* skip tables without HUB_TITLE (e.g. FW < 10.00) */
    const char* user = all[i] + sizeof ICON_TABLE_PREFIX - 1;
    snprintf(sql, sizeof sql, "SELECT count(*) FROM \"%s\" WHERE titleId = '" HUB_TITLE "' AND visible IS NOT 1", all[i]);
    int h = query_int(db, sql);
    snprintf(sql, sizeof sql, "SELECT count(*) FROM sqlite_master WHERE type = 'trigger' AND name IN "
             "('whbridge_hub_u_%s', 'whbridge_hub_i_%s')", user, user);
    int t = query_int(db, sql);
    if (h < 0 || t < 0) return -1;
    snprintf(s->tables[s->n++], sizeof s->tables[0], "%s", all[i]);
    s->hidden += h > 0;
    s->triggers += t;
  }

  int has_ci = query_int(db, "SELECT count(*) FROM sqlite_master WHERE type = 'table' AND name = 'tbl_contentinfo'");
  if (has_ci < 0) return -1;
  if (has_ci > 0) {
    int ci_row = query_int(db, "SELECT count(*) FROM tbl_contentinfo WHERE titleId = '" HUB_TITLE "'");
    if (ci_row < 0 && sqlite3_errcode(db) != SQLITE_ERROR) return -1;
    if (ci_row == 0) s->missing_contentinfo = 1;
  }
  return 0;
}

static int file_nonempty(const char* path){
  struct stat st;
  return stat(path, &st) == 0 && st.st_size > 0;
}

/* Lock-free read-only pre-check (?immutable=1): skips opening live app.db
 * read-write on subsequent boots once the hub is already active and locked. */
static int ro_already_done(void){
  sqlite3* db = NULL;
  if (sqlite3_open_v2(APP_DB_RO_URI, &db, SQLITE_OPEN_READONLY | SQLITE_OPEN_URI, NULL) != SQLITE_OK) {
    sqlite3_close(db);
    return 0;
  }
  struct hub_state s;
  int rc = inspect(db, &s);
  sqlite3_close(db);
  if (rc != 0) return 0;
  if (s.n > 0 && !s.hidden && s.triggers == 2 * s.n && !s.missing_contentinfo) {
    wh_flog("activator", "Welcome Hub visible for all %d user(s)", s.n);
    return 1;
  }
  if (!s.n && !file_nonempty(APP_DB "-wal") && !file_nonempty(APP_DB "-journal")) {
    wh_flog("activator", s.total_tables ? HUB_TITLE " not in app database; the hub is left as it is"
                                        : "no user icon tables in the app database; the hub is left as it is");
    return 1;
  }
  return 0;
}

/* Copy the live database to WH_ACTIVATE_BACKUP unless a copy exists already. */
static int backup_once(sqlite3* db){
  struct stat st;
  if (!stat(WH_ACTIVATE_BACKUP, &st)) return 0;
  sqlite3* out = NULL;
  int rc = sqlite3_open_v2(WH_ACTIVATE_BACKUP, &out, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, NULL);
  if (rc == SQLITE_OK) {
    sqlite3_backup* b = sqlite3_backup_init(out, "main", db, "main");
    if (b) { rc = sqlite3_backup_step(b, -1); sqlite3_backup_finish(b); }
    else rc = sqlite3_errcode(out);
  }
  sqlite3_close(out);
  if (rc != SQLITE_DONE && rc != SQLITE_OK) {
    remove(WH_ACTIVATE_BACKUP);
    wh_flog("activator", "backup of the app database failed (%s); nothing changed", sqlite3_errstr(rc));
    return -1;
  }
  wh_flog("activator", "saved a copy of the app database to %s", WH_ACTIVATE_BACKUP);
  return 0;
}

int wh_hub_activate(void){
  if (ro_already_done()) return 0;

  sqlite3* db = NULL;
  if (sqlite3_open_v2(APP_DB, &db, SQLITE_OPEN_READWRITE, NULL) != SQLITE_OK) {
    wh_flog("activator", "app database not opened (%s); the hub is left as it is", db ? sqlite3_errmsg(db) : "no memory");
    sqlite3_close(db);
    return -1;
  }
  sqlite3_busy_timeout(db, BUSY_MS);

  struct hub_state s;
  if (inspect(db, &s) != 0) {
    wh_flog("activator", "could not read app database (%s); the hub is left as it is", sqlite3_errmsg(db));
    sqlite3_close(db);
    return -1;
  }
  if (!s.n) {
    wh_flog("activator", s.total_tables ? HUB_TITLE " not in app database; the hub is left as it is"
                                        : "no user icon tables in the app database; the hub is left as it is");
    sqlite3_close(db);
    return 0;
  }
  if (!s.hidden && s.triggers == 2 * s.n && !s.missing_contentinfo) {
    wh_flog("activator", "Welcome Hub visible for all %d user(s)", s.n);
    sqlite3_close(db);
    return 0;
  }

  if (backup_once(db) || exec(db, "BEGIN IMMEDIATE")) { sqlite3_close(db); return -1; }
  char sql[640];
  int changed = 0, ci_added = 0, ok = 1;
  for (int i = 0; ok && i < s.n; i++) {
    const char* t = s.tables[i];
    const char* user = t + sizeof ICON_TABLE_PREFIX - 1;
    snprintf(sql, sizeof sql, "UPDATE \"%s\" SET visible = 1 WHERE titleId = '" HUB_TITLE "' AND visible IS NOT 1", t);
    if (exec(db, sql)) { ok = 0; break; }
    changed += sqlite3_changes(db) > 0;
    snprintf(sql, sizeof sql,
             "CREATE TRIGGER IF NOT EXISTS \"whbridge_hub_u_%s\" AFTER UPDATE OF visible ON \"%s\" "
             "WHEN NEW.titleId = '" HUB_TITLE "' AND NEW.visible IS NOT 1 "
             "BEGIN UPDATE \"%s\" SET visible = 1 WHERE titleId = '" HUB_TITLE "'; END", user, t, t);
    if (exec(db, sql)) { ok = 0; break; }
    snprintf(sql, sizeof sql,
             "CREATE TRIGGER IF NOT EXISTS \"whbridge_hub_i_%s\" AFTER INSERT ON \"%s\" "
             "WHEN NEW.titleId = '" HUB_TITLE "' AND NEW.visible IS NOT 1 "
             "BEGIN UPDATE \"%s\" SET visible = 1 WHERE titleId = '" HUB_TITLE "'; END", user, t, t);
    if (exec(db, sql)) ok = 0;
  }
  if (ok && s.missing_contentinfo) {
    if (exec(db, "INSERT INTO tbl_contentinfo (titleId, titleName, installStatus, dispLocation, "
                 "contentStatus, viewCategory, categoryType, localConceptId) "
                 "VALUES ('" HUB_TITLE "', 'Welcome', 0, 147, 0, 'game', 67108864, 'cid:local:" HUB_TITLE "')") == 0)
      ci_added = 1;
  }
  if (!ok || exec(db, "COMMIT")) {
    exec(db, "ROLLBACK");
    wh_flog("activator", "app database not changed (rolled back); the hub is left as it is");
    sqlite3_close(db);
    return -1;
  }
  (void)sqlite3_exec(db, "PRAGMA wal_checkpoint(PASSIVE)", NULL, NULL, NULL);
  sqlite3_close(db);
  wh_flog("activator", "Welcome Hub made visible for %d of %d user(s)%s; triggers keep it visible",
          changed, s.n, ci_added ? " (+ tbl_contentinfo)" : "");
  return changed + ci_added;
}
