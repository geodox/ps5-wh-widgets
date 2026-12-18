/* Update check: is a newer WHBridge release published? */
#ifndef WH_UPDATE_H
#define WH_UPDATE_H
#include <stddef.h>

/* Start fetching the published version in the background (call once, early). */
void wh_update_start(void);

/* Wait up to `ms` for the check. 1 and the newer version ("26.12.20 beta") in
 * `out` when a newer release is published; 0 when not, offline, or still waiting. */
int wh_update_newer(char* out, size_t n, int ms);
#endif
