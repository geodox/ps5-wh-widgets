/* On-console hub patcher (see hubpatch.h). Steps, each a port of the named tool:
 *   parse + disassemble   tools/hbc.js
 *   find the 8 functions  tools/fid_match.js: normalized-stream SHA-1 equal to the
 *                         13.20 reference's (hubpatch_data.h), unique on the hub
 *   check + derive params tools/fid_match.js deriveParams (exact match: the
 *                         reference instruction index is the hub's)
 *   find hub modules      tools/fid_match.js MODULES anchors: the one module whose
 *                         closure tree has every anchor string
 *   build the bridge      tools/build_bridge_hbc.js + tools/hbc_rebuild.js
 *   make the delta        tools/make_delta.js (same greedy encoder, verified)
 * Any doubt fails the build: the hub is then left stock. The input comes from
 * another process's memory, so every offset is bounds-checked. */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "hubpatch.h"
#include "hubpatch_data.h"

/* ---- SHA-1 ------------------------------------------------------------------- */
struct sha1 { uint32_t h[5]; uint64_t n; uint8_t buf[64]; size_t bl; };
static uint32_t rol(uint32_t x, int n){ return (x << n) | (x >> (32 - n)); }
static void sha1_block(uint32_t h[5], const uint8_t *p){
  uint32_t w[80];
  for (int i = 0; i < 16; i++) w[i] = (uint32_t)p[4*i] << 24 | (uint32_t)p[4*i+1] << 16 | (uint32_t)p[4*i+2] << 8 | p[4*i+3];
  for (int i = 16; i < 80; i++) w[i] = rol(w[i-3] ^ w[i-8] ^ w[i-14] ^ w[i-16], 1);
  uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
  for (int i = 0; i < 80; i++) {
    uint32_t f, k;
    if (i < 20) { f = (b & c) | (~b & d); k = 0x5A827999; }
    else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1; }
    else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDC; }
    else { f = b ^ c ^ d; k = 0xCA62C1D6; }
    uint32_t t = rol(a, 5) + f + e + k + w[i];
    e = d; d = c; c = rol(b, 30); b = a; a = t;
  }
  h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
}
static void sha1_init(struct sha1 *s){
  s->h[0] = 0x67452301; s->h[1] = 0xEFCDAB89; s->h[2] = 0x98BADCFE; s->h[3] = 0x10325476; s->h[4] = 0xC3D2E1F0;
  s->n = 0; s->bl = 0;
}
static void sha1_add(struct sha1 *s, const void *v, size_t n){
  const uint8_t *p = (const uint8_t*)v;
  s->n += n;
  if (s->bl) {
    size_t t = 64 - s->bl; if (t > n) t = n;
    memcpy(s->buf + s->bl, p, t); s->bl += t; p += t; n -= t;
    if (s->bl == 64) { sha1_block(s->h, s->buf); s->bl = 0; }
  }
  for (; n >= 64; p += 64, n -= 64) sha1_block(s->h, p);
  if (n) { memcpy(s->buf, p, n); s->bl = n; }
}
static void sha1_str(struct sha1 *s, const char *t){ sha1_add(s, t, strlen(t)); }
static void sha1_end(struct sha1 *s, uint8_t out[20]){
  uint64_t bits = s->n * 8;
  uint8_t pad = 0x80, z = 0;
  sha1_add(s, &pad, 1);
  while (s->bl != 56) sha1_add(s, &z, 1);
  uint8_t len[8];
  for (int i = 0; i < 8; i++) len[i] = (uint8_t)(bits >> (56 - 8 * i));
  sha1_add(s, len, 8);
  for (int i = 0; i < 5; i++) { out[4*i] = s->h[i] >> 24; out[4*i+1] = s->h[i] >> 16; out[4*i+2] = s->h[i] >> 8; out[4*i+3] = s->h[i]; }
}
void hp_sha1(const uint8_t *p, size_t n, uint8_t out[20]){ struct sha1 s; sha1_init(&s); sha1_add(&s, p, n); sha1_end(&s, out); }

