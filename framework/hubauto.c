/* On-console hub support (see hubauto.h).
 *
 * The detour leaves a hub that no delta matches stock and records where its
 * bytecode is (data pointer + size in the cave's CV_UNMATCH slot, with a count).
 * The resident payload notices the count change, copies the hub out of SceShellUI
 * (read only: nothing on disk and nothing in ShellUI is modified by this step),
 * checks it is a complete HBC (its SHA-1 footer), and runs the patcher. The
 * result is an ordinary delta + module table, added to the bridge like a shipped
 * one, so the next hub load swaps in the bridge as usual.
 *
 * Cache file WH_HUBS_DIR/hub-<source hash 12 hex>-<HBC size>.whd:
 *   [0]  "WHHUBD01"
 *   [8]  payload version that built it (WH_VERSION, NUL-padded, 32 bytes)
 *   [40] hubmods length (u32), [44] delta length (u32)
 *   [48] FNV-1a64 of everything after the header
 *   [56] hubmods (JS object literal), then the delta
 * A cache from another payload version is deleted and rebuilt on the next hub
 * load, since the patch itself can change between versions. */
#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
#include "hubauto.h"
#include "bridge.h"
#include "cave.h"
#include "hubpatch.h"
#include "install.h"
#include "remote.h"
#include "util.h"

#define WHD_MAGIC  "WHHUBD01"
#define WHD_HDR    56
#define WHD_MAX    (1024 * 1024)
#define HUB_MAX    (64u * 1024 * 1024)

/* hubmods is spliced into the prelude as JS: only `{name:id,...}` passes. */
static int mods_ok(const char *s, size_t n){
  if (n < 2 || s[0] != '{' || s[n-1] != '}') return 0;
  for (size_t i = 1; i + 1 < n; i++) {
    char c = s[i];
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == ':' || c == ',')) return 0;
  }
  return 1;
}
static void cache_name(char *out, size_t cap, uint64_t size, const uint8_t hash[20]){
  snprintf(out, cap, "%s/hub-%02x%02x%02x%02x%02x%02x-%llu.whd", WH_HUBS_DIR,
           hash[0], hash[1], hash[2], hash[3], hash[4], hash[5], (unsigned long long)size);
}

int wh_hubauto_load(struct wh_bridge *br){
  DIR *d = opendir(WH_HUBS_DIR);
  if (!d) return 0;
  int added = 0;
  struct dirent *e;
  while ((e = readdir(d))) {
    size_t nl = strlen(e->d_name);
    if (nl < 5 || strcmp(e->d_name + nl - 4, ".whd") || e->d_name[0] == '.') continue;
    char path[256];
    snprintf(path, sizeof path, "%s/%s", WH_HUBS_DIR, e->d_name);
    int fd = open(path, O_RDONLY | O_NOFOLLOW);
    if (fd < 0) continue;
    struct stat st;
    uint8_t *b = 0;
    const char *why = 0;
    if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size < WHD_HDR || st.st_size > WHD_MAX) why = "bad size";
    else if (!(b = malloc((size_t)st.st_size))) why = "out of memory";
    else if (read(fd, b, (size_t)st.st_size) != st.st_size) why = "unreadable";
    close(fd);
    size_t n = (size_t)st.st_size;
    char ver[33] = "";
    if (!why) {
      memcpy(ver, b + 8, 32); ver[32] = 0;
      uint32_t ml, dl; memcpy(&ml, b + 40, 4); memcpy(&dl, b + 44, 4);
      if (memcmp(b, WHD_MAGIC, 8)) why = "not a hub cache file";
      else if (strcmp(ver, WH_VERSION)) why = "built by another payload version";
      else if ((uint64_t)WHD_HDR + ml + dl != n || get64(b + 48) != fnv1a64(b + WHD_HDR, n - WHD_HDR)) why = "damaged";
      else if (!mods_ok((const char*)b + WHD_HDR, ml)) why = "bad module table";
      else {
        /* the module table becomes a NUL-terminated string in place, before the delta */
        char *mods = malloc(ml + 1);
        uint8_t *delta = malloc(dl ? dl : 1);
        if (!mods || !delta) { free(mods); free(delta); why = "out of memory"; }
        else {
          memcpy(mods, b + WHD_HDR, ml); mods[ml] = 0;
          memcpy(delta, b + WHD_HDR + ml, dl);
          int rc = wh_bridge_add(br, delta, dl, mods, 1);
          if (rc) { free(mods); free(delta); }
          if (rc == -1) why = "bad delta";
          else if (rc == -2) why = "too many hub builds";
          else if (rc == -3) why = "this hub is covered by the payload now";
          else { added++; wh_flog("hubpatch", "loaded %s (patched on this console)", e->d_name); }
        }
      }
    }
    free(b);
    if (why) {
      wh_flog("hubpatch", "%s: %s; %s", e->d_name, why, strcmp(why, "too many hub builds") ? "removed" : "skipped");
      if (strcmp(why, "too many hub builds") && strcmp(why, "out of memory")) unlink(path);
    }
  }
  closedir(d);
  return added;
}

