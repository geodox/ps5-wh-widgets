/* Per-hub-build delta table (see bridge.h). deltas.h and deltas.S are generated
 * by tools/build_deltas.js and copied in by build.sh. */
#include <string.h>
#include "bridge.h"
#include "deltas.h"
#include "util.h"

static const struct {
  unsigned fw;
  const uint8_t *start, *end;
  const char *hubmods;
} wh_deltas[] = { WH_DELTA_TABLE };

const char wh_bridge_fws[] = WH_DELTA_FWS;

static struct wh_bridge g_bridge;

int wh_bridge_add(struct wh_bridge *b, const uint8_t *d, size_t n, const char *hubmods, int local){
  /* delta header (tools/make_delta.js): [0] hub size, [16] op count, [32] hub source
   * hash, [56] rebuilt bridge size */
  uint64_t ops = n >= 96 ? get64(d + 16) : 0;
  size_t blen = n >= 96 ? (size_t)get64(d + 56) : 0;
  if (n < 96 || blen < 0x100000 || ops > (n - 96) / 16) return -1;
  if (b->n == WH_MAX_HUBS) return -2;
  if (wh_bridge_find(b, get64(d), d + 32) >= 0) return -3;
  b->hubs[b->n] = (struct wh_hub){ d, n, blen, get64(d), hubmods, local };
  b->dlen += (n + 15) & ~(size_t)15;
  if (blen > b->blen) b->blen = blen;
  b->n++;
  uint8_t hashes[WH_MAX_HUBS * 8];
  for (size_t i = 0; i < b->n; i++) put64(hashes + i * 8, fnv1a64(b->hubs[i].delta, b->hubs[i].dlen));
  b->bhash = fnv1a64(hashes, b->n * 8);
  return 0;
}

int wh_bridge_find(const struct wh_bridge *b, uint64_t hub_size, const uint8_t src_hash[20]){
  for (size_t i = 0; i < b->n; i++)
    if (b->hubs[i].hub_size == hub_size && !memcmp(b->hubs[i].delta + 32, src_hash, 20)) return (int)i;
  return -1;
}

struct wh_bridge *wh_bridge_for_fw(uint32_t fw){
  struct wh_bridge *b = &g_bridge;
  *b = (struct wh_bridge){ .fw = fw >> 16 };
  /* A delta depends only on its hub build (the maps for one hub on several
   * firmwares differ only in `fw`), and the detour applies one only to a hub of
   * the same size and source hash. So every shipped delta goes in: this
   * firmware's first, then the rest, which covers a hub build that was dumped on
   * another firmware (FW 11.20 running the built-in 11.0.2 hub of 11.40). */
  for (int pass = 0; pass < 2; pass++)
    for (size_t i = 0; i < sizeof wh_deltas / sizeof wh_deltas[0]; i++) {
      if ((wh_deltas[i].fw == b->fw) != (pass == 0)) continue;
      const uint8_t *d = wh_deltas[i].start;
      size_t n = (size_t)(wh_deltas[i].end - d);
      int rc = wh_bridge_add(b, d, n, wh_deltas[i].hubmods, 0);
      if (rc == -1) {
        LOG("embedded delta %zu for %x.%02x is corrupt (%zuB)\n", i, wh_deltas[i].fw >> 8, wh_deltas[i].fw & 0xff, n);
        return 0;
      }
      /* -3: that hub is in already (shipped for several firmwares); -2 cannot
       * happen, build_deltas.js caps the hub builds at WH_MAX_HUBS */
    }
  return b;
}
