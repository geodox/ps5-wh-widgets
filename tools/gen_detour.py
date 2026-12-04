"""Generate framework/wh_detour.h: the slot-2 evaluateJavaScript detour.

The detour asks a helper whether the buffer being evaluated is the hub (choosing
our bridge HBC if so), then runs our PRELUDE (via the original eval, guarded),
then the chosen buffer. The choice comes first so the prelude that runs right
before the hub already sees which hub build matched (the selector below). Hub detection is by CONTENT (a signature string in the bytecode), not
by exact byte size, so it is firmware-independent.

Layout of markers patched by the installer (main.c):
  DET:   0xAAAA=&prelude_shared 0xBBBB=&prelude_url 0xCCCC=orig fn
         0xEEEE=&bridge_shared  0x9999=&choose_buffer helper  0xF000=&counters
  MATCH: 0x4E4E=&needle (signature string, in the cave)
         0xDE1D=&first delta blob (tools/make_delta.js layout). Deltas are chained
                ([72] next, 0 ends): one per hub build of this firmware. The first
                whose size + source hash match the hub wins; the bridge is rebuilt
                from the hub's own bytecode + that delta the first time it is seen
                (ops: copy from the hub, literal from the blob, shifted function headers)
         0x5E15=&selector byte in the prelude text: set to the delta's [80] byte
         0xB5B5=&bridge size slot (in BSIZE_FN): set to the delta's [56] size
         0x7A7A=&unmatched-hub slot (cave.h CV_UNMATCH): when no delta matches, the
                hub's data pointer [+0] and size [+8] are stored there and the
                count [+16] bumped, so the payload can build a delta for it
  SIZE/DATA buffer descriptors: 0xDDDD=size imm  0xEEEE=data ptr
  BSIZE_FN: the bridge Buffer's size(): returns the 8-byte slot right after its code
Counters [+0]=entered [+8]=prelude_ret [+16]=swapped [+24]=bundle_ret
"""
import sys
from keystone import Ks, KS_ARCH_X86, KS_MODE_64
ks = Ks(KS_ARCH_X86, KS_MODE_64)

# --- the detour (slot-2 replacement) ---------------------------------------
# 6 pushes -> rsp%16==8; sub 0x18 -> %16==0 before the inner calls.
DET = "\n".join([
  "push rbp","mov rbp, rsp","push r12","push r13","push r14","push r15","push rbx","sub rsp, 0x18",
  "mov rax, 0xF000000000000000","lock inc qword ptr [rax]",          # entered
  "mov r12, rdi","mov r13, rsi","mov r14, rdx","mov r15, rcx",
  "mov rbx, 0xEEEEEEEEEEEEEEEE",                                     # &bridge_shared
  # choose the buffer first: helper returns the rdx to pass (bridge if hub, else
  # source) and, for the hub, sets the prelude's selector before the prelude runs
  "mov rdi, r14","mov rsi, rbx",
  "mov rax, 0x9999999999999999","call rax",                          # choose_buffer(source_holder, bridge)
  "mov r14, rax",
  "cmp rax, rbx","jne skipswp",
  "mov rax, 0xF000000000000000","lock inc qword ptr [rax + 16]",     # swapped
  "skipswp:",
  # prelude eval via original (guarded by __wh_c inside the JS)
  "mov rdi, rsp","mov rsi, r13","mov rdx, 0xAAAAAAAAAAAAAAAA","mov rcx, 0xBBBBBBBBBBBBBBBB",
  "mov rax, 0xCCCCCCCCCCCCCCCC","call rax",
  "mov rax, 0xF000000000000000","lock inc qword ptr [rax + 8]",      # prelude_ret
  "mov rdi, r12","mov rsi, r13","mov rdx, r14","mov rcx, r15",
  "mov rax, 0xCCCCCCCCCCCCCCCC","call rax",
  "mov r11, rax","mov rax, 0xF000000000000000","lock inc qword ptr [rax + 24]",  # bundle_ret
  "mov rax, r11","add rsp, 0x18","pop rbx","pop r15","pop r14","pop r13","pop r12","pop rbp","ret",
])

