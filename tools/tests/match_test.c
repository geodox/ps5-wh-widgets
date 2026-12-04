/* Native check of the generated choose_buffer helper (WH_C_MATCH) with delta rebuild.
 * Runs the real bytes from wh_detour.h against the real hub + bridge files.
 *   match_test <original.hbc> <bridge.hbc> <bridge.delta> [<other hub's .delta> ...]
 * Other deltas (built from other hubs) go first in the chain, as decoys the helper
 * must skip; the hub's own delta is last, so its selector digit is the decoy count. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/mman.h>
#include "wh_detour.h"

typedef struct Buf { void** vt; uint8_t* data; size_t size; } Buf;
static size_t b_size(Buf* b) { return b->size; }
static uint8_t* b_data(Buf* b) { return b->data; }
static void* VT[8];

static uint8_t* slurp(const char* p, size_t* n) {
  FILE* f = fopen(p, "rb"); if (!f) { perror(p); exit(2); }
  fseek(f, 0, SEEK_END); *n = ftell(f); fseek(f, 0, SEEK_SET);
  uint8_t* b = malloc(*n); if (fread(b, 1, *n, f) != *n) { perror("read"); exit(2); } fclose(f); return b;
}
static void put64(uint8_t* p, uint64_t v) { memcpy(p, &v, 8); }
static uint64_t get64(const uint8_t* p) { uint64_t v; memcpy(&v, p, 8); return v; }

int main(int argc, char** argv) {
  if (argc < 4) { fprintf(stderr, "usage: %s <orig.hbc> <bridge.hbc> <bridge.delta> [<other.delta> ...]\n", argv[0]); return 2; }
  size_t sn, bn;
  uint8_t* src = slurp(argv[1], &sn); uint8_t* br = slurp(argv[2], &bn);
  VT[2] = (void*)b_size; VT[3] = (void*)b_data;       /* vtable[16]=size, [24]=data */

  /* chain: decoys (argv[4..]) then the hub's own delta (argv[3]), like install.c */
  int nd = argc - 3;
  uint8_t** blobs = calloc(nd, sizeof *blobs);
  for (int i = 0; i < nd; i++) {
    size_t dn; uint8_t* d = slurp(argv[i + 1 < nd ? i + 4 : 3], &dn);
    blobs[i] = d;
  }
  uint64_t dsz = 0;
  for (int i = 0; i < nd; i++) if (get64(blobs[i] + 56) > dsz) dsz = get64(blobs[i] + 56);
  uint8_t* dst = calloc(1, dsz);
  for (int i = 0; i < nd; i++) {
    put64(blobs[i] + 8, (uint64_t)dst); put64(blobs[i] + 24, 0); put64(blobs[i] + 64, 0);
    put64(blobs[i] + 72, i + 1 < nd ? (uint64_t)blobs[i + 1] : 0);
    put64(blobs[i] + 80, (uint64_t)('0' + i));
  }
  uint8_t* mine = blobs[nd - 1];

  uint8_t* code = mmap(0, 0x1000, PROT_READ|PROT_WRITE|PROT_EXEC, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0);
  memcpy(code, WH_C_MATCH, sizeof WH_C_MATCH);
  char needle[] = WH_NEEDLE;
  char sel[] = "x";                                   /* the prelude's hub index digit */
  uint64_t bsize = dsz;                               /* the bridge size() slot */
  put64(code + WH_M_NEEDLE, (uint64_t)needle);
  put64(code + WH_M_DELTA, (uint64_t)blobs[0]);
  put64(code + WH_M_SELECT, (uint64_t)sel);
  put64(code + WH_M_BSIZE, (uint64_t)&bsize);
  uint64_t unm[3] = { 0, 0, 0 };                      /* cave.h CV_UNMATCH: data, size, count */
  put64(code + WH_M_UNMATCH, (uint64_t)unm);
  void* (*match)(void*, void*) = (void* (*)(void*, void*))code;

  Buf bsrc = { VT, src, sn }, bbr = { VT, dst, dsz }, bsmall = { VT, src, 1000 };
  Buf* hsrc = &bsrc; Buf* hbr = &bbr; Buf* hsmall = &bsmall;
  int fails = 0;

  /* 1: small buffer -> source unchanged */
  void* r = match(&hsmall, &hbr);
  printf("small buffer   -> %s\n", r == &hsmall ? "source (ok)" : "WRONG"); fails += r != &hsmall;

  /* 2: hub buffer -> bridge, rebuilt byte-exact, selector and size set, decoys skipped */
  r = match(&hsrc, &hbr);
  int same = bsize == bn && !memcmp(dst, br, bn);
  uint64_t built = get64(mine + 24), skipped = 0;
  for (int i = 0; i + 1 < nd; i++) skipped += get64(blobs[i] + 64) == 1 && get64(blobs[i] + 24) == 0;
  printf("hub buffer     -> %s, rebuilt %s, built=%llu, selector '%c', size %llu%s, %llu/%d decoys skipped\n",
         r == &hbr ? "bridge (ok)" : "WRONG", same ? "byte-exact (ok)" : "MISMATCH", (unsigned long long)built,
         sel[0], (unsigned long long)bsize, bsize == bn ? " (ok)" : " WRONG", (unsigned long long)skipped, nd - 1);
  fails += (r != &hbr) + !same + (built != 1) + (sel[0] != '0' + nd - 1) + ((int)skipped != nd - 1);

  /* 3: second time -> bridge, no rebuild (scribble dst first to prove it) */
  dst[100] ^= 0xff; r = match(&hsrc, &hbr);
  printf("hub again      -> %s, %s\n", r == &hbr ? "bridge (ok)" : "WRONG", dst[100] != br[100] ? "not rebuilt (ok)" : "REBUILT");
  fails += (r != &hbr) + (dst[100] == br[100]); dst[100] ^= 0xff;

  /* 4: other hub (source hash differs) -> source, mismatch counted */
  src[20] ^= 0x55; r = match(&hsrc, &hbr);
  uint64_t mm = get64(mine + 64);
  int rec = unm[0] == (uint64_t)src && unm[1] == sn && unm[2] == 1;
  printf("hash mismatch  -> %s, mismatch=%llu, unmatched hub %s\n", r == &hsrc ? "source (ok)" : "WRONG",
         (unsigned long long)mm, rec ? "recorded (ok)" : "NOT RECORDED");
  fails += (r != &hsrc) + (mm != 1) + !rec; src[20] ^= 0x55;

  /* 5: size differs -> source */
  bsrc.size = sn - 1; r = match(&hsrc, &hbr); bsrc.size = sn;
  mm = get64(mine + 64);
  rec = unm[1] == sn - 1 && unm[2] == 2;
  printf("size mismatch  -> %s, mismatch=%llu, unmatched hub %s\n", r == &hsrc ? "source (ok)" : "WRONG",
         (unsigned long long)mm, rec ? "recorded (ok)" : "NOT RECORDED");
  fails += (r != &hsrc) + (mm != 2) + !rec;

  printf(fails ? "FAILED (%d)\n" : "ALL OK\n", fails);
  return fails != 0;
}
