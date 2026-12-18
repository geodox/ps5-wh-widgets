/* One install into SceShellUI: attach, build the cave image, map it in the
 * target, write and verify it, then point the JSI vtable slot at the detour. */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/ptrace.h>
#include <sys/wait.h>
#include <ps5/kernel.h>
#include "install.h"
#include "bridge.h"
#include "cave.h"
#include "hookpoint.h"
#include "prelude.h"
#include "remote.h"
#include "coord.h"
#include "server.h"
#include "util.h"
#include "wh_detour.h"

uintptr_t wh_cave_addr = 0;

/* br->delta (tools/make_delta.js): the detour rebuilds the bridge from the hub's
 * own bytecode, so the payload never carries the full bridge HBC */
static int install_locked(pid_t pid, const struct wh_bridge* br, int* reload_out){
  size_t dlen = br->dlen, blen = br->blen; uint64_t bhash = br->bhash;
  wh_wok = 0; wh_wbad = 0; wh_wmore = 0; wh_wfail[0] = 0;
  *reload_out = 0;
  char* prelude = 0; size_t plen = 0;
  build_prelude(&prelude, &plen, br);
  if (!prelude || !plen) { free(prelude); return WH_RC_PRELUDE; }
  size_t imgcap = CV_PRELUDE + plen + 1;
  size_t cavesz = (imgcap + 0xfff) & ~((size_t)0xfff);
  uint8_t* img = (uint8_t*)calloc(1, imgcap);
  uint8_t* back = (uint8_t*)malloc(imgcap);
  if (!img || !back) { free(img); free(back); free(prelude); return WH_RC_NOMEM; }
  LOG("prelude %zuB cave %zuB\n", plen, cavesz);
  LOG("pid=%d\n", pid);
  if (sys_ptrace(PT_ATTACH, pid, 0, 0)) { LOG("attach failed (errno %d)\n", errno); free(img); free(back); free(prelude); return WH_RC_ATTACH; }
  if (waitpid(pid, 0, 0) == -1) { sys_ptrace(PT_DETACH,pid,0,0); free(img); free(back); free(prelude); return WH_RC_ATTACH_WAIT; }
  LOG("attached\n");
  int rc = 0, reload = 0; uint32_t handle = 0; uintptr_t base = 0, scave = 0, hcave = 0, counter = 0, old_h = 0, fn2 = 0, vslot = 0, xcave = 0;
  if (kernel_dynlib_handle(pid, "libhermes-0.11.sprx", &handle)) rc = WH_RC_NO_HERMES;
  else if (!(base = kernel_dynlib_mapbase_addr(pid, handle))) rc = WH_RC_NO_BASE;
  else {
    uint64_t slotv=0; uint8_t pro[11]={0};
    int drc = wh_discover(pid, base, &fn2, &vslot);
    if (drc) rc = (drc == WH_RC_SCAN_SIG || drc == WH_RC_SCAN_VTABLE) ? WH_RC_NO_HOOKPOINT : drc;   /* can't find hook point (unsupported FW) */
    else if (remote_read(pid,vslot,&slotv,8)||remote_read(pid,fn2,pro,11)) rc = WH_RC_READ;
    else if (memcmp(pro,EXPECTED_PROLOGUE,11)) rc = WH_RC_NO_HOOKPOINT;
    uintptr_t chain_fn = fn2, patch_slot = vslot;
    if (rc==0 && slotv != fn2) {
      /* Already hooked. Recognize our own WHBRIDGE cave OR ps5-discord-ng's
       * DSCNGHB<n> cave (page-aligned, magic at +0x00, chained orig_eval at +0x08;
       * the header is the same from DSCNGHB1 to DSCNGHB3)
       * so both payloads coexist in any load order and survive reloads. */
      uint8_t oc[CV_PRELUDE];
      if (remote_read(pid,(uintptr_t)slotv,oc,sizeof oc)==0 &&
          memcmp(oc+CV_DET, WH_C_DET, 8)==0 && memcmp(oc+CV_SIG, "WHBRIDGE", 8)==0) {
        reload = 1;
        uint64_t prev_b = get64(oc+CV_DET+WH_C_ORIG_B);
        if (prev_b) chain_fn = (uintptr_t)prev_b;
        if (get64(oc+CV_SIG+8) == blen && get64(oc+CV_SIG+16) == bhash)
          old_h = get64(oc+CV_BDATA+WH_C_DAIMM);   /* identical bridge already in ShellUI */
        LOG("reload: replacing our hook at %#lx (bridge %s, chain %#lx)\n",
            (long)slotv, old_h ? "reused" : "re-uploaded", (long)chain_fn);
      } else {
        uintptr_t dng_page = (uintptr_t)slotv & ~(uintptr_t)0xfff;
        uint8_t dng_hdr[16] = {0};
        if (remote_read(pid, dng_page, dng_hdr, 16)==0 && !memcmp(dng_hdr, "DSCNGHB", 7) && dng_hdr[7] >= '1' && dng_hdr[7] <= '9') {
          uint64_t dng_orig = get64(dng_hdr + 8);
          if (dng_orig != fn2 &&
              remote_read(pid, (uintptr_t)dng_orig, oc, sizeof oc)==0 &&
              memcmp(oc+CV_DET, WH_C_DET, 8)==0 && memcmp(oc+CV_SIG, "WHBRIDGE", 8)==0) {
            /* vslot -> DSCNGHB -> WHBRIDGE -> fn2: replace WHBRIDGE under DSCNGHB */
            reload = 1;
            patch_slot = dng_page + 8;
            chain_fn = fn2;
            if (get64(oc+CV_SIG+8) == blen && get64(oc+CV_SIG+16) == bhash)
              old_h = get64(oc+CV_BDATA+WH_C_DAIMM);
            LOG("reload under %.8s: updating %#lx (bridge %s)\n", (char*)dng_hdr,
                (long)patch_slot, old_h ? "reused" : "re-uploaded");
          } else {
            /* vslot -> DSCNGHB -> fn2: chain WHBRIDGE in front of DSCNGHB */
            chain_fn = (uintptr_t)slotv;
            LOG("chaining onto %.8s hook at %#lx\n", (char*)dng_hdr, (long)chain_fn);
          }
        } else {
          rc = WH_RC_FOREIGN_HOOK;
        }
      }
    }
    if (rc==0) {
      uintptr_t g = gadget_of(pid);
      size_t hpg = (blen + 0xfff) & ~((size_t)0xfff);
      if (!g) rc=WH_RC_NO_GADGET;
      else if (!(scave = remote_mmap(pid,g,cavesz,1))) rc=WH_RC_CAVE_MMAP;
      else if (old_h) hcave = old_h;
      else if (!br->n) hcave = 0;   /* no hub build yet: the detour records the hub and runs it stock */
      else if (!(hcave = remote_mmap(pid,g,hpg,0))) rc=WH_RC_BRIDGE_MMAP;   /* bridge is rebuilt here on hub load */
      if (rc==0 && br->n) {
        /* this firmware's delta blobs back to back, chained in order ([72] next) for
         * the detour to try; each gets the one bridge buffer address and its hub
         * index digit ([80], copied into the prelude on a match). "built" starts at 0
         * so the next hub load rebuilds (identical bytes when an old buffer is reused) */
        size_t xpg = (dlen + 0xfff) & ~((size_t)0xfff);
        uint8_t* xb = (uint8_t*)calloc(1, dlen);
        if (!xb) rc=WH_RC_DELTA_MMAP;
        else if (!(xcave = remote_mmap(pid,g,xpg,0))) rc=WH_RC_DELTA_MMAP;
        else {
          size_t off = 0;
          for (size_t i = 0; i < br->n; i++) {
            uint8_t* d = xb + off;
            memcpy(d, br->hubs[i].delta, br->hubs[i].dlen);
            off += (br->hubs[i].dlen + 15) & ~(size_t)15;
            put64(d+8, hcave); put64(d+24, 0); put64(d+64, 0);
            put64(d+72, i + 1 < br->n ? xcave + off : 0);
            put64(d+80, (uint64_t)('0' + i));
          }
          if (remote_write_chunked(pid,xcave,xb,dlen)) rc=WH_RC_DELTA_WRITE;
        }
        free(xb);
      }
      if (rc==0) {
        uintptr_t S = scave; counter = S + CV_CTR;
        memcpy(img+CV_DET, WH_C_DET, sizeof WH_C_DET);
        put64(img+CV_DET+WH_C_SHARED, S+CV_PSHARED);
        put64(img+CV_DET+WH_C_URL,    S+CV_URL);
        put64(img+CV_DET+WH_C_ORIG_A, fn2);
        put64(img+CV_DET+WH_C_ORIG_B, chain_fn);
        put64(img+CV_DET+WH_C_BRIDGE, S+CV_BSHARED);
        put64(img+CV_DET+WH_C_MATCHFN, S+CV_MATCH);
        /* choose_buffer helper + the hub signature it scans for (content detection) */
        memcpy(img+CV_MATCH, WH_C_MATCH, sizeof WH_C_MATCH);
        put64(img+CV_MATCH+WH_M_NEEDLE, S+CV_NEEDLE);
        put64(img+CV_MATCH+WH_M_DELTA, xcave);     /* hub found -> verify + rebuild bridge */
        put64(img+CV_MATCH+WH_M_SELECT, S+CV_PRELUDE+wh_prelude_selpos);   /* hub index digit */
        put64(img+CV_MATCH+WH_M_BSIZE, S+CV_BSIZE+8);                      /* bridge size slot */
        put64(img+CV_MATCH+WH_M_UNMATCH, S+CV_UNMATCH);                    /* hub no delta matched */
        memcpy(img+CV_NEEDLE, WH_NEEDLE, WH_NEEDLE_LEN);
        put64(img+CV_DET+WH_C_CTR_A,  S+CV_CTR);
        put64(img+CV_DET+WH_C_CTR_B,  S+CV_CTR);
        put64(img+CV_DET+WH_C_CTR_C,  S+CV_CTR);
        put64(img+CV_DET+WH_C_CTR_D,  S+CV_CTR);
        memcpy(img+CV_PSIZE, WH_C_SIZE, sizeof WH_C_SIZE); put64(img+CV_PSIZE+WH_C_SZIMM, (uint64_t)plen);
        memcpy(img+CV_PDATA, WH_C_DATA, sizeof WH_C_DATA); put64(img+CV_PDATA+WH_C_DAIMM, S+CV_PRELUDE);
        memcpy(img+CV_DTOR,  WH_C_DTOR, sizeof WH_C_DTOR);
        put64(img+CV_PVT+0, S+CV_DTOR); put64(img+CV_PVT+8, S+CV_DTOR); put64(img+CV_PVT+16, S+CV_PSIZE); put64(img+CV_PVT+24, S+CV_PDATA);
        put64(img+CV_PBUF, S+CV_PVT);
        put64(img+CV_PCTRL+0,0); put64(img+CV_PCTRL+8,0x40000000); put64(img+CV_PCTRL+16,0x40000000);
        put64(img+CV_PSHARED+0, S+CV_PBUF); put64(img+CV_PSHARED+8, S+CV_PCTRL);
        img[CV_URL]=(uint8_t)(2u<<1); img[CV_URL+1]='w'; img[CV_URL+2]='h';
        /* the bridge's size() returns the slot after its code: the matching delta's
         * bridge size, which the detour stores there (the largest until then) */
        memcpy(img+CV_BSIZE, WH_C_BSIZE, sizeof WH_C_BSIZE); put64(img+CV_BSIZE+8, (uint64_t)blen);
        memcpy(img+CV_BDATA, WH_C_DATA, sizeof WH_C_DATA); put64(img+CV_BDATA+WH_C_DAIMM, hcave);
        put64(img+CV_BVT+0, S+CV_DTOR); put64(img+CV_BVT+8, S+CV_DTOR); put64(img+CV_BVT+16, S+CV_BSIZE); put64(img+CV_BVT+24, S+CV_BDATA);
        put64(img+CV_BBUF, S+CV_BVT);
        put64(img+CV_BCTRL+0,0); put64(img+CV_BCTRL+8,0x40000000); put64(img+CV_BCTRL+16,0x40000000);
        put64(img+CV_BSHARED+0, S+CV_BBUF); put64(img+CV_BSHARED+8, S+CV_BCTRL);
        memcpy(img+CV_SIG, "WHBRIDGE", 8); put64(img+CV_SIG+8, (uint64_t)blen);
        put64(img+CV_SIG+16, bhash); put64(img+CV_SIG+24, WH_SIG_VER);
        memcpy(img+CV_PRELUDE, prelude, plen+1);
        size_t imglen = CV_PRELUDE + plen + 1;
        if (remote_write_d(pid, scave, img, imglen)) rc=WH_RC_CAVE_WRITE;
        else {
          if (remote_read(pid,scave,back,imglen)||memcmp(back,img,imglen)) rc=WH_RC_CAVE_VERIFY;
          else {
            int prot = kernel_get_vmem_protection(pid,patch_slot,8);
            kernel_set_vmem_protection(pid,patch_slot,8,prot|PROT_READ|PROT_WRITE);
            uint64_t ns = S+CV_DET;
            if (remote_write_d(pid,patch_slot,&ns,8)) rc=WH_RC_SLOT_WRITE;
            else { uint64_t c=0; remote_read(pid,patch_slot,&c,8); if(c!=ns) rc=WH_RC_SLOT_VERIFY; else LOG("INSTALLED slot(%#lx)->%#lx bridge %zuB @ %#lx (delta @ %#lx)%s\n",(long)patch_slot,(long)ns,blen,(long)hcave,(long)xcave,reload ? (old_h ? " (reload, bridge reused)" : " (reload)") : ""); }
            if (prot>=0) kernel_set_vmem_protection(pid,patch_slot,8,prot);
          }
        }
      }
    }
  }
  LOG("ADDRS base=%#lx scave=%#lx hcave=%#lx counter=%#lx vslot2=%#lx\n",
      (long)base,(long)scave,(long)hcave,(long)counter,(long)vslot);
  if (sys_ptrace(PT_DETACH,pid,0,0)) LOG("detach failed\n"); else LOG("detached\n");
  LOG("done rc=%d\n", rc);
  if (!rc) wh_cave_addr = scave;
  if (rc) {
    const char* why = rc==WH_RC_NO_HERMES ? "libhermes not loaded in ShellUI" : rc==WH_RC_NO_BASE ? "libhermes base not found"
      : rc==WH_RC_READ ? "could not read ShellUI memory" : rc==WH_RC_NO_HOOKPOINT ? "could not locate evaluateJavaScript (unsupported firmware?)"
      : rc==WH_RC_FOREIGN_HOOK ? "evaluateJavaScript is hooked by something else; left untouched"
      : rc>=WH_RC_SCAN_SMALL && rc<=WH_RC_SCAN_READ ? "could not scan libhermes to find the hook point"
      : rc>=WH_RC_NO_GADGET && rc<=WH_RC_DELTA_WRITE ? "could not allocate/write memory in ShellUI" : rc>=WH_RC_CAVE_WRITE && rc<=WH_RC_CAVE_VERIFY ? "code cave write/verify failed"
      : rc>=WH_RC_SLOT_WRITE ? "could not update the hook pointer" : "unknown";
    LOG("install failed (rc=%d): %s\n", rc, why);
  }
  free(img); free(back); free(prelude);
  *reload_out = reload;
  return rc;
}