# --- choose_buffer(rdi=&shared_ptr source, rsi=&bridge_shared) -> rax -------
# Returns rsi (bridge) if the buffer is the hub, else rdi (unchanged source).
# A jsi::Buffer has vtable[16]=size(), vtable[24]=data(). We take size() as a
# cheap lower-bound pre-filter, then scan data()[0..size-NLEN] for the needle.
MIN_SIZE   = 0x200000      # 2 MB: skip small evals without scanning
NEEDLE_LEN = 22            # strlen("widget:customTemplates")
MATCH = "\n".join([
  "push rbp","mov rbp, rsp","sub rsp, 0x20",
  "mov [rbp - 8], rdi","mov [rbp - 16], rsi",                        # holder, bridge
  "mov rax, [rdi]","test rax, rax","jz retsrc",                      # Buffer*
  "mov r10, [rax]","mov r11, [r10 + 16]","mov rdi, rax","call r11",  # rax = size()
  "mov rcx, %d" % MIN_SIZE,"cmp rax, rcx","jb retsrc",
  "mov [rbp - 24], rax",                                             # size
  "mov rax, [rbp - 8]","mov rax, [rax]","mov r10, [rax]",
  "mov r11, [r10 + 24]","mov rdi, rax","call r11",                   # rax = data()
  "mov r8, rax","mov r9, [rbp - 24]","sub r9, %d" % NEEDLE_LEN,      # r8=data, r9=last start index
  "mov rsi, 0x4E4E4E4E4E4E4E4E",                                     # &needle
  "xor rdx, rdx",                                                    # i = 0
  "scan:",
  "lea rdi, [r8 + rdx]","mov r10b, [rsi]","cmp byte ptr [rdi], r10b","jne nxt",
  "mov r11, rsi","push rcx","push rdx","mov rcx, %d" % NEEDLE_LEN,"cld","repe cmpsb",
  "pop rdx","pop rcx","mov rsi, r11","je found",
  "nxt:","inc rdx","cmp rdx, r9","jbe scan",
  "retsrc:","mov rax, [rbp - 8]","jmp done",
  # hub found: only swap if this is exactly a hub one of the deltas was built from
  "found:",
  "mov r10, 0xDE1DDE1DDE1DDE1D",                                    # &first delta blob
  "cand:","test r10, r10","jz unmatched",                           # end of the chain: stock hub
  "mov rax, [rbp - 24]","cmp rax, [r10]","jne mismatch",           # size
  "lea rsi, [r8 + 12]","lea rdi, [r10 + 32]","mov rcx, 20","cld","repe cmpsb","jne mismatch",  # source hash
  # this delta's hub: tell the prelude which one, and size the bridge Buffer
  "mov rax, 0x5E155E155E155E15","mov cl, [r10 + 80]","mov [rax], cl",
  "mov rax, 0xB5B5B5B5B5B5B5B5","mov rcx, [r10 + 56]","mov [rax], rcx",
  "cmp qword ptr [r10 + 24], 0","jne retbr",                        # already rebuilt
  "mov rdx, [r10 + 8]","mov r9, [r10 + 16]","lea r11, [r10 + 96]",  # dst, op count, ops
  "oploop:","test r9, r9","jz built",
  "mov rsi, [r11]","mov rcx, [r11 + 8]","btr rcx, 63","jc lit",
  "btr rcx, 62","jc hdr",
  "add rsi, r8","jmp cpy",                                          # copy from the hub buffer
  "lit:","add rsi, r10",                                            # literal bytes in the blob
  "cpy:","mov rdi, rdx","cld","rep movsb","mov rdx, rdi",
  "opnext:","add r11, 16","dec r9","jmp oploop",
  # function headers: rcx = count << 50 | b << 25 | a. Copy `count` 16-byte records
  # from the hub buffer, adding a / b (mod 2^25) to the low 25 bits of words 0 / 2:
  # rotated left by 7, those bits are the top of the word, so a plain 32-bit add of
  # a << 7 wraps mod 2^25 and leaves the high 7 bits (now at the bottom) alone.
  "hdr:","add rsi, r8","push rbx",
  "mov rdi, rcx","shr rdi, 50",                                     # count
  "mov eax, ecx","shl eax, 7",                                      # a << 7
  "shr rcx, 25","shl ecx, 7",                                       # b << 7
  "hrec:","test rdi, rdi","jz hdone",
  "mov ebx, [rsi]","rol ebx, 7","add ebx, eax","ror ebx, 7","mov [rdx], ebx",
  "mov ebx, [rsi + 4]","mov [rdx + 4], ebx",
  "mov ebx, [rsi + 8]","rol ebx, 7","add ebx, ecx","ror ebx, 7","mov [rdx + 8], ebx",
  "mov ebx, [rsi + 12]","mov [rdx + 12], ebx",
  "add rsi, 16","add rdx, 16","dec rdi","jmp hrec",
  "hdone:","pop rbx","jmp opnext",
  "built:","mov qword ptr [r10 + 24], 1",
  "retbr:","mov rax, [rbp - 16]","jmp done",
  "mismatch:","lock inc qword ptr [r10 + 64]","mov r10, [r10 + 72]","jmp cand",  # next delta
  # no delta for this hub: leave it stock, and tell the payload where it is
  "unmatched:",
  "mov rax, 0x7A7A7A7A7A7A7A7A",
  "mov [rax], r8","mov rcx, [rbp - 24]","mov [rax + 8], rcx","lock inc qword ptr [rax + 16]",
  "jmp retsrc",
  "done:","add rsp, 0x20","pop rbp","ret",
])

