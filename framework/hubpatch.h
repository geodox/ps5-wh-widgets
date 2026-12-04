/* On-console hub patcher: builds the bridge delta for a Welcome Hub build that no
 * shipped delta covers, from the console's own decrypted hub bytecode.
 *
 * C port of tools/fid_match.js (exact matches + module anchors, no reference
 * hub needed), tools/build_bridge_hbc.js, tools/hbc_rebuild.js and
 * tools/make_delta.js. tools/tests/hubpatch_test.c checks it against those tools
 * on every hub dump: same functions, same bridge, same delta. */
#ifndef WH_HUBPATCH_H
#define WH_HUBPATCH_H
#include <stddef.h>
#include <stdint.h>

struct hp_result {
  uint8_t *delta; size_t dlen;   /* tools/make_delta.js layout, verified (malloc'd) */
  size_t blen;                   /* size of the bridge the delta rebuilds */
  char hubmods[640];             /* JS object literal for globalThis.__wh_hubmods */
  int fids[16];                  /* matched function per target (HP_TARGETS order) */
  char err[240];                 /* why it failed */
};

/* Build the delta for `hub` (a complete HBC v89 file, as Hermes received it).
 * Returns 0 and fills `r`, or -1 with r->err set. `log` (optional) gets one line
 * per step. */
int hp_build(const uint8_t *hub, size_t len, struct hp_result *r, void (*log)(const char *line));
void hp_free(struct hp_result *r);

/* SHA-1 of `n` bytes (also used to check the hub's footer). */
void hp_sha1(const uint8_t *p, size_t n, uint8_t out[20]);

#endif