/* Only one install touches SceShellUI at a time, across payload processes: a
 * resident payload reinstalling after a ShellUI respawn, a newly sent payload and
 * an in-place refresh can otherwise attach to the same ShellUI within a second
 * (seen after `whctl reload`: rc=21, then rc=2, then ShellUI restarting again).
 * flock is released when the fd closes or the process dies. Returns the lock fd,
 * -1 when locking is unavailable (install unlocked, as before), or -2 after
 * waiting 20 s for another install. */
#define WH_INSTALL_LOCK WH_WIDGETS_DIR "/.install.lock"
static int install_lock(void){
  int fd = open(WH_INSTALL_LOCK, O_RDWR | O_CREAT | O_NOFOLLOW, 0644);
  if (fd < 0) { LOG("install lock unavailable (open errno %d)\n", errno); return -1; }
  for (int t = 0; t < 200; t++) {
    if (!flock(fd, LOCK_EX | LOCK_NB)) {
      if (t) LOG("install lock acquired after %d ms\n", t * 100);
      return fd;
    }
    if (errno != EWOULDBLOCK) { LOG("install lock unavailable (flock errno %d)\n", errno); close(fd); return -1; }
    if (!t) LOG("waiting for another install to finish\n");
    usleep(100000);
  }
  close(fd);
  return -2;
}

