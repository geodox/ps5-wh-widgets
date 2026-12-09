# Troubleshooting

Everything that can stop a widget loading is written to
**`/data/wh-widgets/wh.log`** (rotates to `wh.log.1` at 256 KB). Read the end of
it with:

```
python scripts/whctl.py --host <console-ip> log
```

When the log rotates, the new `wh.log` starts with the payload version, firmware
and hub lines again, so the current file is always enough for a bug report.

To get the log without a PC, open `http://<console-ip>:8098/wh.log` in any
browser on your network, or press **Download log** in the Widget Store page
(`http://<console-ip>:8098/`). Attach that file to bug reports.

| tag | written by | examples |
|---|---|---|
| `[installer]` | the payload | each install step; `start fw=13600007 delta=...`; `no shipped hub patch for FW 13.50 (shipped: 11.20, 11.40, 11.60, 13.20, 13.40, 13.60); the hub is patched on the console when it opens`; `skip <folder>: config.json missing`; `glyph file x.png not found`; `install failed (rc=13): evaluateJavaScript prologue mismatch (unsupported firmware?)` |
| `[hub]` | the loader inside the hub | `loader ready in the hub runtime`, `hub registered 2 widget(s) [...]`, `edit list title set ...`, glyph images that failed and fell back |
| `[widget:<id>]` | the loader / your widget | `loaded (size 1, glyph glyph.png)`, `not loaded: widget.js ran but never called wh.register(Component)`, `render error (tile hidden): <message> \| <stack>` |
| `[assets]` | the asset server | refused requests with the reason (`file not found`, `not a .png/.jpg image`), server handoffs |

## Log from your widget

```js
var log = wh.logger('my-widget');      // lines tagged [widget:my-widget]
log('fetched ' + items.length + ' items');
```

Lines are queued and sent by the loader shortly after; at most 120 lines/minute
are kept.

## Syntax errors

Syntax errors can't be logged: one syntax error stops the whole widget prelude
from compiling. `whctl deploy` checks every widget first - valid `config.json`
with an `id`, `widget.js` syntax (`node --check`), glyph file present - and skips
broken ones with the exact error. Use `--force` to upload anyway.

## New widget code needs a new hub runtime

The payload watches `config.json` / `widget.js`, swaps the new widget set into
the running shell about six seconds after a change settles, and **automatically
reloads the embedded Welcome Hub** so the new runtime picks it up immediately (no
sign-out or ShellUI restart).

If you ever need to reload manually:

1. Use **Welcome Hub Settings → Reload Welcome Hub** (or `GET http://127.0.0.1:8098/__reload`).
2. **Sign out and back in** also starts a fresh hub runtime as a fallback.
3. Leaving the hub and coming back does **not** reload it - that runtime is kept.

`wh.log` shows the handoff: `widget sources stable for 5s ... refreshing prelude in
place`, `INSTALLED slot2->... (reload, bridge reused)`, `hub reload (widget-refresh): rc=0,0,0`,
then `loader ready in the hub runtime (vendor ok, icons wrapped)`.

Changes to `framework/loader.js` itself (or a new payload build) take the same
route: install without `--race` and the Welcome Hub reloads automatically.

```
python scripts/whctl.py --host <console-ip> install out/wh_bridge.elf
```

`--race` SIGKILLs ShellUI and installs the moment the respawned process maps
libhermes - keep it as a recovery hatch for a wedged shell, not the normal path.

## Firmware or hub build without a shipped patch

The payload carries hub patches for the firmwares it was tested on. On any other
firmware it logs `no shipped hub patch for FW x.yy`, installs anyway and patches
the hub on the console (below). If the hook point is not found on that firmware,
the install stops with `rc=13` and changes nothing. To help add your firmware,
see [Help support your firmware](../../README.md#help-support-your-firmware).

Consoles on one firmware can run different hub builds: the built-in one, or a
newer one the console downloaded. Each install logs both:

```text
[installer] hub in use (over-the-air): 13.3.0+14523 ota commit ed231ccc070d (/mnt/rnps/apps/NPXS40063), HBC 3561324 B: size matches hub build 1/1
[installer] hub built in (not used): 13.0.0+13962 release commit 494255f1af84 (/system_ex/rnps/apps/NPXS40063), HBC 3541632 B: no delta for this size (patched on the console when the hub opens)
```

`no delta for this size` on the `in use` line means this payload ships no patch
for your hub, so the console makes one. The first time the hub opens it runs
stock, the console shows `WHBridge: new Welcome Hub build / Patching it on the
console...`, then `Welcome Hub patched on this console` and the hub reloads with
widgets. The patch is saved in `/data/wh-widgets/hubs/` and used from the next
payload start on (`size matches hub build N/N (patched on this console)`). A new
payload version rebuilds it once. `wh.log` has the steps under `[hubpatch]`.

If the console shows `this Welcome Hub build could not be patched`, the hub stays
stock. `wh.log` says why (`hub patch failed: ...`), usually a hooked function
that changed in that build. Report it with that line, your
`[installer] start fw=...` line and both `hub` lines.

## Widgets paused after a ShellUI restart

If ShellUI (the console's home screen) restarts within a minute of an install, the
payload assumes the install may have caused it and stops touching ShellUI: no
reinstall and no widget refresh. A second crash soon after the first can reboot
the console. The console shows `WHBridge: ShellUI restarted right after install`,
and `wh.log` has a `crash-loop guard` line. Widgets come back the next time you
send the payload. Restarts made by `whctl reload` / `install --race` do not count.

## Widget does not appear

1. Check `[installer]` for `skip <folder>`, an unsupported firmware, or an install
   failure.
2. Check `[widget:<id>]` for `not loaded` - usually `wh.register` was never called,
   or the file threw while evaluating.
3. Check the folder name matches `config.json`'s `id` and is not a
   [reserved stock id](config.md#reserved-stock-ids).
4. Use **Welcome Hub Settings → Reload Welcome Hub** (or sign out and back in) if
   the automatic reload did not trigger.

## Render errors

A bad render only breaks that one tile. `[widget:<id>] render error (tile hidden)`
includes the message and stack; fix the component and reload the hub.

## Wrong tile size

Set `size` in `config.json` for the starting size, and use `props.width` /
`props.height` for the live box. L1/R1 in edit mode only steps
DEFAULT -> LARGE -> FULL; XL comes from the layout (see
[sizes and layout](sizes-and-layout.md#xl-via-the-layout)).
