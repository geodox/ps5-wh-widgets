/* Welcome Hub custom-widget payload (wh_bridge.elf).
 *
 * Hooks evaluateJavaScript in SceShellUI with a detour that runs the widget
 * prelude in every runtime, and swaps the hub's own bytecode for a bridge HBC
 * rebuilt in place from the embedded delta for this firmware (tools/make_delta.js,
 * one per firmware via tools/build_deltas.js). It then stays resident as the
 * widget asset server (images, settings, log lines) and reinstalls the hook if
 * ShellUI respawns.
 *
 * Sources:
 *   util.c       log file, notifications, byte/path helpers
 *   bridge.c     per-firmware delta table
 *   hubpatch.c   build a delta for an unknown hub build from its own bytecode
 *   hubauto.c    run hubpatch.c on the console for such a hub, cache the result
 *   remote.c     find/attach/read/write/map in another process
 *   hookpoint.c  find evaluateJavaScript + its JSI vtable slot in libhermes
 *   prelude.c    loader + one section per widget folder (/data/wh-widgets)
 *   install.c    build the code cave, write it, point the vtable slot at it
 *   server.c     HTTP asset/log/settings server + rehook watch
 *   game.c       the running game, for /__game
 *   activate.c   show the Welcome Hub on Home (app database), keep it shown
 *   update.c     is a newer release published (shown in the launch notification)
 *   main.c       this file: startup and the user-facing summary */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <ps5/kernel.h>
#include "activate.h"
#include "coord.h"
#include "bridge.h"
#include "cave.h"
#include "hubauto.h"
#include "install.h"
#include "prelude.h"
#include "remote.h"
#include "server.h"
#include "update.h"
#include "util.h"

/* The Welcome Hub builds on this console, for wh.log: consoles on one firmware
 * can run different hubs. ShellUI loads the over-the-air copy when it exists,
 * else the built-in one from the firmware. Each folder's manifest.json names the
 * build (applicationVersion, Sony's commitHash); the bundle's RNPSHEDR header
 * holds the decrypted HBC length at +0x24, the size the deltas are matched on.
 * A size match is only a hint: the detour also checks the HBC source hash. */
#define WH_HUB_OTA     "/mnt/rnps/apps/NPXS40063"
#define WH_HUB_BUILTIN "/system_ex/rnps/apps/NPXS40063"
static void json_str(const char* js, const char* key, char* out, size_t cap){
  out[0] = 0;
  char pat[64]; snprintf(pat, sizeof pat, "\"%s\"", key);
  const char* p = strstr(js, pat);
  if (!p) return;
  p = strchr(p + strlen(pat), ':');
  if (!p) return;
  p = strchr(p, '"');
  if (!p) return;
  size_t n = 0;
  for (p++; *p && *p != '"' && n + 1 < cap; p++) out[n++] = *p;
  out[n] = 0;
}
/* Returns the HBC length from the bundle header (0 when unreadable). */
static uint32_t log_hub(const char* dir, const char* role, const struct wh_bridge* br){
  char path[160], js[2048] = "", ver[48], commit[48], branch[24];
  snprintf(path, sizeof path, "%s/manifest.json", dir);
  int fd = open(path, O_RDONLY);
  if (fd >= 0) { ssize_t r = read(fd, js, sizeof js - 1); if (r > 0) js[r] = 0; close(fd); }
  json_str(js, "applicationVersion", ver, sizeof ver);
  json_str(js, "commitHash", commit, sizeof commit);
  json_str(js, "branchType", branch, sizeof branch);
  uint8_t h[0x28] = {0}; uint32_t hbc = 0;
  snprintf(path, sizeof path, "%s/application.ps.bundle", dir);
  fd = open(path, O_RDONLY);
  if (fd < 0) return 0;
  if (read(fd, h, sizeof h) == (ssize_t)sizeof h && !memcmp(h, "RNPSHEDR", 8)) memcpy(&hbc, h + 0x24, 4);
  close(fd);
  char match[96] = "no delta for this size (patched on the console when the hub opens)";
  if (br) for (size_t i = 0; i < br->n; i++)
    if (hbc && br->hubs[i].hub_size == hbc) {
      snprintf(match, sizeof match, "size matches hub build %zu/%zu%s", i + 1, br->n, br->hubs[i].local ? " (patched on this console)" : "");
      break;
    }
  commit[12] = 0;   /* 12 hex digits are enough to tell builds apart */
  char line[400];
  snprintf(line, sizeof line, "hub %s: %s %s commit %s (%s), HBC %u B: %s", role, ver[0] ? ver : "?",
           branch[0] ? branch : "?", commit[0] ? commit : "?", dir, (unsigned)hbc, match);
  LOG("%s\n", line);
  wh_log_head(line);
  return hbc;
}
static void log_hubs(const struct wh_bridge* br){
  struct stat st;
  int ota = !stat(WH_HUB_OTA "/application.ps.bundle", &st);
  if (ota) log_hub(WH_HUB_OTA, "in use (over-the-air)", br);
  log_hub(WH_HUB_BUILTIN, ota ? "built in (not used)" : "in use (built in)", br);
}

/* libkernel: the name process lists show (Payload Manager, Payload Monitor).
 * elfldr names every payload sent without a file name "payload.elf". */
int sceKernelSetProcessName(const char* name);