int wh_install_once(pid_t pid, const struct wh_bridge* br, int* reload_out, unsigned my){
  *reload_out = 0;
  int lk = install_lock();
  if (lk == -2) { LOG("install failed (rc=%d): another install did not finish in 20 s\n", WH_RC_LOCK); return WH_RC_LOCK; }
  int rc;
  /* Checked under the lock: a newer payload may have claimed while we waited. */
  if (my && wh_gen_read() > my) { LOG("install skipped: a newer payload took over\n"); rc = WH_RC_SUPERSEDED; }
  else {
    /* Take turns with other payloads that attach to ShellUI, and keep a coordinated
     * restart from killing it mid-patch. Not taken in 5 s: attach anyway (the
     * caller's retry on attach failure still covers uncooperative tools). */
    int afd = shellui_coord_attach_lock(5000);
    if (afd < 0) LOG("ShellUI attach lock busy for 5 s; attaching anyway\n");
    rc = install_locked(pid, br, reload_out);
    shellui_coord_attach_unlock(afd);
  }
  if (lk >= 0) close(lk);
  return rc;
}

int wh_install_retry(pid_t pid, const struct wh_bridge* br, int* reload_out, unsigned my){
  int rc, tries = 0, busy = 0;
  for (;;) {
    if (my && wh_gen_read() > my) return WH_RC_SUPERSEDED;
    rc = wh_install_once(pid, br, reload_out, my);
    if (wh_rc_transient(rc) && ++tries < 5) { usleep(300000); continue; }
    /* PT_ATTACH fails while another tool is attached to ShellUI, e.g. another
     * payload installing its own hooks after the same respawn: wait it out. */
    if ((rc == WH_RC_ATTACH || rc == WH_RC_ATTACH_WAIT) && !kill(pid, 0) && ++busy < 20) {
      if (busy == 1) LOG("ShellUI is busy (attach failed); retrying for up to 10 s\n");
      usleep(500000);
      continue;
    }
    return rc;
  }
}

