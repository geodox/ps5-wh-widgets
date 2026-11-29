/* Per-hub-build delta table (see bridge.h). deltas.h and deltas.S are generated
 * by tools/build_deltas.js and copied in by build.sh. */
#include "bridge.h"
#include "deltas.h"
#include "util.h"

static const struct {
  unsigned fw;
  const uint8_t *start, *end;
  const char *hubmods;
} wh_deltas[] = { WH_DELTA_TABLE };

const char wh_bridge_fws[] = WH_DELTA_FWS;

const struct wh_bridge *wh_bridge_for_fw(uint32_t fw){
  static struct wh_bridge b;
  b = (struct wh_bridge){ .fw = fw >> 16 };
  uint8_t hashes[WH_MAX_HUBS * 8];
  for (size_t i = 0; i < sizeof wh_deltas / sizeof wh_deltas[0]; i++) {
    if (wh_deltas[i].fw != b.fw) continue;
    const uint8_t *d = wh_deltas[i].start;
    size_t n = (size_t)(wh_deltas[i].end - d);
    /* delta header (tools/make_delta.js): [0] hub size, [16] op count, [56] rebuilt bridge size */
    uint64_t ops = n >= 96 ? get64(d + 16) : 0;
    size_t blen = n >= 96 ? (size_t)get64(d + 56) : 0;
    if (n < 96 || blen < 0x100000 || 96 + ops * 16 > n || b.n == WH_MAX_HUBS) {
      LOG("embedded delta %zu for %x.%02x is corrupt (%zuB)\n", b.n, b.fw >> 8, b.fw & 0xff, n);
      return 0;
    }
    b.hubs[b.n] = (struct wh_hub){ d, n, blen, get64(d), wh_deltas[i].hubmods };
    put64(hashes + b.n * 8, fnv1a64(d, n));
    b.dlen += (n + 15) & ~(size_t)15;
    if (blen > b.blen) b.blen = blen;
    b.n++;
  }
  if (!b.n) return 0;
  b.bhash = fnv1a64(hashes, b.n * 8);
  return &b;
}
