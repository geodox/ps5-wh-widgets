/* Update check. After the install the payload reads the version published in
 * the geodox-payloads catalog (the source Payload Manager installs from; every
 * release updates it) and main.c waits a few seconds for it before the launch
 * notification. HTTPS is a plain socket plus the console's own LibreSSL
 * (libSceLibreSsl3.sprx, loaded at run time): Sony's libSceHttp2 needs app-runtime
 * setup a payload does not have. 5 s socket timeouts bound every step. The server
 * certificate is not verified: the answer only decides whether the notification
 * says an update exists, nothing is downloaded or run. The request carries only a
 * user agent with this version. */
#include <netdb.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <ps5/kernel.h>
#include "update.h"
#include "util.h"

#define WH_UPDATE_HOST "raw.githubusercontent.com"
#define WH_UPDATE_PATH "/geodox/geodox-payloads/main/repo.json"
#define WH_UPDATE_ID   "\"wh-bridge\""

int sceKernelLoadStartModule(const char* path, size_t args, const void* argp,
                             uint32_t flags, const void* opt, int* res);

/* The TLS client calls used here, resolved by NID from libSceLibreSsl3. */
static struct {
  const void* (*client_method)(void);
  void* (*ctx_new)(const void* method);
  void  (*ctx_free)(void* ctx);
  void* (*ssl_new)(void* ctx);
  void  (*ssl_free)(void* ssl);
  int   (*set_fd)(void* ssl, int fd);
  long  (*ctrl)(void* ssl, int cmd, long larg, void* parg);
  int   (*connect)(void* ssl);
  int   (*read)(void* ssl, void* buf, int n);
  int   (*write)(void* ssl, const void* buf, int n);
} tls;
#define TLS_CTRL_SET_HOSTNAME 55   /* SSL_CTRL_SET_TLSEXT_HOSTNAME (SNI) */

static volatile int g_done = 0;   /* set once g_latest is final */
static char g_latest[32];         /* published version, "" if unknown */

static int tls_load(void){
  int res = 0;
  /* libSceLibreSsl3 imports from these; load them first so it links. */
  sceKernelLoadStartModule("/system/common/lib/libSceRandom.sprx", 0, 0, 0, 0, &res);
  sceKernelLoadStartModule("/system/common/lib/libSceNet.sprx", 0, 0, 0, 0, &res);
  sceKernelLoadStartModule("/system/common/lib/libSceRegMgr.sprx", 0, 0, 0, 0, &res);
  int h = sceKernelLoadStartModule("/system/common/lib/libSceLibreSsl3.sprx", 0, 0, 0, 0, &res);
  if (h < 0) { wh_flog("update", "TLS library not loaded (%#x)", (unsigned)h); return -1; }
  pid_t me = getpid();
#define NID(nid) ((void*)kernel_dynlib_resolve(me, (uint32_t)h, nid))
  int (*pool_init)(size_t) = (int (*)(size_t))NID("DWzAHSX9KW8");     /* sceLibreSslInit */
  int (*lib_init)(void) = (int (*)(void))NID("8Ad6pf9G7cY");          /* SSL_library_init */
  if (pool_init) pool_init(2 * 1024 * 1024);
  if (lib_init) lib_init();
  *(void**)&tls.client_method = NID("R3LE7Aiw2io");
  *(void**)&tls.ctx_new  = NID("lhgt7StD7RM");
  *(void**)&tls.ctx_free = NID("rCPCMV9J+kw");
  *(void**)&tls.ssl_new  = NID("D8Br9BnZoqo");
  *(void**)&tls.ssl_free = NID("gOmQbOkqJBE");
  *(void**)&tls.set_fd   = NID("VLvKI1JQntk");
  *(void**)&tls.ctrl     = NID("iGuym9i4NcU");
  *(void**)&tls.connect  = NID("i9AvJK-l5Jk");
  *(void**)&tls.read     = NID("lg5Z+eVXA-A");
  *(void**)&tls.write    = NID("RG8VRsQoTls");
#undef NID
  if (!tls.client_method || !tls.ctx_new || !tls.ctx_free || !tls.ssl_new || !tls.ssl_free ||
      !tls.set_fd || !tls.ctrl || !tls.connect || !tls.read || !tls.write) {
    wh_flog("update", "TLS functions not found");
    return -1;
  }
  return 0;
}

/* HTTPS GET of WH_UPDATE_HOST + path; the body (NUL-terminated) is moved to the
 * start of buf. Body length, or -1. HTTP/1.0, so the body is never chunked. */