int wh_rehook(pid_t np, unsigned my, const struct wh_bridge* br){
  uint32_t h = 0; int ready = 0;
  for (int t = 0; t < 150; t++) {            /* up to ~15 s for libhermes to map */
    if (my && wh_gen_read() > my) return -1;
    if (!kernel_dynlib_handle(np, "libhermes-0.11.sprx", &h)) { ready = 1; break; }
    usleep(100000);
  }
  if (!ready) return WH_RC_NO_HERMES;
  int reload = 0;
  int rc = wh_install_retry(np, br, &reload, my);
  return rc == WH_RC_SUPERSEDED ? -1 : rc;
}

/* Widget sources changed on disk: rebuild the prelude and swap the hook in place.
 * No SceShellUI restart and no payload reload -- the old cave stays mapped so
 * in-flight evaluations finish, and one 8-byte slot write points the detour at
 * the new prelude. The revision stamp makes the hub take the new widget set the
 * next time it evaluates its bundle (leave and re-enter Explore Hub). */
int wh_refresh_in_place(pid_t pid, const struct wh_bridge* br, unsigned my){
  int reload = 0;
  int rc = wh_install_once(pid, br, &reload, my);
  if (rc == WH_RC_SUPERSEDED) return rc;     /* the asset loop retires next */
  if (rc == WH_OK) {
    char sum[220];
    if (wh_wbad) snprintf(sum, sizeof sum, "%d widgets loaded, %d failed - applies at the next hub start", wh_wok, wh_wbad);
    else snprintf(sum, sizeof sum, "%d widgets loaded - applies at the next hub start", wh_wok);
    notify("Widgets refreshed  v%s\n%s", WH_VERSION, sum);
    wh_flog("assets", "in-place refresh done: %s", sum);
  } else {
    notify("Widgets refresh failed (rc=%d)  v%s\nSee wh.log", rc, WH_VERSION);
  }
  return rc;
}
