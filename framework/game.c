/* The game running on the console, for GET /__game (wh.getGame / wh.useGame).
 *
 * No firmware offsets: walks the process list (KERN_PROC_PROC), asks
 * sceKernelGetAppInfo for each process and looks for a game title id
 * (PPSA/PPXA = PS5, CUSA/CUSB = PS4) in it. The title name comes from the
 * installed app's param.json (PS5) or param.sfo (PS4). A game counts as
 * running while its process exists, also while it is suspended in the
 * background. */
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include "game.h"

int sceKernelGetAppInfo(pid_t pid, void* info);

/* "<key>": "<value>" after p: the value, with escapes reduced to plain chars. */
static int json_value(const char* p, const char* key, char* out, size_t cap){
  char pat[64]; snprintf(pat, sizeof pat, "\"%s\"", key);
  const char* k = strstr(p, pat);
  if (!k || !(k = strchr(k + strlen(pat), ':'))) return -1;
  for (k++; *k == ' ' || *k == '\t' || *k == '\r' || *k == '\n'; k++) {}
  if (*k++ != '"') return -1;
  size_t i = 0;
  for (; *k && *k != '"' && i + 1 < cap; k++) {
    if (*k == '\\' && k[1]) { k++; out[i++] = (*k == 'n' || *k == 'r' || *k == 't') ? ' ' : *k; }
    else out[i++] = *k;
  }
  out[i] = 0;
  return i ? 0 : -1;
}
static int name_from_json(const char* path, char* out, size_t cap){
  FILE* f = fopen(path, "rb");
  if (!f) return -1;
  char* b = (char*)malloc(65536);
  if (!b) { fclose(f); return -1; }
  size_t n = fread(b, 1, 65535, f); fclose(f);
  b[n] = 0;
  const char* en = strstr(b, "\"en-US\"");   /* the English name when localized */
  int rc = en ? json_value(en, "titleName", out, cap) : -1;
  if (rc) rc = json_value(b, "titleName", out, cap);
  free(b);
  return rc;
}
static uint32_t rd32(const uint8_t* p){ uint32_t v; memcpy(&v, p, 4); return v; }
static int name_from_sfo(const char* path, char* out, size_t cap){
  FILE* f = fopen(path, "rb");
  if (!f) return -1;
  uint8_t* b = (uint8_t*)malloc(16384);
  if (!b) { fclose(f); return -1; }
  size_t n = fread(b, 1, 16384, f); fclose(f);
  int rc = -1;
  if (n >= 20 && !memcmp(b, "\0PSF", 4)) {
    uint32_t koff = rd32(b + 8), doff = rd32(b + 12), count = rd32(b + 16);
    for (uint32_t i = 0; i < count && 20 + (size_t)(i + 1) * 16 <= n; i++) {
      const uint8_t* e = b + 20 + i * 16;
      uint32_t krel = (uint32_t)e[0] | (uint32_t)e[1] << 8, dlen = rd32(e + 4), drel = rd32(e + 12);
      if ((size_t)koff + krel + 6 > n || (size_t)doff + drel >= n) continue;
      if (memcmp(b + koff + krel, "TITLE", 6)) continue;   /* key and its NUL */
      size_t len = dlen;
      if ((size_t)doff + drel + len > n) len = n - doff - drel;
      if (len >= cap) len = cap - 1;
      memcpy(out, b + doff + drel, len); out[len] = 0;
      while (len && (out[len - 1] == 0 || out[len - 1] == '\n' || out[len - 1] == '\r')) out[--len] = 0;
      if (len) rc = 0;
      break;
    }
  }
  free(b);
  return rc;
}
static void game_name(const char* tid, char* out, size_t cap){
  static const char* const dirs[] = { "/system_data/priv/appmeta", "/user/appmeta" };
  char path[160];
  for (int i = 0; i < 2; i++) {
    snprintf(path, sizeof path, "%s/%s/param.json", dirs[i], tid);
    if (!name_from_json(path, out, cap)) return;
  }
  for (int i = 0; i < 2; i++) {
    snprintf(path, sizeof path, "%s/%s/param.sfo", dirs[i], tid);
    if (!name_from_sfo(path, out, cap)) return;
  }
  out[0] = 0;
}
static int is_title_id(const uint8_t* p){
  if (memcmp(p, "PPSA", 4) && memcmp(p, "PPXA", 4) && memcmp(p, "CUSA", 4) && memcmp(p, "CUSB", 4)) return 0;
  for (int i = 4; i < 9; i++) if (!isdigit(p[i])) return 0;
  return p[9] == 0;
}
static int detect(char tid[10]){
  int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0 };
  size_t sz = 0;
  if (sysctl(mib, 4, 0, &sz, 0, 0) < 0 || !sz) return 0;
  sz += sz / 4;                              /* room for processes started meanwhile */
  uint8_t* b = (uint8_t*)malloc(sz);
  if (!b) return 0;
  int found = 0;
  if (!sysctl(mib, 4, b, &sz, 0, 0)) {
    for (size_t off = 0; off + 80 <= sz && !found; ) {
      int32_t ksz, pid;
      memcpy(&ksz, b + off, 4);
      memcpy(&pid, b + off + 72, 4);         /* kinfo_proc: ki_structsize at 0, ki_pid at 72 */
      if (ksz <= 0 || off + (size_t)ksz > sz) break;
      uint8_t info[0x80];
      memset(info, 0, sizeof info);
      /* Scan the raw app info: the title id's offset differs between firmwares. */
      if (pid > 1 && !sceKernelGetAppInfo((pid_t)pid, info))
        for (size_t k = 0; k + 10 <= 0x60; k++)
          if (is_title_id(info + k)) { memcpy(tid, info + k, 10); found = 1; break; }
      off += (size_t)ksz;
    }
  }
  free(b);
  return found;
}

void wh_game_json(char* out, size_t cap){
  static time_t at;
  static char cached[400];
  time_t now = time(0);
  if (cached[0] && now - at < 2) { snprintf(out, cap, "%s", cached); return; }
  char tid[10] = "", name[200] = "";
  if (!detect(tid)) snprintf(cached, sizeof cached, "{\"running\":false}");
  else {
    game_name(tid, name, sizeof name);
    size_t o = (size_t)snprintf(cached, sizeof cached, "{\"running\":true,\"titleId\":\"%s\",\"name\":\"", tid);
    for (const unsigned char* p = (const unsigned char*)name; *p && o + 8 < sizeof cached; p++) {
      if (*p == '"' || *p == '\\') { cached[o++] = '\\'; cached[o++] = (char)*p; }
      else if (*p < 0x20) cached[o++] = ' ';
      else cached[o++] = (char)*p;
    }
    snprintf(cached + o, sizeof cached - o, "\"}");
  }
  at = now;
  snprintf(out, cap, "%s", cached);
}
