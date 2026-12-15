/* Shared helpers: version, paths, the log file, notifications, byte helpers. */
#ifndef WH_UTIL_H
#define WH_UTIL_H
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <ps5/klog.h>

/* ---- payload version (YY.MM.DD.x; bumped only for a release) ---- */
#define WH_VERSION "26.12.15 beta"

/* Drop folder: one sub-folder per widget (config.json + widget.js + assets). */
#define WH_WIDGETS_DIR "/data/wh-widgets"

/* wh_kill.elf touches this just before it SIGKILLs SceShellUI, so the resident
 * payload's crash-loop guard can tell a deliberate restart from a crash. */
#define WH_KILL_MARK WH_WIDGETS_DIR "/.kill"

/* ---- log file: /data/wh-widgets/wh.log (rotates to wh.log.1 at 256 KB) ---- */
#define WH_LOG_FILE  "/data/wh-widgets/wh.log"
#define WH_LOG_OLD   "/data/wh-widgets/wh.log.1"
#define WH_LOG_MAX   (256*1024)

/* Append one "<time> [tag] message" line to wh.log. */
void wh_flog(const char* tag, const char* fmt, ...);

/* Remember `line` (version, firmware, hub build) to repeat at the top of each
 * new wh.log after a rotation. */
void wh_log_head(const char* line);

/* Log to klog, stdout and wh.log (tag "installer"). */
#define LOG(...) do { char _lb[600]; snprintf(_lb, sizeof _lb, __VA_ARGS__); \
  klog_printf("[wc] %s", _lb); printf("[wc] %s", _lb); wh_flog("installer", "%s", _lb); } while (0)

/* Show a system notification on the console. */
void notify(const char *fmt, ...);

void put64(uint8_t *b, uint64_t v);
uint64_t get64(const uint8_t *b);
uint64_t fnv1a64(const uint8_t *p, size_t n);

/* Widget folder / file names: letters, digits, '.', '_', '-'; no leading '.'
 * and no "..". Used for both the asset server and the prelude's glyph names. */
int wh_name_ok(const char *s, size_t n);

/* "image/png" or "image/jpeg" for a .png/.jpg/.jpeg name, else NULL. */
const char *wh_img_type(const char *f);

/* Where the resident payload serves widget images (hub Image loads http:// only). */
#define WH_ASSET_URL  "http://127.0.0.1:8098/"

#endif
