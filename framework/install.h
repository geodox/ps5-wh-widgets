/* Installing the detour + prelude into SceShellUI (see install.c). */
#ifndef WH_INSTALL_H
#define WH_INSTALL_H
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

struct wh_bridge;

/* Address of the cave the last successful install wrote into SceShellUI
 * (cave.h layout; 0 = none yet). */
extern uintptr_t wh_cave_addr;

/* One full install into SceShellUI `pid`, under the cross-process install lock.
 * Returns a WH_RC_* code (WH_OK = installed) and sets *reload_out when an earlier
 * hook of ours was replaced. `my` is the caller's generation: WH_RC_SUPERSEDED
 * (nothing done) once a newer payload has claimed a higher one; 0 = no check. */
int wh_install_once(pid_t pid, const struct wh_bridge *br, int *reload_out, unsigned my);

/* Failures worth an immediate retry: allocating or writing memory in ShellUI
 * (WH_RC_NO_GADGET .. WH_RC_CAVE_VERIFY). */
static inline int wh_rc_transient(int rc){ return rc >= 20 && rc <= 26; }

/* wh_install_once, retried: up to 5 tries for transient allocation/write
 * failures and up to ~10 s while PT_ATTACH fails (another tool attached to the
 * live ShellUI). Returns the last rc, WH_RC_SUPERSEDED included. */
int wh_install_retry(pid_t pid, const struct wh_bridge *br, int *reload_out, unsigned my);

/* Install into a freshly respawned SceShellUI: wait for libhermes, then
 * wh_install_retry. Returns the rc, or -1 if a newer resident install took over
 * while we waited. */
int wh_rehook(pid_t np, unsigned my, const struct wh_bridge *br);

/* Rebuild the prelude and swap the hook in place, without restarting SceShellUI
 * or reloading the payload: the old cave stays mapped for in-flight calls and
 * one 8-byte slot write moves the detour to the new prelude. The revision stamp
 * makes the hub adopt the new widget set the next time it evaluates its bundle. */
int wh_refresh_in_place(pid_t pid, const struct wh_bridge *br, unsigned my);

#endif
