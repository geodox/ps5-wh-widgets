// Payload Monitor - live non-stock payload list from ps5-payload-manager (:8084)
// Drop-in Welcome Hub widget. No import/require. Gets RN primitives from wh.
//   X on the tile   opens a page to hide payloads that always run (kept in
//                   props.storage); a hidden payload that stops running comes
//                   back with a red dot
//   games           a game's process (eboot.bin) shows the game's title from
//                   wh.useGame(); the "Show games" setting hides it
//   system          Sony's own processes are left out unless "Show system
//                   processes" is on
//   dots            green payload, blue game, grey system process, red hidden
//                   payload that is not running
(function (wh) {
  var React = wh.React;
  var View = wh.View;
  var ce = React.createElement;
  var useState = React.useState;
  var useEffect = React.useEffect;
  var useRef = React.useRef;

  var PROCS_URL = 'http://127.0.0.1:8084/processes_list';
  var HIDDEN_KEY = 'hidden';      // props.storage: array of hidden process names
  var GAME_PROC = 'eboot.bin';    // the process name every game runs under

  // Sony/system processes, left out unless the "Show system processes" setting is on.
  var STOCK = {
    kernel: 1, intr: 1, idle: 1, usb: 1, cam: 1, geom: 1, audit: 1,
    pagedaemon: 1, localpagedaemon: 1, rand_harvestq: 1, bufdaemon: 1,
    syncer: 1, vnlru: 1,
    'mini-syscore.elf': 1, 'AgcCompositor.elf': 1, 'orbis_audiod.elf': 1,
    'webrtc_daemon.self': 1, 'fs_cleaner.elf': 1
  };
  function isSystem(p) {
    var nm = String(p.name || '');
    return nm.indexOf('Sce') === 0 || STOCK[nm] === 1; // Sony-prefixed or listed
  }
  function isGame(p) { return p.name === GAME_PROC; }
  var DOT = { missing: '#ef4444', game: '#60a5fa', system: '#9ca3af', payload: '#16a34a' };

  // The names a user can hide: running payloads (not games), one entry per name.
  function hideableNames(procs) {
    var seen = {}, out = [];
    (procs || []).forEach(function (p) {
      var nm = String(p.name || '');
      if (nm && !isGame(p) && !seen[nm]) { seen[nm] = 1; out.push(nm); }
    });
    return out;
  }

  function readHidden(storage) {
    if (!storage) return Promise.resolve([]);
    return storage.get(HIDDEN_KEY, []).then(function (h) {
      return Array.isArray(h) ? h.filter(function (x) { return typeof x === 'string'; }) : [];
    });
  }

  function PayloadMonitor(props) {
    var procState = useState(null);
    var procs = procState[0];
    var setProcs = procState[1];
    var errState = useState(null);
    var err = errState[0];
    var setErr = errState[1];
    var hidState = useState([]);
    var hiddenList = hidState[0];
    var setHidden = hidState[1];
    var mounted = useRef(true);
    var namesRef = useRef([]);
    // The running game's title, for the eboot.bin row (null on older loaders).
    var game = wh.useGame ? wh.useGame() : null;
    // Poll only while the tiles can be seen: a page, Settings or the screensaver on
    // top sets props.hubVisible to false (older loaders leave it undefined).
    var hubVisible = props.hubVisible !== false;
    var storage = props.storage;

    useEffect(function () {
      if (!hubVisible) return;
      mounted.current = true;
      function load() {
        try {
          fetch(PROCS_URL, { headers: { Accept: 'application/json' } })
            .then(function (r) { return r.json(); })
            .then(function (d) {
              if (!mounted.current) return;
              var list = (d && Array.isArray(d.processes)) ? d.processes : [];
              setProcs(list);   // filtered and sorted at render from props.settings
              setErr(null);
            })
            .catch(function (e) {
              if (mounted.current) setErr((e && e.message) || 'fetch failed');
            });
          // Re-read the hidden list too: the page changes it while the tile is mounted.
          readHidden(storage).then(function (h) {
            if (!mounted.current) return;
            setHidden(function (old) { return old.join('\n') === h.join('\n') ? old : h; });
          }, function () {});
        } catch (e) {
          if (mounted.current) setErr('err');
        }
      }
      load();
      var id = setInterval(load, 3000);
      return function () { mounted.current = false; clearInterval(id); };
    }, [hubVisible]);

    // Settings (config.json "settings" -> props.settings; menu on the Options button).
    var set = props.settings || {};
    var showPid = set.showPid === true;
    var showGames = set.showGames !== false;
    var showSystem = set.showSystem === true;
    var listed = procs ? procs.filter(function (p) { return showSystem || !isSystem(p); }) : null;

    namesRef.current = hideableNames(listed);
    // X: choose which payloads to hide (no pages in the Control Center).
    wh.onPressed(wh.Button.Cross, function () {
      if (props.openPage) props.openPage({ names: namesRef.current });
    });

    // Tile size comes from the grid (L1/R1 resize in edit mode): fill the given
    // height and show as many rows as fit (padding 32 + header 38, ~30px per row).
    var W = (props && props.width) || 504;
    var H = (props && props.height) || 152;
    // padding 32 + stock title row 40 + gap 8. Short tiles (DEFAULT) use compact
    // 24px rows with size-18 names so 3 rows fit; taller tiles use 32px rows.
    var COMPACT = H < 300;
    var ROW_H = COMPACT ? 24 : 32;
    var maxRows = Math.max(1, Math.floor((H - 32 - 48) / ROW_H));

    // Stock text: wh.Label = hub Text (size 21, theme color, font scaling capped);
    // secondary info is dimmed with opacity rather than a custom color.
    var Label = wh.Label;
    var DIM = { opacity: 0.6 };
    var SMALL = { fontSize: 18 };   // FontSizePS.Size3XSmall

    var gameTitle = (game && game.running && (game.name || game.titleId)) || 'Game';
    function label(p) { return isGame(p) ? gameTitle : String(p.name || '?'); }

    // Rows: hidden payloads that are not running (red dot, first so they are
    // noticed), then the shown payloads in the chosen order.
    var hidden = {};
    hiddenList.forEach(function (n) { hidden[n] = 1; });
    var items = null;
    if (listed) {
      var running = {};
      procs.forEach(function (p) { running[p.name] = 1; });
      var missing = hiddenList.filter(function (n) { return !running[n]; })
        .map(function (n) { return { name: n, missing: true }; });
      var shown = listed.filter(function (p) {
        if (isGame(p)) return showGames;
        return !hidden[p.name];
      });
      shown.sort(set.sort === 'name'
        ? function (a, b) { return label(a).localeCompare(label(b)); }
        : function (a, b) { return (b.memory || 0) - (a.memory || 0); });
      items = missing.concat(shown);
    }

    // A list longer than the tile is shown a page at a time (wh.usePages): the page
    // turns by itself every 6 s, and L1 / R1 turn it while the tile is focused.
    // Older loaders without usePages get a "+N more" last row instead.
    var count = items ? items.length : 0;
    var pager = wh.usePages ? wh.usePages(count, maxRows) : null;

    var rows = [];
    if (items) {
      var from = pager ? pager.first : 0;
      var end = pager ? pager.end : (items.length > maxRows ? maxRows - 1 : items.length);
      for (var i = from; i < end; i++) {
        var p = items[i];
        // Payload Manager's is_daemon does not tell payloads apart (a renamed payload
        // or a homebrew app reads false), so the dot comes from the name.
        var dot = p.missing ? DOT.missing : isGame(p) ? DOT.game : isSystem(p) ? DOT.system : DOT.payload;
        rows.push(
          ce(View, {
            key: p.missing ? 'm:' + p.name : String(p.pid || i),
            style: { flexDirection: 'row', alignItems: 'center', height: ROW_H }
          },
            ce(View, { style: { width: 10, height: 10, borderRadius: 5, backgroundColor: dot, marginRight: 10 } }),
            ce(Label, { style: COMPACT ? [SMALL, { flex: 1 }] : { flex: 1 }, numberOfLines: 1 }, label(p)),
            p.missing
              ? ce(Label, { style: [SMALL, DIM] }, 'not running')
              : [
                  showPid ? ce(Label, { key: 'pid', style: [SMALL, DIM, { marginRight: 12 }] }, String(p.pid)) : null,
                  ce(Label, { key: 'mem', style: [SMALL, DIM, { minWidth: 72, textAlign: 'right' }] }, (p.memory != null ? ((Math.round(p.memory * 10) / 10) + ' MB') : ''))
                ]
          )
        );
      }
      var more = pager ? 0 : items.length - end;
      if (more > 0) {
        rows.push(
          ce(View, { key: '__more', style: { flexDirection: 'row', alignItems: 'center', height: ROW_H } },
            ce(View, { style: { width: 10, marginRight: 10 } }),
            ce(Label, { style: [SMALL, DIM] }, '+' + more + ' more' + (end ? '' : ' running'))
          )
        );
      }
    }

    var body;
    if (err && !procs) {
      body = ce(Label, { style: DIM, numberOfLines: 2 }, 'Error: ' + err);
    } else if (!items) {
      body = ce(Label, { style: DIM }, 'Loading...');
    } else if (!items.length) {
      body = ce(Label, { style: DIM }, hiddenList.length ? 'Only hidden payloads running' : 'No payloads running');
    } else {
      body = ce(View, null, rows);
    }

    // Stock title row: 40px white glyph + bold 21 title + right-aligned badge.
    // iconId = 'wh:payload-monitor': the payload manager icon as a white glyph
    // (config.json "glyph": "glyph.png", served by the framework's asset server).
    var cfg = (props && props.config) || {};
    var badge = !items ? null : ((pager && pager.label) || (count + ' running'));
    var header = ce(wh.Title, { iconId: cfg.iconId, badge: badge, style: { marginBottom: 8 } }, 'Payload Monitor');

    // The stock frame draws the tile mat and the focus highlight, so the content
    // sits on a transparent view.
    return ce(View, { style: { width: W, height: H, padding: 16 } }, header, body);
  }

  // Page: one switch per payload; off hides it from the tile. Hidden payloads that
  // are not running are listed too, so they can be shown again.
  var M = wh.MenuListItemPS;
  function HidePage(props) {
    var st = useState(null), hiddenList = st[0], setHidden = st[1];
    // Rows re-render only when their own value changes, so a row's onValueChange can
    // be older than the last toggle: it reads the current list from this ref.
    var hiddenRef = useRef([]);
    useEffect(function () {
      readHidden(props.storage).then(function (h) { hiddenRef.current = h; setHidden(h); },
        function () { setHidden([]); });
    }, []);

    var names = (props.params && props.params.names) || [];
    var rows = React.useMemo(function () {
      if (!hiddenList) return [];
      var running = {}, out = [];
      names.forEach(function (n) { running[n] = 1; });
      var all = names.concat(hiddenList.filter(function (n) { return !running[n]; }));
      all.sort(function (a, b) { return a.localeCompare(b); });
      all.forEach(function (n) {
        out.push({ name: n, shown: hiddenList.indexOf(n) < 0, running: !!running[n] });
      });
      out.push({ close: true });
      return out;
    }, [hiddenList]);

    function toggle(name, shown) {
      var next = hiddenRef.current.filter(function (n) { return n !== name; });
      if (!shown) next.push(name);
      hiddenRef.current = next;
      setHidden(next);
      if (props.storage) props.storage.set(HIDDEN_KEY, next);
    }
    function renderItem(row) {
      if (row.close) return ce(M.Button, { label: 'Done', description: 'Circle also closes', onPress: props.close });
      return ce(M.Switch, {
        label: row.name,
        description: row.shown ? (row.running ? 'Shown' : 'Shown, not running')
          : (row.running ? 'Hidden' : 'Hidden; shows with a red dot while it is not running'),
        value: row.shown,
        onValueChange: function (v) { toggle(row.name, v); }
      });
    }

    return ce(View, { style: { width: '100%', height: '100%', alignItems: 'center', justifyContent: 'center' } },
      ce(View, { style: { width: 1500, height: 918, marginTop: 162 } },
        ce(wh.Label, { style: { fontSize: wh.FontSizePS.Size2XLarge } }, 'Payloads to show'),
        hiddenList
          ? ce(wh.List, { data: rows, renderItem: renderItem, style: { flex: 1, width: '100%', marginVertical: 40 } })
          : ce(wh.Label, { style: { opacity: 0.6, marginTop: 40 } }, 'Loading...')));
  }

  wh.register(PayloadMonitor, { hints: { enter: 'Hide payloads' } });
  if (wh.registerPage) wh.registerPage(HidePage);
})(globalThis.__wh);
