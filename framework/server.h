/* Widget asset server interface (see server.c). */
#ifndef WH_SERVER_H
#define WH_SERVER_H
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

/* Bind the asset port. *gen is the generation this payload claimed with
 * wh_gen_bump() (0: claim one now). Returns the listening socket, or -1 with
 * *why set. */
int wh_asset_open(unsigned *gen, const char **why);

/* Current generation in /data/wh-widgets/.wh_gen (0 when unreadable). A newer
 * install bumps it; an older resident server exits when it sees a higher one. */
unsigned wh_gen_read(void);
/* Claim the next generation (0 if the file can't be written). A payload claims
 * before its first install, so an older resident stops reinstalling at once. */
unsigned wh_gen_bump(void);

/* Serve until a newer install bumps the generation; never returns. Also watches
 * SceShellUI: if it respawns (losing our hook), reinstall before the next focus;
 * and a hub build without a delta gets one built on the console (hubauto.c),
 * added to `br`. */
struct wh_bridge;
void wh_asset_loop(int s, unsigned my, pid_t shell, struct wh_bridge *br, int auto_reload);

#endif
