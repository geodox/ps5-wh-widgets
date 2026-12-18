/* Recovery: restart SceShellUI so the launch daemon respawns it fresh. Keeps the
 * jailbreak (kernel stays exploited). The restart goes through the shared
 * coordinator, so cooperating payloads (and our resident server) know it was
 * deliberate; one-shot, so it drives the coordinator itself until it is done. */
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <ps5/kernel.h>
#include <ps5/klog.h>
#include <fcntl.h>
#include "coord.h"
#include "remote.h"
#include "util.h"

#define OUT(...) do { klog_printf("[whk] " __VA_ARGS__); printf("[whk] " __VA_ARGS__); } while (0)

static void toast(const char* msg){ notify("%s", msg); }

int main(void) {
  pid_t pid = find_pid("SceShellUI");
  OUT("SceShellUI pid=%d\n", pid);
  if (pid < 0) { OUT("not found\n"); return 1; }
  if (shellui_coord_request("whctl", pid, SHELLUI_COORD_IMMEDIATE, SHELLUI_COORD_IMMEDIATE)) {
    OUT("restart request failed (errno=%d)\n", errno);
    return 1;
  }
  /* A resident payload may run the restart first; either way the pid changes. */
  for (int t = 0; t < 100; t++) {           /* up to ~10 s */
    int r = shellui_coord_tick(pid, toast);
    if (r == 2) { OUT("SceShellUI %d restarted\n", pid); return 0; }
    if (find_pid("SceShellUI") != pid) { OUT("SceShellUI %d restarted (by another payload)\n", pid); return 0; }
    usleep(100000);
  }
  OUT("SceShellUI %d not restarted in 10 s\n", pid);
  return 1;
}