int main(void){
  sceKernelSetProcessName("WHBridge");
  uint32_t fw = kernel_get_fw_version();
  /* The widgets folder holds the log, the Widget Store's installs and the hub
   * settings. A console set up only through the Widget Store has never had it
   * created over FTP, and every write into it would fail. */
  mkdir(WH_WIDGETS_DIR, 0755);
  wh_flog("installer", "---- WHBridge %s start ----", WH_VERSION);
  char head[64];
  snprintf(head, sizeof head, "WHBridge %s, fw=%08x", WH_VERSION, fw);
  wh_log_head(head);
  struct wh_bridge* br = wh_bridge_for_fw(fw);
  if (br) wh_hubauto_load(br);   /* hub builds this console patched before */
  log_hubs(br);
  if (!br) { notify("WHBridge failed: payload damaged (embedded hub patch)"); return 1; }
  if (!br->n)
    /* Nothing shipped or saved for this firmware: install anyway. The hook finds
     * the hub on its own and the console patches it when it first opens. */
    LOG("start fw=%08x: no shipped hub patch for FW %x.%02x (shipped: %s); the hub is patched on the console when it opens\n",
        fw, fw >> 24, (fw >> 16) & 0xff, wh_bridge_fws);
  for (size_t i = 0; i < br->n; i++)
    LOG("start fw=%08x hub build %zu/%zu: delta=%zuB -> bridge %zuB for hub %lluB\n", fw, i + 1, br->n,
        br->hubs[i].dlen, br->hubs[i].blen, (unsigned long long)br->hubs[i].hub_size);
  /* The hub has to be on Home for its widgets to show; Home picks up a change
   * only after a ShellUI restart, done once the install below is in place. */
  int activated = wh_hub_activate();
  pid_t pid = find_pid("SceShellUI");
  if (pid < 0) { notify("WHBridge failed: ShellUI not found"); return 1; }
  /* Claim the generation first: a resident older payload stops reinstalling (it
   * checks under the install lock) instead of racing this install. */
  unsigned gen = wh_gen_bump();
  int reload = 0;
  int rc = wh_install_retry(pid, br, &reload, gen);
  if (rc == WH_RC_SUPERSEDED) { wh_flog("installer", "an even newer payload took over; exiting"); return rc; }
  if (rc == WH_RC_PRELUDE) { notify("WHBridge failed: widget code"); return 1; }
  if (rc == WH_RC_NOMEM) { notify("WHBridge failed: out of memory"); return 1; }
  if (rc == WH_RC_ATTACH || rc == WH_RC_ATTACH_WAIT || rc == WH_RC_LOCK) { wh_flog("installer", "install failed rc=%d", rc); notify("WHBridge failed: attach (rc=%d)", rc); return rc; }
  /* Stay resident as the widget asset server (the hub's Image only loads http://). */
  const char* why = "";
  int as = wh_asset_open(&gen, &why);
  const char* hook = rc == WH_OK ? (reload ? "WHBridge reloaded" : "WHBridge loaded")
                  : rc == WH_RC_FOREIGN_HOOK ? "WHBridge failed: hook owned by something else" : "WHBridge failed";
  int plain = (rc == WH_OK || rc == WH_RC_FOREIGN_HOOK);   /* message already says it all */
  char wsum[300] = "";
  if (rc == WH_OK) {
    if (wh_wbad) snprintf(wsum, sizeof wsum, "\nWidgets: %d loaded, %d failed (%s%s)", wh_wok, wh_wbad, wh_wfail, wh_wmore ? ", ..." : "");
    else snprintf(wsum, sizeof wsum, "\nWidgets: %d loaded", wh_wok);
  }
  wh_update_start();
  char newer[32], upd[64] = "";
  if (wh_update_newer(newer, sizeof newer, 3000)) snprintf(upd, sizeof upd, "\nUpdate available: v%s", newer);
  if (as >= 0) {
    /* Hub just made visible: restart ShellUI so Home lists it. The request goes to
     * the shared coordinator, which the asset loop drives: one restart for every
     * payload that asks around now, and the loop reinstalls into the new ShellUI. */
    int restart = activated > 0 && rc == WH_OK;
    if (restart) snprintf(wsum + strlen(wsum), sizeof wsum - strlen(wsum), "\nWelcome Hub enabled: restarting Home");
    if (plain) notify("%s  v%s%s\nAsset server: running%s", hook, WH_VERSION, wsum, upd);
    else notify("%s (rc=%d)  v%s\nAsset server: running%s", hook, rc, WH_VERSION, upd);
    if (restart) {
      if (shellui_coord_request(WH_COORD_NAME, pid, 0, 0)) wh_flog("activator", "ShellUI restart request failed; sign out and back in to see the Welcome Hub");
      else wh_flog("activator", "ShellUI restart requested so Home lists the Welcome Hub");
    }
    wh_asset_loop(as, gen, pid, br, rc == WH_OK);   /* does not return */
  }
  if (activated > 0) wh_flog("activator", "sign out and back in to see the Welcome Hub");
  if (plain) notify("%s  v%s%s\nAsset server: not running (%s)%s", hook, WH_VERSION, wsum, why, upd);
  else notify("%s (rc=%d)  v%s\nAsset server: not running (%s)%s", hook, rc, WH_VERSION, why, upd);
  return rc;
}