/* ---- little-endian helpers ------------------------------------------------------ */
static uint32_t rd32(const uint8_t *p){ return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static void wr32(uint8_t *p, uint32_t v){ p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static void wr64(uint8_t *p, uint64_t v){ for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static uint64_t rd64(const uint8_t *p){ uint64_t v = 0; for (int i = 7; i >= 0; i--) v = v << 8 | p[i]; return v; }
static uint32_t al4(uint32_t x){ return (x + 3) & ~3u; }

/* ---- parsed HBC ------------------------------------------------------------------ */
struct hfn { uint32_t offset, size, params, info, frame, lhdr, infobase; uint8_t flags, exc, over; };
enum { S_FH, S_KINDS, S_IDENT, S_TAB, S_OVER, S_STORE, S_ARR, S_KEY, S_VAL, S_BIGT, S_BIGS, S_RET, S_RES, S_CJS, S_SRC, S_N };
struct hbc {
  const uint8_t *b; size_t len;
  uint32_t fileLength, globalCode, nfn, nkinds, nident, nstr, nover, storage, debugoff;
  uint32_t sect[S_N], ssize[S_N], send;
  struct hfn *fn;
  uint32_t *soff, *slen; uint8_t *sutf16;
  uint8_t *st;              /* normalize state: 0 new, 1 in progress, 2 done, 3 no key */
  uint8_t (*key)[20];
  char *err; size_t errcap;
};
static int fail(struct hbc *h, const char *fmt, ...){
  va_list ap; va_start(ap, fmt); vsnprintf(h->err, h->errcap, fmt, ap); va_end(ap);
  return -1;
}
static int in_range(const struct hbc *h, uint64_t off, uint64_t n){ return off <= h->len && n <= h->len - off; }

static int hbc_parse(struct hbc *h){
  const uint8_t *b = h->b;
  static const uint8_t MAGIC[8] = { 0xc6, 0x1f, 0xbc, 0x03, 0xc1, 0x03, 0x19, 0x1f };
  if (h->len < 128 + 20 || memcmp(b, MAGIC, 8)) return fail(h, "not Hermes bytecode");
  if (rd32(b + 8) != 89) return fail(h, "HBC version %u, expected 89", rd32(b + 8));
  h->fileLength = rd32(b + 32); h->globalCode = rd32(b + 36); h->nfn = rd32(b + 40);
  h->nkinds = rd32(b + 44); h->nident = rd32(b + 48); h->nstr = rd32(b + 52); h->nover = rd32(b + 56);
  h->storage = rd32(b + 60); h->debugoff = rd32(b + 104);
  if (h->fileLength != h->len) return fail(h, "file length %u != buffer %zu", h->fileLength, h->len);
  uint64_t n[S_N] = {
    (uint64_t)h->nfn * 16, (uint64_t)h->nkinds * 4, (uint64_t)h->nident * 4, (uint64_t)h->nstr * 4,
    (uint64_t)h->nover * 8, h->storage, rd32(b + 80), rd32(b + 84), rd32(b + 88),
    (uint64_t)rd32(b + 64) * 8, rd32(b + 68), (uint64_t)rd32(b + 72) * 8, rd32(b + 76),
    (uint64_t)rd32(b + 96) * 8, (uint64_t)rd32(b + 100) * 8 };
  uint64_t pos = 128;
  for (int i = 0; i < S_N; i++) {
    pos = (pos + 3) & ~3ull;
    if (!in_range(h, pos, n[i])) return fail(h, "section %d out of range", i);
    h->sect[i] = (uint32_t)pos; h->ssize[i] = (uint32_t)n[i]; pos += n[i];
  }
  h->send = (uint32_t)pos;
  if (h->globalCode >= h->nfn) return fail(h, "bad global code index");
  /* strings */
  h->soff = calloc(h->nstr ? h->nstr : 1, 4); h->slen = calloc(h->nstr ? h->nstr : 1, 4); h->sutf16 = calloc(h->nstr ? h->nstr : 1, 1);
  if (!h->soff || !h->slen || !h->sutf16) return fail(h, "out of memory");
  for (uint32_t i = 0; i < h->nstr; i++) {
    uint32_t w = rd32(b + h->sect[S_TAB] + 4 * i), off = (w >> 1) & 0x7fffff, len = w >> 24;
    if (len == 255) {
      if (off >= h->nover) return fail(h, "string %u: bad overflow entry", i);
      uint32_t oe = h->sect[S_OVER] + 8 * off; off = rd32(b + oe); len = rd32(b + oe + 4);
    }
    uint64_t bytes = (w & 1) ? (uint64_t)len * 2 : len;
    if ((uint64_t)off + bytes > h->storage) return fail(h, "string %u out of range", i);
    h->soff[i] = h->sect[S_STORE] + off; h->slen[i] = len; h->sutf16[i] = w & 1;
  }
  /* function headers */
  h->fn = calloc(h->nfn ? h->nfn : 1, sizeof *h->fn);
  if (!h->fn) return fail(h, "out of memory");
  for (uint32_t i = 0; i < h->nfn; i++) {
    const uint8_t *p = b + h->sect[S_FH] + 16 * i;
    uint32_t w0 = rd32(p), w1 = rd32(p + 4), w2 = rd32(p + 8), w3 = rd32(p + 12);
    uint8_t flags = w3 >> 24;
    struct hfn *f = &h->fn[i];
    if ((flags >> 5) & 1) {
      uint32_t L = ((w2 & 0x1ffffff) << 16) | (w0 & 0xffff);
      if (!in_range(h, L, 31)) return fail(h, "function %u: large header out of range", i);
      f->offset = rd32(b + L); f->params = rd32(b + L + 4); f->size = rd32(b + L + 8);
      f->info = rd32(b + L + 16); f->frame = rd32(b + L + 20); f->lhdr = L;
      flags = b[L + 30]; f->infobase = L + 31;
    } else {
      f->offset = w0 & 0x1ffffff; f->params = w0 >> 25; f->size = w1 & 0x7fff;
      f->info = w2 & 0x1ffffff; f->frame = w2 >> 25; f->infobase = f->info;
    }
    f->over = (w3 >> 29) & 1; f->flags = flags; f->exc = (flags >> 3) & 1;
    if (!in_range(h, f->offset, f->size)) return fail(h, "function %u: body out of range", i);
  }
  return 0;
}

static int str_is(const struct hbc *h, uint32_t sid, const char *t){
  size_t n = strlen(t);
  if (sid >= h->nstr || h->slen[sid] != n) return 0;
  const uint8_t *p = h->b + h->soff[sid];
  if (!h->sutf16[sid]) return !memcmp(p, t, n);
  for (size_t i = 0; i < n; i++) if (p[2*i] != (uint8_t)t[i] || p[2*i+1]) return 0;
  return 1;
}

/* ---- disassembly -------------------------------------------------------------- */
struct insn { uint32_t ip; uint8_t op; int64_t a[6]; int32_t target, deftarget; uint32_t ntab; int32_t *tab; };
struct fins { struct insn *x; uint32_t n; int bad; };
static void fins_free(struct fins *d){
  if (!d->x) return;
  for (uint32_t i = 0; i < d->n; i++) free(d->x[i].tab);
  free(d->x); d->x = 0; d->n = 0;
}
static int32_t k_of(const struct fins *d, int64_t ip){   /* instruction index at ip, or -1 */
  uint32_t lo = 0, hi = d->n;
  while (lo < hi) { uint32_t m = (lo + hi) / 2; if (d->x[m].ip < ip) lo = m + 1; else hi = m; }
  return lo < d->n && d->x[lo].ip == ip ? (int32_t)lo : -1;
}
/* Decode function `fi`. d->bad is set when tools/hbc.js would report decode errors
 * (such a function gets no normalized key). Returns -1 only when out of memory. */
static int disasm(const struct hbc *h, uint32_t fi, struct fins *d){
  const struct hfn *f = &h->fn[fi];
  const uint8_t *b = h->b;
  uint64_t end = (uint64_t)f->offset + f->size, p = f->offset, data = end;
  uint32_t cap = 64;
  d->x = malloc(cap * sizeof *d->x); d->n = 0; d->bad = 0;
  if (!d->x) return -1;
  while (p < data) {
    uint8_t code = b[p];
    if (code >= HP_NOPS) { d->bad = 1; break; }
    const struct hp_op *op = &HP_OPS[code];
    if (p + op->size > end) { d->bad = 1; break; }
    if (d->n == cap) {
      struct insn *nx = realloc(d->x, (cap *= 2) * sizeof *d->x);
      if (!nx) return -1;
      d->x = nx;
    }
    struct insn *x = &d->x[d->n++];
    memset(x, 0, sizeof *x);
    x->ip = (uint32_t)(p - f->offset); x->op = code;
    uint64_t q = p + 1;
    for (int a = 0; a < op->nargs; a++) {
      int64_t v = 0;
      switch (op->args[a]) {
        case HA_REG8: case HA_UINT8: v = b[q]; q += 1; break;
        case HA_ADDR8: v = (int8_t)b[q]; q += 1; break;
        case HA_UINT16: v = b[q] | b[q+1] << 8; q += 2; break;
        case HA_REG32: case HA_UINT32: v = rd32(b + q); q += 4; break;
        case HA_ADDR32: case HA_IMM32: v = (int32_t)rd32(b + q); q += 4; break;
        case HA_DOUBLE: v = (int64_t)rd64(b + q); q += 8; break;
      }
      x->a[a] = v;
    }
    if (op->jump) x->target = (int32_t)(x->ip + x->a[0]);
    if (code == OP_SwitchImm) {
      uint64_t tbl = (p + (uint64_t)x->a[1] + 3) & ~3ull;
      int64_t n = x->a[4] - x->a[3] + 1;
      x->deftarget = (int32_t)(x->ip + x->a[2]);
      if (n < 0 || n > 0x100000 || !in_range(h, tbl, (uint64_t)n * 4)) { d->bad = 1; d->n--; break; }
      x->ntab = (uint32_t)n;
      x->tab = malloc((n ? n : 1) * sizeof *x->tab);
      if (!x->tab) return -1;
      for (int64_t k = 0; k < n; k++) x->tab[k] = (int32_t)(x->ip + (int32_t)rd32(b + tbl + 4 * k));
      if (tbl < data) data = tbl;
    }
    p = q;
  }
  if (p != data) d->bad = 1;
  for (uint32_t i = 0; i < d->n && !d->bad; i++) {
    const struct insn *x = &d->x[i];
    if (HP_OPS[x->op].jump && k_of(d, x->target) < 0) d->bad = 1;
    if (x->tab) {
      if (k_of(d, x->deftarget) < 0) d->bad = 1;
      for (uint32_t k = 0; k < x->ntab; k++) if (k_of(d, x->tab[k]) < 0) d->bad = 1;
    }
  }
  if (f->exc && !d->bad) {
    uint64_t ip = ((uint64_t)f->infobase + 3) & ~3ull;
    if (!in_range(h, ip, 4)) { d->bad = 1; return 0; }
    uint32_t n = rd32(b + ip);
    if (!in_range(h, ip + 4, (uint64_t)n * 12)) { d->bad = 1; return 0; }
    for (uint32_t k = 0; k < n; k++)
      if (k_of(d, rd32(b + ip + 4 + 12 * k)) < 0 || k_of(d, rd32(b + ip + 12 + 12 * k)) < 0) d->bad = 1;
  }
  return 0;
}

/* ---- normalized key (fid_match.js normalize) ------------------------------------ */
/* JSON.stringify(string), UTF-8 encoded, into the hash. */
static void sha1_json(struct sha1 *s, const struct hbc *h, uint32_t sid){
  const uint8_t *p = h->b + h->soff[sid];
  uint32_t n = h->slen[sid];
  char o[16];
  sha1_add(s, "\"", 1);
  for (uint32_t i = 0; i < n; i++) {
    uint32_t c = h->sutf16[sid] ? (uint32_t)(p[2*i] | p[2*i+1] << 8) : p[i];
    if (h->sutf16[sid] && c >= 0xD800 && c <= 0xDBFF && i + 1 < n) {
      uint32_t c2 = p[2*i+2] | p[2*i+3] << 8;
      if (c2 >= 0xDC00 && c2 <= 0xDFFF) {
        uint32_t cp = 0x10000 + ((c - 0xD800) << 10) + (c2 - 0xDC00);
        o[0] = 0xF0 | cp >> 18; o[1] = 0x80 | ((cp >> 12) & 63); o[2] = 0x80 | ((cp >> 6) & 63); o[3] = 0x80 | (cp & 63);
        sha1_add(s, o, 4); i++; continue;
      }
    }
    int m;
    if (c == '"') m = snprintf(o, sizeof o, "\\\"");
    else if (c == '\\') m = snprintf(o, sizeof o, "\\\\");
    else if (c == '\b') m = snprintf(o, sizeof o, "\\b");
    else if (c == '\f') m = snprintf(o, sizeof o, "\\f");
    else if (c == '\n') m = snprintf(o, sizeof o, "\\n");
    else if (c == '\r') m = snprintf(o, sizeof o, "\\r");
    else if (c == '\t') m = snprintf(o, sizeof o, "\\t");
    else if (c < 0x20 || (c >= 0xD800 && c <= 0xDFFF)) m = snprintf(o, sizeof o, "\\u%04x", c);
    else if (c < 0x80) { o[0] = (char)c; m = 1; }
    else if (c < 0x800) { o[0] = 0xC0 | c >> 6; o[1] = 0x80 | (c & 63); m = 2; }
    else { o[0] = 0xE0 | c >> 12; o[1] = 0x80 | ((c >> 6) & 63); o[2] = 0x80 | (c & 63); m = 3; }
    sha1_add(s, o, (size_t)m);
  }
  sha1_add(s, "\"", 1);
}
static int is_base(uint8_t op, const char *base){ return !strcmp(HP_OPS[op].base, base); }
static int cache_arg(uint8_t op){   /* inline-cache slot operand, or -1 */
  const char *b = HP_OPS[op].base;
  return (!strcmp(b, "GetById") || !strcmp(b, "TryGetById") || !strcmp(b, "PutById") || !strcmp(b, "TryPutById")) ? 2 : -1;
}
static int with_buffer(uint8_t op){
  const char *b = HP_OPS[op].base; size_t n = strlen(b);
  return n >= 10 && !strcmp(b + n - 10, "WithBuffer");
}
static const char HEX[] = "0123456789abcdef";
enum { NK_INPROGRESS = 1, NK_DONE = 2, NK_NULL = 3 };
static int normalize(struct hbc *h, uint32_t fid, int depth){
  if (h->st[fid]) return h->st[fid];
  if (depth > 4000) return NK_NULL;       /* never seen; keeps the stack bounded */
  h->st[fid] = NK_INPROGRESS;
  struct fins d;
  if (disasm(h, fid, &d)) { fins_free(&d); h->st[fid] = NK_NULL; return -1; }
  if (d.bad) { fins_free(&d); return h->st[fid] = NK_NULL; }
  struct sha1 s; sha1_init(&s);
  char t[64];
  for (uint32_t k = 0; k < d.n; k++) {
    const struct insn *x = &d.x[k];
    const struct hp_op *op = &HP_OPS[x->op];
    if (k) sha1_add(&s, "\n", 1);
    sha1_str(&s, op->base);
    for (int a = 0; a < op->nargs; a++) {
      int ty = op->args[a];
      sha1_add(&s, " ", 1);
      if (op->strmask >> a & 1) {
        if ((uint64_t)x->a[a] >= h->nstr) sha1_str(&s, "\"?\"");   /* hbc.js: undefined -> no quotes; never in a valid hub */
        else sha1_json(&s, h, (uint32_t)x->a[a]);
      } else if (op->fnmask >> a & 1) {
        uint64_t c = (uint64_t)x->a[a];
        int r = c < h->nfn ? normalize(h, (uint32_t)c, depth + 1) : NK_NULL;
        if (r < 0) { fins_free(&d); return -1; }
        if (r == NK_DONE) {
          memcpy(t, "F:", 2);
          for (int i = 0; i < 8; i++) { t[2 + 2*i] = HEX[h->key[c][i] >> 4]; t[3 + 2*i] = HEX[h->key[c][i] & 15]; }
          t[18] = 0; sha1_str(&s, t);
        } else sha1_str(&s, r == NK_NULL ? "F!" : "F?");
      } else if (ty == HA_REG8 || ty == HA_REG32) {
        snprintf(t, sizeof t, "r%llu", (unsigned long long)(uint64_t)x->a[a]); sha1_str(&s, t);
      } else if (ty == HA_ADDR8 || ty == HA_ADDR32) {
        snprintf(t, sizeof t, "@%d", (int)(k_of(&d, x->ip + x->a[a]) - (int32_t)k)); sha1_str(&s, t);
      } else if (cache_arg(x->op) == a || with_buffer(x->op)) sha1_add(&s, "_", 1);
      else sha1_add(&s, "#", 1);
    }
    if (x->tab) {
      sha1_str(&s, " tbl:");
      for (uint32_t i = 0; i < x->ntab; i++) {
        snprintf(t, sizeof t, i ? ",%d" : "%d", (int)(k_of(&d, x->tab[i]) - (int32_t)k)); sha1_str(&s, t);
      }
    }
  }
  sha1_end(&s, h->key[fid]);
  fins_free(&d);
  return h->st[fid] = NK_DONE;
}

/* ---- register liveness (fid_match.js regUse / deadAt) --------------------------- */
static int no_dst(uint8_t op){
  static const char *const P[] = { "Put", "TryPut", "Store", "Ret", "Throw", "J", "Switch", "Debugger", "Unreachable", "DelBy",
    "AsyncBreakCheck", "Profile", "CompleteGenerator", "SaveGenerator", "StartGenerator", "ResumeGenerator" };
  const char *b = HP_OPS[op].base;
  for (size_t i = 0; i < sizeof P / sizeof *P; i++) if (!strncmp(b, P[i], strlen(P[i]))) return 1;
  return 0;
}
static int is_reg(const struct hp_op *op, int a){ return op->args[a] == HA_REG8 || op->args[a] == HA_REG32; }
static int reads(const struct insn *x, int64_t r){
  const struct hp_op *op = &HP_OPS[x->op];
  int all = op->jump || no_dst(x->op);
  for (int a = all ? 0 : 1; a < op->nargs; a++) if (is_reg(op, a) && x->a[a] == r) return 1;
  return 0;
}
static int writes(const struct insn *x, int64_t r){
  const struct hp_op *op = &HP_OPS[x->op];
  if (op->jump || no_dst(x->op)) return 0;
  return op->nargs > 0 && is_reg(op, 0) && x->a[0] == r;
}
/* 1 when `r` is written before any read on every path from instruction k. */
static int dead_at(const struct fins *d, uint32_t k, int64_t r){
  uint8_t *seen = calloc(d->n ? d->n : 1, 1);
  uint32_t *stack = malloc((d->n * 2 + 8) * sizeof *stack), sp = 0, cap = d->n * 2 + 8;
  int dead = 1;
  if (!seen || !stack) { free(seen); free(stack); return 0; }
  stack[sp++] = k;
  while (sp && dead) {
    for (uint32_t i = stack[--sp]; i < d->n; i++) {
      if (seen[i]) break;
      seen[i] = 1;
      const struct insn *x = &d->x[i];
      if (reads(x, r)) { dead = 0; break; }
      if (writes(x, r)) break;
      if (x->op == OP_Ret || x->op == OP_Throw) break;
      if (HP_OPS[x->op].jump) { if (sp < cap) stack[sp++] = (uint32_t)k_of(d, x->target); }
      if (x->tab) {
        if (sp < cap) stack[sp++] = (uint32_t)k_of(d, x->deftarget);
        for (uint32_t t = 0; t < x->ntab; t++) if (sp < cap) stack[sp++] = (uint32_t)k_of(d, x->tab[t]);
      }
      if (x->op == OP_Jmp || x->op == OP_JmpLong || x->tab) break;
    }
  }
  if (sp >= cap) dead = 0;
  free(seen); free(stack);
  return dead;
}

/* ---- patch parameters (fid_match.js deriveParams, exact match) ------------------ */
struct params {
  int32_t inj_at[2];          /* global: injection ip per HP_TARGETS inj (-1: before Ret) */
  uint32_t at, slot;          /* sizeStep */
  uint32_t envdepth, envslot; /* __whScrollTo */
};
static int derive(struct hbc *h, const struct hp_target *t, uint32_t fid, struct params *p){
  const struct hfn *f = &h->fn[fid];
  struct fins d;
  if (disasm(h, fid, &d) || d.bad || (int32_t)d.n != t->ninsn) { fins_free(&d); return fail(h, "%s F%u: does not decode like the reference", t->name, fid); }
  int rc = -1;
  memset(p, 0, sizeof *p);
  if (t->hook == HP_LOCK) {
    if (f->frame < 2) fail(h, "%s F%u: frameSize < 2", t->name, fid);
    else if (f->exc) fail(h, "%s F%u: has exception handlers", t->name, fid);
    else if (!dead_at(&d, 0, 0) || !dead_at(&d, 0, 1)) fail(h, "%s F%u: r0/r1 live at entry", t->name, fid);
    else rc = 0;
  } else if (t->hook == HP_GLOBAL) {
    int jumps = 0;
    for (uint32_t i = 0; i < d.n; i++) if (HP_OPS[d.x[i].op].name[0] == 'J' || !strncmp(HP_OPS[d.x[i].op].name, "Switch", 6)) jumps = 1;
    if (d.n < 2 || d.x[d.n - 1].op != OP_Ret) fail(h, "%s F%u: not Ret-terminated", t->name, fid);
    else if (jumps) fail(h, "%s F%u: has jumps", t->name, fid);
    else if (f->frame <= 14) fail(h, "%s F%u: frameSize <= 14", t->name, fid);
    else {
      rc = 0;
      for (int i = 0; i < t->ninj && !rc; i++) {
        const struct hp_inj *it = &t->inj[i];
        if (it->at_k < 0) {
          const struct insn *prev = &d.x[d.n - 2];
          if (strncmp(HP_OPS[prev->op].name, "PutById", 7) || prev->a[1] != it->valreg) rc = fail(h, "%s F%u: r%u is not the stored default", t->name, fid, it->valreg);
          p->inj_at[i] = -1;
        } else if ((uint32_t)it->at_k >= d.n) rc = fail(h, "%s F%u: anchor out of range", t->name, fid);
        else p->inj_at[i] = (int32_t)d.x[it->at_k].ip;
      }
    }
  } else if (t->hook == HP_SIZESTEP) {
    uint32_t k = (uint32_t)t->at_k;
    if (t->at_k < 1 || k >= d.n) fail(h, "%s F%u: anchor out of range", t->name, fid);
    else if (!is_base(d.x[k-1].op, "Call3") || d.x[k-1].a[0] != t->res) fail(h, "%s F%u: no Call3 r%u before the anchor", t->name, fid, t->res);
    else if (!is_base(d.x[k].op, "LoadFromEnvironment") || d.x[k].a[1] != t->env) fail(h, "%s F%u: anchor is not LoadFromEnvironment from r%u", t->name, fid, t->env);
    else if (d.x[k].a[2] > 255) fail(h, "%s F%u: environment slot %lld does not fit", t->name, fid, (long long)d.x[k].a[2]);
    else {
      uint8_t mx = 0;
      for (int i = 0; i < 4; i++) if (t->s[i] > mx) mx = t->s[i];
      if (f->frame <= mx) { fail(h, "%s F%u: frame too small for scratch", t->name, fid); goto out; }
      for (int i = 0; i < 4; i++) {
        int dup = 0;
        for (int j = 0; j < i; j++) if (t->s[j] == t->s[i]) dup = 1;
        if (dup) continue;
        if (t->s[i] == t->res || t->s[i] == t->env) { fail(h, "%s F%u: scratch collides", t->name, fid); goto out; }
        if (!dead_at(&d, k, t->s[i])) { fail(h, "%s F%u: scratch r%u live", t->name, fid, t->s[i]); goto out; }
      }
      p->at = d.x[k].ip; p->slot = (uint32_t)d.x[k].a[2];
      rc = 0;
    }
  } else if (t->hook == HP_PREFIX) {
    if (f->exc) fail(h, "%s F%u: has exception handlers", t->name, fid);
    else if (t->frame && f->frame < t->frame) fail(h, "%s F%u: frameSize %u < %u", t->name, fid, f->frame, t->frame);
    else if (f->params < 1u + t->params) fail(h, "%s F%u: paramCount %u too small", t->name, fid, f->params);
    else if (!strcmp(t->name, "__whScrollTo")) {
      const struct insn *i0 = &d.x[0], *ge = &d.x[1], *lf = &d.x[2];
      if (d.n < 3 || i0->op != OP_LoadParam || i0->a[0] != 3 || i0->a[1] != 1) fail(h, "%s F%u: first insn is not LoadParam r3, 1", t->name, fid);
      else if (ge->op != OP_GetEnvironment || !is_base(lf->op, "LoadFromEnvironment") || lf->a[1] != ge->a[0]) fail(h, "%s F%u: scroll ref load not at ip 3", t->name, fid);
      else if (ge->a[1] > 255 || lf->a[2] > 255) fail(h, "%s F%u: environment operands do not fit", t->name, fid);
      else { p->envdepth = (uint32_t)ge->a[1]; p->envslot = (uint32_t)lf->a[2]; rc = 0; }
    } else rc = 0;
  }
out:
  fins_free(&d);
  return rc;
}

/* ---- hub modules (fid_match.js moduleTable + anchors) ---------------------------- */
#define MAXU 128
struct anchors { const char *text[MAXU]; int n; uint16_t idx[HP_NMODULES][10]; };
static void tree_mark(const struct hbc *h, uint32_t fid, const uint8_t *anchor_of, uint32_t *stamp, uint32_t gen,
                      uint64_t mask[2], int depth){
  if (fid >= h->nfn || stamp[fid] == gen || depth > 4000) return;
  stamp[fid] = gen;
  struct fins d;
  if (disasm(h, fid, &d)) { fins_free(&d); return; }
  for (uint32_t i = 0; i < d.n; i++) {
    const struct hp_op *op = &HP_OPS[d.x[i].op];
    for (int a = 0; a < op->nargs; a++) {
      uint64_t v = (uint64_t)d.x[i].a[a];
      if (op->strmask >> a & 1) { if (v < h->nstr && anchor_of[v]) { int u = anchor_of[v] - 1; mask[u >> 6] |= 1ull << (u & 63); } }
      else if (op->fnmask >> a & 1) tree_mark(h, (uint32_t)v, anchor_of, stamp, gen, mask, depth + 1);
    }
  }
  fins_free(&d);
}
static int find_modules(struct hbc *h, int32_t ids[HP_NMODULES]){
  struct anchors A; memset(&A, 0, sizeof A);
  for (int m = 0; m < HP_NMODULES; m++)
    for (int a = 0; HP_MODULES[m].need[a]; a++) {
      int u = 0;
      while (u < A.n && strcmp(A.text[u], HP_MODULES[m].need[a])) u++;
      if (u == A.n) { if (A.n == MAXU) return fail(h, "too many anchors"); A.text[A.n++] = HP_MODULES[m].need[a]; }
      A.idx[m][a] = (uint16_t)u;
    }
  uint8_t *anchor_of = calloc(h->nstr ? h->nstr : 1, 1);
  uint32_t *stamp = calloc(h->nfn, 4);
  if (!anchor_of || !stamp) { free(anchor_of); free(stamp); return fail(h, "out of memory"); }
  for (uint32_t s = 0; s < h->nstr; s++)
    for (int u = 0; u < A.n; u++) if (str_is(h, s, A.text[u])) { anchor_of[s] = (uint8_t)(u + 1); break; }
  /* module id -> factory fid: `CreateClosure r, F` then `PutOwnByIndex arr, r, <id>` */
  struct fins g;
  if (disasm(h, h->globalCode, &g) || g.bad) { fins_free(&g); free(anchor_of); free(stamp); return fail(h, "global code does not decode"); }
  uint32_t nid = 0;
  for (uint32_t i = 0; i < g.n; i++) if (is_base(g.x[i].op, "PutOwnByIndex") && (uint64_t)g.x[i].a[2] + 1 > nid) nid = (uint32_t)g.x[i].a[2] + 1;
  int64_t *byid = malloc((nid ? nid : 1) * sizeof *byid);
  int64_t lastc[256];
  for (int r = 0; r < 256; r++) lastc[r] = -1;
  if (!byid) { fins_free(&g); free(anchor_of); free(stamp); return fail(h, "out of memory"); }
  for (uint32_t i = 0; i < nid; i++) byid[i] = -1;
  for (uint32_t i = 0; i < g.n; i++) {
    const struct insn *x = &g.x[i];
    if (is_base(x->op, "CreateClosure")) { if (x->a[0] < 256) lastc[x->a[0]] = x->a[2]; }
    else if (is_base(x->op, "PutOwnByIndex") && x->a[1] < 256 && lastc[x->a[1]] >= 0) byid[x->a[2]] = lastc[x->a[1]];
  }
  fins_free(&g);
  for (int m = 0; m < HP_NMODULES; m++) ids[m] = -1;
  int hits[HP_NMODULES] = { 0 };
  uint32_t gen = 0;
  for (uint32_t id = 0; id < nid; id++) {
    if (byid[id] < 0) continue;
    uint64_t mask[2] = { 0, 0 };
    tree_mark(h, (uint32_t)byid[id], anchor_of, stamp, ++gen, mask, 0);
    if (!mask[0] && !mask[1]) continue;
    for (int m = 0; m < HP_NMODULES; m++) {
      int all = 1;
      for (int a = 0; HP_MODULES[m].need[a] && all; a++) { int u = A.idx[m][a]; all = (mask[u >> 6] >> (u & 63)) & 1; }
      if (all) { hits[m]++; ids[m] = (int32_t)id; }
    }
  }
  free(byid); free(anchor_of); free(stamp);
  for (int m = 0; m < HP_NMODULES; m++) {
    if (hits[m] == 1) continue;
    ids[m] = -1;
    if (!HP_MODULES[m].optional) return fail(h, "module %s: %d modules have its anchors", HP_MODULES[m].name, hits[m]);
  }
  return 0;
}

/* ---- bridge (build_bridge_hbc.js + hbc_rebuild.js) ------------------------------- */
static const char *const ADDS[] = { "__whWidgetMap", "__wh_lock", "__whRequire", "__whSizeUp", "__whSizeDown", "__whLayoutResize", "__whFind", "__whScrollTo" };
#define NADDS 8
struct buf { uint8_t *p; size_t n, cap; };
static int put(struct buf *b, const void *v, size_t n){
  if (b->n + n > b->cap) {
    size_t c = b->cap ? b->cap : 256;
    while (c < b->n + n) c *= 2;
    uint8_t *np = realloc(b->p, c);
    if (!np) return -1;
    b->p = np; b->cap = c;
  }
  memcpy(b->p + b->n, v, n); b->n += n;
  return 0;
}
static uint32_t sid_of(const struct hbc *h, const char *name){
  for (int i = 0; i < NADDS; i++) if (!strcmp(ADDS[i], name)) return h->nstr + (uint32_t)i;
  return 0;
}
/* Insert `inj` at ip `at`, growing every jump that crosses it (insertWithJumps). */
static int insert_with_jumps(struct hbc *h, uint32_t fid, uint32_t at, const uint8_t *inj, size_t ilen, struct buf *out){
  const struct hfn *f = &h->fn[fid];
  struct fins d;
  if (disasm(h, fid, &d) || d.bad) { fins_free(&d); return fail(h, "F%u does not decode", fid); }
  if (f->exc) { fins_free(&d); return fail(h, "F%u has exception handlers", fid); }
  if (k_of(&d, at) < 0) { fins_free(&d); return fail(h, "F%u offset %u not an instruction boundary", fid, at); }
  uint8_t *body = malloc(f->size ? f->size : 1);
  if (!body) { fins_free(&d); return fail(h, "out of memory"); }
  memcpy(body, h->b + f->offset, f->size);
  for (uint32_t i = 0; i < d.n; i++) {
    const struct insn *x = &d.x[i];
    const struct hp_op *op = &HP_OPS[x->op];
    if (!op->jump) continue;
    int64_t off = x->a[0], tgt = x->ip + off, n = off;
    if (x->ip < at && tgt >= at) n = off + (int64_t)ilen;
    else if (x->ip >= at && tgt < at) n = off - (int64_t)ilen;
    if (n == off) continue;
    if (op->args[0] == HA_ADDR8) {
      if (n < -128 || n > 127) { free(body); fins_free(&d); return fail(h, "F%u jump at %u no longer fits Addr8", fid, x->ip); }
      body[x->ip + 1] = (uint8_t)(int8_t)n;
    } else wr32(body + x->ip + 1, (uint32_t)(int32_t)n);
  }
  int rc = put(out, body, at) || put(out, inj, ilen) || put(out, body + at, f->size - at) ? fail(h, "out of memory") : 0;
  free(body); fins_free(&d);
  return rc;
}
static int str_op(uint8_t *p, uint8_t reg, uint32_t sid){ p[0] = 0x71; p[1] = reg; p[2] = sid & 0xff; p[3] = (sid >> 8) & 0xff; return 4; }
static int body_of(const struct hbc *h, uint32_t fid, struct buf *out){ return put(out, h->b + h->fn[fid].offset, h->fn[fid].size); }

static int patch_body(struct hbc *h, const struct hp_target *t, uint32_t fid, const struct params *p, struct buf *out){
  const struct hfn *f = &h->fn[fid];
  uint8_t pre[64]; int n = 0;
  uint32_t sid = sid_of(h, t->hook == HP_LOCK ? "__wh_lock" : t->name);
  if (t->hook == HP_LOCK) {
    pre[n++] = 0x30; pre[n++] = 0x00;
    n += str_op(pre + n, 0x01, sid);
    const uint8_t r[] = { 0x47, 0x00, 0x00, 0x01, 0x90, 0x07, 0x00, 0x76, 0x00, 0x5a, 0x00 };
    memcpy(pre + n, r, sizeof r); n += sizeof r;
    return put(out, pre, (size_t)n) || body_of(h, fid, out) ? fail(h, "out of memory") : 0;
  }
  if (t->hook == HP_GLOBAL) {
    struct fins d;
    if (disasm(h, fid, &d) || d.bad) { fins_free(&d); return fail(h, "F%u does not decode", fid); }
    uint32_t lastsize = HP_OPS[d.x[d.n - 1].op].size;
    struct { uint32_t cut; uint8_t inj[10]; } it[2];
    for (int i = 0; i < t->ninj; i++) {
      uint32_t s = sid_of(h, t->inj[i].name);
      const uint8_t inj[10] = { 0x30, 0x0d, 0x71, 0x0e, s & 0xff, (s >> 8) & 0xff, 0x48, 0x0d, 0x0e, t->inj[i].valreg };
      memcpy(it[i].inj, inj, 10);
      it[i].cut = p->inj_at[i] < 0 ? f->size - lastsize : (uint32_t)p->inj_at[i];
      if (p->inj_at[i] >= 0 && k_of(&d, p->inj_at[i]) < 0) { fins_free(&d); return fail(h, "F%u offset %d not an instruction boundary", fid, p->inj_at[i]); }
    }
    fins_free(&d);
    /* insert at the highest cut first (stable for equal cuts, like Array.sort) */
    int order[2] = { 0, 1 };
    if (t->ninj == 2 && it[1].cut > it[0].cut) { order[0] = 1; order[1] = 0; }
    struct buf cur = { 0 };
    if (body_of(h, fid, &cur)) return fail(h, "out of memory");
    for (int j = 0; j < t->ninj; j++) {
      const typeof(it[0]) *x = &it[order[j]];
      struct buf nb = { 0 };
      if (put(&nb, cur.p, x->cut) || put(&nb, x->inj, 10) || put(&nb, cur.p + x->cut, cur.n - x->cut)) { free(cur.p); free(nb.p); return fail(h, "out of memory"); }
      free(cur.p); cur = nb;
    }
    int rc = put(out, cur.p, cur.n) ? fail(h, "out of memory") : 0;
    free(cur.p);
    return rc;
  }
  if (t->hook == HP_SIZESTEP) {
    uint8_t g = t->s[0], k = t->s[1], fn = t->s[2], tg = t->s[3];
    const uint8_t tail[12] = { 0x2e, tg, t->env, (uint8_t)p->slot, 0x74, g, 0x52, t->res, fn, g, tg, t->res };
    const uint8_t head[13] = { 0x30, g, 0x71, k, sid & 0xff, (sid >> 8) & 0xff, 0x47, fn, g, k, 0x90, 3 + sizeof tail, fn };
    uint8_t inj[25];
    memcpy(inj, head, 13); memcpy(inj + 13, tail, 12);
    return insert_with_jumps(h, fid, p->at, inj, sizeof inj, out);
  }
  /* prefix */
  pre[n++] = 0x30; pre[n++] = 0x00;
  n += str_op(pre + n, 0x01, sid);
  pre[n++] = 0x47; pre[n++] = 0x02; pre[n++] = 0x00; pre[n++] = 0x01;
  if (!strcmp(t->name, "__whScrollTo")) {
    const uint8_t b0[3] = { 0x6a, 0x03, 0x01 };
    if (memcmp(h->b + f->offset, b0, 3)) return fail(h, "F%u does not start with LoadParam r3,1", fid);
    const uint8_t r[] = { 0x90, 0x17, 0x02, 0x6a, 0x03, 0x01, 0x29, 0x04, (uint8_t)p->envdepth, 0x2e, 0x04, 0x04, (uint8_t)p->envslot,
                          0x74, 0x00, 0x52, 0x03, 0x02, 0x00, 0x03, 0x04, 0x8c, 0x05 };
    memcpy(pre + n, r, sizeof r); n += sizeof r;
  } else if (!strcmp(t->name, "__whLayoutResize")) {
    const uint8_t r[] = { 0x90, 0x1c, 0x02, 0x6a, 0x03, 0x01, 0x6a, 0x04, 0x02, 0x6a, 0x05, 0x03, 0x74, 0x00,
                          0x53, 0x01, 0x02, 0x00, 0x03, 0x04, 0x05, 0x90, 0x07, 0x01, 0x74, 0x00, 0x5a, 0x00 };
    memcpy(pre + n, r, sizeof r); n += sizeof r;
  } else if (!strcmp(t->name, "__whFind")) {
    const uint8_t r[] = { 0x90, 0x16, 0x02, 0x6a, 0x03, 0x01, 0x6a, 0x04, 0x02, 0x74, 0x00,
                          0x52, 0x01, 0x02, 0x00, 0x03, 0x04, 0x90, 0x05, 0x01, 0x5a, 0x01 };
    memcpy(pre + n, r, sizeof r); n += sizeof r;
  } else return fail(h, "%s: no prefix builder", t->name);
  if (f->exc) return fail(h, "F%u has exception handlers", fid);
  return put(out, pre, (size_t)n) || body_of(h, fid, out) ? fail(h, "out of memory") : 0;
}

struct fpatch { uint32_t fid; struct buf body; };
/* hbc_rebuild.js: append ADDS strings and the patched bodies, fix every offset. */
static int rebuild(struct hbc *h, const struct fpatch *fp, int nfp, struct buf *out){
  const uint8_t *b = h->b;
  uint32_t oldSEnd = h->send;
  if (h->fileLength < oldSEnd + 20) return fail(h, "no room for the tail");
  size_t tlen = h->fileLength - 20 - oldSEnd;
  uint8_t *tail = malloc(tlen ? tlen : 1);
  if (!tail) return fail(h, "out of memory");
  memcpy(tail, b + oldSEnd, tlen);
  struct buf kinds = { 0 }, table = { 0 }, store = { 0 };
  int rc = -1;
  if (put(&kinds, b + h->sect[S_KINDS], h->ssize[S_KINDS]) || put(&table, b + h->sect[S_TAB], h->ssize[S_TAB])
      || put(&store, b + h->sect[S_STORE], h->ssize[S_STORE])) { fail(h, "out of memory"); goto done; }
  uint32_t nstore = h->storage;
  for (int i = 0; i < NADDS; i++) {
    uint32_t len = (uint32_t)strlen(ADDS[i]), off = nstore;
    if (off >= (1u << 23)) { fail(h, "string storage too large"); goto done; }
    uint8_t e[4]; wr32(e, (off << 1) | (len << 24));
    if (put(&table, e, 4) || put(&store, ADDS[i], len)) { fail(h, "out of memory"); goto done; }
    nstore += len;
  }
  uint8_t run[4]; wr32(run, NADDS & 0x7fffffff);
  if (put(&kinds, run, 4)) { fail(h, "out of memory"); goto done; }
  if (h->nstr + NADDS > 0x10000) { fail(h, "too many strings for LoadConstString"); goto done; }
  const uint8_t *secp[S_N]; size_t secn[S_N];
  for (int i = 0; i < S_N; i++) { secp[i] = b + h->sect[i]; secn[i] = h->ssize[i]; }
  secp[S_KINDS] = kinds.p; secn[S_KINDS] = kinds.n;
  secp[S_TAB] = table.p; secn[S_TAB] = table.n;
  secp[S_STORE] = store.p; secn[S_STORE] = store.n;
  uint32_t at[S_N], pos = 128;
  for (int i = 0; i < S_N; i++) { pos = al4(pos); at[i] = pos; pos += (uint32_t)secn[i]; }
  uint32_t newSEnd = al4(pos), shift = newSEnd - oldSEnd;
  if (shift % 4) { fail(h, "shift not a multiple of 4"); goto done; }
  /* patched bodies go after the tail, in patch order */
  uint32_t noff[16], cur = newSEnd + (uint32_t)tlen;
  for (int i = 0; i < nfp; i++) { cur = al4(cur); noff[i] = cur; cur += (uint32_t)fp[i].body.n; }
  uint8_t *fh = malloc(h->ssize[S_FH] ? h->ssize[S_FH] : 1);
  if (!fh) { fail(h, "out of memory"); goto done; }
  memcpy(fh, b + h->sect[S_FH], h->ssize[S_FH]);
  secp[S_FH] = fh;
  for (uint32_t i = 0; i < h->nfn; i++) {
    const struct hfn *f = &h->fn[i];
    uint8_t *o = fh + 16 * i;
    uint32_t w0 = rd32(o), w1 = rd32(o + 4), w2 = rd32(o + 8);
    int pi = -1;
    for (int j = 0; j < nfp; j++) if (fp[j].fid == i) pi = j;
    if (pi >= 0) {
      if (f->over) { free(fh); fail(h, "F%u: patching an overflowed function", i); goto done; }
      if (fp[pi].body.n > 0x7fff) { free(fh); fail(h, "F%u: patched body too large", i); goto done; }
      w0 = (w0 & ~0x1ffffffu) | (noff[pi] & 0x1ffffff);
      w1 = (w1 & ~0x7fffu) | ((uint32_t)fp[pi].body.n & 0x7fff);
      w2 = (w2 & ~0x1ffffffu) | ((f->info + shift) & 0x1ffffff);
    } else if (f->over) {
      uint32_t nL = f->lhdr + shift;
      w0 = (w0 & 0xffff0000u) | (nL & 0xffff);
      w2 = (w2 & 0xfe000000u) | ((nL >> 16) & 0x1ffffff);
    } else {
      w0 = (w0 & ~0x1ffffffu) | ((f->offset + shift) & 0x1ffffff);
      w2 = (w2 & ~0x1ffffffu) | ((f->info + shift) & 0x1ffffff);
    }
    wr32(o, w0); wr32(o + 4, w1); wr32(o + 8, w2);
  }
  for (uint32_t i = 0; i < h->nfn; i++) if (h->fn[i].over) {
    uint64_t t = (uint64_t)h->fn[i].lhdr - oldSEnd;
    if (h->fn[i].lhdr < oldSEnd || t + 20 > tlen) { free(fh); fail(h, "F%u: large header outside the tail", i); goto done; }
    wr32(tail + t, rd32(tail + t) + shift);
    wr32(tail + t + 16, rd32(tail + t + 16) + shift);
  }
  /* assemble: header | sections | tail | patched bodies | footer */
  out->n = 0;
  uint8_t hdr[128];
  memcpy(hdr, b, 128);
  wr32(hdr + 44, h->nkinds + 1);
  wr32(hdr + 52, h->nstr + NADDS);
  wr32(hdr + 60, nstore);
  wr32(hdr + 104, h->debugoff + shift);
  if (put(out, hdr, 128)) { free(fh); fail(h, "out of memory"); goto done; }
  static const uint8_t zero[64];
  for (int i = 0; i < S_N; i++) {
    if (out->n < at[i] && put(out, zero, at[i] - out->n)) { free(fh); fail(h, "out of memory"); goto done; }
    if (put(out, secp[i], secn[i])) { free(fh); fail(h, "out of memory"); goto done; }
  }
  free(fh);
  if ((out->n < newSEnd && put(out, zero, newSEnd - out->n)) || put(out, tail, tlen)) { fail(h, "out of memory"); goto done; }
  for (int i = 0; i < nfp; i++) {
    if (out->n < noff[i] && put(out, zero, noff[i] - out->n)) { fail(h, "out of memory"); goto done; }
    if (put(out, fp[i].body.p, fp[i].body.n)) { fail(h, "out of memory"); goto done; }
  }
  if (put(out, zero, 20)) { fail(h, "out of memory"); goto done; }
  wr32(out->p + 32, (uint32_t)out->n);
  hp_sha1(out->p, out->n - 20, out->p + out->n - 20);
  rc = 0;
done:
  free(tail); free(kinds.p); free(table.p); free(store.p);
  return rc;
}

/* ---- delta (make_delta.js) ---------------------------------------------------------- */
#define K 16
#define REC 16
#define LOW25 0x1ffffffu
#define HIGH7 0xfe000000u
#define MAX_RUN 4095
enum { OP_COPY, OP_LIT, OP_HDR };
struct dop { uint8_t kind; uint32_t off, len, count, a, b; };   /* lit: off = start in dst */
struct ops { struct dop *v; size_t n, cap; };
static int push(struct ops *o, struct dop x){
  if (o->n == o->cap) {
    size_t c = o->cap ? o->cap * 2 : 256;
    struct dop *nv = realloc(o->v, c * sizeof *nv);
    if (!nv) return -1;
    o->v = nv; o->cap = c;
  }
  o->v[o->n++] = x;
  return 0;
}
static int literal(struct ops *o, uint32_t i, uint32_t len){
  if (o->n && o->v[o->n-1].kind == OP_LIT && o->v[o->n-1].off + o->v[o->n-1].len == i) { o->v[o->n-1].len += len; return 0; }
  struct dop x = { OP_LIT, i, len, 0, 0, 0 };
  return push(o, x);
}
/* First source offset of every 16-byte key at a multiple of 4 (open addressing). */
struct kidx { uint32_t *slot; size_t mask; const uint8_t *src; };
static uint64_t khash(const uint8_t *p){
  uint64_t a, b; memcpy(&a, p, 8); memcpy(&b, p + 8, 8);
  uint64_t x = a * 0x9E3779B97F4A7C15ull ^ (b + 0x632BE59BD9B4E019ull) * 0xC2B2AE3D27D4EB4Full;
  return x ^ (x >> 29);
}
static int kidx_build(struct kidx *ix, const uint8_t *src, size_t n){
  size_t want = 1;
  while (want < (n / 4 + 1) * 2) want <<= 1;
  ix->slot = malloc(want * 4); ix->mask = want - 1; ix->src = src;
  if (!ix->slot) return -1;
  memset(ix->slot, 0xff, want * 4);
  for (size_t i = 0; i + K <= n; i += 4) {
    size_t s = khash(src + i) & ix->mask;
    for (;;) {
      uint32_t v = ix->slot[s];
      if (v == 0xffffffffu) { ix->slot[s] = (uint32_t)i; break; }
      if (!memcmp(src + v, src + i, K)) break;          /* keep the first */
      s = (s + 1) & ix->mask;
    }
  }
  return 0;
}
static int64_t kidx_get(const struct kidx *ix, const uint8_t *key){
  for (size_t s = khash(key) & ix->mask;; s = (s + 1) & ix->mask) {
    uint32_t v = ix->slot[s];
    if (v == 0xffffffffu) return -1;
    if (!memcmp(ix->src + v, key, K)) return v;
  }
}
static int greedy(struct ops *o, const struct kidx *ix, const uint8_t *src, size_t sn, const uint8_t *dst, uint32_t from, uint32_t to){
  int64_t guess = -1;
  for (uint32_t i = from; i < to; ) {
    uint64_t best = 0; int64_t bs = -1;
    #define EXT(s, d) ({ uint64_t _n = 0; while ((s) + _n < sn && (d) + _n < to && src[(s) + _n] == dst[(d) + _n]) _n++; _n; })
    if (guess >= 0 && (uint64_t)guess < sn) { uint64_t n = EXT((uint64_t)guess, i); if (n >= 8) { best = n; bs = guess; } }
    if (best < 64 && i + K <= to) {
      for (uint32_t b = 0; b < 4 && best < 64; b++) {
        if (i < from + b) continue;
        int64_t s0 = kidx_get(ix, dst + i - b);
        if (s0 < 0) continue;
        uint64_t s = (uint64_t)s0 + b, n = EXT(s, i);
        if (n > best) { best = n; bs = (int64_t)s; }
      }
    }
    #undef EXT
    if (best >= 24) {
      struct dop x = { OP_COPY, (uint32_t)bs, (uint32_t)best, 0, 0, 0 };
      if (push(o, x)) return -1;
      i += (uint32_t)best; guess = bs + (int64_t)best;
    } else {
      if (literal(o, i, 1)) return -1;
      i++; if (guess >= 0) guess++;
    }
  }
  return 0;
}
static void shift_record(const uint8_t *src, uint8_t *out, uint32_t a, uint32_t b){
  uint32_t w0 = rd32(src), w2 = rd32(src + 8);
  wr32(out, (w0 & HIGH7) | ((w0 + a) & LOW25));
  wr32(out + 4, rd32(src + 4));
  wr32(out + 8, (w2 & HIGH7) | ((w2 + b) & LOW25));
  wr32(out + 12, rd32(src + 12));
}
static int make_delta(struct hbc *h, const uint8_t *src, size_t sn, const uint8_t *dst, size_t dn, struct hp_result *r){
  struct ops o = { 0 };
  struct kidx ix = { 0 };
  int rc = -1;
  uint8_t *blob = 0, *chk = 0;
  if (kidx_build(&ix, src, sn)) { fail(h, "out of memory"); goto done; }
  uint32_t n = rd32(src + 40), tstart = 128, tend = 128 + n * REC;
  if (n != rd32(dst + 40) || (uint64_t)tend > sn || (uint64_t)tend > dn) { fail(h, "function tables differ"); goto done; }
  if (greedy(&o, &ix, src, sn, dst, 0, tstart)) { fail(h, "out of memory"); goto done; }
  for (uint32_t off = tstart; off < tend; off += REC) {
    uint32_t s0 = rd32(src + off), d0 = rd32(dst + off), s2 = rd32(src + off + 8), d2 = rd32(dst + off + 8);
    int fits = (s0 & HIGH7) == (d0 & HIGH7) && (s2 & HIGH7) == (d2 & HIGH7)
            && rd32(src + off + 4) == rd32(dst + off + 4) && rd32(src + off + 12) == rd32(dst + off + 12);
    if (!fits) { if (literal(&o, off, REC)) { fail(h, "out of memory"); goto done; } continue; }
    uint32_t a = ((d0 & LOW25) - (s0 & LOW25)) & LOW25, b = ((d2 & LOW25) - (s2 & LOW25)) & LOW25;
    struct dop *last = o.n ? &o.v[o.n-1] : 0;
    if (last && last->kind == OP_HDR && last->a == a && last->b == b && last->count < MAX_RUN && last->off + last->count * REC == off) last->count++;
    else { struct dop x = { OP_HDR, off, 0, 1, a, b }; if (push(&o, x)) { fail(h, "out of memory"); goto done; } }
  }
  if (greedy(&o, &ix, src, sn, dst, tend, (uint32_t)dn)) { fail(h, "out of memory"); goto done; }
  size_t lit = 0;
  for (size_t k = 0; k < o.n; k++) if (o.v[k].kind == OP_LIT) lit += o.v[k].len;
  size_t base = 96 + o.n * 16, blen = base + lit;
  blob = calloc(blen, 1);
  if (!blob) { fail(h, "out of memory"); goto done; }
  wr64(blob, sn); wr64(blob + 16, o.n); memcpy(blob + 32, src + 12, 20); wr64(blob + 56, dn);
  size_t lp = base;
  for (size_t k = 0; k < o.n; k++) {
    uint8_t *p = blob + 96 + 16 * k;
    const struct dop *x = &o.v[k];
    if (x->kind == OP_COPY) { wr64(p, x->off); wr64(p + 8, x->len); }
    else if (x->kind == OP_HDR) { wr64(p, x->off); wr64(p + 8, 1ull << 62 | (uint64_t)x->count << 50 | (uint64_t)x->b << 25 | x->a); }
    else { wr64(p, lp); wr64(p + 8, x->len | 1ull << 63); memcpy(blob + lp, dst + x->off, x->len); lp += x->len; }
  }
  /* verify: apply exactly like the detour does */
  chk = malloc(dn ? dn : 1);
  if (!chk) { fail(h, "out of memory"); goto done; }
  size_t d = 0;
  for (size_t k = 0; k < o.n; k++) {
    uint64_t off = rd64(blob + 96 + 16 * k), w = rd64(blob + 104 + 16 * k);
    if (w >> 63) { uint64_t len = w & ~(1ull << 63); if (d + len > dn || off + len > blen) break; memcpy(chk + d, blob + off, len); d += len; }
    else if (w >> 62 & 1) {
      uint32_t a = w & LOW25, b = (w >> 25) & LOW25, cnt = (w >> 50) & 0xfff;
      for (uint32_t i = 0; i < cnt; i++) { if (d + REC > dn || off + (i + 1) * REC > sn) break; shift_record(src + off + i * REC, chk + d, a, b); d += REC; }
    } else { if (d + w > dn || off + w > sn) break; memcpy(chk + d, src + off, w); d += w; }
  }
  if (d != dn || memcmp(chk, dst, dn)) { fail(h, "delta verification failed"); goto done; }
  r->delta = blob; r->dlen = blen; r->blen = dn; blob = 0;
  rc = 0;
done:
  free(o.v); free(ix.slot); free(blob); free(chk);
  return rc;
}

/* ---- driver ------------------------------------------------------------------------- */
int hp_build(const uint8_t *hub, size_t len, struct hp_result *r, void (*log)(const char *line)){
  memset(r, 0, sizeof *r);
  struct hbc h; memset(&h, 0, sizeof h);
  h.b = hub; h.len = len; h.err = r->err; h.errcap = sizeof r->err;
  char line[sizeof r->hubmods + 32];
  struct fpatch fp[HP_NTARGETS]; memset(fp, 0, sizeof fp);
  struct buf bridge = { 0 };
  int rc = -1;
  #define LOGF(...) do { if (log) { snprintf(line, sizeof line, __VA_ARGS__); log(line); } } while (0)
  if (hbc_parse(&h)) goto done;
  uint8_t sum[20];
  hp_sha1(hub, len - 20, sum);
  if (memcmp(sum, hub + len - 20, 20)) { fail(&h, "footer SHA-1 does not match (incomplete copy?)"); goto done; }
  for (uint32_t s = 0; s < h.nstr; s++)
    if (h.slen[s] >= 4 && !h.sutf16[s] && !memcmp(hub + h.soff[s], "__wh", 4)) { fail(&h, "hub is already patched"); goto done; }
  LOGF("hub: %u functions, %u strings, %zu bytes", h.nfn, h.nstr, len);
  /* normalized keys, in function order (fid_match.js index) */
  h.st = calloc(h.nfn, 1); h.key = calloc(h.nfn, 20);
  if (!h.st || !h.key) { fail(&h, "out of memory"); goto done; }
  for (uint32_t f = 0; f < h.nfn; f++) if (normalize(&h, f, 0) < 0) { fail(&h, "out of memory"); goto done; }
  struct params prm[HP_NTARGETS];
  for (int t = 0; t < HP_NTARGETS; t++) {
    uint8_t want[20];
    for (int i = 0; i < 20; i++) { const char *x = HP_TARGETS[t].key + 2 * i; want[i] = (uint8_t)((strchr(HEX, x[0]) - HEX) << 4 | (strchr(HEX, x[1]) - HEX)); }
    int hits = 0; uint32_t fid = 0;
    for (uint32_t f = 0; f < h.nfn; f++) if (h.st[f] == NK_DONE && !memcmp(h.key[f], want, 20)) { hits++; fid = f; }
    if (hits != 1) { fail(&h, "%s: %d functions match", HP_TARGETS[t].name, hits); goto done; }
    if (derive(&h, &HP_TARGETS[t], fid, &prm[t])) goto done;
    r->fids[t] = (int)fid;
    LOGF("%s -> F%u", HP_TARGETS[t].name, fid);
  }
  int32_t ids[HP_NMODULES];
  if (find_modules(&h, ids)) goto done;
  size_t o = 0;
  r->hubmods[o++] = '{';
  for (int m = 0; m < HP_NMODULES; m++) {
    if (ids[m] < 0) continue;
    int w = snprintf(r->hubmods + o, sizeof r->hubmods - o, "%s%s:%d", o > 1 ? "," : "", HP_MODULES[m].name, ids[m]);
    if (w < 0 || (size_t)w >= sizeof r->hubmods - o - 1) { fail(&h, "module list too long"); goto done; }
    o += (size_t)w;
  }
  r->hubmods[o++] = '}'; r->hubmods[o] = 0;
  LOGF("modules %s", r->hubmods);
  for (int t = 0; t < HP_NTARGETS; t++) {
    fp[t].fid = (uint32_t)r->fids[t];
    if (patch_body(&h, &HP_TARGETS[t], fp[t].fid, &prm[t], &fp[t].body)) goto done;
  }
  if (rebuild(&h, fp, HP_NTARGETS, &bridge)) goto done;
  if (make_delta(&h, hub, len, bridge.p, bridge.n, r)) goto done;
  LOGF("bridge %zu bytes, delta %zu bytes (verified)", bridge.n, r->dlen);
  rc = 0;
done:
  #undef LOGF
  for (int t = 0; t < HP_NTARGETS; t++) free(fp[t].body.p);
  free(bridge.p); free(h.fn); free(h.soff); free(h.slen); free(h.sutf16); free(h.st); free(h.key);
  if (rc) { free(r->delta); r->delta = 0; r->dlen = 0; }
  return rc;
}
void hp_free(struct hp_result *r){ free(r->delta); r->delta = 0; r->dlen = 0; }