static int cache_save(const struct hp_result *r, uint64_t size, const uint8_t hash[20]){
  size_t ml = strlen(r->hubmods), n = WHD_HDR + ml + r->dlen;
  uint8_t *b = calloc(1, n);
  if (!b) return -1;
  memcpy(b, WHD_MAGIC, 8);
  strncpy((char*)b + 8, WH_VERSION, 31);
  uint32_t ml32 = (uint32_t)ml, dl32 = (uint32_t)r->dlen;
  memcpy(b + 40, &ml32, 4); memcpy(b + 44, &dl32, 4);
  memcpy(b + WHD_HDR, r->hubmods, ml);
  memcpy(b + WHD_HDR + ml, r->delta, r->dlen);
  put64(b + 48, fnv1a64(b + WHD_HDR, n - WHD_HDR));
  mkdir(WH_HUBS_DIR, 0755);
  char path[256], tmp[264];
  cache_name(path, sizeof path, size, hash);
  snprintf(tmp, sizeof tmp, "%s.tmp", path);
  int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0644), rc = -1;
  if (fd >= 0) {
    rc = write(fd, b, n) == (ssize_t)n ? 0 : -1;
    close(fd);
    if (!rc) rc = rename(tmp, path);
    if (rc) unlink(tmp);
  }
  free(b);
  return rc;
}

/* The patcher recurses over nested closures: give it a known, roomy stack
 * instead of whatever the main thread has. */
struct job { const uint8_t *hub; size_t len; struct hp_result *r; int rc; };
static void log_line(const char *l){ wh_flog("hubpatch", "%s", l); }
static void *job_run(void *a){
  struct job *j = a;
  j->rc = hp_build(j->hub, j->len, j->r, log_line);
  return 0;
}
static int build_on_thread(const uint8_t *hub, size_t len, struct hp_result *r){
  struct job j = { hub, len, r, -1 };
  pthread_attr_t at; pthread_attr_init(&at);
  pthread_attr_setstacksize(&at, 8u * 1024 * 1024);
  pthread_t th;
  int rc = pthread_create(&th, &at, job_run, &j);
  pthread_attr_destroy(&at);
  if (rc) { memset(r, 0, sizeof *r); snprintf(r->err, sizeof r->err, "could not start the patch thread (%d)", rc); return -1; }
  pthread_join(th, 0);
  return j.rc;
}

/* Copies `len` bytes from ShellUI in `chunk`-sized reads. 0 = done. */
static int read_chunks(pid_t pid, uintptr_t data, uint8_t *out, size_t len, size_t chunk){
  for (size_t o = 0; o < len; o += chunk) {
    size_t n = len - o < chunk ? len - o : chunk;
    if (remote_read(pid, data + o, out + o, n)) {
      LOG("hub patch: reading the hub from ShellUI failed at %zu\n", o);
      return -1;
    }
  }
  return 0;
}
static int footer_ok(const uint8_t *hub, size_t len){
  uint8_t sum[20];
  hp_sha1(hub, len - 20, sum);
  return !memcmp(sum, hub + len - 20, 20);
}
static size_t zero_pages(const uint8_t *p, size_t len){
  static const uint8_t z[0x1000];
  size_t n = 0;
  for (size_t o = 0; o + sizeof z <= len; o += sizeof z) n += !memcmp(p + o, z, sizeof z);
  return n;
}
static void sha_hex(const uint8_t *p, size_t len, char out[41]){
  uint8_t h[20];
  hp_sha1(p, len, h);
  for (int i = 0; i < 20; i++) snprintf(out + 2 * i, 3, "%02x", h[i]);
}

/* The hub's bytecode, copied out of ShellUI and checked against its own SHA-1
 * footer (a complete, unmodified HBC), or NULL with the reason logged. A copy
 * that fails the check is read once more in smaller pieces; if that fails too,
 * the log gets what tells a bad read from a hub changed in memory: both copies'
 * SHA-1, their all-zero pages, and where they first differ. */
