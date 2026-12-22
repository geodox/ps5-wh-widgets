/* The bridge for this console's hub: which embedded deltas to use (one per
 * supported hub build, built by tools/build_deltas.js; a firmware can have
 * several, since consoles on one firmware can run different Welcome Hub builds,
 * and a hub build dumped on one firmware can run on another) and the hub facts
 * that go with them. The detour tries them in order and
 * swaps only for the one whose hub size and source hash match, so a hub that
 * differs from every dump stays untouched. */
#ifndef WH_BRIDGE_H
#define WH_BRIDGE_H
#include <stddef.h>
#include <stdint.h>

#define WH_MAX_HUBS 10      /* shipped + patched on the console: the hub index is one prelude digit */

struct wh_hub {
  const uint8_t *delta;     /* tools/make_delta.js blob */
  size_t dlen;
  size_t blen;              /* size of the bridge the delta rebuilds */
  uint64_t hub_size;        /* size of the hub the delta was built from */
  const char *hubmods;      /* hub module ids by name: a JS object literal
                             * (tools/fid_match.js) the prelude picks by hub index
                             * as globalThis.__wh_hubmods */
  int local;                /* built on this console (hubauto.c), not shipped */
};

struct wh_bridge {
  unsigned fw;              /* console firmware (0x1360 = FW 13.60): its deltas go first */
  size_t n;                 /* hub builds, tried in this order */
  struct wh_hub hubs[WH_MAX_HUBS];
  size_t dlen;              /* all deltas laid out back to back (16-byte aligned) */
  size_t blen;              /* largest bridge: the one buffer every delta rebuilds into */
  uint64_t bhash;           /* FNV-1a64 over the deltas: spots identical bridges on reload */
};

/* The bridge for kernel firmware version `fw` (kernel_get_fw_version()): every
 * built-in delta, the ones built for `fw` first, plus what hubauto.c adds. NULL
 * when an embedded delta is corrupt. */
struct wh_bridge *wh_bridge_for_fw(uint32_t fw);

/* Append a hub build: `delta` (make_delta.js layout) and `hubmods` must stay
 * valid for the payload's lifetime. 0 = added; -1 corrupt delta; -2 table full;
 * -3 that hub (size + source hash) is already covered. */
int wh_bridge_add(struct wh_bridge *b, const uint8_t *delta, size_t n, const char *hubmods, int local);

/* Index of the hub build with this HBC size and source hash (HBC bytes 12..32),
 * or -1. */
int wh_bridge_find(const struct wh_bridge *b, uint64_t hub_size, const uint8_t src_hash[20]);

/* Supported firmwares, for messages: "11.20, 11.40, 13.20, 13.40, 13.60". */
extern const char wh_bridge_fws[];

#endif
