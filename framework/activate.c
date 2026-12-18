/* Show the Welcome Hub on Home (see activate.h).
 *
 * The app database keeps one icon table per user, tbl_iconinfo_<user id>, and the
 * hub's row (title NPXS40063) has a `visible` column: Home lists the hub only when
 * it is 1. Each run sets it to 1 for every user and adds two triggers per table
 * that put it back to 1 whenever the console writes anything else (on an update or
 * a re-inserted row), so it stays visible between runs. The console's own database
 * already uses triggers on these tables, so its SQLite reads ours.
 *
 * The console keeps the database open while we write: SQLite's normal file locking
 * and a busy timeout take turns with it. Before the first change the payload saves
 * a consistent copy (SQLite backup API) to WH_ACTIVATE_BACKUP, once. */
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include "sqlite3.h"
#include "activate.h"
#include "util.h"

#define APP_DB             "/system_data/priv/mms/app.db"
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
  sqlite3* db = NULL;
  if (sqlite3_open_v2(APP_DB, &db, SQLITE_OPEN_READWRITE, NULL) != SQLITE_OK) {
    wh_flog("activator", "app database not opened (%s); the hub is left as it is", db ? sqlite3_errmsg(db) : "no memory");
    sqlite3_close(db);
    return -1;
  }
  sqlite3_busy_timeout(db, BUSY_MS);

  char tables[MAX_USERS][48];
  int n = 0;
  sqlite3_stmt* st = NULL;
  if (sqlite3_prepare_v2(db, "SELECT name FROM sqlite_master WHERE type = 'table' AND name GLOB '"
                         ICON_TABLE_PREFIX "[0-9]*'", -1, &st, NULL) == SQLITE_OK)
    while (n < MAX_USERS && sqlite3_step(st) == SQLITE_ROW) {
      const char* name = (const char*)sqlite3_column_text(st, 0);
      if (name && icon_table_name(name)) snprintf(tables[n++], sizeof tables[0], "%s", name);
    }
  sqlite3_finalize(st);

  /* What is missing: hidden rows, and our triggers. Nothing missing: no write. */
  char sql[640];
  int hidden = 0, triggers = 0;
  for (int i = 0; i < n; i++) {
    const char* user = tables[i] + sizeof ICON_TABLE_PREFIX - 1;
    snprintf(sql, sizeof sql, "SELECT count(*) FROM \"%s\" WHERE titleId = '" HUB_TITLE "' AND visible IS NOT 1", tables[i]);
    int h = query_int(db, sql);
    snprintf(sql, sizeof sql, "SELECT count(*) FROM sqlite_master WHERE type = 'trigger' AND name IN "
             "('whbridge_hub_u_%s', 'whbridge_hub_i_%s')", user, user);
    int t = query_int(db, sql);
    if (h < 0 || t < 0) {
      wh_flog("activator", "could not read %s (%s); the hub is left as it is", tables[i], sqlite3_errmsg(db));
      sqlite3_close(db);
      return -1;
    }
    hidden += h > 0;
    triggers += t;
  }
  if (!n) wh_flog("activator", "no user icon tables in the app database; the hub is left as it is");
  if (!n || (!hidden && triggers == 2 * n)) {
    if (n) wh_flog("activator", "Welcome Hub visible for all %d user(s)", n);
    sqlite3_close(db);
    return 0;
  }

  if (backup_once(db) || exec(db, "BEGIN IMMEDIATE")) { sqlite3_close(db); return -1; }
  int changed = 0, ok = 1;
  for (int i = 0; ok && i < n; i++) {
    const char* t = tables[i];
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
  if (!ok || exec(db, "COMMIT")) {
    exec(db, "ROLLBACK");
    wh_flog("activator", "app database not changed (rolled back); the hub is left as it is");
    sqlite3_close(db);
    return -1;
  }
  sqlite3_close(db);
  wh_flog("activator", "Welcome Hub made visible for %d of %d user(s); triggers keep it visible", changed, n);
  return changed;
}