static uint8_t *read_hub(pid_t pid, uintptr_t data, size_t len, const char *hid){
  uint8_t *a = malloc(len), *b = 0;
  if (!a) { LOG("hub patch: out of memory for %zu B\n", len); return 0; }
  if (read_chunks(pid, data, a, len, 0x100000)) goto fail;
  if (footer_ok(a, len)) return a;
  LOG("hub %s: copy fails its SHA-1 footer; reading it again in 64 KB pieces\n", hid);
  if (!(b = malloc(len))) { LOG("hub patch: out of memory for a second copy\n"); goto fail; }
  if (read_chunks(pid, data, b, len, 0x10000)) goto fail;
  if (footer_ok(b, len)) { LOG("hub %s: second copy is complete\n", hid); free(a); return b; }
  char sa[41], sb[41];
  sha_hex(a, len, sa); sha_hex(b, len, sb);
  size_t d = 0;
  while (d < len && a[d] == b[d]) d++;
  char diff[48] = "copies identical";
  if (d < len) snprintf(diff, sizeof diff, "copies differ from byte %zu", d);
  LOG("hub patch failed: hub %s fails its SHA-1 footer twice (sha1 %s / %s, zero 4 KB pages %zu / %zu of %zu, %s); "
      "the hub stays stock\n", hid, sa, sb, zero_pages(a, len), zero_pages(b, len), len / 0x1000, diff);
fail:
  free(a); free(b);
  return 0;
}

static uintptr_t g_cave;                 /* cave the count below belongs to */
static uint64_t g_seen;                  /* CV_UNMATCH count already handled */
static struct { uint64_t size; uint8_t hash[20]; } g_tried[16];
static int g_ntried;

int wh_hubauto_poll(pid_t pid, struct wh_bridge *br){
  if (!wh_cave_addr) return 0;
  if (g_cave != wh_cave_addr) { g_cave = wh_cave_addr; g_seen = 0; }   /* a new cave counts from 0 */
  uint64_t slot[3];
  if (remote_read(pid, wh_cave_addr + CV_UNMATCH, slot, sizeof slot) || slot[2] == g_seen) return 0;
  g_seen = slot[2];
  uintptr_t data = (uintptr_t)slot[0];
  uint64_t size = slot[1];
  uint8_t hdr[32];
  static const uint8_t MAGIC[8] = { 0xc6, 0x1f, 0xbc, 0x03, 0xc1, 0x03, 0x19, 0x1f };
  if (!data || size < 0x100000 || size > HUB_MAX || remote_read(pid, data, hdr, sizeof hdr) || memcmp(hdr, MAGIC, 8)) return 0;
  if (wh_bridge_find(br, size, hdr + 12) >= 0) return 0;      /* added since this cave was written */
  for (int i = 0; i < g_ntried; i++) if (g_tried[i].size == size && !memcmp(g_tried[i].hash, hdr + 12, 20)) return 0;
  if (g_ntried < (int)(sizeof g_tried / sizeof g_tried[0])) { g_tried[g_ntried].size = size; memcpy(g_tried[g_ntried].hash, hdr + 12, 20); g_ntried++; }
  char hid[16];
  snprintf(hid, sizeof hid, "%02x%02x%02x%02x%02x%02x", hdr[12], hdr[13], hdr[14], hdr[15], hdr[16], hdr[17]);
  if (br->n == WH_MAX_HUBS) { LOG("hub %s (HBC %llu B) has no delta, and no room for another hub build\n", hid, (unsigned long long)size); return 0; }
  LOG("hub %s (HBC %llu B) has no delta in this payload: building one on the console\n", hid, (unsigned long long)size);
  notify("WHBridge: new Welcome Hub build\nPatching it on the console...");
  uint8_t *hub = read_hub(pid, data, (size_t)size, hid);
  if (!hub) {
    notify("WHBridge: this Welcome Hub build could not be patched\nThe hub stays stock. Details: wh.log");
    return 0;
  }
  struct hp_result r;
  uint64_t t0 = (uint64_t)time(0);
  int rc = build_on_thread(hub, (size_t)size, &r);
  free(hub);
  if (rc) {
    LOG("hub patch failed: %s; the hub stays stock\n", r.err);
    notify("WHBridge: this Welcome Hub build could not be patched\nThe hub stays stock. Details: wh.log");
    return 0;
  }
  char *mods = strdup(r.hubmods);
  int arc = mods ? wh_bridge_add(br, r.delta, r.dlen, mods, 1) : -4;
  if (arc) {
    LOG("hub patch built but not added (%d)\n", arc);
    free(mods); hp_free(&r);
    return 0;
  }
  if (cache_save(&r, size, hdr + 12)) LOG("hub patch: could not save it in " WH_HUBS_DIR " (it is rebuilt next time)\n");
  LOG("hub %s patched on the console in %llus: delta %zu B, bridge %zu B; hub build %zu/%zu\n", hid,
      (unsigned long long)((uint64_t)time(0) - t0), r.dlen, r.blen, br->n, br->n);
  /* r.delta now belongs to the bridge table (kept for the payload's lifetime) */
  return 1;
}
