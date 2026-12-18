/* SceShellUI coordination shared with other payloads that hook ShellUI.
 *
 * shellui_coord.h is vendored unchanged from github.com/geodox/ps5-shellui-coord
 * (MIT): payloads coalesce ShellUI restarts into one, recognise each other's
 * deliberate restarts (so no crash-loop guard trips on them) and take turns
 * attaching (attach.lock). Every ShellUI kill in this project goes through
 * shellui_coord_request() + shellui_coord_tick(); the kill itself needs raised
 * credentials, so it is done by shellui_kill (remote.c). */
#ifndef WH_COORD_H
#define WH_COORD_H
#include <sys/types.h>

/* SIGKILL `pid` with raised credentials. 0 on success. Call only from
 * shellui_coord_tick (via SHELLUI_COORD_KILL_FN). */
int shellui_kill(pid_t pid);

#define SHELLUI_COORD_KILL_FN(pid) shellui_kill(pid)
#include "shellui_coord.h"

#define WH_COORD_NAME "WHBridge"   /* shown in the shared "Reloading PS5 UI (...)" toast */
#endif