static int https_get(const char* path, char* buf, size_t cap){
  if (tls_load()) return -1;
  struct addrinfo hints, *ai = 0;
  memset(&hints, 0, sizeof hints);
  hints.ai_family = AF_INET; hints.ai_socktype = SOCK_STREAM;
  if (getaddrinfo(WH_UPDATE_HOST, "443", &hints, &ai) || !ai) { wh_flog("update", "check failed: %s does not resolve", WH_UPDATE_HOST); return -1; }
  int fd = socket(AF_INET, SOCK_STREAM, 0), got = -1;
  void *ctx = 0, *ssl = 0;
  struct timeval tv = { 5, 0 };
  if (fd < 0) goto out;
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
  if (connect(fd, ai->ai_addr, ai->ai_addrlen)) { wh_flog("update", "check failed: connect"); goto out; }
  if (!(ctx = tls.ctx_new(tls.client_method())) || !(ssl = tls.ssl_new(ctx))) goto out;
  tls.set_fd(ssl, fd);
  tls.ctrl(ssl, TLS_CTRL_SET_HOSTNAME, 0, (void*)WH_UPDATE_HOST);
  if (tls.connect(ssl) != 1) { wh_flog("update", "check failed: TLS handshake"); goto out; }
  char req[256];
  int rn = snprintf(req, sizeof req, "GET %s HTTP/1.0\r\nHost: " WH_UPDATE_HOST "\r\nUser-Agent: WHBridge/%s\r\n\r\n", path, WH_VERSION);
  if (tls.write(ssl, req, rn) != rn) { wh_flog("update", "check failed: send"); goto out; }
  size_t n = 0;
  for (int r; n < cap - 1 && (r = tls.read(ssl, buf + n, (int)(cap - 1 - n))) > 0; ) n += (size_t)r;
  buf[n] = 0;
  char* body = strstr(buf, "\r\n\r\n");
  if (strncmp(buf, "HTTP/1.", 7) || !body || strncmp(buf + 8, " 200", 4)) {
    wh_flog("update", "check failed: %.40s", n ? buf : "no response");
    goto out;
  }
  body += 4;
  got = (int)(n - (size_t)(body - buf));
  memmove(buf, body, (size_t)got + 1);
out:
  if (ssl) tls.ssl_free(ssl);
  if (ctx) tls.ctx_free(ctx);
  if (fd >= 0) close(fd);
  freeaddrinfo(ai);
  return got;
}

/* The "version" of our entry in the catalog. Entries are flat objects, so the
 * entry is the braces around its id. */
static void catalog_version(const char* json, char* out, size_t n){
  out[0] = 0;
  const char* id = strstr(json, WH_UPDATE_ID);
  if (!id) return;
  const char* a = id;
  while (a > json && *a != '{') a--;
  const char* b = strchr(id, '}');
  if (*a != '{' || !b) return;
  for (const char* k = a; (k = strstr(k, "\"version\"")) && k < b; k++) {
    const char* v = strchr(k + 9, '"');
    if (!v || v > b) return;
    const char* e = strchr(v + 1, '"');
    if (!e || e > b || (size_t)(e - v - 1) >= n) return;
    memcpy(out, v + 1, (size_t)(e - v - 1)); out[e - v - 1] = 0;
    return;
  }
}

static void* update_thread(void* arg){
  (void)arg;
  char* buf = malloc(32 * 1024);
  if (buf) {
    int len = https_get(WH_UPDATE_PATH, buf, 32 * 1024);
    if (len > 0) catalog_version(buf, g_latest, sizeof g_latest);
    if (len >= 0 && !g_latest[0]) wh_flog("update", "check: no version in the catalog");
    free(buf);
  }
  __sync_synchronize();
  g_done = 1;
  return 0;
}

void wh_update_start(void){
  pthread_attr_t attr; pthread_attr_init(&attr);
  pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
  pthread_t th;
  if (pthread_create(&th, &attr, update_thread, 0)) g_done = 1;
  pthread_attr_destroy(&attr);
}

/* Release versions are the date plus the beta of that day: "26.12.18b beta" (tag
 * "26.12.18b-beta"). Older ones have no letter ("26.12.18 beta", "26.12.18beta").
 * Length of the date part, and its day letter (1 = a, 0 = none). */
static size_t version_parts(const char* v, int* letter){
  size_t i = strspn(v, "0123456789.");
  char c = v[i], next = c ? v[i + 1] : 0;
  *letter = (c >= 'a' && c <= 'z' && (next == 0 || next == ' ' || next == '-')) ? c - 'a' + 1 : 0;
  return i;
}
/* Compare date, then letter. */
static int version_key(const char* v, long* key){
  int y, m, d, letter;
  if (sscanf(v, "%d.%d.%d", &y, &m, &d) != 3) return 0;
  version_parts(v, &letter);
  *key = ((long)y * 10000 + m * 100 + d) * 100 + letter;
  return 1;
}

int wh_update_newer(char* out, size_t n, int ms){
  for (int t = 0; !g_done && t < ms; t += 50) usleep(50000);
  if (!g_done) { wh_flog("update", "check still running after %d ms; not shown", ms); return 0; }
  __sync_synchronize();
  long have, pub;
  if (!version_key(WH_VERSION, &have) || !version_key(g_latest, &pub) || pub <= have) {
    if (g_latest[0]) wh_flog("update", "up to date (published %s)", g_latest);
    return 0;
  }
  /* "26.12.20a-beta" -> "26.12.20a beta", as WH_VERSION reads. */
  int letter;
  size_t i = version_parts(g_latest, &letter) + (letter ? 1 : 0);
  const char* rest = g_latest + i;
  while (*rest == '-' || *rest == ' ') rest++;
  snprintf(out, n, "%.*s%s%s", (int)i, g_latest, *rest ? " " : "", rest);
  wh_flog("update", "update available: %s (running %s)", out, WH_VERSION);
  return 1;
}