SIZE_FN = "mov rax, 0xDDDDDDDDDDDDDDDD\nret"
DATA_FN = "mov rax, 0xEEEEEEEEEEEEEEEE\nret"
DTOR_FN = "mov rax, rdi\nret"
BSIZE_FN = "mov rax, qword ptr [rip + 1]\nret"   # 7 + 1 bytes, then the size slot

def asm(s): return bytes(ks.asm(s)[0])
def finds(b, p):
  o=[]; i=b.find(p)
  while i>=0: o.append(i); i=b.find(p,i+1)
  return o
def one(b, v):
  r=finds(b, v.to_bytes(8,"little")); assert len(r)==1, (hex(v),len(r)); return r[0]
def carr(n,b): return f"static const uint8_t {n}[{len(b)}] = {{{','.join(f'0x{x:02x}' for x in b)}}};"

det=asm(DET); mat=asm(MATCH); sz=asm(SIZE_FN); da=asm(DATA_FN); dt=asm(DTOR_FN); bsz=asm(BSIZE_FN)
assert len(det) <= 0x100, f"detour {len(det)} > 0x100"
assert len(mat) <= 0x280, f"match {len(mat)} > 0x280 (cave.h: CV_MATCH 0x360 .. CV_UNMATCH 0x5e0)"
assert len(bsz) == 8, f"bridge size fn {len(bsz)} != 8 (slot at +8, cave.h CV_BSIZE)"
DET_ORIG = finds(det,(0xCCCCCCCCCCCCCCCC).to_bytes(8,"little"))
DET_CTR  = finds(det,(0xF000000000000000).to_bytes(8,"little"))
assert len(DET_ORIG)==2 and len(DET_CTR)==4, (len(DET_ORIG),len(DET_CTR))
out = sys.argv[1] if len(sys.argv)>1 else "framework/wh_detour.h"
with open(out,"w",newline="\n") as f:
  f.write("/* generated by tools/gen_detour.py -- content-signature hub detection */\n")
  f.write("#ifndef WH_DETOUR_C_H\n#define WH_DETOUR_C_H\n#include <stdint.h>\n\n")
  f.write(carr("WH_C_DET",det)+"\n"); f.write(carr("WH_C_MATCH",mat)+"\n")
  f.write(carr("WH_C_SIZE",sz)+"\n"); f.write(carr("WH_C_DATA",da)+"\n"); f.write(carr("WH_C_DTOR",dt)+"\n")
  f.write(carr("WH_C_BSIZE",bsz)+"\n\n")
  f.write(f"#define WH_C_SHARED {one(det,0xAAAAAAAAAAAAAAAA)}\n")
  f.write(f"#define WH_C_URL {one(det,0xBBBBBBBBBBBBBBBB)}\n")
  f.write(f"#define WH_C_ORIG_A {DET_ORIG[0]}\n#define WH_C_ORIG_B {DET_ORIG[1]}\n")
  f.write(f"#define WH_C_BRIDGE {one(det,0xEEEEEEEEEEEEEEEE)}\n")
  f.write(f"#define WH_C_MATCHFN {one(det,0x9999999999999999)}\n")
  f.write(f"#define WH_C_CTR_A {DET_CTR[0]}\n#define WH_C_CTR_B {DET_CTR[1]}\n#define WH_C_CTR_C {DET_CTR[2]}\n#define WH_C_CTR_D {DET_CTR[3]}\n")
  f.write(f"#define WH_M_NEEDLE {one(mat,0x4E4E4E4E4E4E4E4E)}\n")
  f.write(f"#define WH_M_DELTA {one(mat,0xDE1DDE1DDE1DDE1D)}\n")
  f.write(f"#define WH_M_SELECT {one(mat,0x5E155E155E155E15)}\n")
  f.write(f"#define WH_M_BSIZE {one(mat,0xB5B5B5B5B5B5B5B5)}\n")
  f.write(f"#define WH_M_UNMATCH {one(mat,0x7A7A7A7A7A7A7A7A)}\n")
  f.write(f"#define WH_C_SZIMM {one(sz,0xDDDDDDDDDDDDDDDD)}\n")
  f.write(f"#define WH_C_DAIMM {one(da,0xEEEEEEEEEEEEEEEE)}\n")
  f.write('#define WH_NEEDLE "widget:customTemplates"\n')
  f.write(f"#define WH_NEEDLE_LEN {NEEDLE_LEN}\n")
  f.write("\n#endif\n")
print(f"wrote {out}: detour={len(det)}B match={len(mat)}B")
