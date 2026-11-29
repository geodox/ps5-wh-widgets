"""Dump the decrypted Control Center HBC bundle from a live console over ps5debug-NG.

The Control Center (PS button) panel finds the card strand by its export name, so a
new firmware usually needs no change; this dump is what lets the maintainer confirm
that (tools/hub_index.js --app cc) or fix it. It reads only; it never writes to the
console.

Requirements on the console:
  - ps5debug-NG running (port 744) -- the same homebrew loader that runs elfldr.
  - Nothing else: the Control Center bundle is resident in SceShellUI from boot.
    The wh payload does not change the bundle's bytes, so it may be loaded or not.

Usage:
  python scripts/dump_cc.py [--host <ip>] [--out <dir>]

The console address comes from --host or $WH_HOST (see scripts/ps5dbg.py).
"""
import hashlib
import os
import struct
import sys

from dump_hub import HBC_MAGIC, HBC_VER, FLEN_OFF, MAX_REGION, _host, _opt, scan_region, read_all
from ps5dbg import PS5Dbg, DbgError

# Only the Control Center bundle has both (the SCE_RNPS_CONTROL_CENTER_* error codes
# also appear in Home UI and another app). The second is the export the loader needs.
CC_NEEDLES = [b"pscontrolcenter:action-cards-host", b"ActionCarouselContainer"]
MIN_LEN = 0x200000                              # 2 MB  -- below this is not the Control Center
MAX_LEN = 0x1000000                             # 16 MB -- above this is not the Control Center (13.20: 6.2 MB)


def find_cc(d, pid):
    """Return (addr, fileLength) for the Control Center bundle, or (None, None)."""
    for m in d.maps(pid):
        if not (m["prot"] & 1):                 # must be readable
            continue
        size = m["end"] - m["start"]
        if size < MIN_LEN or size > MAX_REGION:
            continue
        for hit in scan_region(d, pid, m["start"], m["end"]):
            hdr = d.read(pid, hit, FLEN_OFF + 4)
            if struct.unpack("<I", hdr[8:12])[0] != HBC_VER:
                continue
            flen = struct.unpack("<I", hdr[FLEN_OFF:FLEN_OFF + 4])[0]
            if not (MIN_LEN <= flen <= MAX_LEN) or hit + flen > m["end"]:
                continue
            # Cheap server-side confirm: are the Control Center needles inside this bundle?
            if all(d.scan_aob_multi(pid, hit, flen, CC_NEEDLES)):
                return hit, flen
    return None, None


def main(argv):
    host = _host(argv)
    out_dir = _opt(argv, "--out", ".")
    d = PS5Dbg(host)
    try:
        fw = d.fw()                             # e.g. 1320 == FW 13.20
        pid = d.find_pid("SceShellUI")
        print(f"console fw={fw // 100}.{fw % 100:02d}  SceShellUI pid={pid}")
        addr, flen = find_cc(d, pid)
        if addr is None:
            print("Control Center bundle not found. Open the Control Center (PS button) once, "
                  "then run this again.", file=sys.stderr)
            return 1
        print(f"Control Center bundle @ {addr:#x}  fileLength={flen} ({flen / 1048576:.2f} MB); reading...")
        data = read_all(d, pid, addr, flen)
        if len(data) != flen or data[:8] != HBC_MAGIC:
            print(f"read-back mismatch (got {len(data)} bytes); aborting.", file=sys.stderr)
            return 1
        sha = hashlib.sha1(data).hexdigest()
        name = f"cc_fw{fw:04d}_{sha[:12]}.hbc"
        path = os.path.join(out_dir, name)
        with open(path, "wb") as f:
            f.write(data)
        print(f"wrote {path}  ({len(data)} bytes, sha1 {sha})")
        print("Send this file to the maintainer to check Control Center support for this firmware.")
        return 0
    except DbgError as e:
        print(f"ps5debug error: {e}", file=sys.stderr)
        return 1
    finally:
        d.close()


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
