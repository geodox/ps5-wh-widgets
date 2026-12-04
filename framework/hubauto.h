/* On-console hub support: a Welcome Hub build no shipped delta covers gets a
 * delta built on the console from the hub's own bytecode (hubpatch.c), cached
 * in WH_HUBS_DIR for later payload starts (see hubauto.c). */
#ifndef WH_HUBAUTO_H
#define WH_HUBAUTO_H
#include <sys/types.h>
#include "util.h"

#define WH_HUBS_DIR WH_WIDGETS_DIR "/hubs"

struct wh_bridge;

/* Add the hub builds this console patched earlier (same payload version) to
 * `br`. Returns how many were added. */
int wh_hubauto_load(struct wh_bridge *br);

/* Called about once a second by the resident payload. When the detour has seen
 * a hub no delta matched (cave.h CV_UNMATCH), read it from SceShellUI `pid`,
 * build its delta, cache it and add it to `br`. Returns 1 when `br` gained a hub
 * build (reinstall, then reload the hub), else 0. Each hub is tried once per
 * payload run. */
int wh_hubauto_poll(pid_t pid, struct wh_bridge *br);

#endif
