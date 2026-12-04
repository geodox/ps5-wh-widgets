/* Host check of the on-console hub patcher (framework/hubpatch.c).
 *   hubpatch_test <hub.hbc> [<expected.delta>]
 *   hubpatch_test --fuzz <N> <hub.hbc>    N random corruptions with a re-signed footer:
 *                                         must fail or succeed cleanly (build with ASan)
 * Prints one JSON line: {"ok":1,"fids":[...],"hubmods":"...","dlen":N,"same":0|1}
 * ("same": the delta is byte-identical to the expected one from tools/build_deltas.js),
 * or {"ok":0,"err":"..."}. tools/tests/hubpatch_test.js runs it on every dump. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hubpatch.h"

static uint8_t *slurp(const char *p, size_t *n){
  FILE *f = fopen(p, "rb"); if (!f) { perror(p); exit(2); }
  fseek(f, 0, SEEK_END); *n = (size_t)ftell(f); fseek(f, 0, SEEK_SET);
  uint8_t *b = malloc(*n ? *n : 1);
  if (fread(b, 1, *n, f) != *n) { perror("read"); exit(2); }
  fclose(f); return b;
}
static void log_line(const char *l){ fprintf(stderr, "  %s\n", l); }

/* Corrupt a few bytes where the parser and decoder look (header, tables, code),
 * fix the footer so the SHA-1 check passes, and build. */
static int fuzz(const char *path, int iters){
  size_t n; uint8_t *orig = slurp(path, &n), *hub = malloc(n);
  uint32_t seed = 12345, ok = 0;
  for (int it = 0; it < iters; it++) {
    memcpy(hub, orig, n);
    int edits = 1 + it % 8;
    for (int e = 0; e < edits; e++) {
      seed = seed * 1103515245u + 12345u;
      size_t at = (it % 3 == 0) ? 32 + seed % 96 : (it % 3 == 1) ? 128 + seed % (n / 8) : seed % (n - 20);
      seed = seed * 1103515245u + 12345u;
      hub[at] = (uint8_t)(seed >> 16);
    }
    hp_sha1(hub, n - 20, hub + n - 20);
    struct hp_result r;
    if (!hp_build(hub, n, &r, 0)) { ok++; hp_free(&r); }
  }
  printf("fuzz: %d runs, %u built, no crash\n", iters, ok);
  free(hub); free(orig);
  return 0;
}

int main(int argc, char **argv){
  if (argc == 4 && !strcmp(argv[1], "--fuzz")) return fuzz(argv[3], atoi(argv[2]));
  if (argc < 2) { fprintf(stderr, "usage: %s <hub.hbc> [<expected.delta>]\n", argv[0]); return 2; }
  size_t n; uint8_t *hub = slurp(argv[1], &n);
  struct hp_result r;
  if (hp_build(hub, n, &r, log_line)) { printf("{\"ok\":0,\"err\":\"%s\"}\n", r.err); return 1; }
  int same = -1;
  if (argc > 2) {
    size_t en; uint8_t *e = slurp(argv[2], &en);
    same = en == r.dlen && !memcmp(e, r.delta, en);
    free(e);
  }
  printf("{\"ok\":1,\"fids\":[");
  for (int i = 0; i < 8; i++) printf(i ? ",%d" : "%d", r.fids[i]);
  printf("],\"hubmods\":\"%s\",\"dlen\":%zu,\"blen\":%zu,\"same\":%d}\n", r.hubmods, r.dlen, r.blen, same);
  /* a modified hub must be refused, not patched wrong */
  hub[n / 2] ^= 1;
  struct hp_result bad;
  int refused = hp_build(hub, n, &bad, 0) != 0;
  if (!refused) { hp_free(&bad); fprintf(stderr, "corrupt hub accepted\n"); return 1; }
  hp_free(&r); free(hub);
  return 0;
}
