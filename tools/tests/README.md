# Native tests

`match_test.c` runs the generated detour helper `WH_C_MATCH` (framework/wh_detour.h)
natively against the real hub + bridge + delta, with a fake `jsi::Buffer`. It checks:
small buffer ignored, hub buffer rebuilt byte-exact from the delta then swapped
(other hubs' deltas ahead of it in the chain skipped, its hub index digit and bridge
size stored), second hit not rebuilt, and source-hash / size mismatch -> no swap
(counter bumped, the hub's data pointer and size recorded for the payload).

The original hub bundle is **not** in this repo. Dump the stock hub for your
firmware with `scripts/dump_hub.py` and pass it as the first argument, with that
firmware's map from `tools/fidmaps/`; all three inputs are read-only.

    node tools/build_bridge_hbc.js <orig.hbc> tools/fidmaps/fw<NNNN>.json out/bridge.hbc
    node tools/make_delta.js       <orig.hbc> out/bridge.hbc out/bridge.delta
    python tools/gen_detour.py     framework/wh_detour.h
    mkdir -p out
    gcc -O1 -o out/match_test tools/tests/match_test.c -Iframework
    out/match_test <orig.hbc> out/bridge.hbc out/bridge.delta [out/deltas/<other>.delta ...]   # -> "ALL OK"

## On-console hub patcher

`hubpatch_test.c` runs `framework/hubpatch.c` (the patcher the payload uses for a
hub build no shipped delta covers) natively on a hub dump. `hubpatch_test.js`
runs it on every dump that has a map in `tools/fidmaps/` and compares with the PC
tools: the same functions as the map, the same module ids as
`out/deltas/deltas.h` and a delta byte-identical to `out/deltas/<map>.delta`
(run `node tools/build_deltas.js` first). Each run also checks that a corrupted
hub is refused. `--fuzz N` corrupts the parsed areas N times, re-signs the footer
and builds; build it with sanitizers so any out-of-bounds access fails the run.

    gcc -O2 -g -fsanitize=address,undefined -fno-sanitize-recover=all \
        -o out/hubpatch_test tools/tests/hubpatch_test.c framework/hubpatch.c -Iframework
    node tools/tests/hubpatch_test.js                      # -> "ALL OK" (runs it through WSL on Windows)
    out/hubpatch_test --fuzz 60 <hub.hbc>                  # -> "no crash"
