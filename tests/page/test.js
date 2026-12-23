'use strict';
// Page-logic checks for the Downloads table (chunks B1, B2, C, D, G, H and I: the table, sorting,
// column widths, keys and the treegrid ARIA, every file of a folder by subscription, the filter, Go
// to running, the performance numbers, a file's priority in its folder, the status bar's total and
// its graph, the MiB/s box and its confirmation, Waiting files, opening finished files, the split's
// grip and the head's free space; uploads in the window and drops from Explorer, UPLOADS.md chunks 3
// and 4; Settings → Appearance; Browse's changes on a server; Quick access's pinned folders and the
// address field's error, PINS.md chunk 2; Settings' categories and Find a setting, SETTINGS.md chunk
// 1; Settings → Connection, the server form's Connection group and auto-retry's rows, chunk 2a;
// Settings → Logging, chunk 4; Settings → Language, Updates' last check and About, chunk 5; a removed
// server's Save to and the save-to rules taken from the backend, SAVETO.md chunk 1a; making save-to
// rules in Browse's menus and Settings → Transfers, chunk 2a; where downloads go by them, shown in the
// Save to field and sent, chunk 2b; a click on Browse's blank part picking nothing, as in Explorer;
// the queue's end in the window: the Downloads head's choice, the countdown and Keep the PC awake,
// AFTER-DOWNLOAD.md chunk 4b; When done per download: the rows' submenu, the Move on the row and its
// question, chunk 7b; the message strips' ×; Browse's selection by key, the tick strip and the
// ticking state, SELECTION.md chunk 1a, with its case table; its keys, Clear, the Undo line and
// Ctrl+Z, the right-click target and the results' Folder link, chunk 1b; the Downloads table's
// Ctrl+Z, Esc and blank part with the head's Undo, Ctrl+Shift+click and the double-click, chunk 2;
// drag to tick down Browse's tick strips, chunk 3), run in headless Edge by run_page_test.ps1.
const out = [];
window.pageTestOut = out; // read by run_page_test.ps1 when test.js never finishes, to name where it stopped
let failed = 0;
function check(name, got, want) {
  const ok = JSON.stringify(got) === JSON.stringify(want);
  if (!ok) failed++;
  out.push(`${ok ? 'PASS' : 'FAIL'} ${name}${ok ? '' : `: got ${JSON.stringify(got)}, want ${JSON.stringify(want)}`}`);
}
const sent = [];
// Capture what the page sends.
const realSend = send;
// eslint-disable-next-line no-global-assign
send = (m) => sent.push(m);

const tick = () => new Promise((r) => setTimeout(r, 0));
const frame = () => new Promise((r) => requestAnimationFrame(() => r()));

// Browse's picks as a check sets them (SELECTION.md 3.16): rows by index, in Explorer's state (as
// if picked with Ctrl) unless `ticking`; the anchor on the last of them. `pickedNow()`: the ticked
// rows' indexes, in the list's order.
const setPicks = (idx, ticking = false) => {
  const keys = new Set(idx.map((i) => rowKey(state.hits[i])));
  picksSet(keys, { ticking, anchor: idx.length ? rowKey(state.hits[idx[idx.length - 1]]) : state.picks.anchor });
};
const pickedNow = () => state.hits.flatMap((h, i) => (state.picks.keys.has(rowKey(h)) ? [i] : []));

// The server form's Save, and the end of the host's work on it.
const saveForm = () => {
  submitForm();
  onSettingsBusy({ type: 'settingsBusy', busy: false });
};

(async () => {
try {
  // formats
  check('fmtPct 99.6 rounds down', fmtPct(996, 1000), '99%');
  check('fmtPct 29', fmtPct(29, 100), '29%');
  check('fmtPct full', fmtPct(100, 100), '100%');
  check('fmtPct over', fmtPct(120, 100), '100%');
  check('fmtClock m:ss', fmtClock(312), '5:12');
  check('fmtClock h:mm:ss', fmtClock(3912), '1:05:12');
  check('fmtClock >99 h', fmtClock(100 * 3600), '>99 h');
  check('fmtClock 99:59:59', fmtClock(100 * 3600 - 1), '99:59:59');
  check('fmtClock null', fmtClock(null), '');
  check('fmtSpeed', fmtSpeed(12.3 * 1048576), '12.3 MiB/s');
  check('fmtSpeed bytes', fmtSpeed(512.4), '512 B/s');
  check('fmtSizePair', fmtSizePair(85.7 * 1048576, 8 * 1073741824), '85.7 MiB / 8.0 GiB');
  check('fmtMiBps kept', fmtMiBps(5), '5 MiB/s');
  check('narrow needs', DL_NEED, [1096, 1024, 932, 840]);
  // Settings opens on Servers the first time (SETTINGS.md 3.1), before any check below moves it.
  check('settings: Servers at first', [settings.page, $('#tab-servers').getAttribute('aria-selected'), $('#page-servers').hidden], ['servers', 'true', false]);

  const folder = (over) => ({
    id: 1, remote: 'Main', mode: 'folder', path: '/tmp/grab-x/f', name: 'f', dest: 'C:\\D', local: 'C:\\D\\f',
    status: 'running', bytes: 1000, total: 4000, speed: 2 * 1048576, eta: 312, connections: 4, note: '', error: '',
    priority: 'normal', files: { total: 10, queued: 3, running: 2, paused: 0, done: 4, failed: 0, skipped: 1 },
    children: [
      { path: 'a.bin', local: 'a.bin', status: 'running', bytes: 100, size: 400, speed: 1048576, eta: 30, error: '' },
      { path: 'b.bin', local: 'b.bin', status: 'queued', bytes: 0, size: 400, speed: 0, eta: null, error: '' },
      { path: 'c.bin', local: 'c.bin', status: 'paused', bytes: 50, size: 400, speed: 0, eta: null, error: '' },
      { path: 'd.bin', local: 'd.bin', status: 'failed', bytes: 0, size: 400, speed: 0, eta: null, error: 'no such file' },
    ],
    moreQueued: 2, ...over,
  });
  const file = (id, over) => ({ id, remote: 'Main', mode: 'file', path: `/tmp/x${id}.bin`, name: `x${id}.bin`, dest: 'C:\\D',
    local: `C:\\D\\x${id}.bin`, status: 'queued', bytes: 0, total: 0, speed: 0, eta: null, connections: 0, note: '', error: '',
    priority: 'normal', position: id, ...over });
  // A folder's files as the backend sends them to the open folder's watch (6.3): 'files', then
  // 'fileDelta' rows [index, status, bytes, speed, eta, priority, error, verified].
  const kidRow = (c) => [c.path, c.size, FS[c.status], c.bytes, 2, c.local ?? null, c.error || null, c.verified ? 1 : 0, c.named ? 1 : 0];
  const feed = (id, list = folder().children, gen = 1) => onFiles({ type: 'files', id, gen, from: 0, total: list.length, rows: list.map(kidRow) });
  const delta = (id, rows, gen = 1) => { onFileDelta({ type: 'fileDelta', id, gen, rows }); refreshFiles(); };
  const rowOf = (key) => dlRow(dlIndexOf(key));
  const selKeys = () => [...dl.sel, ...(dl.fsel ? [...dl.fsel.on].flatMap((x, i) => (x ? [`f${dl.fsel.id}:${i}`] : [])) : [])].sort();
  const keys = () => Array.from({ length: dl.n }, (_, i) => dlRow(i).key);

  // words and slots
  check('word running', dlView(folder()).word, 'Downloading');
  check('word listing', dlView(folder({ phase: 'listing' })).word, 'Listing');
  check('word checking', dlView(folder({ phase: 'checking' })).word, 'Checking');
  check('word verifying count', [dlView(folder({ phase: 'verifying', verified: { done: 12, total: 40 } })).word,
    dlView(folder({ phase: 'verifying', verified: { done: 12, total: 40 } })).count], ['Verifying', '12/40']);
  check('phase ignored unless running', dlView(folder({ status: 'paused', phase: 'listing' })).word, 'Paused');
  check('queued #2', dlView(file(2, { position: 2 })).word, 'Queued #2');
  check('folder count', dlView(folder()).count, '4/9');
  check('folder pct', [dlView(folder()).pct, dlView(folder()).frac], ['25%', 0.25]);
  check('folder size pair', dlView(folder()).size, `${fmtSize(1000)} / ${fmtSize(4000)}`);
  check('speed eta', [dlView(folder()).speed, dlView(folder()).eta], ['2.0 MiB/s', '5:12']);
  check('unknown size', [dlView(file(3)).pct, dlView(file(3)).size], ['-', '']);
  check('done full', [dlView(file(3, { status: 'done', total: 10, bytes: 10 })).pct, dlView(file(3, { status: 'done', total: 10, bytes: 10 })).size], ['100%', '10 B']);
  check('marker ok', dlView(file(3, { status: 'done', check: 'ok', note: 'checksum verified (MD5)' })).mark, '✓');
  check('marker warn tip', dlView(file(3, { status: 'done', check: 'warn', note: 'not verified: x' })).markTip, 'not verified: x');
  check('slots queued', dlSlots(file(1)).map((s) => s && s[0]), ['pause', 'cancel']);
  check('slots running', dlSlots(folder()).map((s) => s && s[0]), ['pause', 'cancel']);
  check('slots paused', dlSlots(folder({ status: 'paused' })).map((s) => s && s[0]), ['resume', 'cancel']);
  check('slots failed no bytes', dlSlots(file(1, { status: 'failed' })).map((s) => s && s[1]), ['Retry', 'Cancel']);
  check('slots failed bytes', dlSlots(file(1, { status: 'failed', bytes: 5 })).map((s) => s && s[1]), ['Resume', 'Cancel']);
  check('slots cancelled', dlSlots(file(1, { status: 'cancelled' })).map((s) => s && s[0]), ['retry', null]);
  check('slots done', dlSlots(file(1, { status: 'done' })).map((s) => s && s[0]), ['show', null]);

  const kid = (st, q) => { const c = folder().children.find((x) => x.status === st); return [fileStatus(q, c), fileSlots(c, fileStatus(q, c)).map((s) => s && s[0])]; };
  const fw = (st, over) => { const q = folder(over); const [s, slots] = kid(st, q); return [s.word, !!s.muted, slots]; };
  check('file queued under running', fw('queued'), ['Queued', false, ['pause', 'skip']]);
  check('file running', fw('running'), ['Downloading', false, ['pause', 'skip']]);
  check('file paused by itself', fw('paused'), ['Paused', false, ['resume', 'skip']]);
  check('file failed: Retry and Skip', fw('failed'), ['Failed', false, ['retry', 'skip']]);
  check('file done: Show', fileSlots({ status: 'done' }, fileStatus(folder(), { status: 'done' })).map((x) => x && x[0]), ['show', null]);
  check('file done under a cancelled folder: Show', fileSlots({ status: 'done' }, fileStatus(folder({ status: 'cancelled' }), { status: 'done' })).map((x) => x && x[0]), ['show', null]);
  check('file skipped: none', fileSlots({ status: 'skipped' }, fileStatus(folder(), { status: 'skipped' })).map((x) => x && x[0]), [null, null]);
  check('file skipped for a reason: the word, the reason in its tooltip',
    [fileStatus(folder(), { status: 'skipped', error: 'a folder of that name is there' }), fileStatus(folder(), { status: 'skipped', error: '' })],
    [{ word: 'Skipped', why: 'Skipped: a folder of that name is there' }, { word: 'Skipped' }]);
  check('file failed under a paused folder: Retry', fw('failed', { status: 'paused' }), ['Failed', false, ['retry', 'skip']]);
  check('file queued under paused folder', fw('queued', { status: 'paused' }), ['Paused', true, [null, 'skip']]);
  check('file paused under paused folder', fw('paused', { status: 'paused' }), ['Paused', false, ['resume', 'skip']]);
  check('file queued under failed folder', fw('queued', { status: 'failed', error: '1 file failed' }), ['Stopped', true, [null, 'skip']]);
  check('stopped tip', kid('queued', folder({ status: 'failed', error: 'boom' }))[0].why, 'The folder stopped: boom');
  check('file under cancelled folder', fw('running', { status: 'cancelled' }), ['Cancelled', true, [null, null]]);
  check('paused tip', kid('queued', folder({ status: 'paused' }))[0].why, 'The folder is paused');

  // moves
  state.queue = [file(1), file(2), file(3)];
  check('move up first', moveTarget(1, 'up'), undefined);
  check('move up', moveTarget(2, 'up'), 1);
  check('move down', moveTarget(1, 'down'), 3);
  check('move down to end', moveTarget(2, 'down'), 0);
  check('move down last', moveTarget(3, 'down'), undefined);
  check('move top', moveTarget(3, 'top'), 1);
  check('move bottom', moveTarget(1, 'bottom'), 0);
  check('move bottom last', moveTarget(3, 'bottom'), undefined);

  // the table on data
  state.queue = [file(5, { status: 'failed', error: 'connection lost', bytes: 10, total: 100 }), folder({ unreadable: '1 folder couldn\'t be read: z: permission denied' }), file(6, { status: 'paused', waiting: 'Not enough space on E:. Free some space and Resume, or Resume to download anyway.' })];
  sent.length = 0;
  renderQueue();
  check('an open folder asks for its files', sent.map((m) => `${m.type}:${m.id}`), ['watchFiles:1']);
  check('loading row until they come', keys(), ['d5', 'm5:error', 'd1', 'm1:unreadable', 'm1:loading', 'd6', 'm6:note']);
  feed(1);
  check('row kinds', keys(), ['d5', 'm5:error', 'd1', 'm1:unreadable', 'f1:0', 'f1:1', 'f1:2', 'f1:3', 'd6', 'm6:note']);
  const el = (key) => document.querySelector(`.dl-row[data-key="${CSS.escape(key)}"]`);
  check('error message row', [el('m5:error').querySelector('.c-msg').textContent, el('m5:error').classList.contains('m-error')], ['connection lost', true]);
  check('file row word', el('f1:1').querySelector('.dl-word').textContent, 'Queued');
  check('file row name', el('f1:1').querySelector('.dl-text').textContent, 'b.bin');
  check('pool small', dl.pool.length <= 150, true);

  // Review fixes after B1: counts that fit, plain notes in the tooltip, recycled rows.
  check('fmtCount small', fmtCount(99999), '99999');
  check('fmtCount big rounds down', [fmtCount(177191), fmtCount(176999)], ['177k', '176k']);
  check('count 12345/177191', dlView(folder({ files: { total: 177191, queued: 0, running: 1, paused: 0, done: 12345, failed: 0, skipped: 0 } })).count, '12345/177k');
  check('verifying big count', dlView(folder({ phase: 'verifying', verified: { done: 123456, total: 177191 } })).count, '123k/177k');
  check('paused summary is no message row', dlMessages(folder({ status: 'paused', note: '39 files verified (MD5)' })), []);
  check('paused summary in the tooltip', dlView(folder({ status: 'paused', note: '39 files verified (MD5)' })).statusTip.includes('39 files verified (MD5)'), true);
  check('waiting is a message row', dlMessages(file(9, { status: 'paused', waiting: 'Not enough space' })), ['note']);
  check('m6:note shows waiting', el('m6:note').querySelector('.c-msg').textContent.startsWith('Not enough space on E:.'), true);
  check('row controls not tabbable', [...$('#dl-body').querySelectorAll('button, select')].every((n) => n.tabIndex === -1), true);
  {
    // A short name keeps its full width beside a long destination.
    const long = file(30, { name: 's4.bin', dest: `C:\Users\${'x'.repeat(200)}` });
    const saved = state.queue;
    state.queue = [long];
    renderQueue();
    const t = el('d30').querySelector('.dl-text');
    check('short name not cut', t.scrollWidth <= t.clientWidth, true);
    // Recycling: a freed element loses its data-key and the focus.
    const many = [];
    for (let k = 0; k < 400; ++k) many.push(file(100 + k));
    state.queue = many;
    renderQueue();
    const btn = el('d100').querySelector('.dl-slot button');
    btn.focus();
    const body = $('#dl-body');
    body.scrollTop = 300 * DL_ROW;
    renderDlBody();
    const keys = [...document.querySelectorAll('.dl-row[data-key]')].map((n) => n.dataset.key);
    check('one element per data-key', keys.length === new Set(keys).size, true);
    check('hidden rows have no data-key', document.querySelectorAll('.dl-row[hidden][data-key]').length, 0);
    check('focus leaves a recycled row', document.activeElement === $('#queue'), true);
    body.scrollTop = 0;
    state.queue = saved;
    renderQueue();
  }

  // Fold the folder: kept in queue.json, its files let go; open again, asked for again.
  sent.length = 0;
  el('d1').querySelector('.dl-toggle').click();
  check('folded', keys(), ['d5', 'm5:error', 'd1', 'm1:unreadable', 'd6', 'm6:note']);
  check('fold sent', sent.map((m) => `${m.type}:${m.id}:${m.open}`), ['setExpanded:1:false', 'unwatchFiles:1:undefined']);
  check('its store went', dl.stores.has(1), false);
  sent.length = 0;
  el('d1').querySelector('.dl-toggle').click();
  check('open sent', sent.map((m) => `${m.type}:${m.id}:${m.open}`), ['setExpanded:1:true', 'watchFiles:1:undefined']);
  feed(1);

  // Cells don't move while values change.
  const panel = $('#downloads');
  const rects = () => [...el('d1').querySelectorAll('.c-handle, .c-name, .c-status, .c-progress, .c-size, .c-speed, .c-eta, .c-prio, .c-actions, button, select, .dl-word, .dl-count, .dl-mark, .dl-bar, .dl-pct')]
    .map((n) => { const r = n.getBoundingClientRect(); return [Math.round(r.x * 100) / 100, Math.round(r.width * 100) / 100]; });
  const before = JSON.stringify(rects());
  const buttonBefore = el('d1').querySelector('.dl-slot button');
  let moved = 0;
  for (let k = 0; k < 40; ++k) {
    state.queue = [state.queue[0], folder({ bytes: 1000 + k * 77777, total: 4000000, speed: k * 123456, eta: k * 3700, connections: k % 9,
      files: { total: 5965, queued: 10, running: 2, paused: 0, done: 84 + k * 50, failed: 0, skipped: 2 }, unreadable: 'x' }), state.queue[2]];
    renderQueue();
    if (JSON.stringify(rects()) !== before) moved++;
  }
  check('nothing moves over 40 ticks', moved, 0);
  check('button element kept', el('d1').querySelector('.dl-slot button') === buttonBefore, true);
  check('panel step at this width', panel.dataset.step, String(dl.step));

  // Selection, menu, the new confirmation.
  sent.length = 0;
  selectDl(rowOf('d5'));
  selectDl(rowOf('d6'), { toggle: true });
  check('selection', selKeys(), ['d5', 'd6']);
  check('sel class', [el('d5').classList.contains('sel'), el('m5:error').classList.contains('sel'), el('d1').classList.contains('sel')], [true, true, false]);
  const menu = downloadsMenu(selectedDl().map((r) => dl.byId.get(r.id)));
  check('multi menu labels', menu.filter((m) => m.label).map((m) => m.label), ['Resume 1', 'Retry 1', 'Cancel 2', 'When done', 'High', 'Normal', 'Low', 'Show in folder', 'Copy 2 paths', 'Copy error']);
  // Retry on several rows is one click: one message with all their ids, so one more login where the
  // server refused one (ADD-SERVER.md 5.9); one row's as before.
  {
    const failedRow = (id) => ({ ...dl.byId.get(6), id, status: 'failed', error: 'x' });
    const retries = (qs) => {
      sent.length = 0;
      downloadsMenu(qs).find((m) => m.label && m.label.startsWith('Retry')).act();
      return sent.filter((m) => m.type === 'retryItem');
    };
    const many = retries([failedRow(41), failedRow(42), { ...failedRow(43), status: 'running' }, failedRow(44)]);
    const single = retries([{ ...failedRow(41), bytes: 0 }]);
    check('refused: Retry on several rows sends one message for them all; on one row its id', [many, single],
      [[{ type: 'retryItem', ids: [41, 42, 44] }], [{ type: 'retryItem', id: 41 }]]);
    sent.length = 0;
  }
  menu.find((m) => m.label === 'Cancel 2').act();
  check('multi cancel asks', [$('#modal').hidden, sent.length], [false, 0]);
  closeModal(true);
  check('then cancels both', sent.map((m) => `${m.type}:${m.id}`), ['cancelItem:5', 'cancelItem:6']);
  sent.length = 0;
  selectDl(rowOf('d6'));
  const one = downloadsMenu([dl.byId.get(6)]);
  check('one menu has moves', one.filter((m) => m.label && m.label.startsWith('Move')).map((m) => `${m.label}${m.disabled ? '-' : '+'}`), ['Move up+', 'Move down-', 'Move to top+', 'Move to bottom-']);
  one.find((m) => m.label === 'Cancel').act();
  check('single menu cancel acts at once (no bytes)', sent.map((m) => m.type), ['cancelItem']);
  sent.length = 0;
  deleteSelection(); // Delete on one row without started bytes: at once
  check('delete without bytes acts', [$('#modal').hidden, sent.map((m) => m.type)], [true, ['cancelItem']]);
  sent.length = 0;
  selectDl(rowOf('d5'));
  deleteSelection(); // with started bytes: asks
  check('delete with bytes asks', [$('#modal').hidden, sent.length], [false, 0]);
  closeModal(false);
  check('keep downloading sends nothing', sent.length, 0);

  // files: shift-extends within the folder only
  selectDl(rowOf('f1:0'));
  selectDl(rowOf('f1:3'), { extend: true });
  check('file range', selKeys(), ['f1:0', 'f1:1', 'f1:2', 'f1:3']);
  selectDl(rowOf('d6'), { extend: true });
  check('other scope resets', selKeys(), ['d6']);
  selectDl(rowOf('f1:0'));
  selectDl(rowOf('f1:2'), { toggle: true });
  const fm = dlMenu();
  check('files menu', fm.filter((m) => m.label).map((m) => m.label), ['Pause 1', 'Resume 1', 'Skip 2', 'High', 'Normal', 'Low', 'Show in folder', 'Copy 2 paths']);
  sent.length = 0;
  fm.find((m) => m.label === 'Skip 2').act();
  check('multi skip asks (started bytes)', [$('#modal').hidden, sent.length], [false, 0]);
  closeModal(true);
  check('skips both in one fileAction', sent.map((m) => `${m.type}:${m.id}:${m.gen}:${m.act}:${JSON.stringify(m.ranges)}`), ['fileAction:1:1:skip:[[0,0],[2,2]]']);

  // Drag target: from the row model, past an open folder's files.
  state.queue = [file(1), folder({ id: 2 }), file(3)];
  renderQueue();
  feed(2);
  const body = $('#dl-body');
  const top = body.getBoundingClientRect().top;
  const at = (gap) => { dl.drag = { id: 1, y: top + gap * DL_ROW - body.scrollTop + 2, before: undefined }; dragTarget(); const b = dl.drag.before; dl.drag = null; return b; };
  // rows: d1, d2, f2:0..3, d3
  check('drag rows', keys(), ['d1', 'd2', 'f2:0', 'f2:1', 'f2:2', 'f2:3', 'd3']);
  check('drop above itself: stays', at(0), undefined);
  check('drop just below itself: stays', at(1), undefined);
  check('drop among folder files -> before d3', at(4), 3);
  check('drop at the end', at(9), 0);
  dl.drag = { id: 3, y: top + 1 * DL_ROW + 2, before: undefined }; dragTarget();
  check('drag 3 above folder', dl.drag.before, 2); dl.drag = null;
  $('#dl-drop').hidden = true;

  // Narrow steps by width.
  const steps = {};
  for (const w of [716, 900, 1000, 1250]) {
    panel.style.width = `${w}px`;
    panel.style.flex = 'none';
    updateDlStep();
    renderDlBody();
    steps[w] = [panel.dataset.step, body.scrollWidth === body.clientWidth, $('.dl-head').scrollWidth === $('.dl-head').clientWidth,
      ['c-eta', 'c-speed', 'c-prio'].filter((c) => getComputedStyle(document.querySelector(`.dl-head .${c}`)).display === 'none')];
  }
  out.push(`INFO widths: ${JSON.stringify(steps)} clientWidth@1250=${body.clientWidth}`);
  // The same 40 ticks at each width: cells and buttons keep their x and width.
  state.queue = [file(7, { status: 'running', bytes: 5, total: 100, speed: 9, eta: 5, connections: 2 }), folder({ id: 8 })];
  renderQueue();
  feed(8, folder().children.map((c, k) => (k ? c : { ...c, size: 5000000000 })));
  for (const w of [716, 900, 1000, 1250]) {
    panel.style.width = `${w}px`;
    state.queue = [file(7, { status: 'running', bytes: 5, total: 100, speed: 9, eta: 5, connections: 2 }), folder({ id: 8 })];
    renderQueue();
    const cells = () => JSON.stringify([...document.querySelectorAll('.dl-row[data-key="d8"] > span, .dl-row[data-key="d8"] button, .dl-row[data-key="d8"] select, .dl-row[data-key="d8"] .c-status > span, .dl-row[data-key="d8"] .c-progress > span, .dl-row[data-key="f8:0"] > span, .dl-row[data-key="f8:0"] button')]
      .map((n) => { const r = n.getBoundingClientRect(); return [r.x, r.width]; }));
    const first = cells();
    let moves = 0;
    for (let k = 0; k < 40; ++k) {
      const f = folder({ id: 8, bytes: 1000 + k * 977777, total: 9000000000, speed: k * 1234567, eta: k * 3700 + 1, connections: k % 9,
        files: { total: 177191, queued: 10, running: 2, paused: 0, done: 84 + k * 4321, failed: 0, skipped: 2 } });
      delta(8, [[0, FS.running, k * 9999, k * 99999, k * 77, 2]]);
      state.queue = [file(7, { status: 'running', bytes: 5 + k * 1000, total: 1000000, speed: k * 1000, eta: k, connections: 2 }), f];
      renderQueue();
      if (cells() !== first) moves++;
    }
    check(`nothing moves at ${w}`, moves, 0);
  }
  check('716 compact', steps[716][0], '4');
  check('1250 all', steps[1250][0], '0');
  check('no sideways scroll', Object.values(steps).every((s) => s[1] && s[2]), true);

  // ---- B2: sorting (5.6) --------------------------------------------------------------------
  panel.style.width = '1250px';
  updateDlStep();
  const grid = $('#queue');
  const order = () => dl.top.filter((e) => e.kind === 'dl').map((e) => e.id);
  const lastPrefs = () => { const p = sent.filter((m) => m.type === 'prefs'); return p.length ? p[p.length - 1].downloads : undefined; };
  const head = (k) => document.querySelector(`.dl-head [data-sort="${k}"]`);
  const six = [
    file(1, { name: 'b10.bin', status: 'running', bytes: 50, total: 100, speed: 300, eta: 20, priority: 'low' }),
    file(2, { name: 'b9.bin', status: 'queued', position: 1, total: 400, priority: 'high' }),
    file(3, { name: 'A1.bin', status: 'done', bytes: 900, total: 900 }),
    file(4, { name: 'c.bin', status: 'running', bytes: 10, total: 0, speed: 100, eta: 5 }), // size not known
    file(5, { name: 'b9.bin', status: 'failed', bytes: 0, total: 400, error: 'x' }),       // ties with 2 by name
    file(6, { name: 'd.bin', status: 'running', phase: 'verifying', bytes: 10, total: 100, speed: 50, eta: 1 }),
  ];
  state.queue = six;
  renderQueue();
  check('default order is the queue order', order(), [1, 2, 3, 4, 5, 6]);
  sent.length = 0;
  const cycle = {};
  for (const k of ['name', 'status', 'progress', 'size', 'speed', 'eta', 'priority']) {
    head(k).click();
    const first = [dlSort.dir, order()];
    head(k).click();
    const second = [dlSort.dir, order()];
    head(k).click();
    cycle[k] = [first, second, dlSort.key, order()];
  }
  // Ties (and rows without a value, last both ways) keep the queue order.
  check('name: A to Z naturally, then Z to A', cycle.name, [['asc', [3, 2, 5, 1, 4, 6]], ['desc', [6, 4, 1, 2, 5, 3]], '', [1, 2, 3, 4, 5, 6]]);
  check('status: running first', cycle.status, [['asc', [1, 4, 6, 2, 5, 3]], ['desc', [3, 5, 2, 1, 4, 6]], '', [1, 2, 3, 4, 5, 6]]);
  check('progress: most done first, unknown last', cycle.progress, [['desc', [3, 6, 1, 2, 5, 4]], ['asc', [2, 5, 1, 3, 6, 4]], '', [1, 2, 3, 4, 5, 6]]);
  check('size: largest first, unknown last', cycle.size, [['desc', [3, 2, 5, 1, 6, 4]], ['asc', [1, 6, 2, 5, 3, 4]], '', [1, 2, 3, 4, 5, 6]]);
  check('speed: fastest first, only fetching ones', cycle.speed, [['desc', [1, 4, 2, 3, 5, 6]], ['asc', [4, 1, 2, 3, 5, 6]], '', [1, 2, 3, 4, 5, 6]]);
  check('eta: least first, only fetching ones', cycle.eta, [['asc', [4, 1, 2, 3, 5, 6]], ['desc', [1, 4, 2, 3, 5, 6]], '', [1, 2, 3, 4, 5, 6]]);
  check('priority: High first, finished last', cycle.priority, [['desc', [2, 4, 5, 6, 1, 3]], ['asc', [1, 4, 5, 6, 2, 3]], '', [1, 2, 3, 4, 5, 6]]);
  check('each click saved the whole view', [sent.filter((m) => m.type === 'prefs').length, sent[0].downloads, lastPrefs()],
    [21, { sort: { key: 'name', dir: 'asc' }, widths: {} }, { sort: null, widths: {} }]);
  head('size').click();
  check('arrow, aria-sort, grips', [head('size').dataset.dir, head('size').parentElement.getAttribute('aria-sort'),
    head('size').querySelector('.arrow').textContent, head('name').parentElement.hasAttribute('aria-sort'), panel.classList.contains('sorted')],
  ['desc', 'descending', '▾', false, true]);
  check('grip title while sorted', el('d1').querySelector('.dl-grip').title.startsWith('Dragging works in the queue order'), true);
  const mv = downloadsMenu([dl.byId.get(2)]).filter((m) => m.label && m.label.startsWith('Move'));
  check('moves disabled while sorted', [mv.length, mv.every((m) => m.disabled)], [4, true]);
  sent.length = 0;
  selectDl(rowOf('d2'));
  grid.dispatchEvent(new KeyboardEvent('keydown', { key: 'ArrowUp', altKey: true, bubbles: true, cancelable: true }));
  check('Alt+Up moves nothing while sorted', sent.filter((m) => m.type === 'moveItem').length, 0);
  check('Alt+Up sorted: a note in the Downloads head names the column', [!$('#dl-note').hidden,
    $('#dl-note').textContent.startsWith('Moves follow the queue order: click the Size title'), panel.classList.contains('noting')], [true, true, true]);
  dl.keyAt = -1e9; // the key above would hold a new order for 2 s (checked below)
  head('size').click();
  head('size').click(); // back to the queue order

  // Changed values: a new order waits while the pointer is over the table, comes once it left,
  // at most once a second, and not while a menu is open.
  clickDlSort('speed'); // [1, 4, ...]
  const y4 = el('d4').style.transform;
  dlSort.over = true;
  dlSort.at = -1e9;
  const speeds = (o) => { state.queue = state.queue.map((q) => (o[q.id] !== undefined ? { ...q, speed: o[q.id] } : q)); renderQueue(); };
  speeds({ 4: 999 });
  check('held while the pointer is over the table', [order(), dlSort.pending, head('speed').hasAttribute('data-pending'), el('d4').style.transform],
    [[1, 4, 2, 3, 5, 6], true, true, y4]);
  check('the title says a new order waits', head('speed').title.includes('waits'), true);
  dlSort.over = false;
  dlRecheck();
  check('comes once the pointer left', [order(), dlSort.pending, head('speed').hasAttribute('data-pending')], [[4, 1, 2, 3, 5, 6], false, false]);
  speeds({ 1: 5000 });
  check('at most once a second', [order(), dlSort.pending], [[4, 1, 2, 3, 5, 6], true]);
  dlSort.at -= DL_RESORT_MS;
  renderQueue();
  check('after the second', [order(), dlSort.pending], [[1, 4, 2, 3, 5, 6], false]);
  dlSort.at = -1e9;
  showMenu(10, 10, [{ label: 'x', act() {} }]);
  speeds({ 4: 99999 });
  check('held while a menu is open', [order(), dlSort.pending], [[1, 4, 2, 3, 5, 6], true]);
  closeMenu();
  dlRecheck();
  check('then comes', order(), [4, 1, 2, 3, 5, 6]);
  dlSort.at = -1e9;
  grid.focus();
  dl.keyAt = performance.now(); // a key in the table just now
  speeds({ 1: 1e10 });
  check('held for a while after a key in the table', [order(), dlSort.pending], [[4, 1, 2, 3, 5, 6], true]);
  dl.keyAt = -1e9;
  dlRecheck();
  check('then comes too', order(), [1, 4, 2, 3, 5, 6]);
  speeds({ 1: 5000 });
  dlSort.at = -1e9;
  renderQueue();
  check('back as before', order(), [4, 1, 2, 3, 5, 6]);
  dlSort.over = true;
  dlSort.at = -1e9;
  speeds({ 1: 1e9 }); // would go first: waits
  state.queue = [...state.queue, file(7, { status: 'running', speed: 5e8, bytes: 1, total: 10 })];
  renderQueue();
  check('a download added goes in its place, the rest stays', [order(), dlSort.pending], [[7, 4, 1, 2, 3, 5, 6], true]);
  state.queue = state.queue.filter((q) => q.id !== 3);
  renderQueue();
  check('a download removed: the rest stays', [order(), dlSort.pending], [[7, 4, 1, 2, 5, 6], true]);
  dlSort.over = false;
  dlRecheck();
  check('the new order', order(), [1, 7, 4, 2, 5, 6]);
  clickDlSort('speed'); // asc
  clickDlSort('speed'); // the queue order
  check('back to the queue order', [order(), dlSort.order, panel.classList.contains('sorted')], [[1, 2, 4, 5, 6, 7], null, false]);

  // gui.json's view from init: a known sort, widths within each column's least and 4000 px.
  sent.length = 0;
  applyDlView({ sort: { key: 'size', dir: 'asc' }, widths: { status: 10, progress: 90, name: 400, eta: 50, speed: 'x', size: -5, handle: 50 } });
  check('init: sort and widths', [dlSort.key, dlSort.dir, order(), dl.widths], ['size', 'asc', [7, 1, 6, 2, 5, 4], { status: 174, progress: 90, size: 124, eta: 50 }]);
  check('init sends nothing', sent.length, 0);
  const hw = (c) => Math.round(document.querySelector(`.dl-head .c-${c}`).getBoundingClientRect().width * 100) / 100;
  check('widths on the grid', [hw('status'), hw('progress'), hw('size'), hw('eta'), hw('speed')], [174, 90, 124, 50, 84]);
  check('rows follow the header', Math.round(el('d1').querySelector('.c-progress').getBoundingClientRect().width), 90);
  check('the bar takes the Progress column', Math.round(el('d1').querySelector('.dl-bar').getBoundingClientRect().width), 42);
  check('narrow steps from the widths', dl.need, DL_NEED.map((n, step) => n - 6 - 22 - 32 - (step === 0 ? 14 : 0)));
  applyDlView({ sort: { key: 'modified', dir: 'asc' }, widths: [] });
  check('a sort Browse has is kept out', [dlSort.key, dlSort.dir], ['size', 'asc']); // unchanged
  dl.widths = {};
  applyDlWidths();
  clickDlSort('size'); // from asc (its second direction): the queue order
  check('from the second direction back to the queue order', dlSort.key, '');
  sent.length = 0;

  // ---- B2: column widths (5.7) --------------------------------------------------------------
  const handle = (c) => document.querySelector(`.dl-resize[data-col="${c}"]`);
  const handles = () => [...document.querySelectorAll('.dl-head .dl-resize')].filter((h) => !h.hidden).map((h) => h.dataset.col);
  check('edges at full width', [dl.step, handles()], [0, ['name', 'status', 'progress', 'size', 'speed', 'eta']]);
  const name0 = hw('name');
  check('drag starts', startDlResize(handle('status'), 500, 1), true);
  moveDlResize(530);
  check('status +30, progress gives it', [hw('status'), hw('progress'), hw('name')], [210, 82, name0]);
  moveDlResize(600);
  check('progress keeps its least', [hw('status'), hw('progress')], [228, 64]);
  moveDlResize(300);
  check('status keeps its least', [hw('status'), hw('progress')], [174, 118]);
  check('nothing saved while dragging', sent.length, 0);
  endDlResize();
  check('saved on release', lastPrefs(), { sort: null, widths: { status: 174, progress: 118 } });
  resetDlWidths('status');
  check('double-click: both back to default', [dl.widths, hw('status'), hw('progress'), lastPrefs().widths], [{}, 180, 112, {}]);
  startDlResize(handle('name'), 400, 1);
  moveDlResize(380);
  check('name edge: name -20, status takes it', [Math.round(hw('name') - name0), hw('status')], [-20, 200]);
  moveDlResize(420);
  check('name edge: name +20 stops at status’s least', [Math.round(hw('name') - name0), hw('status')], [6, 174]);
  moveDlResize(-5000);
  check('name keeps its least', [hw('name'), hw('status')], [160, 180 + Math.round(name0 - 160)]);
  endDlResize();
  check('name has no width of its own', Object.keys(dl.widths), ['status']);
  resetDlWidths('name');
  check('double-click name edge: status back', [dl.widths, dl.step, hw('status')], [{}, 0, 180]);
  setDlWidth('status', 380);
  applyDlWidths();
  check('a wide column moves the narrow steps', [dl.step, body.scrollWidth === body.clientWidth, $('.dl-head').scrollWidth === $('.dl-head').clientWidth], [1, true, true]);
  check('ETA hidden: speed edge trades with priority', handles(), ['name', 'status', 'progress', 'size', 'speed']);
  dl.widths = {};
  applyDlWidths();
  panel.style.width = '900px';
  updateDlStep();
  check('step 3 edges', [dl.step, handles()], [3, ['name', 'status', 'progress']]);
  panel.style.width = '716px';
  updateDlStep();
  check('compact: no edges', [dl.step, handles()], [4, []]);
  check('compact ignores dragged widths', (() => { setDlWidth('status', 300); applyDlWidths(); const w = hw('status'); dl.widths = {}; applyDlWidths(); return w; })(), 120);

  // Review fixes: a sort on a hidden column shows on Name's title, whose click goes back to the
  // queue order; the titles' menu (Queue order, Reset column widths) works in compact columns.
  panel.style.width = '900px';
  updateDlStep();
  clickDlSort('speed');
  const nameHead = () => [head('name').querySelector('.lbl').textContent, head('name').querySelector('.arrow').textContent,
    head('name').parentElement.getAttribute('aria-sort'), head('name').title.startsWith('Sorted by Speed (its column is hidden)')];
  check('step 3, sorted by Speed: Name’s title shows it', [dl.step, ...nameHead()], [3, 'Name · by Speed', '▾', 'other', true]);
  check('grip names the way back', el('d1').querySelector('.dl-grip').title.includes('click Name’s title'), true);
  panel.style.width = '1250px';
  updateDlStep();
  check('Speed shown again: its own arrow, Name plain', [dl.step, ...nameHead(), head('speed').querySelector('.arrow').textContent], [0, 'Name', '', null, false, '▾']);
  panel.style.width = '900px';
  updateDlStep();
  head('name').click();
  check('a click on Name’s title: the queue order', [dlSort.key, lastPrefs().sort, ...nameHead()], ['', null, 'Name', '', null, false]);
  clickDlSort('eta');
  setDlWidth('status', 1000);
  applyDlWidths();
  panel.style.width = '1250px';
  updateDlStep();
  check('wide widths: compact with no edges', [dl.step, handles()], [4, []]);
  $('.dl-head .c-status').dispatchEvent(new MouseEvent('contextmenu', { bubbles: true, cancelable: true, clientX: 300, clientY: 100 }));
  check('the titles’ menu', [...$('#menu').querySelectorAll('button')].map((b) => [b.textContent, b.disabled]),
    [['Queue order', false], ['Reset column widths', false]]);
  $('#menu').querySelectorAll('button')[1].click();
  check('Reset column widths', [dl.widths, dl.step, lastPrefs().widths, $('#menu').hidden], [{}, 0, {}, true]);
  $('.dl-head .c-status').dispatchEvent(new MouseEvent('contextmenu', { bubbles: true, cancelable: true, clientX: 300, clientY: 100 }));
  $('#menu').querySelectorAll('button')[0].click();
  check('Queue order', [dlSort.key, lastPrefs().sort], ['', null]);
  // One shaded entry at most (the focused one): none when the mouse opens a menu, then the one
  // under the pointer, none over a greyed entry or once the pointer leaves; the keys go on from
  // the shaded one (or from the ends with none). Opened by the keys, the first starts shaded.
  {
    const act = () => {};
    const entries = [{ label: 'One', act }, { label: 'Two', act }, { label: 'Off', act, disabled: true }, '-', { label: 'Three', act }];
    const btn = (label) => [...$('#menu').querySelectorAll('button')].find((b) => b.querySelector('.text').textContent === label);
    const shaded = () => (document.activeElement === $('#menu') ? null
      : document.activeElement.closest('#menu') ? document.activeElement.querySelector('.text').textContent : 'outside');
    const move = (el) => el.dispatchEvent(new PointerEvent('pointermove', { bubbles: true }));
    const menuKey = (k) => document.activeElement.dispatchEvent(new KeyboardEvent('keydown', { key: k, bubbles: true, cancelable: true }));
    showMenu(10, 10, entries);
    check('menu by the mouse: nothing shaded, the menu has the keys', shaded(), null);
    move(btn('Two'));
    check('menu: the entry under the pointer is shaded', shaded(), 'Two');
    move(btn('Off'));
    check('menu: none over a greyed entry', shaded(), null);
    move(btn('One'));
    $('#menu').dispatchEvent(new PointerEvent('pointerleave'));
    check('menu: none once the pointer leaves', shaded(), null);
    menuKey('ArrowUp');
    check('menu: Up with none shaded: the last', shaded(), 'Three');
    menuKey('ArrowDown');
    check('menu: Down goes round past the greyed one', shaded(), 'One');
    move(btn('Two'));
    menuKey('ArrowDown');
    check('menu: the keys go on from the hovered entry', shaded(), 'Three');
    move(btn('Off'));
    let ran = 0;
    entries[0].act = () => { ran++; };
    menuKey('Enter');
    check('menu: Enter with none shaded does nothing', [ran, $('#menu').hidden], [0, false]);
    closeMenu();
    showMenu(10, 10, entries, true);
    check('menu by the keys: the first starts shaded', shaded(), 'One');
    closeMenu();
  }
  // The dialog gives the focus back where it was (the table after Delete's question).
  grid.focus();
  showModal({ title: 't', html: '', ok: 'OK', onOk() {} });
  check('dialog takes the focus', document.activeElement.id, 'modal-cancel');
  closeModal(false);
  check('the focus back on the table', document.activeElement === grid, true);
  panel.style.width = '1250px';
  updateDlStep();
  renderDlBody();
  sent.length = 0;

  // ---- B2: keys, the cursor and the treegrid (5.8) ----------------------------------------
  state.queue = [file(1), folder({ id: 2, unreadable: '1 folder couldn\'t be read: z: permission denied' }), file(3, { status: 'done', total: 5, bytes: 5 })];
  folderOpen.clear();
  renderQueue();
  feed(2);
  sent.length = 0; // its watchFiles
  // rows: d1, d2, m2:unreadable, f2:0 .. f2:3, d3
  const key = (k, mods = {}) => grid.dispatchEvent(new KeyboardEvent('keydown', { key: k, bubbles: true, cancelable: true, ...mods }));
  const active = () => { const id = grid.getAttribute('aria-activedescendant'); const e = id && document.getElementById(id); return e ? e.dataset.key : null; };
  check('treegrid', [grid.getAttribute('role'), grid.getAttribute('aria-multiselectable'), grid.getAttribute('aria-rowcount'), grid.tabIndex, body.tabIndex],
    ['treegrid', 'true', String(dl.n + 1), 0, -1]);
  check('rows have no Tab stop', [...body.querySelectorAll('*')].every((n) => n.tabIndex < 0), true);
  grid.blur();
  dl.cursor = '';
  clearSel();
  grid.focus();
  renderDlBody();
  check('focus puts the cursor on the first row in view', [document.activeElement === grid, dl.cursor, active(), selKeys().length], [true, 'd1', 'd1', 0]);
  key('ArrowDown');
  check('down: cursor and selection', [dl.cursor, selKeys(), active()], ['d2', ['d2'], 'd2']);
  const aria = (k, n) => el(k).getAttribute(n);
  check('row aria', [aria('d2', 'aria-rowindex'), aria('d2', 'aria-level'), aria('d2', 'aria-expanded'), aria('d2', 'aria-selected'),
    aria('f2:0', 'aria-level'), aria('f2:0', 'aria-expanded'), aria('d1', 'aria-expanded'), aria('d1', 'aria-selected'), aria('m2:unreadable', 'aria-level')],
  ['3', '1', 'true', 'true', '2', null, null, 'false', '2']);
  check('cursor class', [el('d2').classList.contains('cursor'), el('d1').classList.contains('cursor')], [true, false]);
  key('ArrowDown');
  check('a message row selects its download', [dl.cursor, selKeys()], ['m2:unreadable', ['d2']]);
  key('ArrowDown');
  key('ArrowDown', { shiftKey: true });
  check('shift extends within the folder', [dl.cursor, selKeys()], ['f2:1', ['f2:0', 'f2:1']]);
  key('ArrowDown', { ctrlKey: true });
  check('ctrl moves the cursor alone', [dl.cursor, selKeys()], ['f2:2', ['f2:0', 'f2:1']]);
  key(' ', { ctrlKey: true });
  check('ctrl+space toggles', selKeys(), ['f2:0', 'f2:1', 'f2:2']);
  key(' ');
  check('space is left free', [sent.length, selKeys().length], [0, 3]);
  key('a', { ctrlKey: true });
  check('ctrl+a: the files of that folder', selKeys(), ['f2:0', 'f2:1', 'f2:2', 'f2:3']);
  key('ArrowDown', { shiftKey: true });
  key('ArrowDown', { shiftKey: true }); // past the files: d3
  check('shift past the folder keeps to its files', [dl.cursor, selKeys()], ['d3', ['f2:2', 'f2:3']]);
  key('ArrowUp');
  key('ArrowUp');
  key('ArrowLeft');
  check('left goes up to the folder', [dl.cursor, selKeys()], ['d2', ['d2']]);
  key('ArrowLeft');
  check('left folds it', [keys(), dl.cursor, aria('d2', 'aria-expanded')], [['d1', 'd2', 'm2:unreadable', 'd3'], 'd2', 'false']);
  key('ArrowRight');
  feed(2);
  check('right opens it', [dl.n, dl.cursor], [8, 'd2']);
  key('ArrowRight');
  check('right goes to its first file', [dl.cursor, selKeys()], ['f2:0', ['f2:0']]);
  el('d2').querySelector('.dl-toggle').click(); // folded by the mouse: the cursor goes up to it
  check('a folded file\'s cursor goes to its folder', [dl.cursor, active()], ['d2', 'd2']);
  el('d2').querySelector('.dl-toggle').click();
  feed(2);
  key('End');
  check('end', [dl.cursor, selKeys()], ['d3', ['d3']]);
  sent.length = 0;
  key('Enter');
  check('enter shows a finished download', sent.map((m) => `${m.type}:${m.id}`), ['openFolder:3']);
  key('Home', { shiftKey: true });
  check('shift+home: the downloads up to the top', [dl.cursor, selKeys()], ['d1', ['d1', 'd2', 'd3']]);
  key('ArrowDown');
  sent.length = 0;
  key('Enter');
  check('enter on an unfinished download does nothing', sent.length, 0);
  key('a', { ctrlKey: true });
  check('ctrl+a on a download: every download', selKeys(), ['d1', 'd2', 'd3']);
  key('ArrowDown');
  key('F10', { shiftKey: true });
  check('shift+f10 opens the menu at the cursor row', [$('#menu').hidden, dl.cursor, selKeys()], [false, 'm2:unreadable', ['d2']]);
  closeMenu();
  clearSel();
  key('ContextMenu');
  check('the menu key with nothing selected takes the cursor row', [$('#menu').hidden, selKeys()], [false, ['d2']]);
  closeMenu();
  key('Delete');
  check('delete on a started download asks first', [$('#modal').hidden, sent.length], [false, 0]);
  closeModal(false);
  sent.length = 0;
  {
    const many = [];
    for (let k = 0; k < 400; ++k) many.push(file(100 + k));
    state.queue = many;
    renderQueue();
    key('Home');
    const page = Math.max(1, Math.floor(body.clientHeight / DL_ROW) - 1);
    key('PageDown');
    check('page down', dl.cursor, `d${100 + page}`);
    key('PageUp');
    check('page up', dl.cursor, 'd100');
    key('ArrowDown');
    const cur = dl.cursor;
    body.scrollTop = 300 * DL_ROW;
    renderDlBody();
    check('the cursor row keeps its element out of view', [active(), dl.bound.get(cur).hidden, document.querySelectorAll(`.dl-row[data-key="${cur}"]`).length], [cur, false, 1]);
    check('the pool stays small', dl.pool.length <= DL_POOL, true);
    body.scrollTop = 0;
    renderDlBody();
    check('back in view: still the right row', active(), cur);
    body.scrollTop = 300 * DL_ROW;
    renderDlBody();
    key('ArrowDown');
    check('a key brings the cursor back in view', [dl.cursor, active(), body.scrollTop <= 2 * DL_ROW], [`d${102}`, 'd102', true]);
    key('End');
    check('end scrolls to the last', [dl.cursor, active(), body.scrollTop + body.clientHeight >= 400 * DL_ROW - 1], ['d499', 'd499', true]);
    body.scrollTop = 0;
  }
  dl.cursor = '';
  clearSel();
  sent.length = 0;
  out.push(`INFO edges: ${JSON.stringify([...document.querySelectorAll('.dl-resize')].map((h) => { const r = h.getBoundingClientRect(); return [h.dataset.col, h.hidden, Math.round(r.x * 10) / 10, r.width, getComputedStyle(h).display]; }))}`);


  // ---- C: every file listed (6.3), actions by index, the filter, Go to running, file sorts ----
  panel.style.width = '1250px';
  panel.style.height = '420px'; // a body that scrolls, as the splitter gives it
  updateDlStep();
  dlSort.key = '';
  showDlOrder();
  folderOpen.clear();
  clearSel();
  dl.cursor = '';
  dl.keyAt = -1e9;
  const counts = (over) => ({ total: 10, queued: 10, running: 0, paused: 0, done: 0, failed: 0, skipped: 0, ...over });
  const ten = Array.from({ length: 10 }, (_, k) => ({ path: `d/f${k}.bin`, size: (k + 1) * 1000, status: 'queued', bytes: 0 }));
  state.queue = [folder({ id: 21, files: counts() })];
  sent.length = 0;
  renderQueue();
  feed(21, ten);
  check('C: every file is a row', keys(), ['d21', ...ten.map((_, k) => `f21:${k}`)]);
  delta(21, [[2, FS.done, 3000, 0, null, 2], [5, FS.done, 6000, 0, null, 2, null, 1], [7, FS.failed, 0, 0, null, 2, 'permission denied']]);
  check('C: finished files stay in place', keys(), ['d21', ...ten.map((_, k) => `f21:${k}`)]);
  check('C: their words', ['f21:2', 'f21:5', 'f21:7'].map((k) => el(k).querySelector('.dl-word').textContent), ['Done', 'Done', 'Failed']);
  check('C: verified mark', [el('f21:5').querySelector('.dl-mark').textContent, el('f21:2').querySelector('.dl-mark').textContent], ['✓', '']);
  check('C: a failed file says why', el('f21:7').querySelector('.c-status').title, 'permission denied');
  check('C: slots', ['f21:0', 'f21:2', 'f21:7'].map((k) => [...el(k).querySelectorAll('.dl-slot button')].map((b) => b.dataset.act)),
    [['pause', 'skip'], ['show'], ['retry', 'skip']]);
  sent.length = 0;
  el('f21:7').querySelector('[data-act="retry"]').click();
  el('f21:2').querySelector('[data-act="show"]').click();
  el('f21:0').querySelector('[data-act="pause"]').click();
  check('C: row buttons act by index', sent.map((m) => JSON.stringify(m)), [
    JSON.stringify({ type: 'fileAction', id: 21, gen: 1, act: 'retry', ranges: [[7, 7]] }),
    JSON.stringify({ type: 'showFile', id: 21, gen: 1, index: 2 }),
    JSON.stringify({ type: 'fileAction', id: 21, gen: 1, act: 'pause', ranges: [[0, 0]] })]);
  selectDl(rowOf('f21:0'));
  selectDl(rowOf('f21:9'), { extend: true });
  check('C: the menu of a range', dlMenu().filter((m) => m.label).map((m) => m.label),
    ['Pause 7', 'Retry 1', 'Skip 8', 'High', 'Normal', 'Low', 'Show in folder', 'Copy 10 paths', 'Copy error']);
  sent.length = 0;
  dlMenu().find((m) => m.label === 'Pause 7').act();
  check('C: one fileAction for the range, in ranges', sent.map((m) => `${m.act}:${JSON.stringify(m.ranges)}`), ['pause:[[0,1],[3,4],[6,6],[8,9]]']);
  sent.length = 0;
  deleteSelection();
  check('C: Delete on files without bytes: Skip at once', [$('#modal').hidden, sent.map((m) => `${m.act}:${JSON.stringify(m.ranges)}`)],
    [true, ['skip:[[0,1],[3,4],[6,9]]']]);
  sent.length = 0;
  key('Enter'); // not on a finished file: nothing
  selectDl(rowOf('f21:5'));
  dl.cursor = 'f21:5';
  key('Enter');
  check('C: Enter shows a finished file', sent.map((m) => `${m.type}:${m.index}`), ['showFile:5']);
  check('C: a file sorts and selects by its index', [dlIndexOf('f21:5'), rowOf('f21:5').index, isSel(rowOf('f21:5'))], [6, 5, true]);

  // A file saved under another name: the arrow, and Copy path's local path (5.10).
  state.queue = [folder({ id: 21, files: counts() }), folder({ id: 22, name: 'g', local: 'C:\\D\\g', files: counts({ total: 2 }) })];
  renderQueue();
  feed(22, [{ path: 'a:b.txt', size: 5, status: 'done', bytes: 5, local: 'a：b.txt' },
    { path: 'e01.mkv', size: 9, status: 'queued', bytes: 0, local: 'e01 (2).mkv', named: true }]);
  check('C: named and safe names', [el('f22:1').querySelector('.dl-text').textContent, el('f22:0').querySelector('.dl-text').textContent,
    localPath(dl.byId.get(22), dl.stores.get(22), 0), localPath(dl.byId.get(22), dl.stores.get(22), 1), localPath(dl.byId.get(21), dl.stores.get(21), 3)],
  ['e01.mkv → e01 (2).mkv', 'a:b.txt', 'C:\\D\\g\\a：b.txt', 'C:\\D\\g\\e01 (2).mkv', 'C:\\D\\f\\d\\f3.bin']);

  // The filter: finished rows dim, then leave once their second passed and the pointer left.
  state.queue = [folder({ id: 21, files: counts({ done: 2, failed: 1, queued: 7 }) }), file(40, { status: 'done', total: 5, bytes: 5 })];
  renderQueue();
  setDlShow('unfinished');
  check('C: Unfinished shows what still comes', keys(), ['d21', 'f21:0', 'f21:1', 'f21:3', 'f21:4', 'f21:6', 'f21:7', 'f21:8', 'f21:9']);
  dlSort.over = true;
  dl.stores.get(21).at = -1e9;
  delta(21, [[0, FS.done, 1000, 0, null, 2]]);
  check('C: a file done meanwhile dims and waits', [keys().includes('f21:0'), el('f21:0').classList.contains('leave'), dlSort.pending], [true, true, true]);
  dlSort.over = false;
  dl.keyAt = -1e9;
  dlRecheck();
  check('C: then it leaves', [keys().includes('f21:0'), dlSort.pending], [false, false]);
  setDlShow('failed');
  check('C: Failed: the failed file and its folder', keys(), ['d21', 'f21:7']);
  setDlShow('all');
  check('C: All again', keys().length, 12);
  check('C: the filter is never saved', sent.some((m) => m.type === 'prefs' && JSON.stringify(m).includes('unfinished')), false);

  // Go to running: the files downloading now, the next at each click, around to the first.
  const run400 = Array.from({ length: 400 }, (_, k) => ({ path: `m/${k}.bin`, size: 1e6, status: k === 150 || k === 300 ? 'running' : 'done', bytes: k === 150 || k === 300 ? 5e5 : 1e6 }));
  state.queue = [folder({ id: 23, files: counts({ total: 400 }) })];
  renderQueue();
  feed(23, run400);
  body.scrollTop = 0;
  renderDlBody();
  const topRow = () => Math.floor(body.scrollTop / DL_ROW);
  $('#dl-go').click();
  check('C: Go to running', [topRow(), dlRow(topRow() + 1).key], [150, 'f23:150']);
  $('#dl-go').click();
  check('C: and the next', dlRow(topRow() + 1).key, 'f23:300');
  $('#dl-go').click();
  check('C: around to the first', dlRow(topRow() + 1).key, 'f23:150');
  body.scrollTop = 0;

  // Sorting files under their folder (5.6): names naturally, sizes, ties in folder order; a live
  // column re-sorts a small folder as the numbers change (held while the pointer is over the table).
  const sortKids = [{ path: 'b10.bin', size: 5, status: 'queued', bytes: 0 }, { path: 'b9.bin', size: 5, status: 'queued', bytes: 0 },
    { path: 'a.bin', size: 7, status: 'done', bytes: 8 }, { path: 'C.bin', size: 1, status: 'queued', bytes: 0 }];
  state.queue = [folder({ id: 24, files: counts({ total: 4 }) })];
  renderQueue();
  feed(24, sortKids);
  const filesNow = () => keys().filter((k) => k.startsWith('f24:')).map((k) => +k.split(':')[1]);
  head('name').click();
  check('C: files by name', filesNow(), [2, 1, 0, 3]);
  head('name').click();
  check('C: files by name, Z to A', filesNow(), [3, 0, 1, 2]);
  head('name').click();
  check('C: back to the folder order', filesNow(), [0, 1, 2, 3]);
  head('size').click();
  check('C: by size: a done file by its bytes, ties in folder order', filesNow(), [2, 0, 1, 3]);
  head('size').click();
  head('size').click();
  head('progress').click();
  check('C: by progress', filesNow(), [2, 0, 1, 3]);
  dlSort.over = true;
  dl.stores.get(24).at = -1e9;
  delta(24, [[3, FS.running, 1, 10, 0, 2]]);
  check('C: a live re-sort waits while the pointer is over the table', [filesNow(), dlSort.pending], [[2, 0, 1, 3], true]);
  dlSort.over = false;
  dl.keyAt = -1e9;
  dlRecheck();
  check('C: then comes', [filesNow(), dlSort.pending], [[2, 3, 0, 1], false]);
  head('progress').click();
  head('progress').click();
  check('C: the queue order again', [dlSort.key, filesNow()], ['', [0, 1, 2, 3]]);

  // A folder of more than 5,000 files keeps the order of the click on a live column (hollow arrow).
  const big = Array.from({ length: 6000 }, (_, k) => ({ path: `b/${k}.bin`, size: 1e6, status: k < 3 ? 'running' : 'queued', bytes: 0 }));
  state.queue = [folder({ id: 25, files: counts({ total: 6000 }) })];
  renderQueue();
  feed(25, big);
  delta(25, [[0, FS.running, 10, 100, 9, 2], [1, FS.running, 10, 300, 9, 2], [2, FS.running, 10, 200, 9, 2]]);
  const bigNow = () => keys().filter((k) => k.startsWith('f25:')).slice(0, 3).map((k) => +k.split(':')[1]);
  head('speed').click();
  check('C: a big folder sorts on the click', [bigNow(), head('speed').querySelector('.arrow').textContent], [[1, 2, 0], '▿']);
  dl.stores.get(25).at = -1e9;
  delta(25, [[0, FS.running, 20, 900, 9, 2]]);
  dlRecheck();
  check('C: and keeps that order as the numbers change', bigNow(), [1, 2, 0]);
  head('speed').click();
  head('speed').click();

  // The user's ▸/▾ comes back from queue.json ('expanded'); a done folder the user opened stays open.
  sent.length = 0;
  state.queue = [folder({ id: 26, expanded: false, files: counts() }), folder({ id: 27, status: 'done', expanded: true, files: counts() })];
  folderOpen.clear();
  renderQueue();
  check('C: expanded from the backend', [keys(), sent.map((m) => `${m.type}:${m.id}`)], [['d26', 'd27', 'm27:loading'], ['watchFiles:27']]);

  // Generations and chunks: rows of another generation are dropped, a chunk not following the last
  // asks for the list again, a list in chunks shows its rows as they come.
  state.queue = [folder({ id: 24, files: counts({ total: 4 }) })];
  renderQueue();
  feed(24, sortKids);
  sent.length = 0;
  onFiles({ type: 'files', id: 24, gen: 1, from: 7, total: 4, rows: [] });
  check('C: a chunk out of order asks again', sent.map((m) => `${m.type}:${m.id}`), ['watchFiles:24']);
  delta(24, [[0, FS.done, 5, 0, null, 2]], 9);
  check('C: a delta of another generation is dropped', dl.stores.get(24).status[0], FS.queued);
  onFiles({ type: 'files', id: 24, gen: 2, from: 0, total: 8, rows: [...sortKids, ...sortKids].slice(0, 4).map(kidRow) });
  check('C: a list in chunks: its rows as they come', keys(), ['d24', 'm24:loading', 'f24:0', 'f24:1', 'f24:2', 'f24:3']);
  onFiles({ type: 'files', id: 24, gen: 2, from: 4, total: 8, rows: sortKids.map(kidRow) });
  check('C: then all of them', keys().length, 9);
  check('C: loading row text', msgView(dl.byId.get(24), { what: 'loading' }).msg, 'Loading the list of 8 files… (8)');

  // Review fix: rows coming or going above the view by themselves don't move the rows in view.
  const many = (n) => Array.from({ length: n }, (_, k) => ({ path: `v/${k}.bin`, size: 9, status: 'queued', bytes: 0 }));
  folderOpen.clear();
  state.queue = [folder({ id: 60, files: counts({ total: 300 }) }), folder({ id: 61, files: counts({ total: 300 }) })];
  renderQueue();
  feed(60, many(300));
  feed(61, many(300));
  body.scrollTop = (dlIndexOf('f61:100') ?? 0) * DL_ROW + 5;
  renderDlBody();
  const firstInView = () => dlRow(Math.floor(body.scrollTop / DL_ROW)).key;
  check('C: anchored at a file of the folder below', [firstInView(), body.scrollTop % DL_ROW], ['f61:100', 5]);
  state.queue = [folder({ id: 60, status: 'done', files: counts({ total: 300, done: 300, queued: 0 }) }), folder({ id: 61, files: counts({ total: 300 }) })];
  renderQueue();
  check('C: a folder above folding by itself leaves the view where it was', [keys().includes('f60:0'), firstInView(), body.scrollTop % DL_ROW], [false, 'f61:100', 5]);
  state.queue = [folder({ id: 60, files: counts({ total: 300 }) }), folder({ id: 61, files: counts({ total: 300 }) })];
  renderQueue();
  onFiles({ type: 'files', id: 60, gen: 1, from: 0, total: 300, rows: many(150).map(kidRow) });
  check('C: a list growing above leaves it too', firstInView(), 'f61:100');
  onFiles({ type: 'files', id: 60, gen: 1, from: 150, total: 300, rows: many(150).map(kidRow) });
  check('C: and when it is complete', firstInView(), 'f61:100');
  body.scrollTop = 0;
  folderOpen.clear();

  // Review fix: under Show: Unfinished in the queue order, a move shows at once, the pointer on the table.
  state.queue = [file(70), file(71), file(72)];
  renderQueue();
  setDlShow('unfinished');
  dlSort.over = true;
  sent.length = 0;
  moveDownload(72, 'top');
  check('C: a move under a filter is sent', sent.filter((m) => m.type === 'moveItem').map((m) => [m.id, m.before]), [[72, 70]]);
  state.queue = [file(72), file(70), file(71)];
  renderQueue();
  check('C: and shows at once', [keys(), dlSort.pending], [['d72', 'd70', 'd71'], false]);
  state.queue = [file(72, { status: 'done' }), file(70), file(71)];
  renderQueue();
  check('C: a row that stopped matching still waits', [keys(), dlSort.pending], [['d72', 'd70', 'd71'], true]);
  dlSort.over = false;
  dl.keyAt = -1e9;
  dlSort.at = -1e9;
  dlRecheck();
  check('C: then leaves', keys(), ['d70', 'd71']);
  setDlShow('all');

  // ---- D: a file's priority in its folder (DOWNLOADS-UI.md 7) ---------------------------------
  folderOpen.clear();
  clearSel();
  dl.cursor = '';
  dlSort.key = '';
  showDlOrder();
  const sixKids = [
    { path: 'p0.bin', size: 1e6, status: 'queued', bytes: 0, prio: 4 },
    { path: 'p1.bin', size: 1e6, status: 'running', bytes: 10 },
    { path: 'p2.bin', size: 1e6, status: 'done', bytes: 1e6 },
    { path: 'p3.bin', size: 1e6, status: 'failed', bytes: 0, error: 'x' },
    { path: 'p4.bin', size: 1e6, status: 'skipped', bytes: 0 },
    { path: 'p5.bin', size: 1e6, status: 'paused', bytes: 0 },
  ];
  const prioRow = (c) => { const r = kidRow(c); r[4] = c.prio || 2; return r; };
  state.queue = [folder({ id: 80, gen: 3, files: counts({ total: 6 }) }),
    folder({ id: 81, gen: 4, status: 'cancelled', expanded: true, files: counts({ total: 2 }) })];
  renderQueue();
  onFiles({ type: 'files', id: 80, gen: 3, from: 0, total: 6, rows: sixKids.map(prioRow) });
  onFiles({ type: 'files', id: 81, gen: 4, from: 0, total: 2, rows: sixKids.slice(0, 2).map(prioRow) });
  const prioOf = (k) => { const s = el(k).querySelector('.dl-prio'); return s.style.visibility === 'hidden' ? '' : s.value; };
  check('D: a priority on unfinished files only', [0, 1, 2, 3, 4, 5].map((i) => prioOf(`f80:${i}`)), ['high', 'normal', '', 'normal', '', 'normal']);
  check('D: none under a cancelled folder', [prioOf('f81:0'), prioOf('f81:1')], ['', '']);
  check('D: High is marked', el('f80:0').querySelector('.dl-prio').classList.contains('prio-high'), true);
  check('D: the file row\'s select says what it does', el('f80:0').querySelector('.dl-prio').title.startsWith('Priority in the folder'), true);
  check('D: the download row\'s select keeps its own', el('d80').querySelector('.dl-prio').title.startsWith('Bandwidth priority'), true);
  sent.length = 0;
  const sel5 = el('f80:5').querySelector('.dl-prio');
  sel5.value = 'low';
  sel5.dispatchEvent(new Event('change', { bubbles: true }));
  check('D: a row\'s select sets that file', sent.map((m) => JSON.stringify(m)),
    [JSON.stringify({ type: 'setFilePriority', id: 80, gen: 3, ranges: [[5, 5]], priority: 'low' })]);
  check('D: and gives the focus back to the table', document.activeElement === $('#queue'), true);
  // The selection's menu: the unfinished ones, each priority checked when all have it; only the
  // files it changes are sent.
  selectDl(rowOf('f80:0'));
  selectDl(rowOf('f80:5'), { extend: true });
  const prioItems = () => dlMenu().filter((m) => ['High', 'Normal', 'Low'].includes(m.label));
  check('D: the files\' menu has the priorities', prioItems().map((m) => [m.label, m.checked]), [['High', false], ['Normal', false], ['Low', false]]);
  sent.length = 0;
  prioItems().find((m) => m.label === 'High').act();
  check('D: High for the selection: the unfinished ones not High yet', sent.map((m) => `${m.type}:${m.priority}:${JSON.stringify(m.ranges)}`),
    ['setFilePriority:high:[[1,1],[3,3],[5,5]]']);
  selectDl(rowOf('f80:0'));
  check('D: one High file: High checked', prioItems().map((m) => m.checked), [true, false, false]);
  selectDl(rowOf('f80:2'));
  check('D: a done file has none', prioItems().length, 0);
  // The folder's menu: all its files at once, by their generation.
  selectDl(rowOf('d80'));
  const allItems = () => dlMenu().filter((m) => m.label && m.label.startsWith('Set all files to'));
  check('D: the folder\'s menu sets all files', allItems().map((m) => m.label), ['Set all files to High', 'Set all files to Normal', 'Set all files to Low']);
  sent.length = 0;
  allItems()[2].act();
  check('D: in one message for the whole folder', sent.map((m) => JSON.stringify(m)),
    [JSON.stringify({ type: 'setFilePriority', id: 80, gen: 3, ranges: [[0, 5]], priority: 'low' })]);
  selectDl(rowOf('d81'));
  check('D: not on a cancelled folder', allItems().length, 0);
  // The default order is the start order: a priority that changes moves the file (held like any
  // change from the data while the pointer is over the table).
  const order80 = () => keys().filter((k) => k.startsWith('f80:')).map((k) => +k.split(':')[1]);
  check('D: High first in the default order', order80(), [0, 1, 2, 3, 4, 5]);
  dlSort.over = true;
  dl.stores.get(80).at = -1e9;
  delta(80, [[5, FS.paused, 0, 0, null, 4], [1, FS.running, 20, 5, 9, 1]], 3);
  check('D: a new priority waits while the pointer is over the table', [order80(), dlSort.pending], [[0, 1, 2, 3, 4, 5], true]);
  dlSort.over = false;
  dl.keyAt = -1e9;
  dlRecheck();
  check('D: then the file moves: High, Normal, Low', order80(), [0, 5, 2, 3, 4, 1]);
  check('D: its select follows', [prioOf('f80:5'), prioOf('f80:1')], ['high', 'low']);
  // A narrow panel hides the column: the Status tooltip says it.
  const step = dl.step;
  dl.step = 3;
  check('D: in the Status tooltip when the column hides', fileView(dl.byId.get(80), dl.stores.get(80), 5).statusTip.includes('Priority: High'), true);
  dl.step = step;
  clearSel();
  folderOpen.clear();

  // ---- G: the total speed, its graph, Waiting files (DOWNLOADS-UI.md, chunk G) --------------------
  // The status bar's total is the backend's 'speed' (what arrives, all downloads together), not the
  // rows' speeds added up.
  dlSort.key = '';
  showDlOrder();
  state.limits.down.on = false;
  state.limits.up.on = false;
  state.queue = [folder({ id: 95, speed: 2 * 1048576, files: counts({ total: 4 }) }), file(96, { status: 'running', speed: 1048576 })];
  renderQueue();
  onSpeed({ type: 'speed', total: 5 * 1048576 });
  check('G: the total is the backend\'s, not the rows\' sum', $('#total-speed').textContent, '↓ 5.0 MiB/s total · 2 running');
  onSpeed({ type: 'speed', total: 512.4 });
  check('G: the total in the fixed format', $('#total-speed').textContent, '↓ 512 B/s total · 2 running');
  // The graph: the last 60 samples, scaled to their peak, before the text in a fixed box.
  speedHist.length = 0;
  upHist.length = 0;
  drawSpeedGraph();
  const graph = $('#speed-graph');
  const boxOf = (sel) => { const r = $(sel).getBoundingClientRect(); return [r.x, r.y, r.width, r.height].map((v) => Math.round(v * 10) / 10); };
  const idleBox = boxOf('#speed-graph');
  check('G: no samples: blank, its place kept', [graph.classList.contains('idle'), getComputedStyle(graph).visibility, idleBox[2], idleBox[3]], [true, 'hidden', 72, 16]);
  for (let k = 0; k < 70; ++k) { state.totalSpeed = (k % 10) * 100000; sampleSpeed(); }
  const pathOf = (cls) => graph.querySelector(cls).getAttribute('d');
  const ys = () => pathOf('.line').split(/[ML]/).filter(Boolean).map((p) => Number(p.split(' ')[1]));
  check('G: 60 samples, one point each', [speedHist.length, (pathOf('.line').match(/[ML]/g) || []).length], [60, 60]);
  check('G: shown, the newest on the right', [graph.classList.contains('idle'), pathOf('.line').startsWith('M0 '), /L59 [\d.]+$/.test(pathOf('.line'))], [false, true, true]);
  check('G: the peak at the top, nothing at the bottom', [Math.min(...ys()), Math.max(...ys())], [1, 15]);
  check('G: the peak in its tooltip', graph.title, 'Total speed over the last minute (peak 878.9 KiB/s)');
  check('G: drawn in the accent colour', getComputedStyle(graph.querySelector('.line')).stroke !== 'none', true);
  check('G: no uploads: no upload line, the tooltip as before', [pathOf('.up-line') || '', graph.title.startsWith('Total speed over')], ['', true]);
  const barBefore = [boxOf('#speed-graph'), boxOf('#limit-value'), boxOf('#limit-on')];
  onSpeed({ type: 'speed', total: 999.9 * 1073741824 });
  state.queue = Array.from({ length: 12 }, (_, k) => file(200 + k, { status: 'running' }));
  renderQueue();
  state.limits.down.on = true;
  renderTotalSpeed();
  const barAfter = [boxOf('#speed-graph'), boxOf('#limit-value'), boxOf('#limit-on')];
  check('G: a longer total moves nothing in the status bar', [$('#total-speed').textContent, $('#total-limit').textContent,
    JSON.stringify(barAfter) === JSON.stringify(barBefore)], ['↓ 999.9 GiB/s total · 12 running', `· ${fmtMiBps(state.limits.down.mibps)} limit`, true]);
  check('G: and the graph kept its box from when it was blank', JSON.stringify(idleBox) === JSON.stringify(barBefore[0]), true);
  state.limits.down.on = false;
  state.queue = [];
  renderQueue();
  check('G: none running', $('#total-speed').textContent, 'No downloads running');

  // ---- chunk 6 (UPLOADS.md 6.2): the totals of both directions, the graph's upload line ------------
  {
    const up = (id, more = {}) => file(id, { dir: 'up', status: 'running', path: `/srv/tv/u${id}.mkv`, name: `u${id}.mkv`,
      into: '/srv/tv', source: `E:\\Videos\\u${id}.mkv`, dest: '', local: `E:\\Videos\\u${id}.mkv`, ...more });
    const tot = $('#total-speed');
    const lim = $('#total-limit');
    const parts = () => [...tot.querySelectorAll('span')].map((s) => [s.textContent, s.classList.contains('limited')]);
    state.queue = [file(301, { status: 'running' }), up(302)];
    renderQueue();
    onSpeed({ type: 'speed', total: 11.9 * 1048576, up: 3.9 * 1048576 });
    check('6: an upload running: both totals in one unit, both counts', [tot.textContent, lim.hidden],
      ['↓ 11.9 · ↑ 3.9 MiB/s · 1 running · 1 uploading', true]);
    check('6: ... no limit: neither part marked', parts(), [['↓ 11.9', false], ['↑ 3.9', false]]);
    check('6: ... the tooltip in words', tot.title, 'Downloads: 11.9 MiB/s · Uploads: 3.9 MiB/s');
    state.limits.down = { on: true, mibps: 12, source: 'own' };
    state.limits.up = { on: true, mibps: 4, source: 'own' };
    renderTotalSpeed();
    check('6: each limit beside its total while on', [tot.textContent, parts(), lim.hidden],
      ['↓ 11.9 of 12 · ↑ 3.9 of 4 MiB/s · 1 running · 1 uploading', [['↓ 11.9 of 12', true], ['↑ 3.9 of 4', true]], true]);
    check('6: ... and in the tooltip', tot.title, 'Downloads: 11.9 MiB/s (limit 12 MiB/s) · Uploads: 3.9 MiB/s (limit 4 MiB/s)');
    state.limits.down = { on: false, mibps: 12, source: 'own' };
    renderTotalSpeed();
    check('6: only the upload limit: only its part marked', [tot.textContent, parts()],
      ['↓ 11.9 · ↑ 3.9 of 4 MiB/s · 1 running · 1 uploading', [['↓ 11.9', false], ['↑ 3.9 of 4', true]]]);
    onSpeed({ type: 'speed', total: 300, up: 2.5 * 1048576 });
    check('6: under a limit both in MiB/s (the limits\' unit)', tot.textContent, '↓ 0.0 · ↑ 2.5 of 4 MiB/s · 1 running · 1 uploading');
    state.limits.up = { on: false, mibps: 4, source: 'own' };
    state.queue = [up(302)];
    renderQueue();
    onSpeed({ type: 'speed', total: 0, up: 512 * 1024 });
    check('6: no limit: the larger one\'s unit; only uploads running', tot.textContent, '↓ 0.0 · ↑ 512.0 KiB/s · 1 uploading');
    state.queue = [];
    renderQueue();
    onSpeed({ type: 'speed', total: 0, up: 0 });
    check('6: nothing uploads, no upload limit: as before uploads came', [tot.textContent, lim.hidden, tot.hasAttribute('title')],
      ['No downloads running', true, false]);
    state.limits.up = { on: true, mibps: 4, source: 'own' };
    renderTotalSpeed();
    check('6: the upload limit on, nothing running: said after it', [tot.textContent, lim.hidden, lim.textContent],
      ['No downloads or uploads running', false, '· ↑ 4 MiB/s upload limit']);
    state.limits.down = { on: true, mibps: 12, source: 'own' };
    renderTotalSpeed();
    check('6: ... both limits on', lim.textContent, '· ↓ 12 · ↑ 4 MiB/s limits');
    state.limits.down = { on: false, mibps: 5 };
    state.limits.up = { on: false, mibps: 5 };
    renderTotalSpeed();
    check('6: both off again: as before', [tot.textContent, lim.hidden], ['No downloads running', true]);

    // The graph: an upload line beside the downloads' area, on one scale (the peak of both).
    speedHist.length = 0;
    upHist.length = 0;
    for (let k = 0; k < 60; ++k) {
      state.totalSpeed = 4 * 1048576;
      state.upSpeed = k === 30 ? 8 * 1048576 : 2 * 1048576;
      sampleSpeed();
    }
    const yOf = (cls) => pathOf(cls).split(/[ML]/).filter(Boolean).map((p) => Number(p.split(' ')[1]));
    check('6: the upload line: 60 points', [(pathOf('.up-line').match(/[ML]/g) || []).length, pathOf('.up-line').startsWith('M0 ')], [60, true]);
    check('6: one scale: the uploads\' peak at the top, the downloads at half', [Math.min(...yOf('.up-line')), Math.min(...yOf('.line'))], [1, 8]);
    check('6: the tooltip names both peaks', graph.title,
      'Total speeds over the last minute: ↓ downloads (peak 4.0 MiB/s), ↑ uploads (peak 8.0 MiB/s)');
    const stroke = (cls) => getComputedStyle(graph.querySelector(cls)).stroke;
    check('6: the upload line in a colour of its own', [stroke('.up-line') !== stroke('.line'), stroke('.up-line') !== 'none'], [true, true]);
    state.upSpeed = 0;
  }
  onSpeed({ type: 'speed', total: 3 * 1048576, up: 0 }); // for the screenshots

  // ---- the MiB/s boxes (↓ downloads', ↑ uploads': UPLOADS.md 6.2): typing never sets one; Enter or
  // leaving it does, confirmed. The same checks for each, then the two side by side.
  check('J: a speed read from the box', [limitValue('2').mibps, limitValue(' 2,5 ').mibps, limitValue('10000').mibps], [2, 2.5, 10000]);
  check('J: why one is refused', [limitValue('').why, limitValue('abc').why, limitValue('0.05').why, limitValue('20000').why, limitValue('800K').why],
    ['Type a speed in MiB/s, from 0.1 to 10000', '“abc” isn’t a number: type MiB/s, from 0.1 to 10000', 'At least 0.1 MiB/s',
      'At most 10000 MiB/s', '“800K” isn’t a number: type MiB/s, from 0.1 to 10000']);
  const limitBoxChecks = async (dir) => {
    const wait = (ms) => new Promise((r) => setTimeout(r, ms));
    const c = limitCtl[dir];
    const other = dir === 'up' ? 'down' : 'up';
    const K = dir === 'up' ? 'K ↑' : 'K ↓';
    const checkK = (name, got, want) => check(`${K}: ${name}`, got, want);
    const W = c.word; // Download | Upload
    const setText = (n) => `✓ ${W} limit · ${n} MiB/s`;
    const setSaid = (n) => `${W} speed limit set to ${n} MiB/s`;
    // The status bar's word for the limit when nothing runs: the download limit's as before
    // uploads came; the upload limit's marked.
    const barLimit = (n) => (dir === 'up' ? `· ↑ ${n} MiB/s upload limit` : `· ${n} MiB/s limit`);
    const box = c.box;
    const why = c.why;
    const tip = c.tip;
    const wrap = c.wrap;
    const badge = c.badge;
    const sets = () => sent.filter((m) => m.type === 'setLimit' && m.dir === dir);
    const limits = () => sets().map((m) => [m.on, m.mibps]);
    const type = (text) => { box.value = text; box.dispatchEvent(new Event('input', { bubbles: true })); };
    const key = (k) => box.dispatchEvent(new KeyboardEvent('keydown', { key: k, bubbles: true, cancelable: true }));
    // A "limit" message with this direction's `l`, the other's as it is.
    const limitMsg = (l, more = {}) => ({ type: 'limit', [dir]: l, [other]: state.limits[other], rules: state.schedule, ...more });
    // The backend's answer to the last set: the limit asked for, or what `got` says applies instead.
    const echo = (got = {}) => {
      const m = sets().pop();
      onLimit(limitMsg({ on: m.on, mibps: m.mibps, source: 'own', ...got }, { token: m.token, dir }));
    };
    const badgeView = () => [badge.classList.contains('show'), badge.querySelector('.shown').textContent,
      badge.querySelector('.said').textContent, wrap.classList.contains('set'), badge.classList.contains('off')];
    const idle = [false, '', '', false, false];
    const noBadge = () => endLimitBadge(c); // as at the end of its fade, for the next check
    const bar = () => JSON.stringify([boxOf(`#${box.id}`), boxOf(`#${c.sw.id}`), boxOf('#total-speed')]);
    state.limits[dir] = { on: true, mibps: 1, source: 'own' };
    renderLimit();
    box.focus();
    sent.length = 0;
    const barBefore = bar();
    checkK('idle: neither pending nor set, no badge', [wrap.classList.contains('pending'), tip.hidden, badgeView()], [false, true, idle]);

    // Typing only edits: pending, nothing sent, however long it waits.
    type('2');
    checkK('typed: nothing sent', limits(), []);
    checkK('pending: a dashed amber box, "Enter to set" above it',
      [wrap.classList.contains('pending'), tip.hidden, tip.textContent, getComputedStyle(box).borderTopStyle], [true, false, 'Enter to set', 'dashed']);
    const tipBox = tip.getBoundingClientRect();
    checkK('the hint above the box, within the window',
      [tipBox.bottom <= box.getBoundingClientRect().top, tipBox.right <= innerWidth, tipBox.left >= 0], [true, true, true]);
    checkK('the hint moves nothing in the status bar', bar() === barBefore, true);
    await wait(1700);
    checkK('nothing sent after a pause either (chunk J set it after 0.4 s, a lower one after 1.5 s)', [limits(), state.limits[dir].mibps, box.value],
      [[], 1, '2']);
    type('1');
    checkK('the speed that applies typed back: not pending', [wrap.classList.contains('pending'), tip.hidden], [false, true]);

    // Enter sets it, once; the badge comes with the backend's answer.
    type('12');
    key('Enter');
    checkK('Enter sends it, once', limits(), [[true, 12]]);
    checkK('... with a token', sets()[0].token > 0, true);
    checkK('the box shows it, left, not pending', [box.value, document.activeElement === box, wrap.classList.contains('pending'), tip.hidden],
      ['12', false, false, true]);
    checkK('no badge before the backend answers', badgeView(), idle);
    echo();
    checkK('the answer: the box flashes green and the badge says it', badgeView(),
      [true, setText(12), setSaid(12), true, false]);
    checkK('the badge is a polite live region', [badge.getAttribute('role'), badge.getAttribute('aria-live')], ['status', 'polite']);
    checkK('the status bar shows the limit', [$('#total-limit').hidden, $('#total-limit').textContent], [false, barLimit(12)]);
    checkK('the other box neither sends nor shows anything', [sent.some((m) => m.type === 'setLimit' && m.dir === other),
      limitCtl[other].badge.classList.contains('show'), limitCtl[other].wrap.classList.contains('set')], [false, false, false]);
    const badgeBox = badge.getBoundingClientRect();
    const valueBox = box.getBoundingClientRect();
    checkK('the badge above the box, not over it, within the window',
      [badgeBox.bottom <= valueBox.top, badgeBox.top >= 0, badgeBox.left >= 0, badgeBox.right <= innerWidth, badgeBox.width > 60],
      [true, true, true, true, true]);
    checkK('the badge and the flash move nothing in the status bar', bar() === barBefore, true);
    sent.length = 0;
    await wait(1000);
    checkK('a second later: still shown, the check mark in the box', [badgeView()[0], getComputedStyle(wrap.querySelector('.limit-check')).opacity], [true, '1']);
    await wait(1400);
    checkK('gone after about two seconds, the limit kept in the status bar', [...badgeView(), $('#total-limit').textContent],
      [...idle, barLimit(12)]);
    checkK('nothing more sent', limits(), []);

    // An answer with another limit than the one asked for, or to a set overtaken by a later one:
    // no badge.
    box.focus();
    type('7');
    key('Enter');
    echo({ mibps: 12 });
    checkK('the backend answered with another limit: no badge, the one that applies in the box', [badgeView(), box.value], [idle, '12']);
    box.focus();
    type('7');
    key('Enter');
    const first = sets().pop();
    box.focus();
    type('8');
    key('Enter');
    onLimit(limitMsg({ on: true, mibps: 7, source: 'own' }, { token: first.token, dir }));
    checkK('the answer to an earlier set, overtaken: no badge', badgeView(), idle);
    echo();
    checkK('the later one\'s: the badge', badgeView()[1], setText(8));

    // Another set while the badge shows: it says the new one, for its whole time again.
    await wait(1000);
    box.focus();
    type('9');
    key('Enter');
    echo();
    checkK('a set while the badge shows: the new one', badgeView(), [true, setText(9), setSaid(9), true, false]);
    await wait(1200);
    checkK('... shown its whole time again, not gone with the first one\'s', badgeView()[0], true);
    await wait(1200);
    checkK('... then gone', badgeView(), idle);

    // Leaving the box sets what it holds; unchanged, nothing. Enter on the speed that applies sets
    // it again, and confirms it.
    sent.length = 0;
    box.focus();
    type('4');
    box.blur();
    checkK('leaving the box sends it', [limits(), box.value, wrap.classList.contains('pending')], [[[true, 4]], '4', false]);
    echo();
    checkK('... confirmed the same way', badgeView()[1], setText(4));
    noBadge();
    sent.length = 0;
    box.focus();
    box.blur();
    box.focus();
    type('4.0');
    box.blur();
    checkK('leaving the box unchanged (or the same speed typed another way) sends nothing, shows nothing',
      [limits(), box.value, badgeView()], [[], '4', idle]);
    box.focus();
    key('Enter');
    checkK('Enter on the speed that applies sends it again', limits(), [[true, 4]]);
    echo();
    checkK('... and confirms it', badgeView(), [true, setText(4), setSaid(4), true, false]);
    noBadge();

    // Escape: nothing sent, the speed that applies back.
    sent.length = 0;
    box.focus();
    type('9');
    key('Escape');
    checkK('Escape sends nothing and puts back the speed that applies',
      [limits(), box.value, state.limits[dir].mibps, wrap.classList.contains('pending'), tip.hidden, document.activeElement === box, badgeView()],
      [[], '4', 4, false, true, false, idle]);

    // A value that isn't a speed: red and why, from a moment after typing stops; nothing sent.
    box.focus();
    type('abc');
    checkK('not a speed: not pending, nothing said at once', [wrap.classList.contains('pending'), why.hidden, tip.hidden], [false, true, true]);
    await wait(450);
    checkK('... said once typing stops: red, why above the box', [limits(), why.hidden, why.textContent, box.classList.contains('bad'),
      box.getAttribute('aria-invalid'), tip.hidden], [[], false, '“abc” isn’t a number: type MiB/s, from 0.1 to 10000', true, 'true', true]);
    checkK('the note moves nothing in the status bar', bar() === barBefore, true);
    checkK('the note above the box', why.getBoundingClientRect().bottom <= box.getBoundingClientRect().top, true);
    type('0');
    checkK('saying why already: the new reason at once', why.textContent, 'At least 0.1 MiB/s');
    type('6');
    checkK('a speed again: the note goes, pending instead',
      [why.hidden, box.classList.contains('bad'), wrap.classList.contains('pending'), tip.hidden], [true, false, true, false]);
    type('0');
    key('Enter');
    checkK('Enter with one refused: nothing sent, the speed that applies back, the note stays a while',
      [limits(), box.value, why.hidden, why.textContent, box.classList.contains('bad'), document.activeElement === box, badgeView()],
      [[], '4', false, 'At least 0.1 MiB/s', false, false, idle]);
    await wait(450);
    checkK('... and nothing sent later', limits(), []);
    showLimitWhy(c, '');

    // The switch: off, "Download limit off" (neutral, no flash); on, the speed kept, its badge.
    const sw = c.sw;
    sw.click();
    checkK('the switch off sends it', limits(), [[false, 4]]);
    checkK('... no badge before the answer', badgeView(), idle);
    echo();
    checkK('"... limit off", neutral, no flash', badgeView(), [true, `${W} limit off`, `${W} speed limit off`, false, true]);
    checkK('the status bar without a limit', $('#total-limit').hidden, true);
    sw.click();
    checkK('the switch on sends the speed kept', limits(), [[false, 4], [true, 4]]);
    echo();
    checkK('set, the box flashing', badgeView(), [true, setText(4), setSaid(4), true, false]);
    checkK('... the box focused by the switch', document.activeElement === box, true);
    checkK('... its text selected, so a speed typed replaces it', [box.value, box.selectionStart, box.selectionEnd], ['4', 0, 1]);
    type('6');
    checkK('typing then: the badge gives way to "Enter to set", nothing sent', [badgeView(), wrap.classList.contains('pending'), tip.hidden, limits()],
      [idle, true, false, [[false, 4], [true, 4]]]);
    key('Escape');
    sw.click();
    echo();
    sw.click(); // on again, the box focused; a value typed before the answer comes
    type('7');
    echo();
    checkK('the answer comes while a value typed waits: no badge over "Enter to set"', [badgeView(), tip.hidden, limits().length],
      [idle, false, 4]);
    key('Escape');

    // A change by the speed schedule: its own hint, no badge. In the box focused with nothing
    // typed (as by the switch) it shows too, and leaving the box doesn't set the speed shown before.
    box.focus();
    sent.length = 0;
    onLimit(limitMsg({ on: true, mibps: 3, source: 'schedule', until: '24:00' }));
    checkK('focused, nothing typed: a change by the schedule shows in the box', [document.activeElement === box, box.value], [true, '3']);
    box.blur();
    checkK('... and leaving the box sets nothing', limits(), []);
    checkK('a change by the schedule: no badge, its hint, the limit in the status bar',
      [badgeView(), $('#limit-hint').hidden, $('#limit-hint').textContent, $('#total-limit').textContent],
      [idle, false, dir === 'up' ? '↑ Scheduled until 24:00' : 'Scheduled until 24:00', barLimit(3)]);

    // A speed the box shows rounded (2.55 as '2.6'): Enter, nothing typed, sets it exactly (no
    // override of the schedule by '2.6'); '2.6' typed is another speed, set on leaving.
    state.limits[dir].mibps = 2.55;
    renderLimit();
    sent.length = 0;
    box.focus();
    checkK('2.55 shown rounded', box.value, '2.6');
    key('Enter');
    checkK('Enter, nothing typed: the speed that applies, exactly', limits(), [[true, 2.55]]);
    echo();
    noBadge();
    box.focus();
    type('2.6');
    checkK('2.6 typed over 2.55: pending', wrap.classList.contains('pending'), true);
    box.blur();
    checkK('... and set on leaving', limits(), [[true, 2.55], [true, 2.6]]);
    echo();
    noBadge();

    // The window losing focus (Alt+Tab) blurs the box but leaves it the active element: nothing
    // set, still pending; leaving it then sets it.
    sent.length = 0;
    box.focus();
    type('1');
    box.dispatchEvent(new FocusEvent('blur'));
    checkK('the window left while typing: nothing sent, still pending', [limits(), document.activeElement === box,
      wrap.classList.contains('pending'), box.value], [[], true, true, '1']);
    box.blur();
    checkK('... leaving the box then sets it', limits(), [[true, 1]]);
    echo();
    noBadge();

    // Another limit by the schedule while the badge shows: the badge goes (it would say a limit
    // that no longer applies); the same limit again (only its 'until' changing) keeps it.
    box.focus();
    type('12');
    key('Enter');
    echo();
    onLimit(limitMsg({ on: true, mibps: 12, source: 'own', until: '23:00' }));
    checkK('the same limit again, no token: the badge stays', badgeView()[1], setText(12));
    onLimit(limitMsg({ on: true, mibps: 12, source: 'own', until: '22:00' }, { token: 999, dir: other }));
    checkK('the other direction\'s answer: the badge stays', badgeView()[1], setText(12));
    onLimit(limitMsg({ on: true, mibps: 3, source: 'schedule', until: '24:00' }));
    checkK('another limit by the schedule: the badge gone at once', badgeView(), idle);
    sent.length = 0;
    showLimitWhy(c, '');
    state.limits[dir] = { on: false, mibps: 5 };
    renderLimit();
  };
  await limitBoxChecks('down');
  await limitBoxChecks('up');

  // The two side by side: each its own set, token and badge; an answer for one direction never
  // confirms the other's set, even with the same token.
  {
    const d = limitCtl.down;
    const u = limitCtl.up;
    const badgeOn = (c) => c.badge.classList.contains('show');
    const msg = (more) => ({ type: 'limit', down: state.limits.down, up: state.limits.up, rules: state.schedule, ...more });
    state.limits.down = { on: true, mibps: 12, source: 'own' };
    state.limits.up = { on: true, mibps: 4, source: 'own' };
    renderLimit();
    check('6: both boxes show their own limit', [d.box.value, u.box.value, d.sw.checked, u.sw.checked], ['12', '4', true, true]);
    sent.length = 0;
    d.token = 41;
    u.token = 41;
    d.box.focus();
    d.box.value = '10';
    d.box.dispatchEvent(new Event('input', { bubbles: true }));
    d.box.dispatchEvent(new KeyboardEvent('keydown', { key: 'Enter', bubbles: true, cancelable: true }));
    u.box.focus();
    u.box.value = '3';
    u.box.dispatchEvent(new Event('input', { bubbles: true }));
    u.box.dispatchEvent(new KeyboardEvent('keydown', { key: 'Enter', bubbles: true, cancelable: true }));
    check('6: each box sends its own direction', sent.filter((m) => m.type === 'setLimit').map((m) => [m.dir, m.on, m.mibps, m.token]),
      [['down', true, 10, 42], ['up', true, 3, 42]]);
    state.limits.up = { on: true, mibps: 3, source: 'own' };
    onLimit(msg({ down: { on: true, mibps: 12, source: 'own' }, token: 42, dir: 'up' }));
    check('6: the upload answer (the same token): only the upload badge', [badgeOn(d), badgeOn(u), u.badge.querySelector('.shown').textContent],
      [false, true, '✓ Upload limit · 3 MiB/s']);
    onLimit(msg({ down: { on: true, mibps: 10, source: 'own' }, token: 42, dir: 'down' }));
    check('6: then the download answer: its own badge, the upload one stays', [badgeOn(d), badgeOn(u), d.badge.querySelector('.shown').textContent],
      [true, true, '✓ Download limit · 10 MiB/s']);
    // The schedule: one hint for both, marked when they differ.
    onLimit(msg({ down: { on: true, mibps: 5, source: 'schedule', until: '24:00' }, up: { on: true, mibps: 2, source: 'schedule', until: '24:00' } }));
    check('6: both scheduled alike: one hint', $('#limit-hint').textContent, 'Scheduled until 24:00');
    onLimit(msg({ down: { on: true, mibps: 5, source: 'schedule', until: '24:00' }, up: { on: false, mibps: 2, source: 'change', until: '21:30' } }));
    check('6: apart: each marked', $('#limit-hint').textContent, '↓ Scheduled until 24:00 · ↑ Schedule resumes at 21:30');
    check('6: ... its tooltip in words', $('#limit-hint').title,
      'Speed schedule (Settings → Transfers)\nDownloads: Scheduled until 24:00\nUploads: Schedule resumes at 21:30');
    onLimit(msg({ down: { on: false, mibps: 12, source: 'own' }, up: { on: false, mibps: 4, source: 'own' } }));
    check('6: no schedule: no hint', $('#limit-hint').hidden, true);
    endLimitBadge(d);
    endLimitBadge(u);

    // At the narrowest window (760 DIP, about 744 CSS px inside; at 150 % the same CSS px) with both
    // limits on, both directions moving, a long total and the schedule's hint for both: the bar on
    // one line, nothing past its edge, the controls where they were whatever the totals say.
    const footer = document.querySelector('footer.bar.status');
    const widthWas = footer.style.width;
    footer.style.width = '740px';
    state.limits.down = { on: true, mibps: 10000, source: 'change', until: 'Sat 06:00' };
    state.limits.up = { on: true, mibps: 2.5, source: 'schedule', until: '24:00' };
    state.queue = [file(311, { status: 'running' }), file(312, { status: 'running', dir: 'up', into: '/srv', source: 'E:\\u', dest: '', local: 'E:\\u' })];
    renderQueue();
    renderLimit();
    onSpeed({ type: 'speed', total: 9999.9 * 1048576, up: 2.5 * 1048576 });
    const kids = () => [...footer.children].filter((e) => !e.hidden && getComputedStyle(e).display !== 'none');
    const fr = footer.getBoundingClientRect();
    const rects = () => kids().map((e) => e.getBoundingClientRect());
    const mid = (r) => r.top + r.height / 2;
    const ctlBoxes = () => JSON.stringify([d.box, u.box, d.sw, u.sw].map((e) => boxOf(`#${e.id}`)));
    check('6 narrow: nothing past the bar', [footer.scrollWidth <= footer.clientWidth, rects().every((r) => r.left >= fr.left - 0.5 && r.right <= fr.right + 0.5)],
      [true, true]);
    const mids = rects().filter((r) => r.height > 0).map(mid);
    check('6 narrow: one line', Math.max(...mids) - Math.min(...mids) <= 1, true);
    check('6 narrow: the hint shows', [$('#limit-hint').hidden, $('#limit-hint').getBoundingClientRect().width > 20], [false, true]);
    out.push(`INFO status bar at 740: ${JSON.stringify(kids().map((e) => [e.id || e.className, Math.round(e.getBoundingClientRect().width)]))}`);
    const before = ctlBoxes();
    onSpeed({ type: 'speed', total: 1, up: 2 });
    check('6 narrow: the totals changing move no control', ctlBoxes() === before, true);
    check('6 narrow: the badge within the window', (() => {
      showLimitSet(u, 2.5);
      const b = u.badge.getBoundingClientRect();
      endLimitBadge(u);
      return [b.right <= fr.right + 0.5, b.left >= 0];
    })(), [true, true]);
    // Downloads only (the form from before uploads), its limit after the total: the same.
    state.limits.up = { on: false, mibps: 2.5, source: 'own' };
    state.queue = Array.from({ length: 12 }, (_, k) => file(320 + k, { status: 'running' }));
    renderQueue();
    renderLimit();
    onSpeed({ type: 'speed', total: 999.9 * 1073741824, up: 0 });
    const narrowDown = ctlBoxes();
    check('6 narrow, downloads only: nothing past the bar, the total in its tooltip',
      [footer.scrollWidth <= footer.clientWidth, rects().every((r) => r.left >= fr.left - 0.5 && r.right <= fr.right + 0.5),
        $('#total-speed').title], [true, true, 'Downloads: 999.9 GiB/s (limit 10000 MiB/s) · 12 running']);
    onSpeed({ type: 'speed', total: 5, up: 0 });
    check('6 narrow, downloads only: the total changing moves no control', ctlBoxes() === narrowDown, true);
    out.push(`INFO status bar at 740, downloads only: ${JSON.stringify(kids().map((e) => [e.id || e.className, Math.round(e.getBoundingClientRect().width)]))}`);
    // Nothing running, both limits on and the hint marked for each: the idle text with both limits
    // gives way too (review, chunk 6: it ran 24 px past the window), and the controls stay put
    // whatever the values.
    const fits = () => [footer.scrollWidth <= footer.clientWidth, rects().every((r) => r.left >= fr.left - 0.5 && r.right <= fr.right + 0.5)];
    const idle = (down, up) => {
      state.limits.down = { on: true, mibps: down, source: 'change', until: 'Sat 06:00' };
      state.limits.up = { on: true, mibps: up, source: 'schedule', until: 'Sun 23:00' };
      renderLimit();
      onSpeed({ type: 'speed', total: 0, up: 0 });
    };
    state.queue = [];
    renderQueue();
    idle(2.5, 1000);
    check('6 narrow, nothing running, both limits: nothing past the bar', fits(), [true, true]);
    const idleBoxes = ctlBoxes();
    idle(5, 2);
    check('6 narrow, nothing running, both limits: other values move no control', [fits(), ctlBoxes() === idleBoxes], [[true, true], true]);
    // The upload limit alone, changed during its schedule.
    state.limits.down = { on: false, mibps: 5, source: 'own' };
    state.limits.up = { on: true, mibps: 10, source: 'change', until: 'Sat 06:00' };
    renderLimit();
    onSpeed({ type: 'speed', total: 0, up: 0 });
    check('6 narrow, nothing running, the upload limit alone: nothing past the bar', [fits(), $('#limit-hint').hidden], [[true, true], false]);
    out.push(`INFO status bar at 740, nothing running: ${JSON.stringify(kids().map((e) => [e.id || e.className, Math.round(e.getBoundingClientRect().width)]))}`);
    footer.style.width = widthWas;
    state.queue = [];
    renderQueue();
    state.limits.down = { on: false, mibps: 5 };
    state.limits.up = { on: false, mibps: 5 };
    renderLimit();
    sent.length = 0;
  }

  // ---- chunk 6 (UPLOADS.md 6.3): the speed schedule's ↓ and ↑ boxes -------------------------------
  {
    const all = ['mon', 'tue', 'wed', 'thu', 'fri', 'sat', 'sun'];
    const own = { on: false, mibps: 5, source: 'own' };
    const schedules = () => sent.filter((m) => m.type === 'setSchedule').map((m) => JSON.parse(JSON.stringify(m.rules)));
    const rows = () => [...document.querySelectorAll('#schedule-rules .rule')];
    const speeds = () => rows().map((r) => [r.querySelector('[data-field=mibps]').value, r.querySelector('[data-field=upMiBps]').value]);
    const whyOf = (i) => [rows()[i].querySelector('.rule-why').hidden, rows()[i].querySelector('.rule-why').textContent];
    const edit = (i, field, text, how = 'change') => {
      const input = rows()[i].querySelector(`[data-field=${field}]`);
      input.value = text;
      if (how === 'change') input.dispatchEvent(new Event('change', { bubbles: true }));
      else input.dispatchEvent(new KeyboardEvent('keydown', { key: how, bubbles: true, cancelable: true }));
      return input;
    };
    sent.length = 0;
    onLimit({ type: 'limit', down: own, up: own, rules: [
      { days: all, from: '18:00', to: '00:00', mibps: 5 },
      { days: ['sat', 'sun'], from: '00:00', to: '00:00', upMiBps: 2 },
      { days: ['mon'], from: '20:00', to: '22:00', mibps: 3, upMiBps: 1 },
    ] });
    check('6 schedule: a ↓ and an ↑ box per time, blank where it doesn\'t limit', speeds(), [['5', ''], ['', '2'], ['3', '1']]);
    check('6 schedule: the boxes marked ↓ and ↑', [...rows()[0].querySelectorAll('.rule-dir')].map((e) => e.textContent), ['↓', '↑']);
    check('6 schedule: ... and named', [...rows()[0].querySelectorAll('input.num')].map((e) => e.getAttribute('aria-label')),
      ['Download speed in MiB/s', 'Upload speed in MiB/s']);
    edit(0, 'upMiBps', '4');
    check('6 schedule: an ↑ speed typed: sent beside the ↓ one', schedules().pop()[0], { days: all, from: '18:00', to: '00:00', mibps: 5, upMiBps: 4 });
    edit(0, 'mibps', '');
    check('6 schedule: ↓ blanked: downloads not limited by it (no speed sent)', schedules().pop()[0], { days: all, from: '18:00', to: '00:00', upMiBps: 4 });
    check('6 schedule: ... its box blank', speeds()[0], ['', '4']);
    sent.length = 0;
    const lone = edit(1, 'upMiBps', '');
    check('6 schedule: the only speed blanked: refused, why said, nothing sent', [lone.value, schedules().length, ...whyOf(1)],
      ['2', 0, false, 'A time needs a speed: ↓ for downloads, ↑ for uploads, or both']);
    const bad = edit(2, 'upMiBps', '0');
    check('6 schedule: not a speed: refused with why', [bad.value, schedules().length, ...whyOf(2)], ['1', 0, false, 'At least 0.1 MiB/s']);
    edit(2, 'upMiBps', '9', 'Escape');
    check('6 schedule: Escape puts it back, sends nothing', [speeds()[2], schedules().length], [['3', '1'], 0]);
    edit(1, 'mibps', '2,5', 'Enter');
    check('6 schedule: Enter sets ↓ on an ↑-only time', [schedules().pop()[1], whyOf(1)],
      [{ days: ['sat', 'sun'], from: '00:00', to: '00:00', upMiBps: 2, mibps: 2.5 }, [true, '']]);
    sent.length = 0;
    $('#schedule-add').click();
    check('6 schedule: a new time limits downloads at 5 MiB/s, as before', [speeds().pop(), schedules().pop().pop()],
      [['5', ''], { days: all, from: '18:00', to: '00:00', mibps: 5 }]);
    // The backend's echo: the same rules aren't drawn again (a field being edited keeps what it
    // holds); rules that differ only in an upload speed are.
    const one = (up) => [{ days: all, from: '18:00', to: '00:00', mibps: 5, upMiBps: up }];
    onLimit({ type: 'limit', down: own, up: own, rules: one(1) });
    rows()[0].querySelector('[data-field=upMiBps]').value = '1.5'; // typed, not set yet
    onLimit({ type: 'limit', down: own, up: own, rules: one(1) });
    check('6 schedule: the same rules again: not drawn again', speeds(), [['5', '1.5']]);
    onLimit({ type: 'limit', down: own, up: own, rules: one(7) });
    check('6 schedule: only an ↑ speed differs: drawn again', speeds(), [['5', '7']]);

    // "Now": with rules for downloads only, as before; otherwise each direction marked.
    const now = (rules, down, up) => {
      onLimit({ type: 'limit', down, up, rules });
      return $('#schedule-now').textContent;
    };
    const downRule = { days: all, from: '18:00', to: '00:00', mibps: 5 };
    const upRule = { days: ['sat'], from: '21:00', to: '23:00', upMiBps: 2 };
    check('6 schedule: "Now", downloads only: as before', now([downRule], { on: true, mibps: 5, source: 'schedule', until: '24:00' }, own),
      'Now: 5 MiB/s until 24:00');
    check('6 schedule: "Now" with upload speeds: each direction',
      now([downRule, upRule], { on: true, mibps: 5, source: 'schedule', until: '24:00' }, { ...own, until: '21:00', nextMiBps: 2 }),
      '↓ Now: 5 MiB/s until 24:00 · ↑ No scheduled limit now; next: 21:00 at 2 MiB/s');
    check('6 schedule: "Now", uploads only', now([upRule], own, { on: true, mibps: 2, source: 'schedule', until: '23:00' }),
      '↑ Now: 2 MiB/s until 23:00');
    onLimit({ type: 'limit', down: own, up: own, rules: [] });
    check('6 schedule: no rules, no "Now"', [rows().length, $('#schedule-now').textContent], [0, '']);
    state.limits.down = { on: false, mibps: 5 };
    state.limits.up = { on: false, mibps: 5 };
    renderLimit();
    sent.length = 0;
  }

  // A big file that has its place but waits for the folder's small files: Waiting, muted, why in
  // its tooltip; it can be paused or skipped as a queued one; it sorts after running files.
  const waitKids = [{ path: 'big1.bin', size: 5e7, status: 'waiting', bytes: 0 }, { path: 'big2.bin', size: 6e7, status: 'queued', bytes: 0 },
    { path: 's.txt', size: 900, status: 'running', bytes: 100 }];
  state.queue = [folder({ id: 97, files: counts({ total: 3, queued: 2, running: 1, held: 1 }) })];
  renderQueue();
  feed(97, waitKids);
  const v97 = (i) => fileView(dl.byId.get(97), dl.stores.get(97), i);
  const why = 'Waits for the folder’s small files: they use its connections; big files follow';
  check('G: Waiting, muted, why in its tooltip', [v97(0).word, v97(0).wordCls, v97(0).statusTip], ['Waiting', 'muted', why]);
  check('G: on its row', [el('f97:0').querySelector('.dl-word').textContent, el('f97:0').querySelector('.dl-word').className], ['Waiting', 'dl-word muted']);
  check('G: no speed or time left while it waits', [v97(0).speed, v97(0).eta], ['', '']);
  check('G: Pause and Skip, as a queued file', fileActs(dl.byId.get(97), dl.stores.get(97), 0).map((s) => s && s[0]), ['pause', 'skip']);
  check('G: one queued for At once stays Queued', v97(1).word, 'Queued');
  dl.show = 'unfinished';
  check('G: Unfinished shows it', fileMatches(dl.stores.get(97), 0), true);
  dl.show = 'all';
  head('status').click();
  check('G: by Status: running, then waiting, then queued', keys().filter((k) => k.startsWith('f97:')), ['f97:2', 'f97:0', 'f97:1']);
  head('status').click();
  head('status').click();
  check('G: the folder\'s Status tooltip says why while it is so',
    dlView(dl.byId.get(97)).statusTip.includes('A big file waits for the folder’s small files: they use its connections; big files follow'), true);
  check('G: two of them', dlView(folder({ files: counts({ held: 2 }) })).statusTip.includes('2 big files wait for the folder’s small files'), true);
  check('G: not while the folder is paused', dlView(folder({ status: 'paused', files: counts({ held: 2 }) })).statusTip.includes('small files'), false);
  delta(97, [[0, FS.running, 1048576, 2097152, 23, 2]]);
  check('G: reading: Downloading, with its speed', [v97(0).word, v97(0).speed], ['Downloading', '2.0 MiB/s']);
  folderOpen.clear();

  // ---- H: opening finished files (DOWNLOADS-UI.md, chunk H) ----------------------------------------
  // A double-click, the menu's Open and Ctrl+Enter open a finished file in its app, by the row's id
  // (and its folder's generation and index); nothing unfinished opens. A finished folder download's
  // menu has Open folder; a double-click on a folder's row does what a click does. A program is
  // asked about first: Run or Cancel, the focus on Cancel, Esc cancels.
  dlSort.key = '';
  showDlOrder();
  clearSel();
  dl.cursor = '';
  const openKids = [
    { path: 'notes.txt', size: 5, status: 'done', bytes: 5 },
    { path: 'photo.jpg', size: 9, status: 'running', bytes: 3 },
    { path: 'run.bat', size: 7, status: 'done', bytes: 7 },
    { path: 'gone.bin', size: 9, status: 'failed', bytes: 0, error: 'permission denied' },
    { path: 'big.bin', size: 9, status: 'queued', bytes: 0 },
    { path: 'skip.bin', size: 9, status: 'skipped', bytes: 0 },
  ];
  state.queue = [
    folder({ id: 70, gen: 5, files: counts({ total: 6, queued: 1, running: 1, done: 2, failed: 1, skipped: 1 }) }),
    file(71, { status: 'done', total: 5, bytes: 5 }),
    file(72, { status: 'running', total: 50, bytes: 5 }),
    folder({ id: 73, gen: 2, status: 'done', expanded: false, files: counts({ total: 1, queued: 0, done: 1 }) }),
    file(74, { status: 'failed', total: 5, bytes: 0, error: 'boom' }),
    file(75, { status: 'cancelled' }),
    file(76, { status: 'skipped', total: 5, bytes: 0 }),
  ];
  renderQueue();
  onFiles({ type: 'files', id: 70, gen: 5, from: 0, total: 6, rows: openKids.map(kidRow) });
  // A press, its release and click, as the mouse makes them; `detail` is the click count.
  const press = (target, detail, mods = {}) => {
    const r = target.getBoundingClientRect();
    const at = { bubbles: true, cancelable: true, button: 0, detail, clientX: r.x + 4, clientY: r.y + 4, ...mods };
    target.dispatchEvent(new MouseEvent('mousedown', at));
    target.dispatchEvent(new MouseEvent('mouseup', at));
    target.dispatchEvent(new MouseEvent('click', at));
  };
  const dblclick = (k, sel = '.dl-text', mods = {}) => {
    const target = el(k).querySelector(sel);
    press(target, 1, mods);
    press(target, 2, mods);
  };
  const opens = () => sent.filter((m) => m.type === 'openFile' || m.type === 'openDir').map((m) => JSON.stringify(m));
  const openFile70 = (index) => JSON.stringify({ type: 'openFile', id: 70, gen: 5, index });
  check('H: the rows', keys(), ['d70', 'f70:0', 'f70:1', 'f70:2', 'f70:3', 'f70:4', 'f70:5', 'd71', 'd72', 'd73', 'd74', 'm74:error', 'd75', 'd76']);
  sent.length = 0;
  dblclick('f70:0');
  check('H: a double-click opens a finished file of a folder, by its index', opens(), [openFile70(0)]);
  check('H: and selects it, as a click', selKeys(), ['f70:0']);
  sent.length = 0;
  dblclick('d71');
  check('H: a finished file download, by its id', opens(), [JSON.stringify({ type: 'openFile', id: 71 })]);
  sent.length = 0;
  for (const k of ['f70:1', 'f70:3', 'f70:4', 'f70:5', 'd70', 'd72', 'd73', 'd74', 'd75', 'd76']) dblclick(k);
  check('H: nothing else opens: running, failed, queued, skipped, cancelled, a folder (finished too)', opens(), []);
  check('H: a double-click there is a click', selKeys(), ['d76']);
  sent.length = 0;
  dblclick('f70:0', '.dl-text', { ctrlKey: true });
  dblclick('f70:0', '.dl-text', { shiftKey: true });
  check('H: not with Ctrl or Shift (they select)', opens(), []);
  sent.length = 0;
  dblclick('f70:0', '[data-act="show"]');
  check('H: on a row\'s button, its button acts', [opens(), sent.filter((m) => m.type === 'showFile').length], [[], 2]);
  // A single click opens nothing.
  sent.length = 0;
  press(el('f70:2').querySelector('.dl-text'), 1);
  check('H: a click opens nothing', opens(), []);

  // The menu: Open first on one finished file, with its key; Open folder on a finished folder.
  const labels = () => dlMenu().filter((m) => m.label).map((m) => m.label);
  selectDl(rowOf('f70:0'));
  check('H: a finished file\'s menu: Open first', [labels()[0], dlMenu()[0].key, labels().includes('Show in folder')], ['Open', 'Ctrl+Enter', true]);
  sent.length = 0;
  dlMenu()[0].act();
  check('H: Open opens it', opens(), [openFile70(0)]);
  for (const k of ['f70:1', 'f70:3', 'f70:4', 'f70:5']) {
    selectDl(rowOf(k));
    check(`H: no Open on an unfinished file (${k})`, labels().includes('Open'), false);
  }
  selectDl(rowOf('f70:0'));
  selectDl(rowOf('f70:2'), { extend: true });
  check('H: no Open with several selected', labels().includes('Open'), false);
  selectDl(rowOf('d71'));
  check('H: a finished file download: Open first', [labels()[0], dlMenu()[0].key], ['Open', 'Ctrl+Enter']);
  sent.length = 0;
  dlMenu()[0].act();
  check('H: by its id', opens(), [JSON.stringify({ type: 'openFile', id: 71 })]);
  selectDl(rowOf('d73'));
  check('H: a finished folder download: Open folder first', labels()[0], 'Open folder');
  sent.length = 0;
  dlMenu()[0].act();
  check('H: its folder in Explorer', opens(), [JSON.stringify({ type: 'openDir', id: 73 })]);
  for (const k of ['d70', 'd72', 'd74', 'd75', 'd76']) {
    selectDl(rowOf(k));
    check(`H: no Open on an unfinished download (${k})`, labels().filter((l) => l.startsWith('Open')), []);
  }
  selectDl(rowOf('d71'));
  selectDl(rowOf('d73'), { extend: true });
  check('H: no Open with several downloads selected', labels().filter((l) => l.startsWith('Open')), []);

  // The keys: Ctrl+Enter opens the cursor's finished row; Enter still shows it in its folder; the
  // menu key's menu has Open.
  clearSel();
  grid.focus();
  setDlCursor(rowOf('f70:0'));
  sent.length = 0;
  key('Enter', { ctrlKey: true });
  check('H: Ctrl+Enter opens the cursor\'s finished file', opens(), [openFile70(0)]);
  sent.length = 0;
  key('Enter');
  check('H: Enter still shows it in its folder', sent.map((m) => `${m.type}:${m.index}`), ['showFile:0']);
  sent.length = 0;
  for (const k of ['f70:1', 'f70:3', 'd72', 'd74']) {
    setDlCursor(rowOf(k));
    key('Enter', { ctrlKey: true });
  }
  check('H: Ctrl+Enter on unfinished rows: nothing', sent.length, 0);
  setDlCursor(rowOf('d73'));
  key('Enter', { ctrlKey: true });
  check('H: Ctrl+Enter on a finished folder opens its folder', opens(), [JSON.stringify({ type: 'openDir', id: 73 })]);
  clearSel();
  setDlCursor(rowOf('f70:2'));
  key('ContextMenu');
  const firstItem = () => $('#menu').querySelector('button .text').textContent;
  check('H: the menu key: Open first', [$('#menu').hidden, firstItem()], [false, 'Open']);
  closeMenu();
  clearSel();
  setDlCursor(rowOf('f70:1'));
  key('F10', { shiftKey: true });
  check('H: Shift+F10 on an unfinished file: no Open', [$('#menu').hidden, [...$('#menu').querySelectorAll('button .text')].some((t) => t.textContent === 'Open')], [false, false]);
  closeMenu();

  // A program is asked about first (the backend's 'openAsk'): Run or Cancel, the focus on Cancel.
  const ask70 = { type: 'openAsk', id: 70, gen: 5, index: 2, name: 'run.bat', server: 'Main' };
  sent.length = 0;
  onOpenAsk(ask70);
  check('H: the question', [$('#modal').hidden, $('#modal-title').textContent, $('#modal-body').textContent, $('#modal-ok').textContent,
    $('#modal-cancel').textContent], [false, 'Run “run.bat”?', 'It came from Main.', 'Run', 'Cancel']);
  check('H: the focus on Cancel', document.activeElement === $('#modal-cancel'), true);
  key('Enter', { ctrlKey: true }); // the table's keys wait while it is open
  document.dispatchEvent(new KeyboardEvent('keydown', { key: 'Escape', bubbles: true, cancelable: true }));
  check('H: Esc cancels: nothing runs', [$('#modal').hidden, sent.length], [true, 0]);
  onOpenAsk(ask70);
  $('#modal-cancel').click();
  check('H: Cancel: nothing runs', [$('#modal').hidden, sent.length], [true, 0]);
  onOpenAsk(ask70);
  $('#modal-ok').click();
  check('H: Run: the same row again, to run', sent.map((m) => JSON.stringify(m)), [JSON.stringify({ type: 'openFile', id: 70, gen: 5, index: 2, run: true })]);
  sent.length = 0;
  onOpenAsk({ type: 'openAsk', id: 71, name: 'setup.exe', server: 'Box' });
  check('H: a file download\'s question', $('#modal-body').textContent, 'It came from Box.');
  $('#modal-ok').click();
  check('H: run by its id', sent.map((m) => JSON.stringify(m)), [JSON.stringify({ type: 'openFile', id: 71, run: true })]);
  onOpenAsk({ type: 'openAsk', id: 71, name: 'invoice‮fdp.exe', server: '<b>x</b>' });
  check('H: a name that would read backwards shows its mark; the server is text',
    [$('#modal-title').textContent, $('#modal-body').textContent], ['Run “invoice⟨U+202E⟩fdp.exe”?', 'It came from <b>x</b>.']);
  closeModal(false);
  showModal({ title: 'Another question', html: '', ok: 'OK' });
  onOpenAsk(ask70);
  check('H: never over another question', $('#modal-title').textContent, 'Another question');
  closeModal(false);
  // A file download Skip ended by keeping the user's own file: done, but grab wrote nothing there.
  state.queue.push(file(77, { status: 'done', total: 5, bytes: 0, note: 'skipped: your file is kept', kept: true }));
  renderQueue();
  sent.length = 0;
  dblclick('d77');
  selectDl(rowOf('d77'));
  check('H: a file Skip kept: no Open, a double-click sends nothing', [labels().filter((l) => l.startsWith('Open')), opens()], [[], []]);
  grid.focus();
  setDlCursor(rowOf('d77'));
  key('Enter', { ctrlKey: true });
  check('H: nor Ctrl+Enter', opens(), []);
  clearSel();
  dl.cursor = '';
  folderOpen.clear();

  // ---- C: performance (DOWNLOADS-UI.md 14, C) ----------------------------------------------------
  const synth = (n, from, count) => Array.from({ length: count }, (_, j) => {
    const k = from + j;
    return [`dir${String(Math.floor(k / 1000)).padStart(3, '0')}/file${String(k).padStart(6, '0')}.bin`, 4096 + ((k * 7919) % 1048576), 0, 0, 2];
  });
  const median = (a) => a.slice().sort((x, y) => x - y)[Math.floor(a.length / 2)];
  const p95 = (a) => a.slice().sort((x, y) => x - y)[Math.min(a.length - 1, Math.floor(a.length * 0.95))];
  const ms = (x) => Math.round(x * 10) / 10;
  const perf = {};
  // 10,000 files: opening the folder to its first paint, in two chunks as the backend sends them.
  state.queue = [folder({ id: 30, expanded: false, files: counts({ total: 10000 }) })];
  folderOpen.clear();
  renderQueue();
  await frame();
  let t0 = performance.now();
  setFolderOpen(dl.byId.get(30), true);
  onFiles({ type: 'files', id: 30, gen: 1, from: 0, total: 10000, rows: synth(10000, 0, 5000) });
  onFiles({ type: 'files', id: 30, gen: 1, from: 5000, total: 10000, rows: synth(10000, 5000, 5000) });
  await frame();
  perf.open10k = ms(performance.now() - t0);
  check('C perf: 10,000 files open to the first paint <= 150 ms', perf.open10k <= 150, true);
  check('C perf: DOM rows <= 150', dl.pool.length <= DL_POOL, true);
  // A scroll from the top to the bottom, a step per frame: the work per frame and the frames.
  const work = [];
  const gaps = [];
  let last = performance.now();
  for (let y = 0; y <= body.scrollHeight; y += 100 * DL_ROW) {
    const w0 = performance.now();
    body.scrollTop = y;
    renderDlBody();
    work.push(performance.now() - w0);
    await frame();
    const now = performance.now();
    gaps.push(now - last);
    last = now;
  }
  perf.scrollWorkP95 = ms(p95(work));
  perf.scrollFrameP95 = ms(p95(gaps.slice(1)));
  check('C perf: scroll work per frame p95 <= 16 ms', perf.scrollWorkP95 <= 16, true);
  body.scrollTop = 0;
  t0 = performance.now();
  head('size').click();
  perf.sortSize10k = ms(performance.now() - t0);
  check('C perf: a sort of 10,000 by size <= 100 ms', perf.sortSize10k <= 100, true);
  head('size').click();
  head('size').click();
  // 8 files running and 300 landing a second, 4 ticks a second for 5 s: the page's time in them.
  let busy = 0;
  let biggest = 0;
  const run = Array.from({ length: 8 }, (_, k) => 9000 + k);
  t0 = performance.now();
  for (let tick = 0; tick < 20; ++tick) {
    const rows = run.map((i) => [i, FS.running, tick * 100000, 4194304, 30 - tick, 2]);
    for (let k = 0; k < 75; ++k) rows.push([tick * 75 + k, FS.done, 5000, 0, null, 2]);
    const msg = { type: 'fileDelta', id: 30, gen: 1, rows };
    biggest = Math.max(biggest, JSON.stringify(msg).length);
    const q = folder({ id: 30, bytes: tick * 1e6, total: 1e9, speed: 4e7, files: counts({ total: 10000, done: tick * 75, running: 8 }) });
    const w0 = performance.now();
    onQueueDelta({ type: 'queueDelta', items: [q], parallel: 4 });
    onFileDelta(msg);
    refreshFiles();
    busy += performance.now() - w0;
    await new Promise((r) => setTimeout(r, 250));
  }
  perf.cpuPct = ms((100 * busy) / (performance.now() - t0));
  perf.deltaBytes = biggest;
  check('C perf: page time with 8 running and 300 landing a second <= 5% of a core', perf.cpuPct <= 5, true);
  check('C perf: a tick\'s fileDelta <= 20 KB', perf.deltaBytes <= 20000, true);
  // 177,191 files: the whole list in chunks of 5,000, one per turn, input answered between them.
  state.queue = [folder({ id: 31, expanded: false, files: counts({ total: 177191 }) })];
  folderOpen.clear();
  renderQueue();
  await frame();
  const heap0 = performance.memory ? performance.memory.usedJSHeapSize : 0;
  const chunkTimes = [];
  t0 = performance.now();
  setFolderOpen(dl.byId.get(31), true);
  for (let from = 0; from < 177191; from += 5000) {
    const rows = synth(177191, from, Math.min(5000, 177191 - from));
    const c0 = performance.now();
    onFiles({ type: 'files', id: 31, gen: 1, from, total: 177191, rows });
    chunkTimes.push(performance.now() - c0);
    await tick();
  }
  await frame();
  perf.list177k = ms(performance.now() - t0);
  perf.chunkMax = ms(Math.max(...chunkTimes));
  perf.chunkMedian = ms(median(chunkTimes));
  perf.heapMB = performance.memory ? ms((performance.memory.usedJSHeapSize - heap0) / 1048576) : null;
  check('C perf: 177,191 files listed <= 2 s', perf.list177k <= 2000, true);
  check('C perf: each chunk leaves the input free (<= 50 ms)', perf.chunkMax <= 50, true);
  check('C perf: JS heap <= +60 MB', perf.heapMB === null || perf.heapMB <= 60, true);
  check('C perf: every file a row', dl.n, 177192);
  t0 = performance.now();
  head('name').click();
  perf.sortName177k = ms(performance.now() - t0);
  check('C perf: 177,191 by name on a click <= 1 s', perf.sortName177k <= 1000, true);
  t0 = performance.now();
  head('size').click();
  perf.sortSize177k = ms(performance.now() - t0);
  check('C perf: 177,191 by size on a click <= 1 s', perf.sortSize177k <= 1000, true);
  head('size').click();
  head('size').click();
  t0 = performance.now();
  setDlShow('unfinished');
  setDlShow('all');
  perf.filter177kTwice = ms(performance.now() - t0);
  out.push(`INFO perf: ${JSON.stringify(perf)}`);
  // The head keeps one line at every width, Show and Go to running too (decision 2).
  state.queue = [file(50, { status: 'running', bytes: 5, total: 100, speed: 9, eta: 5 })];
  renderQueue();
  const headAt = {};
  for (const w of [716, 900, 1250]) {
    panel.style.width = `${w}px`;
    updateDlStep();
    const h = $('.downloads-head');
    const tops = [...h.children].filter((c) => !c.hidden && getComputedStyle(c).display !== 'none').map((c) => Math.round(c.getBoundingClientRect().top + c.getBoundingClientRect().height / 2));
    headAt[w] = [h.scrollWidth <= h.clientWidth, Math.max(...tops) - Math.min(...tops) <= 2, Math.round(h.getBoundingClientRect().height),
      [...h.children].map((c) => Math.round(c.getBoundingClientRect().width))];
  }
  out.push(`INFO head: ${JSON.stringify(headAt)}`);
  check('C: the head keeps one line at 716, 900 and 1250 px', Object.values(headAt).map((v) => v[0] && v[1]), [true, true, true]);
  panel.style.width = '1250px';
  updateDlStep();
  panel.style.height = '';
  folderOpen.clear();
  state.queue = [];
  renderQueue();

  // ---- I: the split moves by the grip on the panel's top edge and by the head's free space ----
  {
    const grip = $('#split-grip');
    const dhead = $('.downloads-head');
    const title = dhead.querySelector('.title');
    const spacer = dhead.querySelector('.spacer');
    const flexWas = panel.style.flex;
    panel.style.flex = ''; // the panel's height from the split again (--dl-h), as in the window
    panel.style.width = '';
    panel.style.height = '';
    state.queue = [];
    renderQueue();
    check('I: hidden with an empty queue, the grip with it', [panel.hidden, grip.getClientRects().length], [true, 0]);
    state.queue = [file(60, { status: 'running', bytes: 5, total: 100, speed: 9, eta: 5 }), file(61), file(62, { status: 'paused', bytes: 5, total: 100 })];
    renderQueue();
    clearTimeout(split.keyTimer);
    split.share = split.saved = SPLIT.def;
    applySplit();
    await frame();
    updateDlStep();
    renderDlBody();
    const H = () => splitLimits().H;
    check('I: no band of its own any more', document.getElementById('split'), null);
    check('I: the grip is the separator, in the panel', [grip.parentElement === panel, grip.getAttribute('role'), grip.getAttribute('aria-orientation'),
      grip.tabIndex, grip.getAttribute('aria-label'), grip.getClientRects().length > 0], [true, 'separator', 'horizontal', 0, 'Resize the list and Downloads', true]);
    const stops = [...panel.querySelectorAll('button, select, [tabindex]')].filter((e) => e.tabIndex >= 0 && !e.disabled && e.getClientRects().length);
    check('I: Tab reaches the grip first, before the head\'s controls and the table', [stops[0] === grip, stops.indexOf($('#queue')) > stops.indexOf(grip)], [true, true]);
    check('I: the panel takes 45% of H', [Math.abs(split.px - Math.round(SPLIT.def * H())) <= 1, Math.round(panel.getBoundingClientRect().height)], [true, split.px]);
    const pct = (h) => String(Math.round(100 * (1 - h / H())));
    const aria = () => [grip.getAttribute('aria-valuenow'), grip.getAttribute('aria-valuemin'), grip.getAttribute('aria-valuemax')];
    check('I: its values as chunk A\'s (the view above\'s share, in %)', aria(), [pct(split.px), pct(splitLimits().hi), pct(splitLimits().lo)]);

    // Where it sits: a 40 x 4 px bar centred on the top edge, inside the border, clear of the
    // rounded corners, over no control; at the narrow steps too.
    const place = {};
    for (const w of [716, 900, 1250, 0]) {
      panel.style.width = w ? `${w}px` : '';
      updateDlStep();
      const p = panel.getBoundingClientRect();
      const ps = getComputedStyle(panel);
      const g = grip.getBoundingClientRect();
      const after = getComputedStyle(grip, '::after');
      const bar = { x: g.left + parseFloat(after.left), y: g.top + parseFloat(after.top), w: parseFloat(after.width), h: parseFloat(after.height) };
      const radius = parseFloat(ps.borderTopLeftRadius);
      const inner = p.top + parseFloat(ps.borderTopWidth);
      const controls = [...dhead.children].filter((c) => !c.matches('.title, .spacer') && c.getClientRects().length);
      const over = controls.filter((c) => { const r = c.getBoundingClientRect(); return r.top < g.bottom && r.bottom > g.top && r.left < g.right && r.right > g.left; });
      place[w || 'full'] = [[bar.w, bar.h], Math.abs(bar.x + bar.w / 2 - (p.left + p.width / 2)) <= 0.5, bar.y >= inner && g.top >= inner,
        bar.x >= p.left + radius + 8 && bar.x + bar.w <= p.right - radius - 8, over.map((c) => c.id || c.className),
        Math.round(dhead.getBoundingClientRect().height)];
    }
    out.push(`INFO grip: ${JSON.stringify(place)}`);
    check('I: a 40 x 4 px bar, centred, inside the border, clear of the corners, over no control (716, 900, 1250, full)',
      Object.values(place).map((v) => v.slice(0, 5)), Object.values(place).map(() => [[40, 4], true, true, true, []]));

    // Nothing in the head or the rows moves when the grip shows, lights up or takes the focus.
    const rect = (n) => { const r = n.getBoundingClientRect(); return [r.x, r.y, r.width, r.height].map((v) => Math.round(v * 100) / 100); };
    const look = () => JSON.stringify([dhead, ...dhead.children, $('.dl-head'), ...document.querySelectorAll('.dl-row[data-key]')].map(rect));
    const plain = look();
    grip.style.display = 'none';
    const without = look();
    grip.style.display = '';
    grip.classList.add('dragging');
    const lit = look();
    grip.classList.remove('dragging');
    grip.focus();
    const focused = look();
    grip.blur();
    check('I: no layout shift for the grip (hidden, lit, focused)', [without === plain, lit === plain, focused === plain], [true, true, true]);

    // Pointer input, as the mouse gives it; the events go to `el` itself (with a real mouse the
    // press captures it, so the moves and the release come to it too).
    const ptr = (el, type, y) => el.dispatchEvent(new PointerEvent(type, { pointerId: 1, pointerType: 'mouse', isPrimary: true, bubbles: true, cancelable: true,
      clientX: 10, clientY: y, button: type === 'pointermove' ? -1 : 0, buttons: type === 'pointerup' ? 0 : 1 }));
    const drag = (el, dy, steps = 10) => {
      const y = 300;
      ptr(el, 'pointerdown', y);
      for (let k = 1; k <= steps; ++k) ptr(el, 'pointermove', y + Math.round((dy * k) / steps));
      ptr(el, 'pointerup', y + dy);
    };
    const prefsSplit = () => sent.filter((m) => m.type === 'prefs' && 'split' in m).map((m) => m.split);
    // Each head child's place within the panel, and the head's height: a drag moves the panel's
    // edge, never anything in the head.
    const inHead = () => { const p = panel.getBoundingClientRect(); return JSON.stringify([dhead, ...dhead.children].filter((n) => n.getClientRects().length).map((n) => { const r = n.getBoundingClientRect(); return [r.x - p.x, r.y - p.y, r.width, r.height].map((v) => Math.round(v * 100) / 100); })); };
    const headBefore = inHead();
    sent.length = 0;
    let px0 = split.px;
    ptr(grip, 'pointerdown', 300);
    ptr(grip, 'pointermove', 290);
    check('I: while dragged the grip is lit and the cursor row-resize everywhere',
      [grip.classList.contains('dragging'), document.documentElement.classList.contains('split-drag'), getComputedStyle($('#pause-all')).cursor], [true, true, 'row-resize']);
    ptr(grip, 'pointerup', 290);
    check('I: a drag up on the grip grows Downloads by the dragged px, saved on release', [split.px - px0, prefsSplit(), grip.classList.contains('dragging'),
      document.documentElement.classList.contains('split-drag')], [10, [split.share], false, false]);
    check('I: the share saved is the height over H', split.share, Math.round((10000 * split.px) / H()) / 10000);
    sent.length = 0;
    px0 = split.px;
    drag(grip, -60);
    check('I: a 10-step drag on the grip follows the pointer', [split.px - px0, prefsSplit().length], [60, 1]);
    for (const [name, el] of [['the head', dhead], ['its title', title], ['its spacer', spacer]]) {
      sent.length = 0;
      px0 = split.px;
      drag(el, 40);
      check(`I: a drag down on ${name} shrinks Downloads by the dragged px, saved once`, [split.px - px0, prefsSplit().length], [-40, 1]);
    }
    check('I: nothing in the head moved with the drags', inHead(), headBefore);
    check('I: the aria values follow', aria(), [pct(split.px), pct(splitLimits().hi), pct(splitLimits().lo)]);

    // Not from a control or a text of the head: it does what it does, the split stays.
    const notZones = ['#dl-show', '.dl-show', '.dl-show .label', '#dl-go', '.stepper', '.stepper .label', '#parallel', '#parallel-down', '#parallel-up',
      '#pause-all', '#cancel-all', '#clear-finished', '#dl-summary', '#dl-note'];
    const moved = [];
    for (const sel of notZones) {
      sent.length = 0;
      px0 = split.px;
      drag($(sel), -50);
      if (split.px !== px0 || prefsSplit().length || split.drag) moved.push(sel);
      split.drag = null;
    }
    check('I: no drag from a control or a text of the head', moved, []);
    const md = (el) => { const e = new MouseEvent('mousedown', { bubbles: true, cancelable: true, button: 0 }); el.dispatchEvent(e); return e.defaultPrevented; };
    check('I: a press keeps the focus where it was on the grip and the free space only',
      [md(grip), md(dhead), md(title), md(spacer), md($('#pause-all')), md($('#dl-show')), md($('#dl-summary')), md($('#parallel-up'))],
      [true, true, true, true, false, false, false, false]);
    const cur = (el) => getComputedStyle(el).cursor;
    check('I: the row-resize cursor over the grip and the free space, not over the controls',
      [[grip, dhead, title, spacer].map(cur), ['#pause-all', '#dl-go', '#parallel-up', '#dl-show', '.stepper', '#dl-summary'].map((s) => cur($(s)) === 'row-resize')],
      [['row-resize', 'row-resize', 'row-resize', 'row-resize'], [false, false, false, false, false, false]]);
    check('I: buttons keep their pointer', [cur($('#pause-all')), cur($('#parallel-up'))], ['pointer', 'pointer']);

    // A click without moving (or under the 3 px slop) changes nothing and saves nothing.
    for (const [name, el] of [['the grip', grip], ['the head', dhead], ['the title', title]]) {
      sent.length = 0;
      px0 = split.px;
      const share = split.share;
      ptr(el, 'pointerdown', 300);
      ptr(el, 'pointermove', 302);
      ptr(el, 'pointerup', 302);
      check(`I: a click on ${name} does nothing`, [split.px, split.share, prefsSplit(), split.drag, grip.classList.contains('dragging')], [px0, share, [], null, false]);
    }

    // The limits: a drag past either end stops there, within 0.15..0.85 of H.
    const lim = splitLimits();
    drag(grip, -5000);
    check('I: up to the top limit', split.px, lim.hi);
    drag(dhead, 5000);
    check('I: down to the bottom limit', split.px, lim.lo);
    check('I: the limits keep the share within 0.15..0.85', [lim.hi <= Math.floor(SPLIT.max * lim.H), lim.lo >= Math.ceil(SPLIT.min * lim.H) || lim.lo === lim.hi], [true, true]);

    // Double-click: the grip and the free space go back to 45%, a control doesn't, nor the second
    // click of a drag that just ended, nor one whose first press was on a control (the second
    // drifting a pixel or two off it onto the free space). Each press as the mouse gives it.
    const press = (el) => { ptr(el, 'pointerdown', 300); ptr(el, 'pointerup', 300); };
    const dblOnly = (el) => el.dispatchEvent(new MouseEvent('dblclick', { bubbles: true, cancelable: true, button: 0, detail: 2 }));
    const dbl = (el, first = el) => { press(first); press(el); dblOnly(el); };
    const resets = [];
    for (const el of [grip, dhead, title, spacer, $('#pause-all'), $('#dl-summary'), $('.stepper')]) {
      drag(grip, -50);
      split.movedAt = -1e9;
      sent.length = 0;
      dbl(el);
      resets.push(split.share === SPLIT.def && prefsSplit().length === 1);
    }
    check('I: a double-click resets on the grip and the free space only', resets, [true, true, true, true, false, false, false]);
    const resetAfter = [];
    for (const first of [$('#pause-all'), $('.dl-head .sort'), dhead]) {
      drag(grip, -50);
      split.movedAt = -1e9;
      sent.length = 0;
      dbl(dhead, first);
      resetAfter.push(split.share === SPLIT.def && prefsSplit().length === 1);
    }
    check('I: no reset when the first press was on Pause all or a sort title, a reset after two on the head', resetAfter, [false, false, true]);
    drag(grip, -50);
    const share1 = split.share;
    dbl(dhead);
    check('I: not right after a drag', split.share, share1);
    split.movedAt = -1e9;

    // A size change during a press (a banner shows while the button is held) takes effect at the
    // release: the observer waits for the press, the release applies the limits.
    drag(grip, -5000);
    const banner = $('#update-banner');
    ptr(dhead, 'pointerdown', 300);
    banner.hidden = false;
    banner.textContent = 'A newer grab is out.';
    await frame();
    await frame();
    ptr(dhead, 'pointerup', 300);
    check('I: a banner shown during a press: the top limit and the list\'s least height at the release',
      [split.px, $('#results').getBoundingClientRect().height >= LIST_MIN - 0.5], [splitLimits().hi, true]);
    banner.hidden = true;
    banner.textContent = '';
    await frame();
    await frame();

    // Keys on the grip, as chunk A's: arrows 16 px, PgUp/PgDn a tenth of H, Home/End the ends,
    // Enter the default; saved 500 ms after the last key.
    const gripKey = (k) => grip.dispatchEvent(new KeyboardEvent('keydown', { key: k, bubbles: true, cancelable: true }));
    resetSplit();
    sent.length = 0;
    px0 = split.px;
    const page = Math.round(H() / 10);
    const steps = [];
    for (const k of ['ArrowUp', 'ArrowDown', 'ArrowDown', 'PageUp', 'PageDown']) { gripKey(k); steps.push(split.px - px0); }
    check('I: arrows 16 px, PgUp/PgDn a tenth of H', steps, [16, 0, -16, page - 16, -16]);
    gripKey('Home');
    const atHome = split.px;
    gripKey('End');
    check('I: Home and End go to the ends', [atHome, split.px], [splitLimits().hi, splitLimits().lo]);
    check('I: keys save once they stop', prefsSplit(), []);
    await new Promise((r) => setTimeout(r, 650));
    check('I: ... 500 ms after the last key', prefsSplit(), [split.share]);
    gripKey('Enter');
    check('I: Enter goes back to 45%', [split.share, prefsSplit().slice(-1)[0], Math.abs(split.px - Math.round(SPLIT.def * H())) <= 1], [SPLIT.def, SPLIT.def, true]);

    // The saved share gives the same height back (gui.json at the next start).
    drag(grip, -70);
    const saved = prefsSplit().slice(-1)[0];
    const pxSaved = split.px;
    split.share = split.saved = SPLIT.def;
    applySplit();
    split.share = split.saved = saved;
    applySplit();
    check('I: the saved share gives the dragged height back', Math.abs(split.px - pxSaved) <= 1, true);
    resetSplit();
    sent.length = 0;
    state.queue = [];
    renderQueue();
    panel.style.flex = flexWas;
  }

  // The update banner while `grab update` runs: a try GitHub failed shows in place of the step until
  // one gets through (the backend then clears the note), as text.
  {
    const ub = $('#update-banner');
    state.update = { state: 'running', version: '0.23.0', phase: 'downloading', note: '' };
    renderUpdate();
    check('update: the step while nothing failed', ub.textContent, 'Updating to 0.23.0: downloading…');
    const note = 'GitHub answered 504 (Gateway Time-out) for SHA256SUMS.txt; trying again in 3 s (try 2 of 6)';
    state.update = { ...state.update, note };
    renderUpdate();
    check('update: a failed try in place of the step', ub.textContent, `Updating to 0.23.0: ${note}`);
    state.update = { ...state.update, note: '<img src=x>' };
    renderUpdate();
    check('update: the note is text', [ub.querySelector('img'), ub.textContent], [null, 'Updating to 0.23.0: <img src=x>']);
    state.update = { state: '' };
    renderUpdate();
    check('update: no banner after', ub.hidden, true);
  }

  // ---- uploads in the window (UPLOADS.md 5.10, chunk 3) ------------------------------------------
  // Upload rows in the same table: "↑ name → Server:/folder", Uploading, the Show filter's
  // Downloads / Uploads, the head's "N uploading"; every row action on an upload row acts on the
  // upload (the server side, its source), never on a downloaded file; Browse's upload entries and
  // their refusals; the confirm dialog's states.
  {
    dlSort.key = '';
    showDlOrder();
    clearSel();
    dl.cursor = '';
    setDlShow('all');
    const remotesWas = state.remotes;
    const remoteWas = state.remote;
    state.remotes = [{ name: 'Main', host: 'h', user: 'u' }, { name: 'Box', host: 'b', user: 'u' }];
    state.remote = 'Main';
    const upFile = (id, over) => file(id, { dir: 'up', path: `/srv/tv/u${id}.mkv`, name: `u${id}.mkv`, into: '/srv/tv',
      source: `E:\\Videos\\u${id}.mkv`, dest: '', local: `E:\\Videos\\u${id}.mkv`, ...over });
    const upFolder = (id, over) => folder({ id, dir: 'up', path: '/srv/tv/holiday', name: 'holiday', into: '/srv/tv',
      source: 'E:\\Pictures\\holiday', dest: '', local: 'E:\\Pictures\\holiday', ...over });

    // The rows.
    const v = dlView(upFile(1, { status: 'running', speed: 1048576, connections: 2 }));
    check('up: a running upload: Uploading, ↑ name → Server:/folder',
      [v.word, v.text, v.dest, v.cls.split(' ').slice(0, 2), v.speed], ['Uploading', '↑ u1.mkv', '→ Main:/srv/tv', ['st-uploading', 'up'], '1.0 MiB/s']);
    check('up: its name tip: from where, to where', v.nameTip, 'E:\\Videos\\u1.mkv\n→ Main:/srv/tv/u1.mkv');
    check('up: a folder', [dlView(upFolder(2)).text, dlView(upFolder(2)).word], ['↑ holiday/', 'Uploading']);
    check('up: into the login folder', dlView(upFile(3, { into: '', path: 'u3.mkv' })).dest, '→ Main:~');
    check('up: queued and paused say so', [dlView(upFile(4, { position: 2 })).word, dlView(upFile(4, { status: 'paused' })).word], ['Queued #2', 'Paused']);
    check('up: a folder upload listing its folder, looking at the server', [dlView(upFolder(2, { phase: 'listing' })).statusTip,
      dlView(upFolder(2, { phase: 'checking' })).statusTip.split('\n')[0]], [dlView(upFolder(2, { phase: 'listing' })).statusTip, 'Looking at the folder on the server: the files already there']);
    check('up: slots: Pause and Cancel the upload', dlSlots(upFile(1, { status: 'running' })).map((s) => s && (s[2] || s[1])), ['Pause', 'Cancel the upload']);
    check('up: slots once done: Show on server', dlSlots(upFile(1, { status: 'done' })).map((s) => s && [s[0], s[2]]), [['show', 'Show on server'], null]);
    check('up: slots after a failure with bytes: Resume from what was sent', dlSlots(upFile(1, { status: 'failed', bytes: 5 }))[0][2], 'Resume from what was sent');
    check('up: a file of an upload folder: Uploading, Show on server once done',
      [fileStatus(upFolder(2), { status: 'running' }).word, fileSlots({ status: 'done' }, fileStatus(upFolder(2), { status: 'done' }), true)[0][2]],
      ['Uploading', 'Show on server']);

    // The filter and the head.
    state.queue = [file(10, { status: 'running', total: 100, bytes: 5 }), upFile(11, { status: 'running', total: 100, bytes: 5 }),
      upFile(12, { status: 'queued', position: 1 }), upFolder(13, { status: 'done', gen: 4, expanded: true,
        files: { total: 2, queued: 0, running: 0, paused: 0, done: 2, failed: 0, skipped: 0 } }),
      upFile(14, { status: 'paused', bytes: 7, total: 100 }), upFile(15, { status: 'failed', error: 'Main doesn’t let this account write in /srv/tv' })];
    sent.length = 0;
    renderQueue();
    onFiles({ type: 'files', id: 13, gen: 4, from: 0, total: 2, rows: [
      kidRow({ path: 'S01/a.jpg', size: 3, status: 'done', bytes: 3 }), kidRow({ path: 'b.jpg', size: 4, status: 'done', bytes: 4 })] });
    check('up: the head counts running uploads apart', $('#dl-summary').textContent, '1 running · 1 queued · 1 paused · 1 uploading');
    onSpeed({ type: 'speed', total: 3 * 1048576, up: 1048576 });
    check('up: the status bar: both totals, uploads counted', $('#total-speed').textContent, '↓ 3.0 · ↑ 1.0 MiB/s · 1 running · 1 uploading');
    const shows = (show) => {
      setDlShow(show);
      return state.queue.filter(dlMatches).map((q) => q.id);
    };
    check('up: Show: Downloads, Uploads', [shows('downloads'), shows('uploads'), shows('all')], [[10], [11, 12, 13, 14, 15], [10, 11, 12, 13, 14, 15]]);
    check('up: Show has Downloads and Uploads', [...$('#dl-show').options].map((o) => o.value), ['all', 'unfinished', 'failed', 'downloads', 'uploads']);
    setDlShow('uploads');
    check('up: a folder upload\'s files show under Uploads', fileMatches(dl.stores.get(13), 0), true);
    setDlShow('all');

    // Every row action on an upload row.
    const labels = (qs) => downloadsMenu(qs).filter((m) => m.label).map((m) => m.label);
    const actOn = (qs, label) => {
      sent.length = 0;
      downloadsMenu(qs).find((m) => m.label === label).act();
      return sent.map((m) => JSON.stringify(m));
    };
    const q = (id) => dl.byId.get(id);
    check('up: a running upload\'s menu', labels([q(11)]), ['Pause', 'Cancel', 'High', 'Normal', 'Low', 'Show on server', 'Show in Explorer', 'Copy server path']);
    check('up: Pause', actOn([q(11)], 'Pause'), [JSON.stringify({ type: 'pauseItem', id: 11 })]);
    check('up: Cancel (nothing sent yet: at once)', actOn([q(12)], 'Cancel'), [JSON.stringify({ type: 'cancelItem', id: 12 })]);
    check('up: Resume', actOn([q(14)], 'Resume'), [JSON.stringify({ type: 'resumeItem', id: 14 })]);
    check('up: Retry', actOn([q(15)], 'Retry'), [JSON.stringify({ type: 'retryItem', id: 15 })]);
    check('up: High', actOn([q(11)], 'High'), [JSON.stringify({ type: 'setPriority', id: 11, priority: 'high' })]);
    check('up: Show in Explorer: its source', actOn([q(11)], 'Show in Explorer'), [JSON.stringify({ type: 'openFolder', id: 11 })]);
    check('up: Copy server path', actOn([q(11), q(12)], 'Copy 2 server paths'), [JSON.stringify({ type: 'copyText', text: '/srv/tv/u11.mkv\n/srv/tv/u12.mkv' })]);
    check('up: Copy error', actOn([q(15)], 'Copy error'), [JSON.stringify({ type: 'copyText', text: 'Main doesn’t let this account write in /srv/tv' })]);
    const browsed = () => sent.filter((m) => m.type === 'browse').map((m) => [m.remote, m.path, m.top, state.browse.pendingSelect]);
    actOn([q(11)], 'Show on server');
    check('up: Show on server: Browse at its folder, the upload picked', browsed(), [['Main', '/srv/tv', false, '/srv/tv/u11.mkv']]);
    check('up: a waiting upload moves like a download', labels([q(12)]).filter((l) => l.startsWith('Move')).length, 4);
    check('up: a finished upload: nothing opens, nothing local', labels([q(13)]), ['Show on server', 'Show in Explorer', 'Copy server path']);
    check('up: Open is never an upload\'s', [dlOpenKind({ kind: 'dl', id: 13 }), dlOpenKind({ kind: 'file', id: 13, index: 0 }), dlOpen({ kind: 'dl', id: 13 })], ['', '', false]);
    check('up: downloads and uploads together: each their own entries', labels([q(10), q(11)]),
      ['Pause 2', 'Cancel 2', 'When done (1 of 2)', 'High', 'Normal', 'Low', 'Show in folder', 'Copy path', 'Show on server', 'Show in Explorer',
        'Copy server path']);
    // Cancel from the menu on several, with bytes sent: asks, saying what goes.
    sent.length = 0;
    downloadsMenu([q(11), q(14)]).find((m) => m.label === 'Cancel 2').act();
    check('up: cancelling several uploads asks first', [$('#modal').hidden, $('#modal-title').textContent, $('#modal-cancel').textContent,
      $('#modal-body').textContent.includes('removed from the server'), sent.length], [false, 'Cancel 2 uploads?', 'Keep uploading', true, 0]);
    closeModal(true);
    check('up: then both', sent.map((m) => `${m.type}:${m.id}`), ['cancelItem:11', 'cancelItem:14']);
    // A file of a finished folder upload.
    selectDl(rowOf('f13:0'));
    const fl = dlMenu().filter((m) => m.label).map((m) => m.label);
    check('up: a file of a folder upload: no Open, its server side', fl, ['Show on server', 'Show in Explorer', 'Copy server path']);
    sent.length = 0;
    dlMenu().find((m) => m.label === 'Show in Explorer').act();
    check('up: its Show in Explorer: the local file, by its index', sent.map((m) => JSON.stringify(m)), [JSON.stringify({ type: 'showFile', id: 13, gen: 4, index: 0 })]);
    sent.length = 0;
    dlMenu().find((m) => m.label === 'Copy server path').act();
    check('up: its server path', sent.map((m) => m.text), ['/srv/tv/holiday/S01/a.jpg']);
    sent.length = 0;
    dlMenu().find((m) => m.label === 'Show on server').act();
    check('up: its Show on server: its folder there', browsed(), [['Main', '/srv/tv/holiday/S01', false, '/srv/tv/holiday/S01/a.jpg']]);
    // The Show button, Enter and a double-click open Browse there; nothing opens a file.
    const el = (key) => document.querySelector(`.dl-row[data-key="${CSS.escape(key)}"]`);
    sent.length = 0;
    el('d13').querySelector('[data-act="show"]').click();
    check('up: the Show button', browsed(), [['Main', '/srv/tv', false, '/srv/tv/holiday']]);
    const press = (target, detail) => {
      const r = target.getBoundingClientRect();
      const at = { bubbles: true, cancelable: true, button: 0, detail, clientX: r.x + 4, clientY: r.y + 4 };
      target.dispatchEvent(new MouseEvent('mousedown', at));
      target.dispatchEvent(new MouseEvent('mouseup', at));
      target.dispatchEvent(new MouseEvent('click', at));
    };
    sent.length = 0;
    press(el('d11').querySelector('.dl-text'), 1);
    press(el('d11').querySelector('.dl-text'), 2);
    check('up: a double-click on an upload: Browse there, nothing opened', [browsed(), sent.filter((m) => m.type === 'openFile').length],
      [[['Main', '/srv/tv', false, '/srv/tv/u11.mkv']], 0]);
    sent.length = 0;
    press(el('f13:1').querySelector('.dl-text'), 1);
    press(el('f13:1').querySelector('.dl-text'), 2);
    check('up: a double-click on its file', browsed(), [['Main', '/srv/tv/holiday', false, '/srv/tv/holiday/b.jpg']]);
    const grid = $('#queue');
    const key = (k, mods = {}) => grid.dispatchEvent(new KeyboardEvent('keydown', { key: k, bubbles: true, cancelable: true, ...mods }));
    selectDl(rowOf('d13'));
    setDlCursor(rowOf('d13'));
    sent.length = 0;
    key('Enter');
    check('up: Enter on a finished upload: Browse there, not a folder here', [browsed().length, sent.filter((m) => m.type === 'openFolder').length], [1, 0]);
    sent.length = 0;
    key('Enter', { ctrlKey: true });
    check('up: Ctrl+Enter opens nothing', sent.filter((m) => m.type === 'openFile' || m.type === 'openDir').length, 0);
    // A server no longer configured: said, nothing browsed.
    sent.length = 0;
    showOnServer(upFile(20, { remote: 'Gone' }));
    check('up: a server gone: said in the head', [browsed(), $('#dl-note').textContent], [[], 'Gone isn’t one of your servers any more.']);
    // Cancel all names the uploads.
    sent.length = 0;
    cancelAll();
    check('up: Cancel all asks about both', [$('#modal-title').textContent, $('#modal-cancel').textContent], ['Cancel all downloads and uploads?', 'Keep going']);
    closeModal(false);

    // Browse: Upload files here… / Upload folder here… on one folder row, and the folder's own on the
    // list's empty part; refusals say why.
    const b = state.browse;
    const browseWas = { ...b };
    Object.assign(b, { server: 'Main', path: '/srv', top: false, under: null, loading: false, error: '', uploadable: true, severalRoots: false,
      crumbs: [{ name: 'srv', path: '/srv' }] });
    state.hits = [{ name: 'tv', path: '/srv/tv', dir: true, remote: 'Main' }, { name: 'a.txt', path: '/srv/a.txt', remote: 'Main', size: 3 }];
    const pick = (i) => {
      setPicks([i]);
      state.cursor = i;
    };
    const entries = () => resultMenu().filter((m) => m.label && m.label.startsWith('Upload')).map((m) => m.label);
    pick(0);
    check('up: a folder row offers both', entries(), ['Upload files here…', 'Upload folder here…']);
    sent.length = 0;
    resultMenu().find((m) => m.label === 'Upload files here…').act();
    resultMenu().find((m) => m.label === 'Upload folder here…').act();
    check('up: each asks for the file dialog, into that folder', sent.map((m) => [m.type, m.server, m.dir, m.folders, m.token > 0]),
      [['uploadPick', 'Main', '/srv/tv', false, true], ['uploadPick', 'Main', '/srv/tv', true, true]]);
    // A file row, or several rows: the open folder's own, named for it (a folder whose rows fill
    // the list has no empty part to right-click).
    pick(1);
    check('up: a file row: the open folder\'s', entries(), ['Upload files to srv…', 'Upload folder to srv…']);
    setPicks([0, 1]);
    check('up: several rows: the open folder\'s', entries(), ['Upload files to srv…', 'Upload folder to srv…']);
    pick(1);
    sent.length = 0;
    resultMenu().find((m) => m.label === 'Upload folder to srv…').act();
    check('up: a file row\'s entry: into the open folder', sent.map((m) => [m.type, m.server, m.dir, m.folders]),
      [['uploadPick', 'Main', '/srv', true]]);
    upload.pending = null;
    // Shift+F10 or the menu key with no row under the cursor (an empty folder): the open folder's menu.
    const hitsWas = state.hits;
    state.hits = [];
    setPicks([]);
    state.cursor = -1;
    $('#results').dispatchEvent(new KeyboardEvent('keydown', { key: 'F10', shiftKey: true, bubbles: true, cancelable: true }));
    check('up: Shift+F10 in an empty folder opens its menu', [$('#menu').hidden,
      [...$('#menu').querySelectorAll('button')].map((x) => x.textContent).filter((t) => t.startsWith('Upload'))], [false, ['Upload files here…', 'Upload folder here…']]);
    closeMenu();
    state.hits = hitsWas;
    sent.length = 0;
    const bg = () => folderMenu().map((m) => m.label).filter((l) => l && l.startsWith('Upload'));
    const bgEntry = (label) => folderMenu().find((m) => m.label === label);
    check('up: the empty part: the open folder\'s', bg(), ['Upload files here…', 'Upload folder here…']);
    bgEntry('Upload folder here…').act();
    check('up: into the open folder', sent.map((m) => [m.type, m.server, m.dir, m.folders]), [['uploadPick', 'Main', '/srv', true]]);
    const refused = (over) => {
      Object.assign(b, over);
      sent.length = 0;
      state.flash = null;
      bgEntry('Upload files here…').act();
      const said = state.flash ? state.flash.text : '';
      Object.assign(b, { server: 'Main', path: '/srv', top: false, under: null, loading: false, error: '', uploadable: true, severalRoots: false });
      return [sent.length, said];
    };
    check('up: All servers\' top refuses, saying why', refused({ server: '' }), [0, 'Open a folder of a server first: uploads go into one folder of one server.']);
    check('up: the made-up top of several roots refuses', refused({ top: true, severalRoots: true, uploadable: false, path: '' }),
      [0, 'This is the list of the server’s search roots, not a folder: open one of them first.']);
    check('up: search results refuse', refused({ under: { path: '/srv', name: 'srv' } }),
      [0, 'Search results aren’t a folder: close the search (Esc) to upload into the folder.']);
    check('up: a folder still opening refuses', refused({ loading: true }), [0, 'srv is still opening.']);
    // A folder row among search results: its entries say why.
    b.under = { path: '/srv', name: 'srv' };
    pick(0);
    sent.length = 0;
    state.flash = null;
    resultMenu().find((m) => m.label === 'Upload files here…').act();
    check('up: a folder found by a search refuses', [sent.length, state.flash && state.flash.text],
      [0, 'Uploads go into a folder you have open, not into search results: open this folder first.']);
    b.under = null;
    // The backend's word on the folder shown.
    onBrowseResult({ type: 'browseResult', id: b.id, remote: 'Main', path: '/srv', top: false, items: [], uploadable: true });
    check('up: browseResult: uploadable', b.uploadable, true);
    onBrowseResult({ type: 'browseResult', id: b.id, remote: 'Main', path: '', top: true, severalRoots: true, items: [], uploadable: false });
    check('up: browseResult: the made-up top is not', b.uploadable, false);

    // The confirm dialog: opens with the backend's first check, Upload once the server takes it.
    const check0 = { type: 'uploadCheck', server: 'Main', dir: '/srv/tv', items: [], count: 0, errors: 0, files: 0, bytes: 0,
      skippedLinks: 0, longNames: 0, unreadable: 0, writable: null, existing: { count: 0, same: 0, newer: 0, older: 0, differs: 0, folders: 0 },
      setting: 'ask' };
    sent.length = 0;
    pickUpload('Main', '/srv/tv', true);
    const token = sent[0].token;
    const okBtn = $('#modal-ok');
    const body = () => $('#modal-body').textContent;
    onUploadCheck({ ...check0, token: token + 7, phase: 'local' });
    check('up: another pick\'s check is ignored', $('#modal').hidden, true);
    onUploadCheck({ ...check0, token, phase: 'local' });
    check('up: the dialog opens with the first, Upload waits', [$('#modal').hidden, $('#modal-title').textContent, okBtn.disabled, okBtn.textContent],
      [false, 'Upload to Main:/srv/tv', true, 'Upload']);
    const items = [{ name: 'holiday', dir: true, files: 1204, bytes: 3435973837 }, { name: 'notes.txt', dir: false, files: 1, bytes: 2048 }];
    onUploadCheck({ ...check0, token, phase: 'server', items, count: 2, files: 1205, bytes: 3435975885, skippedLinks: 2, longNames: 1 });
    check('up: what goes, and the server being checked', [body().includes('holiday/1,204 files, 3.2 GiB'), body().includes('notes.txt2.0 KiB'),
      body().includes('1,205 files, 3.2 GiB in all'), body().includes('2 links left out'), body().includes('1 name longer than a server takes'),
      body().includes('Checking Main…'), okBtn.disabled], [true, true, true, true, true, true, true]);
    onUploadCheck({ ...check0, token, phase: 'ready', items: [{ ...items[0], merging: true }, items[1]], count: 2, files: 1205, bytes: 3435975885,
      writable: true, free: 128849018880, existing: { count: 37, same: 30, newer: 5, older: 2, differs: 0, folders: 0 } });
    check('up: ready: you can write, the free space, the folder merged, the files there and the question, on Skip',
      [body().includes('✓ You can write here · 120.0 GiB free'), body().includes('merged into the folder “holiday” there'),
        body().includes('37 already there: 30 the same, 5 newer here, 2 older here'), $('#modal-body .up-all input:checked').value,
        body().includes('…and 37 more, which go as for all.'), okBtn.disabled, okBtn.textContent, okBtn.classList.contains('danger')],
      [true, true, true, 'skip', true, false, 'Upload', false]);
    sent.length = 0;
    okBtn.click();
    check('up: Upload starts it, Skip for all', [sent.map((m) => JSON.stringify(m)), $('#modal').hidden],
      [[JSON.stringify({ type: 'uploadStart', token, choice: 'skip', overrides: {}, always: false })], true]);
    onUploadCheck({ ...check0, token, phase: 'ready', writable: true });
    check('up: a late message of a started upload opens nothing', $('#modal').hidden, true);
    // Box.Guest: read-only, said plainly, Upload disabled; Esc cancels the check.
    sent.length = 0;
    pickUpload('Box.Guest', 'software', false);
    const t2 = sent[0].token;
    const why = 'Box.Guest is read-only for this account: nothing can be uploaded to software';
    onUploadCheck({ ...check0, token: t2, server: 'Box.Guest', dir: 'software', phase: 'refused', items: [items[1]], count: 1, files: 1, bytes: 2048,
      writable: false, why });
    check('up: refused: the reason, Upload disabled', [$('#modal').hidden, body().includes(why), okBtn.disabled], [false, true, true]);
    sent.length = 0;
    document.dispatchEvent(new KeyboardEvent('keydown', { key: 'Escape', bubbles: true, cancelable: true }));
    check('up: Esc cancels the check', [$('#modal').hidden, sent.map((m) => JSON.stringify(m))], [true, [JSON.stringify({ type: 'uploadCheckCancel', token: t2 })]]);
    // Not reachable: said, Upload disabled.
    sent.length = 0;
    pickUpload('Main', '/srv/tv', false);
    const t3 = sent[0].token;
    onUploadCheck({ ...check0, token: t3, phase: 'refused', items: [items[1]], count: 1, files: 1, bytes: 2048, writable: null,
      why: 'Couldn\'t reach Main: connection refused' });
    check('up: no login: the reason, Upload disabled', [body().includes('Couldn\'t reach Main: connection refused'), okBtn.disabled], [true, true]);
    closeModal(false);
    // Too little room: Upload anyway.
    sent.length = 0;
    pickUpload('Main', '/srv/tv', false);
    const t4 = sent[0].token;
    onUploadCheck({ ...check0, token: t4, phase: 'ready', items: [items[1]], count: 1, files: 1, bytes: 2048, writable: true, free: 1024, short: true });
    check('up: not enough space: Upload anyway', [body().includes('Not enough space: 1.0 KiB free, 2.0 KiB needed'), okBtn.disabled, okBtn.textContent,
      okBtn.classList.contains('danger'), body().includes('Nothing of it is there yet.')], [true, false, 'Upload anyway', true, true]);
    closeModal(false);
    check('up: another dialog after it is as it was', (() => {
      showModal({ title: 't', html: '', ok: 'OK' });
      const r = [okBtn.disabled, okBtn.classList.contains('danger')];
      closeModal(false);
      return r;
    })(), [false, false]);
    // The file dialog closed: nothing opens.
    sent.length = 0;
    pickUpload('Main', '/srv/tv', false);
    const t5 = sent[0].token;
    onUploadCheck({ type: 'uploadCheck', token: t5, phase: 'cancelled' });
    onUploadCheck({ ...check0, token: t5, phase: 'local' });
    check('up: the file dialog closed: no dialog', [$('#modal').hidden, upload.pending], [true, null]);
    // Another question open: this one isn't asked over it.
    sent.length = 0;
    pickUpload('Main', '/srv/tv', false);
    const t6 = sent[0].token;
    showModal({ title: 'other', html: '', ok: 'OK' });
    sent.length = 0;
    onUploadCheck({ ...check0, token: t6, phase: 'local' });
    check('up: over another question: cancelled', [$('#modal-title').textContent, sent.map((m) => m.type)], ['other', ['uploadCheckCancel']]);
    closeModal(false);
    // Names are text.
    sent.length = 0;
    pickUpload('Main', '/srv/tv', false);
    const t7 = sent[0].token;
    onUploadCheck({ ...check0, token: t7, phase: 'local', items: [{ name: '<img src=x>', dir: false, files: 1, bytes: 1 }], count: 1 });
    check('up: a name is text', [$('#modal-body').querySelector('img'), body().includes('<img src=x>')], [null, true]);
    closeModal(false);

    // The files already on the server (chunk 5): the question, on Skip under Ask; a choice for all
    // and one per file, what each does, Always do this; the setting with Change; the late question.
    const ex37 = { count: 37, same: 30, newer: 5, older: 1, differs: 0, folders: 1, files: [
      { name: 'holiday/a.jpg', size: 100, modified: 1763800000, mineSize: 100, mineModified: 1763800000, kind: 'same' },
      { name: 'holiday/b.jpg', size: 100, modified: 1763700000, mineSize: 120, mineModified: 1763800000, kind: 'newer' },
      { name: 'holiday/c.jpg', size: 100, modified: 1763900000, mineSize: 90, mineModified: 1763800000, kind: 'older' },
      { name: 'holiday/d', size: 0, modified: 1763800000, mineSize: 5, mineModified: 1763800000, kind: 'folder' },
      { name: 'notes.txt', size: 2048, modified: 1763800000, mineSize: 2048, mineModified: 1763800000, kind: 'same' }] };
    const ready = (t, over = {}) => onUploadCheck({ ...check0, token: t, phase: 'ready', items, count: 2, files: 1205, bytes: 3435975885,
      writable: true, existing: ex37, ...over });
    const radio = (value) => $(`#modal-body .up-all input[value="${value}"]`);
    const pickAll = (value) => { radio(value).checked = true; radio(value).dispatchEvent(new Event('change', { bubbles: true })); };
    const rowSel = (i) => $(`#modal-body select[data-i="${i}"]`);
    const pickRow = (i, value) => { rowSel(i).value = value; rowSel(i).dispatchEvent(new Event('change', { bubbles: true })); };
    const effects = () => [...document.querySelectorAll('#modal-body .up-clashes td.up-effect')].map((td) => td.textContent);
    const outcome = () => $('#modal-body .up-outcome').textContent;
    const wide = () => $('#modal .modal').classList.contains('wide');
    state.uploadExisting = 'ask';
    sent.length = 0;
    pickUpload('Main', '/srv/tv', true);
    const c1 = sent[0].token;
    onUploadCheck({ ...check0, token: c1, phase: 'local' });
    check('up ex: before the server was looked at: no question, the dialog narrow', [$('#modal-body .up-clash'), wide()], [null, false]);
    ready(c1);
    check('up ex: under Ask the question opens on Skip, each choice saying what it replaces',
      [body().includes('37 already there: 30 the same, 5 newer here, 1 older here, 1 a folder there'), radio('skip').checked,
        [...document.querySelectorAll('#modal-body .up-all label')].map((l) => l.textContent.trim()), wide()],
      [true, true, ['Replace 36 replaced', 'Replace if different 6 replaced', 'Replace if newer 5 replaced', 'Skip nothing replaced',
        'Keep both yours as “name (2)”'], true]);
    const rows = [...document.querySelectorAll('#modal-body .up-clashes tbody tr')];
    check('up ex: the first files listed: name, how they compare, yours, the server\'s, a choice each', [rows.length,
      rows[1].cells[0].textContent, rows[1].cells[1].textContent, rows[1].cells[2].textContent, rows[3].cells[2].textContent,
      [...rowSel(0).options].map((o) => o.value), [...rowSel(3).options].map((o) => o.textContent)],
      [5, 'holiday/b.jpg newer here', `120 B${fmtDate(1763800000)}`, `100 B${fmtDate(1763700000)}`, 'a folder',
        ['', 'replace', 'different', 'newer', 'skip', 'both'], ['As for all', 'Skip', 'Keep both']]);
    check('up ex: on Skip nothing is replaced; the rest go as for all; a folder is never replaced',
      [effects(), outcome(), body().includes('…and 32 more, which go as for all.'),
        body().includes('A folder of that name there is never replaced: Replace skips it.'), $('#up-always').checked,
        $('#modal-body .up-always').textContent],
      [['skipped', 'skipped', 'skipped', 'skipped', 'skipped'], '37 skipped: nothing on Main is replaced', true, true, false,
        ' Always do this: Skip without asking (Settings → Transfers)']);
    check('up ex: ARIA: the section named by its summary, the choices a group, the table and each choice named, the outcome live',
      [$('#modal-body .up-clash').getAttribute('aria-labelledby'), !!$('#up-clash-sum'), $('#modal-body .up-all legend').textContent,
        $('#modal-body .up-clashes').getAttribute('aria-label'), document.querySelectorAll('#modal-body .up-clashes th[scope="col"]').length,
        rowSel(0).getAttribute('aria-label'), $('#modal-body .up-outcome').getAttribute('aria-live'),
        new Set([...document.querySelectorAll('#modal-body .up-all input')].map((r) => r.name)).size, document.activeElement.id],
      ['up-clash-sum', true, 'For all of them', 'Files already on Main', 5, 'What to do with holiday/a.jpg', 'polite', 1, 'modal-cancel']);
    pickAll('newer');
    check('up ex: Replace if newer for all: those newer here replaced, the rest skipped', [effects(), outcome(),
      $('#modal-body .up-always-what').textContent], [['skipped', 'replaced', 'skipped', 'skipped', 'skipped'], '5 replaced, 32 skipped',
      'Replace if newer']);
    pickRow(2, 'replace');
    pickRow(3, 'both');
    pickRow(1, 'skip');
    check('up ex: a file\'s own choice beats the one for all', [effects(), outcome()],
      [['skipped', 'skipped', 'replaced', 'second copy', 'skipped'], '5 replaced, 1 sent as a second copy (“name (2)”), 31 skipped']);
    pickRow(1, '');
    check('up ex: As for all again', [effects()[1], outcome()], ['replaced', '6 replaced, 1 sent as a second copy (“name (2)”), 30 skipped']);
    pickRow(1, 'skip');
    pickAll('both');
    check('up ex: Keep both for all: every one beside the server\'s, the folder too', [effects(), outcome()],
      [['second copy', 'skipped', 'replaced', 'second copy', 'second copy'], '1 replaced, 35 sent as a second copy (“name (2)”), 1 skipped']);
    pickAll('newer');
    $('#up-always').checked = true;
    $('#up-always').dispatchEvent(new Event('change', { bubbles: true }));
    sent.length = 0;
    okBtn.click();
    check('up ex: Upload sends the choice for all, the files\' own by their place, Always do this; the setting follows',
      [sent.map((m) => JSON.stringify(m)), state.uploadExisting, $('#up-existing-set').value],
      [[JSON.stringify({ type: 'uploadStart', token: c1, choice: 'newer', overrides: { 1: 'skip', 2: 'replace', 3: 'both' }, always: true })],
        'newer', 'newer']);
    // With a setting: said, with Change; nothing asked.
    sent.length = 0;
    pickUpload('Main', '/srv/tv', true);
    const c2 = sent[0].token;
    ready(c2, { setting: 'newer' });
    check('up ex: a setting: the files there, the setting and Change, what it does; no question',
      [body().includes('Files already there: Replace if newer (your setting) · Change'), $('#modal-body .up-all'), outcome(), wide(),
        $('#modal-body [data-act="up-change"]').tagName],
      [true, null, '5 replaced, 32 skipped', false, 'BUTTON']);
    sent.length = 0;
    okBtn.click();
    check('up ex: Upload goes by the setting', sent.map((m) => JSON.stringify(m)),
      [JSON.stringify({ type: 'uploadStart', token: c2, choice: 'newer', overrides: {}, always: false })]);
    sent.length = 0;
    pickUpload('Main', '/srv/tv', true);
    const c3 = sent[0].token;
    ready(c3, { setting: 'replace' });
    $('#modal-body [data-act="up-change"]').click();
    check('up ex: Change opens the question for this upload at the setting\'s choice, the focus on it',
      [radio('replace').checked, document.activeElement === radio('replace'), wide(), effects()],
      [true, true, true, ['replaced', 'replaced', 'replaced', 'skipped', 'replaced']]);
    pickRow(0, 'skip');
    sent.length = 0;
    okBtn.click();
    check('up ex: ...and Upload sends what was chosen there', sent.map((m) => JSON.stringify(m)),
      [JSON.stringify({ type: 'uploadStart', token: c3, choice: 'replace', overrides: { 0: 'skip' }, always: false })]);
    // Nothing there: the setting goes with it (Ask: a file that turns up later is asked about).
    for (const setting of ['ask', 'replace']) {
      sent.length = 0;
      pickUpload('Main', '/srv/tv', true);
      const t = sent[0].token;
      ready(t, { setting, existing: { count: 0, same: 0, newer: 0, older: 0, differs: 0, folders: 0 } });
      const shown = body().includes('Nothing of it is there yet.');
      sent.length = 0;
      okBtn.click();
      check(`up ex: nothing there under ${setting}: the setting goes with it`, [shown, sent.map((m) => JSON.stringify(m))],
        [true, [JSON.stringify({ type: 'uploadStart', token: t, choice: setting, overrides: {}, always: false })]]);
    }
    // Esc cancels, the question too; names in the table are text.
    sent.length = 0;
    pickUpload('Main', '/srv/tv', true);
    const c4 = sent[0].token;
    ready(c4, { existing: { ...ex37, files: [{ ...ex37.files[0], name: '<img src=x>' }] } });
    check('up ex: a listed name is text', [$('#modal-body').querySelector('img'), body().includes('<img src=x>')], [null, true]);
    sent.length = 0;
    document.dispatchEvent(new KeyboardEvent('keydown', { key: 'Escape', bubbles: true, cancelable: true }));
    check('up ex: Esc cancels the dialog with the question', [$('#modal').hidden, sent.map((m) => JSON.stringify(m))],
      [true, [JSON.stringify({ type: 'uploadCheckCancel', token: c4 })]]);
    check('up ex: the next dialog is narrow again', (() => {
      showModal({ title: 't', html: '', ok: 'OK' });
      const r = wide();
      closeModal(false);
      return r;
    })(), false);

    // The late question: an upload waiting because files turned up there after its check.
    setUploadExisting('ask', false);
    const lateOne = upFile(40, { status: 'paused', waiting: 'A file of that name is already on Main. Resume to choose: replace it, skip it or keep both.',
      ask: { count: 1, same: 0, newer: 1, older: 0, differs: 0, folders: 0,
        files: [{ name: 'u40.mkv', size: 5, modified: 1763700000, mineSize: 9, mineModified: 1763800000, kind: 'newer' }] } });
    sent.length = 0;
    resumeItem(lateOne);
    check('up late: one file: its question, on Skip, Resume', [$('#modal-title').textContent, okBtn.textContent, radio('skip').checked,
      document.querySelectorAll('#modal-body .up-clashes tbody tr').length, outcome(), wide(), sent.length],
      ['“u40.mkv” is already on Main', 'Resume', true, 1, '1 skipped: nothing on Main is replaced', true, 0]);
    okBtn.click();
    check('up late: Resume answers it', sent.map((m) => JSON.stringify(m)),
      [JSON.stringify({ type: 'resolveExisting', id: 40, choice: 'skip', overrides: {}, always: false })]);
    const lateFiles = [{ name: 'holiday/x.jpg', size: 1, modified: 1763800000, mineSize: 1, mineModified: 1763800000, kind: 'same' },
      { name: 'holiday/y.jpg', size: 1, modified: 1763700000, mineSize: 2, mineModified: 1763800000, kind: 'newer' },
      { name: 'holiday/z.jpg', size: 1, modified: 1763900000, mineSize: 2, mineModified: 1763800000, kind: 'older' }];
    const lateMany = upFolder(41, { status: 'paused', waiting: '4 files of those names are already on Main. Resume to choose: replace, skip or keep both.',
      ask: { count: 4, same: 1, newer: 2, older: 1, differs: 0, folders: 0, files: lateFiles } });
    sent.length = 0;
    resumeItem(lateMany);
    check('up late: several: the first listed, the rest as for all', [$('#modal-title').textContent,
      body().includes('4 already there: 1 the same, 2 newer here, 1 older here'), body().includes('…and 1 more, which go as for all.')],
      ['4 files are already on Main', true, true]);
    pickRow(2, 'replace');
    pickAll('newer');
    $('#up-always').checked = true;
    $('#up-always').dispatchEvent(new Event('change', { bubbles: true }));
    check('up late: what happens', outcome(), '3 replaced, 1 skipped');
    okBtn.click();
    check('up late: the answer, per file by place; Always do this the setting now', [sent.map((m) => JSON.stringify(m)),
      state.uploadExisting, $('#up-existing-set').value],
      [[JSON.stringify({ type: 'resolveExisting', id: 41, choice: 'newer', overrides: { 2: 'replace' }, always: true })], 'newer', 'newer']);
    sent.length = 0;
    resumeItem(lateMany);
    closeModal(false);
    check('up late: Cancel leaves it waiting', sent.length, 0);
    check('up late: a download\'s question stays its own', (() => {
      resumeItem(file(42, { status: 'paused', ask: { count: 1, files: [{ name: 'x', size: 1, modified: null, mineSize: 2, mineModified: null }] } }));
      const r = [$('#modal-ok').textContent, !!$('#modal-body .up-clash'), wide()];
      closeModal(false);
      return r;
    })(), ['Replace', false, false]);

    // Settings → Uploads: the six choices; a change goes to the backend; the backend's word shows.
    check('up set: Settings → Uploads offers Ask and the five choices', [...$('#up-existing-set').options].map((o) => [o.value, o.textContent]),
      [['ask', 'Ask'], ['replace', 'Replace'], ['different', 'Replace if different'], ['newer', 'Replace if newer'], ['skip', 'Skip'],
        ['both', 'Keep both']]);
    sent.length = 0;
    $('#up-existing-set').value = 'ask';
    $('#up-existing-set').dispatchEvent(new Event('change', { bubbles: true }));
    check('up set: back to Ask', [sent.map((m) => JSON.stringify(m)), state.uploadExisting],
      [[JSON.stringify({ type: 'setUploadExisting', choice: 'ask' })], 'ask']);
    sent.length = 0;
    setUploadExisting('different', false); // the backend's "uploadExisting"
    check('up set: the backend\'s word shows, nothing sent back', [$('#up-existing-set').value, state.uploadExisting, sent.length],
      ['different', 'different', 0]);
    setUploadExisting('ask', false);
    check('up set: on Settings → Transfers, shown beside a server form left on Servers', (() => {
      const was = settings.form;
      settings.form = { editing: false, name: '' };
      renderServers();
      showSettingsPage('transfers');
      const shown = [$('#uploads-panel').closest('.settings-page').id, $('#uploads-panel').hidden, $('#page-transfers').hidden];
      settings.form = was;
      renderServers();
      showSettingsPage('servers');
      return shown;
    })(), ['page-transfers', false, false]);

    Object.assign(b, browseWas);
    state.hits = [];
    setPicks([]);
    state.remotes = remotesWas;
    state.remote = remoteWas;
    clearSel();
    dl.cursor = '';
    sent.length = 0;
  }

  // ---- Settings → Interface → Appearance: Auto (follow Windows), Light, Dark ----------------------
  // A radio group: one Tab stop (the chosen one), the arrows and Home/End choose as a click does; a
  // choice goes to the backend (setTheme), which applies it and says it back; the backend's word
  // (init, "theme") shows and sends nothing; anything else is Auto.
  {
    const viewWas = $('#settings-view').hidden;
    const openWas = settings.open;
    $('#settings-view').hidden = false; // shown, so its buttons take focus
    settings.open = true; // the window's keys as in Settings (Alt+← there is Back)
    showSettingsPage('interface');
    const group = $('#theme-set');
    const radios = () => [...group.querySelectorAll('button')];
    const look = () => radios().map((r) => `${r.dataset.mode}:${r.getAttribute('aria-checked')}:${r.tabIndex}`);
    const key = (k, mods = {}) => {
      const ev = new KeyboardEvent('keydown', { key: k, bubbles: true, cancelable: true, ...mods });
      document.activeElement.dispatchEvent(ev);
      return ev.defaultPrevented;
    };
    const focused = () => (group.contains(document.activeElement) ? document.activeElement.dataset.mode : null);
    const sentModes = () => sent.filter((m) => m.type === 'setTheme').map((m) => m.mode);
    setTheme('auto', false);
    check('theme: a radio group named Appearance with its three choices',
      [group.getAttribute('role'), $(`#${group.getAttribute('aria-labelledby')}`).textContent,
        radios().map((r) => [r.getAttribute('role'), r.dataset.mode, r.textContent, r.type])],
      ['radiogroup', 'Appearance', [['radio', 'auto', 'Auto (follow Windows)', 'button'], ['radio', 'light', 'Light', 'button'],
        ['radio', 'dark', 'Dark', 'button']]]);
    check('theme: Auto at first, the one Tab stop', look(), ['auto:true:0', 'light:false:-1', 'dark:false:-1']);
    check('theme: the hint says Windows\' own dialogs keep Windows\' look', /Windows' own dialogs.*keep Windows' look/s.test($('#appearance-panel .hint').textContent), true);
    sent.length = 0;
    radios()[1].click();
    check('theme: a click on Light sends it and checks it', [sent.map((m) => JSON.stringify(m)), state.theme, look()],
      [[JSON.stringify({ type: 'setTheme', mode: 'light' })], 'light', ['auto:false:-1', 'light:true:0', 'dark:false:-1']]);
    sent.length = 0;
    radios()[1].click();
    check('theme: a click on the chosen one sends nothing', sent.length, 0);
    radios()[1].focus();
    check('theme: the chosen one takes focus', focused(), 'light');
    const keys = [];
    for (const [k, mods] of [['ArrowRight'], ['ArrowRight'], ['ArrowLeft'], ['ArrowUp'], ['ArrowDown'], ['Home'], ['End'], ['ArrowDown']]) {
      const prevented = key(k, mods);
      keys.push(`${k}:${prevented}:${state.theme}:${focused()}`);
    }
    check('theme: arrows go around, Home and End to the ends; each chooses and moves the focus', [keys, sentModes()],
      [['ArrowRight:true:dark:dark', 'ArrowRight:true:auto:auto', 'ArrowLeft:true:dark:dark', 'ArrowUp:true:light:light',
        'ArrowDown:true:dark:dark', 'Home:true:auto:auto', 'End:true:dark:dark', 'ArrowDown:true:auto:auto'],
      ['dark', 'auto', 'dark', 'light', 'dark', 'auto', 'dark', 'auto']]);
    sent.length = 0;
    check('theme: Home on the chosen first one sends nothing', [key('Home'), sent.length, focused()], [true, 0, 'auto']);
    check('theme: other keys, and arrows with Ctrl or Alt, are left alone',
      [key('Enter'), key('a'), key('ArrowRight', { ctrlKey: true }), key('ArrowDown', { altKey: true }), sent.length, state.theme],
      [false, false, false, false, 0, 'auto']);
    // The backend's word: init's "theme", and its "theme" after a setTheme.
    setTheme('dark', false);
    check('theme: the backend\'s word shows, nothing sent back', [look(), state.theme, sent.length],
      [['auto:false:-1', 'light:false:-1', 'dark:true:0'], 'dark', 0]);
    for (const odd of [undefined, '', 'sepia', 7]) setTheme(odd, false);
    check('theme: none or an unknown one is Auto', [look(), state.theme, sent.length], [['auto:true:0', 'light:false:-1', 'dark:false:-1'], 'auto', 0]);
    check('theme: on Settings → Interface', $('#appearance-panel').closest('.settings-page').id, 'page-interface');
    document.activeElement.blur();
    showSettingsPage('servers');
    settings.asked.clear(); // the clicks' answers never came here
    $('#settings-view').hidden = viewWas;
    settings.open = openWas;
    sent.length = 0;
  }

  // ---- Settings → a server's route: directly or through a proxy (PROXIES.md 3.5, chunk 2) --------
  // The cards say the proxy each server goes through (never a password: the backend sends none)
  // and where a kept one comes from; a test says the proxy its login went through; the form's
  // Connect row (Directly, SOCKS5 proxy, HTTP proxy) with the proxy's host, port, user and password,
  // its keep/none rule as the backend's, its errors beside each field; Edit starts from the
  // backend's offer, or has to choose; Trust's note for keys read through a proxy.
  {
    const viewWas = $('#settings-view').hidden;
    const openWas = settings.open;
    const serversWas = settings.servers;
    $('#settings-view').hidden = false; // shown, so its fields take focus
    settings.open = true;
    const direct = { kind: 'none', host: '', port: 0, user: '', said: '', from: '', passwordSaved: false };
    const srv = (over) => ({ name: 'px', isDefault: false, roots: [], depth: 4, maxConnections: null, autoConnections: 12,
      error: '', host: 'x.example', user: 'u', port: 23, auth: 'agent', keyFile: '', search: 'probe', pinned: true, guard: '',
      connectionKeys: '', secretSaved: null, route: '', routeFrom: '', proxyOffer: direct, proxyWhy: '', ...over });
    const socksLine = { kind: 'socks5', host: '127.0.0.1', port: 9050, user: 'alice', said: 'the SOCKS5 proxy alice@127.0.0.1:9050',
      from: 'line', passwordSaved: true };
    const kept = { kind: 'socks5', host: '127.0.0.1', port: 9, user: 'fake-user', said: 'the SOCKS5 proxy fake-user@127.0.0.1:9',
      from: 'kept', passwordSaved: true };
    const twoWhy = '[two] has both a SOCKS and an HTTP proxy (rclone.socks_proxy and rclone.http_proxy in grab\'s store), so ' +
      'grab doesn\'t connect to two rather than go around it: Edit two and choose one of them, or Directly';
    settings.servers = [
      srv({ name: 'px', route: socksLine.said, routeFrom: 'line', proxyOffer: socksLine }),
      srv({ name: 'kp', route: kept.said, routeFrom: 'kept', proxyOffer: kept }),
      srv({ name: 'plain' }),
      srv({ name: 'two', guard: twoWhy, proxyOffer: null, proxyWhy: twoWhy }),
    ];
    settings.tests = {};
    settings.form = null;
    renderServers();
    const card = (name) => [...document.querySelectorAll('#server-list .server')].find((c) => c.querySelector('.server-name').textContent === name);
    const meta = (name) => card(name).querySelector('.server-meta').textContent;
    const statusOf = (name) => card(name).querySelector('.server-status').textContent;
    const kindOn = () => [...$('#f-proxy').querySelectorAll('button')].filter((x) => x.getAttribute('aria-checked') === 'true').map((x) => x.dataset.proxy);
    const proxyShown = () => [...document.querySelectorAll('[data-proxy-only]')].map((el) => !el.hidden);
    const type = (id, v) => { $(id).value = v; $(id).dispatchEvent(new Event('input', { bubbles: true })); };
    const lastSave = () => { const m = sent.filter((x) => x.type === 'serverSave'); return m[m.length - 1]; };
    const routeOf = (m) => m && [m.proxyKind, m.proxyHost, m.proxyPort, m.proxyUser, m.proxySecret];
    const token = (name) => {
      const probe = document.createElement('span');
      probe.style.color = `var(--${name})`;
      document.body.append(probe);
      const c = getComputedStyle(probe).color;
      probe.remove();
      return c;
    };

    check('route: a card says the proxy it goes through after the login\'s address; directly says nothing',
      [meta('px').startsWith('u@x.example:23 · through the SOCKS5 proxy alice@127.0.0.1:9050 · ssh-agent · '), meta('plain').includes('through')],
      [true, false]);
    check('route: one kept in grab\'s store says where it comes from, and that Edit writes it into grab.conf',
      meta('kp').includes(' · through the SOCKS5 proxy fake-user@127.0.0.1:9 (kept in grab\'s store: from rclone, or a proxy line since ' +
        'removed; Edit writes it into grab.conf) · '), true);
    openForm('two');
    const twoForm = [kindOn(), $('#proxy-from').hidden, $('#proxy-from').textContent,
      getComputedStyle($('#proxy-from')).color === token('warn')];
    closeForm();
    check('route: a server refused for its proxies says why as refusals do, offers no Trust, and its Edit has to choose',
      [statusOf('two'), !!card('two').querySelector('[data-act="trust"]'), !!card('two').querySelector('[data-act="edit"]'), twoForm],
      [`✗ Not usable: ${twoWhy}`, false, true, [[], false, `${twoWhy}. Choose Directly, SOCKS5 proxy, HTTP proxy or Another server.`, true]]);

    settings.tests = { px: { pending: true }, plain: { pending: true } };
    renderServers();
    check('route: a test under way says the proxy it goes through', [statusOf('px'), statusOf('plain')],
      ['✓ Host key pinnedTesting the connection through the SOCKS5 proxy alice@127.0.0.1:9050…', '✓ Host key pinnedTesting the connection…']);
    const tested = (over) => ({ type: 'serverTested', ok: true, grabOk: true, grabError: '', unusable: '', grabSearch: 'with find',
      checksums: 'checksums: md5sum', through: '', ...over });
    settings.tests = {
      px: tested({ name: 'px', through: socksLine.said }),
      kp: tested({ name: 'kp', ok: false, grabOk: false, grabError: 'the proxy turned down the user name and password', grabSearch: '',
        checksums: '', through: kept.said }),
      plain: tested({ name: 'plain' }),
    };
    renderServers();
    check('route: a test\'s result says the proxy its login went through, and the proxy\'s refusal plainly',
      [statusOf('px'), statusOf('kp'), statusOf('plain')],
      ['✓ Host key pinned✓ Connection OK through the SOCKS5 proxy alice@127.0.0.1:9050 · home folder listed · searches with find · checksums: md5sum',
        '✓ Host key pinned✗ Connection through the SOCKS5 proxy fake-user@127.0.0.1:9 failed: the proxy turned down the user name and password',
        '✓ Host key pinned✓ Connection OK · home folder listed · searches with find · checksums: md5sum']);
    // A server that can't be reached (ADD-SERVER.md 5.6): what to check and the library's own words
    // under it, each on its own line, as text.
    settings.tests = { plain: tested({ name: 'plain', ok: false, grabOk: false, grabSearch: '', checksums: '',
      grabError: 'plain (u@x.example:22) answered, but not as an SSH server: it said "<b>hi</b>"', grabHint: 'Check the <port>.',
      grabDetail: 'libssh2 -13: \u202Ebanner' }) };
    renderServers();
    const failedCard = card('plain').querySelector('.server-status');
    check('card: a failed test says what to check and the library\'s words under what happened, as text',
      [statusOf('plain'), failedCard.querySelectorAll('b').length,
        ['.problem-hint', '.problem-detail'].map((x) => { const el = failedCard.querySelector(x); return el && getComputedStyle(el).display; })],
      ['✓ Host key pinned✗ Connection failed: plain (u@x.example:22) answered, but not as an SSH server: it said "<b>hi</b>"' +
        'Check the <port>.Details: libssh2 -13: ⟨U+202E⟩banner', 0, ['block', 'block']]);
    settings.tests = {};
    // A saved name or user with a character that doesn't show (3b): marked wherever it is shown, exact where it
    // is what the buttons and the Server box send.
    {
      const odd = 'Bo\u200Bx';
      settings.servers = [...settings.servers, { ...settings.servers.find((s) => s.name === 'plain'), name: odd, user: 'u\u200D\u00A01' }];
      renderServers();
      const oddCard = card('Bo⟨U+200B⟩x');
      check('card: a character that doesn\'t show in a saved name or user is marked', [!!oddCard,
        oddCard && oddCard.textContent.includes('u⟨U+200D⟩⟨U+00A0⟩1@')], [true, true]);
      const before = sent.length;
      // The whole set the program marks (local::shown), what looks like nothing or like a plain space.
      check('names: what a server\'s name can hide is marked, above U+FFFF too',
        ['\u3164', '\uFE0F', '\u034F', '\u180B', '\u2028', '\u206A', '\uFFA0', '\u{E0061}', '\u202E', '\u3000', 'é 中😀'].map(nameVisible),
        ['⟨U+3164⟩', '⟨U+FE0F⟩', '⟨U+034F⟩', '⟨U+180B⟩', '⟨U+2028⟩', '⟨U+206A⟩', '⟨U+FFA0⟩', '⟨U+E0061⟩', '⟨U+202E⟩', '⟨U+3000⟩', 'é 中😀']);
      if (oddCard) oddCard.querySelector('[data-act="test"]').click();
      check('card: its buttons send the name exactly as it is saved', sent.slice(before).map((m) => m.name), [odd]);
      settings.tests = {};
      // Its Edit: marked in the title, sent exactly, a space at its end that isn't the plain one included.
      const edged = 'Box\u3164\u00A0';
      settings.servers = settings.servers.map((s) => (s.name === odd ? { ...s, name: edged } : s));
      renderServers();
      openForm(edged);
      check('form: such a name is marked in the title', $('#form-title').textContent, 'Edit Box⟨U+3164⟩⟨U+00A0⟩');
      const asked = sent.length;
      $('#server-form').requestSubmit();
      check('form: an Edit sends the name exactly as it is saved',
        sent.slice(asked).filter((m) => m.type === 'serverSave').map((m) => m.name), [edged]);
      closeForm();
      settings.servers = settings.servers.filter((s) => s.name !== edged);
      renderServers();
      const browseNow = { ...state.browse };
      Object.assign(state.browse, { server: edged, path: '', top: true, crumbs: [], under: null });
      renderSearchBox();
      renderBrowseBar();
      check('browse: such a server\'s name is marked in the search box and the path', [$('#query').placeholder,
        [...document.querySelectorAll('#crumbs .crumb')].pop().textContent],
      ['Search Box⟨U+3164⟩⟨U+00A0⟩', 'Box⟨U+3164⟩⟨U+00A0⟩']);
      Object.assign(state.browse, { crumbs: [{ name: 'a\u200Bb', path: 'a\u200Bb' }] });
      renderSearchBox();
      check('browse: a folder\'s name too', $('#query').placeholder, 'Search a⟨U+200B⟩b');
      state.browse.server = 'plain';
      check('browse: Back\'s and Forward\'s words too', [{ server: edged, path: '', top: true }, { server: edged, path: 'x/a\u200Bb' }].map(placeName),
        ['Box⟨U+3164⟩⟨U+00A0⟩', 'a⟨U+200B⟩b on Box⟨U+3164⟩⟨U+00A0⟩']);
      Object.assign(state.browse, browseNow);
      renderSearchBox();
      renderBrowseBar();
      const remotesNow = state.remotes;
      const chosen = state.remote;
      state.remotes = [...remotesNow, { name: odd, host: 'o', user: 'u\u200B', method: 'probe' }];
      state.remote = odd;
      renderRemotes();
      check('server box: a character that doesn\'t show in a name is marked, the value exact',
        [$('#remote').selectedOptions[0].textContent, $('#remote').value === odd, $('#remote-info').textContent.includes('u⟨U+200B⟩@o')],
        ['Bo⟨U+200B⟩x', true, true]);
      state.remotes = remotesNow;
      state.remote = chosen;
      renderRemotes();
      check('names: joiners and variation selectors stay in a file\'s name (words and emoji are written with them)',
        [esc('\u0645\u06CC\u200C\u062E.txt'), esc('\u2764\uFE0F\u200D'), esc('a\u200B\uFEFF<b>')],
        ['\u0645\u06CC\u200C\u062E.txt', '\u2764\uFE0F\u200D', 'a⟨U+200B⟩⟨U+FEFF⟩&lt;b&gt;']);
    }

    // An IPv6 address with its port, in brackets: on the card and in the host-key question.
    const plainHost = settings.servers.find((s) => s.name === 'plain').host;
    settings.servers.find((s) => s.name === 'plain').host = '2001:db8::1';
    renderServers();
    const sixCard = card('plain').querySelector('.server-meta').textContent.startsWith('u@[2001:db8::1]:23 ');
    settings.servers.find((s) => s.name === 'plain').host = plainHost;
    renderServers();
    onHostKeys({ type: 'hostKeys', kind: 'add', name: 'six', host: '2001:db8::1', port: 2222, fingerprints: [{ type: 'ED25519', hash: 'SHA256:x' }],
      lines: [], note: '' });
    const sixAsked = $('#modal-body b').textContent;
    closeModal(false);
    check('server: an IPv6 address has brackets before its port, a name none', [sixCard, sixAsked, hostPort('box.example', 23)],
      [true, '[2001:db8::1]:2222', 'box.example:23']);

    // Add: directly unless a proxy is chosen.
    openForm(null);
    check('form: a new server connects directly, the proxy\'s fields hidden', [kindOn(), proxyShown().some(Boolean), $('#proxy-from').hidden],
      [['none'], false, true]);
    check('form: Connect is a radio group named by its label', [$('#f-proxy').getAttribute('role'), $(`#${$('#f-proxy').getAttribute('aria-labelledby')}`).textContent,
      [...$('#f-proxy').querySelectorAll('button')].map((x) => [x.getAttribute('role'), x.textContent])],
    ['radiogroup', 'Connect', [['radio', 'Directly'], ['radio', 'SOCKS5 proxy'], ['radio', 'HTTP proxy'], ['radio', 'Another server']]]);
    $('#f-name').value = 'np';
    $('#f-host').value = 'x.example';
    $('#f-user').value = 'u';
    $('#f-auth button[data-auth="agent"]').click();
    $('#f-proxy button[data-proxy="socks5"]').click();
    check('form: SOCKS5 proxy shows its host, port, user and password, and the hint', [kindOn(), proxyShown().every(Boolean),
      /never goes around the proxy.*looks up the server's name.*unencrypted/s.test($('#proxy-hint').textContent)], [['socks5'], true, true]);
    check('form: the proxy password waits for a user', [$('#f-proxy-secret').disabled, $('#f-proxy-secret').placeholder], [true, 'Only with a proxy user']);
    type('#f-proxy-host', ' [::1] ');
    type('#f-proxy-port', '1080');
    type('#f-proxy-user', ' alice ');
    check('form: with a user, its password may be typed', [$('#f-proxy-secret').disabled, $('#f-proxy-secret').placeholder], [false, 'Only if the proxy wants one']);
    $('#f-proxy-secret').value = 'fake-typed-pw';
    sent.length = 0;
    saveForm();
    check('form: Save sends the route: its kind, the host without brackets, the port, the user and the password typed',
      routeOf(lastSave()), ['socks5', '::1', 1080, 'alice', 'fake-typed-pw']);
    check('form: the typed password goes with the message and stays typed', $('#f-proxy-secret').value, 'fake-typed-pw');
    const before = $('#settings-status').textContent;
    onServerReaching({ type: 'serverReaching', host: 'x.example', port: 2222, through: 'the SOCKS5 proxy', address: '' });
    check('form: the status says the server is reached through the proxy, once the host says it begins',
      [before, $('#settings-status').textContent], ['', 'Connecting to x.example:2222 through the SOCKS5 proxy…']);
    setStatus('');
    type('#f-proxy-port', '');
    saveForm();
    const blankPort = lastSave().proxyPort;
    type('#f-proxy-port', 'abc');
    saveForm();
    check('form: a blank port goes as 0, one that isn\'t a number as -1: the backend names the field', [blankPort, lastSave().proxyPort], [0, -1]);
    $('#f-proxy button[data-proxy="http"]').click();
    type('#f-proxy-port', '3128');
    $('#f-proxy-secret').value = 'fake-typed-pw';
    type('#f-proxy-user', '');
    saveForm();
    check('form: HTTP without a user: no password goes', [routeOf(lastSave()), $('#f-proxy-secret').disabled], [['http', '::1', 3128, '', ''], true]);
    type('#f-proxy-user', 'alice');
    $('#f-proxy-secret').value = 'fake-typed-pw';
    $('#f-proxy button[data-proxy="none"]').click();
    saveForm();
    check('form: Directly: nothing of the proxy\'s fields goes, and they hide', [routeOf(lastSave()), proxyShown().some(Boolean)],
      [['none', '', 0, '', ''], false]);
    setStatus('');

    // The backend's errors beside their fields, the field focused.
    $('#f-proxy button[data-proxy="socks5"]').click();
    const besides = [];
    for (const [field, input] of [['proxy', '#f-proxy-host'], ['proxyPort', '#f-proxy-port'], ['proxyUser', '#f-proxy-user'],
      ['proxySecret', '#f-proxy-secret'], ['connect', '#f-proxy button']]) {
      clearFieldErrors();
      onServerError({ type: 'serverError', form: settings.form.id, field, message: `fake ${field} problem` });
      besides.push([$(`.field-error[data-for="${field}"]`).textContent, document.activeElement === $(input)]);
    }
    check('form: each of the route\'s problems is said beside its field, which takes the focus', besides,
      [['fake proxy problem', true], ['fake proxyPort problem', true], ['fake proxyUser problem', true], ['fake proxySecret problem', true],
        ['fake connect problem', true]]);
    clearFieldErrors();
    closeForm();

    // Edit: the proxy as saved; its password kept only for the same kind, host, port and user.
    openForm('px');
    check('edit: the proxy as saved is filled in, never a password', [kindOn(), $('#f-proxy-host').value, $('#f-proxy-port').value, $('#f-proxy-user').value,
      $('#f-proxy-secret').value, $('#f-proxy-secret').placeholder, $('#proxy-from').hidden],
    [['socks5'], '127.0.0.1', '9050', 'alice', '', 'Leave blank to keep the saved password', true]);
    const holds = [];
    for (const [id, v, back] of [['#f-proxy-port', '9051', '9050'], ['#f-proxy-user', 'bob', 'alice'], ['#f-proxy-host', '127.0.0.2', '127.0.0.1']]) {
      type(id, v);
      holds.push($('#f-proxy-secret').placeholder);
      type(id, back);
    }
    $('#f-proxy button[data-proxy="http"]').click();
    holds.push($('#f-proxy-secret').placeholder);
    $('#f-proxy button[data-proxy="socks5"]').click();
    holds.push($('#f-proxy-secret').placeholder);
    const again = 'Type it again for this proxy and user, or leave blank for none';
    check('edit: another port, user, host or kind: the saved password stays with the one it was typed for', holds,
      [again, again, again, again, 'Leave blank to keep the saved password']);
    sent.length = 0;
    saveForm();
    check('edit: Save with nothing typed: the same route, no password (the backend keeps the saved one)',
      [lastSave().editing, lastSave().name, routeOf(lastSave())], [true, 'px', ['socks5', '127.0.0.1', 9050, 'alice', '']]);
    setStatus('');
    closeForm();
    // Even an offer that carried a password (the backend sends none) never fills it in.
    settings.servers[0] = srv({ name: 'px', route: socksLine.said, routeFrom: 'line', proxyOffer: { ...socksLine, password: 'fake-never-shown' } });
    openForm('px');
    check('edit: no saved password ever reaches a field', [$('#f-proxy-secret').value, $('#server-form').innerHTML.includes('fake-never'),
      [...$('#server-form').querySelectorAll('input')].some((i) => i.value.includes('fake-never'))], ['', false, false]);
    closeForm();
    openForm('kp');
    check('edit: a proxy kept in grab\'s store is filled in, and where it comes from said',
      [kindOn(), $('#f-proxy-host').value, $('#f-proxy-port').value, $('#f-proxy-user').value, $('#proxy-from').hidden, $('#proxy-from').textContent,
        getComputedStyle($('#proxy-from')).color === token('muted')],
      [['socks5'], '127.0.0.1', '9', 'fake-user', false, 'kp goes through the SOCKS5 proxy fake-user@127.0.0.1:9, kept in grab\'s store (from ' +
        'rclone, or a proxy line since removed): Save writes it into grab.conf.', true]);
    closeForm();
    openForm('two');
    sent.length = 0;
    saveForm();
    check('edit: Save with no Connect chosen is refused beside it, nothing sent',
      [sent.length, $('.field-error[data-for="connect"]').textContent, document.activeElement === $('#f-proxy button')],
      [0, 'choose how grab connects to it: Directly, SOCKS5 proxy, HTTP proxy or Another server', true]);
    $('#f-proxy button[data-proxy="none"]').click();
    saveForm();
    check('edit: once chosen it goes', routeOf(lastSave()), ['none', '', 0, '', '']);
    setStatus('');
    closeForm();

    // Trust: the note when the keys were read through a proxy and one isn't pinned yet.
    const note = 'Read through the SOCKS5 proxy 127.0.0.1:9050. A proxy can show its own key here; if you can, compare these ' +
      'fingerprints with the server\'s owner.';
    const keysMsg = (over) => ({ type: 'hostKeys', kind: 'add', name: 'np', host: 'x.example', port: 23,
      fingerprints: [{ type: 'ED25519', hash: 'SHA256:fake' }], lines: [], note: '', ...over });
    onHostKeys(keysMsg({ note }));
    const shown = $('#modal-body .proxy-note');
    const paragraphs = [...$('#modal-body').querySelectorAll('p')].map((p) => p.className);
    check('trust: keys read through a proxy, one new: the note after the fingerprints, in the warning colour',
      [!$('#modal').hidden, shown && shown.textContent, paragraphs, shown && getComputedStyle(shown).borderLeftColor === token('warn')],
      [true, note, ['', 'muted', 'proxy-note', 'muted'], true]);
    closeModal(false);
    onHostKeys(keysMsg({ kind: 'trust', name: 'px' }));
    check('trust: directly, or every key pinned already: no note', !!$('#modal-body .proxy-note'), false);
    closeModal(false);

    settings.servers = serversWas;
    settings.tests = {};
    settings.form = null;
    renderServers();
    document.activeElement.blur();
    $('#settings-view').hidden = viewWas;
    settings.open = openWas;
    setStatus('');
    sent.length = 0;
  }

  // ---- Settings → a server's route through another server (JUMPHOSTS.md 3.11, chunk 2) ----------
  // The cards say the jump host a server goes through, the servers a jump host carries and a
  // jump-only one; a test says its jump host and a jump-only server's login only; the form's
  // fourth Connect choice with its Through list (not itself, one that goes through another greyed),
  // its hint, "Connect from" and the jump-only switch greyed while it's chosen (what they held put
  // back), Another server greyed on a jump host's own form and with nothing to go through, the jump
  // host's errors beside the list, Edit's start from what a save keeps (or a choice to make), the
  // jump-only switch sent, Remove's warning for a jump host, Trust's note read through one.
  {
    const viewWas = $('#settings-view').hidden;
    const openWas = settings.open;
    const serversWas = settings.servers;
    $('#settings-view').hidden = false; // shown, so its fields take focus
    settings.open = true;
    const direct = { kind: 'none', host: '', port: 0, user: '', said: '', from: '', passwordSaved: false };
    const srv = (over) => ({ name: 'x', isDefault: false, roots: [], depth: 4, maxConnections: null, autoConnections: 12,
      error: '', host: 'x.example', user: 'u', port: 22, auth: 'agent', keyFile: '', search: 'find', pinned: true, guard: '',
      connectionKeys: '', bind: '', connectTimeout: null, ioTimeout: null, secretSaved: null, route: '', routeFrom: '',
      proxyOffer: direct, proxyWhy: '', jump: '', jumpFor: [], jumpOnly: false, jumpOffer: '', jumpLost: false,
      removeWarning: '', ...over });
    const mainWarning = 'Box and Lab go through Main. After removing Main they won\'t connect until you choose another way ' +
      'for them in Edit.';
    const fixture = () => [
      srv({ name: 'Main', isDefault: true, host: '65.21.224.123', port: 39909, user: 'dragon', jumpFor: ['Box', 'Lab'],
        removeWarning: mainWarning }),
      srv({ name: 'Box', host: '10.0.0.5', user: 'giorgi', jump: 'Main', jumpOffer: 'Main' }),
      srv({ name: 'Lab', host: '10.0.0.6', jump: 'Main', jumpOffer: 'Main', bind: '', connectionKeys: '' }),
      srv({ name: 'Pi', host: 'pi.example', bind: '10.0.0.2', connectionKeys: 'bind 10.0.0.2' }),
    ];
    settings.servers = fixture();
    settings.tests = {};
    settings.form = null;
    renderServers();
    const card = (name) => [...document.querySelectorAll('#server-list .server')].find((c) => c.querySelector('.server-name').textContent === name);
    const meta = (name) => card(name).querySelector('.server-meta').textContent;
    const statusOf = (name) => card(name).querySelector('.server-status').textContent;
    const badges = (name) => [...card(name).querySelectorAll('.badge')].map((b) => b.textContent);
    const acts = (name) => [...card(name).querySelectorAll('button[data-act]')].map((b) => b.dataset.act);
    const kindOn = () => [...$('#f-proxy').querySelectorAll('button')].filter((x) => x.getAttribute('aria-checked') === 'true').map((x) => x.dataset.proxy);
    const throughShown = () => [...document.querySelectorAll('[data-through-only]')].map((el) => !el.hidden);
    const options = () => [...$('#f-jump').options].map((o) => [o.value, o.textContent, o.disabled]);
    const pick = (v) => { $('#f-jump').value = v; $('#f-jump').dispatchEvent(new Event('change', { bubbles: true })); };
    const type = (id, v) => { $(id).value = v; $(id).dispatchEvent(new Event('input', { bubbles: true })); };
    const lastSave = () => { const m = sent.filter((x) => x.type === 'serverSave'); return m[m.length - 1]; };
    const jumpBtn = () => $('#f-proxy button[data-proxy="jump"]');
    const token = (name) => {
      const probe = document.createElement('span');
      probe.style.color = `var(--${name})`;
      document.body.append(probe);
      const c = getComputedStyle(probe).color;
      probe.remove();
      return c;
    };

    // The cards.
    check('jump: a card says the jump host it goes through after the login\'s address',
      [meta('Box').startsWith('giorgi@10.0.0.5:22 · through Main · ssh-agent · searched '), meta('Pi').includes('through')], [true, false]);
    check('jump: a jump host\'s card says whom it carries; the rest say nothing of it',
      [meta('Main').startsWith('dragon@65.21.224.123:39909 · jump host for Box, Lab · ssh-agent · searched '),
        meta('Box').includes('jump host'), meta('Pi').includes('jump host')], [true, false, false]);
    settings.servers[0].jumpOnly = true;
    settings.servers[0].isDefault = false;
    renderServers();
    check('jump: a jump-only server says so beside its name, and says no searches, downloads or Make default',
      [badges('Main'), meta('Main'), acts('Main'), acts('Pi').includes('default')],
      [['jump host only'], 'dragon@65.21.224.123:39909 · jump host for Box, Lab · ssh-agent', ['test', 'host-key', 'edit', 'remove'], true]);
    settings.servers[0].jumpOnly = false;
    settings.servers[0].pinned = false;
    renderServers();
    check('jump: behind a jump host not trusted yet, the card says to trust it first; its own card the usual line',
      [statusOf('Box'), statusOf('Main').startsWith('⚠ Host key not trusted yet'), card('Box').querySelectorAll('.warn').length],
      ['✓ Host key pinned⚠ Main\'s host key isn\'t trusted yet: Trust Main first, as Box goes through it.', true, 1]);
    settings.servers[0].pinned = true;
    const refused = '[Box] goes through Main, which grab doesn\'t connect to: [Main] has no connection details';
    settings.servers[1].guard = refused;
    renderServers();
    check('jump: a jump host grab can\'t go through: Not usable, naming the hop, no Trust',
      [statusOf('Box'), acts('Box').includes('trust')], [`✗ Not usable: ${refused}`, false]);
    settings.servers = fixture();

    // The test line.
    settings.tests = { Box: { pending: true } };
    renderServers();
    const testedLine = (over) => ({ type: 'serverTested', ok: true, grabOk: true, grabError: '', unusable: '', grabSearch: 'with find',
      checksums: 'checksums: md5sum', through: '', loginOnly: false, ...over });
    const pending = statusOf('Box');
    settings.tests = {
      Box: testedLine({ name: 'Box', through: 'Main' }),
      Lab: testedLine({ name: 'Lab', ok: false, grabOk: false, grabSearch: '', checksums: '', through: 'Main',
        grabError: 'Main couldn\'t reach 10.0.0.6:22 (is the server up, and is that its address as Main sees it?)' }),
      Pi: testedLine({ name: 'Pi', ok: false, grabOk: false, grabSearch: '', checksums: '', through: 'Main',
        grabError: 'the jump host Main: can\'t reach 65.21.224.123:39909: connection refused (is it running?)' }),
      Main: testedLine({ name: 'Main', grabSearch: '', checksums: '', loginOnly: true,
        agreed: { kex: 'curve25519-sha256', hostKey: 'ssh-ed25519', cipher: 'chacha20-poly1305@openssh.com', mac: '' } }),
    };
    renderServers();
    check('jump: Test says its jump host under way, OK through it, a failure naming the hop, a jump-only login only',
      [pending, statusOf('Box'), statusOf('Lab'), statusOf('Pi'), statusOf('Main')],
      ['✓ Host key pinnedTesting the connection through Main…',
        '✓ Host key pinned✓ Connection OK through Main · home folder listed · searches with find · checksums: md5sum',
        '✓ Host key pinned✗ Connection through Main failed: Main couldn\'t reach 10.0.0.6:22 (is the server up, and is that its address as Main sees it?)',
        '✓ Host key pinned✗ Connection through Main failed: the jump host Main: can\'t reach 65.21.224.123:39909: connection refused (is it running?)',
        '✓ Host key pinned✓ Connection OK · logged in (used only as a jump host) · agreed: curve25519-sha256 · ssh-ed25519 · chacha20-poly1305@openssh.com']);
    settings.tests = {};
    renderServers();

    // Add: the fourth choice and its list.
    openForm(null);
    check('jump form: a new server starts directly, Through hidden; Another server a radio of Connect, named and described',
      [kindOn(), throughShown(), jumpBtn().getAttribute('role'), jumpBtn().textContent, jumpBtn().disabled, jumpBtn().tabIndex,
        jumpBtn().getAttribute('aria-describedby'), $('label[for="f-jump"]').textContent, $('#f-jump').getAttribute('aria-describedby')],
      [['none'], [false, false], 'radio', 'Another server', false, 0, 'jump-why', 'Through', 'jump-hint']);
    $('#f-name').value = 'Nw';
    $('#f-host').value = '10.0.0.9';
    $('#f-user').value = 'u';
    $('#f-auth button[data-auth="agent"]').click();
    type('#f-bind', '10.0.0.2');
    $('#f-jump-only').checked = true;
    jumpBtn().click();
    check('jump form: Another server shows Through: the saved servers in order, one that goes through another greyed, none chosen yet',
      [kindOn(), throughShown(), options(), $('#f-jump').value],
      [['jump'], [true, true], [['', 'Choose a server…', true], ['Main', 'Main', false], ['Box', 'Box (goes through Main)', true],
        ['Lab', 'Lab (goes through Main)', true], ['Pi', 'Pi', false]], '']);
    check('jump form: Connect from and the jump-only switch are the jump host\'s: greyed, emptied, why said',
      [$('#f-bind').disabled, $('#f-bind').value, $('#f-bind').placeholder, $('#bind-hint').textContent,
        $('#f-jump-only').disabled, $('#f-jump-only').checked, $('#jump-only-hint').textContent],
      [true, '', 'set on the jump host',
        'Through a jump host, connections leave this PC as the jump host\'s do: set Connect from on the jump host. Saving leaves ' +
        'this server\'s own (10.0.0.2) out.', true, false,
        'A server that goes through another can\'t be a jump host itself (grab takes one jump host). Saving turns this off.']);
    sent.length = 0;
    saveForm();
    check('jump form: Save with no server chosen is refused beside the list, which takes the focus; nothing sent',
      [sent.length, $('.field-error[data-for="jump"]').textContent, document.activeElement === $('#f-jump')],
      [0, 'choose the server to go through', true]);
    clearFieldErrors();
    pick('Main');
    check('jump form: the hint names the jump host and this server', [$('#jump-hint').textContent, $('#f-bind').placeholder],
      ['grab logs in to Main first and connects to Nw from there: write Host and Port as Main sees them (often a private ' +
        'address). grab never goes around Main. Main logs in as its own card says; its proxy, if it has one, carries the first step.',
        'set on Main']);
    type('#f-name', 'Nw2');
    check('jump form: the hint follows the name typed', $('#jump-hint').textContent.includes('connects to Nw2 from there'), true);
    saveForm();
    const saved = lastSave();
    onServerReaching({ type: 'serverReaching', host: '10.0.0.9', port: 22, through: 'Main', address: '' });
    check('jump form: Save sends the jump host, no proxy, no bind and not jump-only; the status says the fetch goes through it',
      [saved.proxyKind, saved.jump, saved.proxyHost, saved.proxyPort, saved.proxyUser, saved.proxySecret, saved.bind, saved.jumpOnly,
        $('#settings-status').textContent],
      ['jump', 'Main', '', 0, '', '', '', false, 'Connecting to 10.0.0.9:22 through Main…']);
    setStatus('');
    $('#f-proxy button[data-proxy="none"]').click();
    check('jump form: another way puts back what Connect from and the switch held, and hides Through',
      [throughShown(), $('#f-bind').disabled, $('#f-bind').value, $('#f-bind').placeholder, $('#f-jump-only').disabled,
        $('#f-jump-only').checked, $('#jump-only-hint').textContent],
      [[false, false], false, '10.0.0.2', 'any address', false, true, 'Kept out of Browse, All servers and searches; Test only logs in.']);
    saveForm();
    check('jump form: directly: no jump host goes, the bind and the switch do', [lastSave().proxyKind, lastSave().jump, lastSave().bind,
      lastSave().jumpOnly], ['none', '', '10.0.0.2', true]);
    setStatus('');
    jumpBtn().click();
    check('jump form: chosen again, the list keeps Main', [$('#f-jump').value, $('#f-bind').value], ['Main', '']);
    // The backend's words for the jump host beside the list (an untrusted one, as check_jump_field says it).
    const untrusted = 'Main\'s host key isn\'t trusted yet: Trust Main first (Trust… on Main\'s card)';
    onServerError({ type: 'serverError', form: settings.form.id, field: 'jump', message: untrusted });
    check('jump form: the backend\'s problem with the jump host beside the list, which takes the focus',
      [$('.field-error[data-for="jump"]').textContent, document.activeElement === $('#f-jump')], [untrusted, true]);
    clearFieldErrors();
    closeForm();

    // Edit: from what a save keeps.
    openForm('Box');
    check('edit jump: a server through a jump host starts there, its own name not in the list',
      [kindOn(), $('#f-jump').value, options().map((o) => o[0]), $('#proxy-from').hidden, $('#jump-why').hidden],
      [['jump'], 'Main', ['Main', 'Lab', 'Pi'], true, true]);
    sent.length = 0;
    saveForm();
    check('edit jump: Save with nothing changed keeps it', [lastSave().editing, lastSave().name, lastSave().proxyKind, lastSave().jump],
      [true, 'Box', 'jump', 'Main']);
    setStatus('');
    closeForm();
    openForm('Main');
    check('edit jump: on a jump host\'s own form Another server is greyed, and why; the switch is there',
      [jumpBtn().disabled, $('#jump-why').hidden, $('#jump-why').textContent, kindOn(), $('#f-jump-only').disabled],
      [true, false, 'Box, Lab go through Main, so Main connects directly or through a proxy.', ['none'], false]);
    jumpBtn().click();
    check('edit jump: a greyed Another server can\'t be chosen', kindOn(), ['none']);
    $('#f-jump-only').checked = true;
    sent.length = 0;
    saveForm();
    check('edit jump: the jump-only switch goes with the save', [lastSave().proxyKind, lastSave().jumpOnly], ['none', true]);
    setStatus('');
    closeForm();
    // An Edit with a route the save can't keep as it is has to choose.
    settings.servers.push(
      srv({ name: 'Bad', proxyOffer: { kind: 'socks5', host: '127.0.0.1', port: 9050, user: '', said: 'the SOCKS5 proxy 127.0.0.1:9050',
        from: 'line', passwordSaved: false }, route: 'the SOCKS5 proxy 127.0.0.1:9050', routeFrom: 'line', jump: 'Main', jumpOffer: 'Main' }),
      srv({ name: 'Lost', jumpLost: true }),
      srv({ name: 'Gone', jump: 'Old', jumpOffer: 'Old' }));
    const mustChoose = [];
    for (const name of ['Bad', 'Lost']) {
      openForm(name);
      mustChoose.push([kindOn(), $('#proxy-from').hidden, $('#proxy-from').textContent,
        getComputedStyle($('#proxy-from')).color === token('warn')]);
      closeForm();
    }
    check('edit jump: both a proxy and a jump host, or grab\'s copy kept with no line: no choice on, why in the warning colour',
      mustChoose,
      [[[], false, 'Bad has both a proxy and a jump host, and grab takes one: choose Directly, SOCKS5 proxy, HTTP proxy or Another server.', true],
        [[], false, 'Lost has a jump host kept in grab\'s store but no jump line in grab.conf: choose Another server and its jump host, or ' +
          'Directly.', true]]);
    openForm('Gone');
    check('edit jump: a jump host that isn\'t a saved server any more is shown greyed, so the save says why',
      [kindOn(), $('#f-jump').value, options()[0]], [['jump'], 'Old', ['Old', 'Old (not one to go through)', true]]);
    sent.length = 0;
    saveForm();
    check('edit jump: ... and goes to the backend to say it', lastSave().jump, 'Old');
    setStatus('');
    closeForm();
    // Nothing to go through: the first server, or only ones that go through another.
    settings.servers = [];
    openForm(null);
    const first = [jumpBtn().disabled, $('#jump-why').hidden, $('#jump-why').textContent];
    closeForm();
    settings.servers = [srv({ name: 'Box', jump: 'Main', jumpOffer: 'Main' })];
    openForm(null);
    check('jump form: with no saved server to go through, Another server is greyed and says so',
      [first, jumpBtn().disabled],
      [[true, false, 'To go through another server, add that server first: there\'s no saved server to go through yet (one that ' +
        'connects directly or through a proxy).'], true]);
    closeForm();
    settings.servers = fixture();
    renderServers();

    // Remove: a jump host's dialog says first who goes through it.
    onSettingsAction('remove', 'Main');
    const warn = $('#modal-body .remove-warning');
    check('jump remove: Remove of a jump host says first who goes through it, in the warning colour, Cancel focused',
      [$('#modal-title').textContent, warn && warn.textContent, $('#modal-body').firstElementChild === warn,
        warn && getComputedStyle(warn).borderLeftColor === token('warn'), document.activeElement === $('#modal-cancel')],
      ['Remove Main?', mainWarning, true, true, true]);
    closeModal(false);
    onSettingsAction('remove', 'Pi');
    check('jump remove: nothing goes through Pi: no warning', !!$('#modal-body .remove-warning'), false);
    closeModal(false);
    check('jump remove: cancelled, nothing sent', sent.filter((m) => m.type === 'serverRemove').length, 0);

    // Trust: keys read through a jump host, one not pinned yet.
    const note = 'Read through the jump host Main. Main could connect grab to another machine and show its key here; if you can, ' +
      'compare these fingerprints with the server\'s owner.';
    onHostKeys({ type: 'hostKeys', kind: 'add', name: 'Nw', host: '10.0.0.9', port: 22, fingerprints: [{ type: 'ED25519', hash: 'SHA256:fake' }],
      lines: [], note });
    check('jump trust: the note read through the jump host after the fingerprints', $('#modal-body .proxy-note').textContent, note);
    closeModal(false);
    sent.length = 0;

    settings.servers = serversWas;
    settings.tests = {};
    settings.form = null;
    renderServers();
    document.activeElement.blur();
    $('#settings-view').hidden = viewWas;
    settings.open = openWas;
    setStatus('');
    sent.length = 0;
  }

  // ---- connection limits on the cards and the form (LIMITS.md 3.9, chunk 2) ----------------------
  // Each card says the connections grab goes by: automatic, written, learned below them (when, the
  // ceiling, Forget), one it goes by for now while another grab is connected, one it couldn't save,
  // a try at one more; the form's hint the same; Forget (real clicks) sends serverForgetLimit, and its
  // answer shows in the head; a list from an older backend (no "connections", no "learned") as before.
  {
    const viewWas = $('#settings-view').hidden;
    const openWas = settings.open;
    const serversWas = settings.servers;
    const dateWas = formats.date;
    const localeWas = formats.locale;
    $('#settings-view').hidden = false;
    settings.open = true;
    formats.date = 'iso';
    const day = Math.floor(new Date(2026, 10, 28, 12, 0, 0).getTime() / 1000); // local noon, 28 Nov 2026
    const srv = (over) => ({ name: 'x', isDefault: false, roots: [], depth: 4, maxConnections: null, autoConnections: 12,
      connections: 12, learned: null, error: '', host: 'x.example', user: 'u', port: 22, auth: 'agent', keyFile: '', search: 'find',
      pinned: true, guard: '', connectionKeys: '', bind: '', connectTimeout: null, ioTimeout: null, secretSaved: null, route: '',
      routeFrom: '', proxyOffer: { kind: 'none', host: '', port: 0, user: '', said: '', from: '', passwordSaved: false },
      proxyWhy: '', jump: '', jumpFor: [], jumpOnly: false, jumpOffer: '', jumpLost: false, removeWarning: '', ...over });
    const learnedOf = (limit, since, live = '', trying = false) => ({ limit, since, live, trying });
    settings.servers = [
      srv({ name: 'Auto' }),
      srv({ name: 'Mine', maxConnections: 3, connections: 3 }),
      srv({ name: 'Box', host: 'u1.your-storagebox.de', autoConnections: 14, connections: 4, learned: learnedOf(4, day) }),
      srv({ name: 'Capped', maxConnections: 6, connections: 1, learned: learnedOf(1, 0) }),
      srv({ name: 'Trying', connections: 5, learned: learnedOf(4, day, '', true) }),
      srv({ name: 'Shared', connections: 2, learned: learnedOf(2, 0, 'shared') }),
      srv({ name: 'Disk', connections: 2, learned: learnedOf(2, 0, 'unsaved') }),
      srv({ name: 'Old', connections: undefined, learned: undefined, autoConnections: 7 }),
    ];
    settings.tests = {};
    settings.form = null;
    renderServers();
    const card = (name) => [...document.querySelectorAll('#server-list .server')].find((c) => c.querySelector('.server-name').textContent === name);
    const conns = (name) => {
      const m = card(name).querySelector('.server-meta').textContent;
      return m.slice(m.indexOf('up to '));
    };
    const forgets = (name) => [...card(name).querySelectorAll('[data-act="forget-limit"]')];
    const click = (el) => {
      const r = el.getBoundingClientRect();
      for (const type of ['mousedown', 'mouseup', 'click']) {
        el.dispatchEvent(new MouseEvent(type, { bubbles: true, cancelable: true, clientX: r.left + 2, clientY: r.top + 2, button: 0 }));
      }
    };
    const lastSent = (type) => { const m = sent.filter((x) => x.type === type); return m[m.length - 1]; };

    check('limits: nothing learned says the ceiling, automatic or written, as before',
      [conns('Auto'), conns('Mine'), conns('Old')],
      ['up to 12 download connections (automatic)', 'up to 3 download connections', 'up to 7 download connections (automatic)']);
    check('limits: a learned limit says the server took no more, when, the ceiling and Forget',
      [conns('Box'), conns('Capped')],
      ['up to 4 download connections (Box took no more on 2026-11-28; automatic 14 · Forget)',
        'up to 1 download connection (learned earlier; yours is 6 · Forget)']);
    check('limits: a try at one more says so, with no Forget meanwhile',
      [conns('Trying'), forgets('Trying').length], ['up to 5 download connections (trying one more than the 4 learned on 2026-11-28)', 0]);
    check('limits: one for now beside another grab, and one grab couldn\'t save, each with Forget',
      [conns('Shared'), conns('Disk')],
      ['up to 2 download connections for now (Shared took no more while another grab was connected to it: not remembered; ' +
        'automatic 12 · Forget)',
      'up to 2 download connections (Disk took no more, and grab couldn\'t save it: until grab closes; automatic 12 · Forget)']);
    check('limits: Forget is a link button beside a learned limit only',
      [forgets('Box').map((b) => [b.type, b.className, b.dataset.name]), forgets('Auto').length, forgets('Mine').length],
      [[['button', 'link', 'Box']], 0, 0]);
    formats.date = 'windows';
    formats.locale = { shortDate: 'dd.MM.yyyy', shortTime: 'HH:mm' };
    renderServers();
    check('limits: the day in Settings → Interface\'s date format', conns('Box'),
      'up to 4 download connections (Box took no more on 28.11.2026; automatic 14 · Forget)');
    formats.locale = { shortDate: "dd'<b>'MM", shortTime: 'HH:mm' };
    renderServers();
    check('limits: a date format\'s own text shows as written, never as HTML',
      [conns('Box'), card('Box').querySelectorAll('.server-meta b').length],
      ['up to 4 download connections (Box took no more on 28<b>11; automatic 14 · Forget)', 0]);
    formats.date = 'iso';
    formats.locale = localeWas;
    renderServers();

    sent.length = 0;
    click(forgets('Box')[0]);
    check('limits: Forget on a card asks the backend for that server', lastSent('serverForgetLimit'), { type: 'serverForgetLimit', name: 'Box' });
    settings.busy = true;
    renderServers();
    check('limits: Forget waits while Settings is busy', forgets('Box')[0].disabled, true);
    settings.busy = false;
    renderServers();
    onLimitForgotten({ type: 'limitForgotten', name: 'Box', ok: true, text: 'Forgot what grab learned about Box\'s connections: up to 14 again' });
    check('limits: Forget\'s answer in the head', [$('#settings-status').textContent, !!$('#settings-status .good')],
      ['Forgot what grab learned about Box\'s connections: up to 14 again', true]);
    onLimitForgotten({ type: 'limitForgotten', name: 'Box', ok: false, text: 'Couldn\'t forget what grab learned about Box\'s connections: access denied' });
    check('limits: a Forget that failed says why', [$('#settings-status').textContent, !!$('#settings-status .bad')],
      ['Couldn\'t forget what grab learned about Box\'s connections: access denied', true]);
    settings.saved = null;
    renderStatus();
    // Forget is a link inside the text: the accent's colour, no border, no taller than the line
    // around it.
    const token = (name) => {
      const probe = document.createElement('span');
      probe.style.color = `var(--${name})`;
      document.body.append(probe);
      const c = getComputedStyle(probe).color;
      probe.remove();
      return c;
    };
    const linkLook = (el) => {
      const cs = getComputedStyle(el);
      const line = parseFloat(getComputedStyle(el.parentElement).fontSize) * 1.6;
      return [cs.color === token('accent'), cs.borderTopWidth, el.getBoundingClientRect().height <= line];
    };
    check('limits: Forget on a card looks like a link', linkLook(forgets('Box')[0]), [true, '0px', true]);
    openForm('Box');
    check('limits form: Forget in the hint looks like a link', linkLook($('#conns-hint [data-act="forget-limit"]')), [true, '0px', true]);
    closeForm();

    // The form: the placeholder is automatic's own number, the hint what grab goes by below it.
    const hint = () => $('#conns-hint').textContent;
    openForm('Box');
    check('limits form: a learned limit in the hint, with Forget; automatic\'s own number in the field',
      [hint(), $('#f-conns').placeholder, $('#f-conns').value], ['blank = automatic (14; grab uses 4, learned on 2026-11-28 · Forget)', '14', '']);
    sent.length = 0;
    click($('#conns-hint [data-act="forget-limit"]'));
    check('limits form: Forget in the hint asks for that server, the form staying open',
      [lastSent('serverForgetLimit'), !!settings.form, sent.some((m) => m.type === 'serverSave')],
      [{ type: 'serverForgetLimit', name: 'Box' }, true, false]);
    // Settings busy and back (a Forget under way, one that failed): the hint's Forget follows.
    const hintForget = () => $('#conns-hint [data-act="forget-limit"]');
    onSettingsBusy({ type: 'settingsBusy', busy: true });
    const busyNow = hintForget().disabled;
    onSettingsBusy({ type: 'settingsBusy', busy: false });
    check('limits form: the hint\'s Forget waits while Settings is busy, and comes back',
      [busyNow, hintForget().disabled, !!settings.form], [true, false, true]);
    // The list after Forget: the hint follows it with the form open.
    settings.servers = settings.servers.map((s) => (s.name === 'Box' ? { ...s, connections: 14, learned: null } : s));
    renderConnsHint();
    check('limits form: the hint follows the list after Forget', hint(), 'blank = automatic (14)');
    closeForm();
    const hintOf = (name) => { openForm(name); const h = hint(); closeForm(); return h; };
    check('limits form: the hint for each kind',
      [hintOf('Auto'), hintOf('Mine'), hintOf('Capped'), hintOf('Trying'), hintOf('Shared'), hintOf('Disk')],
      ['blank = automatic (12)', 'blank = automatic (12)', 'blank = automatic (12; grab uses 1, learned earlier · Forget)',
        'blank = automatic (12; grab is trying 5, one more than the 4 learned on 2026-11-28)',
        'blank = automatic (12; grab uses 2 for now, while another grab is connected to Shared · Forget)',
        'blank = automatic (12; grab uses 2 until it closes · Forget)']);
    openForm(null);
    check('limits form: a new server\'s hint and placeholder', [hint(), $('#f-conns').placeholder], ['blank = automatic', '']);
    closeForm();

    settings.servers = serversWas;
    settings.tests = {};
    settings.form = null;
    formats.date = dateWas;
    formats.locale = localeWas;
    renderServers();
    document.activeElement.blur();
    $('#settings-view').hidden = viewWas;
    settings.open = openWas;
    setStatus('');
    sent.length = 0;
  }

  // ---- Settings: the categories, one page at a time, Find a setting (SETTINGS.md 3.1, chunk 1) ----
  // The vertical tab list (its order, ARIA, ↑ ↓ Home End and clicks with the page following),
  // Ctrl+Tab and Ctrl+PgDn/PgUp, Ctrl+F, Esc's steps, Alt+← and ← Back, Ctrl+, both ways, the
  // category kept while the window runs, the deep links (the empty Browse's Add server, the import
  // banner, the schedule hint), the server form as Servers' sub-page kept while another category
  // shows, Find's matches (names, hints, keywords, two categories, none) with its keys and pointer,
  // each moved control's message and the backend's answer before "Saved", the least window and
  // the split with Downloads, and the theme's colours.
  {
    settings.asked.clear();
    const serversWas = settings.servers;
    const tabs = () => [...$('#settings-tabs').querySelectorAll('[role=tab]')];
    const shown = () => [...document.querySelectorAll('#settings-view .settings-page')].filter((p) => !p.hidden).map((p) => p.id);
    const chosen = () => tabs().filter((t) => t.getAttribute('aria-selected') === 'true').map((t) => t.dataset.page).join();
    const stops = () => tabs().filter((t) => t.tabIndex === 0).map((t) => t.dataset.page);
    const page = () => `${chosen()}|${shown().join()}`;
    const at = () => (document.activeElement ? document.activeElement.id || document.activeElement.tagName : null);
    const press = (k, mods = {}, target = document.activeElement || document.body) => {
      const ev = new KeyboardEvent('keydown', { key: k, bubbles: true, cancelable: true, ...mods });
      target.dispatchEvent(ev);
      return ev.defaultPrevented;
    };
    const status = () => $('#settings-status').textContent;
    const quietStatus = () => {
      clearTimeout(settings.savedTimer);
      settings.saved = null;
      renderStatus();
    };
    const token = (name, prop = 'color') => {
      const probe = document.createElement('span');
      probe.style[prop] = `var(--${name})`;
      document.body.append(probe);
      const c = getComputedStyle(probe)[prop];
      probe.remove();
      return c;
    };
    const styleOf = (sel, prop) => { const el = $(sel); return el ? getComputedStyle(el)[prop] : null; }; // null: not there
    settings.servers = [{ name: 'Main', isDefault: true, roots: [], depth: 4, maxConnections: null, autoConnections: 2, error: '',
      host: 'main.example', user: 'u', port: 22, auth: 'agent', keyFile: '', search: 'probe', pinned: true, guard: '', connectionKeys: '',
      secretSaved: null, route: '', routeFrom: '', proxyOffer: { kind: 'none', host: '', port: 0, user: '', said: '', from: '', passwordSaved: false },
      proxyWhy: '' }];
    settings.form = null;
    renderServers();
    sent.length = 0;

    // The layout: the head, the list and its pages, each of today's settings in its category.
    check('settings: the head says Settings; the categories are a vertical tab list, in the plan\'s order',
      [$('.settings-head .title').textContent, $('#settings-tabs').getAttribute('role'), $('#settings-tabs').getAttribute('aria-orientation'),
        tabs().map((t) => [t.textContent, t.getAttribute('role'), t.getAttribute('aria-controls')])],
      ['Settings', 'tablist', 'vertical', [['Servers', 'tab', 'page-servers'], ['Connection', 'tab', 'page-connection'],
        ['Transfers', 'tab', 'page-transfers'], ['Interface', 'tab', 'page-interface'], ['Language', 'tab', 'page-language'],
        ['Updates', 'tab', 'page-updates'], ['Logging', 'tab', 'page-logging'], ['About', 'tab', 'page-about']]]);
    check('settings: each page a tab panel named by its heading',
      SETTINGS_PAGES.map((p) => {
        const el = $(`#page-${p.id}`);
        return [el.getAttribute('role'), $(`#${el.getAttribute('aria-labelledby')}`).firstChild.textContent];
      }),
      [['tabpanel', 'Servers'], ['tabpanel', 'Connection'], ['tabpanel', 'Transfers'], ['tabpanel', 'Interface'], ['tabpanel', 'Language'],
        ['tabpanel', 'Updates'], ['tabpanel', 'Logging'], ['tabpanel', 'About']]);
    const where = (sel) => $(sel).closest('.settings-page').id;
    check('settings: each of today\'s settings on its category\'s page',
      ['#server-list', '#server-form', '#add-server', '#parallel-panel', '#downloads-panel', '#uploads-panel', '#schedule-panel',
        '#appearance-panel', '#updates-panel'].map(where),
      ['page-servers', 'page-servers', 'page-servers', 'page-transfers', 'page-transfers', 'page-transfers', 'page-transfers',
        'page-interface', 'page-updates']);
    $('#open-config').click();
    check('settings: Find above the categories, which scroll between it and Open grab.conf at the foot',
      [$('#find-setting').closest('.settings-nav') !== null, $('#find-setting').getAttribute('role'), $('#find-setting').getAttribute('aria-controls'),
        $('#settings-tabs').previousElementSibling.contains($('#find-setting')), $('#settings-tabs').nextElementSibling.contains($('#open-config')),
        getComputedStyle($('#settings-tabs')).overflowY, sent.map((m) => m.type)],
      [true, 'combobox', 'find-list', true, true, 'auto', ['openConfig']]);
    check('settings: Find reaches every setting listed, by its name, on a listed page', SETTINGS_FIND.map((s) =>
      [s.id, !!document.getElementById(s.id), !s.page || SETTINGS_PAGES.some((p) => p.id === s.page), findSettings(s.label).includes(s)]),
    SETTINGS_FIND.map((s) => [s.id, true, true, true]));

    // Opening: the gear and Ctrl+,; the focus on Find; the category kept while the window runs.
    sent.length = 0;
    $('#settings-btn').click();
    check('settings: the gear opens Settings on Servers, reads the servers again, the focus on Find',
      [settings.open, $('#settings-view').hidden, $('#search-view').hidden, document.body.classList.contains('in-settings'), page(), at(),
        sent.map((m) => m.type)], [true, false, true, true, 'servers|page-servers', 'find-setting', ['servers']]);
    $('#tab-servers').focus();
    check('settings: one Tab stop in the list, the category shown', stops(), ['servers']);
    const keyed = [];
    for (const k of ['ArrowDown', 'ArrowDown', 'ArrowDown', 'ArrowDown', 'ArrowUp', 'Home', 'End', 'ArrowDown']) {
      const prevented = press(k);
      keyed.push(`${k}:${prevented}:${page()}:${at()}`);
    }
    check('settings: ↑ ↓ in the list around the ends, Home and End; the page and the focus follow', keyed, [
      'ArrowDown:true:connection|page-connection:tab-connection', 'ArrowDown:true:transfers|page-transfers:tab-transfers',
      'ArrowDown:true:interface|page-interface:tab-interface', 'ArrowDown:true:language|page-language:tab-language',
      'ArrowUp:true:interface|page-interface:tab-interface', 'Home:true:servers|page-servers:tab-servers',
      'End:true:about|page-about:tab-about', 'ArrowDown:true:servers|page-servers:tab-servers']);
    check('settings: ... the shown one is the Tab stop; other keys and Alt+↓ are left alone', [stops(), press('a'), press('ArrowDown', { altKey: true }), page()],
      [['servers'], false, false, 'servers|page-servers']);
    $('#tab-transfers').click();
    check('settings: a click on a category shows it', [page(), at()], ['transfers|page-transfers', 'tab-transfers']);
    $('#verify-on').focus();
    const stepped = [];
    for (const [k, mods] of [['Tab', { ctrlKey: true }], ['Tab', { ctrlKey: true }], ['Tab', { ctrlKey: true }], ['Tab', { ctrlKey: true, shiftKey: true }],
      ['PageDown', { ctrlKey: true }], ['PageUp', { ctrlKey: true }], ['PageUp', { ctrlKey: true }], ['PageUp', { ctrlKey: true }]]) {
      stepped.push(`${press(k, mods)}:${chosen()}:${at()}`);
    }
    check('settings: Ctrl+Tab and Ctrl+PgDn the next category, Ctrl+Shift+Tab and Ctrl+PgUp the one before, around the ends', stepped,
      ['true:interface:tab-interface', 'true:language:tab-language', 'true:updates:tab-updates', 'true:language:tab-language',
        'true:updates:tab-updates', 'true:language:tab-language', 'true:interface:tab-interface', 'true:transfers:tab-transfers']);
    $('#verify-on').focus();
    $('#find-setting').value = 'abc';
    check('settings: Ctrl+F goes to Find, its words selected', [press('f', { ctrlKey: true }), at(), $('#find-setting').selectionStart,
      $('#find-setting').selectionEnd], [true, 'find-setting', 0, 3]);
    check('settings: Esc empties Find first, Settings stays open', [press('Escape'), $('#find-setting').value, settings.open, $('#find-pop').hidden],
      [true, '', true, true]);
    check('settings: ... then Esc closes Settings, the focus back in the search box', [press('Escape'), settings.open, $('#settings-view').hidden,
      $('#search-view').hidden, at()], [true, false, true, false, 'query']);
    sent.length = 0;
    check('settings: Ctrl+, opens it again on the category last shown', [press(',', { ctrlKey: true }), settings.open, page(), at(),
      sent.map((m) => m.type)], [true, true, 'transfers|page-transfers', 'find-setting', ['servers']]);
    check('settings: ... and closes it', [press(',', { ctrlKey: true }), settings.open], [true, false]);
    openSettings();
    check('settings: Alt+← goes back as ← Back does: Settings closes', [press('ArrowLeft', { altKey: true }), settings.open], [true, false]);
    openSettings();
    $('#settings-back').click();
    check('settings: ← Back closes it', settings.open, false);

    // The server form: Servers' sub-page, kept while another category shows; Esc, Alt+← and ← Back
    // cancel it first.
    openSettings();
    showSettingsPage('servers');
    $('#add-server').click();
    check('settings: Add server: the form as Servers\' sub-page, Add server gone meanwhile, the focus on Name',
      [$('#server-list').hidden, $('#server-form').hidden, $('#page-servers-title').innerText, $('#add-server').hidden, at()],
      [true, false, 'Servers › Add a server', true, 'f-name']);
    $('#f-name').value = 'kept-name';
    press('Tab', { ctrlKey: true });
    check('settings: another category leaves the form as it is', [page(), $('#page-servers').hidden, !!settings.form], ['connection|page-connection', true, true]);
    $('#tab-servers').click();
    check('settings: ... and coming back shows it unchanged', [page(), $('#server-form').hidden, $('#f-name').value, $('#page-servers-title').innerText],
      ['servers|page-servers', false, 'kept-name', 'Servers › Add a server']);
    $('#f-name').focus();
    check('settings: Esc in the form cancels it first, back to the servers', [press('Escape'), settings.open, settings.form, $('#server-list').hidden,
      $('#page-servers-title').innerText, $('#add-server').hidden, at()], [true, true, null, false, 'Servers', false, 'tab-servers']);
    $('#add-server').click();
    $('#f-secret').value = 'typed-secret';
    settings.busy = true; // a Save checking the host key
    sent.length = 0;
    showSettingsPage('updates');
    $('#update-auto').focus();
    check('settings: Esc with the form left on Servers and another category shown cancels the form first: the Save stopped, the secret cleared',
      [press('Escape'), settings.open, settings.form, sent.map((m) => m.type), $('#f-secret').value, page(), $('#server-list').hidden, at()],
      [true, true, null, ['serverCancel', 'serverFormClosed'], '', 'updates|page-updates', false, 'tab-updates']);
    settings.busy = false;
    sent.length = 0;
    check('settings: ... and Esc again closes Settings', [press('Escape'), settings.open], [true, false]);
    openSettings();
    openForm('Main');
    check('settings: Edit: "Servers › Edit Main"', $('#page-servers-title').innerText, 'Servers › Edit Main');
    check('settings: Alt+← cancels the form first', [press('ArrowLeft', { altKey: true }), settings.open, settings.form], [true, true, null]);
    $('#add-server').click();
    $('#settings-back').click();
    check('settings: ← Back too', [settings.open, settings.form, $('#server-list').hidden], [true, null, false]);
    closeSettings();

    // The links into Settings.
    const add = document.createElement('button');
    add.type = 'button';
    add.dataset.act = 'add-server';
    $('#empty').append(add);
    add.click();
    add.remove();
    check('settings: the empty Browse\'s Add server opens Servers with the form', [settings.open, page(), !!settings.form,
      $('#page-servers-title').innerText, at()], [true, 'servers|page-servers', true, 'Servers › Add a server', 'f-name']);
    closeSettings();
    showSettingsPage('updates');
    showImportBanner('Moved 2 servers from rclone.conf into grab.conf.');
    $('#import-banner [data-act="settings"]').click();
    check('settings: the import banner\'s Settings opens Servers', [settings.open, page(), at(), $('#import-banner').hidden],
      [true, 'servers|page-servers', 'tab-servers', true]);
    showSettingsPage('interface');
    showImportBanner('Moved 2 servers from rclone.conf into grab.conf.');
    $('#import-banner [data-act="settings"]').click();
    check('settings: ... from another category too, while Settings is open', [settings.open, page()], [true, 'servers|page-servers']);
    closeSettings();
    $('#limit-hint').click();
    check('settings: the schedule hint opens Transfers at the schedule, outlined, Add a time focused',
      [settings.open, page(), $('#schedule-panel').classList.contains('found'), at()], [true, 'transfers|page-transfers', true, 'schedule-add']);
    openForm(null);
    showSettingsPage('updates');
    $('#limit-hint').click();
    check('settings: ... a form left on Servers stays as it is', [page(), !!settings.form], ['transfers|page-transfers', true]);
    closeForm();

    // Find a setting.
    const type = (v) => {
      const f = $('#find-setting');
      f.focus();
      f.value = v;
      f.dispatchEvent(new Event('input', { bubbles: true }));
    };
    const lines = () => [...$('#find-list').querySelectorAll('.opt')].map((o) => o.textContent);
    type('dark');
    check('settings: Find lists what matches as you type, "Category › Setting", as a listbox',
      [lines(), $('#find-pop').hidden, $('#find-setting').getAttribute('aria-expanded'), $('#find-list').getAttribute('role'),
        [...$('#find-list').children].map((o) => o.getAttribute('role'))],
      [['Interface › Appearance'], false, 'true', 'listbox', ['option']]);
    type('check');
    check('settings: a word in two categories: the one with it in its name first, then those with it in their hints',
      lines(), ['Updates › Check for updates once a day', 'Transfers › Verify downloads and uploads', 'Updates › Privacy']);
    type('MD5');
    const md5 = lines();
    type('timeout');
    const timeout = lines();
    type('at once');
    check('settings: hints and keywords match too, in any case; every word typed has to', [md5, timeout, lines()],
      [['Transfers › Verify downloads and uploads'],
        ['Connection › Give up connecting after', 'Connection › Give up if nothing comes for', 'Connection › Try failed transfers again by themselves'],
        ['Transfers › Files at once', 'Transfers › Verify downloads and uploads', 'Interface › Appearance']]);
    type('xyzzy');
    check('settings: no match says so', [lines(), $('#find-none').textContent, $('#find-pop').hidden, $('#find-setting').getAttribute('aria-expanded')],
      [[], 'No setting matches “xyzzy”', false, 'false']);
    // More settings than FIND_MAX match: only the first 10 listed.
    const findWas = SETTINGS_FIND.length;
    for (let i = 0; i < 12; i++) SETTINGS_FIND.push({ page: 'transfers', id: `zq-${i}`, label: `Zq ${i}`, words: '' });
    findHay.clear();
    const many = findSettings('zq').length;
    type('zq');
    const manyRows = $('#find-list').querySelectorAll('.opt').length;
    SETTINGS_FIND.length = findWas;
    findHay.clear();
    check('settings: at most 10 matches', [FIND_MAX, many, manyRows], [10, 10, 10]);
    type('check');
    const sel = () => [settings.foundSel, $('#find-setting').getAttribute('aria-activedescendant'),
      [...$('#find-list').querySelectorAll('.opt.on')].map((o) => o.id), [...$('#find-list').querySelectorAll('[aria-selected="true"]')].length];
    const picks = [sel()];
    for (const k of ['ArrowDown', 'ArrowDown', 'ArrowDown', 'ArrowDown', 'ArrowUp']) {
      press(k);
      picks.push(sel());
    }
    check('settings: Find: none highlighted at first; ↓ ↑ highlight one around the ends, named by aria-activedescendant', picks,
      [[-1, null, [], 0], [0, 'find-opt-0', ['find-opt-0'], 1], [1, 'find-opt-1', ['find-opt-1'], 1], [2, 'find-opt-2', ['find-opt-2'], 1],
        [0, 'find-opt-0', ['find-opt-0'], 1], [2, 'find-opt-2', ['find-opt-2'], 1]]);
    $('#find-opt-0').dispatchEvent(new PointerEvent('pointermove', { bubbles: true }));
    const overFirst = sel();
    $('#find-list').dispatchEvent(new PointerEvent('pointerleave'));
    check('settings: Find: the highlight follows the pointer, none once it leaves: one match shaded at most', [overFirst, sel()],
      [[0, 'find-opt-0', ['find-opt-0'], 1], [-1, null, [], 0]]);
    press('ArrowDown');
    press('ArrowDown');
    check('settings: Find: Enter opens the highlighted one\'s page, outlines it, focuses its control, empties the box',
      [press('Enter'), page(), $('#downloads-panel').classList.contains('found'), at(), $('#find-setting').value, $('#find-pop').hidden],
      [true, 'transfers|page-transfers', true, 'verify-on', '', true]);
    type('dark');
    check('settings: Find: Enter with none highlighted opens the first; one setting outlined at a time',
      [press('Enter'), page(), $('#appearance-panel').classList.contains('found'), document.querySelectorAll('#settings-view .found').length,
        $('#appearance-panel').contains(document.activeElement) && document.activeElement.getAttribute('aria-checked')],
      [true, 'interface|page-interface', true, 1, 'true']);
    type('replace');
    const down = new MouseEvent('mousedown', { bubbles: true, cancelable: true });
    $('#find-opt-0').dispatchEvent(down);
    const kept = at();
    $('#find-opt-0').click();
    check('settings: Find: a click opens a match; pressing it leaves the focus in the box', [down.defaultPrevented, kept, page(), at()],
      [true, 'find-setting', 'transfers|page-transfers', 'up-existing-set']);
    type('dark');
    $('#tab-servers').focus();
    const blurred = [$('#find-pop').hidden, $('#find-setting').value];
    $('#find-setting').focus();
    check('settings: Find: its matches go with the focus and come back with it', [blurred, $('#find-pop').hidden, lines()],
      [[true, 'dark'], false, ['Interface › Appearance']]);
    type('servers');
    press('Enter');
    check('settings: Find: Servers opens the list of servers', [page(), $('#server-list').classList.contains('found')], ['servers|page-servers', true]);
    clearFind();

    // Each moved control: its message as before, and "Saved" only with the backend's answer.
    settings.asked.clear();
    quietStatus();
    showSettingsPage('transfers');
    sent.length = 0;
    const verifyWas = $('#verify-on').checked;
    $('#verify-on').click();
    const verifyAsked = [sent.map((m) => JSON.stringify(m)), status()];
    onSwitchAnswer({ type: 'verify', on: !verifyWas });
    check('settings: Verify sends setVerify; "✓ Saved" only with the backend\'s answer, in the good colour',
      [verifyAsked, status(), styleOf('#settings-status .good', 'color') === token('ok')],
      [[[JSON.stringify({ type: 'setVerify', on: !verifyWas })], ''], '✓ Saved', true]);
    quietStatus();
    $('#verify-on').click();
    onSwitchAnswer({ type: 'verify', on: !verifyWas, error: 'C:\\x\\gui.json: Access is denied.' });
    check('settings: an answer with an error says Not saved and why; the switch shows what grab holds',
      [status(), styleOf('#settings-status .bad', 'color') === token('danger'), $('#verify-on').checked],
      ['Not saved: C:\\x\\gui.json: Access is denied.', true, !verifyWas]);
    quietStatus();
    onSwitchAnswer({ type: 'verify', on: verifyWas });
    check('settings: an answer to nothing asked here shows its value and says nothing', [$('#verify-on').checked, status()], [verifyWas, '']);
    showSettingsPage('updates');
    sent.length = 0;
    $('#update-auto').click();
    const updateAsked = [sent.map((m) => m.type), status()];
    onSwitchAnswer({ type: 'updateCheck', on: $('#update-auto').checked });
    check('settings: Check for updates sends setUpdateCheck; its answer says Saved', [updateAsked, status()], [[['setUpdateCheck'], ''], '✓ Saved']);
    quietStatus();
    showSettingsPage('interface');
    sent.length = 0;
    const themeWas = state.theme;
    const otherTheme = themeWas === 'dark' ? 'light' : 'dark';
    $(`#theme-set [data-mode="${otherTheme}"]`).click();
    const themeAsked = [sent.map((m) => m.type), status()];
    setTheme(otherTheme, false);
    onSettingAnswer('theme', { type: 'theme', mode: otherTheme });
    check('settings: Appearance sends setTheme; its answer says Saved', [themeAsked, status()], [[['setTheme'], ''], '✓ Saved']);
    setTheme(themeWas, false);
    quietStatus();
    showSettingsPage('transfers');
    sent.length = 0;
    $('#up-existing-set').value = 'skip';
    $('#up-existing-set').dispatchEvent(new Event('change', { bubbles: true }));
    const upAsked = [sent.map((m) => JSON.stringify(m)), status()];
    setUploadExisting('skip', false);
    onSettingAnswer('uploadExisting', { type: 'uploadExisting', choice: 'skip' });
    check('settings: When a file is already on the server sends setUploadExisting; its answer says Saved', [upAsked, status()],
      [[[JSON.stringify({ type: 'setUploadExisting', choice: 'skip' })], ''], '✓ Saved']);
    setUploadExisting('ask', false);
    quietStatus();
    const rulesWas = state.schedule;
    state.schedule = [];
    renderSchedule();
    sent.length = 0;
    $('#schedule-add').click();
    const scheduleAsked = [sent.map((m) => m.type), status()];
    onScheduleSaved({ type: 'schedule', rules: [{ days: [...DAYS], from: '18:00', to: '00:00', mibps: 5 }] });
    const scheduleSaid = status();
    quietStatus();
    sendSchedule();
    onScheduleSaved({ type: 'schedule', rules: [] });
    check('settings: the schedule sends setSchedule; its answer says Saved, and the rules show as the backend keeps them',
      [scheduleAsked, scheduleSaid, status(), state.schedule.length, $('#schedule-rules').children.length],
      [[['setSchedule'], ''], '✓ Saved', '✓ Saved', 0, 0]);
    state.schedule = rulesWas;
    renderSchedule();
    quietStatus();
    const parallelWas = state.parallel;
    state.parallel = 4;
    renderParallel();
    sent.length = 0;
    $('#set-parallel-up').click();
    const parallelAsked = [state.parallel, $('#set-parallel').textContent, $('#parallel').textContent, sent.map((m) => JSON.stringify(m)), status()];
    onParallelAnswer({ type: 'parallel', value: 5 });
    check('settings: Files at once: + sends setParallel, At once in Downloads shows it too; Saved with the answer', [parallelAsked, status()],
      [[5, '5', '5', [JSON.stringify({ type: 'setParallel', value: 5 })], ''], '✓ Saved']);
    quietStatus();
    $('#parallel-down').click();
    onParallelAnswer({ type: 'parallel', value: 4 });
    check('settings: ... a change of At once in Downloads shows in Files at once, with no Saved (not asked here)',
      [$('#set-parallel').textContent, status()], ['4', '']);
    state.parallel = 1;
    renderParallel();
    const atOne = [$('#set-parallel-down').disabled, $('#parallel-down').disabled, $('#set-parallel-up').disabled];
    state.parallel = 8;
    renderParallel();
    check('settings: ... − greyed at 1 and + at 8, in both', [atOne, $('#set-parallel-up').disabled, $('#parallel-up').disabled],
      [[true, true, false], true, true]);
    state.parallel = parallelWas;
    renderParallel();
    // Saved goes after SAVED_MS, the outline after FOUND_MS.
    quietStatus();
    revealSetting('downloads-panel');
    $('#verify-on').click();
    onSwitchAnswer({ type: 'verify', on: $('#verify-on').checked });
    const shownNow = [status(), $('#downloads-panel').classList.contains('found')];
    await new Promise((r) => setTimeout(r, Math.max(SAVED_MS, FOUND_MS) + 200));
    check('settings: "Saved" goes after a moment, and the outline', [shownNow, status(), document.querySelectorAll('#settings-view .found').length],
      [['✓ Saved', true], '', 0]);
    closeSettings();
    askSaved('verify');
    onSwitchAnswer({ type: 'verify', on: $('#verify-on').checked });
    check('settings: an answer while Settings is closed says nothing there', [settings.saved, settings.asked.size], [null, 0]);

    // The least window, 760 × 600 DIP (about 744 × 560 inside its frame): every page fits its width
    // (and scrolls down); the list keeps its 176 px; the split with Downloads stretches .settings-body.
    const queueWas = state.queue;
    state.queue = [file(901, { status: 'queued', position: 1 })];
    renderQueue();
    openSettings();
    const bodyWas = [document.body.style.width, document.body.style.height];
    document.body.style.width = '744px';
    document.body.style.height = '560px';
    // The longest lines these rows show: they wrap rather than widen the page.
    $('#schedule-now').textContent = '↓ No scheduled limit now; next: Mon 18:00 at 5 MiB/s · ↑ No scheduled limit now; next: Mon 18:00 at 2 MiB/s';
    $('#update-result').textContent = 'Couldn’t check: GitHub answered 503 Service Unavailable';
    const scheduleWas = state.schedule;
    state.schedule = [{ days: ['mon', 'tue', 'wed', 'thu', 'fri', 'sat', 'sun'], from: '09:00', to: '00:00', mibps: 3, upMiBps: 1 }];
    renderSchedule();
    const fits = [];
    for (const p of [...SETTINGS_PAGES.map((x) => x.id), 'form']) {
      if (p === 'form') openForm('Main'); else showSettingsPage(p);
      const el = $(`#page-${p === 'form' ? 'servers' : p}`);
      const right = el.getBoundingClientRect().right;
      fits.push([p, el.scrollWidth <= el.clientWidth,
        [...el.querySelectorAll('.setting, .server, .page-head, .server-form, .rule')].every((x) => x.hidden || x.getBoundingClientRect().right <= right + 0.5),
        getComputedStyle(el).overflowY]);
    }
    closeForm();
    check('settings: at the least window (744 × 560 inside) every page and the form fit their width, scrolling down on their own', fits,
      [...SETTINGS_PAGES.map((x) => x.id), 'form'].map((p) => [p, true, true, 'auto']));
    showSettingsPage('transfers');
    const middle = (el) => { const r = el.getBoundingClientRect(); return r.top + r.height / 2; };
    check('settings: ... a time\'s row wraps with each arrow beside its box', [...$('#schedule-rules .rule').querySelectorAll('.rule-dir')].map((d) => {
      const box = d.parentElement.querySelector('input.num');
      return [d.textContent, !!box, !!box && Math.abs(middle(d) - middle(box)) < 2];
    }), [['↓', true, true], ['↑', true, true]]);
    state.schedule = scheduleWas;
    renderSchedule();
    applySplit();
    showSettingsPage('transfers');
    const sbody = $('#settings-view .settings-body');
    const navBox = $('.settings-nav').getBoundingClientRect();
    const pageBox = $('#page-transfers').getBoundingClientRect();
    const bodyBox = sbody.getBoundingClientRect();
    check('settings: ... the list (176 px) and the page (about 520) side by side, the page scrolling inside the body; the split stretches ' +
      '.settings-body, Downloads below it',
      [navBox.width, pageBox.width >= 500, navBox.right <= pageBox.left, Math.abs(navBox.top - pageBox.top) < 1, pageBox.bottom <= bodyBox.bottom + 1,
        $('#page-transfers').scrollHeight > $('#page-transfers').clientHeight,
        Math.abs(fixedHeight($('#settings-view'), sbody) - $('.settings-head').getBoundingClientRect().height) < 1,
        bodyBox.height >= LIST_MIN - 1, $('#settings-view').getBoundingClientRect().bottom <= $('#downloads').getBoundingClientRect().top + 1],
      [176, true, true, true, true, true, true, true, true]);
    document.body.style.width = bodyWas[0];
    document.body.style.height = bodyWas[1];
    renderScheduleNow();
    $('#update-result').textContent = '';
    state.queue = queueWas;
    renderQueue();
    applySplit();

    // Light and dark: the new parts take the theme's tokens (app.css redefines them for dark), and
    // only one category is shaded at a time.
    showSettingsPage('transfers');
    type('check');
    press('ArrowDown');
    revealSetting('parallel-panel');
    type('check');
    press('ArrowDown');
    const tab = $('#tab-transfers');
    check('settings: light and dark: the new parts take the theme\'s colours',
      [getComputedStyle(tab).backgroundColor === token('sel', 'backgroundColor'), getComputedStyle(tab, '::before').backgroundColor === token('accent', 'backgroundColor'),
        getComputedStyle($('#find-pop')).backgroundColor === token('panel', 'backgroundColor'),
        styleOf('#find-list .opt.on', 'backgroundColor') === token('sel', 'backgroundColor'),
        styleOf('#find-list .f-where', 'color') === token('muted'), getComputedStyle($('#parallel-panel')).outlineColor === token('accent'),
        getComputedStyle($('#parallel-panel')).backgroundColor === token('panel', 'backgroundColor')],
      [true, true, true, true, true, true, true]);
    // The outline inside the setting: the page clips what's drawn outside its own box.
    const ol = getComputedStyle($('#parallel-panel'));
    check('settings: the outline drawn inside the setting', [parseFloat(ol.outlineWidth), parseFloat(ol.outlineOffset) + parseFloat(ol.outlineWidth) <= 0],
      [2, true]);
    clearFind();
    // Only the chosen category is shaded, wherever the pointer is: hovering shades nothing in this
    // list (the user's choice, 2026-12-01), over another category, the chosen one or a gap.
    const shades = () => tabs().map((t) => {
      const bg = getComputedStyle(t).backgroundColor;
      return bg === token('sel', 'backgroundColor') ? 'sel' : bg === token('hover', 'backgroundColor') ? 'hover' : '';
    });
    const onlyChosen = ['', '', 'sel', '', '', '', '', ''];
    const before = shades();
    $('#tab-interface').dispatchEvent(new PointerEvent('pointerover', { bubbles: true }));
    $('#tab-interface').dispatchEvent(new PointerEvent('pointermove', { bubbles: true }));
    const over = [shades(), getComputedStyle(tab, '::before').backgroundColor === token('accent', 'backgroundColor'), page(),
      $('#tab-interface').classList.length, $('#settings-tabs').className];
    $('#tab-transfers').dispatchEvent(new PointerEvent('pointermove', { bubbles: true }));
    const overChosen = shades();
    $('#settings-tabs').dispatchEvent(new PointerEvent('pointermove', { bubbles: true })); // a gap between two
    const overGap = shades();
    $('#settings-tabs').dispatchEvent(new PointerEvent('pointerleave'));
    check('settings: only the chosen category shaded, the pointer over another, the chosen one, a gap or gone; the page stays',
      [before, over, overChosen, overGap, shades()],
      [onlyChosen, [onlyChosen, true, 'transfers|page-transfers', 0, 'settings-tabs'], onlyChosen, onlyChosen, onlyChosen]);
    // The keys move the choice: the shade goes with it, the pointer resting on another category.
    $('#tab-updates').dispatchEvent(new PointerEvent('pointermove', { bubbles: true }));
    tab.focus();
    press('ArrowDown');
    const keyedShade = [page(), shades()];
    $('#tab-servers').dispatchEvent(new PointerEvent('pointermove', { bubbles: true }));
    press('Tab', { ctrlKey: true });
    check('settings: a key moves the shade with the choice, the pointer elsewhere (↓, Ctrl+Tab)', [keyedShade, [page(), shades()]],
      [['interface|page-interface', ['', '', '', 'sel', '', '', '', '']], ['language|page-language', ['', '', '', '', 'sel', '', '', '']]]);
    $('#settings-tabs').dispatchEvent(new PointerEvent('pointerleave'));
    closeSettings();
    clearTimeout(settings.foundTimer);
    for (const x of document.querySelectorAll('#settings-view .found')) x.classList.remove('found');
    showSettingsPage('servers');
    settings.servers = serversWas;
    settings.asked.clear();
    renderServers();
    renderLimitHint();
    sent.length = 0;
  }

  // ---- Settings → Connection (SETTINGS.md 3.3, 3.4, chunk 2a) -----------------------------------
  // [grab]'s connect_timeout, io_timeout and retries as numbers saved on Enter or leaving the box
  // (the pending look, why, Esc, the backend's answer before "Saved", Default), the waits between
  // tries, auto-retry's switch and numbers, the read-only SSH lists, Test's agreed methods, the
  // server form's Connection group, the queue rows waiting to be tried again, and Find.
  {
    settings.asked.clear();
    const serversWas = settings.servers;
    const connWas = JSON.parse(JSON.stringify({ values: conn.values, builtin: conn.builtin, autoRetry: conn.autoRetry, ssh: conn.ssh }));
    const status = () => $('#settings-status').textContent;
    const quiet = () => { clearTimeout(settings.savedTimer); settings.saved = null; renderStatus(); };
    const press = (k, mods = {}, target = document.activeElement || document.body) => {
      const ev = new KeyboardEvent('keydown', { key: k, bubbles: true, cancelable: true, ...mods });
      target.dispatchEvent(ev);
      return ev.defaultPrevented;
    };
    const typeIn = (sel, text) => {
      const box = $(sel);
      box.focus();
      box.value = text;
      box.dispatchEvent(new Event('input', { bubbles: true }));
    };
    const ssh = { kex: ['mlkem768x25519-sha256', 'curve25519-sha256'], ciphers: ['chacha20-poly1305@openssh.com', 'aes256-ctr'],
      macs: ['hmac-sha2-256'], hostKeys: ['ssh-ed25519', 'rsa-sha2-512'] };
    onInit({ type: 'init', version: '0.0.0', remotes: state.remotes, remote: state.remote, destinations: {}, theme: state.theme, ssh,
      connection: { connectTimeout: null, ioTimeout: 45, retries: null,
        builtin: { connectTimeout: 30, ioTimeout: 30, retries: 6, maxRetries: 30, proxyConnect: 120 },
        autoRetry: { on: false, times: 3, minutes: 5 } } });
    openSettings(false, 'connection');
    const tabs = [...$('#settings-tabs').querySelectorAll('[role=tab]')].map((t) => t.dataset.page);
    check('connection: a category of its own, after Servers, its page a tab panel named Connection',
      [tabs.slice(0, 3), $('#page-connection').hidden, $('#page-connection').getAttribute('role'), $('#page-connection-title').textContent,
        ['#connect-panel', '#io-panel', '#retries-panel', '#auto-retry-panel', '#security-panel'].map((s) => $(s).closest('.settings-page').id)],
      [['servers', 'connection', 'transfers'], false, 'tabpanel', 'Connection',
        ['page-connection', 'page-connection', 'page-connection', 'page-connection', 'page-connection']]);
    const defaults = () => [...$('#page-connection').querySelectorAll('.num-default')].map((b) => [b.dataset.key, b.hidden]);
    check('connection: [grab]\'s values in their boxes, the default as the placeholder of one not set; Default only beside one set',
      [$('#conn-connect').value, $('#conn-connect').placeholder, $('#conn-io').value, $('#conn-retries').value, $('#conn-retries').placeholder,
        defaults(), $('#conn-connect-default').textContent, $('#conn-retries-default').textContent],
      ['', '30', '45', '', '6', [['connectTimeout', true], ['ioTimeout', false], ['retries', true]], 'Default: 30 s.', 'Default: 6 tries.']);
    check('connection: the waits between tries, as transfer::backoff has them, for the tries set',
      [$('#conn-waits').textContent, waitsText(0), waitsText(1), waitsText(2), waitsText(30)],
      ['Waits 2, 4, 8, 16, 30 and 30 s between tries (about 1.5 min in all); any progress starts the count again.',
        'A download or upload fails at the first error.', 'Waits 2 s before the one try again (2 s in all); any progress starts the count again.',
        'Waits 2 and 4 s between tries (about 6 s in all); any progress starts the count again.',
        'Waits 2, 4, 8, 16, then 30 s between tries (about 13.5 min in all); any progress starts the count again.']);

    // A number: typing only edits (pending), Enter saves; "Saved" only with the backend's answer.
    quiet();
    sent.length = 0;
    typeIn('#conn-io', '60');
    const typed = [$('#conn-io-set').classList.contains('pending'), sent.length];
    const enter = press('Enter');
    const asked = sent.map((m) => JSON.stringify(m));
    const before = status();
    onSetting({ type: 'setting', key: 'ioTimeout', value: 60, token: conn.token });
    check('connection: typing edits only, with the pending look; Enter sends setSetting; "✓ Saved" only with the answer',
      [typed, enter, asked, before, status(), $('#conn-io-set').classList.contains('pending'), $('#conn-io').value, conn.values.ioTimeout],
      [[true, 0], true, [JSON.stringify({ type: 'setSetting', key: 'ioTimeout', value: 60, token: conn.token })], '', '✓ Saved', false, '60', 60]);
    quiet();
    typeIn('#conn-retries', '3');
    check('connection: the waits follow the tries typed', $('#conn-waits').textContent,
      'Waits 2, 4 and 8 s between tries (about 14 s in all); any progress starts the count again.');
    sent.length = 0;
    $('#conn-retries').blur();
    check('connection: leaving the box saves too', sent.map((m) => [m.type, m.key, m.value]), [['setSetting', 'retries', 3]]);
    onSetting({ type: 'setting', key: 'retries', value: null, token: conn.token, error: '[grab] retries: the file is locked' });
    check('connection: a refusal says Not saved and why; the box shows what grab holds', [status(), $('#conn-retries').value, $('#conn-waits').textContent.slice(0, 22)],
      ['Not saved: [grab] retries: the file is locked', '', 'Waits 2, 4, 8, 16, 30 ']);
    quiet();

    // A value it can't take: why, and nothing sent; Esc puts the saved one back and stays in Settings.
    sent.length = 0;
    typeIn('#conn-io', '0');
    press('Enter');
    check('connection: a value out of range says why under the box, and sends nothing',
      [$('#conn-io-why').hidden, $('#conn-io-why').textContent, sent.length, $('#conn-io').value],
      [false, 'Type a whole number of seconds from 1 to 86400 (24 hours).', 0, '60']);
    typeIn('#conn-connect', 'abc');
    await new Promise((r) => setTimeout(r, LIMIT_NOTE_MS + 100));
    const shownWhy = [$('#conn-connect-why').hidden, $('#conn-connect').getAttribute('aria-invalid')];
    const escaped = press('Escape');
    check('connection: while typing, why comes after a moment; Esc puts the saved value back and leaves Settings open',
      [shownWhy, escaped, $('#conn-connect').value, $('#conn-connect-why').hidden, settings.open, sent.length],
      [[false, 'true'], true, '', true, true, 0]);
    $('#conn-connect').blur();
    // Default: the line removed (null).
    sent.length = 0;
    $('#io-panel .num-default').click();
    onSetting({ type: 'setting', key: 'ioTimeout', value: null, token: conn.token });
    check('connection: Default sends null; the box is blank with the default, Default gone',
      [sent.map((m) => [m.type, m.key, m.value]), $('#conn-io').value, $('#conn-io').placeholder, $('#io-panel .num-default').hidden, status()],
      [[['setSetting', 'ioTimeout', null]], '', '30', true, '✓ Saved']);
    quiet();

    // Auto-retry: off by default; the switch and its numbers go together to gui.json.
    sent.length = 0;
    const offAtFirst = [$('#retry-on').checked, $('#auto-retry-panel').classList.contains('off'), $('#retry-times').value, $('#retry-minutes').value];
    $('#retry-on').click();
    const switched = sent.map((m) => JSON.stringify(m));
    onSetting({ type: 'setting', key: 'autoRetry', value: { on: true, times: 3, minutes: 5 }, token: conn.token });
    sent.length = 0;
    typeIn('#retry-minutes', '1');
    press('Enter');
    const minutes = sent.map((m) => JSON.stringify(m.value));
    typeIn('#retry-times', '0');
    press('Enter');
    const timesWhy = [$('#retry-why').hidden, $('#retry-why').textContent, sent.length];
    press('Escape');
    check('connection: auto-retry off at first; the switch sends autoRetry with its numbers; a number too; 0 times says why',
      [offAtFirst, switched, $('#retry-on').checked, minutes, timesWhy, $('#retry-times').value],
      [[false, true, '3', '5'], [JSON.stringify({ type: 'setSetting', key: 'autoRetry', value: { on: true, times: 3, minutes: 5 }, token: conn.token - 1 })],
        true, [JSON.stringify({ on: true, times: 3, minutes: 1 })], [false, 'Type how many times, from 1 to 10.', 1], '3']);
    $('#retry-times').blur();
    quiet();

    // Security (SSH): read only, from init's lists.
    check('connection: the SSH lists as grab offers them, nothing to change',
      [[...$('#ssh-list').querySelectorAll('dt')].map((d) => d.textContent), $('#ssh-list dd').textContent,
        $('#ssh-list').querySelectorAll('dd')[3].textContent, $('#security-panel').querySelectorAll('input, select, button').length],
      [['Key exchange', 'Ciphers', 'Integrity (MAC)', 'Host keys'], 'mlkem768x25519-sha256, curve25519-sha256',
        'the types you trusted with Trust, of: ssh-ed25519, rsa-sha2-512', 0]);
    // Test: what the server agreed to; no MAC beside a cipher with its own.
    const ok = { ok: true, grabOk: true, grabSearch: 'with find (GNU find)', checksums: 'checksums: md5sum', through: '',
      agreed: { kex: 'curve25519-sha256', hostKey: 'ssh-ed25519', cipher: 'chacha20-poly1305@openssh.com', mac: '' } };
    const line = (t) => { const d = document.createElement('div'); d.innerHTML = testLine(t); return d.textContent; };
    check('connection: Test says what the server agreed to', [line(ok),
      line({ ...ok, agreed: { kex: 'ecdh-sha2-nistp256', hostKey: 'rsa-sha2-512', cipher: 'aes256-ctr', mac: 'hmac-sha2-256-etm@openssh.com' } })
        .endsWith('agreed: ecdh-sha2-nistp256 · rsa-sha2-512 · aes256-ctr · hmac-sha2-256-etm@openssh.com'),
      line({ ...ok, agreed: undefined }).includes('agreed')],
    ['✓ Connection OK · home folder listed · searches with find (GNU find) · checksums: md5sum · agreed: curve25519-sha256 · ssh-ed25519 · ' +
      'chacha20-poly1305@openssh.com', true, false]);
    // Let in without its password being asked for; a search folder listed where the home folder can't be (3b).
    const bare = { ...ok, agreed: undefined, checksums: '', grabSearch: '' };
    check('test: says a login without a password, and which folder was listed in place of the home one',
      [line({ ...bare, withoutPassword: true }), line({ ...bare, listed: '/srv/<b>' }), line({ ...bare, withoutPassword: true, loginOnly: true })],
      ['✓ Connection OK · logged in without a password (the server asks for none) · home folder listed',
        '✓ Connection OK · /srv/<b> listed',
        '✓ Connection OK · logged in without a password (the server asks for none) (used only as a jump host)']);

    // The server form's Connection group: its own values, blank as in Connection.
    settings.servers = [{ name: 'Main', isDefault: true, roots: [], depth: 4, maxConnections: null, autoConnections: 2, error: '',
      host: 'main.example', user: 'u', port: 22, auth: 'agent', keyFile: '', search: 'probe', pinned: true, guard: '',
      connectionKeys: 'bind 10.0.0.2, io_timeout 1m', bind: '10.0.0.2', connectTimeout: null, ioTimeout: 60,
      secretSaved: null, route: '', routeFrom: '', proxyOffer: { kind: 'none', host: '', port: 0, user: '', said: '', from: '', passwordSaved: false },
      proxyWhy: '' }];
    conn.values.connectTimeout = 20;
    openForm('Main');
    const shownForm = [$('#f-bind').value, $('#f-connect-timeout').value, $('#f-connect-timeout').placeholder, $('#f-io-timeout').value,
      $('#f-connect-hint').textContent, $('#conn-group-title').closest('form').id];
    $('#f-connect-timeout').value = '15';
    $('#f-io-timeout').value = '';
    $('#f-bind').value = ' 10.0.0.3 ';
    sent.length = 0;
    saveForm();
    const saved = sent.find((m) => m.type === 'serverSave');
    check('connection: the form shows the server\'s own bind and times, blank as in Connection; Save sends them, blank as null',
      [shownForm, saved && [saved.bind, saved.connectTimeout, saved.ioTimeout]],
      [['10.0.0.2', '', '20', '60', 'seconds; blank: as in Connection (20 s, 120 s through a proxy); 0: no limit', 'server-form'],
        ['10.0.0.3', 15, null]]);
    onServerError({ type: 'serverError', form: settings.form.id, field: 'ioTimeout', message: 'a whole number of seconds from 1 to 86400 (24 hours), or blank' });
    check('connection: a refused time is said under its field, which takes the focus',
      [document.querySelector('.field-error[data-for="ioTimeout"]').textContent, document.activeElement.id],
      ['a whole number of seconds from 1 to 86400 (24 hours), or blank', 'f-io-timeout']);
    $('#f-io-timeout').value = 'soon';
    sent.length = 0;
    saveForm();
    check('connection: what isn\'t a number goes as -1, for the backend\'s words', sent.find((m) => m.type === 'serverSave').ioTimeout, -1);
    clearFieldErrors();
    closeForm();
    settings.busy = false;
    setStatus('');

    // Find: the timeouts, tries and SSH by the words people use.
    const found = (text) => findSettings(text).map((s) => s.id);
    check('connection: Find reaches the timeouts, the tries, auto-retry and the SSH line',
      [found('timeout').slice(0, 2), found('no data received')[0], found('reconnect')[0], found('ssl')[0], found('retry later')[0]],
      [['connect-panel', 'io-panel'], 'io-panel', 'retries-panel', 'security-panel', 'auto-retry-panel']);
    closeSettings();

    // The queue: a row failed by its connection, waiting to be tried again by itself.
    const qWas = state.queue;
    state.queue = [file(71, { status: 'failed', error: 'can\'t reach main.example:22: timed out', retry: { minutes: 4, next: 2, of: 3 } }),
      file(72, { status: 'failed', error: 'Main refused the login' })];
    renderQueue();
    const waitingRow = dl.byId.get(71);
    check('connection: a row waiting for its next try says so above its error, with Retry now and Stop; one that isn\'t, Retry and Cancel',
      [dlMessages(waitingRow), msgView(waitingRow, { what: 'retry' }).msg, dlSlots(waitingRow).map((s) => s && s[1]),
        dlSlots(dl.byId.get(72)).map((s) => s && s[1])],
      [['retry', 'error'], 'Failed · trying again in 4 min (2 of 3)', ['Retry now', 'Stop'], ['Retry', 'Cancel']]);
    sent.length = 0;
    dlAct({ kind: 'dl', id: 71, key: 'd71' }, 'stopretry');
    dlAct({ kind: 'dl', id: 71, key: 'd71' }, 'retry');
    check('connection: Stop sends stopRetry, Retry now retryItem', sent.map((m) => [m.type, m.id]), [['stopRetry', 71], ['retryItem', 71]]);
    state.queue = qWas;
    renderQueue();

    conn.values = connWas.values;
    conn.builtin = connWas.builtin;
    conn.autoRetry = connWas.autoRetry;
    conn.ssh = connWas.ssh;
    renderConnection();
    settings.servers = serversWas;
    settings.asked.clear();
    renderServers();
    showSettingsPage('servers');
    sent.length = 0;
  }

  // ---- Settings → Transfers: names Windows can't use, disk space (SETTINGS.md 3.5, chunk 2b) -------
  // [grab] name_replace as one character saved on Enter or leaving the box (the pending look, what
  // a:b becomes, the reasons a character is refused, Esc, the backend's answer before "Saved",
  // Default, a hand edit), the look-alikes, costs and disk space texts, Find; and Connection's
  // units following their numbers ("1 minute apart").
  {
    settings.asked.clear();
    const connWas = JSON.parse(JSON.stringify({ values: conn.values, builtin: conn.builtin, autoRetry: conn.autoRetry }));
    const status = () => $('#settings-status').textContent;
    const quiet = () => { clearTimeout(settings.savedTimer); settings.saved = null; renderStatus(); };
    const press = (k, mods = {}, target = document.activeElement || document.body) => {
      const ev = new KeyboardEvent('keydown', { key: k, bubbles: true, cancelable: true, ...mods });
      target.dispatchEvent(ev);
      return ev.defaultPrevented;
    };
    const typeIn = (sel, text) => {
      const box = $(sel);
      box.focus();
      box.value = text;
      box.dispatchEvent(new Event('input', { bubbles: true }));
    };
    const flat = (sel) => $(sel).textContent.replace(/\s+/g, ' ');
    onInit({ type: 'init', version: '0.0.0', remotes: state.remotes, remote: state.remote, destinations: {}, theme: state.theme,
      connection: { connectTimeout: null, ioTimeout: null, retries: null, nameReplace: null,
        builtin: { connectTimeout: 30, ioTimeout: 30, retries: 6, maxRetries: 30, proxyConnect: 120 },
        autoRetry: { on: false, times: 3, minutes: 5 } } });
    openSettings(false, 'transfers');
    check('transfers: Sleep and When the queue ends after Checksums; Names and Disk space after Uploads; Save-to rules after them, before the schedule',
      [[...$('#page-transfers').querySelectorAll(':scope > section.setting')].map((s) => s.id), $('#page-transfers').hidden],
      [['parallel-panel', 'downloads-panel', 'keep-awake-panel', 'queue-end-panel', 'uploads-panel', 'names-panel', 'space-panel', 'saveto-panel', 'schedule-panel'], false]);
    check('transfers: grab\'s look-alikes by default: the box blank, no Default, a:b as a：b; the mapping explained with examples',
      [$('#name-replace').value, $('#name-replace-default').hidden, $('#name-replace-example').textContent,
        ['a:b is saved as a：b', 'what? as what？', 'a symbol such as ␉', 'ends in ． or ␠', 'CON becomes CON_'].map((w) => flat('#names-mapping').includes(w))],
      ['', true, 'a:b → a：b (the look-alikes)', [true, true, true, true, true]]);
    check('transfers: what a replacement costs, said plainly',
      ['download again', 'doesn\'t look for a file under the other names', 'keeps the names it started with', 'starts over',
        'a:b and a?b are both a_b', 'saved as a_b (2)', 'among downloads in this window\'s list that haven\'t finished', 'asks first']
        .map((w) => flat('#name-replace-costs').includes(w)),
      [true, true, true, true, true, true, true, false]);
    check('transfers: disk space explained, with nothing to set',
      [['full size at the start', 'sparse file', 'room for it', 'nothing to preallocate'].map((w) => flat('#space-panel').includes(w)),
        $('#space-panel').querySelectorAll('input, select, button').length],
      [[true, true, true, true], 0]);

    // A character: typing only edits (pending, the example), Enter saves; "Saved" only with the answer.
    quiet();
    sent.length = 0;
    typeIn('#name-replace', '_');
    const typed = [$('#name-replace-set').classList.contains('pending'), sent.length, $('#name-replace-example').textContent];
    const enter = press('Enter');
    const asked = sent.map((m) => JSON.stringify(m));
    const before = status();
    onSetting({ type: 'setting', key: 'nameReplace', value: '_', token: conn.token });
    check('transfers: typing edits only, pending, with what a:b becomes; Enter sends setSetting; "✓ Saved" only with the answer',
      [typed, enter, asked, before, status(), $('#name-replace-set').classList.contains('pending'), $('#name-replace').value,
        $('#name-replace-default').hidden, replaceChar.replace],
      [[true, 0, 'a:b → a_b'], true, [JSON.stringify({ type: 'setSetting', key: 'nameReplace', value: '_', token: conn.token })], '',
        '✓ Saved', false, '_', false, '_']);
    quiet();
    // A space is a character too (one that would end a name becomes ␠); leaving the box saves.
    sent.length = 0;
    typeIn('#name-replace', ' ');
    const spaced = $('#name-replace-example').textContent;
    $('#name-replace').blur();
    check('transfers: a space is allowed; leaving the box saves it', [sent.map((m) => [m.type, m.key, m.value]), spaced],
      [[['setSetting', 'nameReplace', ' ']], 'a:b → a b']);
    onSetting({ type: 'setting', key: 'nameReplace', value: '_', token: conn.token, error: '[grab] name_replace: the file is locked' });
    check('transfers: a refusal says Not saved and why; the box shows what grab holds', [status(), $('#name-replace').value],
      ['Not saved: [grab] name_replace: the file is locked', '_']);
    quiet();

    // Characters it can't take: why under the box, nothing sent; the held one stays.
    const refused = [];
    for (const c of ['?', ':', '/', '\\', '"', '|', '.', '\t', '\u007f', '​', '‮', '﻿', 'ab', '__']) {
      sent.length = 0;
      typeIn('#name-replace', c);
      press('Enter');
      refused.push([c, $('#name-replace-why').textContent, $('#name-replace-why').hidden, sent.length]);
    }
    const reserved = 'Windows can\'t use that character in a name either.';
    const control = 'A control character can\'t be seen in a name.';
    const unseen = 'That character can\'t be seen in a name.';
    const one = 'Type one character, or nothing for the look-alikes.';
    check('transfers: a reserved, control or invisible character, a period or more than one is refused with its reason; nothing sent',
      refused, [['?', reserved, false, 0], [':', reserved, false, 0], ['/', reserved, false, 0], ['\\', reserved, false, 0],
        ['"', reserved, false, 0], ['|', reserved, false, 0],
        ['.', 'A period would change a file\'s type (a:exe would become a.exe).', false, 0], ['\t', control, false, 0],
        ['\u007f', control, false, 0], ['​', unseen, false, 0], ['‮', unseen, false, 0], ['﻿', unseen, false, 0],
        ['ab', one, false, 0], ['__', one, false, 0]]);
    const escaped = press('Escape');
    check('transfers: Esc puts the saved character back and leaves Settings open',
      [escaped, $('#name-replace').value, $('#name-replace-why').hidden, $('#name-replace-set').classList.contains('pending'), settings.open],
      [true, '_', true, false, true]);
    $('#name-replace').blur();
    check('transfers: one character Windows can use is allowed, a character outside the BMP too',
      ['_', '-', ' ', '~', '＿', 'é', '😀', '#', '‛'].map((c) => replaceValue(c).value), ['_', '-', ' ', '~', '＿', 'é', '😀', '#', '‛']);
    // Characters that show nothing or merge into the letter before: variation selectors, tags,
    // the combining grapheme joiner, Hangul fillers, Mongolian FVS, Khmer inherent vowels,
    // annotation marks, combining marks (a:b with U+0301 would be "áb").
    const unseenCps = [0xfe00, 0xfe0f, 0xe0100, 0xe01ef, 0xe0000, 0xe0041, 0xe007f, 0x34f, 0x115f, 0x1160, 0x3164, 0xffa0,
      0x180b, 0x180d, 0x17b4, 0x17b5, 0xfff9, 0xfffb, 0x301, 0x300, 0x36f, 0x1ab0, 0x1dc0, 0x20d0, 0x20ff, 0xfe20, 0xfe2f];
    check('transfers: variation selectors, tags, fillers and combining marks are refused as unseen',
      unseenCps.map((cp) => replaceValue(String.fromCodePoint(cp)).why), unseenCps.map(() => unseen));

    // Default: null, the look-alikes again.
    sent.length = 0;
    $('#name-replace-default').click();
    onSetting({ type: 'setting', key: 'nameReplace', value: null, token: conn.token });
    check('transfers: Default sends null; the box is blank, Default gone, the look-alikes again',
      [sent.map((m) => [m.type, m.key, m.value]), $('#name-replace').value, $('#name-replace-default').hidden,
        $('#name-replace-example').textContent, status()],
      [[['setSetting', 'nameReplace', null]], '', true, 'a:b → a：b (the look-alikes)', '✓ Saved']);
    quiet();
    // A hand edit of grab.conf shows when Settings opens: "servers" carries [grab]'s values.
    takeConnection({ ...connWas.values, nameReplace: '-', builtin: connWas.builtin, autoRetry: connWas.autoRetry });
    check('transfers: grab.conf\'s character as the backend sends it', [$('#name-replace').value, $('#name-replace-default').hidden,
      $('#name-replace-example').textContent], ['-', false, 'a:b → a-b']);

    // Find, by the words people use.
    const found = (text) => findSettings(text).map((s) => s.id);
    check('transfers: Find reaches the names and the disk space',
      [found('invalid characters')[0], found('underscore')[0], found('reserved characters')[0], found('preallocate')[0], found('sparse')[0],
        found('replace')[0]],
      ['names-panel', 'names-panel', 'names-panel', 'space-panel', 'space-panel', 'uploads-panel']);
    closeSettings();

    // Connection's units follow the numbers: "1 minute apart", "1 time", "1 second".
    openSettings(false, 'connection');
    const units = () => ['conn-connect', 'conn-io', 'conn-retries', 'retry-times', 'retry-minutes'].map((b) => $(`#${b}-set .unit`).textContent);
    conn.autoRetry = { on: true, times: 1, minutes: 1 };
    renderConnection();
    const ones = units();
    conn.autoRetry = { on: true, times: 3, minutes: 5 };
    conn.values = { connectTimeout: 1, ioTimeout: null, retries: 1 };
    renderConnection();
    const held = units();
    typeIn('#retry-minutes', '1');
    const typedOne = units()[4];
    press('Escape');
    typeIn('#conn-retries', '0');
    const typedZero = units()[2];
    press('Escape');
    check('connection: a unit follows its number, held or typed: 1 minute apart, 1 time, 1 second; 5 minutes apart, 0 times',
      [ones, held, typedOne, typedZero, units()],
      [['seconds', 'seconds', 'times', 'time,', 'minute apart'], ['second', 'seconds', 'time', 'times,', 'minutes apart'], 'minute apart',
        'times', ['second', 'seconds', 'time', 'times,', 'minutes apart']]);
    $('#conn-retries').blur();
    closeSettings();

    conn.values = connWas.values;
    conn.builtin = connWas.builtin;
    conn.autoRetry = connWas.autoRetry;
    renderConnection();
    replaceChar.replace = null;
    renderReplace();
    settings.asked.clear();
    showSettingsPage('servers');
    sent.length = 0;
  }

  // ---- Settings → Interface: folders listed from the server, dates and sizes (SETTINGS.md 3.6, chunk 3) ----
  // The formatters (sizes in KiB, KB like Explorer and decimal kB, as the host writes them; dates in
  // ISO or a Windows pattern), every place the window shows a date, a size or a speed, what is typed
  // staying MiB, the Modified column fitting a wide pattern, the Interface page's choices with their
  // examples and the backend's answers, the folders' switch with `fresh` on every way into a folder,
  // the footer when the server can't be reached, and F5.
  {
    settings.asked.clear();
    const formatsWas = { date: formats.date, size: formats.size, locale: formats.locale };
    const remotesWas = state.remotes;
    const remoteWas = state.remote;
    const b = state.browse;
    const browseWas = { ...b };
    const hitsWas = state.hits;
    const navWas = state.nav;
    const status = () => $('#settings-status').textContent;
    const quiet = () => { clearTimeout(settings.savedTimer); settings.saved = null; renderStatus(); };
    const press = (k, mods = {}, target = document.activeElement || document.body) => {
      const ev = new KeyboardEvent('keydown', { key: k, bubbles: true, cancelable: true, ...mods });
      target.dispatchEvent(ev);
      return ev.defaultPrevented;
    };
    const flat = (el) => el.textContent.replace(/\s+/g, ' ').trim();
    const STYLES = ['iec', 'explorer', 'si'];

    // Sizes: the host's own table (tests/test_util.cpp), in each style; a value that would read as
    // a whole step of its unit is the next unit's 1.0.
    const sizes = [[0, '0 B', '0 B', '0 B'], [999, '999 B', '999 B', '999 B'], [1000, '1000 B', '1000 B', '1.0 kB'],
      [1023, '1023 B', '1023 B', '1.0 kB'], [1024, '1.0 KiB', '1.0 KB', '1.0 kB'], [1536, '1.5 KiB', '1.5 KB', '1.5 kB'],
      [999949, '976.5 KiB', '976.5 KB', '999.9 kB'], [999999, '976.6 KiB', '976.6 KB', '1.0 MB'], [1048575, '1.0 MiB', '1.0 MB', '1.0 MB'],
      [1572864, '1.5 MiB', '1.5 MB', '1.6 MB'], [1048523571, '999.9 MiB', '999.9 MB', '1.0 GB'],
      [1073636966, '1023.9 MiB', '1023.9 MB', '1.1 GB'], [1073741823, '1.0 GiB', '1.0 GB', '1.1 GB'], [13367823676, '12.4 GiB', '12.4 GB', '13.4 GB']];
    check('formats: sizes as the host writes them: KiB, KB like Explorer, decimal kB; one that rounds to a whole step is the next unit\'s',
      sizes.map(([n]) => STYLES.map((st) => fmtSize(n, st))), sizes.map(([, ...want]) => want));
    check('formats: KiB unless chosen; nothing for no size', [formats.size, fmtSize(1572864), fmtSize(null), fmtSize(undefined)], ['iec', '1.5 MiB', '', '']);
    check('formats: a change\'s progress in the unit of its total, in each style',
      STYLES.map((st) => [fmtSizeOf(1288490188, 3650722201, st), fmtSizeOf(10, 900, st), fmtSizeOf(500, 1000, st)]),
      [['1.2 of 3.4 GiB', '10 of 900 B', '500 of 1000 B'], ['1.2 of 3.4 GB', '10 of 900 B', '500 of 1000 B'], ['1.3 of 3.7 GB', '10 of 900 B', '0.5 of 1.0 kB']]);

    // Dates: Windows' patterns, turned into text by the page (its Intl can't see a custom format).
    const mon = new Date(2026, 10, 30, 14, 5, 9); // a Monday afternoon
    const tue = new Date(2006, 0, 3, 0, 7, 4);    // a Tuesday just after midnight
    const es = { months: ['enero', 'febrero', 'marzo', 'abril', 'mayo', 'junio', 'julio', 'agosto', 'septiembre', 'octubre', 'noviembre', 'diciembre'] };
    const gen = { months: Array.from({ length: 12 }, (_, i) => `M${i + 1}`), monthsGenitive: Array.from({ length: 12 }, (_, i) => `G${i + 1}`),
      monthsShort: Array.from({ length: 12 }, (_, i) => `m${i + 1}`), days: Array.from({ length: 7 }, (_, i) => `D${i}`),
      daysShort: Array.from({ length: 7 }, (_, i) => `d${i}`), am: 'vorm.', pm: 'nachm.' };
    const patterns = [
      ['d.M.yyyy', {}, '30.11.2026', '3.1.2006'],
      ['dd/MM/yy', {}, '30/11/26', '03/01/06'],
      ['M/d/yyyy h:mm tt', {}, '11/30/2026 2:05 PM', '1/3/2006 12:07 AM'],
      ['yyyy-MM-dd', {}, '2026-11-30', '2006-01-03'],
      ['HH:mm:ss', {}, '14:05:09', '00:07:04'],
      ['H:mm', {}, '14:05', '0:07'],
      ['hh:mm:ss t', {}, '02:05:09 P', '12:07:04 A'],
      ['y yy yyyyy', {}, '26 26 2026', '6 06 2006'],
      ['ddd, d MMM yyyy', {}, 'Mon, 30 Nov 2026', 'Tue, 3 Jan 2006'],
      ['dddd MMMM', {}, 'Monday November', 'Tuesday January'],
      ["dd 'de' MMMM 'de' yyyy", es, '30 de noviembre de 2026', '03 de enero de 2006'],
      ["h 'o''clock' tt", {}, "2 o'clock PM", "12 o'clock AM"],
      ["''yy''", {}, "'26'", "'06'"],
      ["'unclosed d", {}, 'unclosed d', 'unclosed d'],
      ['d MMMM yyyy', gen, '30 G11 2026', '3 G1 2006'],     // with the day's number: genitive
      ['MMMM yyyy', gen, 'M11 2026', 'M1 2006'],            // without: the plain name
      ["'d' MMMM, dddd", gen, 'd M11, D1', 'd M1, D2'],     // a quoted d isn't the day
      ['ddd MMM tt', gen, 'd1 m11 nachm.', 'd2 m1 vorm.'],
      ['gg yyyy.MM.dd.', {}, ' 2026.11.30.', ' 2006.01.03.'],    // an era: none known, none written
      ['d M yyyy gg', { era: 'A.D.' }, '30 11 2026 A.D.', '3 1 2006 A.D.'], // Latin's short date
      ["g 'g'", { era: '<&>' }, '<&> g', '<&> g'],
      ['tt', { am: '', pm: '' }, '', ''],
    ];
    check('formats: Windows patterns: d dd ddd dddd, M MM MMM MMMM (genitive beside the day), y yy yyyy, h hh H HH, m mm, s ss, t tt, g gg, quoted text',
      patterns.map(([p, names]) => [fmtPattern(mon, p, names), fmtPattern(tue, p, names)]), patterns.map(([, , a, z]) => [a, z]));
    const t = mon.getTime() / 1000;
    const deLoc = { shortDate: 'dd.MM.yyyy', shortTime: 'HH:mm', longTime: 'HH:mm:ss', ...gen };
    formats.locale = null;
    check('formats: dates in ISO by default; with seconds; like Windows without Windows\' patterns yet: ISO',
      [formats.date, fmtDate(t), fmtDate(t, true), fmtDate(t, false, 'windows'), fmtDate(0), fmtDate(NaN, false, 'windows')],
      ['iso', '2026-11-30 14:05', '2026-11-30 14:05:09', '2026-11-30 14:05', '', '']);
    formats.locale = deLoc;
    check('formats: like Windows: the short date and time, the long time for seconds',
      [fmtDate(t, false, 'windows'), fmtDate(t, true, 'windows'), fmtDate(t), fmtDate(t, false, 'iso')],
      ['30.11.2026 14:05', '30.11.2026 14:05:09', '2026-11-30 14:05', '2026-11-30 14:05']);

    // Every place: Browse's rows and summary, the viewer's header, the Downloads table, the status
    // bar, Properties, a delete's confirmation, the existing-file question, the upload dialog, a
    // copy's progress, Space's question, the priority's tooltip.
    state.remotes = [{ name: 'Main', host: 'h', user: 'u' }];
    state.remote = 'Main';
    Object.assign(b, { server: 'Main', path: '/srv', top: false, under: null, loading: false, error: '', crumbs: [], source: 'list', age: 60, unreached: false });
    state.hits = [{ name: 'a.mkv', path: '/srv/a.mkv', size: 1572864, modified: t, remote: 'Main' },
      { name: 'sub', path: '/srv/sub', dir: true, items: 3, modified: t, remote: 'Main' }];
    state.resultNote = '1 folder, 1 file';
    setPicks([0]);
    state.cursor = 0;
    const rowCells = () => {
      const r = $('#rows .row[data-i="0"]');
      return [r.querySelector('.size').textContent, r.querySelector('.modified').textContent, r.querySelector('.modified').title.split(' · ')[0]];
    };
    renderRows();
    const isoRow = [rowCells(), $('#summary').textContent, viewerInfo(state.hits[0])];
    formats.date = 'windows';
    formats.size = 'si';
    applyFormats();
    check('formats: Browse\'s Size and Modified (its tooltip with seconds), the selection\'s size, the viewer\'s header: ISO and KiB, then the choices',
      [isoRow, [rowCells(), $('#summary').textContent, viewerInfo(state.hits[0])]],
      [[['1.5 MiB', '2026-11-30 14:05', '2026-11-30 14:05:09'], '1 folder, 1 file · 1 selected (1.5 MiB)', '1.5 MiB · 2026-11-30 14:05'],
        [['1.6 MB', '30.11.2026 14:05', '30.11.2026 14:05:09'], '1 folder, 1 file · 1 selected (1.6 MB)', '1.6 MB · 30.11.2026 14:05']]);
    const dlRun = file(701, { status: 'running', bytes: 1048576, total: 4 * 1048576, speed: 2 * 1048576 });
    check('formats: the Downloads table: a row\'s size pair and speed, a speed, a folder file\'s priority tooltip',
      [dlView(dlRun).size, dlView(dlRun).speed, fmtSpeed(12.3 * 1048576), fmtSpeed(512.4)],
      ['1.0 MB / 4.2 MB', '2.1 MB/s', '12.9 MB/s', '512 B/s']);
    state.limits.down.on = false;
    state.limits.up.on = false;
    state.queue = [dlRun];
    renderQueue();
    onSpeed({ type: 'speed', total: 12.3 * 1048576 });
    const barSi = $('#total-speed').textContent;
    speedHist.length = 0;
    upHist.length = 0;
    speedHist.push(1572864);
    drawSpeedGraph();
    const graphSi = $('#speed-graph').title;
    state.queue = [dlRun, file(703, { dir: 'up', status: 'running', name: 'u.mkv', path: '/srv/u.mkv', into: '/srv', source: 'E:\\u.mkv', local: 'E:\\u.mkv', dest: '' })];
    renderQueue();
    onSpeed({ type: 'speed', total: 12.3 * 1048576, up: 3 * 1048576 });
    const bothSi = $('#total-speed').textContent;
    state.limits.up = { on: true, mibps: 4, source: 'own' };
    renderTotalSpeed();
    const limited = $('#total-speed').textContent;
    state.limits.up = { on: false, mibps: 5 };
    check('formats: the status bar\'s totals and the graph\'s peak follow; beside a limit, MiB/s (the limits\' unit)',
      [barSi, graphSi, bothSi, limited], ['↓ 12.9 MB/s total · 1 running', 'Total speed over the last minute (peak 1.6 MB/s)',
        '↓ 12.9 · ↑ 3.1 MB/s · 1 running · 1 uploading', '↓ 12.3 · ↑ 3.0 of 4 MiB/s · 1 running · 1 uploading']);
    state.queue = [];
    renderQueue();
    onSpeed({ type: 'speed', total: 0, up: 0 });
    const props = document.createElement('div');
    props.innerHTML = propsHtml({ name: 'a.mkv', server: 'Main', path: '/srv/a.mkv',
      data: { kind: 'file', size: 1572864, modified: t, accessed: t, free: 13367823676 } });
    const propRows = Object.fromEntries([...props.querySelectorAll('tr')].map((r) => [r.querySelector('th').textContent, r.querySelector('td').textContent]));
    props.innerHTML = propsHtml({ name: 'sub', server: 'Main', path: '/srv/sub', data: { kind: 'folder', modified: t },
      size: { bytes: 13367823676, files: 3, folders: 1 } });
    const folderSize = [...props.querySelectorAll('tr')].find((r) => r.querySelector('th').textContent === 'Size').querySelector('td').textContent;
    check('formats: Properties: size, dates with seconds, free space, a folder\'s size',
      [propRows.Size, propRows.Modified, propRows.Accessed, propRows['Free on Main'], folderSize],
      ['1.6 MB (1,572,864 bytes)', '30.11.2026 14:05:09', '30.11.2026 14:05:09', '13.4 GB', '13.4 GB (13,367,823,676 bytes) · 3 files, 1 folder']);
    props.innerHTML = deleteHtml({ server: 'Main', picks: [{ name: 'a.mkv', size: 1572864 }, { name: 'sub', dir: true }], pins: [],
      counts: { files: 3, folders: 1, bytes: 13367823676 } });
    check('formats: a delete\'s confirmation: each file\'s size and the folders\' total',
      [[...props.querySelectorAll('.up-what .muted')].map((x) => x.textContent), props.querySelector('.fo-counts').textContent],
      [['1.6 MB', ''], '3 files and 1 folder · 13.4 GB']);
    existingDialog({ count: 1, files: [{ name: 'a.mkv', size: 1572864, modified: t, mineSize: 1048575, mineModified: t }] }, () => {});
    const asked = [...$('#modal-body').querySelectorAll('table.existing td')].map((x) => x.textContent);
    closeModal(false);
    check('formats: the existing-file question: both copies\' sizes and dates', asked,
      ['a.mkv', '1.0 MB · 30.11.2026 14:05', '1.6 MB · 30.11.2026 14:05']);
    props.innerHTML = uploadHtml({ server: 'Main', dir: '/srv', items: [{ name: 'a.mkv', bytes: 1572864 }, { name: 'd', dir: true, files: 2, bytes: 13367823676 }],
      count: 2, files: 3, bytes: 13369396540, phase: 'ready', free: 13367823676, short: true });
    check('formats: the upload dialog: each item, the total, free space and the shortfall',
      [[...props.querySelectorAll('.up-what .muted')].map((x) => x.textContent), flat(props.querySelector('.up-notes')),
        flat(props.querySelector('.up-ok')), flat(props.querySelector('.up-warn'))],
      [['1.6 MB', '2 files, 13.4 GB'], '3 files, 13.4 GB in all', '✓ You can write here · 13.4 GB free',
        'Not enough space: 13.4 GB free, 13.4 GB needed. Upload anyway only if room will be made first.']);
    const lastWas = lastDownload;
    lastDownload = { dest: 'C:\\D', groups: [{ remote: 'Main', mode: 'file', items: ['/srv/a.mkv'] }], remember: true };
    onSpaceShort({ type: 'spaceShort', drive: 'C:', need: 13367823676, free: 1572864, queued: 1048575 });
    const spaceSaid = flat($('#modal-body').querySelector('p'));
    closeModal(false);
    lastDownload = lastWas;
    check('formats: a copy\'s progress on the server, and Space\'s question',
      [runningText({ op: 'copy', text: 'Copying holiday to Main:/srv', progress: { bytes: 1288490188, totalBytes: 3650722201 } }), spaceSaid],
      ['Copying holiday to Main:/srv · 1.3 of 3.7 GB',
        'This download needs about 13.4 GB, and downloads already queued there still need 1.0 MB. C: has 1.6 MB free.']);
    // What is typed stays MiB: the size filter's words, a recent search's, the limits and the schedule.
    const filtersWas = { ...state.filters };
    Object.assign(state.filters, { min: 1073741824, max: null });
    const filterSaid = filtersText();
    Object.assign(state.filters, filtersWas);
    check('formats: what is typed stays MiB: the size filter and a recent search\'s bounds, the limits, the limits beside the speeds',
      [filterSaid, recentWhere({ server: 'Main', path: '/srv', min: 104857600, max: 1073741824 }), fmtMiBps(5),
        $('#limit-value').getAttribute('aria-label'), sharedSpeeds([1572864], true).unit],
      ['at least 1.0 GiB', 'Main › /srv · 100.0 MiB to 1.0 GiB', '5 MiB/s', 'Download speed limit in MiB/s', 'MiB/s']);
    // The Modified column fits a wide pattern (names and AM/PM), ISO's 108 px otherwise; past the
    // most it shortens with "…" (the tooltip has the whole).
    const colWidth = () => Math.round($('#rows .row .modified').getBoundingClientRect().width);
    const cut = () => { const m = $('#rows .row .modified'); return m.scrollWidth > m.clientWidth; };
    formats.date = 'iso';
    applyFormats();
    const widths = [colWidth(), cut()];
    formats.date = 'windows';
    formats.locale = { ...deLoc, shortDate: 'ddd dd.MM.yyyy', shortTime: 'h:mm tt', days: EN_NAMES.days, daysShort: EN_NAMES.daysShort, am: 'AM', pm: 'PM' };
    applyFormats();
    widths.push(colWidth(), cut(), $('#rows .row .modified').textContent);
    formats.locale = { ...deLoc, shortDate: 'dddd, d. MMMM yyyy', shortTime: 'HH:mm', months: EN_NAMES.months, monthsGenitive: EN_NAMES.months, days: EN_NAMES.days };
    applyFormats();
    widths.push(colWidth());
    formats.date = 'iso';
    applyFormats();
    widths.push(colWidth(), cut());
    check('formats: the Modified column: 108 px for ISO, as wide as a Windows pattern needs (to 220 px), back to 108',
      [widths[0], widths[1], widths[2] > 108 && widths[2] < 220, widths[3], widths[4], widths[5], widths[6], widths[7]],
      [108, false, true, false, 'Mon 30.11.2026 2:05 PM', 220, 108, false]);
    formats.locale = deLoc;

    // The page: Folders, Dates and times, Sizes and speeds after Appearance, each choice with its
    // example; a click or a key chooses, applies at once and goes to the backend; "Saved" only with
    // its answer.
    formats.date = 'iso';
    formats.size = 'iec';
    applyFormats();
    openSettings(false, 'interface');
    check('interface: Appearance, Folders, Dates and times, Sizes and speeds on the Interface page',
      [[...$('#page-interface').querySelectorAll(':scope > section.setting')].map((x) => x.id), $('#page-interface').hidden],
      [['appearance-panel', 'folders-panel', 'dates-panel', 'sizes-panel'], false]);
    const radios = (sel) => [...$(sel).querySelectorAll('button[data-format]')];
    const look = (sel) => radios(sel).map((x) => `${x.dataset.format}:${x.getAttribute('aria-checked')}:${x.tabIndex}`);
    check('interface: two radio groups named by their titles, ISO and KiB chosen',
      [['#date-set', '#size-set'].map((sel) => [$(sel).getAttribute('role'), $(`#${$(sel).getAttribute('aria-labelledby')}`).textContent,
        radios(sel).map((x) => x.getAttribute('role'))]), look('#date-set'), look('#size-set')],
      [[['radiogroup', 'Dates and times', ['radio', 'radio']], ['radiogroup', 'Sizes and speeds', ['radio', 'radio', 'radio']]],
        ['iso:true:0', 'windows:false:-1'], ['iec:true:0', 'explorer:false:-1', 'si:false:-1']]);
    const now = Date.now() / 1000;
    const dateExamples = radios('#date-set').map((x) => x.querySelector('.example').textContent);
    const wantWindows = [fmtDate(now, false, 'windows'), fmtDate(now - 60, false, 'windows'), fmtDate(now + 60, false, 'windows')];
    check('interface: the examples: now in ISO and like Windows; 1.5 MiB in each size; Windows\' patterns in the hint',
      [/^\d{4}-\d\d-\d\d \d\d:\d\d$/.test(dateExamples[0]), wantWindows.includes(dateExamples[1]), /^\d\d\.\d\d\.\d{4} \d\d:\d\d$/.test(dateExamples[1]),
        radios('#size-set').map(flat), $('#date-patterns').textContent],
      [true, true, true, ['KiB 1.5 MiB', 'KB like Explorer 1.5 MB', 'kB decimal 1.6 MB'], 'dd.MM.yyyy HH:mm']);
    check('interface: the hints: what listing costs, F5, the fallback; MiB still typed; the grab command keeps ISO and KiB',
      [['0.3 s', 'one of the server\'s connections', 'no item counts', 'F5', 'can\'t be reached', 'until ⟳ or F5 lists one from it again']
        .map((w) => flat($('#browse-live-hint')).includes(w)),
        ['still take MiB/s and MiB', 'grab command keeps ISO dates and KiB'].map((w) => flat($('#sizes-panel')).includes(w))],
      [[true, true, true, true, true, true], [true, true]]);
    quiet();
    sent.length = 0;
    renderRows();
    radios('#date-set')[1].click();
    const clicked = [sent.map((m) => JSON.stringify(m)), formats.date, look('#date-set'), $('#rows .row .modified').textContent, status()];
    onSetting({ type: 'setting', key: 'dateFormat', value: 'windows', token: conn.token });
    check('interface: Like Windows: applied at once, setSetting sent; "✓ Saved" only with the answer',
      [clicked, status()], [[[JSON.stringify({ type: 'setSetting', key: 'dateFormat', value: 'windows', token: conn.token })], 'windows',
        ['iso:false:-1', 'windows:true:0'], '30.11.2026 14:05', ''], '✓ Saved']);
    quiet();
    sent.length = 0;
    radios('#date-set')[1].click();
    check('interface: the chosen one again sends nothing', sent.length, 0);
    radios('#size-set')[0].focus();
    const keyed = [];
    for (const k of ['ArrowRight', 'ArrowRight', 'ArrowRight', 'ArrowLeft', 'Home', 'End', 'ArrowDown', 'ArrowUp']) {
      const taken = press(k);
      keyed.push(`${k}:${taken}:${formats.size}:${document.activeElement.dataset.format}`);
    }
    check('interface: the sizes\' keys go around, Home and End to the ends; each chooses, applies and is sent',
      [keyed, sent.filter((m) => m.key === 'sizeFormat').map((m) => m.value), $('#rows .row .size').textContent],
      [['ArrowRight:true:explorer:explorer', 'ArrowRight:true:si:si', 'ArrowRight:true:iec:iec', 'ArrowLeft:true:si:si', 'Home:true:iec:iec',
        'End:true:si:si', 'ArrowDown:true:iec:iec', 'ArrowUp:true:si:si'], ['explorer', 'si', 'iec', 'si', 'iec', 'si', 'iec', 'si'], '1.6 MB']);
    check('interface: other keys, and arrows with Ctrl or Alt, are left alone',
      [press('Enter'), press('a'), press('ArrowRight', { ctrlKey: true }), press('ArrowDown', { altKey: true }), formats.size], [false, false, false, false, 'si']);
    onSetting({ type: 'setting', key: 'sizeFormat', value: 'explorer', token: conn.token, error: 'gui.json: Access is denied.' });
    check('interface: a refusal says Not saved and why; the window shows what the backend holds',
      [status(), formats.size, look('#size-set'), $('#rows .row .size').textContent],
      ['Not saved: gui.json: Access is denied.', 'explorer', ['iec:false:-1', 'explorer:true:0', 'si:false:-1'], '1.5 MB']);
    quiet();
    document.activeElement.blur();
    // The backend's word: init's, an answer's, Windows' patterns again ("locale"); a word this page
    // doesn't know is the default.
    sent.length = 0;
    takeInterface({ dateFormat: 'rfc', sizeFormat: 7 });
    const odd = [formats.date, formats.size];
    takeInterface({ dateFormat: 'windows', sizeFormat: 'si', browseLive: false });
    takeInterface({ locale: { ...deLoc, shortDate: 'yyyy/M/d', shortTime: 'H:mm' } });
    check('interface: the backend\'s words, nothing sent back; Windows\' new patterns show at once',
      [odd, formats.date, formats.size, $('#rows .row .modified').textContent, $('#date-patterns').textContent, sent.length],
      [['iso', 'iec'], 'windows', 'si', '2026/11/30 14:05', 'yyyy/M/d H:mm', 0]);
    // Like Windows chosen in Settings, which hides the list: back in Browse the Modified column fits
    // en-US's dates, none cut.
    formats.date = 'iso';
    formats.locale = { shortDate: 'M/d/yyyy', shortTime: 'h:mm tt', longTime: 'h:mm:ss tt', ...EN_NAMES };
    applyFormats();
    sent.length = 0;
    radios('#date-set')[1].click();
    onSetting({ type: 'setting', key: 'dateFormat', value: 'windows', token: conn.token });
    quiet();
    closeSettings();
    check('interface: Like Windows chosen in Settings: back in Browse the column fits the dates, none cut',
      [$('#search-view').hidden, colWidth() > 108, [...$('#rows').querySelectorAll('.modified')].some((m) => m.scrollWidth > m.clientWidth),
        $('#rows .row .modified').textContent], [false, true, false, '11/30/2026 2:05 PM']);
    // A pattern's own text is text, in the cell and its tooltip.
    formats.locale = { ...deLoc, shortDate: "'<b>\"&' d", longTime: "'<i>' H" };
    applyFormats();
    const odd2 = $('#rows .row .modified');
    check('interface: a pattern\'s quoted <, & and " show as written, never markup',
      [odd2.textContent, odd2.title.startsWith('<b>"& 30 <i> 14 · '), $('#rows').querySelectorAll('b, i').length],
      ['<b>"& 30 14:05', true, 0]);
    formats.locale = deLoc;
    openSettings(false, 'interface');

    // The least window (744 × 560 inside) with Windows' en-US patterns: the page fits its width, and
    // each choice shows whole beside its title or under it.
    {
      const bodyWas = [document.body.style.width, document.body.style.height];
      document.body.style.width = '744px';
      document.body.style.height = '560px';
      formats.locale = { shortDate: 'M/d/yyyy', shortTime: 'h:mm tt', longTime: 'h:mm:ss tt', ...EN_NAMES };
      showSettingsPage('interface');
      const page = $('#page-interface');
      const right = page.getBoundingClientRect().right;
      const fit = [page.scrollWidth <= page.clientWidth,
        [...page.querySelectorAll('.setting, .format-set')].every((x) => x.getBoundingClientRect().right <= right + 0.5),
        [...page.querySelectorAll('.format-set button')].map((x) => x.scrollWidth <= x.clientWidth)];
      check('interface: at the least window every choice shows whole and the page fits its width', fit,
        [true, true, [true, true, true, true, true]]);
      document.body.style.width = bodyWas[0];
      document.body.style.height = bodyWas[1];
      formats.locale = deLoc;
      renderInterface();
    }

    // Folders: the switch sends browseLive; with it on, every way into a folder asks for it listed
    // from the server (fresh), Refresh and F5 still `live`; All servers' top is the page's own.
    const browsed = () => sent.filter((m) => m.type === 'browse');
    const last = () => {
      const m = browsed().pop();
      return m ? Object.keys(m).filter((k) => ['live', 'fresh', 'typed', 'pin'].includes(k) && m[k]).join(',') || 'plain' : 'none';
    };
    sent.length = 0;
    $('#browse-live').click();
    const switched = [sent.map((m) => [m.type, m.key, m.value]), state.browseLive, status()];
    onSetting({ type: 'setting', key: 'browseLive', value: true, token: conn.token });
    check('interface: the folders\' switch sends browseLive; "Saved" with the answer', [switched, status(), $('#browse-live').checked],
      [[[['setSetting', 'browseLive', true]], true, ''], '✓ Saved', true]);
    quiet();
    closeSettings();
    state.nav = { back: [], fwd: [], cur: null };
    const ways = [];
    sent.length = 0;
    browseTo('Main', '/srv/tv', false);
    ways.push(`click:${last()}`);
    b.loading = false;
    browseUp();
    ways.push(`up:${last()}`);
    b.loading = false;
    navGo(-1);
    ways.push(`back:${last()}`);
    b.loading = false;
    $('#address').value = 'Main:/srv/films';
    goAddress();
    ways.push(`typed:${last()}`);
    b.typed = null;
    b.loading = false;
    openPin('Main', '/srv/tv');
    ways.push(`pin:${last()}`);
    b.typed = null;
    b.loading = false;
    sent.length = 0;
    refreshFolder();
    ways.push(`refresh:${last()}`);
    b.loading = false;
    sent.length = 0;
    browseTo('', '', true);
    ways.push(`all servers:${last()}`);
    state.browseLive = false;
    sent.length = 0;
    browseTo('Main', '/srv/tv', false);
    ways.push(`off:${last()}`);
    check('interface: with the switch on every way into a folder asks for it fresh; Refresh lists it live; off as before',
      ways, ['click:fresh', 'up:fresh', 'back:fresh', 'typed:typed,fresh', 'pin:pin,fresh', 'refresh:live', 'all servers:none', 'off:plain']);
    // The server couldn't be reached: the folder from the file list (or an earlier listing), saying so.
    state.flash = null;
    b.loading = true;
    onBrowseResult({ type: 'browseResult', id: b.id, remote: 'Main', path: '/srv/tv', top: false, items: [], source: 'list', age: 300, unreached: true });
    const unreached = [$('#browse-status').textContent, ($('#browse-status .bad') || {}).textContent];
    b.loading = true;
    onBrowseResult({ type: 'browseResult', id: b.id, remote: 'Main', path: '/srv/tv', top: false, items: [], source: 'live', age: 0 });
    check('interface: a folder the server couldn\'t list says where it came from and why; a fresh one as before',
      [unreached, $('#browse-status').textContent], [['from the file list, 5 min old: Main can’t be reached', 'Main can’t be reached'], 'listed from the server']);
    // The server refused the login (ADD-SERVER.md 5.9): it is there, so the words name that; and the
    // list's own refresh that failed for it.
    const refusedSays = (more) => {
      b.loading = true;
      onBrowseResult({ type: 'browseResult', id: b.id, remote: 'Main', path: '/srv/tv', top: false, items: [], source: 'list', age: 300, ...more });
      return $('#browse-status').textContent;
    };
    const no = '127.0.0.1 refused the login: it refused the password';
    check('refused: a folder that couldn\'t be listed for a refused login says so, not that the server can\'t be reached; a changed key, a jump host by their own words',
      [refusedSays({ unreached: true, refused: 'login' }), refusedSays({ unreached: true, refused: 'hostKeyChanged' }),
        refusedSays({ unreached: true, refused: 'hostKey' }), refusedSays({ unreached: true, refused: 'jump' })],
      ['from the file list, 5 min old: Main’s login was refused', 'from the file list, 5 min old: Main’s host key has changed',
        'from the file list, 5 min old: grab can’t check Main’s host key', 'from the file list, 5 min old: the login of Main’s jump host was refused']);
    const failedList = [refusedSays({ listError: no, listRefused: 'login' }), $('#browse-status .bad').title];
    check('refused: a list refresh that failed for it names the cause, the error in its tooltip; once beside the folder\'s own; any other failure as before',
      [failedList, refusedSays({ unreached: true, refused: 'login', listError: no, listRefused: 'login' }), refusedSays({ listError: 'no answer' })],
      [['from the file list, 5 min old · list refresh failed: Main’s login was refused', no],
        'from the file list, 5 min old: Main’s login was refused · list refresh failed', 'from the file list, 5 min old · list refresh failed']);
    // A refresh that ends on it: the spinner goes, with why; nothing is asked again; another server's
    // changes nothing here.
    refusedSays({ refreshing: true });
    const wheel = !!$('#browse-status .spinner');
    sent.length = 0;
    onListFailed({ type: 'listFailed', remote: 'Box', error: no, refused: 'login' });
    const others = !!$('#browse-status .spinner');
    onListFailed({ type: 'listFailed', remote: 'Main', error: no, refused: 'login' });
    check('refused: a list refresh ended by it stops "refreshing" and says why, without asking for the folder or the search again',
      [wheel, others, !!$('#browse-status .spinner'), $('#browse-status').textContent, sent.map((m) => m.type)],
      [true, true, false, 'from the file list, 5 min old · list refresh failed: Main’s login was refused', []]);
    const listsWere = [state.lists, state.remote];
    state.remote = 'Main';
    state.lists = [{ remote: 'Main', age: 300, refreshing: true }];
    renderListStatus();
    const searching = $('#list-status').textContent;
    onListFailed({ type: 'listFailed', remote: 'Main', error: no, refused: 'login' });
    check('refused: ... nor do a search\'s results wait for it: they say why the list wasn\'t refreshed',
      [searching, $('#list-status').textContent, !!$('#list-status .spinner')],
      ['from the file list, 5 min old · refreshing', `from the file list, 5 min old · list refresh failed: ${no}`, false]);
    [state.lists, state.remote] = listsWere;
    renderListStatus();
    // The folder as the checks below find it.
    b.loading = true;
    onBrowseResult({ type: 'browseResult', id: b.id, remote: 'Main', path: '/srv/tv', top: false, items: [], source: 'live', age: 0 });

    // F5: the open folder from the server again, as ⟳; never the page's reload; not in a field, a
    // dialog or Settings; only F5 itself.
    const f5 = (target, mods = {}, loading = false) => {
      b.loading = loading; // each F5 sent opens the folder anew: ⟳ waits for its answer
      renderBrowseBar();
      sent.length = 0;
      const taken = press('F5', mods, target);
      return `${taken}:${last()}`;
    };
    const keysF5 = [f5($('#results')), f5(document.body), f5($('#dl-body')), f5($('#query')), f5($('#results'), { ctrlKey: true }),
      f5($('#results'), { shiftKey: true }), f5($('#results'), {}, true)];
    b.loading = false;
    Object.assign(b, { server: '', top: true });
    renderBrowseBar();
    keysF5.push(f5($('#results')));
    Object.assign(b, { server: 'Main', path: '/srv/tv', top: false });
    renderBrowseBar();
    openSettings(false, 'interface');
    keysF5.push(f5($('#browse-live')));
    closeSettings();
    showModal({ title: 't', html: '<p>x</p>', ok: 'OK' });
    keysF5.push(f5($('#modal-body')));
    closeModal(false);
    check('interface: F5 lists the open folder again (from the list, the page, Downloads); not in a field, while one opens, at All servers\' top, in Settings or a dialog; not Ctrl or Shift+F5',
      keysF5, ['true:live', 'true:live', 'true:live', 'false:none', 'false:none', 'false:none', 'true:none', 'true:none', 'false:none', 'false:none']);
    // Each F5 or ⟳ may cost a login at a server that refused the last: a held key is one, not one per
    // repeat (a refused listing answers at once), and the listing comes before the account check, as
    // it is what drops the refusal for both.
    const pressed = (key, repeat, target) => {
      b.loading = false;
      renderBrowseBar();
      ops.asking.clear(); // the account check of the press before it is answered
      sent.length = 0;
      const taken = press(key, { repeat }, target);
      return [taken, sent.map((m) => m.type).filter((t) => t === 'browse' || t === 'filesAccount')];
    };
    check('refused: F5 held asks once, the listing before the account check; its repeats are taken and ask nothing',
      [pressed('F5', false, $('#results')), pressed('F5', true, $('#results'))], [[true, ['browse', 'filesAccount']], [true, []]]);
    check('refused: ... and Enter held on ⟳ presses it once',
      [pressed('Enter', false, $('#browse-refresh'))[0], pressed('Enter', true, $('#browse-refresh'))[0]], [false, true]);
    sent.length = 0;
    b.loading = false;
    renderBrowseBar();
    ops.asking.clear();
    $('#browse-refresh').click();
    ops.asking.clear();
    check('refused: ⟳ asks for the listing before the account check too',
      sent.map((m) => m.type).filter((t) => t === 'browse' || t === 'filesAccount'), ['browse', 'filesAccount']);
    check('interface: ⟳ names its key', [$('#browse-refresh').title, $('#browse-refresh').getAttribute('aria-keyshortcuts')],
      ['List this folder from the server again (F5)', 'F5']);

    // Find, by the words people use.
    const found = (text) => findSettings(text).map((x) => x.id);
    check('interface: Find reaches the folders and the formats',
      [found('force refresh')[0], found('F5')[0], found('date format')[0], found('am pm')[0], found('filesize')[0], found('kilobytes')[0], found('KB')[0]],
      ['folders-panel', 'folders-panel', 'dates-panel', 'dates-panel', 'sizes-panel', 'sizes-panel', 'sizes-panel']);

    formats.date = formatsWas.date;
    formats.size = formatsWas.size;
    formats.locale = formatsWas.locale;
    state.browseLive = false;
    applyFormats();
    document.documentElement.style.removeProperty('--date-col');
    Object.assign(b, browseWas);
    state.hits = hitsWas;
    state.nav = navWas;
    state.remotes = remotesWas;
    state.remote = remoteWas;
    state.resultNote = '';
    setPicks([]);
    state.cursor = -1;
    renderRows();
    renderBrowseBar();
    settings.asked.clear();
    showSettingsPage('servers');
    sent.length = 0;
  }

  // ---- Settings → Logging (SETTINGS.md 3.9, decision 8 with the user's additions, chunk 4) ---------
  // The Logging category after Updates; the switch (setSetting log), the file with Choose… (pickSaveFile,
  // fileSaved, setSetting logFile and the host's refusal under the field), Open folder and Default; the
  // older files kept as a number box (-1 all of them, 0 none; Default); the status line from the
  // host's logStatus; Clear logs with its question, Cancel keeping, OK sending clearLogs, and what the
  // host said; Find's words; the least window.
  {
    settings.asked.clear();
    const status = () => $('#settings-status').textContent;
    const quiet = () => { clearTimeout(settings.savedTimer); settings.saved = null; renderStatus(); };
    const press = (k, mods = {}, target = document.activeElement || document.body) => {
      const ev = new KeyboardEvent('keydown', { key: k, bubbles: true, cancelable: true, ...mods });
      target.dispatchEvent(ev);
      return ev.defaultPrevented;
    };
    const typeIn = (sel, text) => {
      const box = $(sel);
      box.focus();
      box.value = text;
      box.dispatchEvent(new Event('input', { bubbles: true }));
    };
    const flat = (sel) => $(sel).textContent.replace(/\s+/g, ' ').trim();
    const connWas = { values: { ...conn.values }, builtin: { ...conn.builtin }, autoRetry: { ...conn.autoRetry } };
    const defaultFile = 'C:\\Users\\u\\AppData\\Local\\grab\\logs\\grab.log';
    const logStatus = (over) => ({ on: false, path: defaultFile, folder: 'C:\\Users\\u\\AppData\\Local\\grab\\logs', defaultFile,
      bytes: 0, error: '', capMiB: 10, defaultKeep: 1, minKeep: -1, maxKeep: 99, ...over });
    onInit({ type: 'init', version: '0.0.0', remotes: state.remotes, remote: state.remote, destinations: {}, theme: state.theme,
      connection: { connectTimeout: null, ioTimeout: null, retries: null, nameReplace: null, log: false, logFile: null, logKeep: null,
        logStatus: logStatus(), builtin: { connectTimeout: 30, ioTimeout: 30, retries: 6, maxRetries: 30, proxyConnect: 120, logKeep: 1 },
        autoRetry: { on: false, times: 3, minutes: 5 } } });
    openSettings(false, 'logging');
    const tabs = [...$('#settings-tabs').querySelectorAll('[role=tab]')].map((t) => t.dataset.page);
    check('logging: a category after Updates, its page a tab panel named Logging, with the switch, the files kept and Clear logs',
      [tabs.slice(tabs.indexOf('updates'), tabs.indexOf('updates') + 2), $('#page-logging').hidden, $('#page-logging').getAttribute('role'),
        $('#page-logging-title').textContent, [...$('#page-logging').querySelectorAll(':scope > section.setting')].map((x) => x.id)],
      [['updates', 'logging'], false, 'tabpanel', 'Logging', ['log-panel', 'log-keep-panel', 'log-clear-panel']]);
    check('logging: off by default: the switch off, the default file shown with no Default link, the status says off; the box blank with 1 as its placeholder',
      [$('#log-on').checked, $('#log-file').textContent, $('#log-file').title, $('#log-file-default').hidden, flat('#log-status'),
        $('#log-status').classList.contains('bad'), $('#log-keep').value, $('#log-keep').placeholder, flat('#log-keep-set .unit'),
        $('#log-keep-set .num-default').hidden, $('#log-keep-default').textContent],
      [false, defaultFile, defaultFile, true, 'Off: nothing is written.', false, '', '1', 'file', true, 'Default: 1 older file.']);
    check('logging: the hints: what is never written, the cap and the names, 0 and -1, what Clear deletes and nothing else',
      [['Passwords, passphrases, proxy passwords and keys are never written', 'nothing can turn that on', 'ISO, with the UTC offset',
        'gui or cli', 'never stops a download', 'says so once'].map((w) => flat('#log-hint').includes(w)),
        $('#log-cap').textContent, $('#log-rotated').textContent, ['0 keeps none', '-1 keeps every one'].map((w) => flat('#log-keep-panel').includes(w)),
        flat('#log-clear-names'), flat('#log-clear-panel').includes('Nothing else in that folder is touched')],
      [[true, true, true, true, true, true], '10 MiB', 'grab.1.log', [true, true],
        'grab.log and its older files (grab.1.log, …) in C:\\Users\\u\\AppData\\Local\\grab\\logs', true]);

    // The switch: setSetting log, "Saved" only with the answer; the status follows logStatus.
    quiet();
    sent.length = 0;
    $('#log-on').click();
    const switched = [sent.map((m) => [m.type, m.key, m.value]), $('#log-on').checked, status()];
    onSetting({ type: 'setting', key: 'log', value: true, token: conn.token });
    check('logging: the switch sends setSetting log; "✓ Saved" only with the answer', [switched, status(), $('#log-on').checked, logs.on],
      [[[['setSetting', 'log', true]], true, ''], '✓ Saved', true, true]);
    quiet();
    onLogStatus({ type: 'logStatus', status: logStatus({ on: true, bytes: 2411724 }) });
    const writing = [flat('#log-status'), $('#log-status').classList.contains('bad')];
    onLogStatus({ type: 'logStatus', status: logStatus({ on: true, bytes: 0, error: 'can\'t make C:\\x: Access is denied.' }) });
    check('logging: the status line: writing to the file with its size; red with why when writing fails',
      [writing, flat('#log-status'), $('#log-status').classList.contains('bad')],
      [[`Writing to ${defaultFile} (2.3 MiB).`, false], 'grab can\'t write there: can\'t make C:\\x: Access is denied.', true]);
    onLogStatus({ type: 'logStatus', status: logStatus({ on: true, bytes: 0 }) });
    check('logging: nothing written yet', flat('#log-status'), `Writing to ${defaultFile} (nothing yet).`);
    sent.length = 0;
    $('#log-on').click();
    onSetting({ type: 'setting', key: 'log', value: false, token: conn.token, error: '[grab] log: the file is locked' });
    check('logging: off sends false; a refusal says Not saved and the switch shows what grab holds',
      [sent.map((m) => [m.type, m.key, m.value]), status(), $('#log-on').checked], [[['setSetting', 'log', false]], 'Not saved: [grab] log: the file is locked', false]);
    quiet();
    onSetting({ type: 'setting', key: 'log', value: true, token: conn.token });
    quiet();

    // Older files kept: a number saved as Connection's, -1 allowed and worded, 0 none; refusals.
    sent.length = 0;
    typeIn('#log-keep', '3');
    const typed = [$('#log-keep-set').classList.contains('pending'), sent.length, flat('#log-keep-set .unit')];
    const enter = press('Enter');
    const asked = sent.map((m) => JSON.stringify(m));
    onSetting({ type: 'setting', key: 'logKeep', value: 3, token: conn.token });
    check('logging: typing a count edits only (pending); Enter sends setSetting logKeep; "✓ Saved" with the answer; Default shows',
      [typed, enter, asked, status(), $('#log-keep').value, $('#log-keep-set .num-default').hidden, conn.values.logKeep],
      [[true, 0, 'files'], true, [JSON.stringify({ type: 'setSetting', key: 'logKeep', value: 3, token: conn.token })], '✓ Saved', '3', false, 3]);
    quiet();
    sent.length = 0;
    typeIn('#log-keep', '-1');
    const minus = flat('#log-keep-set .unit');
    $('#log-keep').blur();
    onSetting({ type: 'setting', key: 'logKeep', value: -1, token: conn.token });
    typeIn('#log-keep', '0');
    const zero = flat('#log-keep-set .unit');
    press('Enter');
    onSetting({ type: 'setting', key: 'logKeep', value: 0, token: conn.token });
    typeIn('#log-keep', '1');
    const one = flat('#log-keep-set .unit');
    press('Enter');
    onSetting({ type: 'setting', key: 'logKeep', value: 1, token: conn.token });
    check('logging: -1 (all of them) is allowed and said; leaving the box saves; 0 and 1 with their units',
      [sent.map((m) => [m.key, m.value]), minus, zero, one], [[['logKeep', -1], ['logKeep', 0], ['logKeep', 1]], 'files (all of them)', 'files', 'file']);
    quiet();
    const refused = [];
    for (const c of ['-2', '100', 'x', '1.5', '']) {
      sent.length = 0;
      typeIn('#log-keep', c);
      press('Enter');
      refused.push([c, $('#log-keep-why').hidden, $('#log-keep-why').textContent, sent.map((m) => [m.key, m.value])]);
    }
    const why = 'Type a whole number of older files from -1 (all of them) to 99; 0 keeps none.';
    check('logging: -2, 100, letters and a fraction are refused with the reason, nothing sent; blank is Default',
      refused, [['-2', false, why, []], ['100', false, why, []], ['x', false, why, []], ['1.5', false, why, []],
        ['', true, '', [['logKeep', null]]]]);
    onSetting({ type: 'setting', key: 'logKeep', value: null, token: conn.token });
    quiet();
    conn.values.logKeep = 2;
    renderConnection();
    sent.length = 0;
    $('#log-keep-set .num-default').click();
    onSetting({ type: 'setting', key: 'logKeep', value: null, token: conn.token });
    check('logging: Default sends null; the box is blank again with Default gone', [sent.map((m) => [m.key, m.value]), $('#log-keep').value,
      $('#log-keep-set .num-default').hidden, status()], [[['logKeep', null]], '', true, '✓ Saved']);
    quiet();

    // Choose…: the host's Save As dialog, its pick saved as logFile; the host's refusal under the
    // field; Default back to the default file; Open folder.
    sent.length = 0;
    $('#log-choose').click();
    check('logging: Choose… asks the host for a Save As dialog at the current file', sent.map((m) => JSON.stringify(m)),
      [JSON.stringify({ type: 'pickSaveFile', purpose: 'log', current: defaultFile })]);
    sent.length = 0;
    onFileSaved({ type: 'fileSaved', purpose: 'log', path: 'D:\\logs\\mine.log' });
    const picked = sent.map((m) => [m.type, m.key, m.value]);
    onSetting({ type: 'setting', key: 'logFile', value: null, token: conn.token, error: 'grab can\'t write there: Access is denied.' });
    check('logging: the pick is sent as setSetting logFile; the host\'s refusal says Not saved, why under the file, the default stays',
      [picked, status(), $('#log-file-why').hidden, $('#log-file-why').textContent, $('#log-file').textContent, $('#log-file-default').hidden],
      [[['setSetting', 'logFile', 'D:\\logs\\mine.log']], 'Not saved: grab can\'t write there: Access is denied.', false,
        'grab can\'t write there: Access is denied.', defaultFile, true]);
    quiet();
    onFileSaved({ type: 'fileSaved', purpose: 'dest', path: 'D:\\x' });
    onFileSaved({ type: 'fileSaved', purpose: 'log', path: '' });
    check('logging: another purpose or no path sends nothing', sent.length, 1);
    sent.length = 0;
    onFileSaved({ type: 'fileSaved', purpose: 'log', path: 'D:\\logs\\mine.log' });
    onSetting({ type: 'setting', key: 'logFile', value: 'D:\\logs\\mine.log', token: conn.token });
    onLogStatus({ type: 'logStatus', status: logStatus({ on: true, path: 'D:\\logs\\mine.log', folder: 'D:\\logs', bytes: 10 }) });
    check('logging: saved: the file shows with Default, why is gone, the names follow it (mine.1.log) and the status writes to it',
      [status(), $('#log-file').textContent, $('#log-file-default').hidden, $('#log-file-why').hidden, $('#log-rotated').textContent,
        $('#log-rotated-2').textContent, flat('#log-keep-panel').includes('grab.2.log'), flat('#log-clear-names'), flat('#log-status')],
      ['✓ Saved', 'D:\\logs\\mine.log', false, true, 'mine.1.log', 'mine.2.log', false,
        'mine.log and its older files (mine.1.log, …) in D:\\logs',
        'Writing to D:\\logs\\mine.log (10 B).']);
    quiet();
    sent.length = 0;
    $('#log-open').click();
    check('logging: Open folder asks the host for the log\'s folder', sent.map((m) => JSON.stringify(m)), [JSON.stringify({ type: 'openFolder', which: 'log' })]);
    sent.length = 0;
    $('#log-file-default').click();
    onSetting({ type: 'setting', key: 'logFile', value: null, token: conn.token });
    onLogStatus({ type: 'logStatus', status: logStatus({ on: true }) });
    check('logging: Default sends null; the default file again', [sent.map((m) => [m.type, m.key, m.value]), $('#log-file').textContent,
      $('#log-file-default').hidden, status()], [[['setSetting', 'logFile', null]], defaultFile, true, '✓ Saved']);
    quiet();

    // Clear logs: the question names what goes; Cancel sends nothing, OK sends clearLogs; the host's word.
    sent.length = 0;
    $('#log-clear').click();
    const asked2 = [$('#modal').hidden, $('#modal-title').textContent, flat('#modal-body'), $('#modal-ok').textContent,
      $('#modal-ok').classList.contains('danger')];
    $('#modal-cancel').click();
    const cancelled = [$('#modal').hidden, sent.length];
    $('#log-clear').click();
    $('#modal-ok').click();
    check('logging: Clear logs asks, naming the file, its older files and the folder; Cancel keeps them; OK sends clearLogs',
      [asked2, cancelled, $('#modal').hidden, sent.map((m) => JSON.stringify(m))],
      [[false, 'Clear grab\'s logs?', 'grab.log and its older files (grab.1.log, …) in C:\\Users\\u\\AppData\\Local\\grab\\logs will be deleted. ' +
        'Nothing else in that folder is touched. Logging goes on with a new file if it is on.', 'Clear logs', true],
        [true, 0], true, [JSON.stringify({ type: 'clearLogs' })]]);
    onLogsCleared({ type: 'logsCleared', deleted: 3, status: logStatus({ on: true, bytes: 0 }) });
    const cleared = [flat('#log-status'), $('#log-status').classList.contains('bad')];
    onLogsCleared({ type: 'logsCleared', deleted: 1, status: logStatus({ on: true }) });
    const clearedOne = flat('#log-status');
    onLogsCleared({ type: 'logsCleared', deleted: 0, status: logStatus({ on: true }) });
    const nothing = flat('#log-status');
    onLogsCleared({ type: 'logsCleared', deleted: 0, error: 'grab.1.log: The process cannot access the file', status: logStatus({ on: true }) });
    check('logging: what Clear did: how many files, nothing to clear, or why not (in red)',
      [cleared, clearedOne, nothing, flat('#log-status'), $('#log-status').classList.contains('bad')],
      [['Cleared: 3 files deleted.', false], 'Cleared: 1 file deleted.', 'Nothing to clear: there were no log files.',
        'Couldn\'t clear the logs: grab.1.log: The process cannot access the file', true]);
    // The next word from the host replaces it.
    onLogStatus({ type: 'logStatus', status: logStatus({ on: true, bytes: 120 }) });
    check('logging: the host\'s next status replaces Clear\'s word', flat('#log-status'), `Writing to ${defaultFile} (120 B).`);

    // A hand edit of grab.conf shows when Settings opens: "servers" carries [grab]'s values.
    takeConnection({ ...connWas.values, log: false, logFile: 'E:\\g.log', logKeep: 5, logStatus: logStatus({ path: 'E:\\g.log', folder: 'E:\\' }),
      builtin: connWas.builtin, autoRetry: connWas.autoRetry });
    check('logging: grab.conf\'s keys as the backend sends them', [$('#log-on').checked, $('#log-file').textContent, $('#log-file-default').hidden,
      $('#log-keep').value, flat('#log-status')], [false, 'E:\\g.log', false, '5', 'Off: nothing is written.']);

    // Find, by the words people use.
    const found = (text) => findSettings(text).map((s) => s.id);
    check('logging: Find reaches the log, its rotation and Clear logs',
      [found('log')[0], found('log file')[0], found('debug')[0], found('rotation')[0], found('older files')[0], found('clear logs')[0],
        found('erase')[0], found('log_keep')[0]],
      ['log-panel', 'log-panel', 'log-panel', 'log-keep-panel', 'log-keep-panel', 'log-clear-panel', 'log-clear-panel', 'log-keep-panel']);

    // The least window (744 × 560 inside): the page fits its width; the path is cut with …, whole in its tooltip.
    {
      const bodyWas = [document.body.style.width, document.body.style.height];
      document.body.style.width = '744px';
      document.body.style.height = '560px';
      takeConnection({ ...connWas.values, log: true, logFile: 'C:\\Users\\somebody\\AppData\\Local\\a long folder name\\another\\grab-gui-window.log',
        logKeep: null, logStatus: logStatus(), builtin: connWas.builtin, autoRetry: connWas.autoRetry });
      showSettingsPage('logging');
      const page = $('#page-logging');
      const right = page.getBoundingClientRect().right;
      const fit = [page.scrollWidth <= page.clientWidth,
        [...page.querySelectorAll('.setting, .setting-row')].every((x) => x.getBoundingClientRect().right <= right + 0.5),
        $('#log-file').scrollWidth > $('#log-file').clientWidth, $('#log-file').title.endsWith('grab-gui-window.log')];
      check('logging: at the least window the page fits its width; a long path is cut with … and whole in its tooltip', fit, [true, true, true, true]);
      document.body.style.width = bodyWas[0];
      document.body.style.height = bodyWas[1];
    }

    takeConnection({ ...connWas.values, log: false, logFile: null, logKeep: null, logStatus: logStatus(), builtin: connWas.builtin,
      autoRetry: connWas.autoRetry });
    settings.asked.clear();
    showSettingsPage('servers');
    closeSettings();
    sent.length = 0;
  }

  // ---- Settings → Language, Updates and About (SETTINGS.md 3.7, 3.8, 3.10, chunk 5) -----------------
  // Language: a greyed list with English only; nothing is sent or saved. Updates: the Last checked line
  // from init's `updates` and again from "updateStatus" (never, the newest, a newer one, a check that got
  // no answer in red, in the window's date format), What's new asked of the backend by name, the privacy
  // line, Check now as before. About: last in the list and set apart; the version, the author, the three
  // links sent by name only (never an address), Copy version info and its answer, the licences asked by
  // name and shown as text in a dialog, the settings and log folders with Open folder; Find's words; the
  // least window.
  {
    settings.asked.clear();
    const flat = (sel) => $(sel).textContent.replace(/\s+/g, ' ').trim();
    const sentNow = () => sent.map((m) => JSON.stringify(m));
    const token = (name, prop = 'color') => {
      const probe = document.createElement('span');
      probe.style[prop] = `var(--${name})`;
      document.body.append(probe);
      const c = getComputedStyle(probe)[prop];
      probe.remove();
      return c;
    };
    const updatesWas = { ...updates };
    const aboutWas = { ...about, copied: null, copiedTimer: 0 };
    const formatsWas = { date: formats.date, locale: formats.locale };
    const logStatusWas = { ...logs.status };
    const noCheck = { last: 0, latest: '', newer: false, page: false, failed: 0, error: '' };
    const at = 1764500700; // a check's time; the page writes it in this PC's time zone
    const when = fmtDate(at, false, 'iso');
    const build = { version: '0.28.0', arch: 'x64', debug: false, author: 'Giorgi Apriashvili', windows: 'Windows 11 Enterprise 24H2 (26100.2314)',
      webview2: '131.0.2903.86', libssh2: '1.11.2_DEV (6e7b207)', openssl: '3.5.9', settingsFolder: 'C:\\Users\\u\\AppData\\Roaming\\grab' };
    const initWith = (over) => onInit({ type: 'init', version: '0.28.0', remotes: state.remotes, remote: state.remote, destinations: {},
      theme: state.theme, ...over });

    // The categories: Language after Interface, About last and set apart by a line.
    openSettings(false, 'language');
    const tabIds = [...$('#settings-tabs').querySelectorAll('[role=tab]')].map((t) => t.dataset.page);
    check('chunk 5: Language comes after Interface, About last, set apart from the others by a line above it',
      [tabIds.slice(tabIds.indexOf('interface'), tabIds.indexOf('interface') + 2), tabIds[tabIds.length - 1], SETTINGS_PAGES[SETTINGS_PAGES.length - 1].id,
        parseFloat(getComputedStyle($('#tab-about')).marginTop) > parseFloat(getComputedStyle($('#tab-logging')).marginTop),
        getComputedStyle($('#tab-about'), '::after').borderTopWidth, getComputedStyle($('#tab-about'), '::after').borderTopColor === token('line')],
      [['interface', 'language'], 'about', 'about', true, '1px', true]);

    // Language: greyed, English only, the plain line; nothing to send.
    sent.length = 0;
    $('#language-set').dispatchEvent(new Event('change', { bubbles: true }));
    check('language: a greyed list with English only, described by its line; nothing is sent',
      [$('#page-language').hidden, $('#page-language').getAttribute('role'), $('#page-language-title').textContent, $('#language-set').disabled,
        [...$('#language-set').options].map((o) => [o.value, o.textContent, o.selected]), getComputedStyle($('#language-set')).opacity,
        $('#language-set').getAttribute('aria-describedby'), $(`label[for="language-set"]`).textContent, flat('#language-hint'), sent.length,
        document.documentElement.lang],
      [false, 'tabpanel', 'Language', true, [['en', 'English', true]], '0.6', 'language-hint', 'Language',
        'grab is in English only for now. More languages may come later; until then there is nothing to choose here, and nothing is saved.',
        0, 'en']);

    // Updates: the last check's line.
    showSettingsPage('updates');
    takeUpdates(noCheck);
    check('updates: never checked: the line says so; no failed line; What\'s new opens the releases',
      [flat('#update-last'), $('#update-last').getAttribute('role'), $('#update-failed').hidden, $('#update-notes').textContent, flat('#update-notes-hint')],
      ['Never checked.', 'status', true, 'Release notes',
        'Opens grab\'s releases on GitHub in your browser: what changed in each version, and the files to install one by hand.']);
    initWith({ updates: { ...noCheck, last: at, latest: '0.28.0', page: true }, about: build });
    check('updates: init brings the last check: when (ISO, this PC\'s time) and that this is the newest release',
      [/^\d{4}-\d\d-\d\d \d\d:\d\d$/.test(when), flat('#update-last'), $('#update-failed').hidden, $('#update-notes').textContent, flat('#update-notes-hint')],
      [true, `Last checked ${when} · grab 0.28.0 is the newest release.`, true, 'Release notes for grab 0.28.0',
        'Opens grab 0.28.0\'s page on GitHub in your browser: what changed, and the files to install it by hand.']);
    takeUpdates({ ...noCheck, last: at + 60, latest: '0.29.0', newer: true, page: true });
    check('updates: "updateStatus" after a check (the daily one\'s too) moves the line: a newer release is available',
      [flat('#update-last'), $('#update-notes').textContent],
      [`Last checked ${fmtDate(at + 60, false, 'iso')} · grab 0.29.0 is available.`, 'Release notes for grab 0.29.0']);
    takeUpdates({ failed: at + 3600, error: 'could not read the latest release: could not reach api.github.com (timed out)' });
    check('updates: a check since then that failed: when and why, in red, under the last one that got its answer',
      [flat('#update-last'), $('#update-failed').hidden, flat('#update-failed'), getComputedStyle($('#update-failed')).color === token('danger')],
      [`Last checked ${fmtDate(at + 60, false, 'iso')} · grab 0.29.0 is available.`, false,
        `The check on ${fmtDate(at + 3600, false, 'iso')} failed: could not read the latest release: could not reach api.github.com (timed out)`, true]);
    takeUpdates({ ...noCheck, failed: at + 3600, error: '' });
    const failedBare = [flat('#update-last'), flat('#update-failed')];
    takeUpdates({ last: at + 7200, latest: '0.29.0', newer: true, page: true, failed: 0, error: '' });
    check('updates: ... also before any check got one; the next answer takes the red line away',
      [failedBare, flat('#update-last'), $('#update-failed').hidden, $('#update-failed').textContent],
      [['Never checked.', `The check on ${fmtDate(at + 3600, false, 'iso')} failed.`],
        `Last checked ${fmtDate(at + 7200, false, 'iso')} · grab 0.29.0 is available.`, true, '']);
    takeUpdates({ latest: '', newer: false, page: false });
    const noLatest = [flat('#update-last'), $('#update-notes').textContent];
    takeUpdates({ latest: '0.29.0', newer: true, page: false });
    check('updates: no release known: only when; a release whose page isn\'t grab\'s own: What\'s new opens the releases',
      [noLatest, flat('#update-last'), $('#update-notes').textContent, flat('#update-notes-hint').startsWith('Opens grab\'s releases on GitHub')],
      [[`Last checked ${fmtDate(at + 7200, false, 'iso')}.`, 'Release notes'], `Last checked ${fmtDate(at + 7200, false, 'iso')} · grab 0.29.0 is available.`,
        'Release notes', true]);
    const held = JSON.stringify(updates);
    takeUpdates({ last: 'soon', latest: 5, newer: 'yes', page: 1, failed: null, error: {} });
    takeUpdates(null);
    takeUpdates('x');
    check('updates: a word of the wrong kind changes nothing', JSON.stringify(updates), held);
    takeUpdates({ last: at, latest: '0.28.0', newer: false, page: true, failed: at + 5, error: 'x\u202Ey' });
    check('updates: the failure\'s words show a hidden direction mark', flat('#update-failed').endsWith('failed: x⟨U+202E⟩y'), true);
    takeUpdates({ failed: 0, error: '' });
    // Like Windows: the line follows the window's date format, at once.
    formats.locale = { shortDate: 'dd.MM.yyyy', shortTime: 'HH:mm', longTime: 'HH:mm:ss' };
    formats.date = 'windows';
    applyFormats();
    const d = new Date(at * 1000);
    const likeWindows = flat('#update-last');
    formats.date = formatsWas.date;
    formats.locale = formatsWas.locale;
    applyFormats();
    check('updates: the line is written in the window\'s date format, and again when that changes',
      [likeWindows, flat('#update-last')],
      [`Last checked ${pad2(d.getDate())}.${pad2(d.getMonth() + 1)}.${d.getFullYear()} ${pad2(d.getHours())}:${pad2(d.getMinutes())} · grab 0.28.0 is the newest release.`,
        `Last checked ${fmtDate(at)} · grab 0.28.0 is the newest release.`]);

    // What's new, the hint and the privacy line; Check now as before.
    sent.length = 0;
    $('#update-notes').click();
    check('updates: What\'s new asks the backend by name: no address leaves the page', sentNow(), [JSON.stringify({ type: 'openLink', which: 'whatsNew' })]);
    check('updates: the switch says when grab checks: at its start and while it stays open; the grab command only when asked',
      [$('#update-auto').getAttribute('aria-describedby'), ['when it starts', 'while it stays open or works in the tray', 'a day after the last check',
        'grab update --check'].map((w) => flat('#update-hint').includes(w)), $('#update-auto').closest('label').title],
      ['update-hint', [true, true, true, true], 'Ask GitHub for the latest release once a day: when grab starts, and while it stays open']);
    check('updates: the privacy line says what a check sends: one request to GitHub through curl.exe, nothing about you',
      [flat('#update-privacy-panel .section-title'), ['one request to GitHub (api.github.com)', 'curl.exe', 'GitHub sees your IP address',
        'grab sends nothing about you, your servers or your files'].map((w) => flat('#update-privacy').includes(w))],
      ['Privacy', [true, true, true, true]]);
    check('updates: the page holds the switch with its line, What\'s new and Privacy',
      [...$('#page-updates').querySelectorAll(':scope > section.setting')].map((x) => x.id), ['updates-panel', 'whats-new-panel', 'update-privacy-panel']);
    sent.length = 0;
    $('#update-now').click();
    const checking = [sentNow(), $('#update-now').disabled, flat('#update-result')];
    onUpdateChecked({ type: 'updateChecked', ok: true, available: false, text: 'grab 0.28.0 is up to date' });
    takeUpdates({ last: at + 9000, latest: '0.28.0', newer: false, page: true, failed: 0, error: '' });
    check('updates: Check now asks, then shows its answer beside the button and the new time in the line',
      [checking, $('#update-now').disabled, flat('#update-result'), flat('#update-last')],
      [[[JSON.stringify({ type: 'updateCheckNow' })], true, 'Checking…'], false, 'grab 0.28.0 is up to date',
        `Last checked ${fmtDate(at + 9000)} · grab 0.28.0 is the newest release.`]);
    $('#update-result').textContent = '';

    // "Later" on the banner hides the release it was pressed for, not the next one: the daily check
    // can find a newer release while the window stays open. Check now finding one shows it again.
    {
      const ub = $('#update-banner');
      const laterWas = state.updateLater;
      const offer = (version) => { state.update = { state: 'available', version, page: '', completing: false }; renderUpdate(); return ub.hidden; };
      state.updateLater = '';
      const first = offer('0.28.0');
      ub.querySelector('[data-act="later"]').click();
      const afterLater = ub.hidden;
      const same = offer('0.28.0');
      const newer = offer('0.29.0');
      const text = flat('#update-banner .text');
      const back = offer('0.28.0');
      onUpdateChecked({ type: 'updateChecked', ok: true, available: true, text: 'grab 0.28.0 is available' });
      check('update: Later hides that release until grab starts again; a newer one shows, and so does Check now finding one',
        [first, afterLater, same, newer, text, back, ub.hidden], [false, true, true, false, 'grab 0.29.0 is available', true, false]);
      state.update = { state: '' };
      state.updateLater = laterWas;
      renderUpdate();
      $('#update-result').className = 'muted';
      $('#update-result').textContent = '';
    }

    // About: what this build is.
    showSettingsPage('about');
    check('about: the last category\'s page: grab and its version, what it is, who made it',
      [$('#page-about').hidden, $('#page-about').getAttribute('role'), $('#page-about-title').textContent,
        [...$('#page-about').querySelectorAll(':scope > section.setting')].map((x) => x.id), flat('.about-name'), $('#about-debug').textContent,
        [...$('#about-panel').querySelectorAll('.about-line')].map((x) => x.textContent.replace(/\s+/g, ' ').trim())],
      [false, 'tabpanel', 'About', ['about-panel', 'version-panel', 'licences-panel', 'about-folders-panel'], 'grab 0.28.0', '',
        ['Fetch a file or folder from a Linux server by name.', 'by Giorgi Apriashvili']]);
    check('about: the version info as the backend names it: grab, Windows, the WebView2 Runtime, libssh2 and OpenSSL',
      [...$('#version-panel dl').children].map((x) => x.textContent),
      ['grab', '0.28.0 (x64)', 'Windows', 'Windows 11 Enterprise 24H2 (26100.2314)', 'WebView2 Runtime', '131.0.2903.86', 'Built with',
        'libssh2 1.11.2_DEV (6e7b207), OpenSSL 3.5.9']);
    takeAbout({ debug: true, webview2: '', windows: '' });
    const debugBuild = [flat('.about-name'), $('#about-grab').textContent, $('#about-webview2').textContent, $('#about-windows').textContent];
    takeAbout({ version: 7, debug: 'no', webview2: null });
    const wrongKinds = [$('#about-version').textContent, $('#about-debug').textContent];
    takeAbout(build);
    check('about: a debug build says so; what the backend doesn\'t know is "not known"; a word of the wrong kind changes nothing',
      [debugBuild, wrongKinds, flat('.about-name'), $('#about-webview2').textContent],
      [['grab 0.28.0 (debug build)', '0.28.0 (x64, debug build)', 'not known', 'not known'], ['0.28.0', ' (debug build)'], 'grab 0.28.0', '131.0.2903.86']);

    // The links: by name only; the page holds no address to open and sends none.
    sent.length = 0;
    for (const b of $('#about-links').querySelectorAll('button')) b.click();
    check('about: GitHub, Releases and Issues each ask the backend by name', [[...$('#about-links').querySelectorAll('button')].map((b) => b.textContent), sentNow()],
      [['GitHub', 'Releases', 'Issues'], ['repo', 'releases', 'issues'].map((which) => JSON.stringify({ type: 'openLink', which }))]);
    sent.length = 0;
    const repo = $('#about-links [data-link="repo"]');
    for (const bad of ['https://evil.example/', 'file:///C:/Windows/System32/calc.exe', 'Repo', 'toString', '']) {
      repo.dataset.link = bad;
      repo.click();
      openLink(bad);
    }
    repo.dataset.link = 'repo';
    check('about: nothing but the four names is ever sent: an address or another name sends nothing; the page has no web link of its own',
      [sent.length, LINKS, document.querySelectorAll('#page-about a, #page-updates a, #page-language a').length], [0, ['repo', 'releases', 'issues', 'whatsNew'], 0]);

    // Copy version info: the backend composes and copies the line; its answer shows for a moment.
    sent.length = 0;
    $('#about-copy').click();
    const copyAsked = [sentNow(), $('#about-copied').textContent];
    onVersionInfoCopied({ type: 'versionInfoCopied', ok: true, text: 'grab 0.28.0 (x64) · Windows 11 Enterprise 24H2 (26100.2314)' });
    const copied = [$('#about-copied').textContent, $('#about-copied').className, getComputedStyle($('#about-copied')).color === token('ok'),
      $('#about-copied').getAttribute('role')];
    await new Promise((r) => setTimeout(r, SAVED_MS + 200));
    const copiedGone = $('#about-copied').textContent;
    onVersionInfoCopied({ type: 'versionInfoCopied', ok: false, text: '' });
    check('about: Copy version info sends copyVersionInfo with no text of the page\'s; "✓ Copied" with the answer, gone after a moment; a busy clipboard is said in red',
      [copyAsked, copied, copiedGone, $('#about-copied').textContent, $('#about-copied').className],
      [[[JSON.stringify({ type: 'copyVersionInfo' })], ''], ['✓ Copied', 'good', true, 'status'], '',
        'Not copied: another program holds the clipboard; try again.', 'bad']);
    clearTimeout(about.copiedTimer);
    about.copied = null;
    renderAbout();

    // The licences: asked by name, shown as text.
    check('about: grab\'s licence and the three notices that ship, each with Show',
      [...$('#licence-list').children].map((li) => [...li.children].map((x) => (x.tagName === 'BUTTON' ? `${x.dataset.licence}:${x.textContent}:${x.getAttribute('aria-label')}` : x.textContent))),
      [['grab', 'MIT License', 'grab:Show:Show grab\'s licence'], ['libssh2', 'BSD 3-Clause License', 'libssh2:Show:Show libssh2\'s licence'],
        ['OpenSSL', 'Apache License 2.0', 'openssl:Show:Show OpenSSL\'s licence'], ['rclone', 'MIT License', 'rclone:Show:Show rclone\'s licence']]);
    sent.length = 0;
    for (const b of $('#licence-list').querySelectorAll('button')) b.click();
    const licAsked = sentNow();
    const wasModal = $('#modal').hidden;
    $('#licence-list [data-licence="openssl"]').focus();
    onLicence({ type: 'licence', which: 'openssl', text: '\r\n   Apache License\r\n<b onclick="x">bold</b> & "quoted"\r\n' });
    const pre = $('#modal-body pre.licence-text');
    const shownLicence = [$('#modal').hidden, $('#modal-title').textContent, pre && pre.textContent, pre && pre.children.length,
      pre && getComputedStyle(pre).whiteSpace, pre && getComputedStyle(pre).overflowY, $('#modal-ok').textContent, $('#modal-cancel').hidden,
      $('#modal .modal').classList.contains('wide'), document.activeElement.id];
    $('#modal-ok').click();
    check('about: each Show asks for its licence by name; the text shows in a dialog as written (never as markup), scrolling in its box, with Close',
      [licAsked, wasModal, shownLicence, $('#modal').hidden, document.activeElement.dataset.licence],
      [['grab', 'libssh2', 'openssl', 'rclone'].map((which) => JSON.stringify({ type: 'licence', which })), true,
        [false, 'OpenSSL: Apache License 2.0', '\n   Apache License\n<b onclick="x">bold</b> & "quoted"\n', 0, 'pre-wrap', 'auto', 'Close', true, true, 'modal-ok'],
        true, 'openssl']);
    onLicence({ type: 'licence', which: 'evil', text: 'x' });
    onLicence({ type: 'licence', which: 'toString', text: 'x' });
    onLicence({ type: 'licence', which: 'grab' });
    onLicence({ type: 'licence', which: 'grab', text: 5 });
    const noDialog = $('#modal').hidden;
    sent.length = 0;
    const lic = $('#licence-list [data-licence="grab"]');
    lic.dataset.licence = 'toString';
    lic.click();
    lic.dataset.licence = 'grab';
    onLicence({ type: 'licence', which: 'grab', text: 'MIT License\n\nCopyright (c) 2026 Giorgi Apriashvili\n' });
    check('about: a licence grab doesn\'t have, or one without text, opens nothing, and no other name is asked for; grab\'s own opens',
      [noDialog, sent.length, $('#modal').hidden, $('#modal-title').textContent, $('#modal-body pre').textContent.startsWith('MIT License')],
      [true, 0, false, 'grab: MIT License', true]);
    document.dispatchEvent(new KeyboardEvent('keydown', { key: 'Escape', bubbles: true, cancelable: true }));
    check('about: Esc closes the licence; Settings stays on About', [$('#modal').hidden, settings.open, settings.page], [true, true, 'about']);
    check('about: the licences\' line says what each is for and that the notices ship beside the programs',
      ['MIT License', 'libssh2 and OpenSSL are built into it', 'rclone\'s file-name tables', 'LICENSE and the licenses folder']
        .map((w) => flat('#licences-panel .hint').includes(w)), [true, true, true, true]);

    // The folders: the settings' from init, the log's as Logging has it; Open folder asks the backend.
    onLogStatus({ type: 'logStatus', status: { ...logStatusWas, folder: 'C:\\Users\\u\\AppData\\Local\\grab\\logs' } });
    sent.length = 0;
    $('#about-open-settings').click();
    $('#about-open-log').click();
    check('about: the settings and log folders, each whole in its tooltip, with Open folder asking the backend by name',
      [$('#about-settings-folder').textContent, $('#about-settings-folder').title, $('#about-log-folder').textContent, $('#about-log-folder').title,
        $('#about-open-settings').disabled, $('#about-open-log').disabled, sentNow()],
      ['C:\\Users\\u\\AppData\\Roaming\\grab', 'C:\\Users\\u\\AppData\\Roaming\\grab', 'C:\\Users\\u\\AppData\\Local\\grab\\logs',
        'C:\\Users\\u\\AppData\\Local\\grab\\logs', false, false,
        [JSON.stringify({ type: 'openFolder', which: 'settings' }), JSON.stringify({ type: 'openFolder', which: 'log' })]]);
    // Both read "Open folder": each is named by its row too, so a screen reader tells them apart.
    const named = (id) => ($(id).getAttribute('aria-labelledby') || '').split(' ').filter(Boolean)
      .map((n) => document.getElementById(n)?.textContent.trim()).join(' ');
    check('about: the two Open folder buttons have their own names, the row\'s after the visible words',
      [named('#about-open-settings'), named('#about-open-log')], ['Open folder Settings', 'Open folder Log']);
    onLogStatus({ type: 'logStatus', status: { ...logStatusWas, folder: 'D:\\logs' } });
    const moved = $('#about-log-folder').textContent;
    onLogStatus({ type: 'logStatus', status: { ...logStatusWas, folder: '' } });
    takeAbout({ settingsFolder: '' });
    check('about: the log folder follows Logging\'s file; a folder the backend didn\'t name is "not known" with Open folder greyed',
      [moved, $('#about-log-folder').textContent, $('#about-open-log').disabled, $('#about-settings-folder').textContent, $('#about-open-settings').disabled],
      ['D:\\logs', 'not known', true, 'not known', true]);
    takeAbout(build);

    // Find, by the words people use.
    const found = (text) => findSettings(text).map((s) => s.id);
    check('chunk 5: Find reaches Language, the last check, What\'s new, Privacy and About\'s parts',
      [found('language')[0], found('english')[0], found('translation')[0], found('last checked')[0], found('what\'s new')[0], found('release notes')[0],
        found('changelog')[0], found('privacy')[0], found('ip address')[0], found('telemetry')[0], found('about')[0], found('author')[0],
        found('issues')[0], found('report a problem')[0], found('version info')[0], found('copy version')[0], found('webview2')[0], found('licence')[0],
        found('license')[0], found('apache')[0], found('settings folder')[0], found('log folder')[0]],
      ['language-panel', 'language-panel', 'language-panel', 'updates-panel', 'whats-new-panel', 'whats-new-panel', 'whats-new-panel',
        'update-privacy-panel', 'update-privacy-panel', 'update-privacy-panel', 'about-panel', 'about-panel', 'about-panel', 'about-panel',
        'version-panel', 'version-panel', 'version-panel', 'licences-panel', 'licences-panel', 'licences-panel', 'about-folders-panel',
        'about-folders-panel']);
    $('#find-setting').focus();
    $('#find-setting').value = 'licences';
    $('#find-setting').dispatchEvent(new Event('input', { bubbles: true }));
    $('#find-setting').dispatchEvent(new KeyboardEvent('keydown', { key: 'Enter', bubbles: true, cancelable: true }));
    const openedLicences = [settings.page, $('#licences-panel').classList.contains('found'), document.activeElement.dataset.licence];
    $('#find-setting').focus();
    $('#find-setting').value = 'language';
    $('#find-setting').dispatchEvent(new Event('input', { bubbles: true }));
    $('#find-setting').dispatchEvent(new KeyboardEvent('keydown', { key: 'Enter', bubbles: true, cancelable: true }));
    check('chunk 5: a match opens its page and outlines it; Language, with nothing to change, keeps the focus where it was',
      [openedLicences, settings.page, $('#language-panel').classList.contains('found'), $('#page-language').contains(document.activeElement)],
      [['about', true, 'grab'], 'language', true, false]);
    clearTimeout(settings.foundTimer);
    for (const x of document.querySelectorAll('#settings-view .found')) x.classList.remove('found');

    // The least window (744 × 560 inside): the three pages fit their width; long words wrap, a long folder is cut with ….
    {
      const bodyWas = [document.body.style.width, document.body.style.height];
      document.body.style.width = '744px';
      document.body.style.height = '560px';
      takeUpdates({ last: at, latest: '0.28.0', newer: false, page: true, failed: at + 5,
        error: 'could not read the latest release: could not reach api.github.com (timed out) at every try; check the internet connection and try again, or get grab from https://github.com/Giorgi-Apriashvili/grab/releases' });
      $('#update-result').textContent = 'Could not check: could not read the latest release';
      takeAbout({ ...build, debug: true, settingsFolder: 'C:\\Users\\somebody with a long name\\AppData\\Roaming\\a long folder name\\another one\\grab-settings-here' });
      const fit = [];
      for (const p of ['language', 'updates', 'about']) {
        showSettingsPage(p);
        const page = $(`#page-${p}`);
        const right = page.getBoundingClientRect().right;
        fit.push([p, page.scrollWidth <= page.clientWidth,
          [...page.querySelectorAll('.setting, .setting-row, .hint, dl, ul, button')].every((x) => x.hidden || x.getBoundingClientRect().right <= right + 0.5)]);
      }
      check('chunk 5: at the least window Language, Updates and About fit their width', fit, [['language', true, true], ['updates', true, true], ['about', true, true]]);
      check('chunk 5: ... a long settings folder is cut with … and whole in its tooltip, its Open folder still beside it',
        [$('#about-settings-folder').scrollWidth > $('#about-settings-folder').clientWidth, $('#about-settings-folder').title.endsWith('grab-settings-here'),
          Math.abs($('#about-open-settings').getBoundingClientRect().top - $('#about-settings-folder').getBoundingClientRect().top) < 12],
        [true, true, true]);
      document.body.style.width = bodyWas[0];
      document.body.style.height = bodyWas[1];
      $('#update-result').textContent = '';
    }

    Object.assign(updates, updatesWas);
    Object.assign(about, aboutWas);
    logs.status = logStatusWas;
    renderLog();
    renderUpdates();
    settings.asked.clear();
    showSettingsPage('servers');
    closeSettings();
    sent.length = 0;
  }

  // ---- drops from Explorer (UPLOADS.md 5.10, chunk 4) ---------------------------------------------
  // Every drag is kept from navigating the window; over Browse the overlay says where a drop goes
  // (the folder row under the pointer, else the folder open), Browse's refusals and the places
  // outside it say why; text shows nothing, a link is refused; the overlay goes with a drop, the
  // drag leaving or cancelled (dragleave at 0,0), Escape and dragovers stopping; a drop posts its
  // Files beside "uploadDrop" for the same dialog as Upload files here…, never a file WebView2
  // couldn't get (it ends the page for one).
  {
    const b = state.browse;
    const browseWas = { ...b };
    const hitsWas = state.hits;
    const remotesWas = state.remotes;
    const remoteWas = state.remote;
    const reset = () => {
      Object.assign(b, { server: 'Main', path: '/srv', top: false, under: null, loading: false, error: '', uploadable: true,
        severalRoots: false, crumbs: [{ name: 'srv', path: '/srv' }] });
      state.hits = [{ name: 'tv', path: '/srv/tv', dir: true, remote: 'Main' }, { name: 'a.txt', path: '/srv/a.txt', remote: 'Main', size: 3 }];
      renderRows();
    };
    state.remotes = [{ name: 'Main', host: 'h', user: 'u' }];
    state.remote = 'Main';
    setPicks([]);
    state.cursor = -1;
    reset();
    // A drag made by a page has no entries behind its files; Explorer's files and folders have.
    const realEntry = DataTransferItem.prototype.webkitGetAsEntry;
    DataTransferItem.prototype.webkitGetAsEntry = function entry() {
      if (this.kind !== 'file') return null;
      return this.getAsFile().name.startsWith('zipped') ? null : { isFile: true, isDirectory: false };
    };
    const posted = [];
    const realPost = postWithObjects;
    // eslint-disable-next-line no-global-assign
    postWithObjects = (m, o) => { posted.push([m, [...o].map((f) => f.name)]); return true; };
    const dragOf = (...names) => {
      const dt = new DataTransfer();
      for (const n of names) dt.items.add(new File(['abc'], n));
      return dt;
    };
    const textDrag = () => {
      const dt = new DataTransfer();
      dt.items.add('some words', 'text/plain');
      return dt;
    };
    // A link from a page in Edge, as WebView2 shows it (seen live, UPLOADS.md chunk 4 fix): text,
    // its URL and its HTML, no file (Edge marks the .url it offers for Chromium to ignore).
    const linkDrag = () => {
      const dt = new DataTransfer();
      dt.items.add('https://example.com/', 'text/plain');
      dt.items.add('https://example.com/', 'text/uri-list');
      dt.items.add('<a href="https://example.com/">up-link</a>', 'text/html');
      return dt;
    };
    // A page's address dragged from Edge's address bar: text, the URL, and the .url shortcut
    // WebView2 saved for the drop (in its temp folder), named .download.
    const addressDrag = () => {
      const dt = new DataTransfer();
      dt.items.add('file:///C:/x/up-link.html', 'text/plain');
      dt.items.add('file:///C:/x/up-link.html', 'text/uri-list');
      dt.items.add(new File(['[InternetShortcut]\r\nURL=file:///C:/x/up-link.html\r\n'], 'up-link.download'));
      return dt;
    };
    // An Internet shortcut of the user's own dragged from Explorer (first of `more` files): WebView2
    // reads its URL into the drag, as text and a text/uri-list.
    const shortcutDrag = (...more) => {
      const dt = new DataTransfer();
      dt.items.add('https://example.org/', 'text/plain');
      dt.items.add('https://example.org/', 'text/uri-list');
      for (const n of ['kept.url', ...more]) dt.items.add(new File(['abc'], n));
      return dt;
    };
    const inside = (el) => {
      const r = el.getBoundingClientRect();
      return { clientX: r.x + Math.min(20, r.width / 2), clientY: r.y + Math.min(10, r.height / 2) };
    };
    const fire = (el, type, dt, where = inside(el)) => {
      const ev = new DragEvent(type, { dataTransfer: dt, bubbles: true, cancelable: true, ...where });
      el.dispatchEvent(ev);
      return ev;
    };
    const overlay = () => ({ shown: !$('#drop-overlay').hidden, text: $('#drop-overlay').textContent,
      refused: $('#drop-overlay').classList.contains('refused'), marked: [...document.querySelectorAll('#rows .row.drop-target')].map((r) => Number(r.dataset.i)) });
    const rowEl = (i) => document.querySelector(`#rows .row[data-i="${i}"]`);
    const said = () => (state.flash && state.flash.until > Date.now() ? state.flash.text : '');
    const quiet = () => { state.flash = null; posted.length = 0; sent.length = 0; endDropOverlay(); };

    // Never the browser's own handling: every dragover and drop is taken, whatever is dragged and
    // wherever it is (the drops here go where none is taken: nothing is posted), but text or a link
    // over a text field, which goes in (or moves) as it always did.
    for (const [what, drag] of [['files', () => dragOf('a.txt')], ['text', textDrag], ['a link', linkDrag]]) {
      quiet();
      const evs = [fire($('#results'), 'dragenter', drag()), fire(document.body, 'dragover', drag()), fire($('#queue'), 'dragover', drag()),
        fire($('#query'), 'dragover', drag()), fire($('#queue'), 'drop', drag())];
      check(`drops: ${what}: dragenter, dragover and drop never left to the browser (text, a link: but over the search box)`, evs.map((e) => e.defaultPrevented),
        [true, true, true, what === 'files', true]);
      check(`drops: ${what}: nothing posted or sent`, [posted.length, sent.length], [0, 0]);
    }
    quiet();
    check('drops: text into the search box or path bar: the field’s own (dragover, drop)',
      [fire($('#query'), 'dragover', textDrag()), fire($('#query'), 'drop', textDrag()), fire($('#address'), 'drop', textDrag())].map((e) => e.defaultPrevented),
      [false, false, false]);
    check('drops: text or a link on a checkbox: still taken',
      [fire($('#select-all'), 'dragover', textDrag()), fire($('#select-all'), 'drop', textDrag()), fire($('#select-all'), 'drop', linkDrag())].map((e) => e.defaultPrevented),
      [true, true, true]);
    check('drops: files over the search box: still taken', fire($('#query'), 'dragover', dragOf('a.txt')).defaultPrevented, true);
    quiet();
    check('drops: a link over the search box: goes in as its URL (dragover, drop)',
      [fire($('#query'), 'dragover', linkDrag()), fire($('#query'), 'drop', linkDrag())].map((e) => e.defaultPrevented), [false, false]);
    // Text that reads as a URL: Chromium adds a text/uri-list to it (seen live, Edge 158), so it
    // looks like a link; a text field still takes it.
    const urlText = (text, uri) => {
      const dt = new DataTransfer();
      dt.items.add(text, 'text/plain');
      dt.items.add(uri, 'text/uri-list');
      return dt;
    };
    check('drops: a path read as a URL into the path bar or the key field: the field’s own (dragover, drop)',
      [fire($('#address'), 'dragover', urlText('Main:/srv/tv', 'main:/srv/tv')), fire($('#address'), 'drop', urlText('Main:/srv/tv', 'main:/srv/tv')),
        fire($('#f-key'), 'dragover', urlText('C:\\Users\\you\\.ssh\\id_ed25519', 'file:///C:/Users/you/.ssh/id_ed25519')),
        fire($('#f-key'), 'drop', urlText('C:\\Users\\you\\.ssh\\id_ed25519', 'file:///C:/Users/you/.ssh/id_ed25519'))].map((e) => e.defaultPrevented),
      [false, false, false, false]);
    check('drops: ... no overlay, nothing posted, sent or said', [overlay().shown, posted.length, sent.length, said()], [false, 0, 0, '']);
    quiet();

    // Where a drop goes.
    fire($('#results'), 'dragover', dragOf('a.txt'));
    check('drops: over Browse: the folder open', overlay(), { shown: true, text: 'Drop to upload to Main:/srv', refused: false, marked: [] });
    fire(rowEl(0), 'dragover', dragOf('a.txt'));
    check('drops: over a folder row: that folder, the row highlighted', overlay(), { shown: true, text: 'Drop to upload to Main:/srv/tv', refused: false, marked: [0] });
    fire(rowEl(1), 'dragover', dragOf('a.txt'));
    check('drops: over a file row: the folder open', overlay(), { shown: true, text: 'Drop to upload to Main:/srv', refused: false, marked: [] });
    const r = $('#drop-overlay').getBoundingClientRect();
    const list = $('#results').getBoundingClientRect();
    check('drops: the overlay covers the list', [r.x, r.y, r.width, r.height].map(Math.round), [list.x, list.y, list.width, list.height].map(Math.round));
    fire($('#results'), 'dragover', textDrag());
    check('drops: text: no overlay', overlay().shown, false);
    fire($('#results'), 'dragover', linkDrag());
    check('drops: a link: refused', overlay(), { shown: true, text: 'Drop files or folders from Explorer: grab uploads files, not links.', refused: true, marked: [] });
    // Files with a URL: an Internet shortcut from Explorer, or a page's address from Edge's address
    // bar; the names tell them apart, and they can't be read before the drop.
    for (const [what, drag] of [['an Internet shortcut from Explorer', shortcutDrag], ['a page’s address from Edge’s address bar', addressDrag]]) {
      fire($('#results'), 'dragover', drag());
      check(`drops: ${what}: told at the drop`, overlay(), { shown: true, text: 'Drop to upload to Main:/srv', refused: false, marked: [] });
    }
    fire($('#queue'), 'dragover', dragOf('a.txt'));
    check('drops: over Downloads: where to drop', [overlay().text, overlay().refused],
      ['Drop on Browse, above, to upload: into the folder it shows, or onto a folder in it.', true]);
    fire($('.bar.status'), 'dragover', dragOf('a.txt'));
    const sr = $('#drop-overlay').getBoundingClientRect();
    const bar = $('.bar.status').getBoundingClientRect();
    check('drops: over the status bar: where to drop, over the bar', [overlay().text, overlay().refused, [sr.y, sr.height].map(Math.round)],
      ['Drop on Browse, above, to upload: into the folder it shows, or onto a folder in it.', true, [bar.y, bar.height].map(Math.round)]);
    const refusedAt = (over, el = $('#results')) => {
      reset();
      Object.assign(b, over);
      renderRows();
      fire(typeof el === 'function' ? el() : el, 'dragover', dragOf('a.txt'));
      const o = overlay();
      reset();
      return [o.refused, o.text, o.marked];
    };
    check('drops: search results refuse', refusedAt({ under: { path: '/srv', name: 'srv' } }),
      [true, 'Search results aren’t a folder: close the search (Esc) to upload into the folder.', []]);
    check('drops: a folder found by a search refuses', refusedAt({ under: { path: '/srv', name: 'srv' } }, () => rowEl(0)),
      [true, 'Uploads go into a folder you have open, not into search results: open this folder first.', []]);
    check('drops: All servers refuses', refusedAt({ server: '' }),
      [true, 'Open a folder of a server first: uploads go into one folder of one server.', []]);
    check('drops: the made-up top of several roots refuses', refusedAt({ top: true, severalRoots: true, uploadable: false, path: '' }),
      [true, 'This is the list of the server’s search roots, not a folder: open one of them first.', []]);
    check('drops: ... but one of its roots takes a drop', refusedAt({ top: true, severalRoots: true, uploadable: false, path: '' }, () => rowEl(0)),
      [false, 'Drop to upload to Main:/srv/tv', [0]]);
    check('drops: a folder still opening refuses, its rows too', [refusedAt({ loading: true }), refusedAt({ loading: true }, () => rowEl(0))],
      [[true, 'srv is still opening.', []], [true, 'srv is still opening.', []]]);
    showModal({ title: 'other', html: '', ok: 'OK' });
    fire($('#results'), 'dragover', dragOf('a.txt'));
    check('drops: a dialog open: finish it first', [overlay().refused, overlay().text], [true, 'Finish the open dialog first, then drop again.']);
    closeModal(false);
    settings.open = true;
    fire($('#results'), 'dragover', dragOf('a.txt'));
    check('drops: Settings open: close it first', overlay().text, 'Close Settings first, then drop on a folder in Browse.');
    settings.open = false;
    // A PDF preview is a frame its drags never leave: while a drag is on, the frame lets them through
    // to the page (hit-testing skips it), so the preview's refusal shows over it too.
    quiet();
    viewer.open = true;
    $('#viewer').hidden = false;
    const pdf = document.createElement('iframe');
    pdf.className = 'viewer-pdf';
    $('#viewer-body').className = 'viewer-body pdf';
    $('#viewer-body').replaceChildren(pdf);
    const pdfHit = () => {
      const fr = pdf.getBoundingClientRect();
      return [document.elementFromPoint(fr.x + fr.width / 2, fr.y + fr.height / 2) === pdf, getComputedStyle(pdf).pointerEvents];
    };
    check('drops: a PDF preview, no drag: the frame takes the pointer', pdfHit(), [true, 'auto']);
    fire($('.viewer-bar'), 'dragover', dragOf('a.txt'));
    check('drops: a file drag over the preview’s bar: refused, the PDF frame lets drags through',
      [overlay().text, ...pdfHit()], ['Close the preview first, then drop on a folder in Browse.', false, 'none']);
    endDropOverlay();
    check('drops: ... and takes the pointer again when the drag is over', pdfHit(), [true, 'auto']);
    viewer.open = false;
    $('#viewer').hidden = true;
    $('#viewer-body').replaceChildren();

    // An image's preview, once loaded: 'W × H' first in the header, which a change of formats
    // keeps, and the next one fetched ahead (app.js used a removed `info` there).
    {
      const RealImage = window.Image;
      const fetchWas = window.fetch;
      const made = [];
      const fetched = [];
      window.Image = function () { const i = new RealImage(); made.push(i); return i; };
      window.fetch = (u) => { fetched.push(String(u)); return Promise.reject(new Error('page test')); };
      try {
        const pics = [{ name: 'pic.png', path: '/p/pic.png', size: 2048, remote: 'Main' }, { name: 'next.png', path: '/p/next.png', size: 10, remote: 'Main' }];
        viewer.list = pics;
        viewer.index = 0;
        viewer.open = true;
        showViewerItem();
        const img = made.at(-1);
        Object.defineProperty(img, 'naturalWidth', { value: 96 });
        Object.defineProperty(img, 'naturalHeight', { value: 64 });
        img.onload();
        check('viewer: a loaded image: W × H, then size, in the header; shown; the next fetched ahead',
          [$('#viewer-info').textContent, $('#viewer-body').firstChild === img, fetched.some((u) => u.includes('next.png') && u.endsWith('ahead'))],
          [`96 × 64 · ${fmtSize(2048)}`, true, true]);
        applyFormats();
        check('viewer: ... and a change of formats keeps W × H', $('#viewer-info').textContent, `96 × 64 · ${fmtSize(2048)}`);
        viewer.index = 1;
        showViewerItem();
        check('viewer: the next image, not loaded yet: no W × H of the last', $('#viewer-info').textContent, fmtSize(10));
      } finally {
        window.Image = RealImage;
        window.fetch = fetchWas;
        viewer.token += 1;
        viewer.open = false;
        viewer.list = [];
        viewer.index = -1;
        viewer.dims = '';
        dropViewerBlob();
        $('#viewer').hidden = true;
        $('#viewer-body').replaceChildren();
      }
    }

    // The overlay never stays.
    quiet();
    fire($('#results'), 'dragover', dragOf('a.txt'));
    fire(rowEl(0), 'dragleave', dragOf('a.txt'));
    check('drops: leaving a row for another: still shown', overlay().shown, true);
    fire($('#results'), 'dragleave', dragOf('a.txt'), { clientX: 0, clientY: 0 });
    check('drops: out of the window, or cancelled (dragleave at 0,0): gone, nothing said', [overlay().shown, said()], [false, '']);
    fire($('#queue'), 'dragover', dragOf('a.txt'));
    fire($('#queue'), 'dragleave', dragOf('a.txt'), { clientX: 0, clientY: 0 });
    check('drops: let go where no drop is taken: gone, the reason stays in the footer',
      [overlay().shown, said()], [false, 'Drop on Browse, above, to upload: into the folder it shows, or onto a folder in it.']);
    quiet();
    fire($('#results'), 'dragover', dragOf('a.txt'));
    fire($('#queue'), 'drop', dragOf('a.txt'));
    check('drops: a drop elsewhere: gone, nothing posted, said why', [overlay().shown, posted.length, said()],
      [false, 0, 'Drop on Browse, above, to upload: into the folder it shows, or onto a folder in it.']);
    fire($('#results'), 'dragover', dragOf('a.txt'));
    document.dispatchEvent(new KeyboardEvent('keydown', { key: 'Escape', bubbles: true, cancelable: true }));
    check('drops: Escape: gone', overlay(), { shown: false, text: 'Drop to upload to Main:/srv', refused: false, marked: [] });
    const idleWas = dropIdleMs;
    // eslint-disable-next-line no-global-assign
    dropIdleMs = 30;
    fire(rowEl(0), 'dragover', dragOf('a.txt'));
    check('drops: shown while dragovers come', overlay().shown, true);
    for (let i = 0; i < 400 && overlay().shown; i++) await new Promise((done) => setTimeout(done, 5));
    check('drops: dragovers stopped (the drag ended outside): gone, the row too', [overlay().shown, overlay().marked], [false, []]);
    // eslint-disable-next-line no-global-assign
    dropIdleMs = idleWas;

    // Drops: the Files beside "uploadDrop", the folder named; nothing through send().
    quiet();
    fire(rowEl(0), 'dragover', dragOf('a.txt', 'b.txt', 'c.txt'));
    const d1 = fire(rowEl(0), 'drop', dragOf('a.txt', 'b.txt', 'c.txt'));
    const [m1, o1] = posted[0] || [{}, []];
    check('drops: 3 files on a folder row: into that folder', [d1.defaultPrevented, m1.type, m1.server, m1.dir, m1.token === upload.token && m1.token > 0, o1, sent.length, overlay().shown],
      [true, 'uploadDrop', 'Main', '/srv/tv', true, ['a.txt', 'b.txt', 'c.txt'], 0, false]);
    check('drops: the dialog waits for it', upload.pending, { token: m1.token, server: 'Main', dir: '/srv/tv' });
    onUploadCheck({ type: 'uploadCheck', token: m1.token, phase: 'local', server: 'Main', dir: '/srv/tv', items: [], count: 0, files: 0, bytes: 0,
      existing: { count: 0 } });
    check('drops: ... the same dialog as Upload files here…', [$('#modal').hidden, $('#modal-title').textContent, $('#modal-ok').disabled],
      [false, 'Upload to Main:/srv/tv', true]);
    closeModal(false);
    quiet();
    fire($('#results'), 'drop', dragOf('holiday', 'notes.txt', 'b.png'));
    check('drops: a folder and files on the list: into the folder open', posted.map(([m, o]) => [m.dir, o]), [['/srv', ['holiday', 'notes.txt', 'b.png']]]);
    quiet();
    fire($('#results'), 'drop', dragOf('zipped.png'));
    check('drops: a file WebView2 couldn’t get (from inside a .zip): never posted, said', [posted.length, said()], [0, EXTRACT_FIRST]);
    quiet();
    fire($('#results'), 'drop', dragOf('a.txt', 'zipped.png'));
    check('drops: ... not even beside others', [posted.length, said()], [0, EXTRACT_FIRST]);
    quiet();
    fire($('#results'), 'drop', linkDrag());
    check('drops: a link: refused', [posted.length, said()], [0, 'Drop files or folders from Explorer: grab uploads files, not links.']);
    // Edge's link let go on Browse: WebView2 has no drop for it (the page took none) but a dragleave
    // at 0,0: said all the same.
    quiet();
    fire($('#results'), 'dragenter', linkDrag());
    fire($('#results'), 'dragover', linkDrag());
    fire($('#results'), 'dragleave', linkDrag(), { clientX: 0, clientY: 0 });
    check('drops: a link from Edge let go on Browse (no drop, dragleave at 0,0): refused, said', [overlay().shown, posted.length, sent.length, said()],
      [false, 0, 0, DROP_FILES]);
    quiet();
    fire($('#results'), 'dragover', addressDrag());
    fire($('#results'), 'drop', addressDrag());
    check('drops: a page’s address from Edge’s address bar: refused at the drop, nothing posted', [overlay().shown, posted.length, sent.length, said()],
      [false, 0, 0, DROP_FILES]);
    // Over a place that refuses drops the page takes none (dropEffect none), so WebView2 has no drop
    // there, only a dragleave at 0,0: the place's words (the names that tell a link can't be read
    // before a drop).
    quiet();
    fire($('#queue'), 'dragover', addressDrag());
    fire($('#queue'), 'dragleave', addressDrag(), { clientX: 0, clientY: 0 });
    check('drops: ... let go over Downloads (no drop, dragleave at 0,0): the place’s words', [overlay().shown, posted.length, sent.length, said()],
      [false, 0, 0, 'Drop on Browse, above, to upload: into the folder it shows, or onto a folder in it.']);
    quiet();
    fire($('#results'), 'drop', shortcutDrag());
    check('drops: an Internet shortcut (.url) from Explorer: a file, posted, its URL noted for the host',
      posted.map(([m, o]) => [m.dir, m.url, o]), [['/srv', true, ['kept.url']]]);
    quiet();
    fire($('#results'), 'drop', shortcutDrag('a.txt', 'holiday'));
    check('drops: ... beside other files and folders', posted.map(([m, o]) => [m.url, o]), [[true, ['kept.url', 'a.txt', 'holiday']]]);
    quiet();
    fire($('#results'), 'drop', dragOf('a.txt'));
    check('drops: files alone: no URL noted', posted.map(([m]) => m.url), [false]);
    quiet();
    fire($('#results'), 'drop', shortcutDrag());
    onUploadCheck({ type: 'uploadCheck', token: posted[0][0].token, phase: 'refused', server: 'Main', dir: '/srv', items: [], count: 0, why: DROP_FILES });
    check('drops: a browser’s shortcut the host finds is WebView2’s copy: refused as a link, no dialog', [$('#modal').hidden, said(), upload.pending],
      [true, DROP_FILES, null]);
    quiet();
    fire($('#results'), 'drop', textDrag());
    check('drops: text: nothing', [posted.length, said()], [0, '']);
    // The host refuses before looking (no paths, or only WebView2's copies of zipped files): said,
    // no dialog.
    quiet();
    fire($('#results'), 'drop', dragOf('mail.png'));
    const t2 = posted[0][0].token;
    onUploadCheck({ type: 'uploadCheck', token: t2, phase: 'refused', server: 'Main', dir: '/srv', items: [], count: 0, why: 'Extract files from a .zip first: ...' });
    check('drops: the host refuses: said, no dialog', [$('#modal').hidden, said(), upload.pending], [true, 'Extract files from a .zip first: ...', null]);
    // A WebView2 that can't post objects.
    quiet();
    // eslint-disable-next-line no-global-assign
    postWithObjects = () => false;
    fire($('#results'), 'drop', dragOf('a.txt'));
    check('drops: no way to hand files over: said', [upload.pending, said()], [null, 'This window can’t take dropped files: use Upload files here… instead.']);
    // eslint-disable-next-line no-global-assign
    postWithObjects = (m, o) => { posted.push([m, [...o].map((f) => f.name)]); return true; };

    // 2,000 files at once: one post, quickly.
    quiet();
    const many = dragOf(...Array.from({ length: 2000 }, (_, i) => `f${i}.jpg`));
    const t0 = performance.now();
    fire($('#results'), 'dragover', many);
    fire($('#results'), 'drop', many);
    const ms = performance.now() - t0;
    out.push(`INFO drops: 2,000 files dropped and posted in ${ms.toFixed(1)} ms`);
    check('drops: 2,000 files: one post with all of them, under 500 ms', [posted.length, posted[0] && posted[0][1].length, ms < 500], [1, 2000, true]);

    // The window opened the page again (its renderer ended): what happened, and during a drop why.
    remember();
    let kept = null;
    try { kept = JSON.parse(sessionStorage.getItem('grab.paths')); } catch (e) { kept = 'no storage'; }
    check('drops: Browse\'s folders kept for a page opened again', kept, state.browsePaths);
    pageWas.drag = Date.now();
    onPageRestored({ type: 'pageRestored', reason: 'ended' });
    check('drops: a page opened again during a drop says why', [$('#banner').hidden, $('#banner').textContent.startsWith('grab’s window was ended by WebView2 and was opened again'),
      $('#banner').textContent.includes(EXTRACT_FIRST), pageWas.drag], [false, true, true, 0]);
    onPageRestored({ type: 'pageRestored', reason: 'error page' });
    check('drops: ... and without a drop only what happened', [$('#banner').textContent.includes('was replaced by an error page'), $('#banner').textContent.includes('.zip')], [true, false]);
    showBanner('');

    DataTransferItem.prototype.webkitGetAsEntry = realEntry;
    // eslint-disable-next-line no-global-assign
    postWithObjects = realPost;
    upload.pending = null;
    quiet();
    Object.assign(b, browseWas);
    state.hits = hitsWas;
    state.remotes = remotesWas;
    state.remote = remoteWas;
    renderRows();
  }

  // ---- Browse's changes on a server (SERVER-OPS.md, chunk 2) --------------------------------------
  // The menus' entries on rows, folder rows, search results and the list's empty part, with their
  // keys; a read-only server greying every change with the reason; the clipboard (cut rows faded,
  // the hint, Esc, another server's items); Paste's look, question (relabelled, on Skip) and run;
  // Rename's and New folder's name box; Delete's confirmation and counts; Properties with its
  // folder size and sums; the footer's line with Cancel and the results; the keys only in the list.
  {
    const b = state.browse;
    const browseWas = { ...b };
    const hitsWas = state.hits;
    const remotesWas = state.remotes;
    const remoteWas = state.remote;
    const list = $('#results');
    const key = (k, mods = {}, el = list) => {
      const ev = new KeyboardEvent('keydown', { key: k, bubbles: true, cancelable: true, ...mods });
      el.dispatchEvent(ev);
      return ev.defaultPrevented;
    };
    const sentOf = (type) => sent.filter((m) => m.type === type);
    const lastOf = (type) => sentOf(type).pop();
    const reply = (msg) => onFilesDone({ type: 'filesDone', ...msg });
    const said = () => (ops.result && ops.result.until > Date.now() ? ops.result.text : '');
    const line = () => ({ shown: !$('#ops').hidden, text: $('#ops-text').textContent, cancel: !$('#ops-cancel').hidden, bad: $('#ops').classList.contains('bad') });
    const labels = (items) => items.map((m) => (m === '-' ? '-' : m.heading ? `# ${m.heading}` : `${m.label}${m.disabled ? ' (off)' : ''}`));
    const entry = (items, label) => items.find((m) => m.label === label);
    const pick = (...i) => {
      setPicks(i);
      state.cursor = i[0];
      renderRows();
    };
    const items = [{ name: 'tv', path: '/srv/tv', dir: true, remote: 'Main' }, { name: 'a.txt', path: '/srv/a.txt', remote: 'Main', size: 3 },
      { name: 'b.mkv', path: '/srv/b.mkv', remote: 'Main', size: 3435973837 }];
    const reset = (server = 'Main') => {
      Object.assign(b, { server, path: '/srv', top: false, under: null, loading: false, error: '', uploadable: true, severalRoots: false,
        crumbs: [{ name: 'srv', path: '/srv' }], items: items.map((it) => ({ ...it, remote: server })), pendingSelect: null });
      state.hits = b.items.slice();
      setPicks([]);
      state.cursor = 0;
      renderRows();
    };
    const quiet = () => {
      sent.length = 0;
      ops.result = null;
      ops.running = null;
      ops.over = null;
      ops.waits.clear();
      clearClip();
      if (modal) closeModal(false);
      closeMenu();
      renderOps();
    };
    state.remotes = [{ name: 'Main', host: 'h', user: 'u' }, { name: 'Box', host: 'b', user: 'u' }, { name: 'Box.Guest', host: 'b', user: 'g' }];
    state.remote = 'Main';
    ops.accounts.clear();
    ops.asking.clear();
    quiet();
    reset();

    // The account: asked once a session when Browse opens a server, again on Refresh; a failed ask
    // is asked again the next time.
    sent.length = 0;
    b.id = 41;
    onBrowseResult({ type: 'browseResult', id: 41, remote: 'Main', path: '/srv', top: false, items: [], uploadable: true });
    onBrowseResult({ type: 'browseResult', id: 41, remote: 'Main', path: '/srv', top: false, items: [], uploadable: true });
    check('ops: Browse opening a server asks its account once', sentOf('filesAccount'), [{ type: 'filesAccount', server: 'Main', again: false }]);
    onFilesAccount({ type: 'filesAccount', server: 'Main', readOnly: false, free: 1000 });
    onBrowseResult({ type: 'browseResult', id: 41, remote: 'Main', path: '/srv', top: false, items: [], uploadable: true });
    check('ops: ... and not again once known', [sentOf('filesAccount').length, ops.accounts.get('Main')],
      [1, { readOnly: false, free: 1000, home: '', copyData: true }]);
    sent.length = 0;
    $('#browse-refresh').click();
    check('ops: Refresh asks it again', sentOf('filesAccount'), [{ type: 'filesAccount', server: 'Main', again: true }]);
    onFilesAccount({ type: 'filesAccount', server: 'Main', readOnly: false });
    sent.length = 0;
    b.id = 42;
    b.server = 'Box.Guest';
    onBrowseResult({ type: 'browseResult', id: 42, remote: 'Box.Guest', path: '/srv', top: false, items: [], uploadable: true });
    onFilesAccount({ type: 'filesAccount', server: 'Box.Guest', error: 'no route' });
    onBrowseResult({ type: 'browseResult', id: 42, remote: 'Box.Guest', path: '/srv', top: false, items: [], uploadable: true });
    check('ops: a failed ask is asked again the next time', sentOf('filesAccount').length, 2);
    onFilesAccount({ type: 'filesAccount', server: 'Box.Guest', readOnly: true });
    // An All servers search: the hits' servers Browse hasn't opened are asked too (once), a
    // server no longer configured never.
    sent.length = 0;
    const searchWas = { results: state.results, lists: state.lists, searchId: state.searchId, filterTotal: state.filterTotal, resultNote: state.resultNote };
    b.under = { query: 'a' };
    state.searchId = 77;
    const searchHits = () => [{ name: 'a.txt', path: '/x/a.txt', remote: 'Box' }, { name: 'a.mkv', path: '/y/a.mkv', remote: 'Main' },
      { name: 'a.iso', path: '/z/a.iso', remote: 'Box' }, { name: 'a.bin', path: '/w/a.bin', remote: 'Gone' }];
    onSearchResult({ type: 'searchResult', id: 77, hits: searchHits(), lists: [], elapsedMs: 10 });
    onSearchResult({ type: 'searchResult', id: 77, hits: searchHits(), lists: [], elapsedMs: 10, update: true });
    check('ops: search hits of a server not opened: its account asked once', sentOf('filesAccount'),
      [{ type: 'filesAccount', server: 'Box', again: false }]);
    b.under = null;
    Object.assign(state, searchWas);
    onFilesAccount({ type: 'filesAccount', server: 'Box', readOnly: false });
    quiet();
    reset();

    // The menus: a file row, a folder row, several rows, the empty part.
    pick(1);
    check('ops: a file row: Cut, Copy, Paste into the open folder, Rename, Delete, Properties last', labels(resultMenu()),
      ['Preview', 'Download', 'Download to…', '-', 'Cut', 'Copy', 'Paste into srv (off)', '-', 'Rename…', 'Delete…', '-',
        'Upload files to srv…', 'Upload folder to srv…', '-', 'Copy path', 'Copy name', '-', 'Properties']);
    check('ops: the keys beside them', ['Cut', 'Copy', 'Paste into srv', 'Rename…', 'Delete…', 'Properties'].map((l) => entry(resultMenu(), l).key),
      ['Ctrl+X', 'Ctrl+C', 'Ctrl+V', 'F2', 'Del', 'Alt+Enter']);
    check('ops: Paste greyed with nothing held, saying so', [entry(resultMenu(), 'Paste into srv').note, entry(resultMenu(), 'Paste into srv').why],
      ['nothing cut or copied', 'Nothing to paste: Cut or Copy files or folders first.']);
    pick(0);
    check('ops: a folder row: Paste into that folder', labels(resultMenu()).filter((l) => l.startsWith('Paste')), ['Paste (off)']);
    pick(1, 2);
    const several = resultMenu();
    check('ops: several rows: Rename and Properties greyed, saying why; Delete names how many',
      [entry(several, 'Rename…').disabled, entry(several, 'Rename…').why, entry(several, 'Properties').why, !!entry(several, 'Delete 2…')],
      [true, 'Rename one item at a time.', 'Properties shows one item at a time: pick one.', true]);
    check('ops: the empty part: Quick access, its save-to rule, Paste, New folder, uploads, Properties of the open folder', labels(folderMenu()),
      ['Pin to Quick access', 'Always save srv to…', '-', 'Paste (off)', 'New folder…', '-', 'Upload files here…', 'Upload folder here…', '-',
        'Properties']);
    // Shown: a greyed entry's reason on hover, its few words beside it.
    closeMenu();
    showMenu(10, 10, folderMenu());
    const pasteBtn = [...$('#menu').querySelectorAll('button')].find((x) => x.querySelector('.text').textContent === 'Paste');
    check('ops: a greyed entry shows its few words and its reason on hover', [pasteBtn.disabled, pasteBtn.querySelector('.note').textContent,
      pasteBtn.title, pasteBtn.querySelector('.key').textContent], [true, 'nothing cut or copied', 'Nothing to paste: Cut or Copy files or folders first.', 'Ctrl+V']);
    closeMenu();

    // A read-only server (Box.Guest): every change greyed with the reason; Copy and Properties work.
    reset('Box.Guest');
    pick(1);
    const ro = resultMenu();
    check('ops: read-only: the reason heads the entries, every change greyed', [labels(ro).filter((l) => !l.startsWith('Upload')),
      entry(ro, 'Cut').why, entry(ro, 'Rename…').why, entry(ro, 'Delete…').why],
    [['Preview', 'Download', 'Download to…', '-', '# Box.Guest is read-only for this account', 'Cut (off)', 'Copy', 'Paste into srv (off)', '-',
      'Rename… (off)', 'Delete… (off)', '-', '-', 'Copy path', 'Copy name', '-', 'Properties'],
    'Box.Guest is read-only for this account', 'Box.Guest is read-only for this account', 'Box.Guest is read-only for this account']);
    check('ops: read-only: the empty part too, Quick access, the save-to rule and Properties left', labels(folderMenu()),
      ['Pin to Quick access', 'Always save srv to…', '-', '# Box.Guest is read-only for this account', 'Paste (off)', 'New folder… (off)', '-',
        'Upload files here…', 'Upload folder here…', '-', 'Properties']);
    check('ops: read-only: New folder says why', entry(folderMenu(), 'New folder…').why, 'Box.Guest is read-only for this account');
    showMenu(10, 10, ro);
    const cutBtn = [...$('#menu').querySelectorAll('button')].find((x) => x.querySelector('.text').textContent === 'Cut');
    check('ops: read-only: a screen reader hears the reason (the heading describes the menu, a greyed entry its own)',
      [$('#menu').getAttribute('aria-describedby'), $('#menu-heading').textContent, cutBtn.getAttribute('aria-description')],
      ['menu-heading', 'Box.Guest is read-only for this account', 'Box.Guest is read-only for this account']);
    closeMenu();
    showMenu(10, 10, folderMenu().filter((m) => !m.heading));
    check('ops: ... a menu without a heading has no description', $('#menu').getAttribute('aria-describedby'), null);
    closeMenu();
    sent.length = 0;
    const refusedKeys = [['F2'], ['Delete'], ['x', { ctrlKey: true }], ['v', { ctrlKey: true }], ['N', { ctrlKey: true, shiftKey: true }]].map(([k, m]) => {
      ops.result = null;
      key(k, m);
      return said();
    });
    check('ops: read-only: F2, Del, Ctrl+X, Ctrl+V, Ctrl+Shift+N say the reason in the footer, nothing sent',
      [refusedKeys, sent.length, !!modal], [Array(5).fill('Box.Guest is read-only for this account'), 0, false]);
    check('ops: the reason in red in the footer', line(), { shown: true, text: 'Box.Guest is read-only for this account', cancel: false, bad: true });
    quiet();
    reset();

    // The login folder, "/" and a folder holding the login folder, however each is spelled: Cut,
    // Rename and Delete greyed with the reason (the backend refuses them too), F2, Del and Ctrl+X
    // say it; Copy works. A folder inside the login folder is an ordinary row.
    onFilesAccount({ type: 'filesAccount', server: 'Main', readOnly: false, free: 1000, home: '/home/u', copyData: true });
    check('ops: the account keeps the login folder and copy-data', ops.accounts.get('Main'),
      { readOnly: false, free: 1000, home: '/home/u', copyData: true });
    const LOGIN = 'the login folder can’t be renamed, moved or deleted';
    const TOP = 'the server’s top folder can’t be renamed, moved or deleted';
    const tops = [['/home/u', LOGIN], ['/home/./u/', LOGIN], ['/home/u/d/..', LOGIN], ['', LOGIN], ['.', LOGIN], ['x/..', LOGIN], ['/', TOP],
      ['//', TOP], ['/home/..', TOP], ['/home', 'home holds the login folder, which can’t be renamed, moved or deleted'],
      ['/home/u/d', ''], ['d', ''], ['/home/uu', ''], ['/srv/tv', '']];
    const topRows = () => tops.map(([path]) => ({ name: path.split('/').filter(Boolean).pop() || path || '~', path, dir: true, remote: 'Main' }));
    const whys = () => tops.map((_, i) => {
      pick(i);
      const m = resultMenu();
      return [entry(m, 'Cut').why, entry(m, 'Rename…').why, entry(m, 'Delete…').why, entry(m, 'Copy').disabled];
    });
    state.hits = topRows();
    renderRows();
    check('ops: the login folder, / and a folder holding it greyed however spelled, with the reason; Copy left; one inside ordinary', whys(),
      tops.map(([, why]) => [why, why, why, false]));
    sent.length = 0;
    pick(0);
    const loginKeys = [['F2'], ['Delete'], ['x', { ctrlKey: true }]].map(([k, m]) => {
      ops.result = null;
      key(k, m);
      return said();
    });
    check('ops: ... F2, Del and Ctrl+X on the login folder by its full path say why, nothing sent, nothing held',
      [loginKeys, sent.length, !!modal, ops.clip], [Array(3).fill(LOGIN), 0, false, null]);
    pick(0, 10);
    check('ops: ... several rows with it among them: refused the same', entry(resultMenu(), 'Delete 2…').why, LOGIN);
    // The login folder not known yet: only its spellings from itself and "/" are greyed (the backend
    // still refuses the rest, with the real path it asks for).
    onFilesAccount({ type: 'filesAccount', server: 'Main', readOnly: false });
    check('ops: ... the login folder not known: "", ".", "/" still greyed', whys().map(([cut]) => cut),
      ['', '', '', LOGIN, LOGIN, LOGIN, TOP, TOP, TOP, '', '', '', '', '']);
    quiet();
    reset();

    // A server without copy-data (OpenSSH before 9.0): Paste of a copy greyed there with the reason,
    // Ctrl+V says it and sends nothing; a cut pastes there (a move is a rename).
    onFilesAccount({ type: 'filesAccount', server: 'Box', readOnly: false, home: '/home/b', copyData: false });
    reset('Box');
    pick(1);
    key('c', { ctrlKey: true });
    const NO_COPY = 'Box doesn’t copy files itself (its SSH server is older than OpenSSH 9.0)';
    check('ops: no copy-data: Paste of a copy greyed, saying why', [entry(resultMenu(), 'Paste into srv').disabled, entry(resultMenu(), 'Paste into srv').why,
      entry(folderMenu(), 'Paste').why, entry(folderMenu(), 'Paste').note], [true, NO_COPY, NO_COPY, 'the server can’t copy']);
    pick(0);
    check('ops: ... into a folder row too', entry(resultMenu(), 'Paste').why, NO_COPY);
    sent.length = 0;
    ops.result = null;
    key('v', { ctrlKey: true });
    check('ops: ... Ctrl+V says it, nothing looked at', [said(), sentOf('filesLook').length, !!modal], [NO_COPY, 0, false]);
    pick(1);
    key('x', { ctrlKey: true });
    check('ops: ... a cut pastes there', [entry(folderMenu(), 'Paste').disabled, entry(resultMenu(), 'Paste into srv').disabled], [false, false]);
    key('v', { ctrlKey: true });
    check('ops: ... Ctrl+V looks at the move', [lastOf('filesLook') && lastOf('filesLook').op, lastOf('filesLook') && lastOf('filesLook').server],
      ['move', 'Box']);
    onFilesAccount({ type: 'filesAccount', server: 'Box', readOnly: false });
    check('ops: ... copy-data taken as there when the backend doesn’t say', ops.accounts.get('Box').copyData, true);
    quiet();
    reset();

    // The clipboard: Ctrl+X on two rows fades them and says so; Esc clears; Ctrl+C fades nothing.
    pick(1, 2);
    check('ops: Ctrl+X taken', key('x', { ctrlKey: true }), true);
    const faded = () => [...document.querySelectorAll('#rows .row.cut')].map((r) => Number(r.dataset.i));
    check('ops: cut: held, the rows faded, the hint', [ops.clip.op, ops.clip.server, ops.clip.items.map((i) => i.path), faded(), $('#clip').hidden, $('#clip').textContent],
      ['cut', 'Main', ['/srv/a.txt', '/srv/b.mkv'], [1, 2], false, '2 items ready to paste · Esc clears']);
    check('ops: the hint names them and what Paste does', $('#clip').title, 'Cut on Main: a.txt, b.mkv. Paste (Ctrl+V) in a folder of Main moves them there.');
    check('ops: Esc clears it', [key('Escape'), ops.clip, faded(), $('#clip').hidden], [true, null, [], true]);
    pick(1);
    key('c', { ctrlKey: true });
    check('ops: Ctrl+C: held for a copy, nothing faded', [ops.clip.op, faded(), $('#clip').textContent], ['copy', [], '1 item ready to paste · Esc clears']);
    // Another server's items: not yet.
    reset('Box');
    pick(1);
    check('ops: another server\'s items: Paste greyed, not yet', [entry(resultMenu(), 'Paste into srv').note, entry(folderMenu(), 'Paste').note],
      ['not yet: copies between servers', 'not yet: copies between servers']);
    sent.length = 0;
    key('v', { ctrlKey: true });
    check('ops: ... Ctrl+V says it, nothing sent', [said(), sent.length],
      ['Not yet: copies between servers. What you cut or copied is on Main: paste it in a folder of Main.', 0]);
    quiet();
    reset();

    // Paste: the look, nothing taken there: the copy at once, Skip for anything taken meanwhile;
    // its progress with Cancel; the result; a copy keeps the clipboard.
    pick(1);
    key('c', { ctrlKey: true });
    sent.length = 0;
    key('v', { ctrlKey: true });
    const look = lastOf('filesLook');
    check('ops: Ctrl+V looks first: into the open folder', [look.server, look.op, look.paths, look.dir, line()],
      ['Main', 'copy', ['/srv/a.txt'], '/srv', { shown: true, text: 'Looking at a.txt and srv…', cancel: true, bad: false }]);
    sent.length = 0;
    key('F2');
    check('ops: one change at a time: another says so in the footer, over the line, in red', [line(), sentOf('filesRename').length, !!modal],
      [{ shown: true, text: 'Looking at a.txt is still going: wait until it ends, or cancel it first', cancel: true, bad: true }, 0, false]);
    reply({ token: look.token, op: 'look', files: 1, folders: 0, bytes: 3, existing: { count: 0, same: 0, newer: 0, older: 0, differs: 0, folders: 0, files: [] } });
    const paste = lastOf('filesPaste');
    check('ops: nothing taken: pasted at once, Skip for a name taken meanwhile', [paste.op, paste.paths, paste.dir, paste.choice, paste.own, !!modal],
      ['copy', ['/srv/a.txt'], '/srv', 'skip', [], false]);
    onFilesProgress({ type: 'filesProgress', token: paste.token, bytes: 1288490189, totalBytes: 3650722202, files: 0, totalFiles: 1 });
    check('ops: the progress line with Cancel', line(), { shown: true, text: 'Copying a.txt to Main:/srv · 1.2 of 3.4 GiB', cancel: true, bad: false });
    // Del, F2 or Ctrl+Shift+N while it runs: the refusal over the progress for a while, then the
    // progress again; the menu's entries say the same.
    sent.length = 0;
    key('Delete');
    check('ops: a change asked for while one runs: refused in the footer, Cancel kept', [line(), sent.length, !!modal],
      [{ shown: true, text: 'Copying a.txt is still going: wait until it ends, or cancel it first', cancel: true, bad: true }, 0, false]);
    check('ops: ... the progress still on hover', $('#ops').title, 'Copying a.txt is still going: wait until it ends, or cancel it first\nCopying a.txt to Main:/srv · 1.2 of 3.4 GiB');
    entry(resultMenu(), 'Rename…').act();
    check('ops: ... Rename from the menu too', [line().text, !!modal], ['Copying a.txt is still going: wait until it ends, or cancel it first', false]);
    ops.over.until = 0;
    renderOps();
    check('ops: ... then the progress again', line(), { shown: true, text: 'Copying a.txt to Main:/srv · 1.2 of 3.4 GiB', cancel: true, bad: false });
    sent.length = 0;
    $('#ops-cancel').click();
    check('ops: Cancel stops it', sent, [{ type: 'filesCancel', token: paste.token }]);
    reply({ token: paste.token, op: 'copy', ok: false, stopped: true, files: 0, folders: 0, bytes: 0, left: 0, placed: [''], entries: [], skipped: 0, failed: 0 });
    check('ops: cancelled: said, the line ends', line(), { shown: true, text: 'Copy cancelled: nothing copied', cancel: false, bad: false });
    check('ops: a copy keeps the clipboard for more pastes', ops.clip && ops.clip.op, 'copy');
    // Again, done.
    sent.length = 0;
    pasteInto('Main', '/srv/tv', 'tv');
    reply({ token: lastOf('filesLook').token, op: 'look', files: 1, folders: 0, bytes: 3, existing: { count: 0 } });
    const second = lastOf('filesPaste');
    reply({ token: second.token, op: 'copy', ok: true, stopped: false, files: 1, folders: 0, bytes: 3, left: 0, placed: ['/srv/tv/a.txt'],
      entries: [], skipped: 0, failed: 0 });
    check('ops: done: a short result', line(), { shown: true, text: 'Copied 1 file (3 B) to Main:/srv/tv', cancel: false, bad: false });

    // Names taken: the uploads' question, relabelled, on Skip, without "Always"; own choices sent.
    quiet();
    reset();
    pick(0, 1);
    key('x', { ctrlKey: true });
    pasteInto('Main', '/dst', 'dst');
    const look2 = lastOf('filesLook');
    check('ops: a cut pastes as a move', look2.op, 'move');
    const clashes = { count: 2, same: 0, newer: 1, older: 0, differs: 1, folders: 0,
      foldersOntoFiles: { count: 1, same: 0, newer: 0, older: 0, differs: 1, folders: 0 }, files: [
      { name: 'tv', from: '/srv/tv', to: '/dst/tv', size: 3, modified: 1700000000, mineSize: 4096, mineModified: 1700000000, kind: 'differs' },
      { name: 'a.txt', from: '/srv/a.txt', to: '/dst/a.txt', size: 2, modified: 1700000000, mineSize: 3, mineModified: 1800000000, kind: 'newer' }] };
    reply({ token: look2.token, op: 'look', files: 1, folders: 1, bytes: 3, existing: clashes });
    const heads = [...document.querySelectorAll('#modal-body thead th')].map((th) => th.textContent);
    check('ops: the question: Moving and Already there, on Skip, no Always, OK Move', [$('#modal').hidden, $('#modal-title').textContent, heads.slice(0, 3),
      $('#modal-body .up-all input:checked').value, !!$('#up-always'), $('#modal-ok').textContent, $('#modal-body .up-existing').textContent],
    [false, 'Move 2 items to Main:/dst', ['Name', 'Moving', 'Already there'], 'skip', false, 'Move', '2 already there: 1 newer, 1 of another size']);
    check('ops: each choice counts what it replaces: never the folder onto a file of its name',
      [...document.querySelectorAll('#modal-body .up-all label')].map((l) => l.textContent.trim()).slice(0, 4),
      ['Replace 1 replaced', 'Replace if different 1 replaced', 'Replace if newer 1 replaced', 'Skip nothing replaced']);
    const forAll = (v) => {
      const r = $(`#modal-body .up-all input[value="${v}"]`);
      r.checked = true;
      r.dispatchEvent(new Event('change', { bubbles: true }));
      return $('#modal-body .up-outcome').textContent;
    };
    check('ops: ... and the outcome under the table', [forAll('replace'), forAll('different'), forAll('skip')],
      ['1 replaced, 1 skipped', '1 replaced, 1 skipped', '2 skipped: nothing on Main is replaced']);
    const rows = [...document.querySelectorAll('#modal-body .up-clashes tbody tr')];
    check('ops: a folder moved onto a file: "a folder", never replaced (Skip or Keep both only)',
      [rows[0].children[0].textContent, rows[0].children[1].textContent, [...rows[0].querySelectorAll('option')].map((o) => o.value)],
      ['tv/ another size', 'a folder', ['', 'skip', 'both']]);
    const own = rows[1].querySelector('select');
    own.value = 'replace';
    own.dispatchEvent(new Event('change', { bubbles: true }));
    check('ops: a file\'s own choice: what it does', [rows[1].querySelector('.up-effect').textContent, $('#modal-body .up-outcome').textContent],
      ['replaced', '1 replaced, 1 skipped']);
    sent.length = 0;
    $('#modal-ok').click();
    const move = lastOf('filesPaste');
    check('ops: Move sends Skip for all, the file\'s own choice by its paths', [move.op, move.choice, move.own, $('#modal').hidden, line().text],
      ['move', 'skip', [{ from: '/srv/a.txt', to: '/dst/a.txt', choice: 'replace' }], true, 'Moving 2 items to Main:/dst…']);
    reply({ token: move.token, op: 'move', ok: true, stopped: false, files: 1, folders: 0, bytes: 0, left: 0, placed: ['', '/dst/a.txt'],
      entries: [{ state: 'skipped', from: '/srv/tv', to: '/dst/tv', why: 'a file of that name is there, and a folder doesn\'t replace it' }],
      skipped: 1, failed: 0, moved: ['/srv/a.txt'] });
    check('ops: moved: the result with what was skipped and why; the clipboard emptied',
      [line().text, ops.clip, $('#ops').title.includes('/srv/tv: skipped, a file of that name is there')],
      ['Moved 1 file to Main:/dst; 1 item skipped: tv: a file of that name is there, and a folder doesn\'t replace it', null, true]);
    // The backend refusing (a path a download uses; another change running) is said in red.
    reset();
    pick(1);
    key('x', { ctrlKey: true });
    sent.length = 0;
    pasteInto('Main', '/dst', 'dst');
    reply({ token: lastOf('filesLook').token, op: 'look', error: 'Main:/srv/a.txt is being downloaded: wait until it ends, or cancel it first' });
    check('ops: a refusal of the look in red, nothing pasted', [line(), sentOf('filesPaste').length],
      [{ shown: true, text: 'Main:/srv/a.txt is being downloaded: wait until it ends, or cancel it first', cancel: false, bad: true }, 0]);
    // The look cancelled from the footer: said, nothing pasted.
    pasteInto('Main', '/dst', 'dst');
    const look3 = lastOf('filesLook');
    $('#ops-cancel').click();
    check('ops: Cancel during the look stops it', lastOf('filesCancel'), { type: 'filesCancel', token: look3.token });
    reply({ token: look3.token, op: 'look', stopped: true });
    check('ops: ... said, nothing pasted', [line(), sentOf('filesPaste').length],
      [{ shown: true, text: 'Paste cancelled: nothing changed', cancel: false, bad: false }, 0]);
    // A full look answer crossing the Cancel: dropped, nothing pasted, no question.
    pasteInto('Main', '/dst', 'dst');
    const look4 = lastOf('filesLook');
    sent.length = 0;
    $('#ops-cancel').click();
    check('ops: Cancel of a look says it at once', [line(), sent], [{ shown: true, text: 'Paste cancelled: nothing changed', cancel: false, bad: false },
      [{ type: 'filesCancel', token: look4.token }]]);
    reply({ token: look4.token, op: 'look', files: 1, folders: 0, bytes: 3, existing: { count: 0 } });
    check('ops: ... a full answer after it starts nothing', [sentOf('filesPaste').length, !!modal, ops.running, line().text],
      [0, false, null, 'Paste cancelled: nothing changed']);
    // The question cancelled (its Cancel or Esc): the footer says so, nothing pasted.
    pasteInto('Main', '/dst', 'dst');
    reply({ token: lastOf('filesLook').token, op: 'look', files: 1, folders: 0, bytes: 3, existing: { count: 1, same: 1, newer: 0, older: 0, differs: 0,
      folders: 0, files: [{ name: 'a.txt', from: '/srv/a.txt', to: '/dst/a.txt', size: 3, modified: 1700000000, mineSize: 3, mineModified: 1700000000, kind: 'same' }] } });
    check('ops: names taken: the question, the look\'s line gone', [!!modal, line().shown], [true, false]);
    $('#modal-cancel').click();
    check('ops: the question cancelled: said, nothing pasted', [line(), sentOf('filesPaste').length, !!modal],
      [{ shown: true, text: 'Paste cancelled: nothing changed', cancel: false, bad: false }, 0, false]);
    quiet();
    reset();

    // Rename: F2; the name without its extension picked; bad names said as typed; Enter; a name
    // taken keeps the box open; done: closed, said, the new name picked once Browse shows it again.
    pick(1);
    check('ops: F2 opens Rename', key('F2'), true);
    const input = $('#fo-name');
    check('ops: Rename: its name, without the extension picked, OK Rename', [$('#modal-title').textContent, input.value, input.selectionStart,
      input.selectionEnd, document.activeElement === input, $('#modal-ok').textContent, $('#modal-cancel').hidden], ['Rename a.txt', 'a.txt', 0, 1, true, 'Rename', false]);
    const typeName = (v) => {
      const box = $('#fo-name');
      box.value = v;
      box.dispatchEvent(new Event('input', { bubbles: true }));
      return [$('#fo-why').textContent, $('#modal-ok').disabled];
    };
    check('ops: bad names said as typed, OK off', [typeName(''), typeName('x/y'), typeName('．'), typeName('a／b'), typeName('a‛／b'), typeName('b.txt')],
      [['A name can’t be empty.', true], ['A name can’t hold a /.', true], ['“.” can’t be a name.', true], ['A name can’t hold a /.', true], ['', false], ['', false]]);
    sent.length = 0;
    key('Enter', {}, input);
    const ren = lastOf('filesRename');
    check('ops: Enter renames', [ren.server, ren.path, ren.name, $('#modal-ok').disabled, input.disabled], ['Main', '/srv/a.txt', 'b.txt', true, true]);
    reply({ token: ren.token, op: 'rename', taken: 'b.txt is already taken in /srv' });
    check('ops: a name taken keeps the box open, saying so', [$('#modal').hidden, $('#fo-why').textContent, input.disabled, document.activeElement === input],
      [false, 'b.txt is already taken in /srv', false, true]);
    typeName('c.txt');
    $('#modal-ok').click();
    const ren2 = lastOf('filesRename');
    reply({ token: ren2.token, op: 'rename', ok: true, path: '/srv/c.txt' });
    check('ops: renamed: closed, said, the new name picked next', [$('#modal').hidden, line().text, b.pendingSelect], [true, 'Renamed a.txt to c.txt', '/srv/c.txt']);
    b.pendingSelect = null;
    // A refusal keeps it open too; Esc cancels with nothing sent.
    pick(0);
    key('F2');
    check('ops: a folder\'s whole name picked', [$('#fo-name').selectionStart, $('#fo-name').selectionEnd], [0, 2]);
    $('#fo-name').value = 'films';
    $('#modal-ok').click();
    reply({ token: lastOf('filesRename').token, op: 'rename', error: 'Main doesn’t let this account write in /srv' });
    check('ops: a refusal: said in the box, still open', [$('#modal').hidden, $('#fo-why').textContent], [false, 'Main doesn’t let this account write in /srv']);
    sent.length = 0;
    key('Escape', {}, document);
    check('ops: Esc cancels', [$('#modal').hidden, sent.length], [true, 0]);

    // New folder: Ctrl+Shift+N; a name no row has; OK Create.
    b.items = [...b.items, { name: 'New folder', path: '/srv/New folder', dir: true, remote: 'Main' }];
    sent.length = 0;
    key('N', { ctrlKey: true, shiftKey: true });
    check('ops: New folder: a free name, OK Create', [$('#modal-title').textContent, $('#fo-name').value, $('#modal-ok').textContent],
      ['New folder in srv', 'New folder (2)', 'Create']);
    $('#modal-ok').click();
    const mk = lastOf('filesMkdir');
    check('ops: ... it makes it in the open folder', [mk.server, mk.dir, mk.name], ['Main', '/srv', 'New folder (2)']);
    reply({ token: mk.token, op: 'mkdir', ok: true, path: '/srv/New folder (2)' });
    check('ops: made: said, picked next', [$('#modal').hidden, line().text, b.pendingSelect], [true, 'Made the folder New folder (2) in Main:/srv', '/srv/New folder (2)']);
    quiet();
    reset();

    // Delete: files: the confirmation at once; a red Delete, the focus on Cancel; its progress; the result.
    pick(1, 2);
    check('ops: Del asks first', key('Delete'), true);
    check('ops: the confirmation: what goes, a red Delete, Cancel focused', [$('#modal-title').textContent, $('#modal-ok').textContent,
      $('#modal-ok').classList.contains('danger'), $('#modal-ok').disabled, document.activeElement === $('#modal-cancel'),
      $('#modal-body .fo-counts').textContent, [...document.querySelectorAll('#modal-body .up-name')].map((e) => e.textContent),
      $('#modal-body').textContent.includes('From Main, for good')],
    ['Delete 2 items?', 'Delete', true, false, true, '2 files · 3.2 GiB', ['a.txt', 'b.mkv'], true]);
    sent.length = 0;
    $('#modal-ok').click();
    const del = lastOf('filesDelete');
    check('ops: Delete sends the paths', [del.server, del.paths], ['Main', ['/srv/a.txt', '/srv/b.mkv']]);
    onFilesProgress({ type: 'filesProgress', token: del.token, bytes: 0, totalBytes: 0, files: 1204, totalFiles: 2000 });
    check('ops: deleting: how far, with Cancel', line(), { shown: true, text: 'Deleting 1,204 of 2,000 files', cancel: true, bad: false });
    reply({ token: del.token, op: 'delete', ok: true, stopped: false, files: 2000, folders: 25, bytes: 9, left: 0, placed: [], entries: [], skipped: 0, failed: 0 });
    check('ops: deleted: the result', line(), { shown: true, text: 'Deleted 2,000 files and 25 folders', cancel: false, bad: false });
    // A folder: counted first (Delete off meanwhile, Cancel stops the count), refusals said.
    pick(0);
    sent.length = 0;
    key('Delete');
    const count = lastOf('filesSize');
    check('ops: a folder: counted first, the busy paths refused, Delete off', [count.paths, count.check, $('#modal-ok').disabled,
      $('#modal-body .fo-counts').textContent.startsWith('Counting what is in the folder')], [['/srv/tv'], true, true, true]);
    onFilesProgress({ type: 'filesProgress', token: count.token, bytes: 5, totalBytes: 0, files: 1204, totalFiles: 0 });
    check('ops: ... how far the count is', $('#modal-body .fo-counts').textContent, 'Counting what is in the folder… 1,204 files so far');
    reply({ token: count.token, op: 'size', files: 1204, folders: 25, links: 3, bytes: 3435973837, unreadable: [], unreadableCount: 0 });
    check('ops: counted: files, links, folders and the size; Delete on', [$('#modal-body .fo-counts').textContent, $('#modal-ok').disabled],
      ['1,204 files, 3 links and 25 folders · 3.2 GiB', false]);
    closeModal(false);
    sent.length = 0;
    key('Delete');
    const count2 = lastOf('filesSize');
    $('#modal-cancel').click();
    check('ops: Cancel while counting stops the count', sentOf('filesCancel'), [{ type: 'filesCancel', token: count2.token }]);
    key('Delete');
    reply({ token: lastOf('filesSize').token, op: 'size', error: 'Main:/srv/tv holds /srv/tv/x.mkv, which is being downloaded: wait until it ends, or cancel it first' });
    check('ops: a busy path: said, Delete off', [$('#modal-body .up-bad').textContent, $('#modal-ok').disabled],
      ['Main:/srv/tv holds /srv/tv/x.mkv, which is being downloaded: wait until it ends, or cancel it first', true]);
    closeModal(false);
    key('Delete');
    reply({ token: lastOf('filesSize').token, op: 'size', files: 3, folders: 2, links: 0, bytes: 9, unreadable: ['/srv/tv/x: permission denied'], unreadableCount: 1 });
    check('ops: a folder below that can\'t be read: nothing would go, Delete off', [$('#modal-body .up-warn').textContent, $('#modal-ok').disabled],
      ['1 folder below can’t be read, so nothing would be deleted: /srv/tv/x: permission denied', true]);
    closeModal(false);
    // A delete that failed partway: the engine's words in red.
    pick(1);
    key('Delete');
    $('#modal-ok').click();
    reply({ token: lastOf('filesDelete').token, op: 'delete', ok: false, stopped: false, files: 0, folders: 0, bytes: 0, left: 1, placed: [],
      error: 'Main doesn’t let this account write in /srv; nothing was deleted', entries: [], skipped: 0, failed: 0 });
    check('ops: a refused delete in red', line(), { shown: true, text: 'Main doesn’t let this account write in /srv; nothing was deleted', cancel: false, bad: true });
    quiet();

    // Search results: each hit's own server; Paste on a folder hit asks to open it; renames show
    // the new name, deletes drop the rows at once.
    reset();
    b.under = { query: 'a', path: '/srv', all: false, whole: false, name: 'srv' };
    state.results = [{ name: 'tv', path: '/srv/tv', dir: true, remote: 'Main', ord: 0 }, { name: 'a.txt', path: '/srv/tv/a.txt', remote: 'Main', size: 3, ord: 1 },
      { name: 'b.txt', path: '/srv/b.txt', remote: 'Main', size: 3, ord: 2 }];
    state.hits = state.results.slice();
    pick(0);
    check('ops: a folder hit: Paste asks to open it first', [entry(resultMenu(), 'Paste').note, entry(resultMenu(), 'Paste').why],
      ['open it first', 'Paste goes into a folder you have open, not into search results: open this folder first.']);
    pick(2);
    check('ops: a file hit: no Paste into search results', labels(resultMenu()).filter((l) => l.startsWith('Paste')), []);
    key('F2');
    $('#fo-name').value = 'c.txt';
    $('#modal-ok').click();
    reply({ token: lastOf('filesRename').token, op: 'rename', ok: true, path: '/srv/c.txt' });
    check('ops: a hit renamed shows its new name', state.results.map((h) => h.path), ['/srv/tv', '/srv/tv/a.txt', '/srv/c.txt']);
    pick(0);
    key('Delete');
    reply({ token: lastOf('filesSize').token, op: 'size', files: 1, folders: 1, links: 0, bytes: 3, unreadable: [], unreadableCount: 0 });
    $('#modal-ok').click();
    reply({ token: lastOf('filesDelete').token, op: 'delete', ok: true, stopped: false, files: 1, folders: 1, bytes: 3, left: 0, placed: [], entries: [], skipped: 0, failed: 0 });
    check('ops: a folder deleted drops it and its hits at once', state.hits.map((h) => h.path), ['/srv/c.txt']);
    check('ops: Esc in results closes them first, as before', [key('Escape'), b.under], [true, null]);
    quiet();
    reset();

    // Properties: one row; the dialog's only button Close; the server's answer; MD5 and SHA-256 on
    // buttons with Cancel; a folder's size; a link's target; closing stops what runs.
    pick(1);
    sent.length = 0;
    check('ops: Alt+Enter opens Properties', key('Enter', { altKey: true }), true);
    const props = lastOf('filesProps');
    check('ops: Properties: asked, one button Close, the focus on it', [props.path, $('#modal-title').textContent, $('#modal-cancel').hidden,
      $('#modal-ok').textContent, document.activeElement === $('#modal-ok')], ['/srv/a.txt', 'Properties of a.txt', true, 'Close', true]);
    reply({ token: props.token, op: 'props', kind: 'file', size: 3, modified: 1700000000, accessed: 1700000100, mode: 0o640, owner: 'giorgi',
      group: 'staff', free: 1073741824, readOnly: false });
    const cells = () => Object.fromEntries([...document.querySelectorAll('#modal-body .fo-props tr')].map((tr) => [tr.children[0].textContent, tr.children[1].textContent]));
    const c0 = cells();
    check('ops: Properties of a file', [c0.Where, c0.Type, c0.Size, c0.Modified, c0.Accessed, c0.Permissions, c0.Owner, c0.Group, c0['Free on Main'], c0.Checksums],
      ['Main:/srv/a.txt', 'File', '3 B (3 bytes)', fmtDate(1700000000, true), fmtDate(1700000100, true), 'rw-r----- 640', 'giorgi', 'staff', '1.0 GiB', 'MD5SHA-256']);
    sent.length = 0;
    $('#modal-body [data-act="fo-md5"]').click();
    const md5 = lastOf('filesHash');
    check('ops: MD5: asked of the server with the size, computing with Cancel, SHA-256 off meanwhile',
      [md5.sum, md5.size, md5.path, cells().Checksums.startsWith('MD5: computing on Main… Cancel'), $('#modal-body [data-act="fo-sha256"]').disabled],
      ['md5', 3, '/srv/a.txt', true, true]);
    reply({ token: md5.token, op: 'hash', sum: 'md5', hash: 'd41d8cd98f00b204e9800998ecf8427e' });
    check('ops: the MD5 shown, selectable', [$('#modal-body .fo-hash').textContent, getComputedStyle($('#modal-body .fo-hash')).userSelect],
      ['d41d8cd98f00b204e9800998ecf8427e', 'text']);
    $('#modal-body [data-act="fo-sha256"]').click();
    const sha = lastOf('filesHash');
    sent.length = 0;
    $('#modal-body [data-act="fo-cancel"]').click();
    check('ops: Cancel stops the sum', [sent, !!$('#modal-body [data-act="fo-sha256"]')], [[{ type: 'filesCancel', token: sha.token }], true]);
    $('#modal-body [data-act="fo-sha256"]').click();
    const sha2 = lastOf('filesHash');
    sent.length = 0;
    closeModal(false);
    check('ops: closing stops what runs', sent, [{ type: 'filesCancel', token: sha2.token }]);
    // A folder: Folder size.
    pick(0);
    key('Enter', { altKey: true });
    reply({ token: lastOf('filesProps').token, op: 'props', kind: 'folder', modified: 1700000000, mode: 0o755, owner: '1000', group: '1000' });
    check('ops: a folder: Folder size on a button, no sums', [cells().Type, cells().Size, cells().Permissions, 'Checksums' in cells()], ['Folder', 'Folder size', 'rwxr-xr-x 755', false]);
    $('#modal-body [data-act="fo-size"]').click();
    const fsize = lastOf('filesSize');
    onFilesProgress({ type: 'filesProgress', token: fsize.token, bytes: 2048, totalBytes: 0, files: 12, totalFiles: 0 });
    check('ops: counting, with Cancel', [fsize.paths, fsize.check, cells().Size], [['/srv/tv'], undefined, 'Counting… 12 files, 2.0 KiB so far Cancel']);
    reply({ token: fsize.token, op: 'size', files: 1204, folders: 25, links: 3, bytes: 3435973837, unreadable: [], unreadableCount: 0 });
    check('ops: the folder size', cells().Size, '3.2 GiB (3,435,973,837 bytes) · 1,204 files, 3 links, 25 folders');
    closeModal(false);
    // A link, and the open folder's own.
    pick(1);
    key('Enter', { altKey: true });
    reply({ token: lastOf('filesProps').token, op: 'props', kind: 'link', link: '../x.txt', target: { kind: 'file', size: 5, modified: 1 }, mode: 0o777 });
    check('ops: a link: what it leads to, its target\'s size, sums of it', [cells().Type, cells()['Points to'], cells().Size, 'Checksums' in cells()],
      ['Link to a file', '../x.txt', '5 B (5 bytes)', true]);
    closeModal(false);
    key('Enter', { altKey: true });
    reply({ token: lastOf('filesProps').token, op: 'props', kind: 'link', link: 'nowhere', mode: 0o777 });
    check('ops: a link leading nowhere says so', cells().Type, 'Link to nothing (its target is gone)');
    closeModal(false);
    sent.length = 0;
    entry(folderMenu(), 'Properties').act();
    check('ops: the open folder\'s Properties', [lastOf('filesProps').path, $('#modal-title').textContent], ['/srv', 'Properties of srv']);
    closeModal(false);
    pick(1, 2);
    ops.result = null;
    key('Enter', { altKey: true });
    check('ops: Alt+Enter on several says one at a time', [said(), !!modal], ['Properties shows one item at a time: pick one.', false]);

    // The keys only in the list: in a text field, the Downloads table and the recent searches they
    // keep their own meaning.
    quiet();
    reset();
    pick(1);
    for (const [k, m] of [['Delete', {}], ['F2', {}], ['x', { ctrlKey: true }], ['v', { ctrlKey: true }], ['N', { ctrlKey: true, shiftKey: true }]]) {
      $('#query').dispatchEvent(new KeyboardEvent('keydown', { key: k, bubbles: true, cancelable: true, ...m }));
      $('#queue').dispatchEvent(new KeyboardEvent('keydown', { key: k, bubbles: true, cancelable: true, ...m }));
    }
    check('ops: no change from keys in the search box or the Downloads table', [sent.filter((m) => m.type.startsWith('files')), !!modal && $('#modal-title').textContent.startsWith('Delete 1')],
      [[], false]);
    if (modal) closeModal(false);

    // The words: permissions, sizes, results.
    check('ops: rwx with set-id and sticky bits', [rwx(0o755), rwx(0o4755), rwx(0o2750), rwx(0o1777), rwx(0o4644)],
      ['rwxr-xr-x', 'rwsr-xr-x', 'rwxr-s---', 'rwxrwxrwt', 'rwSr--r--']);
    check('ops: sizes in their total\'s unit', [fmtSizeOf(1288490189, 3650722202), fmtSizeOf(5, 900), fmtSizeOf(0, 2048)], ['1.2 of 3.4 GiB', '5 of 900 B', '0.0 of 2.0 KiB']);
    const rep = (op, msg, job) => reportText(op, { files: 0, folders: 0, bytes: 0, left: 0, entries: [], skipped: 0, failed: 0, ...msg }, job).text;
    const job1 = { server: 'Main', dir: '/srv', paths: ['/a'], clip: { items: [{ name: 'holiday' }] } };
    check('ops: results in words', [rep('move', { files: 0, folders: 1 }, job1), rep('copy', { files: 1204, folders: 25, bytes: 3435973837 }, job1),
      rep('delete', { stopped: true, files: 12, left: 30 }), rep('copy', { error: 'the connection to Main was lost: reset', files: 3 }, job1),
      rep('copy', { files: 2, failed: 1, entries: [{ state: 'failed', from: '/a/x', to: '/b/x', why: 'refused' }] }, job1)],
    ['Moved holiday to Main:/srv', 'Copied 1,204 files and 25 folders (3.2 GiB) to Main:/srv', 'Delete cancelled: 12 files deleted, 30 still there',
      'the connection to Main was lost: reset (3 files copied first)', 'Copied 2 files to Main:/srv; 1 item failed: x: refused']);

    // Light and dark: every colour of these is a theme token's (app.css redefines them for dark), so
    // both themes hold: each part's colour against a probe of the token it should use.
    const token = (name) => {
      const probe = document.createElement('span');
      probe.style.color = `var(--${name})`;
      document.body.append(probe);
      const c = getComputedStyle(probe).color;
      probe.remove();
      return c;
    };
    const colorOf = (el) => getComputedStyle(el).color;
    reset();
    pick(1);
    key('c', { ctrlKey: true });
    opsSay('x', true);
    const colours = [colorOf($('#ops-text')) === token('danger'), colorOf($('#clip')) === token('muted'), colorOf($('#ops-cancel')) === token('accent')];
    ops.result = null;
    setRunning({ token: 1, op: 'copy', what: 'x', text: 'x' });
    colours.push(colorOf($('#ops-text')) === token('text'));
    ops.running = null;
    clearClip();
    showMenu(10, 10, folderMenu());
    colours.push(colorOf($('#menu .note')) === token('muted'));
    closeMenu();
    key('F2');
    typeName('');
    colours.push(colorOf($('#fo-why')) === token('danger'));
    closeModal(false);
    key('Enter', { altKey: true });
    colours.push(colorOf($('#modal-body .fo-props th')) === token('muted'));
    closeModal(false);
    check('ops: light and dark: the new parts take the theme\'s colours', colours, Array(colours.length).fill(true));

    quiet();
    ops.accounts.clear();
    Object.assign(b, browseWas);
    state.hits = hitsWas;
    state.remotes = remotesWas;
    state.remote = remoteWas;
    state.results = [];
    setPicks([]);
    state.cursor = -1;
    renderRows();
  }

  // ---- Quick access (PINS.md, chunk 2) ----------------------------------------------------------------
  // The button between Up and the address bar (filled while the open folder is pinned) and its list:
  // per server and grouped under All servers, the empty text, the Alt+n hints, a dimmed pin, the
  // scroll, its ARIA and keys; Pin and Unpin in the menus (rows, hits, the empty part, the crumbs) and
  // a pin's own menu; Ctrl+D and Alt+1-9; Undo; Rename; Unpin all… with its question (the footer, a
  // pin's menu, each server's heading under All servers) and the footer's keys; reordering by keys
  // and by a drag (apart from the drops from Explorer); the pins first in the address field's list;
  // a pin that didn't open, with Unpin; the Delete confirmation and the Remove dialog naming pins;
  // the address field's error shown while it is open (3.10); 100 pins; the theme's colours.
  {
    const b = state.browse;
    const browseWas = { ...b };
    const hitsWas = state.hits;
    const remotesWas = state.remotes;
    const remoteWas = state.remote;
    const navWas = JSON.parse(JSON.stringify(state.nav));
    const sentOf = (type) => sent.filter((m) => m.type === type);
    const lastOf = (type) => sentOf(type).pop();
    const said = () => (ops.result && ops.result.until > Date.now() ? ops.result.text : '');
    const labels = (items) => items.map((m) => (m === '-' ? '-' : m.heading ? `# ${m.heading}` : `${m.label}${m.disabled ? ' (off)' : ''}`));
    const entry = (items, label) => items.find((m) => m.label === label);
    const key = (el, k, mods = {}) => {
      const ev = new KeyboardEvent('keydown', { key: k, bubbles: true, cancelable: true, ...mods });
      el.dispatchEvent(ev);
      return ev.defaultPrevented;
    };
    const list = $('#pins-list');
    const pinsMsg = (pins, extra = {}) => onPins({ type: 'pins', pins, ...extra });
    const rowsShown = () => [...list.querySelectorAll('.opt')].map((o) => [o.querySelector('.p-name').textContent, o.querySelector('.p-path').textContent,
      (o.querySelector('.p-key') || { textContent: '' }).textContent]);
    const heads = () => [...list.querySelectorAll('.p-head')].map((h) => h.textContent);
    const optEl = (i) => list.querySelector(`.opt[data-i="${i}"]`);
    const menuShown = () => [...$('#menu').children].map((e) => (e.tagName === 'HR' ? '-' : `${e.querySelector('.text').textContent}` +
      `${e.disabled ? ' (off)' : ''}${e.querySelector('.key') ? ` [${e.querySelector('.key').textContent}]` : ''}`));
    const items = [{ name: 'tv', path: '/srv/tv', dir: true, remote: 'Main' }, { name: 'movies', path: '/srv/movies', dir: true, remote: 'Main' },
      { name: 'a.txt', path: '/srv/a.txt', remote: 'Main', size: 3 }];
    const reset = (server = 'Main', path = '/srv', more = {}) => {
      Object.assign(b, { inited: true, server, path, top: false, under: null, loading: false, error: '', uploadable: true, severalRoots: false,
        typed: null, crumbs: path.split('/').filter(Boolean).map((n, i, a) => ({ name: n, path: `/${a.slice(0, i + 1).join('/')}` })),
        items: items.map((it) => ({ ...it, remote: server })), pendingSelect: null, ...more });
      state.hits = b.items.slice();
      setPicks([]);
      state.cursor = 0;
      state.flash = null; // an earlier test's note in the footer
      renderRows();
      renderBrowseBar();
    };
    const pick = (i) => {
      setPicks([i]);
      state.cursor = i;
      renderRows();
    };
    const accounts = () => {
      ops.accounts.clear();
      ops.asking.clear();
      ops.accounts.set('Main', { readOnly: false, free: null, home: '/home/u', copyData: true });
      ops.accounts.set('Main2', { readOnly: false, free: null, home: '/home/u', copyData: true });
      ops.accounts.set('Box.Guest', { readOnly: true, free: null, home: '/home/g', copyData: true });
    };
    const quiet = () => {
      sent.length = 0;
      ops.result = null;
      ops.running = null;
      ops.over = null;
      quick.want = null;
      closeMenu();
      if (modal) closeModal(false);
      closePins();
      if (state.addr.editing) endEdit(false);
      state.addr.error = '';
      state.addr.unpin = null;
      renderOps();
    };
    const three = () => ({ Main: [{ path: '/srv/tv' }, { path: '/data/films', name: 'Movies' }, { path: 'up/in' }], Main2: [{ path: '/m2/x' }] });
    state.remotes = [{ name: 'Main', host: 'h', user: 'u' }, { name: 'Main2', host: 'h', user: 'u' }, { name: 'Box.Guest', host: 'b', user: 'g' }];
    state.remote = 'Main';
    accounts();
    quiet();
    reset();

    // init: the pins from every init (a Remove or an Add changed them), not only the first.
    const recentWas = state.recentLoaded;
    const splitWas = split.loaded;
    const defaultDestWas = state.defaultDest;
    state.recentLoaded = true;
    split.loaded = true;
    const init = (pins) => onInit({ type: 'init', version: 't', remotes: state.remotes, remote: 'Main', destinations: {}, defaultDest: defaultDestWas,
      theme: state.theme, sort: sortToSave(state.sort), pins });
    init({ Main: [{ path: '/srv' }] });
    check('pins: init brings the pins, the button filled for the open folder', [quick.pins, $('#pins-btn').classList.contains('on'),
      $('#pins-btn').getAttribute('aria-label')], [{ Main: [{ path: '/srv' }] }, true, 'Quick access (this folder is pinned)']);
    init(three());
    check('pins: ... and every init after it replaces them', [quick.pins, $('#pins-btn').classList.contains('on'), $('#pins-btn').getAttribute('aria-label')],
      [three(), false, 'Quick access']);
    state.recentLoaded = recentWas;
    split.loaded = splitWas;
    accounts();
    quiet();

    // The button: a listbox popup, collapsed; the list opens on a click, the focus in it, nothing
    // highlighted by the mouse.
    const btn = $('#pins-btn');
    check('pins: the button between Up and the address bar, its ARIA', [btn.previousElementSibling === null && btn.parentElement.previousElementSibling.id,
      btn.parentElement.nextElementSibling.id, btn.getAttribute('aria-haspopup'), btn.getAttribute('aria-expanded'), btn.title],
    ['browse-up', 'browse-bar', 'listbox', 'false', 'Quick access (Ctrl+D pins this folder)']);
    btn.click();
    check('pins: a click opens the list: its heading, names, paths and Alt+n hints, the focus in it, nothing highlighted',
      [$('#pins').hidden, btn.getAttribute('aria-expanded'), heads(), rowsShown(), document.activeElement === list, list.getAttribute('role'),
        list.getAttribute('aria-activedescendant'), list.querySelectorAll('[role="option"]').length],
      [false, 'true', ['Quick access on Main'], [['tv', '/srv/tv', 'Alt+1'], ['Movies', '/data/films', 'Alt+2'], ['in', 'up/in', 'Alt+3']], true, 'listbox', null, 3]);
    check('pins: the footer pins the open folder, with its key', [$('#pins-here').textContent, $('#pins-here').disabled], ['Pin this folderCtrl+D', false]);
    // The keys in the list.
    const lk = (k, mods) => key(list, k, mods);
    lk('ArrowDown');
    check('pins: ↓ highlights the first row (aria-activedescendant, aria-selected)', [quick.sel, list.getAttribute('aria-activedescendant'),
      optEl(0).getAttribute('aria-selected'), optEl(0).classList.contains('on'), optEl(1).getAttribute('aria-selected')], [0, 'pin-o0', 'true', true, 'false']);
    lk('End');
    const atEnd = quick.sel;
    lk('PageDown');
    const pastEnd = quick.sel;
    lk('Home');
    const atHome = quick.sel;
    lk('ArrowUp');
    check('pins: End, Page Down at the end, Home, ↑ at the top', [atEnd, pastEnd, atHome, quick.sel], [2, 2, 0, 0]);
    // ↓ past the last pin: the footer's entries, Pin this folder then Unpin all…, each shaded and
    // focused in turn with no row highlighted; ↓ on the last stays; ↑ goes back up to the last pin.
    const footNow = () => [document.activeElement.id, quick.sel, [...document.querySelectorAll('.pins-foot .hot')].map((e) => e.id),
      list.querySelectorAll('.opt.on').length];
    const fk = (k, mods) => key(document.activeElement, k, mods);
    lk('End');
    lk('ArrowDown');
    const onHere = footNow();
    fk('ArrowDown');
    const onAll = footNow();
    fk('ArrowDown');
    const lastStays = footNow();
    fk('ArrowUp');
    const upHere = footNow();
    fk('ArrowUp');
    check('pins: ↓ past the last pin: Pin this folder, then Unpin all…, one entry shaded; ↑ back to the last pin',
      [onHere, onAll, lastStays, upHere, footNow()],
      [['pins-here', -1, ['pins-here'], 0], ['pins-all', -1, ['pins-all'], 0], ['pins-all', -1, ['pins-all'], 0], ['pins-here', -1, ['pins-here'], 0],
        ['pins-list', 2, [], 1]]);
    lk('ArrowDown');
    fk('End');
    const endAll = footNow();
    fk('Home');
    const homeRow = footNow();
    lk('End');
    lk('ArrowDown');
    const enterFree = fk('Enter');
    const spaceFree = fk(' ');
    fk('Escape');
    check('pins: on the footer: End to Unpin all…, Home to the first pin; Enter and Space left to the button; Esc closes, back to the button',
      [endAll, homeRow, enterFree, spaceFree, $('#pins').hidden, document.activeElement === btn],
      [['pins-all', -1, ['pins-all'], 0], ['pins-list', 0, [], 1], false, false, true, true]);
    btn.click();
    lk('ArrowDown');
    lk('m');
    const typedM = quick.sel;
    lk('I');
    check('pins: a letter goes to the next pin whose name starts with it', [typedM, quick.sel], [1, 2]);
    lk('Escape');
    check('pins: Esc closes the list, the focus back on the button', [$('#pins').hidden, btn.getAttribute('aria-expanded'), document.activeElement === btn],
      [true, 'false', true]);
    key(btn, 'ArrowUp');
    const upOpens = [$('#pins').hidden, quick.sel];
    lk('Tab');
    key(btn, 'Enter');
    check('pins: on the button ↑ opens on the last row, Enter on the first; Tab closes', [upOpens, $('#pins').hidden, quick.sel], [[false, 2], false, 0]);
    // A click outside closes it; one in the list doesn't.
    optEl(1).dispatchEvent(new MouseEvent('mousedown', { bubbles: true, cancelable: true }));
    const stays = !$('#pins').hidden;
    $('#results').dispatchEvent(new MouseEvent('mousedown', { bubbles: true, cancelable: true }));
    check('pins: a press in the list keeps it, one outside closes it', [stays, $('#pins').hidden], [true, true]);
    // The pointer highlights the row under it, and only it; leaving the rows, none.
    btn.click();
    optEl(2).dispatchEvent(new PointerEvent('pointermove', { bubbles: true, clientY: 5 }));
    const hovered = [quick.sel, list.querySelectorAll('.opt.on').length];
    list.dispatchEvent(new PointerEvent('pointerleave'));
    check('pins: the highlight follows the pointer: one row at most', [hovered, quick.sel, list.querySelectorAll('.opt.on').length], [[2, 1], -1, 0]);
    // The footer shaded while the pointer is on it, until the keys move the highlight: one shaded.
    const here = $('#pins-here');
    here.dispatchEvent(new PointerEvent('pointerenter'));
    const hot = here.classList.contains('hot');
    lk('ArrowDown');
    check('pins: the footer shaded under the pointer; the keys\' row then the only one shaded', [hot, here.classList.contains('hot'),
      list.querySelectorAll('.opt.on').length], [true, false, 1]);
    here.dispatchEvent(new PointerEvent('pointerleave'));
    // The focus taken elsewhere by the keyboard closes it; so does the window losing the focus.
    $('#query').focus();
    const byFocus = $('#pins').hidden;
    btn.click();
    window.dispatchEvent(new Event('blur'));
    check('pins: the focus going elsewhere or the window\'s blur closes the list', [byFocus, $('#pins').hidden], [true, true]);
    quiet();

    // Ctrl+D: the open folder, never unpinned; refused where no folder is open.
    sent.length = 0;
    key($('#results'), 'd', { ctrlKey: true });
    check('pins: Ctrl+D pins the open folder', lastOf('pinsAdd'), { type: 'pinsAdd', server: 'Main', path: '/srv' });
    pinsMsg({ ...three(), Main: [...three().Main, { path: '/srv' }] });
    check('pins: ... said once the backend has it, the button filled', [said(), ops.result.bad, btn.classList.contains('on')], ['Pinned srv to Quick access', false, true]);
    sent.length = 0;
    key($('#results'), 'D', { ctrlKey: true });
    check('pins: Ctrl+D on a pinned folder says so and never unpins', [said(), ops.result.bad, sent.length], ['srv is already in Quick access', true, 0]);
    reset('Main', '', { top: true });
    key($('#results'), 'd', { ctrlKey: true });
    const atTop = said();
    reset('', '', { top: true });
    key($('#results'), 'd', { ctrlKey: true });
    check('pins: Ctrl+D at a server\'s top and at All servers\' top: open a folder first', [atTop, said(), sent.length],
      ['Open a folder of a server first.', 'Open a folder of a server first.', 0]);
    reset();
    b.under = { query: 'x', path: '/srv', all: false, whole: false, name: 'srv' };
    key($('#results'), 'd', { ctrlKey: true });
    check('pins: ... and in search results', [said(), sent.length], ['Open a folder of a server first.', 0]);
    pinsMsg(three());
    quiet();
    reset();

    // The menus: Pin or Unpin after Open on one folder row; none on a file, a server row or several.
    pick(0); // tv: pinned
    check('pins: a pinned folder row: Unpin after Open', labels(resultMenu()).slice(0, 3), ['Open', 'Unpin from Quick access', 'Download']);
    pick(1); // movies: not pinned
    check('pins: a folder row: Pin after Open, no key (Ctrl+D is the open folder\'s)', [labels(resultMenu()).slice(0, 2), entry(resultMenu(), 'Pin to Quick access').key],
      [['Open', 'Pin to Quick access'], '']);
    entry(resultMenu(), 'Pin to Quick access').act();
    check('pins: ... it sends pinsAdd for that row', lastOf('pinsAdd'), { type: 'pinsAdd', server: 'Main', path: '/srv/movies' });
    pick(2);
    check('pins: a file row: no Quick access', labels(resultMenu()).filter((l) => l.includes('Quick access')), []);
    setPicks([0, 1]);
    check('pins: several rows: none', labels(resultMenu()).filter((l) => l.includes('Quick access')), []);
    reset('', '', { top: true });
    state.hits = [{ name: 'Main', path: '', dir: true, server: 'Main', remote: 'Main' }];
    pick(0);
    check('pins: a server row at All servers\' top: Open only', labels(resultMenu()), ['Open']);
    // The roots of a top with several: folders, pinnable.
    reset('Main', '', { top: true, severalRoots: true, uploadable: false });
    state.hits = [{ name: '/srv/tv', path: '/srv/tv', dir: true, remote: 'Main' }];
    pick(0);
    check('pins: a root row of several: Unpin (it is pinned)', labels(resultMenu()).slice(0, 2), ['Open', 'Unpin from Quick access']);
    // The login folder '~' of several roots has no path: never offered, greyed while it is open.
    state.hits = [{ name: '~', path: '', dir: true, remote: 'Main' }, { name: '/srv/tv', path: '/srv/tv', dir: true, remote: 'Main' }];
    pick(0);
    const tildeRow = labels(resultMenu()).filter((l) => l.includes('Quick access'));
    reset('Main', '', { top: false, severalRoots: true });
    sent.length = 0;
    key($('#results'), 'd', { ctrlKey: true });
    check('pins: the login folder of several roots: no Pin on its row; open, Pin greyed and Ctrl+D refused',
      [tildeRow, labels(folderMenu())[0], folderMenu()[0].why, said(), sent.length],
      [[], 'Pin to Quick access (off)', 'Open a folder of a server first.', 'Open a folder of a server first.', 0]);
    quiet();
    // A folder hit: pinned on its own server.
    reset();
    b.under = { query: 'x', path: '/srv', all: true, whole: true, name: 'All servers' };
    state.hits = [{ name: 'x', path: '/m2/x', dir: true, remote: 'Main2' }, { name: 'y', path: '/m2/y', dir: true, remote: 'Main2' }];
    pick(0);
    sent.length = 0;
    entry(resultMenu(), 'Unpin from Quick access').act();
    pick(1);
    entry(resultMenu(), 'Pin to Quick access').act();
    check('pins: folder hits: Unpin and Pin on the hit\'s own server', sent.map((m) => [m.type, m.server, m.path]),
      [['pinsRemove', 'Main2', '/m2/x'], ['pinsAdd', 'Main2', '/m2/y']]);
    quiet();
    // The empty part: the open folder (Ctrl+D beside Pin), never at a top or in search results.
    reset();
    check('pins: the empty part: Pin with Ctrl+D, first', [labels(folderMenu()).slice(0, 3), folderMenu()[0].key],
      [['Pin to Quick access', 'Always save srv to…', '-'], 'Ctrl+D']);
    sent.length = 0;
    folderMenu()[0].act();
    check('pins: ... it pins the open folder', lastOf('pinsAdd'), { type: 'pinsAdd', server: 'Main', path: '/srv' });
    reset('Main', '/srv/tv');
    check('pins: ... Unpin when it is pinned, no key', [labels(folderMenu())[0], folderMenu()[0].key], ['Unpin from Quick access', undefined]);
    reset('Main', '/srv', { loading: true });
    check('pins: ... greyed while it opens, saying so', [labels(folderMenu())[0], folderMenu()[0].why], ['Pin to Quick access (off)', 'srv is still opening.']);
    const noPin = [];
    reset('Main', '', { top: true });
    noPin.push(labels(folderMenu()).filter((l) => l.includes('Quick access')).length);
    reset('Main', '', { top: true, severalRoots: true, uploadable: false });
    noPin.push(labels(folderMenu()).filter((l) => l.includes('Quick access')).length);
    reset('', '', { top: true });
    noPin.push(labels(folderMenu()).filter((l) => l.includes('Quick access')).length);
    reset();
    b.under = { query: 'x', path: '/srv', all: false, whole: false, name: 'srv' };
    noPin.push(labels(folderMenu()).filter((l) => l.includes('Quick access')).length);
    check('pins: ... none at a server\'s top, the top of several roots, All servers\' top, search results', noPin, [0, 0, 0, 0]);
    // A read-only server: pinning is local, never greyed.
    reset('Box.Guest', '/srv');
    pick(0);
    check('pins: read-only: Pin on a folder row and the empty part, not greyed', [labels(resultMenu())[1], labels(folderMenu())[0]],
      ['Pin to Quick access', 'Pin to Quick access']);
    quiet();
    // The crumbs' menu: a folder's (the open one's Pin with Ctrl+D), the server's and All servers' none.
    reset('Main', '/srv/tv');
    const crumb = (i) => {
      closeMenu();
      const el = $(`#crumbs [data-menu="${i}"]`);
      el.dispatchEvent(new MouseEvent('contextmenu', { bubbles: true, cancelable: true, clientX: 50, clientY: 50 }));
      return menuShown();
    };
    check('pins: a crumb\'s menu: the open folder\'s Unpin, Copy path, Edit address; a folder above: Pin; the server: Edit address',
      [crumb(2), crumb(1), crumb(0)],
      [['Unpin from Quick access', 'Always save tv to…', '-', 'Copy path', 'Edit address [Ctrl+L]'],
        ['Pin to Quick access', 'Always save srv to…', '-', 'Copy path', 'Edit address [Ctrl+L]'], ['Edit address [Ctrl+L]']]);
    reset('Main', '/srv/movies');
    check('pins: ... the open folder unpinned: Pin with Ctrl+D', crumb(2)[0], 'Pin to Quick access [Ctrl+D]');
    sent.length = 0;
    menuItems.find((m) => m.label === 'Pin to Quick access').act();
    closeMenu();
    check('pins: ... it sends pinsAdd', lastOf('pinsAdd'), { type: 'pinsAdd', server: 'Main', path: '/srv/movies' });
    state.remote = ALL;
    reset('Main', '/srv/tv');
    b.under = { query: 'x', path: '/srv/tv', all: false, whole: false, name: 'tv' };
    renderBrowseBar();
    check('pins: ... All servers and Search results: Edit address only', [crumb(0), crumb(4)], [['Edit address [Ctrl+L]'], ['Edit address [Ctrl+L]']]);
    menuItems.find((m) => m.label === 'Edit address').act();
    check('pins: ... Edit address opens the address field', state.addr.editing, true);
    state.remote = 'Main';
    quiet();

    // Unpin: no question; "Unpinned tv · Undo" for a while; Undo pins it back with its name and place.
    reset();
    pick(0);
    entry(resultMenu(), 'Unpin from Quick access').act();
    check('pins: Unpin sends pinsRemove, says nothing before the answer', [lastOf('pinsRemove'), said(), !!modal],
      [{ type: 'pinsRemove', server: 'Main', path: '/srv/tv' }, '', false]);
    pinsMsg({ ...three(), Main: three().Main.slice(1) });
    const undoLine = () => ({ text: $('#ops-text').textContent, act: $('#ops-act').hidden ? null : $('#ops-act').textContent, sep: !$('#ops-sep').hidden,
      bad: $('#ops').classList.contains('bad') });
    check('pins: ... then "Unpinned tv · Undo" in the footer', undoLine(), { text: 'Unpinned tv', act: 'Undo', sep: true, bad: false });
    sent.length = 0;
    $('#ops-act').click();
    check('pins: Undo pins it back at its place', [sent, undoLine().act], [[{ type: 'pinsAdd', server: 'Main', path: '/srv/tv', at: 0 }], null]);
    pinsMsg(three());
    check('pins: ... said once back', said(), 'Pinned tv to Quick access');
    // A pin with its own name: Undo gives it back.
    unpinFolder('Main', '/data/films');
    pinsMsg({ ...three(), Main: [three().Main[0], three().Main[2]] });
    sent.length = 0;
    $('#ops-act').click();
    check('pins: Undo gives a pin its own name back', sent, [{ type: 'pinsAdd', server: 'Main', path: '/data/films', name: 'Movies', at: 1 }]);
    pinsMsg(three());
    unpinFolder('Main', 'up/in');
    pinsMsg({ ...three(), Main: three().Main.slice(0, 2) });
    ops.result.until = Date.now() - 1;
    renderOps();
    sent.length = 0;
    $('#ops-act').click();
    check('pins: Undo goes after its 8 s', [$('#ops-act').hidden, sent.length, OPS_RESULT_MS], [true, 0, 8000]);
    // While a change runs, "Unpinned tv · Undo" shows over its progress, Cancel kept; the change
    // ending meanwhile says its result once the Undo has had its time (or at once after Undo).
    pinsMsg(three());
    setRunning({ token: 9101, op: 'copy', what: 'a.txt', text: 'Copying a.txt to Main:/srv', progress: null });
    unpinFolder('Main', '/srv/tv');
    pinsMsg({ ...three(), Main: three().Main.slice(1) });
    check('pins: Undo over a change running, Cancel kept', [undoLine(), $('#ops-cancel').hidden],
      [{ text: 'Unpinned tv', act: 'Undo', sep: true, bad: false }, false]);
    endRunning(9101);
    opsSay('Copied a.txt to Main:/srv');
    check('pins: ... the change ending keeps the Undo; its result waits behind it',
      [undoLine().text, undoLine().act, ops.result.text, ops.result.from > Date.now()], ['Unpinned tv', 'Undo', 'Copied a.txt to Main:/srv', true]);
    sent.length = 0;
    $('#ops-act').click();
    check('pins: ... Undo still works, then the result shows', [sent, $('#ops-text').textContent, $('#ops-act').hidden],
      [[{ type: 'pinsAdd', server: 'Main', path: '/srv/tv', at: 0 }], 'Copied a.txt to Main:/srv', true]);
    // A change starting while an Undo shows keeps it over the new progress.
    pinsMsg(three());
    unpinFolder('Main', '/srv/tv');
    pinsMsg({ ...three(), Main: three().Main.slice(1) });
    setRunning({ token: 9102, op: 'delete', what: 'b', text: 'Deleting b', progress: null });
    check('pins: ... a change starting keeps the Undo over its progress', [undoLine().text, undoLine().act, $('#ops-cancel').hidden],
      ['Unpinned tv', 'Undo', false]);
    ops.over.until = Date.now() - 1;
    renderOps();
    check('pins: ... then the progress again', [$('#ops-text').textContent, $('#ops-act').hidden], ['Deleting b…', true]);
    endRunning(9102);
    // The backend's refusal, in red.
    pinsMsg(three());
    pinFolder('Main', '/srv/x');
    pinsMsg(three(), { error: 'Quick access holds 100 folders per server: unpin one first.' });
    check('pins: a refusal is said in red', [said(), ops.result.bad], ['Quick access holds 100 folders per server: unpin one first.', true]);
    quiet();

    // The list's own keys and menu: Del (with Undo), F2, Alt+↑/↓, a pin's menu.
    reset();
    btn.click();
    lk('ArrowDown');
    lk('Delete');
    check('pins: Del in the list unpins the highlighted pin', lastOf('pinsRemove'), { type: 'pinsRemove', server: 'Main', path: '/srv/tv' });
    pinsMsg({ ...three(), Main: three().Main.slice(1) });
    check('pins: ... the list stays open with Undo in the footer', [$('#pins').hidden, rowsShown().map((r) => r[0]), $('#ops-act').textContent], [false, ['Movies', 'in'], 'Undo']);
    pinsMsg(three());
    quick.sel = 1;
    sent.length = 0;
    lk('ArrowUp', { altKey: true });
    check('pins: Alt+↑ moves the pin up', sent, [{ type: 'pinsMove', server: 'Main', path: '/data/films', to: 0 }]);
    pinsMsg({ Main: [three().Main[1], three().Main[0], three().Main[2]], Main2: three().Main2 });
    check('pins: ... its row stays highlighted', [quick.sel, rowsShown().map((r) => r[0])], [0, ['Movies', 'tv', 'in']]);
    sent.length = 0;
    lk('ArrowUp', { altKey: true });
    quick.sel = 2;
    lk('ArrowDown', { altKey: true });
    check('pins: Alt+↑ on the first and Alt+↓ on the last do nothing', sent.length, 0);
    quick.sel = 0;
    lk('ArrowDown', { altKey: true });
    check('pins: Alt+↓ moves it down', lastOf('pinsMove'), { type: 'pinsMove', server: 'Main', path: '/data/films', to: 1 });
    pinsMsg(three());
    // A pin's menu: right-click, or Shift+F10 on the highlighted row.
    optEl(0).dispatchEvent(new MouseEvent('contextmenu', { bubbles: true, cancelable: true, clientX: 60, clientY: 60 }));
    check('pins: a pin\'s menu: Open, Rename, Move up and down, Copy path, Unpin, Unpin all on its server; the first can\'t move up', menuShown(),
      ['Open [Enter]', 'Rename… [F2]', '-', 'Move up (off) [Alt+↑]', 'Move down [Alt+↓]', '-', 'Copy path', '-', 'Unpin from Quick access [Del]',
        'Unpin all on Main…']);
    check('pins: ... the greyed Move up says why', [...$('#menu').querySelectorAll('button')][2].title, 'tv is first in Quick access on Main');
    closeMenu();
    quick.sel = 2;
    renderPinsList();
    list.focus();
    lk('F10', { shiftKey: true });
    check('pins: ... Shift+F10 opens the highlighted pin\'s, by the keys (its first entry shaded); the last can\'t move down',
      [menuShown()[4], document.activeElement === $('#menu button')], ['Move down (off) [Alt+↓]', true]);
    sent.length = 0;
    const copyPath = menuItems.find((m) => m.label === 'Copy path');
    closeMenu(true);
    copyPath.act();
    check('pins: ... Copy path copies the pin\'s path; the focus back in the list', [sent, document.activeElement === list],
      [[{ type: 'copyText', text: 'up/in' }], true]);
    optEl(1).dispatchEvent(new MouseEvent('contextmenu', { bubbles: true, cancelable: true, clientX: 60, clientY: 60 }));
    sent.length = 0;
    menuItems.find((m) => m.label === 'Move up').act();
    closeMenu();
    check('pins: ... Move up', sent, [{ type: 'pinsMove', server: 'Main', path: '/data/films', to: 0 }]);
    // F2: the name box; only the pin's name changes; empty (or the folder's own) is the folder's name.
    quick.sel = 1;
    renderPinsList();
    list.focus();
    lk('F2');
    const nameBox = $('#pin-name');
    check('pins: F2: the rename dialog, its words, the name picked', [$('#modal').hidden, $('#modal-title').textContent, $('#modal-body p').textContent,
      nameBox.value, nameBox.selectionStart, nameBox.selectionEnd, nameBox.placeholder, document.activeElement === nameBox],
    [false, 'Rename the pin Movies', 'Only the pin’s name changes: the folder on Main keeps its name.', 'Movies', 0, 6, 'films', true]);
    check('pins: ... the list stays open under the dialog (dimmed by it), its menus over both',
      [!$('#pins').hidden, Number(getComputedStyle($('#pins')).zIndex) < Number(getComputedStyle($('#modal')).zIndex),
        Number(getComputedStyle($('#menu')).zIndex) > Number(getComputedStyle($('#pins')).zIndex)], [true, true, true]);
    const typeName = (v) => { // each dialog has a name box of its own
      $('#pin-name').value = v;
      $('#pin-name').dispatchEvent(new Event('input', { bubbles: true }));
    };
    typeName('bad\u0007name');
    check('pins: ... a control character: said, OK off', [$('#pin-why').textContent, $('#modal-ok').disabled],
      ['A pin’s name can’t hold control characters.', true]);
    typeName('Films 2');
    sent.length = 0;
    key(nameBox, 'Enter');
    check('pins: ... Enter renames it, the dialog closes, the focus back in the list', [sent, $('#modal').hidden, document.activeElement === list],
      [[{ type: 'pinsRename', server: 'Main', path: '/data/films', name: 'Films 2' }], true, true]);
    for (const [typed, want] of [['', ''], ['films', '']]) {
      lk('F2');
      typeName(typed);
      sent.length = 0;
      $('#modal-ok').click();
      check(`pins: ... "${typed}" is the folder's own name again`, sent, [{ type: 'pinsRename', server: 'Main', path: '/data/films', name: want }]);
    }
    quick.sel = 0;
    renderPinsList();
    lk('F2');
    typeName('tv');
    sent.length = 0;
    $('#modal-ok').click();
    check('pins: ... a pin without a name kept as its folder\'s: nothing sent', sent.length, 0);
    quiet();

    // Unpin all… (the footer with a server picked, a pin's menu): a question naming the count, the
    // focus on its Cancel; OK sends one pinsClear (never a pinsRemove per pin), said once the
    // backend's list has none there, with no Undo. Only while the server picked has pins.
    const unpinAllBtn = $('#pins-all');
    const hotFoot = () => [...document.querySelectorAll('.pins-foot .hot')].map((e) => e.id);
    reset();
    pinsMsg(three());
    btn.click();
    check('pins: Unpin all… under Pin this folder while the server has pins; no heading has its own', [unpinAllBtn.hidden, unpinAllBtn.disabled,
      unpinAllBtn.textContent, unpinAllBtn.previousElementSibling === $('#pins-here'), list.querySelectorAll('.p-clear').length], [false, false, 'Unpin all…', true, 0]);
    sent.length = 0;
    unpinAllBtn.click();
    check('pins: ... it asks first: the count, the folders kept, OK Unpin all, the focus on Cancel, the list open behind',
      [$('#modal').hidden, $('#modal-title').textContent, $('#modal-body').textContent, $('#modal-ok').textContent, $('#modal-ok').classList.contains('danger'),
        document.activeElement === $('#modal-cancel'), sent.length, !$('#pins').hidden],
      [false, 'Unpin all from Quick access on Main?', 'The pins of all 3 folders go from Quick access. The folders on Main stay as they are.', 'Unpin all', true,
        true, 0, true]);
    $('#modal-cancel').click();
    check('pins: ... Cancel keeps them all: nothing sent, the list open, the focus back in it', [sent.length, $('#modal').hidden, !$('#pins').hidden,
      document.activeElement === list, rowsShown().length], [0, true, true, true, 3]);
    unpinAllBtn.click();
    $('#modal-ok').click();
    check('pins: ... OK sends one pinsClear for the server, says nothing before the answer', [sent, said()], [[{ type: 'pinsClear', server: 'Main' }], '']);
    pinsMsg({ Main2: three().Main2 });
    check('pins: ... then "Unpinned 3 folders from Quick access on Main", no Undo; Unpin all… gone with them',
      [said(), ops.result.bad, $('#ops-act').hidden, unpinAllBtn.hidden, list.querySelector('.p-empty').textContent],
      ['Unpinned 3 folders from Quick access on Main', false, true, true, 'Nothing pinned on Main yet. Right-click a folder and choose Pin to Quick access.']);
    quiet();
    pinsMsg(three());
    btn.click();
    unpinAllBtn.click();
    $('#modal-ok').click();
    pinsMsg(three(), { error: 'These pins were saved by a newer grab: update grab to change them.' });
    check('pins: ... a refusal said in red, the pins kept', [said(), ops.result.bad, rowsShown().length],
      ['These pins were saved by a newer grab: update grab to change them.', true, 3]);
    // A pin's menu: Unpin all on its server…, the same question; one pin said as one.
    quiet();
    pinsMsg({ Main: [{ path: '/srv/tv' }], Main2: three().Main2 });
    btn.click();
    optEl(0).dispatchEvent(new MouseEvent('contextmenu', { bubbles: true, cancelable: true, clientX: 60, clientY: 60 }));
    const clearEntry = menuItems.find((m) => m.label === 'Unpin all on Main…');
    closeMenu(true);
    sent.length = 0;
    clearEntry.act();
    check('pins: a pin\'s menu: Unpin all on Main… asks the same; one pin said as one', [$('#modal-title').textContent, $('#modal-body').textContent],
      ['Unpin all from Quick access on Main?', 'The pin of 1 folder goes from Quick access. The folder on Main stays as it is.']);
    $('#modal-ok').click();
    pinsMsg({ Main2: three().Main2 });
    check('pins: ... OK: pinsClear, then "Unpinned 1 folder from Quick access on Main"', [sent, said()],
      [[{ type: 'pinsClear', server: 'Main' }], 'Unpinned 1 folder from Quick access on Main']);
    // Pressed by the keys: the focus back on it after the question, then in the list once it goes
    // (the list stays open), nothing shaded.
    quiet();
    pinsMsg(three());
    btn.click();
    lk('End');
    lk('ArrowDown');
    fk('ArrowDown');
    const keysOn = document.activeElement === unpinAllBtn;
    unpinAllBtn.click(); // as Enter presses it
    $('#modal-ok').click();
    const backOn = document.activeElement === unpinAllBtn;
    pinsMsg({ Main2: three().Main2 });
    check('pins: ... pressed by the keys: back on it after the question, in the list once it goes, the list open, nothing shaded',
      [keysOn, backOn, document.activeElement === list, !$('#pins').hidden, hotFoot()], [true, true, true, true, []]);
    // One shaded entry: the pointer on Unpin all… takes the shading (and the keys) from Pin this
    // folder; the pointer on a row, the row alone.
    quiet();
    pinsMsg(three());
    btn.click();
    lk('End');
    lk('ArrowDown');
    unpinAllBtn.dispatchEvent(new PointerEvent('pointerenter'));
    const hotMoved = [hotFoot(), document.activeElement.id];
    optEl(1).dispatchEvent(new PointerEvent('pointermove', { bubbles: true, clientY: 5 }));
    check('pins: the pointer on Unpin all… takes the shading and the keys from Pin this folder; on a row, the row alone',
      [hotMoved, hotFoot(), quick.sel, document.activeElement === list], [[['pins-all'], 'pins-all'], [], 1, true]);
    // The pointer onto the footer from outside the list (from below) while the keys have a row:
    // the row loses it, so one entry stays shaded.
    quiet();
    pinsMsg(three());
    btn.click();
    lk('ArrowDown');
    const rowFirst = quick.sel;
    unpinAllBtn.dispatchEvent(new PointerEvent('pointerenter'));
    check('pins: the pointer onto Unpin all… from outside the list takes the keys\' row\'s shading: one entry shaded',
      [rowFirst, quick.sel, list.querySelectorAll('.opt.on').length, hotFoot()], [0, -1, 0, ['pins-all']]);
    // The question follows the server's pins while it is open (a rename or delete elsewhere carried
    // some): its count, then OK's words; with none left it goes, the keys back in the open list.
    quiet();
    pinsMsg(three());
    btn.click();
    unpinAllBtn.click();
    pinsMsg({ Main: three().Main.slice(0, 2), Main2: three().Main2 });
    const bodyAfter = $('#modal-body').textContent;
    sent.length = 0;
    $('#modal-ok').click();
    pinsMsg({ Main2: three().Main2 });
    check('pins: ... the open question follows the pins: its count, then the status line', [bodyAfter, sent, said()],
      ['The pins of all 2 folders go from Quick access. The folders on Main stay as they are.', [{ type: 'pinsClear', server: 'Main' }],
        'Unpinned 2 folders from Quick access on Main']);
    quiet();
    pinsMsg(three());
    btn.click();
    lk('End');
    lk('ArrowDown');
    fk('ArrowDown');
    unpinAllBtn.click(); // as Enter presses it
    sent.length = 0;
    pinsMsg({ Main2: three().Main2 });
    check('pins: ... with none left it goes: nothing sent, the keys in the open list, nothing shaded',
      [$('#modal').hidden, sent.length, document.activeElement === list, !$('#pins').hidden, hotFoot(), quick.asking], [true, 0, true, true, [], null]);
    pinsMsg(three());
    quiet();

    // A drag reorders within the server's pins; a press that doesn't move opens the pin. Pointer
    // events only: the drops from Explorer never start one, nor does one show their overlay.
    reset();
    btn.click();
    const ptr = (el, type, y) => el.dispatchEvent(new PointerEvent(type, { pointerId: 1, pointerType: 'mouse', isPrimary: true, bubbles: true, cancelable: true,
      clientX: 100, clientY: y, button: type === 'pointermove' ? -1 : 0, buttons: type === 'pointerup' ? 0 : 1 }));
    const mid = (i) => { const r = optEl(i).getBoundingClientRect(); return r.top + r.height / 2; };
    sent.length = 0;
    ptr(optEl(0), 'pointerdown', mid(0));
    ptr(list, 'pointermove', mid(0) + 2);
    const slop = [document.documentElement.classList.contains('pins-dragging'), $('#pins-drop').hidden];
    ptr(list, 'pointermove', mid(2) + 8);
    const dragging = [document.documentElement.classList.contains('pins-dragging'), $('#pins-drop').hidden, drops.shown];
    const line = $('#pins-drop').getBoundingClientRect().top;
    const lastBottom = optEl(2).getBoundingClientRect().bottom;
    ptr(list, 'pointerup', mid(2) + 8);
    check('pins: a drag past the slop shows the drop line (after the last row), never the drop overlay; the release moves the pin',
      [slop, dragging, Math.abs(line + 1 - lastBottom) <= 1, sent, document.documentElement.classList.contains('pins-dragging'), $('#pins-drop').hidden],
      [[false, true], [true, false, false], true, [{ type: 'pinsMove', server: 'Main', path: '/srv/tv', to: 2 }], false, true]);
    sent.length = 0;
    ptr(optEl(2), 'pointerdown', mid(2));
    ptr(list, 'pointermove', mid(0) - 4);
    ptr(list, 'pointerup', mid(0) - 4);
    check('pins: ... up before the first row', sent, [{ type: 'pinsMove', server: 'Main', path: 'up/in', to: 0 }]);
    sent.length = 0;
    ptr(optEl(1), 'pointerdown', mid(1));
    ptr(list, 'pointermove', mid(1) + 6);
    ptr(list, 'pointerup', mid(1) + 6);
    check('pins: ... dropped where it was: nothing moves', sent.length, 0);
    ptr(optEl(1), 'pointerdown', mid(1));
    ptr(list, 'pointermove', mid(1));
    ptr(list, 'pointerup', mid(1));
    check('pins: a press that doesn\'t move opens the pin: as saved, the list closed', [sent.map((m) => [m.type, m.remote, m.path, m.pin]), $('#pins').hidden],
      [[['browse', 'Main', '/data/films', true]], true]);
    b.typed = null;
    b.loading = false;
    btn.click();
    const files = new DataTransfer();
    files.items.add(new File(['abc'], 'up.txt'));
    sent.length = 0;
    optEl(0).dispatchEvent(new DragEvent('dragover', { dataTransfer: files, bubbles: true, cancelable: true, clientX: 100, clientY: mid(0) }));
    check('pins: a drag from Explorer over the list: the drops\' overlay, never a pin\'s drag', [drops.shown, quick.drag, sent.length], [true, null, 0]);
    endDropOverlay();
    quiet();

    // All servers: each server's pins under its name, the one on screen first, then the picker's
    // order; servers without pins left out; Alt+n counts the list as it shows.
    state.remote = ALL;
    reset('Main2', '/m2');
    btn.click();
    check('pins: All servers: grouped, the server on screen first', [heads(), rowsShown()],
      [['Quick access on Main2', 'Quick access on Main'], [['x', '/m2/x', 'Alt+1'], ['tv', '/srv/tv', 'Alt+2'], ['Movies', '/data/films', 'Alt+3'], ['in', 'up/in', 'Alt+4']]]);
    // Each server's heading has its own Unpin all… (for the mouse: the keys have it in a pin's menu);
    // the footer's is greyed, saying where they are, and the keys pass it by.
    const clears = () => [...list.querySelectorAll('.p-clear')].map((c) => [c.textContent, c.title, c.getAttribute('aria-hidden'), c.closest('.p-headrow') !== null]);
    check('pins: ... each server\'s heading has its own Unpin all…; the footer\'s greyed, saying where they are',
      [clears(), unpinAllBtn.hidden, unpinAllBtn.disabled, unpinAllBtn.title, unpinAllBtn.querySelector('.note').textContent],
      [[['Unpin all…', 'Unpin all on Main2…', 'true', true], ['Unpin all…', 'Unpin all on Main…', 'true', true]], false, true,
        'Use Unpin all beside a server’s name.', 'Use Unpin all beside a server’s name.']);
    sent.length = 0;
    list.querySelectorAll('.p-clear')[1].click();
    check('pins: ... a heading\'s asks for its server', [$('#modal-title').textContent, $('#modal-body').textContent, document.activeElement === $('#modal-cancel')],
      ['Unpin all from Quick access on Main?', 'The pins of all 3 folders go from Quick access. The folders on Main stay as they are.', true]);
    $('#modal-ok').click();
    pinsMsg({ Main2: three().Main2 });
    check('pins: ... OK clears that server only, said; the other server\'s group and its Unpin all… stay', [sent, said(), heads(), clears().length],
      [[{ type: 'pinsClear', server: 'Main' }], 'Unpinned 3 folders from Quick access on Main', ['Quick access on Main2'], 1]);
    pinsMsg(three());
    lk('End');
    lk('ArrowDown');
    const passBy = document.activeElement.id;
    fk('ArrowDown');
    check('pins: ... the keys reach Pin this folder, never the greyed Unpin all…', [passBy, document.activeElement.id], ['pins-here', 'pins-here']);
    fk('Home');
    reset('', '', { top: true });
    renderPinsList();
    check('pins: ... at All servers\' top in the picker\'s order; Pin this folder greyed, saying why',
      [heads(), $('#pins-here').disabled, $('#pins-here').title, $('#pins-here').querySelector('.note').textContent],
      [['Quick access on Main', 'Quick access on Main2'], true, 'Open a folder of a server first.', 'Open a folder of a server first.']);
    sent.length = 0;
    key($('#results'), '4', { altKey: true, code: 'Digit4' });
    check('pins: ... Alt+4 opens the fourth as shown, staying in All servers', [lastOf('browse'), $('#pins').hidden],
      [{ type: 'browse', id: b.id, remote: 'Main2', path: '/m2/x', pin: true }, true]);
    onBrowseResult({ type: 'browseResult', id: b.id, remote: 'Main2', pin: true, path: '/m2/x', top: false, items: [], crumbs: [{ name: 'm2', path: '/m2' }, { name: 'x', path: '/m2/x' }] });
    check('pins: ... opened: the picker stays on All servers, the button filled', [state.remote, b.server, b.path, btn.classList.contains('on')],
      [ALL, 'Main2', '/m2/x', true]);
    pinsMsg({});
    btn.click();
    check('pins: ... none pinned anywhere: says how to pin', [heads(), list.textContent], [[], 'Nothing pinned yet. Right-click a folder and choose Pin to Quick access.']);
    check('pins: ... and no Unpin all…', unpinAllBtn.hidden, true);
    quiet();
    state.remote = 'Main';
    reset();
    btn.click();
    check('pins: one server with none: its heading and how to pin', [heads(), list.querySelector('.p-empty').textContent],
      [['Quick access on Main'], 'Nothing pinned on Main yet. Right-click a folder and choose Pin to Quick access.']);
    quiet();
    pinsMsg(three());

    // Alt+1-9: the nth pin; fewer pins, said; AltGr (Ctrl+Alt) and the numpad's Alt codes left alone.
    reset();
    sent.length = 0;
    key($('#results'), '1', { altKey: true, code: 'Digit1' });
    const alt1 = lastOf('browse');
    b.typed = null;
    b.loading = false;
    key($('#results'), '&', { altKey: true, code: 'Digit2' });
    const alt2 = lastOf('browse');
    b.typed = null;
    b.loading = false;
    sent.length = 0;
    key($('#results'), '5', { altKey: true, code: 'Digit5' });
    const alt5 = said();
    key($('#results'), '1', { altKey: true, ctrlKey: true, code: 'Digit1' });
    key($('#results'), '1', { altKey: true, code: 'Numpad1' });
    check('pins: Alt+1 opens the first pin exactly as saved, the window staying until the answer', [alt1, b.path], [{ type: 'browse', id: b.id - 1, remote: 'Main', path: '/srv/tv', pin: true }, '/srv']);
    check('pins: Alt+2 by its key\'s place (an AZERTY Alt+2 is "&")', alt2.path, '/data/films');
    check('pins: Alt+5 with 3 pins says so; AltGr+1 and Alt+numpad 1 open nothing', [alt5, sentOf('browse').length], ['Quick access has 3 pins on Main.', 0]);
    quiet();

    // A pin that didn't open: the window stays; the footer says why with Unpin; the pin dims.
    reset();
    openPin('Main', '/srv/tv');
    const id1 = b.id;
    check('pins: opening a pin: browse with pin, the folder on screen kept', [lastOf('browse'), b.path, b.loading],
      [{ type: 'browse', id: id1, remote: 'Main', path: '/srv/tv', pin: true }, '/srv', true]);
    onBrowseResult({ type: 'browseResult', id: id1, remote: 'Main', pin: true, path: '/srv/tv', top: false, error: 'Not found on Main: /srv/tv', failure: 'notFound', items: [] });
    const status = $('#browse-status');
    check('pins: not found: the window where it was, the footer says why with Unpin', [b.path, b.loading, status.textContent, !!status.querySelector('[data-act="unpin-gone"]'),
      status.querySelector('.bad').textContent], ['/srv', false, 'Not found on Main: /srv/tv · Unpin', true, 'Not found on Main: /srv/tv']);
    check('pins: ... a long message shrinks, the Unpin link stays in sight', [getComputedStyle(status).display, getComputedStyle(status.querySelector('.bad')).textOverflow,
      getComputedStyle(status.querySelector('.tail')).flexShrink, getComputedStyle(status).flexShrink, getComputedStyle(status).minWidth !== '0px'],
    ['flex', 'ellipsis', '0', '1', true]);
    btn.click();
    check('pins: ... the pin dims in the list as not found', [optEl(0).classList.contains('gone'), optEl(0).querySelector('.p-note').textContent,
      optEl(0).getAttribute('aria-label')], [true, 'not found', 'tv, /srv/tv, not found']);
    closePins();
    sent.length = 0;
    status.querySelector('[data-act="unpin-gone"]').click();
    check('pins: ... Unpin unpins it, the message goes', [sent, status.textContent.includes('Not found')], [[{ type: 'pinsRemove', server: 'Main', path: '/srv/tv' }], false]);
    pinsMsg(three());
    openPin('Main', '/data/films');
    onBrowseResult({ type: 'browseResult', id: b.id, remote: 'Main', pin: true, path: '/data/films', top: false, error: 'Main doesn\'t let you list /data/films', failure: 'denied', items: [] });
    check('pins: can\'t be listed: said the same way, dimmed as such', [status.textContent, quick.gone.get(goneKey('Main', '/data/films'))],
      ['Main doesn\'t let you list /data/films · Unpin', 'can’t be listed']);
    openPin('Main', '/data/films');
    onBrowseResult({ type: 'browseResult', id: b.id, remote: 'Main', pin: true, path: '/data/films', top: false, items: [{ name: 'f.mkv', path: '/data/films/f.mkv' }],
      crumbs: [{ name: 'data', path: '/data' }, { name: 'films', path: '/data/films' }] });
    check('pins: ... once it opens, no longer dimmed', [quick.gone.has(goneKey('Main', '/data/films')), b.path, status.textContent.includes('let you')], [false, '/data/films', false]);
    reset();
    openPin('Main', 'up/in');
    onBrowseResult({ type: 'browseResult', id: b.id, remote: 'Main', pin: true, path: 'up/in', top: false, error: 'the connection to Main was lost', items: [] });
    check('pins: another failure: said as Browse says it, no Unpin, not dimmed', [status.textContent, quick.gone.has(goneKey('Main', 'up/in'))],
      ['the connection to Main was lost', false]);
    sent.length = 0;
    openPin('Gone', '/x');
    check('pins: a server no longer configured: said, nothing sent', [said(), sent.length], ['Gone isn’t one of your servers any more.', 0]);
    quiet();

    // The address field's list: the pins first under "Quick access" while untouched; typing filters
    // them (name or path, anywhere, at most 5) above the folders, 12 in all; a pin opens as saved.
    reset();
    startEdit();
    const sug = () => ({ head: ($('#suggest .s-head') || {}).textContent || '', rows: [...$('#suggest').querySelectorAll('.opt')].map((o) => o.textContent),
      shown: !$('#suggest').hidden, expanded: $('#address').getAttribute('aria-expanded') });
    check('pins: the address field opens with the pins first, under Quick access', sug(),
      { head: 'Quick access', rows: ['tv/srv/tv', 'Movies/data/films', 'inup/in'], shown: true, expanded: 'true' });
    const addr = $('#address');
    const typeAddr = (v) => {
      addr.value = v;
      addr.dispatchEvent(new Event('input', { bubbles: true }));
    };
    typeAddr('FILM');
    check('pins: ... typing filters them, ignoring case, name or path', sug().rows, ['Movies/data/films']);
    key(addr, 'ArrowDown');
    check('pins: ... ↓ highlights it, the field shows its path', [addr.value, state.addr.sel], ['/data/films', 0]);
    key(addr, 'Escape');
    check('pins: ... Esc gives the text typed back', [addr.value, sug().shown], ['FILM', false]);
    endEdit(false);
    startEdit();
    key(addr, 'ArrowDown');
    key(addr, 'Escape');
    check('pins: ... untouched, Esc gives the address it opened with back', addr.value, '/srv');
    typeAddr('');
    key(addr, 'ArrowDown');
    key(addr, 'ArrowDown');
    key(addr, 'Tab');
    check('pins: ... Tab completes a pin\'s path', addr.value, '/data/films/');
    typeAddr('');
    const tabLeaves = key(addr, 'Tab');
    check('pins: ... untouched, nothing highlighted: Tab leaves the field (no pin completed)', [tabLeaves, addr.value], [false, '']);
    state.addr.cache.set('Main\n/srv/', ['music']);
    typeAddr('/srv/');
    const pinFirst = state.addr.shown[0] && !!state.addr.shown[0].pin;
    key(addr, 'Tab');
    check('pins: ... typed, a pin listed first: Tab completes the first folder, not the pin', [pinFirst, addr.value], [true, '/srv/music/']);
    state.addr.cache.delete('Main\n/srv/');
    typeAddr('');
    key(addr, 'ArrowDown');
    sent.length = 0;
    key(addr, 'Enter');
    check('pins: ... Enter on a pin opens it as saved (not as typed)', lastOf('browse'), { type: 'browse', id: b.id, remote: 'Main', path: '/srv/tv', pin: true });
    onBrowseResult({ type: 'browseResult', id: b.id, remote: 'Main', pin: true, path: '/srv/tv', top: false, error: 'Not found on Main: /srv/tv', failure: 'notFound', items: [] });
    check('pins: ... its failure shows in the field\'s list, with Unpin', [state.addr.editing, ($('#suggest .err') || {}).textContent, !!$('#suggest .err [data-act="unpin-gone"]')],
      [true, 'Not found on Main: /srv/tv · Unpin', true]);
    sent.length = 0;
    $('#suggest .err [data-act="unpin-gone"]').click();
    check('pins: ... Unpin there', [sent, !!$('#suggest .err')], [[{ type: 'pinsRemove', server: 'Main', path: '/srv/tv' }], false]);
    pinsMsg(three());
    typeAddr('');
    sent.length = 0;
    $('#suggest .opt[data-i="1"]').dispatchEvent(new MouseEvent('click', { bubbles: true }));
    check('pins: ... a click on a pin opens it', lastOf('browse'), { type: 'browse', id: b.id, remote: 'Main', path: '/data/films', pin: true });
    b.typed = null;
    b.loading = false;
    quiet();
    const many = { Main: Array.from({ length: 20 }, (_, i) => ({ path: `/p/d${i}` })) };
    pinsMsg(many);
    reset();
    startEdit();
    const untouched = sug().rows.length;
    state.addr.cache.set('Main\n/p/', Array.from({ length: 10 }, (_, i) => `f${i}`));
    typeAddr('/p/');
    check('pins: ... 12 at most untouched; typed, 5 pins then the folders, 12 in all', [untouched, state.addr.shown.filter((s) => s.pin).length, state.addr.shown.length],
      [12, 5, 12]);
    quiet();
    pinsMsg(three());
    state.remote = ALL;
    reset('Main', '/srv');
    startEdit();
    check('pins: ... in All servers as Server:path, each server\'s', sug().rows, ['tvMain:/srv/tv', 'MoviesMain:/data/films', 'inMain:up/in', 'xMain2:/m2/x']);
    quiet();
    state.remote = 'Main';

    // The address field's own error (PINS.md 3.10): shown in its list while it is open (the field
    // keeps the focus after Enter), in the footer once it closes.
    reset();
    startEdit();
    typeAddr('nope');
    sent.length = 0;
    key(addr, 'Enter');
    check('pins: a typed path goes as typed', lastOf('browse'), { type: 'browse', id: b.id, remote: 'Main', path: 'nope', typed: true });
    onBrowseResult({ type: 'browseResult', id: b.id, remote: 'Main', typed: true, path: 'nope', top: false, error: 'Not found on Main: nope', failure: 'notFound', items: [] });
    check('address: a typed path\'s error shows while the field is open, described for a screen reader, no Unpin', [state.addr.editing, !$('#suggest').hidden,
      ($('#suggest .err') || {}).textContent, addr.getAttribute('aria-describedby'), $('#address-why').getAttribute('role'), status.textContent.includes('nope')],
    [true, true, 'Not found on Main: nope', 'address-why', 'alert', false]);
    key(addr, 'Escape');
    check('address: ... Esc closes the field, the error goes to the footer', [state.addr.editing, status.textContent, addr.getAttribute('aria-describedby')],
      [false, 'Not found on Main: nope', null]);
    startEdit();
    check('address: ... the field opened again starts afresh', [state.addr.error, !!$('#suggest .err')], ['', false]);
    quiet();
    state.remote = ALL;
    reset('', '', { top: true });
    startEdit();
    typeAddr('downloads');
    key(addr, 'Enter');
    check('address: ... at All servers\' top, a path without a server says so there too', ($('#suggest .err') || {}).textContent,
      'Start with a server\'s name, e.g. Main:downloads');
    quiet();
    state.remote = 'Main';

    // Delete: the confirmation names the pins that go; the result says it unpinned them.
    pinsMsg({ Main: [{ path: '/srv/tv' }, { path: '/srv/./tv/s1', name: 'S1' }, { path: '/srv/tv2' }] });
    reset();
    pick(0);
    deleteRows([state.hits[0]]);
    check('pins: Delete of a pinned folder: its pins (and those below it, however spelled) named', $('#modal-body .fo-pins').textContent,
      '2 of these folders are in Quick access: their pins go too.');
    closeModal(false);
    pinsMsg(three());
    deleteRows([state.hits[0]]);
    const d = modal.del;
    check('pins: ... one: by its name', $('#modal-body .fo-pins').textContent, 'tv is in Quick access: its pin goes too.');
    closeModal(false);
    deleteRows([state.hits[1]]);
    check('pins: ... none: no line', $('#modal-body .fo-pins'), null);
    closeModal(false);
    sent.length = 0;
    ops.waits.clear();
    startDelete(d);
    onFilesDone({ type: 'filesDone', token: lastOf('filesDelete').token, ok: true, files: 0, folders: 1, bytes: 0, left: 0, entries: [], skipped: 0, failed: 0 });
    check('pins: ... a delete that ran to its end says it unpinned it', said(), 'Deleted 1 folder; unpinned tv');
    startDelete(d);
    onFilesDone({ type: 'filesDone', token: lastOf('filesDelete').token, ok: false, stopped: true, files: 0, folders: 0, bytes: 0, left: 1, entries: [], skipped: 0, failed: 0 });
    check('pins: ... one that ended early doesn\'t', said(), 'Delete cancelled: nothing deleted, 1 still there');
    quiet();

    // Remove: its pinned folders go too, said when it has some.
    onSettingsAction('remove', 'Main');
    const removeMain = $('#modal-body').textContent;
    closeModal(false);
    onSettingsAction('remove', 'Box.Guest');
    const removeGuest = $('#modal-body').textContent;
    closeModal(false);
    check('pins: the Remove dialog names its pinned folders', [removeMain.includes('its file list, its pinned folders and what grab learned'),
      removeGuest.includes('its file list and what grab learned')], [true, true]);

    // 100 pins on one server: the list scrolls past about 12 rows; Alt+9 is the ninth.
    const hundred = { Main: Array.from({ length: 100 }, (_, i) => ({ path: `/h/d${String(i).padStart(3, '0')}` })) };
    pinsMsg(hundred);
    reset();
    const t0 = performance.now();
    btn.click();
    const openMs = performance.now() - t0;
    check('pins: 100 pins: all listed, Alt hints on the first nine, the list scrolls (12 rows or so shown)',
      [list.querySelectorAll('.opt').length, list.querySelectorAll('.p-key').length, list.scrollHeight > list.clientHeight, list.clientHeight <= 372, list.clientHeight >= 300],
      [100, 9, true, true, true]);
    const t1 = performance.now();
    lk('End');
    const endMs = performance.now() - t1;
    check('pins: ... End reaches the last, scrolled into view', [quick.sel, optEl(99).getBoundingClientRect().bottom <= list.getBoundingClientRect().bottom + 1], [99, true]);
    out.push(`INFO pins: 100 pins: the list opens in ${openMs.toFixed(1)} ms, End in ${endMs.toFixed(1)} ms`);
    closePins();
    sent.length = 0;
    key($('#results'), '9', { altKey: true, code: 'Digit9' });
    check('pins: ... Alt+9 opens the ninth', lastOf('browse').path, '/h/d008');
    b.typed = null;
    b.loading = false;
    quiet();

    // Light and dark: the new parts take the theme's tokens (app.css redefines them for dark).
    const token = (name, prop = 'color') => {
      const probe = document.createElement('span');
      probe.style[prop] = `var(--${name})`;
      document.body.append(probe);
      const c = getComputedStyle(probe)[prop];
      probe.remove();
      return c;
    };
    pinsMsg(three());
    reset('Main', '/srv/tv');
    quick.gone.set(goneKey('Main', '/data/films'), 'not found');
    btn.click();
    lk('ArrowDown');
    const colours = [getComputedStyle(btn).color === token('accent'), getComputedStyle(optEl(0)).backgroundColor === token('sel', 'backgroundColor'),
      getComputedStyle(optEl(0).querySelector('.p-path')).color === token('muted'), getComputedStyle(optEl(1).querySelector('.p-note')).color === token('danger'),
      getComputedStyle(list.querySelector('.p-head')).color === token('muted'), getComputedStyle($('#pins')).backgroundColor === token('panel', 'backgroundColor'),
      getComputedStyle($('#pins-drop')).backgroundColor === token('accent', 'backgroundColor')];
    // Unpin all…: a heading's (All servers) a link in the accent, the footer's reason muted, a footer
    // entry shaded with the hover colour.
    state.remote = ALL;
    renderPinsList();
    shadeFoot($('#pins-here'));
    colours.push(getComputedStyle(list.querySelector('.p-clear')).color === token('accent'), getComputedStyle($('#pins-all .note')).color === token('muted'),
      getComputedStyle($('#pins-here')).backgroundColor === token('hover', 'backgroundColor'),
      getComputedStyle($('#pins-all')).backgroundColor !== token('hover', 'backgroundColor'));
    state.remote = 'Main';
    closePins();
    unpinFolder('Main', '/srv/tv');
    pinsMsg({ ...three(), Main: three().Main.slice(1) });
    colours.push(getComputedStyle($('#ops-act')).color === token('accent'), getComputedStyle($('#ops-sep')).color === token('muted'));
    startEdit();
    colours.push(getComputedStyle($('#suggest .s-head')).color === token('muted'), getComputedStyle($('#suggest .s-path')).color === token('muted'));
    state.addr.error = 'x';
    state.addr.unpin = { server: 'Main', path: '/x' };
    renderSuggest();
    colours.push(getComputedStyle($('#suggest .err')).color === token('danger'), getComputedStyle($('#suggest .err .link')).color === token('accent'));
    check('pins: light and dark: the new parts take the theme\'s colours', colours, Array(colours.length).fill(true));

    quiet();
    quick.pins = {};
    quick.gone.clear();
    ops.accounts.clear();
    Object.assign(b, browseWas);
    state.nav = navWas;
    state.hits = hitsWas;
    state.remotes = remotesWas;
    state.remote = remoteWas;
    setPicks([]);
    state.cursor = -1;
    renderRows();
    renderBrowseBar();
  }

  // ---- save-to rules (SAVETO.md, chunk 1a): a removed server's Save to forgotten (3.10) -------------
  // The page keeps its own copy of each server's Save to and lays it over every init's (a folder
  // typed but not used yet wins), so at each init it forgets the folders of servers no longer in
  // the list; All servers' ('*') stays, and so does everything while grab.conf can't be read.
  {
    const b = state.browse;
    const browseWas = { ...b };
    const remotesWas = state.remotes;
    const remoteWas = state.remote;
    const destinationsWas = state.destinations;
    const recentWas = state.recentLoaded;
    const splitWas = split.loaded;
    state.recentLoaded = true;
    split.loaded = true;
    const two = [{ name: 'Main', host: 'h', user: 'u' }, { name: 'Main2', host: 'h', user: 'u' }];
    const init = (remotes, destinations, over = {}) => onInit({ type: 'init', version: 't', remotes, remote: 'Main', destinations,
      defaultDest: state.defaultDest, theme: state.theme, sort: sortToSave(state.sort), pins: {}, ...over });
    const dests = () => Object.entries(state.destinations).sort(([x], [y]) => (x < y ? -1 : 1));
    state.destinations = {};
    init(two, { Main: 'C:\\M', Main2: 'C:\\M2', '*': 'C:\\All' });
    state.destinations.Main = 'C:\\typed'; // typed into the field, not used yet
    state.destinations.Main2 = 'C:\\typed2';
    check('save-to: init brings each server\'s Save to, the page\'s own typed ones over it', dests(),
      [['*', 'C:\\All'], ['Main', 'C:\\typed'], ['Main2', 'C:\\typed2']]);
    // Main2 removed: the backend's copy is gone from the init, and the page's own goes too.
    init([two[0]], { Main: 'C:\\M', '*': 'C:\\All' });
    check('save-to: a removed server\'s Save to goes at the next init, the others\' and All servers\' stay (3.10)', dests(),
      [['*', 'C:\\All'], ['Main', 'C:\\typed']]);
    // A server of that name added again starts with the Downloads folder, not the old one.
    init(two, { Main: 'C:\\M', '*': 'C:\\All' });
    check('save-to: a server of that name added in the same session has no Save to of the old one', dests(),
      [['*', 'C:\\All'], ['Main', 'C:\\typed']]);
    // `grab server remove Main2` in a terminal (no init), then the window's Add of Main2: its init
    // lists Main2 again and names it in destinationsGone, so the page's own folder goes too.
    state.destinations.Main2 = 'C:\\old2';
    init(two, { Main: 'C:\\M', '*': 'C:\\All' }, { destinationsGone: ['Main2'] });
    const afterAdd = dests();
    init(two, { Main: 'C:\\M', '*': 'C:\\All' });
    state.destinations.Main2 = 'C:\\new2';
    init(two, { Main: 'C:\\M', '*': 'C:\\All' });
    check('save-to: an init naming a server in destinationsGone drops the page\'s own Save to for it, once (3.10)',
      [afterAdd, state.destinations.Main2], [[['*', 'C:\\All'], ['Main', 'C:\\typed']], 'C:\\new2']);
    delete state.destinations.Main2;
    // grab.conf can't be read (no servers listed): nothing is forgotten.
    state.destinations.Main2 = 'C:\\typed2';
    init([], { Main: 'C:\\M' }, { configError: 'grab.conf: line 3: x', configPath: 'C:\\x\\grab.conf' });
    check('save-to: while grab.conf can\'t be read no Save to is forgotten', dests(),
      [['*', 'C:\\All'], ['Main', 'C:\\typed'], ['Main2', 'C:\\typed2']]);
    init(two, {});
    showBanner('');
    state.configBanner = false;

    // The rules: from every init, and from each answer ("saveTo"), which says a refusal in the banner.
    const rules = () => ({ Main: { home: '/home/u', rules: [{ folder: 'downloads/tv', to: 'E:\\Series' }] } });
    init(two, {}, { saveTo: { servers: rules() } });
    const fromInit = state.saveTo;
    init(two, {}, { saveTo: { servers: {} } });
    const emptied = state.saveTo;
    init(two, {}, {});
    check('save-to: init brings the rules, and every init after it replaces them (none: none)', [fromInit, emptied, state.saveTo],
      [rules(), {}, {}]);
    onSaveTo({ type: 'saveTo', servers: rules() });
    const answered = [state.saveTo, $('#banner').hidden];
    onSaveTo({ type: 'saveTo', servers: {}, error: 'tv already saves to E:\\Series.' });
    // Chunk 2a: a refusal is said in Browse's footer (or under Settings' list), never the banner.
    check('save-to: an answer replaces the rules; one with a refusal says it in the footer, in red, not in the banner',
      [answered, state.saveTo, $('#banner').hidden, $('#ops-text').textContent, $('#ops').classList.contains('bad')],
      [[rules(), true], {}, true, 'tv already saves to E:\\Series.', true]);
    ops.result = null;
    renderOps();
    onSaveTo({ type: 'saveTo', servers: [] });
    check('save-to: rules that aren\'t an object are none', state.saveTo, {});
    showBanner('');
    check('save-to: nothing is sent to the backend by any of this', sent.filter((m) => m.type.startsWith('saveTo')), []);

    // A Download says whose Save to it used (SAVETO.md 3.7, 3.10's first quirk): under All servers
    // its folder is All servers' own ('*'), never each server's of its picks; the backend
    // remembers it only for picks that went to Save to. Download to… is this once ('once') and
    // remembers nothing. The answers to the space and existing-file questions send the same.
    const queueWas = state.queue;
    state.queue = [];
    const picks = [{ remote: 'Main', path: 'tv/a.mkv', name: 'a.mkv', size: 1 }, { remote: 'Main2', path: 'film/b.mkv', name: 'b.mkv', size: 2 }];
    const enqueued = () => sent.filter((m) => m.type === 'enqueue').map((m) => [m.dest, m.once, m.rememberAs, 'remember' in m, m.groups.length,
      m.existing, m.force]);
    state.remote = ALL;
    state.destinations[ALL] = 'C:\\All'; // Save to lives in the page's state, not in the field's text (chunk 2b)
    sent.length = 0;
    download(picks);
    check('save-to: a Download under All servers remembers its Save to as All servers\', not as each pick\'s server\'s (3.10)',
      enqueued(), [['C:\\All', false, '*', false, 2, undefined, undefined]]);
    sent.length = 0;
    onSpaceShort({ type: 'spaceShort', drive: 'C:', need: 3, queued: 0, free: 1 });
    $('#modal-ok').click();
    onExisting({ type: 'existing', ask: { count: 1, files: [{ name: 'a.mkv', size: 1, modified: 0, mineSize: 9, mineModified: 0 }] } });
    [...document.querySelectorAll('#modal .modal-extra')].find((x) => x.textContent === 'Skip').click();
    check('save-to: Download anyway and the existing-file answer send the same Download again, once and rememberAs with it',
      enqueued(), [['C:\\All', false, '*', false, 2, undefined, true], ['C:\\All', false, '*', false, 2, 'skip', undefined]]);
    state.remote = 'Main';
    state.destinations.Main = 'C:\\Main';
    sent.length = 0;
    download(picks.slice(0, 1), 'D:\\Once');
    check('save-to: Download to… goes this once and remembers no Save to', enqueued(), [['D:\\Once', true, undefined, false, 1, undefined, undefined]]);
    sent.length = 0;
    download(picks.slice(0, 1));
    check('save-to: a Download on one server names that server', enqueued(), [['C:\\Main', false, 'Main', false, 1, undefined, undefined]]);
    state.queue = queueWas;
    showBanner('');

    state.destinations = destinationsWas;
    state.recentLoaded = recentWas;
    split.loaded = splitWas;
    Object.assign(b, browseWas);
    state.remotes = remotesWas;
    state.remote = remoteWas;
    ops.accounts.clear();
    renderRemotes();
    renderRows();
    renderBrowseBar();
    sent.length = 0;
  }

  // ---- save-to rules (SAVETO.md, chunk 2a): making them in Browse's menus and Settings → Transfers ----
  // "Always save … to…" on a folder row, a root row and a folder hit (on the hit's server), the list's
  // empty part and the crumbs, after Download to… or beside Pin; none on files, several rows, server
  // rows, a top, '/', the login folder or search results; shown on a read-only server; a long name cut
  // in the middle; Change where… and Stop saving… on a folder with its own rule (however spelled).
  // The picker's message (its title's folder whole), the change sent, the footer's line with Undo, a
  // refusal there and never in the banner. Settings' list grouped by server in the servers' order,
  // each sorted by folder, its Change…, ✕ and Undo under it, the keys kept; Add a rule: the servers
  // Browse shows (no jump-only one), the folder typed, Choose…, refusals beside their box, Enter and
  // Esc; Find a setting; the Remove dialog's words; the menu by the keys; the theme's colours.
  {
    const b = state.browse;
    const browseWas = { ...b };
    const hitsWas = state.hits;
    const remotesWas = state.remotes;
    const remoteWas = state.remote;
    const saveToWas = state.saveTo;
    const pinsWas = quick.pins;
    const serversWas = settings.servers;
    const destinationsWas = { ...state.destinations };
    const sentOf = (type) => sent.filter((m) => m.type === type);
    const lastOf = (type) => sentOf(type).pop();
    const labels = (items) => items.map((m) => (m === '-' ? '-' : m.heading ? `# ${m.heading}` : `${m.label}${m.disabled ? ' (off)' : ''}`));
    const entry = (items, label) => items.find((m) => m.label === label);
    const ruled = (items) => labels(items).filter((l) => /^(Always save |Change where |Stop saving )/.test(l));
    const line = () => ({ text: $('#ops').hidden ? '' : $('#ops-text').textContent, act: $('#ops-act').hidden ? null : $('#ops-act').textContent,
      bad: $('#ops').classList.contains('bad') });
    const under = () => ({ text: ($('#saveto-said .saveto-said-text') || { textContent: '' }).textContent,
      act: ($('#saveto-said [data-act="undo"]') || { textContent: null }).textContent, bad: $('#saveto-said').classList.contains('bad') });
    const answer = (servers, extra = {}) => onSaveTo({ type: 'saveTo', servers, ...extra });
    const picked = (path, purpose = 'saveToRule') => onFolderPicked({ type: 'folderPicked', path, purpose });
    const items = [{ name: 'tv', path: 'downloads/tv', dir: true, remote: 'Main' }, { name: 'film', path: 'downloads/film', dir: true, remote: 'Main' },
      { name: 'a.mkv', path: 'downloads/a.mkv', remote: 'Main', size: 3 }];
    const reset = (server = 'Main', path = 'downloads', more = {}) => {
      Object.assign(b, { inited: true, server, path, top: false, under: null, loading: false, error: '', uploadable: true, severalRoots: false,
        typed: null, crumbs: path.split('/').filter(Boolean).map((n, i, a) => ({ name: n, path: a.slice(0, i + 1).join('/') })),
        items: items.map((it) => ({ ...it, remote: server })), pendingSelect: null, ...more });
      state.hits = b.items.slice();
      setPicks([]);
      state.cursor = 0;
      renderRows();
      renderBrowseBar();
    };
    const pick = (i) => {
      setPicks([i]);
      state.cursor = i;
      renderRows();
    };
    const quiet = () => {
      sent.length = 0;
      ops.result = null;
      ops.over = null;
      saveTo.want = null;
      saveTo.picking = null;
      clearTimeout(saveTo.saidTimer);
      saveTo.said = null;
      renderSaveToSaid();
      closeMenu();
      if (modal) closeModal(false);
      renderOps();
    };
    const tvRule = () => ({ Main: { home: '/home/u', rules: [{ folder: 'downloads/tv', to: 'E:\\Series' }] } });
    state.remotes = [{ name: 'Main', host: 'h', user: 'u' }, { name: 'Main2', host: 'h', user: 'u' }, { name: 'Box.Guest', host: 'b', user: 'g' }];
    state.remote = 'Main';
    ops.accounts.clear();
    ops.asking.clear();
    ops.accounts.set('Main', { readOnly: false, free: null, home: '/home/u', copyData: true });
    ops.accounts.set('Main2', { readOnly: false, free: null, home: '/home/u', copyData: true });
    ops.accounts.set('Box.Guest', { readOnly: true, free: null, home: '/home/g', copyData: true });
    quick.pins = {};
    takeSaveTo({ servers: tvRule() });
    state.destinations.Main = 'C:\\Downloads'; // Save to: the page's state, which the field shows (chunk 2b)
    quiet();
    reset();

    // The menus: a folder row after Download to…; its own rule's Change and Stop; none on a file or several rows.
    pick(1); // film: no rule
    check('save-to: a folder row: Always save film to… after Download to…', labels(resultMenu()).slice(0, 5),
      ['Open', 'Pin to Quick access', 'Download', 'Download to…', 'Always save film to…']);
    pick(0); // tv: its own rule
    check('save-to: a folder with its own rule: Change where tv saves… and Stop saving tv to E:\\Series instead', labels(resultMenu()).slice(3, 6),
      ['Download to…', 'Change where tv saves…', 'Stop saving tv to E:\\Series']);
    takeSaveTo({ servers: { Main: { home: '/home/u', rules: [{ folder: '/home/u/downloads/tv', to: 'E:\\Series' }] } } });
    check('save-to: ... a rule spelled from "/" is the same folder, by the login folder', ruled(resultMenu()),
      ['Change where tv saves…', 'Stop saving tv to E:\\Series']);
    takeSaveTo({ servers: tvRule() });
    pick(2);
    const fileRow = ruled(resultMenu());
    setPicks([0, 1]);
    check('save-to: none on a file row or on several rows', [fileRow, ruled(resultMenu())], [[], []]);
    // Server rows, root rows of several, the login folder '~', '/', and the login folder spelled from '/'.
    reset('', '', { top: true });
    state.hits = [{ name: 'Main', path: '', dir: true, server: 'Main', remote: 'Main' }];
    pick(0);
    const serverRow = labels(resultMenu());
    reset('Main', '', { top: true, severalRoots: true, uploadable: false });
    state.hits = [{ name: '~', path: '', dir: true, remote: 'Main' }, { name: '/', path: '/', dir: true, remote: 'Main' },
      { name: '/home/u', path: '/home/u', dir: true, remote: 'Main' }, { name: '/srv/tv', path: '/srv/tv', dir: true, remote: 'Main' }];
    const roots = [0, 1, 2, 3].map((i) => {
      pick(i);
      return ruled(resultMenu());
    });
    check('save-to: a server row: Open only; of several roots only a folder (not ~, / or the login folder spelled from /)', [serverRow, roots],
      [['Open'], [[], [], [], ['Always save tv to…']]]);
    // A read-only server: a rule is local, never greyed.
    reset('Box.Guest');
    pick(1);
    check('save-to: read-only: offered, not greyed, on a folder row and the empty part', [ruled(resultMenu()), ruled(folderMenu())],
      [['Always save film to…'], ['Always save downloads to…']]);
    // A long name cut in the middle in the entries; the picker gets the whole folder.
    reset();
    state.hits = [{ name: 'Lioness.S03.1080p.WEB.h264-WEB-GRP', path: 'downloads/Lioness.S03.1080p.WEB.h264-WEB-GRP', dir: true, remote: 'Main' }];
    pick(0);
    const longAlways = ruled(resultMenu());
    sent.length = 0;
    entry(resultMenu(), 'Always save Lioness.S0…4-WEB-GRP to…').act();
    const longPick = lastOf('pickFolder');
    takeSaveTo({ servers: { Main: { home: '/home/u', rules: [{ folder: 'downloads/Lioness.S03.1080p.WEB.h264-WEB-GRP',
      to: 'E:\\Media\\Television Series\\Currently Watching' }] } } });
    check('save-to: a long name and folder cut in the middle in the menu; the picker gets the folder whole',
      [longAlways, ruled(resultMenu()), longPick],
      [['Always save Lioness.S0…4-WEB-GRP to…'], ['Change where Lioness.S0…4-WEB-GRP saves…', 'Stop saving Lioness.S0…4-WEB-GRP to E:\\Media\\Tel…ly Watching'],
        { type: 'pickFolder', current: 'C:\\Downloads', purpose: 'saveToRule', folder: 'downloads/Lioness.S03.1080p.WEB.h264-WEB-GRP' }]);
    check('save-to: cutMiddle keeps what fits whole', [cutMiddle('a'.repeat(20), 20), cutMiddle('b'.repeat(21), 20)],
      ['a'.repeat(20), `${'b'.repeat(10)}…${'b'.repeat(9)}`]);
    takeSaveTo({ servers: tvRule() });
    quiet();
    // A folder hit: on the hit's own server, under All servers.
    reset();
    b.under = { query: 'x', path: 'downloads', all: true, whole: true, name: 'All servers' };
    state.hits = [{ name: 'x', path: '/m2/x', dir: true, remote: 'Main2' }, { name: 'tv', path: 'downloads/tv', dir: true, remote: 'Main' }];
    pick(0);
    entry(resultMenu(), 'Always save x to…').act();
    pick(1);
    check('save-to: folder hits: on the hit\'s own server (Main2\'s x has none; Main\'s tv its rule)', [lastOf('pickFolder').folder, ruled(resultMenu())],
      ['/m2/x', ['Change where tv saves…', 'Stop saving tv to E:\\Series']]);
    sent.length = 0;
    picked('E:\\X');
    check('save-to: ... the rule is made on that server', sent, [{ type: 'saveToAdd', server: 'Main2', folder: '/m2/x', to: 'E:\\X' }]);
    check('save-to: ... and none for the empty part of search results', ruled(folderMenu()), []);
    quiet();
    // The empty part: the open folder, beside Pin; none at a top, All servers' top or the login folder of several roots.
    reset('Main', 'downloads/tv');
    const emptyTv = labels(folderMenu()).slice(0, 4);
    reset();
    const emptyDl = labels(folderMenu()).slice(0, 3);
    const noRule = [];
    reset('Main', '', { top: true });
    noRule.push(ruled(folderMenu()).length);
    reset('', '', { top: true });
    noRule.push(ruled(folderMenu()).length);
    reset('Main', '', { top: false, severalRoots: true });
    noRule.push(ruled(folderMenu()).length);
    check('save-to: the empty part: the open folder\'s rule beside Pin; none at a top, All servers\' top or the login folder of several roots',
      [emptyTv, emptyDl, noRule], [['Pin to Quick access', 'Change where tv saves…', 'Stop saving tv to E:\\Series', '-'],
        ['Pin to Quick access', 'Always save downloads to…', '-'], [0, 0, 0]]);
    // The crumbs: a folder's, beside Pin; the server's none.
    reset('Main', 'downloads/tv');
    const crumb = (i) => {
      closeMenu();
      $(`#crumbs [data-menu="${i}"]`).dispatchEvent(new MouseEvent('contextmenu', { bubbles: true, cancelable: true, clientX: 50, clientY: 50 }));
      return [...$('#menu').querySelectorAll('button')].map((x) => x.querySelector('.text').textContent);
    };
    check('save-to: a crumb\'s menu: its folder\'s rule beside Pin; the server\'s crumb none', [crumb(2), crumb(1), crumb(0)],
      [['Pin to Quick access', 'Change where tv saves…', 'Stop saving tv to E:\\Series', 'Copy path', 'Edit address'],
        ['Pin to Quick access', 'Always save downloads to…', 'Copy path', 'Edit address'], ['Edit address']]);
    sent.length = 0;
    closeMenu();
    crumb(1);
    [...$('#menu').querySelectorAll('button')].find((x) => x.textContent.startsWith('Always save')).click();
    check('save-to: ... a crumb\'s entry asks the picker for that crumb\'s folder, from Save to', lastOf('pickFolder'),
      { type: 'pickFolder', current: 'C:\\Downloads', purpose: 'saveToRule', folder: 'downloads' });
    quiet();

    // Made: the picker's folder sent, said once the answer shows it, "Downloads from film now go to E:\Films · Undo".
    reset();
    pick(1);
    entry(resultMenu(), 'Always save film to…').act();
    const asked = lastOf('pickFolder');
    picked('E:\\Films');
    check('save-to: Always save film to…: the picker from Save to, then saveToAdd with the folder exactly as the row has it; nothing said yet',
      [asked, sentOf('saveToAdd'), line().text], [{ type: 'pickFolder', current: 'C:\\Downloads', purpose: 'saveToRule', folder: 'downloads/film' },
        [{ type: 'saveToAdd', server: 'Main', folder: 'downloads/film', to: 'E:\\Films' }], '']);
    const withFilm = () => ({ Main: { home: '/home/u', rules: [...tvRule().Main.rules, { folder: 'downloads/film', to: 'E:\\Films' }] } });
    answer(withFilm());
    check('save-to: ... then "Downloads from film now go to E:\\Films · Undo" in the footer for 8 s', [line(), ops.result.until - ops.result.from],
      [{ text: 'Downloads from film now go to E:\\Films', act: 'Undo', bad: false }, 8000]);
    sent.length = 0;
    $('#ops-act').click();
    check('save-to: Undo takes the rule back', sent, [{ type: 'saveToRemove', server: 'Main', folder: 'downloads/film' }]);
    answer(tvRule());
    check('save-to: ... said once gone, no Undo of the Undo', line(), { text: 'Downloads from film go to Save to again', act: null, bad: false });
    quiet();
    // Cancelled: nothing sent; the same folder picked again for a change: nothing sent.
    entry(resultMenu(), 'Always save film to…').act();
    const cancelled = sent.filter((m) => m.type !== 'pickFolder');
    pick(0);
    entry(resultMenu(), 'Change where tv saves…').act();
    const changeAsk = lastOf('pickFolder');
    picked('E:\\Series');
    check('save-to: Change where tv saves…: the picker from the rule\'s folder; the same folder picked sends nothing; a cancelled one nothing',
      [changeAsk, sent.filter((m) => m.type !== 'pickFolder'), cancelled],
      [{ type: 'pickFolder', current: 'E:\\Series', purpose: 'saveToRule', folder: 'downloads/tv' }, [], []]);
    entry(resultMenu(), 'Change where tv saves…').act();
    picked('E:\\TV');
    check('save-to: ... another folder: saveToChange', lastOf('saveToChange'), { type: 'saveToChange', server: 'Main', folder: 'downloads/tv', to: 'E:\\TV' });
    answer({ Main: { home: '/home/u', rules: [{ folder: 'downloads/tv', to: 'E:\\TV' }] } });
    const changedLine = line();
    sent.length = 0;
    $('#ops-act').click();
    check('save-to: ... "Downloads from tv now go to E:\\TV · Undo"; Undo sends the old folder back', [changedLine, sent],
      [{ text: 'Downloads from tv now go to E:\\TV', act: 'Undo', bad: false }, [{ type: 'saveToChange', server: 'Main', folder: 'downloads/tv', to: 'E:\\Series' }]]);
    answer(tvRule());
    check('save-to: ... said once back', line(), { text: 'Downloads from tv now go to E:\\Series', act: null, bad: false });
    quiet();
    // Stop saving: no question; Undo makes it again as it was.
    pick(0);
    entry(resultMenu(), 'Stop saving tv to E:\\Series').act();
    check('save-to: Stop saving tv to E:\\Series sends saveToRemove at once, no question', [sent, !!modal],
      [[{ type: 'saveToRemove', server: 'Main', folder: 'downloads/tv' }], false]);
    answer({});
    const stoppedLine = line();
    sent.length = 0;
    $('#ops-act').click();
    check('save-to: ... "Downloads from tv go to Save to again · Undo"; Undo makes it again (the folder as it was, not typed)', [stoppedLine, sent],
      [{ text: 'Downloads from tv go to Save to again', act: 'Undo', bad: false }, [{ type: 'saveToAdd', server: 'Main', folder: 'downloads/tv', to: 'E:\\Series' }]]);
    answer(tvRule());
    quiet();
    // A refusal: in red in the footer, never the banner; the rules as they are.
    pick(1);
    entry(resultMenu(), 'Always save film to…').act();
    picked('E:\\Films');
    answer(tvRule(), { error: 'grab couldn\'t save the save-to rules: disk full', field: '' });
    check('save-to: a refusal in red in the footer, not in the banner', [line(), $('#banner').hidden, saveTo.want],
      [{ text: 'grab couldn\'t save the save-to rules: disk full', act: null, bad: true }, true, null]);
    quiet();

    // The menu by the keys: Shift+F10 on the list opens the row's menu, its first entry shaded; the arrows reach the rule's entry.
    pick(1);
    $('#results').focus();
    $('#results').dispatchEvent(new KeyboardEvent('keydown', { key: 'F10', shiftKey: true, bubbles: true, cancelable: true }));
    const firstShaded = document.activeElement.textContent;
    const down = () => $('#menu').dispatchEvent(new KeyboardEvent('keydown', { key: 'ArrowDown', bubbles: true, cancelable: true }));
    for (let i = 0; i < 4; i++) down();
    const shaded = document.activeElement.querySelector('.text').textContent;
    sent.length = 0;
    document.activeElement.click(); // Enter presses the shaded entry (a button)
    const byKeys = lastOf('pickFolder');
    $('#results').dispatchEvent(new KeyboardEvent('keydown', { key: 'ContextMenu', bubbles: true, cancelable: true }));
    $('#menu').dispatchEvent(new KeyboardEvent('keydown', { key: 'Escape', bubbles: true, cancelable: true }));
    check('save-to: by the keys: Shift+F10, ↓ to Always save film to…, Enter asks the picker; the menu key opens it, Esc closes it',
      [firstShaded.startsWith('Open'), shaded, byKeys && byKeys.folder, $('#menu').hidden, document.activeElement === $('#results')],
      [true, 'Always save film to…', 'downloads/film', true, true]);
    quiet();

    // Settings → Transfers: the list, by server in the servers' order (not A to Z), each by folder.
    openSettings(false, 'transfers');
    takeSaveTo({ servers: {} });
    const noneText = $('#saveto-list').textContent;
    const groups = () => [...$('#saveto-list').querySelectorAll('.saveto-group')].map((g) => [g.querySelector('.saveto-server').textContent,
      ...[...g.querySelectorAll('.saveto-rule')].map((r) => `${r.querySelector('.saveto-folder').textContent} → ${r.querySelector('.saveto-to').textContent}`)]);
    takeSaveTo({ servers: {
      'Box.Guest': { home: '', rules: [{ folder: 'movies/new', to: '\\\\nas\\media\\New' }] },
      Gone: { home: '', rules: [{ folder: 'x', to: 'E:\\X' }] },
      Main: { home: '/home/u', rules: [{ folder: 'downloads/tv', to: 'E:\\Series' }, { folder: 'downloads/film 10', to: 'E:\\Films' },
        { folder: 'downloads/film 9', to: 'E:\\Films9' }] },
    } });
    check('save-to: Settings: none yet says how to make one', noneText,
      'No rules yet. Right-click a folder in Browse and choose Always save … to…, or add one here.');
    check('save-to: Settings: grouped by server in the servers\' order, each by folder (9 before 10); a server not listed hidden', groups(),
      [['Main', 'downloads/film 9 → E:\\Films9', 'downloads/film 10 → E:\\Films', 'downloads/tv → E:\\Series'],
        ['Box.Guest', 'movies/new → \\\\nas\\media\\New']]);
    const tvRow = () => [...document.querySelectorAll('#saveto-list .saveto-rule')].find((r) => saveToRowOf(r).folder === 'downloads/tv');
    check('save-to: Settings: the paths whole on hover; Change… and ✕ named for a screen reader; the group named by its server',
      [tvRow().querySelector('.saveto-folder').title, tvRow().querySelector('.saveto-to').title,
        $(`#${tvRow().querySelector('[data-act="change"]').getAttribute('aria-describedby')}`).textContent,
        tvRow().querySelector('[data-act="remove"]').getAttribute('aria-label'),
        $(`#${$('#saveto-list .saveto-group').getAttribute('aria-labelledby')}`).textContent],
      ['downloads/tv', 'E:\\Series', 'downloads/tv', 'Stop saving tv on Main to E:\\Series', 'Main']);
    // Change… in the list: the picker from the rule's folder; said under the list.
    sent.length = 0;
    tvRow().querySelector('[data-act="change"]').focus();
    tvRow().querySelector('[data-act="change"]').click();
    const listAsk = lastOf('pickFolder');
    picked('E:\\TV');
    const listChange = lastOf('saveToChange');
    const after = (to) => ({ Main: { home: '/home/u', rules: [{ folder: 'downloads/tv', to }] } });
    answer(after('E:\\TV'));
    check('save-to: Settings: Change… asks the picker from the rule\'s folder, sends saveToChange, says it under the list; the keys stay on Change…',
      [listAsk, listChange, under(), line().text, document.activeElement === tvRow().querySelector('[data-act="change"]')],
      [{ type: 'pickFolder', current: 'E:\\Series', purpose: 'saveToRule', folder: 'downloads/tv' },
        { type: 'saveToChange', server: 'Main', folder: 'downloads/tv', to: 'E:\\TV' },
        { text: 'Downloads from tv now go to E:\\TV', act: 'Undo', bad: false }, '', true]);
    // ✕: no question; the row goes, the keys go to Undo, which makes it again.
    sent.length = 0;
    tvRow().querySelector('[data-act="remove"]').focus();
    tvRow().querySelector('[data-act="remove"]').click();
    const removed = sent.slice();
    answer({});
    const removedSaid = [under(), document.activeElement === $('#saveto-said [data-act="undo"]'), $('#saveto-list').textContent.startsWith('No rules yet')];
    sent.length = 0;
    $('#saveto-said [data-act="undo"]').click();
    check('save-to: Settings: ✕ sends saveToRemove, no question; "· Undo" under the list takes the keys; Undo makes it again',
      [removed, !!modal, removedSaid, sent, under().act],
      [[{ type: 'saveToRemove', server: 'Main', folder: 'downloads/tv' }], false,
        [{ text: 'Downloads from tv go to Save to again', act: 'Undo', bad: false }, true, true],
        [{ type: 'saveToAdd', server: 'Main', folder: 'downloads/tv', to: 'E:\\TV' }], null]);
    answer(after('E:\\TV'));
    check('save-to: ... said once back', under(), { text: 'Downloads from tv now go to E:\\TV', act: null, bad: false });
    // A folder whose name holds a bidi control: shown as a mark, sent exactly as the backend has it.
    takeSaveTo({ servers: { Main: { home: '/home/u', rules: [{ folder: 'downloads/odd\u202Etxt.exe', to: 'E:\\Odd' }] } } });
    sent.length = 0;
    $('#saveto-list [data-act="change"]').click();
    $('#saveto-list [data-act="remove"]').click();
    check('save-to: Settings: a bidi control in a folder shown as a mark, the folder sent exactly',
      [$('#saveto-list .saveto-folder').textContent, sent.map((m) => [m.type, m.folder])],
      ['downloads/odd⟨U+202E⟩txt.exe', [['pickFolder', 'downloads/odd\u202Etxt.exe'], ['saveToRemove', 'downloads/odd\u202Etxt.exe']]]);
    saveTo.picking = null;
    saveTo.want = null;
    takeSaveTo({ servers: after('E:\\TV') });
    // A refusal while Settings is open: under the list, in red.
    answer(after('E:\\TV'), { error: 'These rules were saved by a newer grab: update grab to change them.' });
    check('save-to: Settings: a refusal under the list in red, not the banner', [under(), $('#settings-banner').hidden, $('#banner').hidden],
      [{ text: 'These rules were saved by a newer grab: update grab to change them.', act: null, bad: true }, true, true]);
    quiet();

    // Add a rule: the servers Browse shows (none used only as a jump host), the one on screen picked; the keys in the folder box.
    settings.servers = [{ name: 'Main' }, { name: 'Bastion', jumpOnly: true }, { name: 'Main2' }, { name: 'Box.Guest' }];
    reset('Main2');
    sent.length = 0;
    $('#saveto-add').focus();
    $('#saveto-add').click();
    const opts = [...$('#sr-server').options].map((o) => o.textContent);
    check('save-to: Add a rule: a dialog with the servers Browse shows (no jump-only one), the one on screen picked, the keys in the folder box',
      [$('#modal-title').textContent, opts, $('#sr-server').selectedOptions[0].textContent, document.activeElement.id, $('#modal-ok').textContent,
        sent],
      ['Add a save-to rule', ['Main', 'Main2', 'Box.Guest'], 'Main2', 'sr-folder', 'Add', []]);
    // Empty boxes: said beside them, nothing sent.
    $('#modal-ok').click();
    const noFolder = [$('#sr-folder-why').textContent, $('#sr-folder').getAttribute('aria-invalid'), document.activeElement.id];
    $('#sr-folder').value = '~/downloads/tv';
    $('#sr-folder').dispatchEvent(new Event('input', { bubbles: true }));
    const cleared = $('#sr-folder-why').textContent;
    $('#modal-ok').click();
    check('save-to: Add: an empty folder or target is said beside its box, nothing sent; typing clears it',
      [noFolder, cleared, $('#sr-to-why').textContent, document.activeElement.id, sent],
      [['Type a folder on the server, such as downloads/tv.', 'true', 'sr-folder'], '', 'Type or choose a folder on this PC, such as E:\\Series.',
        'sr-to', []]);
    // Choose…: the picker from Save to of the server chosen (titled by the folder typed); the folder picked into the box.
    state.destinations.Main2 = 'D:\\M2';
    $('#sr-choose').click();
    const choose = lastOf('pickFolder');
    picked('E:\\Series', 'saveToTarget');
    delete state.destinations.Main2;
    check('save-to: Add: Choose… asks the picker from the server\'s Save to, titled by the folder typed; the folder picked goes in the box',
      [choose, $('#sr-to').value, $('#sr-to-why').textContent, document.activeElement.id, !!modal],
      [{ type: 'pickFolder', current: 'D:\\M2', purpose: 'saveToTarget', folder: '~/downloads/tv' }, 'E:\\Series', '', 'sr-to', true]);
    // Enter in a box: sent typed (the backend reads the folder as the address bar does); OK waits for the answer.
    sent.length = 0;
    $('#sr-to').dispatchEvent(new KeyboardEvent('keydown', { key: 'Enter', bubbles: true, cancelable: true }));
    const byEnter = sent.slice();
    $('#modal-ok').click();
    check('save-to: Add: Enter sends saveToAdd, typed; OK waits for the answer (a second press sends nothing)',
      [byEnter, sent.length, $('#modal-ok').disabled],
      [[{ type: 'saveToAdd', server: 'Main2', folder: '~/downloads/tv', to: 'E:\\Series', typed: true }], 1, true]);
    // Refusals beside the box they are about; the dialog stays.
    const refused = (field, error) => {
      answer({}, { error, field });
      const at = ['server', 'folder', 'to'].includes(field) ? field : '';
      const r = [$(at ? `#sr-${at}-why` : '#sr-why').textContent, at ? $(`#sr-${at}`).getAttribute('aria-invalid') : null,
        document.activeElement.id, !!modal, $('#modal-ok').disabled];
      $('#modal-ok').click(); // again, for the next answer
      return r;
    };
    check('save-to: Add: a refusal beside the box it is about (the PC folder, the server folder, the server), or under them all; the dialog stays',
      [refused('to', '"E:\\CON" can\'t be a folder on this PC: CON is a name Windows keeps for a device'),
        refused('folder', 'tv already saves to E:\\Series.'), refused('server', 'A server holds 100 save-to rules: remove one first.'),
        refused('', 'grab couldn\'t save the save-to rules: disk full')],
      [['"E:\\CON" can\'t be a folder on this PC: CON is a name Windows keeps for a device', 'true', 'sr-to', true, false],
        ['tv already saves to E:\\Series.', 'true', 'sr-folder', true, false],
        ['A server holds 100 save-to rules: remove one first.', 'true', 'sr-server', true, false],
        ['grab couldn\'t save the save-to rules: disk full', null, 'sr-server', true, false]]);
    check('save-to: ... nothing of it in the banners', [$('#banner').hidden, $('#settings-banner').hidden], [true, true]);
    // Made: the dialog goes, the line under the list says it with Undo, which removes the folder as the backend spelled it.
    answer({ Main2: { home: '/home/u', rules: [{ folder: 'downloads/tv', to: 'E:\\Series' }] } });
    const madeSaid = [!!modal, under(), document.activeElement === $('#saveto-add')];
    sent.length = 0;
    $('#saveto-said [data-act="undo"]').click();
    check('save-to: Add: made: the dialog closes, "Downloads from tv now go to E:\\Series · Undo" under the list; Undo takes it back',
      [madeSaid, sent], [[false, { text: 'Downloads from tv now go to E:\\Series', act: 'Undo', bad: false }, true],
        [{ type: 'saveToRemove', server: 'Main2', folder: 'downloads/tv' }]]);
    answer({});
    quiet();
    // Made while the same write drops another of the server's rules (one that turned out to be the
    // login folder, or one `grab server` changed meanwhile): the list is no longer, yet the new rule
    // is taken as made.
    takeSaveTo({ servers: { Main2: { home: '/home/u', rules: [{ folder: 'old', to: 'E:\\Old' }, { folder: 'keep', to: 'E:\\Keep' }] } } });
    $('#saveto-add').click();
    $('#sr-server').value = '1';
    $('#sr-folder').value = '~/downloads/new';
    $('#sr-to').value = 'E:\\New';
    $('#modal-ok').click();
    answer({ Main2: { home: '/home/u', rules: [{ folder: 'keep', to: 'E:\\Keep' }, { folder: 'downloads/new', to: 'E:\\New' }] } });
    const swapSaid = [!!modal, saveTo.adding, under()];
    sent.length = 0;
    $('#saveto-said [data-act="undo"]').click();
    check('save-to: Add: made while the same answer drops another of the server\'s rules: the dialog closes with its line; Undo removes the new one',
      [swapSaid, sent], [[false, null, { text: 'Downloads from new now go to E:\\New', act: 'Undo', bad: false }],
        [{ type: 'saveToRemove', server: 'Main2', folder: 'downloads/new' }]]);
    answer({});
    quiet();
    // A folder copied from the address bar under All servers ("Main:downloads/tv"): the server's
    // name taken off when it is the one chosen, said beside the box when it is another; a colon that
    // names no server stays in the folder.
    $('#saveto-add').click();
    $('#sr-server').value = '0';
    $('#sr-folder').value = 'Main2:downloads/tv';
    $('#sr-to').value = 'E:\\Series';
    $('#modal-ok').click();
    const otherServer = [$('#sr-folder-why').textContent, $('#sr-folder').getAttribute('aria-invalid'), document.activeElement.id, sent.length, !!modal];
    $('#sr-folder').value = ' main:downloads/tv';
    $('#modal-ok').click();
    const ownServer = sent.slice();
    quiet();
    $('#saveto-add').click();
    $('#sr-server').value = '0';
    $('#sr-folder').value = 'Star Wars: x';
    $('#sr-to').value = 'E:\\SW';
    $('#modal-ok').click();
    check('save-to: Add: a folder with a server\'s name in front: taken off for the server chosen, said for another; "Star Wars: x" stays',
      [otherServer, ownServer, sent],
      [['The folder starts with Main2:, another of your servers: choose Main2 above, or type the folder without it.', 'true', 'sr-folder', 0, true],
        [{ type: 'saveToAdd', server: 'Main', folder: 'downloads/tv', to: 'E:\\Series', typed: true }],
        [{ type: 'saveToAdd', server: 'Main', folder: 'Star Wars: x', to: 'E:\\SW', typed: true }]]);
    quiet();
    // A server whose name holds a bidi control: shown as a mark in the list, sent exactly.
    const remotesNow = state.remotes;
    state.remotes = [...remotesNow, { name: 'Odd\u202Eserver', host: 'o', user: 'u' }];
    $('#saveto-add').click();
    $('#sr-server').value = '3';
    $('#sr-folder').value = 'tv';
    $('#sr-to').value = 'E:\\Odd';
    $('#modal-ok').click();
    check('save-to: Add: a bidi control in a server\'s name shown as a mark, the server sent exactly',
      [$('#sr-server').selectedOptions[0].textContent, lastOf('saveToAdd').server], ['Odd⟨U+202E⟩server', 'Odd\u202Eserver']);
    state.remotes = remotesNow;
    quiet();
    // Esc cancels: nothing sent; with no servers, Add a rule is greyed.
    $('#saveto-add').click();
    $('#sr-folder').value = 'x';
    document.dispatchEvent(new KeyboardEvent('keydown', { key: 'Escape', bubbles: true, cancelable: true }));
    const escaped = [!!modal, saveTo.adding, sent.length];
    state.remotes = [];
    renderSaveToList();
    const noServers = $('#saveto-add').disabled;
    state.remotes = [{ name: 'Main', host: 'h', user: 'u' }, { name: 'Main2', host: 'h', user: 'u' }, { name: 'Box.Guest', host: 'b', user: 'g' }];
    renderSaveToList();
    check('save-to: Add: Esc cancels, nothing sent; with no servers Add a rule is greyed', [escaped, noServers, $('#saveto-add').disabled],
      [[false, null, 0], true, false]);
    quiet();

    // Narrow: a long rule keeps its buttons inside the setting, its folders cut short.
    takeSaveTo({ servers: { Main: { home: '/home/u', rules: [{ folder: `downloads/${'very long folder name '.repeat(6)}`,
      to: `E:\\${'A long folder on this PC '.repeat(6)}` }] } } });
    const row = $('#saveto-list .saveto-rule');
    const panelBox = $('#saveto-panel').getBoundingClientRect();
    const xBox = row.querySelector('[data-act="remove"]').getBoundingClientRect();
    check('save-to: Settings: a long rule stays inside the setting, its folders cut short with an ellipsis',
      [xBox.right <= panelBox.right, row.scrollWidth <= row.clientWidth + 1, getComputedStyle(row.querySelector('.saveto-folder')).textOverflow],
      [true, true, 'ellipsis']);
    // The theme's colours: the line's refusal in --danger, Undo in --accent; the focused rule not
    // shaded (its button rings itself), so only the one under the pointer is (--hover; the live run's).
    saveToSay('settings', 'x', true, { label: 'Undo', run: () => {} });
    const probe = document.createElement('span');
    $('#saveto-panel').append(probe);
    const token = (v, prop = 'color') => {
      probe.style[prop] = `var(${v})`;
      return getComputedStyle(probe)[prop];
    };
    row.querySelector('[data-act="change"]').focus();
    check('save-to: Settings: the theme\'s colours (a refusal --danger, Undo --accent, the focused rule plain, its server --muted)',
      [getComputedStyle($('#saveto-said .saveto-said-text')).color, getComputedStyle($('#saveto-said .link')).color,
        getComputedStyle(row).backgroundColor, getComputedStyle($('#saveto-list .saveto-server')).color],
      [token('--danger'), token('--accent'), 'rgba(0, 0, 0, 0)', token('--muted')]);
    probe.remove();
    quiet();
    // The line's time up while its Undo has the keys: they go on from Add a rule, else (no servers,
    // so no rules either) from the panel, never the page's body.
    const expireWith = (focusUndo) => {
      let expire = () => {};
      const realTimeout = window.setTimeout;
      window.setTimeout = (fn) => {
        expire = fn;
        return 0;
      };
      saveToSay('settings', 'Downloads from tv go to Save to again', false, { label: 'Undo', run: () => {} });
      window.setTimeout = realTimeout;
      if (focusUndo) $('#saveto-said [data-act="undo"]').focus();
      const had = document.activeElement === $('#saveto-said [data-act="undo"]');
      expire();
      return [had, under().text, document.activeElement.id];
    };
    const expiredAdd = expireWith(true);
    const remotesThen = state.remotes;
    state.remotes = [];
    renderSaveToList();
    const expiredPanel = expireWith(true);
    state.remotes = remotesThen;
    renderSaveToList();
    $('#find-setting').focus();
    const expiredElsewhere = expireWith(false);
    check('save-to: Settings: the line\'s time up with Undo focused: the keys on Add a rule, or the panel when Add is greyed; elsewhere left as they are',
      [expiredAdd, expiredPanel, expiredElsewhere],
      [[true, '', 'saveto-add'], [true, '', 'saveto-panel'], [false, '', 'find-setting']]);
    quiet();

    // Find a setting reaches it by its words.
    check('save-to: Find a setting: Save-to rules by its name and by the words people may use',
      ['save-to', 'destination folder', 'always', 'rules'].map((w) => findSettings(w).some((s) => s.id === 'saveto-panel')),
      [true, true, true, true]);
    $('#find-setting').focus();
    $('#find-setting').value = 'save-to';
    $('#find-setting').dispatchEvent(new Event('input', { bubbles: true }));
    const foundAt = settings.found.findIndex((s) => s.id === 'saveto-panel');
    chooseFound(foundAt);
    check('save-to: ... choosing it opens Transfers at the list, outlined, the keys on Add a rule',
      [settings.page, $('#saveto-panel').classList.contains('found'), document.activeElement.id], ['transfers', true, 'saveto-add']);

    // The Remove dialog names a server's rules.
    takeSaveTo({ servers: tvRule() });
    quick.pins = { Main2: [{ path: '/m2/x' }] };
    const removeText = (name) => {
      onSettingsAction('remove', name);
      const t = $('#modal-body').textContent;
      closeModal(false);
      return t;
    };
    takeSaveTo({ servers: { ...tvRule(), Main2: { home: '', rules: [{ folder: 'x', to: 'E:\\X' }] } } });
    const both = removeText('Main2');
    takeSaveTo({ servers: tvRule() });
    check('save-to: the Remove dialog: its save-to rules go too, said when it has some',
      [removeText('Main').includes('its file list, its save-to rules and what grab learned'), both.includes('its pinned folders, its save-to rules and'),
        removeText('Box.Guest').includes('its file list and what grab learned')], [true, true, true]);
    check('save-to: nothing of the Remove dialog sent while it was only cancelled', sentOf('serverRemove'), []);

    closeSettings();
    quiet();
    state.destinations = destinationsWas;
    settings.servers = serversWas;
    quick.pins = pinsWas;
    state.saveTo = saveToWas;
    renderSaveToList();
    ops.accounts.clear();
    Object.assign(b, browseWas);
    state.hits = hitsWas;
    state.remotes = remotesWas;
    state.remote = remoteWas;
    setPicks([]);
    state.cursor = -1;
    renderRows();
    renderBrowseBar();
    sent.length = 0;
  }

  // ---- save-to rules (SAVETO.md, chunk 2b): where a download goes, shown and sent -------------------
  // The page's matching agrees with the backend's through one case table (tests/saveto-cases.json,
  // which run_page_test.ps1 gives as SAVETO_CASES), by the login folder the backend sends with the
  // rules. The Save to field: the rule's folder with the server's folders followed and the Rule tag,
  // for the selection and for the open folder; "2 folders (by rule)" with each and why in its title;
  // "This time ×" from typing and from Choose…, its ×, Esc and its end on leaving the folder or at a
  // Download; outside the rules Save to as before (typed and chosen); Save to unchanged behind it;
  // the tag opens Settings at the rule. download(): each pick by its own folder (the busy and clash
  // checks, the full-path check only where Save to is used, rememberAs only then, once). The space
  // dialog for two drives, the existing-file dialog's folders, the Downloads row's tooltip, the
  // picker's start under an outer rule, 10 000 picks at once, the theme's colours.
  {
    const b = state.browse;
    const browseWas = { ...b };
    const hitsWas = state.hits;
    const remotesWas = state.remotes;
    const remoteWas = state.remote;
    const saveToWas = state.saveTo;
    const destinationsWas = { ...state.destinations };
    const queueWas = state.queue;
    const lastWas = lastDownload;
    const sentOf = (type) => sent.filter((m) => m.type === type);
    const lastOf = (type) => sentOf(type).pop();
    const field = () => ({ value: $('#dest').value, placeholder: $('#dest').placeholder, title: $('#dest').title,
      rule: $('#dest-rule').hidden ? null : $('#dest-rule').title, once: !$('#dest-once').hidden });
    const enqueued = () => sentOf('enqueue').map((m) => [m.dest, m.once, m.rememberAs, m.groups.flatMap((g) => g.items.map((it) => it.path))]);
    const quiet = () => {
      sent.length = 0;
      destField.once = null;
      destField.choosing = '';
      if (modal) closeModal(false);
      showBanner('');
    };
    const open = (server, path, items, more = {}) => {
      Object.assign(b, { inited: true, server, path, top: false, under: null, loading: false, error: '', uploadable: true, severalRoots: false,
        typed: null, crumbs: path.split('/').filter(Boolean).map((n, i, a) => ({ name: n, path: a.slice(0, i + 1).join('/') })),
        items: items.map((it) => ({ ...it, remote: server })), pendingSelect: null, ...more });
      state.hits = b.items.slice();
      setPicks([]);
      state.cursor = -1;
      renderRows();
      renderBrowseBar();
    };
    const pick = (...idx) => {
      setPicks(idx);
      state.cursor = idx.length ? idx[0] : -1;
      renderRows();
    };
    const type = (text) => {
      $('#dest').focus();
      $('#dest').value = text;
      $('#dest').dispatchEvent(new Event('input', { bubbles: true }));
    };
    const tv = { folder: 'downloads/tv', to: 'E:\\Series' };
    const anime = { folder: 'downloads/anime', to: 'E:\\Anime' };
    const lioness = [{ name: 'ep07.mkv', path: 'downloads/tv/Lioness S03/ep07.mkv', size: 5 },
      { name: 'ep08.mkv', path: 'downloads/tv/Lioness S03/ep08.mkv', size: 7 }];
    const downloads = [{ name: 'tv', path: 'downloads/tv', dir: true }, { name: 'film', path: 'downloads/film', dir: true },
      { name: 'a.mkv', path: 'downloads/a.mkv', size: 3 }];
    state.remotes = [{ name: 'Main', host: 'h', user: 'u' }, { name: 'Main2', host: 'h', user: 'u' }];
    state.remote = 'Main';
    state.queue = [];
    ops.accounts.clear();
    quiet();

    // The case table, through the page's twin with the login folder saveTo gives (the login folder
    // known now, else the one kept with the rules: saveto::home_of on the backend).
    const cases = (window.SAVETO_CASES && Array.isArray(window.SAVETO_CASES.cases)) ? window.SAVETO_CASES.cases : [];
    check('save-to: the case table shared with test_saveto.cpp is here (run_page_test.ps1 writes it as saveto-cases.js)', cases.length >= 29, true);
    for (const c of cases) {
      takeSaveTo({ servers: { T: { home: c.home || c.kept, rules: c.rules.map((folder, i) => ({ folder, to: `E:\\R${i}` })) } } });
      const cov = saveToCovering('T', c.path);
      check(`save-to: case: ${c.what}`, cov && [cov.index, cov.below], c.wins === null ? null : [c.wins, c.below]);
    }
    // The login folder from init: init clears the accounts, so only the rules' own `home` matches a
    // hit spelled from '/' with a rule made relative (and one made from '/' covers a relative path).
    const initWith = (servers) => onInit({ type: 'init', version: 't', remotes: state.remotes, remote: 'Main', destinations: {},
      defaultDest: 'C:\\Downloads', theme: state.theme, sort: sortToSave(state.sort), pins: {}, saveTo: { servers } });
    state.destinations = {}; // Save to: the Downloads folder of the inits below
    initWith({ Main: { home: '/home/u', rules: [tv] } });
    const fromInit = ruleOfPick({ remote: 'Main', path: '/home/u/downloads/tv/Show/x.mkv', name: 'x.mkv' });
    initWith({ Main: { home: '/home/u', rules: [{ folder: '/home/u/downloads/tv', to: 'E:\\Series' }] } });
    const fromSlash = ruleOfPick({ remote: 'Main', path: 'downloads/tv/Show/x.mkv', name: 'x.mkv' });
    initWith({ Main: { home: '', rules: [tv] } });
    const slashHit = { remote: 'Main', path: '/home/u/downloads/tv/Show/x.mkv', name: 'x.mkv' };
    const noHome = ruleOfPick(slashHit);
    open('Main', '/home/u/downloads/tv/Show', []); // the field: Save to while the login folder isn't known
    const fieldBefore = $('#dest').value;
    onFilesAccount({ type: 'filesAccount', server: 'Main', readOnly: false, home: '/home/u' });
    const learned = ruleOfPick(slashHit);
    check('save-to: the login folder from init: a pick spelled from "/" under a relative rule, a relative one under a rule from "/"; none without it, until Browse learns it (the field follows at once)',
      [fromInit && fromInit.folder, fromSlash && fromSlash.folder, noHome, learned && learned.folder, fieldBefore, $('#dest').value],
      ['E:\\Series\\Show', 'E:\\Series\\Show', null, 'E:\\Series\\Show', 'C:\\Downloads', 'E:\\Series\\Show']);
    ops.accounts.clear();
    sent.length = 0;
    state.remote = 'Main';
    state.destinations = { Main: 'C:\\Downloads', [ALL]: 'C:\\All' };
    takeSaveTo({ servers: { Main: { home: '/home/u', rules: [tv] } } });

    // The field in a folder under the rule: where a file of it goes with nothing picked, the same
    // for a pick; the server's folders followed; the tag titled by the rule. Save to stays behind.
    open('Main', 'downloads/tv/Lioness S03', lioness);
    const ruleTitle = 'Save-to rule for downloads/tv on Main: E:\\Series. Click to see your rules.';
    const inLioness = { value: 'E:\\Series\\Lioness S03', placeholder: '', title: 'E:\\Series\\Lioness S03, by the rule for downloads/tv',
      rule: ruleTitle, once: false };
    const nothingPicked = field();
    pick(1);
    check('save-to: the field under a rule: the rule\'s folder with the server\'s folders below it and the Rule tag, for the open folder and a pick',
      [nothingPicked, field(), state.destinations.Main], [inLioness, inLioness, 'C:\\Downloads']);
    open('Main', 'downloads/tv/Show: Part 1?.', [{ name: 'e.mkv', path: 'downloads/tv/Show: Part 1?./e.mkv', size: 1 }]);
    check('save-to: ... the followed folders under the server\'s names (only the backend makes Windows\' names)', field().value,
      'E:\\Series\\Show: Part 1?.');
    // Outside the rules: Save to, as before; the rule's own folder picked: its folder; tv and film: two folders.
    open('Main', 'downloads', downloads);
    const outside = field();
    pick(1);
    const film = field();
    pick(0);
    const tvItself = field();
    pick(0, 1);
    check('save-to: the field: Save to outside the rules; the rule\'s own folder picked goes into its folder; a rule\'s pick and Save to\'s: "2 folders (by rule)", each and why in its title',
      [outside, film, tvItself, field()],
      [{ value: 'C:\\Downloads', placeholder: '', title: '', rule: null, once: false }, { value: 'C:\\Downloads', placeholder: '', title: '', rule: null, once: false },
        { value: 'E:\\Series', placeholder: '', title: 'E:\\Series, by the rule for downloads/tv', rule: ruleTitle, once: false },
        { value: '', placeholder: '2 folders (by rule)', title: 'E:\\Series, by the rule for downloads/tv\nC:\\Downloads, Save to', rule: null, once: false }]);
    // Search results under All servers: each hit by its own server's rules; none picked: Save to.
    takeSaveTo({ servers: { Main: { home: '/home/u', rules: [tv, anime] } } });
    state.remote = ALL;
    open('Main', 'downloads', []);
    b.under = { query: 'x', path: '', all: true, whole: true, name: 'All servers' };
    state.hits = [{ name: 'x.mkv', path: 'downloads/tv/Show/x.mkv', remote: 'Main', size: 1 }, { name: 'y.mkv', path: 'downloads/anime/y.mkv', remote: 'Main', size: 1 },
      { name: 'z.mkv', path: 'downloads/tv/Show/z.mkv', remote: 'Main2', size: 1 }];
    setPicks([]);
    state.cursor = -1;
    renderRows();
    const noneHit = field();
    pick(0, 1, 2);
    const three = field();
    pick(0, 1);
    check('save-to: search results under All servers: Save to with none picked; picks under two rules and Main2\'s (no rules) Save to: each folder and why',
      [noneHit.value, three.placeholder, three.title, three.value, field().placeholder, field().rule],
      ['C:\\All', '3 folders (by rule)', 'E:\\Series\\Show, by the rule for downloads/tv on Main\nE:\\Anime, by the rule for downloads/anime on Main\nC:\\All, Save to',
        '', '2 folders (by rule)', null]);
    state.remote = 'Main';
    takeSaveTo({ servers: { Main: { home: '/home/u', rules: [tv] } } });

    // "This time": typing over the rule's folder; neither Save to nor the rule changes, nothing sent;
    // a Download uses it up (once, no rememberAs), then the rule shows again.
    open('Main', 'downloads/tv/Lioness S03', lioness);
    pick(1);
    const rulesBefore = state.saveTo;
    type('D:\\Once');
    const typed = field();
    const onceClear = $('#dest-once-clear');
    const xWords = [onceClear.title, onceClear.getAttribute('aria-label')];
    // Edge sends `change` when the field is left, as a click on Download does: Save to stays.
    $('#dest').dispatchEvent(new Event('change', { bubbles: true }));
    download(selectedHits());
    check('save-to: typing under a rule: "This time ×" (the Rule tag gone), Save to and the rules as they were, no change sent; its × names where it goes back',
      [typed, state.destinations.Main, state.saveTo === rulesBefore, sent.filter((m) => m.type.startsWith('saveTo')), xWords],
      [{ value: 'D:\\Once', placeholder: '', title: 'This time only: the rule and Save to stay as they are.', rule: null, once: true }, 'C:\\Downloads', true, [],
        ['Back to the rule’s folder', 'Clear This time: back to the rule’s folder']]);
    check('save-to: ... a Download goes there once, remembering no Save to, and uses it up', [enqueued(), field(), state.destinations.Main],
      [[['D:\\Once', true, undefined, ['downloads/tv/Lioness S03/ep08.mkv']]], inLioness, 'C:\\Downloads']);
    // Choose… under the rule: the picker for this download only, from the folder shown; the answer
    // sets "This time" for that folder, but not once Browse moved on.
    sent.length = 0;
    $('#choose-dest').click();
    const chooseAsk = lastOf('pickFolder');
    const chooseTitle = $('#choose-dest').title;
    onFolderPicked({ type: 'folderPicked', path: 'D:\\Picked', purpose: 'thisTime' });
    $('#dest').dispatchEvent(new Event('change', { bubbles: true }));
    const chosen = [field().value, field().once, state.destinations.Main];
    $('#dest-once-clear').click();
    const afterX = [field(), document.activeElement === $('#dest')];
    check('save-to: Choose… under a rule: the picker from the folder shown, for this download; its folder "This time"; × takes it back, the keys in the field',
      [chooseAsk, chooseTitle, chosen, afterX],
      [{ type: 'pickFolder', current: 'E:\\Series\\Lioness S03', purpose: 'thisTime' }, 'Choose a folder for this download only',
        ['D:\\Picked', true, 'C:\\Downloads'], [inLioness, true]]);
    $('#choose-dest').click();
    open('Main', 'downloads/tv', [{ name: 'S1', path: 'downloads/tv/S1', dir: true }]);
    onFolderPicked({ type: 'folderPicked', path: 'D:\\Late', purpose: 'thisTime' });
    const late = field().once;
    open('Main', 'downloads/tv/Lioness S03', lioness);
    type('D:\\Esc');
    $('#dest').dispatchEvent(new KeyboardEvent('keydown', { key: 'Escape', bubbles: true, cancelable: true }));
    const afterEsc = field();
    type('D:\\Left');
    open('Main', 'downloads/tv', [{ name: 'S1', path: 'downloads/tv/S1', dir: true }]);
    const leftFolder = field();
    open('Main', 'downloads/tv/Lioness S03', lioness);
    type('D:\\Searched');
    b.under = { query: 'ep', path: 'downloads/tv/Lioness S03', all: false, whole: false, name: 'Lioness S03' };
    state.searchId += 1;
    renderRows();
    const searched = field().once;
    check('save-to: "This time" goes with Esc, with another folder or a search, and a picker answered after Browse moved on sets none',
      [late, afterEsc, leftFolder.once, leftFolder.value, searched], [false, inLioness, false, 'E:\\Series', false]);
    // The full-path check where it is used: "This time" always; Save to only when a pick goes there.
    open('Main', 'downloads/tv/Lioness S03', lioness);
    pick(1);
    sent.length = 0;
    type('Once');
    download(selectedHits());
    const badOnce = [sentOf('enqueue').length, $('#banner').textContent, field().once];
    quiet();
    state.destinations.Main = 'not a path';
    open('Main', 'downloads/tv/Lioness S03', lioness);
    pick(1);
    download(selectedHits());
    const byRule = enqueued();
    sent.length = 0;
    open('Main', 'downloads', downloads);
    pick(0, 1);
    download(selectedHits());
    check('save-to: the full-path check: a "This time" folder always; Save to only when a pick goes there (all by a rule: sent, no rememberAs)',
      [badOnce, byRule, sentOf('enqueue').length, $('#banner').textContent],
      [[0, '“Once” is not a full folder path. Use something like C:\\Users\\you\\Downloads, or pick one with Choose.', true],
        [['not a path', false, undefined, ['downloads/tv/Lioness S03/ep08.mkv']]], 0,
        '“not a path” is not a full folder path. Use something like C:\\Users\\you\\Downloads, or pick one with Choose.']);
    quiet();
    state.destinations.Main = 'C:\\Downloads';
    // rememberAs when a pick goes to Save to; the busy and clash checks by each pick's own folder: two
    // a.mkv going to two folders are fine, one going where a queued a.mkv goes is not.
    open('Main', 'downloads', downloads);
    pick(0, 1);
    download(selectedHits());
    const mixed = enqueued();
    sent.length = 0;
    state.queue = [{ id: 1, remote: 'Main', mode: 'file', path: 'downloads/film/a.mkv', name: 'a.mkv', dest: 'C:\\Downloads', status: 'queued' }];
    download([{ remote: 'Main', path: 'downloads/tv/S1/a.mkv', name: 'a.mkv', size: 1 }, { remote: 'Main', path: 'downloads/old/a.mkv', name: 'a.mkv', size: 1 },
      { remote: 'Main', path: 'downloads/tv/S2/b.mkv', name: 'b.mkv', size: 1 }, { remote: 'Main', path: 'downloads/b.mkv', name: 'b.mkv', size: 1 }]);
    check('save-to: download(): rememberAs when a pick goes to Save to; busy and clash by each pick\'s folder',
      [mixed, enqueued(), $('#banner').textContent],
      [[['C:\\Downloads', false, 'Main', ['downloads/tv', 'downloads/film']]],
        [['C:\\Downloads', false, 'Main', ['downloads/tv/S1/a.mkv', 'downloads/tv/S2/b.mkv', 'downloads/b.mkv']]],
        'Not downloaded again into the same folder: a.mkv. A download to that name is already in the queue; pick another folder for the other copy.']);
    state.queue = [];
    quiet();

    // Outside the rules: typing and Choose… change Save to as before, the typed text kept as typed
    // while the field has the keys.
    open('Main', 'downloads', downloads);
    pick(1);
    type('C:\\New ');
    renderRows(); // a refresh while typing
    const typedSave = [$('#dest').value, state.destinations.Main, field().once];
    $('#dest').dispatchEvent(new Event('change', { bubbles: true }));
    $('#results').focus();
    sent.length = 0;
    $('#choose-dest').click();
    const saveAsk = lastOf('pickFolder');
    const saveTitle = $('#choose-dest').title;
    onFolderPicked({ type: 'folderPicked', path: 'C:\\Picked' });
    check('save-to: outside the rules typing and Choose… change Save to as before (the typed text as typed while being typed)',
      [typedSave, saveAsk, saveTitle, field().value, state.destinations.Main],
      [['C:\\New ', 'C:\\New', false], { type: 'pickFolder', current: 'C:\\New' }, 'Choose the folder to save to', 'C:\\Picked', 'C:\\Picked']);
    type('');
    sent.length = 0;
    download(selectedHits());
    check('save-to: ... Save to emptied by typing stays empty: a Download asks for a folder, as before rules (not the Downloads folder behind it)',
      [state.destinations.Main, sentOf('enqueue').length, $('#banner').textContent], ['', 0, 'Choose a folder to save to.']);
    quiet();
    $('#results').focus();
    state.destinations.Main = 'C:\\Downloads';
    // The keys in the field while Browse goes to another server choice (Alt+Left works in the
    // field): the field shows that one's Save to, the one a Download sends.
    state.destinations.Main2 = 'C:\\Main2';
    open('Main', 'downloads', downloads);
    $('#dest').focus();
    pickRemote('Main2', false);
    const otherServer = [$('#dest').value, saveToNow()];
    pickRemote('Main', false);
    const backAgain = $('#dest').value;
    check('save-to: the keys in the field while another server is picked: its Save to shows, the one a Download takes',
      [otherServer, backAgain], [['C:\\Main2', 'C:\\Main2'], 'C:\\Downloads']);
    delete state.destinations.Main2;
    $('#results').focus();
    sent.length = 0;

    // The rules as onSaveTo gives them, with nothing else drawn after: the field follows them.
    takeSaveTo({ servers: {} });
    open('Main', 'downloads/tv/Lioness S03', lioness);
    const noRules = field();
    onSaveTo({ type: 'saveTo', servers: { Main: { home: '/home/u', rules: [tv] } } });
    const ruleMade = field();
    onSaveTo({ type: 'saveTo', servers: {} });
    const ruleGone = field();
    check('save-to: a rule made or removed (saveTo) shows in the field at once',
      [noRules.value, ruleMade, ruleGone.value, ruleGone.rule], ['C:\\Downloads', inLioness, 'C:\\Downloads', null]);
    takeSaveTo({ servers: { Main: { home: '/home/u', rules: [tv] } } });

    // A server's one search root opened as its top is a real folder: under a rule, the rule's; the
    // made-up top of several roots shows Save to.
    open('Main', 'downloads/tv', [{ name: 'S1', path: 'downloads/tv/S1', dir: true }], { top: true });
    const oneRoot = field();
    open('Main', '', [{ name: 'tv', path: 'downloads/tv', dir: true }], { top: true, severalRoots: true });
    const roots = field();
    check('save-to: a single root under a rule opened as the server\'s top shows the rule\'s folder and tag; several roots\' top Save to',
      [oneRoot.value, oneRoot.rule, roots.value, roots.rule], ['E:\\Series', ruleTitle, 'C:\\Downloads', null]);

    // One folder by two servers' rules (All servers, a pick from each): the folder with the tag for
    // both; the tag opens the list.
    takeSaveTo({ servers: { Main: { home: '/home/u', rules: [tv] }, Main2: { home: '/home/u', rules: [tv] } } });
    state.remote = ALL;
    open('Main', 'downloads', []);
    b.under = { query: 'x', path: '', all: true, whole: true, name: 'All servers' };
    state.hits = [{ name: 'x.mkv', path: 'downloads/tv/Show/x.mkv', remote: 'Main', size: 1 }, { name: 'y.mkv', path: 'downloads/tv/Show/y.mkv', remote: 'Main2', size: 1 }];
    pick(0, 1);
    const twoRules = field();
    $('#dest-rule').click();
    const listShown = [settings.open, settings.page];
    closeSettings();
    check('save-to: one folder by two servers\' rules: the folder and the tag naming both; the tag opens Settings → Transfers',
      [twoRules.value, twoRules.rule, listShown],
      ['E:\\Series\\Show', 'Save-to rules for downloads/tv on Main and downloads/tv on Main2. Click to see your rules.', [true, 'transfers']]);
    state.remote = 'Main';
    takeSaveTo({ servers: { Main: { home: '/home/u', rules: [tv] } } });
    $('#results').focus();
    sent.length = 0;

    // The tag opens Settings → Transfers at the rule, outlined, the keys on its Change….
    open('Main', 'downloads/tv/Lioness S03', lioness);
    $('#dest-rule').click();
    const ruleRow = [...document.querySelectorAll('#saveto-list .saveto-rule')].find((r) => saveToRowOf(r).folder === 'downloads/tv');
    check('save-to: the Rule tag (a button) opens Settings → Transfers at its rule, outlined, the keys on its Change…',
      [$('#dest-rule').tagName, settings.open, settings.page, !!ruleRow && ruleRow.classList.contains('found'),
        !!ruleRow && document.activeElement === ruleRow.querySelector('[data-act="change"]')], ['BUTTON', true, 'transfers', true, true]);
    closeSettings();

    // The picker for a rule of a folder under another rule's folder starts where that folder's
    // downloads go now: the outer rule's folder with the server's folders below it (2a's open item).
    open('Main', 'downloads/tv', [{ name: 'anime', path: 'downloads/tv/anime', dir: true }, { name: 'b', path: 'downloads/tv/a/b', dir: true }]);
    const starts = [0, 1].map((i) => {
      pick(i);
      sent.length = 0;
      resultMenu().find((m) => m.label && m.label.startsWith('Always save')).act();
      return lastOf('pickFolder').current;
    });
    saveTo.picking = null;
    open('Main', 'downloads', downloads);
    pick(1);
    sent.length = 0;
    resultMenu().find((m) => m.label === 'Always save film to…').act();
    starts.push(lastOf('pickFolder').current);
    saveTo.picking = null;
    check('save-to: the picker for a folder under a rule starts at where its downloads go now; outside the rules at Save to',
      starts, ['E:\\Series\\anime', 'E:\\Series\\a\\b', 'C:\\Downloads']);

    // The space dialog for two drives: each drive's line; Download anyway sends the same again (with
    // "This time" too). One drive as before rules.
    open('Main', 'downloads/tv/Lioness S03', lioness);
    pick(0, 1);
    type('D:\\Once');
    download(selectedHits());
    sent.length = 0;
    const GiB = 1073741824;
    onSpaceShort({ type: 'spaceShort', drive: 'E:', need: 3 * GiB, queued: 0, free: GiB, drives: [{ drive: 'E:', need: 3 * GiB, queued: 0, free: GiB },
      { drive: 'D:', need: 2 * GiB, queued: GiB, free: GiB / 2, partial: true }] });
    const twoDrives = [$('#modal-title').textContent, $('#modal-body p').textContent,
      [...document.querySelectorAll('#modal-body .space-drives li')].map((li) => li.textContent), $('#modal-body').textContent.includes('At least: the file list')];
    $('#modal-ok').click();
    check('save-to: the space dialog for two drives: a line each, in the drives\' order (not the picks\'); Download anyway sends the same Download again, "This time" (once) with it',
      [twoDrives, enqueued(), sentOf('enqueue')[0].force],
      [['Not enough space on D: and E:', 'These downloads need more space than D: and E: have free:',
        [`D: has ${fmtSize(GiB / 2)} free; they need about ${fmtSize(2 * GiB)} (at least) there, and downloads already queued there still need ${fmtSize(GiB)}.`,
          `E: has ${fmtSize(GiB)} free; they need about ${fmtSize(3 * GiB)} there.`], true],
        [['D:\\Once', true, undefined, ['downloads/tv/Lioness S03/ep07.mkv', 'downloads/tv/Lioness S03/ep08.mkv']]], true]);
    onSpaceShort({ type: 'spaceShort', drive: 'E:', need: 3, queued: 0, free: 1, drives: [{ drive: 'E:', need: 3, queued: 0, free: 1 }] });
    const oneDrive = [$('#modal-title').textContent, document.querySelectorAll('#modal-body .space-drives').length];
    closeModal(false);
    check('save-to: ... one drive short: the dialog as before rules', oneDrive, ['Not enough space on E:', 0]);
    // The existing-file dialog names each file's folder when the picks go to several.
    const exRow = (name, folder) => ({ name, size: 1, modified: 0, mineSize: 2, mineModified: 0, ...(folder ? { folder } : {}) });
    onExisting({ type: 'existing', ask: { count: 2, files: [exRow('a.mkv', 'E:\\Series\\S1'), exRow('a.mkv', 'C:\\Downloads')] } });
    const exFolder = $('#modal-body .ex-folder');
    const withFolders = [$('#modal-body p').textContent, [...document.querySelectorAll('#modal-body .ex-folder')].map((x) => x.textContent),
      exFolder && getComputedStyle(exFolder).color];
    closeModal(false);
    onExisting({ type: 'existing', ask: { count: 1, files: [exRow('a.mkv')] } });
    const noFolders = [$('#modal-body p').textContent, document.querySelectorAll('#modal-body .ex-folder').length];
    closeModal(false);
    const probe = document.createElement('span');
    document.body.append(probe);
    const token = (v, prop = 'color') => {
      probe.style[prop] = `var(${v})`;
      return getComputedStyle(probe)[prop];
    };
    check('save-to: the existing-file dialog: each file\'s folder dimmed under its name when the picks go to several; one folder as before',
      [withFolders, noFolders], [['Different files of those names are already there:', ['in E:\\Series\\S1', 'in C:\\Downloads'], token('--muted')],
        ['A different file of that name is already in the folder:', 0]]);

    // The Downloads row's tooltip names the rule that placed it.
    const rowTip = (over) => dlView({ id: 9, remote: 'Main', mode: 'file', path: 'downloads/tv/Lioness S03/ep08.mkv', name: 'ep08.mkv',
      dest: 'E:\\Series\\Lioness S03', local: 'E:\\Series\\Lioness S03\\ep08.mkv', status: 'queued', bytes: 0, total: 0, speed: 0, eta: null,
      connections: 0, note: '', error: '', priority: 'normal', position: 1, ...over }).nameTip;
    check('save-to: the Downloads row\'s tooltip names the rule that placed it', [rowTip({ rule: 'downloads/tv' }), rowTip({})],
      ['Main:downloads/tv/Lioness S03/ep08.mkv\n→ E:\\Series\\Lioness S03\\ep08.mkv, by the rule for downloads/tv',
        'Main:downloads/tv/Lioness S03/ep08.mkv\n→ E:\\Series\\Lioness S03\\ep08.mkv']);

    // The theme's colours: the tags in the accent (its darker shade for text), on a tint of it.
    open('Main', 'downloads/tv/Lioness S03', lioness);
    const tagColours = [getComputedStyle($('#dest-rule')).color];
    type('D:\\Once');
    tagColours.push(getComputedStyle($('#dest-once')).color, getComputedStyle($('#dest-once-clear')).color);
    check('save-to: the tags take the theme\'s colours (the text --accent-hover)', tagColours, Array(3).fill(token('--accent-hover')));
    probe.remove();
    quiet();

    // 10 000 picks under a rule (Ctrl+A over a search's results): the field follows at once.
    b.under = { query: 'e', path: 'downloads/tv', all: false, whole: false, name: 'tv' };
    state.hits = Array.from({ length: 10000 }, (_, i) => ({ name: `e${i}.mkv`, path: `downloads/tv/S${i % 100}/e${i}.mkv`, remote: 'Main', size: 1 }));
    setPicks([...state.hits.keys()]);
    let t0 = performance.now();
    renderSummary();
    const cold = performance.now() - t0;
    t0 = performance.now();
    renderSummary();
    const warm = performance.now() - t0;
    out.push(`INFO save-to: the field for 10,000 picks under a rule: ${cold.toFixed(1)} ms, then ${warm.toFixed(1)} ms`);
    check('save-to: the field for 10,000 picks under a rule <= 150 ms, again <= 50 ms; "100 folders (by rule)"',
      [cold <= 150, warm <= 50, field().placeholder], [true, true, '100 folders (by rule)']);

    quiet();
    lastDownload = lastWas;
    state.queue = queueWas;
    state.destinations = destinationsWas;
    state.saveTo = saveToWas;
    renderSaveToList();
    ops.accounts.clear();
    Object.assign(b, browseWas);
    state.hits = hitsWas;
    state.remotes = remotesWas;
    state.remote = remoteWas;
    setPicks([]);
    state.cursor = -1;
    $('#results').focus();
    renderRows();
    renderBrowseBar();
    sent.length = 0;
  }

  // Browse's blank part, as in Explorer: a left click below the rows picks nothing (no selection,
  // and the cursor row no longer the pick: the summary, Download, the Save to field, Enter, Shift+F10
  // and the keys that change picks find none), the keyboard's place staying for ↓, Space, a click,
  // Ctrl+A and type-ahead to pick again; with Ctrl or Shift nothing changes; a right-click picks
  // nothing and opens the folder's menu; the scroll bar and the header keep the selection; search
  // results, All servers' top and an empty folder the same; a row ticked off last and Select all
  // unticked pick nothing; Ctrl+↑ moves the place only; Enter and Space go by the picks, not by a
  // cursor row ticked off; a refresh, and Back to a folder left so, keep nothing picked; a new
  // folder or search has nothing picked either.
  {
    const b = state.browse;
    const browseWas = { ...b };
    const hitsWas = state.hits;
    const remotesWas = state.remotes;
    const remoteWas = state.remote;
    const saveToWas = state.saveTo;
    const destinationsWas = { ...state.destinations };
    const sortWas = state.sort;
    const filtersWas = state.filters;
    const queryWas = $('#query').value;
    const list = $('#results');
    const sentOf = (type) => sent.filter((m) => m.type === type);
    const key = (k, mods = {}) => list.dispatchEvent(new KeyboardEvent('keydown', { key: k, bubbles: true, cancelable: true, ...mods }));
    // A press as the mouse makes it, on what is at that point (a row, the list's blank part, the
    // header, the scroll bar): mousedown, mouseup, then click (contextmenu for the right button).
    const pressAt = (x, y, mods = {}) => {
      const target = document.elementFromPoint(x, y);
      const at = { bubbles: true, cancelable: true, button: 0, detail: 1, clientX: x, clientY: y, ...mods };
      target.dispatchEvent(new MouseEvent('mousedown', at));
      target.dispatchEvent(new MouseEvent('mouseup', at));
      target.dispatchEvent(new MouseEvent(at.button === 2 ? 'contextmenu' : 'click', at));
      return target;
    };
    const box = () => list.getBoundingClientRect();
    const rowY = (i) => box().top + list.clientTop + i * ROW - list.scrollTop + ROW / 2;
    const row = (i, mods) => pressAt(box().left + 120, rowY(i), mods);
    const blankY = () => box().top + list.clientTop + state.hits.length * ROW - list.scrollTop + 12;
    const blank = (mods) => pressAt(box().left + 120, blankY(), mods);
    const now = () => ({ sel: pickedNow(), cursor: state.cursor, picks: selectedHits().map((h) => h.name),
      selected: $('#summary').textContent.includes('selected'), download: [$('#download').disabled, $('#download').textContent],
      dest: $('#dest').value, rule: !$('#dest-rule').hidden });
    const sel = () => pickedNow();
    const cursorRow = () => document.querySelector('#rows .row.cursor');
    const unpicked = () => !!cursorRow() && cursorRow().classList.contains('unpicked');
    const bar = (el) => !!el && getComputedStyle(el).boxShadow.includes('2px 0px 0px');
    const framed = (el) => !!el && getComputedStyle(el).boxShadow.includes('1px inset');
    const menuLabels = () => ($('#menu').hidden ? null : [...$('#menu').querySelectorAll('button .text')].map((t) => t.textContent));
    const said = () => ($('#ops').hidden ? '' : $('#ops-text').textContent);
    const quiet = () => {
      sent.length = 0;
      ops.result = null;
      ops.running = null;
      ops.over = null;
      renderOps();
      closeMenu();
      if (modal) closeModal(false);
    };
    const items = [{ name: 'sub', path: '/tmp/grab-deselect-t/sub', dir: true }, { name: 'a.txt', path: '/tmp/grab-deselect-t/a.txt', size: 3 },
      { name: 'b.mkv', path: '/tmp/grab-deselect-t/b.mkv', size: 5 }, { name: 'c.bin', path: '/tmp/grab-deselect-t/c.bin', size: 7 }];
    // A folder opening, as onBrowseResult shows it: its first row the cursor, nothing picked.
    const open = (path, its) => {
      Object.assign(b, { inited: true, server: 'Main', path, top: false, under: null, loading: false, error: '', uploadable: true,
        severalRoots: false, typed: null, crumbs: path.split('/').filter(Boolean).map((n, i, a) => ({ name: n, path: `/${a.slice(0, i + 1).join('/')}` })),
        items: its.map((it, i) => ({ ...it, remote: 'Main', ord: i })), pendingSelect: null });
      list.scrollTop = 0;
      showFolder();
      renderBrowseBar();
    };
    state.remotes = [{ name: 'Main', host: 'h', user: 'u' }, { name: 'Main2', host: '127.0.0.1', user: 'u' }];
    state.remote = 'Main';
    state.destinations = { Main: 'C:\\Downloads' };
    state.sort = { key: '', dir: 'asc', then: null };
    state.filters = { kinds: new Set(), min: null, max: null, minText: '', maxText: '' };
    $('#query').value = '';
    takeSaveTo({ servers: { Main: { home: '/home/u', rules: [{ folder: '/tmp/grab-deselect-t/sub', to: 'E:\\Sub' }] } } });
    quiet();
    open('/tmp/grab-deselect-t', items);
    const gutter = list.offsetWidth - list.clientWidth - list.clientLeft * 2;
    out.push(`INFO blank: the list ${Math.round(box().width)}x${Math.round(box().height)}, ${list.clientHeight} px inside, scroll bar gutter ${gutter} px`);

    // Two rows picked (the folder last: the cursor on it), then a left click below the rows.
    const opened = now();
    row(2);
    row(0, { ctrlKey: true });
    const two = now();
    const landed = document.elementFromPoint(box().left + 120, blankY()) === list;
    list.blur();
    blank();
    const after = now();
    check('blank: a left click below the rows picks nothing: no selection, no "selected", Download greyed, the Save to field as with nothing picked (the open folder\'s, not the cursor folder\'s rule); the cursor stays (a folder just opened has nothing picked either)',
      [opened.picks, two.sel, two.cursor, two.selected, landed, after, document.activeElement === list],
      [[], [0, 2], 0, true, true,
        { sel: [], cursor: 0, picks: [], selected: false, download: [true, 'Download'], dest: 'C:\\Downloads', rule: false }, true]);
    // The keyboard's place shows only while the keys are in use: none after the press; a key (a
    // synthetic Tab leaves the focus on the list) frames the cursor row.
    const pressedLook = [bar(cursorRow()), framed(cursorRow())];
    key('Tab');
    check('blank: ... the cursor row unmarked after the press (the keys not in use), then after a key framed only (no bar) while the list has the focus; the menus and keys find no row',
      [unpicked(), pressedLook, bar(cursorRow()), framed(cursorRow()), menuRows().length], [true, [false, false], false, true, 0]);

    // Enter, Download, Shift+F10 and the keys that act on picks: nothing on the cursor row.
    quiet();
    key('Enter');
    $('#download').click();
    const enterSent = sent.map((m) => m.type);
    key('F10', { shiftKey: true });
    const menu = menuLabels();
    quiet();
    const keysSaid = [];
    for (const [k, mods] of [['Delete', {}], ['F2', {}], ['c', { ctrlKey: true }], ['x', { ctrlKey: true }]]) {
      quiet();
      key(k, mods);
      keysSaid.push(`${k}:${said()}:${!!modal}`);
    }
    quiet();
    key('Enter', { altKey: true });
    const props = [$('#modal-title').textContent, sentOf('filesProps').map((m) => m.path)];
    quiet();
    check('blank: nothing picked: Enter and Download do nothing (the cursor folder isn\'t opened), Shift+F10 opens the folder\'s menu, Del/F2/Ctrl+C/Ctrl+X say pick first, Alt+Enter is the folder\'s Properties',
      [enterSent, b.path, menu && menu.includes('Paste'), menu && menu.includes('Open'), keysSaid, props],
      [[], '/tmp/grab-deselect-t', true, false, ['Delete:Pick a file or folder first.:false', 'F2:Pick a file or folder first.:false',
        'c:Pick a file or folder first.:false', 'x:Pick a file or folder first.:false'], ['Properties of grab-deselect-t', ['/tmp/grab-deselect-t']]]);

    // Space picks the cursor row (a video) without playing it; the next Space plays it.
    row(1);
    row(2, { ctrlKey: true });
    blank();
    quiet();
    key(' ');
    const spaced = [sel(), sentOf('play').length];
    key(' ');
    check('blank: then Space picks the cursor row (not played); the next Space plays it', [spaced, sentOf('play').map((m) => m.path)],
      [[[2], 0], ['/tmp/grab-deselect-t/b.mkv']]);
    // ↓ picks the row after the old cursor, the bar back on it.
    blank();
    key('ArrowDown');
    check('blank: then ↓ picks the row after the old cursor, with the bar', [sel(), state.cursor, selectedHits().map((h) => h.name),
      unpicked(), bar(cursorRow())], [[3], 3, ['c.bin'], false, true]);
    // Ctrl+↑ moves the keyboard's place only; a click, Ctrl+A and type-ahead pick.
    blank();
    key('ArrowUp', { ctrlKey: true });
    const ctrlUp = [state.cursor, selectedHits().length, $('#download').disabled];
    blank();
    row(1);
    const clicked = sel();
    blank();
    key('a', { ctrlKey: true });
    const all = [sel(), bar(cursorRow())];
    blank();
    key('c');
    endTypeAhead();
    check('blank: then Ctrl+↑ moves the place only (nothing picked); a click, Ctrl+A (the cursor row\'s bar back) and type-ahead pick',
      [ctrlUp, clicked, all, sel()], [[2, 0, true], [1], [[0, 1, 2, 3], true], [3]]);

    // With Ctrl or Shift nothing changes; nor on the scroll bar or the header.
    row(1);
    row(3, { shiftKey: true });
    blank({ ctrlKey: true });
    const ctrlKept = sel();
    blank({ shiftKey: true });
    const shiftKept = sel();
    // The middle button and the Back and Forward side buttons pressed there (only the press: the
    // side buttons' release is Back and Forward): no click of Explorer's.
    const otherKept = [1, 3, 4].map((button) => {
      const x = box().left + 120;
      const y = blankY();
      document.elementFromPoint(x, y).dispatchEvent(new MouseEvent('mousedown',
        { bubbles: true, cancelable: true, button, detail: 1, clientX: x, clientY: y }));
      return sel();
    });
    const onBar = pressAt(box().left + list.clientLeft + list.clientWidth + Math.floor(gutter / 2), blankY());
    const barKept = sel();
    const headRect = $('#dir-head').getBoundingClientRect();
    pressAt(headRect.left + 4, headRect.top + headRect.height / 2);
    check('blank: Ctrl+ or Shift+click there, the middle or a side button, a press on the scroll bar (the list\'s gutter) or on the header keep the selection',
      [ctrlKept, shiftKept, otherKept, gutter > 0 && onBar === list, barKept, sel(), selectedHits().length],
      [[1, 2, 3], [1, 2, 3], [[1, 2, 3], [1, 2, 3], [1, 2, 3]], true, [1, 2, 3], [1, 2, 3], 3]);

    // A right-click there picks nothing too, and opens the open folder's menu.
    quiet();
    blank({ button: 2 });
    const rightMenu = menuLabels();
    quiet();
    check('blank: a right-click there picks nothing and opens the open folder\'s menu', [sel(), selectedHits().length, state.cursor,
      rightMenu && rightMenu.includes('Paste'), rightMenu && rightMenu.some((l) => l.startsWith('Download'))], [[], 0, 3, true, false]);

    // A row ticked off last, and Select all unticked: nothing picked either.
    row(1);
    row(1, { ctrlKey: true });
    const tickedOff = [sel(), selectedHits().length, $('#download').disabled, unpicked()];
    row(2);
    const selectAll = $('#select-all');
    selectAll.checked = true;
    selectAll.dispatchEvent(new Event('change', { bubbles: true }));
    const allTicked = sel();
    selectAll.checked = false;
    selectAll.dispatchEvent(new Event('change', { bubbles: true }));
    check('blank: a row ticked off last (Ctrl+click), and Select all unticked, pick nothing', [tickedOff, allTicked, sel(), selectedHits().length],
      [[[], 0, true, true], [0, 1, 2, 3], [], 0]);

    // Enter and Space act on the picks, not on a cursor row ticked off while another stays: the
    // folder clicked, a file Ctrl+clicked, the folder Ctrl+clicked off; Enter downloads the file.
    row(0);
    row(1, { ctrlKey: true });
    row(0, { ctrlKey: true });
    const leftOut = [sel(), state.cursor];
    quiet();
    key('Enter');
    const entered = [sentOf('browse').length, b.path, sentOf('enqueue').map((m) => m.groups.map((g) => [g.mode, g.items.map((it) => it.name)]))];
    // The video ticked off with a file still ticked: plain Space picks it (not played), the next plays it.
    row(2);
    row(1, { ctrlKey: true });
    row(2, { ctrlKey: true });
    quiet();
    key(' ');
    const spacedOff = [sel(), sentOf('play').length];
    key(' ');
    check('blank: Enter and Space act on the picks: a folder ticked off with a file picked, Enter downloads the file and opens no folder; plain Space on a ticked-off video picks it alone, the next plays it',
      [leftOut, entered, spacedOff, sentOf('play').map((m) => m.path)],
      [[[1], 0], [0, '/tmp/grab-deselect-t', [[['file', ['a.txt']]]]], [[2], 0], ['/tmp/grab-deselect-t/b.mkv']]);
    quiet();

    // Back to a place left with nothing picked brings it back so (the old cursor row framed only);
    // one left with a row picked, with it picked.
    {
      const navWas = state.nav;
      const pathsWas = { ...state.browsePaths };
      const its = items.map((it, i) => ({ ...it, remote: 'Main', ord: i }));
      const answer = (path, rows) => onBrowseResult({ type: 'browseResult', id: b.id, remote: 'Main', path, top: false,
        crumbs: [], items: rows.map((it) => ({ ...it })) });
      state.nav = { back: [], fwd: [], cur: null };
      browseTo('Main', '/tmp/grab-deselect-t', false);
      answer('/tmp/grab-deselect-t', its);
      row(2);
      blank();
      browseTo('Main', '/tmp/grab-deselect-t/sub', false);
      answer('/tmp/grab-deselect-t/sub', []);
      navGo(-1);
      answer('/tmp/grab-deselect-t', its);
      const backBlank = [b.path, sel(), selectedHits().length, state.cursor, unpicked(), $('#download').disabled];
      row(3);
      browseTo('Main', '/tmp/grab-deselect-t/sub', false);
      answer('/tmp/grab-deselect-t/sub', []);
      navGo(-1);
      answer('/tmp/grab-deselect-t', its);
      const backPicked = [sel(), selectedHits().map((h) => h.name), unpicked()];
      check('blank: Back to a folder left with nothing picked: still nothing picked, the cursor on the old row; left with a row picked: it picked',
        [backBlank, backPicked], [['/tmp/grab-deselect-t', [], 0, 2, true, true], [[3], ['c.bin'], false]]);
      state.nav = navWas;
      state.browsePaths = pathsWas;
      quiet();
    }

    // The same folder listed again keeps nothing picked; another folder has nothing picked either.
    blank();
    showFolder({ keep: true });
    const refreshed = selectedHits().length;
    open('/tmp/grab-deselect-t', items);
    check('blank: a refresh keeps nothing picked; a folder opening has nothing picked either (Download greyed, no count)',
      [refreshed, selectedHits().map((h) => h.name), $('#download').disabled, $('#summary').textContent.includes('selected')], [0, [], true, false]);

    // Search results: the same; an update of them keeps nothing picked, a new search has none either.
    b.under = { query: 'b', path: '/tmp/grab-deselect-t', all: false, whole: false, name: 'grab-deselect-t' };
    const found = [{ name: 'b.mkv', path: '/tmp/grab-deselect-t/b.mkv', size: 5, remote: 'Main' },
      { name: 'b.txt', path: '/tmp/grab-deselect-t/sub/b.txt', size: 2, remote: 'Main' }];
    state.searchId += 1;
    onSearchResult({ type: 'searchResult', id: state.searchId, hits: found.map((h) => ({ ...h })), lists: [], elapsedMs: 5 });
    row(1);
    row(0, { ctrlKey: true });
    blank();
    const inResults = now();
    quiet();
    key('Enter');
    const resultsEnter = sent.length;
    onSearchResult({ type: 'searchResult', id: state.searchId, update: true, hits: found.map((h) => ({ ...h })), lists: [], elapsedMs: 5 });
    const updated = selectedHits().length;
    onSearchResult({ type: 'searchResult', id: state.searchId, hits: found.map((h) => ({ ...h })), lists: [], elapsedMs: 5 });
    check('blank: in search results the same (Save to in the field); an update keeps nothing picked; a new search has nothing picked either',
      [inResults, resultsEnter, updated, selectedHits().map((h) => h.name), $('#download').disabled],
      [{ sel: [], cursor: 0, picks: [], selected: false, download: [true, 'Download'], dest: 'C:\\Downloads', rule: false }, 0, 0, [], true]);
    b.under = null;

    // All servers' top: Enter opens no server after the click.
    Object.assign(b, { server: '', path: '', top: true, crumbs: [], error: '', loading: false, uploadable: false,
      items: state.remotes.map((r, i) => ({ name: r.name, path: '', dir: true, server: r.name, remote: r.name, info: `${r.user}@${r.host}`, ord: i })) });
    showFolder();
    row(1);
    blank();
    quiet();
    key('Enter');
    check('blank: at All servers\' top the same: Enter opens no server', [menuRows().length, sent.map((m) => m.type), b.server], [0, [], '']);

    // An empty folder: a press there takes the focus; Shift+F10 opens the folder's menu as before.
    open('/tmp/grab-deselect-t/sub', []);
    list.blur();
    const emptyTarget = pressAt(box().left + 120, box().top + 20);
    const emptyFocus = document.activeElement === list;
    key('F10', { shiftKey: true });
    const emptyMenu = menuLabels();
    quiet();
    check('blank: an empty folder: a press there takes the focus, Shift+F10 opens its menu', [emptyTarget === list || emptyTarget === $('#empty'),
      emptyFocus, emptyMenu && emptyMenu.includes('Paste')], [true, true, true]);

    quiet();
    Object.assign(b, browseWas);
    state.hits = hitsWas;
    state.remotes = remotesWas;
    state.remote = remoteWas;
    state.destinations = destinationsWas;
    state.sort = sortWas;
    state.filters = filtersWas;
    $('#query').value = queryWas;
    takeSaveTo({ servers: saveToWas });
    setPicks([]);
    state.cursor = -1;
    renderRows();
    renderBrowseBar();
    sent.length = 0;
  }

  // ---- selection (SELECTION.md 3.16): the behaviour table's rows as data -------------------------
  // tests/page/selection-cases.json (window.SELECTION_CASES, from run_page_test.ps1): each row set up,
  // pressed with synthetic events at its named point (and again in search results, which keep the
  // same rules), and its result read; run_page_test.ps1 replays every row with real input through
  // `selTest` once this file is done. Then the tick strip's size and place, the ticking state's two
  // cues, Select all's strip and its words, the 8 px under the last row, drag to tick beside its G
  // rows, and timings on 10,000 rows.
  {
    const SEL = window.SELECTION_CASES || { rows: [], servers: [], downloads: [], cases: [] };
    // A run of rows written as { from, to } (a drag past the list's edge ticks every row it passes).
    const rowsOf = (v) => (v && !Array.isArray(v) && typeof v === 'object' ? Array.from({ length: v.to - v.from + 1 }, (_, k) => v.from + k) : v);
    for (const c of SEL.cases) {
      for (const f of ['picks', 'undo']) if (c.after && c.after[f]) c.after[f] = rowsOf(c.after[f]);
    }
    const b = state.browse;
    const browseWas = { ...b };
    const hitsWas = state.hits;
    const remotesWas = state.remotes;
    const remoteWas = state.remote;
    const destinationsWas = { ...state.destinations };
    const sortWas = state.sort;
    const filtersWas = state.filters;
    const saveToWas = state.saveTo;
    const navWas = state.nav;
    state.nav = { back: [], fwd: [], cur: null }; // a folder opened here goes into a history of its own
    const pathsWas = { ...state.browsePaths };
    const lastWas = lastDownload;
    const recentWas = state.recent; // a search here is recorded among the recent ones
    const accountsWas = new Map(ops.accounts);
    const L = $('#results');
    const dir = '/tmp/grab-sel-t';
    const row = (i) => document.querySelector(`#rows .row[data-i="${i}"]`);
    const rect = (el) => el.getBoundingClientRect();
    const mid = (r) => [r.left + r.width / 2, r.top + r.height / 2];
    // The messages a case's "sent" lists: those that open or download, and a search stopped.
    const opening = ['browse', 'enqueue', 'play', 'cancelSearch'];
    // The case's list length (before.rows, for the drags past the list's edges): the fixture's rows,
    // then files k10.bin, k11.bin...
    let caseRows = 0;
    const listOf = (kind) => {
      if (kind === 'allServers') {
        return state.remotes.map((r, i) => ({ name: r.name, path: '', dir: true, server: r.name, remote: r.name, info: `${r.user}@${r.host}`, ord: i }));
      }
      // Search results: the same rows, one folder down, so the Folder column has its link.
      const at = kind === 'results' ? `${dir}/sub` : dir;
      const rows = [...SEL.rows];
      for (let i = rows.length; i < caseRows; ++i) rows.push({ name: `k${i}.bin`, size: 1000 + i });
      return rows.map((r, i) => ({ name: r.name, path: `${at}/${r.name}`, dir: !!r.dir, ...(r.size == null ? {} : { size: r.size }),
        modified: 1764500000 + i * 3600, remote: 'Main', ord: i }));
    };
    // A case's named point (selection-cases.json's "about"), from the elements' rectangles.
    // The buttons a press can name, outside the list: the footer's Clear, its Undo line's Undo and
    // Download, the toolbar's Back, Forward and Up.
    const BUTTONS = { clear: '#sel-clear', undo: '#ops-act', download: '#download', back: '#browse-back', fwd: '#browse-fwd', up: '#browse-up' };
    // A row's box, or for a server row (no box) its strip.
    const boxOf = (el) => el.querySelector('.tick input') || el.querySelector('.tick');
    const pointOf = (a) => {
      if (caseList === 'downloads') return dlPointOf(a);
      if (a.at === 'header-strip') {
        const s = rect($('#select-all-strip'));
        return [s.left + 5, s.top + s.height / 2];
      }
      if (BUTTONS[a.at]) return mid(rect($(BUTTONS[a.at])));
      // The path bar's step with that name (one that opens: not the folder shown).
      if (a.at === 'crumb') {
        const step = [...$('#crumbs').querySelectorAll('.crumb[data-step]')].find((x) => x.textContent === a.label);
        if (!step) throw new Error(`no crumb "${a.label}"`);
        return mid(rect(step));
      }
      // The open menu's entry with that label.
      if (a.at === 'menu') {
        const entry = [...$('#menu').querySelectorAll('button')].find((x) => x.querySelector('.text') && x.querySelector('.text').textContent === a.label);
        if (!entry) throw new Error(`no menu entry "${a.label}"`);
        return mid(rect(entry));
      }
      const n = state.hits.length;
      const last = () => rect(row(n - 1));
      if (a.at === 'under-last+4') return [mid(rect(boxOf(row(n - 1))))[0], last().bottom + 4];
      if (a.at === 'blank+40') return [last().left + 120, last().bottom + 40];
      if (a.at === 'scrollbar') {
        const r = rect(L);
        return [r.left + L.clientLeft + L.clientWidth + (L.offsetWidth - L.clientWidth - 2 * L.clientLeft) / 2, last().bottom + 40];
      }
      const el = row(a.row);
      const r = rect(el);
      const box = rect(boxOf(el));
      const [bx, by] = mid(box);
      const cy = r.top + r.height / 2;
      const points = {
        box: () => [bx, by],
        'box+2x': () => [box.right + 2, by],
        'box-2y': () => [bx, box.top - 2],
        'box-2x': () => [box.left - 2, by],
        'box+2y': () => [bx, box.bottom + 2],
        'strip-left': () => [r.left + 1, cy],
        'strip-right': () => [rect(el.querySelector('.tick')).right - 1, cy],
        'strip-top': () => [bx, r.top + 1],
        'strip-bottom': () => [bx, r.top + 30],
        name: () => [rect(el.querySelector('.name')).left + 40, cy],
        size: () => mid(rect(el.querySelector('.size'))),
        date: () => mid(rect(el.querySelector('.modified'))),
        go: () => mid(rect(el.querySelector('.go'))),
      };
      if (!points[a.at]) throw new Error(`no point "${a.at}"`);
      return points[a.at]();
    };
    const actsOf = (c) => (Array.isArray(c.act) ? c.act : [c.act]);
    // A press's point and buttons, from the elements' rectangles as they are now.
    const pressOf = (a) => {
      const [x, y] = pointOf(a);
      return { x, y, button: a.button || 'left', mods: a.mods || [], count: a.count || 1, first: a.second ? 2 : 1, ...(a.down ? { down: true } : {}) };
    };
    // A drag's pointer (3.12): where the held press was and where the pointer is now.
    let pressAt = null;
    let dragAt = null;
    // A move's target (selection-cases.json's "about"): a row's middle at the press's x (by the list's
    // scroll and the row height in Browse), px from the pointer, or past the list's top or bottom edge.
    const moveTarget = (m) => {
      if (m.dx !== undefined || m.dy !== undefined) return [dragAt[0] + (m.dx || 0), dragAt[1] + (m.dy || 0)];
      const r = rect(L);
      const top = r.top + L.clientTop;
      if (m.edge === 'bottom') return [pressAt[0], top + L.clientHeight + m.by];
      if (m.edge === 'top') return [pressAt[0], top - m.by];
      if (caseList === 'downloads') return [pressAt[0], mid(rect(dlRowEl(m.row)))[1]];
      return [pressAt[0], top + m.row * ROW - L.scrollTop + ROW / 2];
    };
    const presses = (c) => actsOf(c).map(pressOf);
    // A key as the keyboard gives it: its code, Windows' key code and the text it types (a letter,
    // Space or Enter's CR, none with Ctrl), with Ctrl or Shift held, `count` times. A capital letter
    // with Ctrl is Ctrl with Caps Lock on.
    const KEY_CODES = { ArrowDown: 40, ArrowUp: 38, ArrowLeft: 37, ArrowRight: 39, Home: 36, End: 35, PageUp: 33, PageDown: 34,
      Escape: 27, Enter: 13, Insert: 45, F2: 113, F10: 121, ' ': 32 };
    const keyStepOf = (a) => {
      const k = a.key;
      const letter = /^[a-z]$/i.test(k);
      const vk = letter ? k.toUpperCase().charCodeAt(0) : KEY_CODES[k];
      if (!vk) throw new Error(`no key "${k}"`);
      const mods = a.mods || [];
      const text = mods.includes('ctrl') || mods.includes('meta') ? '' : letter || k === ' ' ? k : k === 'Enter' ? '\r' : '';
      return { key: k, code: letter ? `Key${k.toUpperCase()}` : k === ' ' ? 'Space' : k, vk, text, mods, count: a.count || 1 };
    };
    // A key as the keyboard sends it: to the focused element (the list, or a menu it opened).
    const sendKey = ({ key, code, mods, count }) => {
      for (let n = 0; n < count; ++n) {
        (document.activeElement || document.body).dispatchEvent(new KeyboardEvent('keydown',
          { key, code, bubbles: true, cancelable: true, ctrlKey: mods.includes('ctrl'), shiftKey: mods.includes('shift'), metaKey: mods.includes('meta') }));
      }
    };
    // A press as the mouse makes it, on whatever is at that point (the rows are drawn anew on each).
    // `first` 2: only a double-click's second press.
    const press = ({ x, y, button, mods, count, first = 1, down = false }) => {
      const which = { left: 0, middle: 1, right: 2 }[button];
      if (down) {
        // A press held (a drag's, 3.12): the pointer's press, then the mouse's, as Chromium sends them.
        const at = { bubbles: true, cancelable: true, view: window, button: which, buttons: 1 << which, detail: 1, clientX: x, clientY: y,
          ctrlKey: mods.includes('ctrl'), shiftKey: mods.includes('shift') };
        document.elementFromPoint(x, y).dispatchEvent(new PointerEvent('pointerdown', { ...at, pointerId: 1, pointerType: 'mouse', isPrimary: true }));
        document.elementFromPoint(x, y).dispatchEvent(new MouseEvent('mousedown', at));
        return;
      }
      for (let d = first; d <= count; ++d) {
        const at = { bubbles: true, cancelable: true, view: window, button: which, detail: d, clientX: x, clientY: y,
          ctrlKey: mods.includes('ctrl'), shiftKey: mods.includes('shift') };
        document.elementFromPoint(x, y).dispatchEvent(new MouseEvent('mousedown', at));
        const up = document.elementFromPoint(x, y);
        up.dispatchEvent(new MouseEvent('mouseup', at));
        up.dispatchEvent(new MouseEvent(which === 0 ? 'click' : which === 2 ? 'contextmenu' : 'auxclick', at));
      }
    };
    // The pointer moved with the left button held, in steps of 4 px, as the real pass moves it: while
    // a drag holds the pointer the moves go to the list (its capture); in Downloads to what is there.
    const pointerAt = (x, y, buttons) => {
      const el = caseList === 'downloads' ? document.elementFromPoint(x, y) || document.body : L;
      return { el, init: { bubbles: true, cancelable: true, view: window, clientX: x, clientY: y, buttons, pointerId: 1, pointerType: 'mouse', isPrimary: true } };
    };
    const dragMove = ({ x0, y0, x, y }) => {
      const n = Math.max(1, Math.ceil(Math.max(Math.abs(x - x0), Math.abs(y - y0)) / 4));
      for (let k = 1; k <= n; ++k) {
        const p = pointerAt(x0 + ((x - x0) * k) / n, y0 + ((y - y0) * k) / n, 1);
        p.el.dispatchEvent(new PointerEvent('pointermove', { ...p.init, button: -1 }));
        p.el.dispatchEvent(new MouseEvent('mousemove', { ...p.init, button: 0 }));
      }
    };
    // The drag's auto-scroll (3.12) stepped by hand until the list is at its end or top: its timer
    // never runs while this file's steps run.
    const scrolledTo = (until) => (until === 'top' ? L.scrollTop <= 0 : L.scrollTop >= L.scrollHeight - L.clientHeight - 0.5);
    const dragScroll = (until) => {
      for (let k = 0; k < 5000 && !scrolledTo(until); ++k) {
        const was = L.scrollTop;
        dragScrollTick();
        if (L.scrollTop === was) break; // it stopped: the check says where it is
      }
    };
    const release = ({ x, y }) => {
      const p = pointerAt(x, y, 0);
      p.el.dispatchEvent(new PointerEvent('pointerup', { ...p.init, button: 0 }));
      p.el.dispatchEvent(new MouseEvent('mouseup', { ...p.init, button: 0, detail: 1 }));
    };
    const caseOf = (id) => SEL.cases.find((c) => c.id === id);
    // Whether each of the case's steps landed (so a "nothing changes" row can't pass by missing):
    // a press on the list, its header or the button it names, a key in the list or a menu, dialog or
    // viewer it opened. Set as each step is worked out (stepOf), read by the verdict.
    let landed = [];
    // The list the case set up runs in: folder, results, allServers, or downloads (the D rows).
    let caseList = '';

    // The Downloads table's D rows (SELECTION.md 3.11, chunk 2): the fixture's downloads in the
    // queue's order (ids 901, 902, ...), the folder's files open below it; the table tall enough for
    // every row and 60 px of blank part under them (`scroll`: room for 4 rows, so it scrolls).
    const grid = $('#queue');
    const dlBody = $('#dl-body');
    const dlPanel = $('#downloads');
    const DL_ID = 900;
    const dlQueue = () => SEL.downloads.map((d, k) => {
      const running = d.status === 'running';
      const q = { id: DL_ID + k + 1, remote: 'Main', mode: d.files ? 'folder' : 'file', path: `${dir}/${d.name}`, name: d.name, dest: 'C:\\D',
        local: `C:\\D\\${d.name}`, status: d.status, bytes: d.status === 'done' ? 1000 : running ? 300 : 0, total: 1000, speed: running ? 1000 : 0,
        eta: running ? 1 : null, connections: running ? 1 : 0, note: '', error: '', priority: 'normal', position: k + 1 };
      if (d.files) {
        const n = (s) => d.files.filter((f) => f[1] === s).length;
        Object.assign(q, { gen: 1, files: { total: d.files.length, queued: n('queued'), running: n('running'), paused: 0, done: n('done'), failed: 0, skipped: 0 } });
      }
      return q;
    });
    // What the table and the window were before the first D row, put back by the next other row.
    const dlCase = { on: false };
    const dlCaseEnd = () => {
      if (!dlCase.on) return;
      dlCase.on = false;
      closeMenu();
      if (settings.open) closeSettings();
      dlNoteEnd();
      clearSel();
      Object.assign(dl, { dropped: null, press: null, cursor: '', anchor: '' });
      Object.assign(dlPanel.style, dlCase.style);
      dlSort.key = dlCase.sort;
      dl.show = dlCase.show;
      $('#dl-show').value = dl.show;
      state.queue = dlCase.queue;
      folderOpen.clear();
      renderQueue();
      setDlShow(dl.show);
      setSearching(false);
    };
    const dlSetup = (c) => {
      if (!dlCase.on) {
        Object.assign(dlCase, { on: true, queue: state.queue, show: dl.show, sort: dlSort.key,
          style: { width: dlPanel.style.width, height: dlPanel.style.height, flex: dlPanel.style.flex } });
      }
      const be = c.before || {};
      if (viewer.open) closeViewer();
      closeMenu();
      if (modal) closeModal(false);
      if (be.settings && !settings.open) openSettings();
      if (!be.settings && settings.open) closeSettings();
      dlSort.key = '';
      dl.show = 'all';
      $('#dl-show').value = 'all';
      folderOpen.clear();
      state.queue = dlQueue();
      renderQueue();
      SEL.downloads.forEach((d, k) => {
        if (!d.files) return;
        onFiles({ type: 'files', id: DL_ID + k + 1, gen: 1, from: 0, total: d.files.length,
          rows: d.files.map(([path, s]) => [path, 1000, FS[s], s === 'done' ? 1000 : 0, 2, null, null, 0, 0]) });
      });
      Object.assign(dlPanel.style, { width: '', flex: 'none', height: '600px' });
      const fixed = dlPanel.offsetHeight - dlBody.clientHeight;
      dlPanel.style.height = `${fixed + (be.scroll ? 4 * DL_ROW : dl.n * DL_ROW + 60)}px`;
      updateDlStep();
      dlBody.scrollTop = 0;
      clearSel();
      const picks = be.picks || [];
      for (const i of picks) markSel(dlRow(i));
      const last = picks.length ? picks[picks.length - 1] : null;
      dl.anchor = be.anchor != null ? selKey(dlRow(be.anchor)) : last != null ? selKey(dlRow(last)) : '';
      setDlCursor(dlRow(be.cursor ?? last ?? 0));
      Object.assign(dl, { dropped: null, press: null });
      dlNoteEnd();
      setSearching(!!be.searching);
      renderDlBody();
      // `focus`: results: Browse's list has it (a press on the table must take it); else the table.
      if (be.focus === 'results') $('#results').focus(); else grid.focus();
      sent.length = 0;
      landed = [];
      return actsOf(c).length;
    };
    const dlRowEl = (i) => dl.bound.get(dlRow(i).key);
    // A D row's named point (selection-cases.json's "about"), never on a <select> or its label (the
    // Show filter, a row's priority).
    const dlPointOf = (a) => {
      const b = rect(dlBody);
      const points = {
        undo: () => mid(rect($('#dl-note-act'))),
        'blank+40': () => [b.left + 120, rect(dlRowEl(dl.n - 1)).bottom + 40],
        scrollbar: () => [b.left + dlBody.clientLeft + dlBody.clientWidth + (dlBody.offsetWidth - dlBody.clientWidth - 2 * dlBody.clientLeft) / 2,
          b.top + dlBody.clientHeight / 2],
        name: () => {
          const t = rect(dlRowEl(a.row).querySelector('.dl-text'));
          const r = rect(dlRowEl(a.row));
          return [t.left + Math.min(12, t.width / 2), r.top + r.height / 2];
        },
      };
      if (!points[a.at]) throw new Error(`no point "${a.at}" in Downloads`);
      const [x, y] = points[a.at]();
      const el = document.elementFromPoint(x, y);
      if (el && el.closest('select, option, label')) throw new Error(`the point "${a.at}" is on a select or its label`);
      return [x, y];
    };
    // Whether a D row's press is where it names: its row, the blank part, the scroll bar, the Undo.
    const dlLanded = (a, x, y) => {
      const el = document.elementFromPoint(x, y);
      if (!el) return false;
      if (a.at === 'undo') return !!el.closest('#dl-note-act');
      if (a.at === 'name') return !!el.closest(`.dl-row[data-key="${CSS.escape(dlRow(a.row).key)}"]`);
      if (a.at === 'blank+40') return el === dlBody;
      return el === dlBody && onDlScrollBar({ clientX: x, clientY: y });
    };
    // What a D row's "after" says, beside the table now: the rows selected (as the menus take them),
    // drawn so and aria-selected, what Ctrl+Z would bring back, the head's note in the summary's
    // place, the messages that open or stop a search, the cursor, Settings, a menu, the focus.
    const dlResult = (c) => {
      const a = c.after;
      const rows = Array.from({ length: dl.n }, (_, i) => dlRow(i));
      const els = [...dlBody.querySelectorAll('.dl-row:not([hidden])')];
      const drawn = (pred) => els.filter(pred).map((e) => dlIndexOf(e.dataset.key)).filter((i) => i !== undefined).sort((x, y) => x - y);
      const d = dl.dropped;
      const inDrop = (r) => (r.kind === 'file' ? !!d.fsel && d.fsel.id === r.id && !!d.fsel.on[r.index] : r.kind === 'dl' && d.sel.has(r.key));
      const note = $('#dl-note');
      const got = {
        picks: rows.flatMap((r, i) => (r.kind !== 'msg' && isSel(r) ? [i] : [])),
        rows: drawn((e) => e.classList.contains('sel')),
        aria: drawn((e) => e.getAttribute('aria-selected') === 'true'),
        undo: d ? rows.flatMap((r, i) => (inDrop(r) ? [i] : [])) : null,
        line: note.hidden ? '' : note.textContent + ($('#dl-note-act-box').hidden ? '' : ` · ${$('#dl-note-act').textContent}`),
        summary: getComputedStyle($('#dl-summary')).display !== 'none',
        sent: sent.filter((m) => ['openFile', 'openDir', 'openFolder', 'showFile', 'cancelSearch', 'browse'].includes(m.type)).map((m) => m.type),
        landed: landed.length === actsOf(c).length && landed.every(Boolean),
        drag: !!tickDrag || dragTimer !== 0, // Browse's drag to tick never starts here (3.12)
      };
      const want = { picks: a.picks, rows: a.picks, aria: a.picks, undo: a.undo || null, line: a.line || '', summary: !a.line, sent: a.sent || [], landed: true,
        drag: false };
      if ('cursor' in a) {
        got.cursor = dlIndexOf(dl.cursor);
        want.cursor = a.cursor;
      }
      if ('settings' in a) {
        got.settings = settings.open;
        want.settings = a.settings;
      }
      if ('menu' in a) {
        got.menu = !$('#menu').hidden;
        want.menu = a.menu;
      }
      if (a.focus) {
        got.focus = document.activeElement === grid ? 'table' : (document.activeElement && document.activeElement.id) || 'none';
        want.focus = a.focus;
      }
      if ('anchor' in a) {
        got.anchor = dlIndexOf(dl.anchor) ?? null;
        want.anchor = a.anchor;
      }
      return { got, want };
    };
    // The folders a change step opens (selection-cases.json's "about"): the fixture's folder, its
    // parent (/tmp, holding it), the search results' folder (sub, holding them) and any other (two
    // files).
    const itemsAt = (path) => (path === dir ? listOf('folder') : path === `${dir}/sub` ? listOf('results') : [
      ...(path === '/tmp' ? [{ name: 'grab-sel-t', path: dir, dir: true }] : []),
      { name: 'x.bin', path: `${path}/x.bin`, size: 1 }, { name: 'y.bin', path: `${path}/y.bin`, size: 2 }]);
    const crumbsAt = (path) => path.split('/').filter(Boolean).map((name, k, all) => ({ name, path: `/${all.slice(0, k + 1).join('/')}` }));
    // The folder asked for comes (or the one shown again, `update`: after a change on the server).
    const answer = (items = itemsAt(b.path), update = false) => onBrowseResult({ type: 'browseResult', id: b.id, remote: 'Main', path: b.path,
      top: false, crumbs: crumbsAt(b.path), uploadable: true, update, items: items.map((it) => ({ ...it })) });
    const lastSent = (type) => sent.filter((m) => m.type === type).pop();
    // A change step: the page's own calls, as the window's code makes them (both passes run them here).
    const doChange = (a) => {
      const query = $('#query');
      const without = new Set(a.without || []);
      switch (a.change) {
        case 'words':
          query.value = a.text;
          query.dispatchEvent(new Event('input', { bubbles: true }));
          break;
        case 'filter':
          state.filters = { kinds: new Set(a.kinds), min: null, max: null, minText: '', maxText: '' };
          refilter();
          break;
        case 'sort':
          clickSort(a.key);
          break;
        case 'relist': {
          // `first`: with a row of that name added on top (a folder sorting first, the best hit).
          const top = (at) => (a.first ? [{ name: a.first, path: `${at}/${a.first}`, dir: true, remote: 'Main', ord: -1 }] : []);
          if (b.under) {
            onSearchResult({ type: 'searchResult', id: state.searchId, update: true, hits: [...top(`${dir}/sub`), ...listOf('results').filter((h, i) => !without.has(i))], lists: [], elapsedMs: 5 });
          } else {
            answer([...top(dir), ...listOf('folder').filter((h, i) => !without.has(i))], true);
          }
          break;
        }
        case 'search':
          query.value = 'x';
          searchBelow('x');
          onSearchResult({ type: 'searchResult', id: state.searchId, hits: listOf('results'), lists: [], elapsedMs: 5 });
          break;
        case 'enter':
          // Enter in the search box: the words typed (a words step, which filtered the folder) searched.
          startSearch();
          onSearchResult({ type: 'searchResult', id: state.searchId, hits: listOf('results'), lists: [], elapsedMs: 5 });
          break;
        case 'answer':
          // The folder asked for (`add`: with a row added on the server meanwhile).
          answer(a.add ? [...itemsAt(b.path), { name: a.add, path: `${b.path}/${a.add}`, size: 1 }] : itemsAt(b.path));
          break;
        case 'open':
          // A server opened from All servers' top, its answer not come yet.
          browseTo(a.server, '', true);
          break;
        case 'server':
          // Another server picked in the server picker.
          pickRemote(a.name);
          break;
        case 'go':
          browseTo('Main', a.path, false);
          answer();
          break;
        case 'address': {
          // A path typed in the path bar and Enter; the answer as the backend gives it (typed), with the
          // file it names picked (`select`).
          startEdit();
          $('#address').value = a.path;
          goAddress();
          onBrowseResult({ type: 'browseResult', id: b.id, remote: 'Main', path: a.path, top: false, crumbs: crumbsAt(a.path), uploadable: true,
            typed: true, ...(a.select ? { select: a.select } : {}), items: itemsAt(a.path).map((it) => ({ ...it })) });
          break;
        }
        case 'back':
          // Back by its key (Alt+←, the mouse's side button): the focus stays where it was.
          navGo(-1);
          break;
        case 'allServers':
          // All servers picked in the server picker: its top, with no server it had open.
          delete state.browsePaths[ALL];
          pickRemote(ALL);
          break;
        case 'view':
          openViewer(state.hits[a.row]);
          break;
        case 'newFolder':
          newFolder();
          break;
        case 'name': {
          const box = $('#fo-name');
          box.value = a.text;
          box.dispatchEvent(new Event('input', { bubbles: true }));
          break;
        }
        case 'made': {
          // The folder made, then the folder again from the server with it (folders first, A to Z).
          const mk = lastSent('filesMkdir');
          onFilesDone({ type: 'filesDone', token: mk.token, op: 'mkdir', ok: true, path: `${mk.dir}/${mk.name}` });
          const rows = listOf('folder');
          rows.splice(2, 0, { name: mk.name, path: `${mk.dir}/${mk.name}`, dir: true });
          answer(rows, true);
          break;
        }
        case 'renamed': {
          // The row renamed; a folder comes again from the server (search results rename it themselves).
          const rn = lastSent('filesRename');
          const to = `${parentOf(rn.path)}/${rn.name}`;
          onFilesDone({ type: 'filesDone', token: rn.token, op: 'rename', ok: true, path: to });
          if (!b.under) answer(listOf('folder').map((h) => (h.path === rn.path ? { ...h, path: to, name: rn.name } : h)), true);
          break;
        }
        case 'show':
          // The Downloads table's Show filter, as its <select> sets it.
          setDlShow(a.value);
          break;
        case 'finish': {
          // Those files of a folder finished, as the backend's fileDelta says, drawn at once.
          for (const i of a.rows) {
            const r = dlRow(i);
            onFileDelta({ type: 'fileDelta', id: r.id, gen: dl.stores.get(r.id).gen, rows: [[r.index, FS.done, 1000, 0, null, 2, null, 0]] });
          }
          cancelAnimationFrame(dl.filesFrame);
          refreshFiles();
          break;
        }
        case 'remove': {
          // Those downloads gone from the queue (cleared, or removed by the backend).
          const ids = new Set(a.rows.map((i) => dlRow(i).id));
          state.queue = state.queue.filter((q) => !ids.has(q.id));
          renderQueue();
          break;
        }
        default:
          throw new Error(`no change "${a.change}"`);
      }
    };
    // How often the list lost the focus since the case was set up: a press on Clear, Undo or the
    // header's strip must leave it there throughout ("kept"; real input only moves the focus).
    let blurs = 0;
    L.addEventListener('blur', () => { blurs += 1; });
    // The case's k-th step, worked out when its turn comes (Undo shows only after the step before
    // it): a press's point and buttons, or a key.
    const stepOf = (c, k) => {
      const a = actsOf(c)[k];
      if (a.change !== undefined) {
        landed[k] = true;
        return { change: a.change };
      }
      // A drag's steps after its held press (3.12): a move from the pointer to its target, the
      // auto-scroll waited for, the release where the pointer is.
      if (a.move !== undefined) {
        landed[k] = true;
        const [x, y] = moveTarget(a.move);
        const s = { move: true, x0: dragAt[0], y0: dragAt[1], x, y };
        dragAt = [x, y];
        return s;
      }
      if (a.scroll !== undefined) {
        landed[k] = true;
        return { scroll: a.scroll };
      }
      if (a.up !== undefined) {
        landed[k] = true;
        return { up: true, x: dragAt[0], y: dragAt[1] };
      }
      if (a.key !== undefined) {
        const el = document.activeElement;
        landed[k] = !!el && !!el.closest(caseList === 'downloads' ? '#queue, #menu' : '#results, #menu, #modal, #viewer');
        return keyStepOf(a);
      }
      const p = pressOf(a);
      if (p.down) {
        pressAt = [p.x, p.y];
        dragAt = [p.x, p.y];
      }
      if (caseList === 'downloads') {
        landed[k] = dlLanded(a, p.x, p.y);
        return p;
      }
      const el = document.elementFromPoint(p.x, p.y);
      landed[k] = !!el && !!el.closest(BUTTONS[a.at] || (a.at === 'menu' ? '#menu' : a.at === 'crumb' ? '#crumbs .crumb[data-step]' : '#results, .results-head'));
      return p;
    };
    const runStep = (c, k) => {
      const s = stepOf(c, k);
      if (s.change) doChange(actsOf(c)[k]);
      else if (s.vk) sendKey(s);
      else if (s.move) dragMove(s);
      else if (s.scroll) dragScroll(s.scroll);
      else if (s.up) release(s);
      else press(s);
    };
    // The case's list and picks, as its "before" says; returns how many steps it has.
    const setup = (id, kind) => {
      const c = caseOf(id);
      if (!c) throw new Error(`no case ${id}`);
      kind = kind || c.list;
      caseList = kind;
      caseRows = (c.before && c.before.rows) || 0;
      // No press or drag held from a case before (3.12).
      tickDrag = null;
      stopDragScroll();
      pointerDown = null;
      if (kind === 'downloads') return dlSetup(c);
      dlCaseEnd(); // a D row's table and window put back
      if (viewer.open) closeViewer();
      closeMenu();
      if (modal) closeModal(false);
      state.remotes = SEL.servers.map((name) => ({ name, host: 'h', user: 'u' }));
      state.remote = 'Main';
      state.destinations = { Main: 'C:\\Downloads' };
      state.sort = { key: '', dir: 'asc', then: null };
      state.filters = { kinds: new Set(), min: null, max: null, minText: '', maxText: '' };
      takeSaveTo({ servers: {} });
      // Main may be changed (New folder, Rename): its account known, so nothing is asked.
      ops.accounts.set('Main', { readOnly: false });
      $('#query').value = '';
      L.scrollTop = 0;
      const folder = { inited: true, server: 'Main', path: dir, top: false, loading: false, error: '', uploadable: true, severalRoots: false,
        typed: null, crumbs: crumbsAt(dir), pendingSelect: null, pendingPicks: null, keepSelection: false };
      // The place on screen in Back's history, with nothing behind or ahead of it.
      state.nav = { back: [], fwd: [], cur: { remote: 'Main', server: kind === 'allServers' ? '' : 'Main', path: kind === 'allServers' ? '' : dir,
        top: kind === 'allServers', cursorKey: null, scroll: null, shown: true } };
      if (kind === 'results') {
        Object.assign(b, folder, { items: listOf('folder'), under: { query: 'x', path: dir, all: false, whole: false, name: 'grab-sel-t' } });
        state.searchId += 1;
        onSearchResult({ type: 'searchResult', id: state.searchId, hits: listOf('results'), lists: [], elapsedMs: 5 });
      } else if (kind === 'allServers') {
        Object.assign(b, { server: '', path: '', top: true, crumbs: [], under: null, error: '', loading: false, uploadable: false, items: listOf(kind) });
        showFolder();
      } else {
        Object.assign(b, folder, { under: null, items: listOf(kind) });
        showFolder();
      }
      renderBrowseBar();
      const be = c.before || {};
      if (!be.fresh) {
        const picks = be.picks || [];
        setPicks(picks, !!be.ticking);
        if (be.anchor != null) state.picks.anchor = rowKey(state.hits[be.anchor]);
        state.cursor = be.cursor ?? (picks.length ? picks[picks.length - 1] : 0);
      }
      state.picks.dropped = null;
      pressBefore = null;
      // Nothing said in the footer, no cut or copy held (`clip`: the picks cut), no search running
      // (`searching`: one is), no name being typed.
      ops.result = null;
      ops.over = null;
      ops.running = null;
      renderOps();
      ops.clip = be.clip ? { server: 'Main', op: 'cut', items: pickedNow().map((i) => ({ path: state.hits[i].path, name: state.hits[i].name, dir: !!state.hits[i].dir })),
        keys: new Set(pickedNow().map((i) => rowKey(state.hits[i]))) } : null;
      renderClip();
      setSearching(!!be.searching);
      endTypeAhead();
      renderRows();
      if (be.scroll === 'end') {
        L.scrollTop = L.scrollHeight;
        drawRows();
      } else if (be.scroll && typeof be.scroll === 'object') {
        // A row at the list's bottom edge (`bottomRow`: its bottom on the edge) or top (`topRow`).
        L.scrollTop = be.scroll.bottomRow != null ? Math.max(0, (be.scroll.bottomRow + 1) * ROW - L.clientHeight) : be.scroll.topRow * ROW;
        drawRows();
      }
      picksQuiet(); // the case's own steps are what the live region says
      // Keys go to the list, as after a click on it; a press on a footer button must leave it there.
      const acts = actsOf(c);
      if (acts.some((a) => a.key !== undefined || a.at === 'clear' || a.at === 'undo')) L.focus();
      else if (document.activeElement) document.activeElement.blur();
      // `focus`: download: the focus on Download, as after a click on it.
      if (be.focus === 'download') $('#download').focus();
      sent.length = 0;
      landed = [];
      blurs = 0;
      return acts.length;
    };
    // The footer's line as it reads ("3 unselected · Undo"), '' while it is hidden.
    const lineNow = () => ($('#ops').hidden ? '' : $('#ops-text').textContent + ($('#ops-act').hidden ? '' : ` · ${$('#ops-act').textContent}`));
    // The open menu: 'folder' for the open folder's own, else its Download entry's words ("Download",
    // "Download 2"); null with none open.
    const menuNow = () => {
      if ($('#menu').hidden) return null;
      const labels = [...$('#menu').querySelectorAll('button .text')].map((t) => t.textContent);
      if (labels.includes('New folder…') && !labels.some((l) => l.startsWith('Download'))) return 'folder';
      return labels.find((l) => /^Download( \d+)?$/.test(l)) || labels.join('|');
    };
    // What the case's "after" says, beside what is there now: the picks (as Download and the menus
    // take them), the state, the rows drawn picked and their boxes, the list's ticking class and the
    // footer's tag, the footer's count and Download's word, what the drop kept for Undo and the
    // footer's line saying it (from chunk 1b), the messages that open or download, the viewer, the
    // open menu, the right-click target's outline, a cut held.
    const result = (c) => {
      if (caseList === 'downloads') return dlResult(c);
      const a = c.after;
      const sel = [...document.querySelectorAll('#rows .row')];
      const opened = sent.filter((m) => opening.includes(m.type));
      const dropped = state.picks.dropped;
      const n = a.picks.filter((i) => !state.hits[i].server).length;
      // Of a long list only the rows in view (10 more above and below) and the cursor's are drawn
      // (drawRows).
      const first = Math.max(0, Math.floor(L.scrollTop / ROW) - 10);
      const last = Math.min(state.hits.length, Math.ceil((L.scrollTop + L.clientHeight) / ROW) + 10);
      const drawn = a.picks.filter((i) => (i >= first && i < last) || i === state.cursor);
      const ticked = a.picks.length;
      const gone = (a.undo || []).filter((i) => !a.picks.includes(i)).length;
      const got = {
        picks: pickIndexes(), ticking: state.picks.ticking,
        rows: sel.filter((r) => r.classList.contains('sel')).map((r) => Number(r.dataset.i)),
        boxes: sel.filter((r) => { const x = r.querySelector('.tick input'); return !!x && x.checked; }).map((r) => Number(r.dataset.i)),
        // The grid's rows as a screen reader has them (3.13): aria-selected follows the ticks.
        aria: sel.filter((r) => r.getAttribute('aria-selected') === 'true').map((r) => Number(r.dataset.i)),
        cue: L.classList.contains('ticking'), tag: $('#sel-count').classList.contains('ticking'),
        count: $('#sel-count').textContent.split(' ')[0], download: $('#download').textContent,
        // Download lit only with a file or folder picked and shown: greyed in a new list (nothing picked).
        lit: !$('#download').disabled,
        hidden: $('#sel-hidden').hidden ? '' : $('#sel-hidden').textContent,
        // Every key kept is a row shown picked or a hidden pick: none of a row gone from the list.
        keys: state.picks.keys.size,
        undo: dropped ? state.hits.flatMap((h, i) => (dropped.keys.has(rowKey(h)) ? [i] : [])) : null,
        line: lineNow(),
        sent: opened.map((m) => m.type), viewer: viewer.open ? state.hits.indexOf(viewer.list[viewer.index]) : null,
        menu: menuNow(), target: sel.filter((r) => r.classList.contains('menu-target')).map((r) => Number(r.dataset.i)),
        clip: !!ops.clip,
        landed: landed.length === actsOf(c).length && landed.every(Boolean),
        drag: !!tickDrag || dragTimer !== 0, // no drag to tick left going (3.12)
      };
      const want = {
        picks: a.picks, ticking: a.ticking, rows: drawn, boxes: drawn.filter((i) => !state.hits[i].server), aria: drawn, cue: a.ticking, tag: a.ticking,
        count: ticked || a.hidden ? String(ticked) : '', download: n > 1 ? `Download ${n}` : 'Download',
        lit: n > 0,
        hidden: a.hidden ? ` · ${a.hidden} more hidden` : '',
        keys: ticked + (a.hidden || 0),
        undo: a.undo || null,
        line: a.line ?? (!a.undo ? '' : gone ? `${gone} unselected · Undo` : `All ${a.picks.length} selected · Undo`),
        sent: a.sent || [], viewer: a.viewer ?? null,
        menu: a.menu ?? null, target: a.target || [], clip: !!a.clip,
        landed: true,
        drag: false,
      };
      // Where a drag past the list's edge left it (3.12).
      if (a.scrolled) {
        got.scrolled = scrolledTo('end') ? 'end' : scrolledTo('top') ? 'top' : 'between';
        want.scrolled = a.scrolled;
      }
      if ('cursor' in a) {
        got.cursor = state.cursor;
        want.cursor = a.cursor;
      }
      if ('anchor' in a) {
        got.anchor = anchorIndex();
        want.anchor = a.anchor;
      }
      // A new list nothing was picked or moved in yet: its first ↓ or ↑ lands on the cursor row.
      if ('fresh' in a) {
        got.fresh = state.picks.fresh;
        want.fresh = a.fresh;
      }
      // Whether the search results closed (Esc).
      if ('closed' in a) {
        got.closed = !b.under;
        want.closed = a.closed;
      }
      if (a.focus) {
        got.focus = document.activeElement === L ? 'list' : (document.activeElement && document.activeElement.id) || 'none';
        want.focus = a.focus;
      }
      if (a.kept) {
        got.kept = blurs === 0;
        want.kept = true;
      }
      if (a.queued) {
        got.queued = opened.filter((m) => m.type === 'enqueue').flatMap((m) => m.groups.flatMap((g) => g.items.map((it) => it.name)));
        want.queued = a.queued;
      }
      // Select all's box: all, some, none, or greyed (All servers' top).
      if (a.selectAll) {
        const box = $('#select-all');
        got.selectAll = box.disabled ? 'greyed' : box.checked ? 'all' : box.indeterminate ? 'some' : 'none';
        want.selectAll = a.selectAll;
      }
      return { got, want };
    };
    const nameOf = (c, how) => `selection${how ? ` ${how}` : ''}: ${c.id}${c.note ? ` (${c.note})` : ''}`;
    // The keyboard's place (the cursor row's bar, and its frame while the list has the focus) shows
    // only while the keys are in use (app.js keysInUse, html.keys), in Browse's list and the Downloads
    // table, whether or not rows are picked: a key shows it (an arrow, a Tab into the list, a key in
    // the search box), any press of the mouse hides it (on a row, the blank part, the header, the
    // search box), and the next key shows it on the same row; Ctrl or Shift alone (a Ctrl+click or
    // Shift+click holds one, which Windows repeats while held) and Esc don't. Each step: a press (a
    // row's or the blank part's point as the cases name them, or `el`: an element's middle; `focus`:
    // the element a real press gives the focus, given by hand in this pass) or a key (`to`: where a
    // real Tab moves the focus, moved by hand in this pass); `want`: the cursor row's marks after it
    // (`dl`: and Download, lit or greyed). Keys that are not use of the page (a volume key, a Win+
    // combination) don't show it either. `opened`: a list opened with the mouse has nothing picked:
    // no mark on its first row and Download greyed whatever the input; a Tab into the list frames it
    // (still nothing picked), and the first ↓ picks it (the bar, Download lit).
    const MARKS = {
      browse: { setup: 'K2', steps: [
        { key: 'ArrowDown', want: 'bar+frame' },
        { at: 'blank+40', want: 'none' }, // the report: nothing picked, the frame stayed
        { key: 'AudioVolumeUp', want: 'none' },
        { key: 'e', mods: ['meta'], want: 'none' },
        { key: 'Shift', want: 'none' },
        { key: 'Control', want: 'none' },
        { key: 'Escape', want: 'none' },
        { key: 'ArrowDown', want: 'bar+frame' },
        { row: 7, at: 'name', want: 'none' },
        { key: 'Control', mods: ['ctrl'] }, { row: 2, at: 'name', mods: ['ctrl'] }, { key: 'Control', mods: ['ctrl'], want: 'none' },
        { key: 'Shift', mods: ['shift'] }, { row: 4, at: 'name', mods: ['shift'] }, { key: 'Shift', mods: ['shift'], want: 'none' },
        { key: 'Tab', mods: ['shift'], to: '.results-head .sort.modified', want: 'bar' },
        { el: '#dir-head', want: 'none' },
        { key: 'Tab', to: '#results', want: 'bar+frame' },
        { el: '#query', focus: '#query', want: 'none' },
        { key: 'End', want: 'bar' },
        { row: 6, at: 'name', want: 'none' },
        { key: 'ArrowUp', want: 'bar+frame' },
      ] },
      downloads: { setup: 'D5', steps: [
        { key: 'ArrowDown', want: 'bar+frame' },
        { row: 3, at: 'name', want: 'none' },
        { key: 'Escape', want: 'none' },
        { key: 'ArrowDown', want: 'bar+frame' },
        { at: 'blank+40', want: 'none' },
        { key: 'Control', want: 'none' },
        { key: 'ArrowDown', want: 'bar+frame' },
        // A press on a row's ≡ (its drag) changes nothing and takes no focus; its pointerdown
        // stops the mousedown.
        { row: 6, at: 'grip', want: 'none' },
        { key: 'ArrowDown', want: 'bar+frame' },
        { key: 'Control', mods: ['ctrl'] }, { row: 8, at: 'name', mods: ['ctrl'] }, { key: 'Control', mods: ['ctrl'], want: 'none' },
        { key: 'Shift', mods: ['shift'] }, { row: 1, at: 'name', mods: ['shift'] }, { key: 'Shift', mods: ['shift'], want: 'none' },
        { key: 'Escape', want: 'none' },
        { key: 'ArrowUp', want: 'bar+frame' },
      ] },
      opened: { setup: 'M7', steps: [
        { el: '#dir-head', want: 'none', dl: 'greyed' },
        { key: 'AudioVolumeUp', want: 'none', dl: 'greyed' },
        { key: 'Tab', to: '#results', want: 'frame', dl: 'greyed' },
        { key: 'ArrowDown', want: 'bar+frame', dl: 'lit' },
      ] },
    };
    // Ctrl, Shift and Tab as the keyboard sends them (the others: keyStepOf).
    const OTHER_KEYS = { Control: ['ControlLeft', 17], Shift: ['ShiftLeft', 16], Tab: ['Tab', 9], AudioVolumeUp: ['AudioVolumeUp', 175] };
    // The cursor row's marks now: bar, frame, bar+frame or none.
    const marksNow = (seq) => {
      const el = seq === 'downloads' ? dlBody.querySelector('.dl-row.cursor') : document.querySelector('#rows .row.cursor');
      if (!el) return 'no cursor row';
      const s = getComputedStyle(el).boxShadow;
      return [s.includes('2px 0px 0px') && 'bar', s.includes('1px inset') && 'frame'].filter(Boolean).join('+') || 'none';
    };
    const marksLabel = (a) => [...(a.mods || []), a.key || (a.el ? `press ${a.el}` : `press ${a.row != null ? `row ${a.row} ` : ''}${a.at}`)].join('+');
    // A sequence's readings: after each step with a `want`, its label and the marks (with a press
    // that missed its target or a Tab that took the focus elsewhere said).
    const marksGot = { browse: [], downloads: [], opened: [] };
    const marksMiss = { browse: [], downloads: [], opened: [] };
    const marksSetup = (seq) => {
      setup(MARKS[seq].setup);
      state.recent = []; // a press into the empty search box opens no Recent searches over the list
      marksGot[seq] = [];
      marksMiss[seq] = [];
      return MARKS[seq].steps.length;
    };
    // The k-th step, worked out when its turn comes: a key { key, code, vk, text, mods, count } or a
    // press { x, y, button, mods, count } as stepOf gives them.
    const marksStep = (seq, k) => {
      const a = MARKS[seq].steps[k];
      if (a.key !== undefined) {
        const other = OTHER_KEYS[a.key];
        return { ...(other ? { key: a.key, code: other[0], vk: other[1], text: '', mods: a.mods || [], count: 1 } : keyStepOf(a)), ...(a.to ? { to: a.to } : {}) };
      }
      const [x, y] = a.el ? mid(rect($(a.el))) : a.at === 'grip' ? mid(rect(dlRowEl(a.row).querySelector('.dl-grip'))) : pointOf(a);
      const at = document.elementFromPoint(x, y);
      const target = a.el || (a.at === 'blank+40' ? (seq === 'downloads' ? '#dl-body' : '#results')
        : seq === 'downloads' ? `.dl-row[data-key="${CSS.escape(dlRow(a.row).key)}"]${a.at === 'grip' ? ' .dl-grip' : ''}` : `#rows .row[data-i="${a.row}"]`);
      if (!at || !at.closest(target) || (a.at === 'blank+40' && at.closest('.row, .dl-row'))) marksMiss[seq].push(`${marksLabel(a)} missed`);
      return { x, y, button: 'left', mods: a.mods || [], count: 1, ...(a.focus ? { focus: a.focus } : {}) };
    };
    // After the k-th step: its reading, if it has a `want`.
    const marksRead = (seq, k) => {
      const a = MARKS[seq].steps[k];
      const to = a.to || a.focus;
      if (to && document.activeElement !== $(to)) marksMiss[seq].push(`${marksLabel(a)}: the focus on ${document.activeElement ? document.activeElement.id || document.activeElement.className : 'nothing'}`);
      if (a.want) marksGot[seq].push(`${marksLabel(a)} ${marksNow(seq)}${a.dl ? `, Download ${$('#download').disabled ? 'greyed' : 'lit'}` : ''}` +
        `${a.dl && seq === 'opened' ? `, ${state.cursor === 0 ? 'the first row' : `row ${state.cursor}`} ${pickIndexes().length ? `picked ${pickIndexes()}` : 'nothing picked'}` : ''}`);
      return true;
    };
    const marksResult = (seq) => ({ got: [...marksGot[seq], ...marksMiss[seq]],
      want: MARKS[seq].steps.filter((a) => a.want).map((a) => `${marksLabel(a)} ${a.want}${a.dl ? `, Download ${a.dl}` : ''}` +
        `${a.dl && seq === 'opened' ? `, the first row ${a.dl === 'lit' ? 'picked 0' : 'nothing picked'}` : ''}`) });
    const marksName = (seq, how) => seq === 'opened' ? `selection${how ? ` ${how}` : ''}: a list opened with the mouse has nothing picked: ` +
      'no mark and Download greyed after a press elsewhere and a volume key; a Tab into the list frames its first row (nothing picked); the first ↓ picks that row (the bar, Download lit)' :
      `selection${how ? ` ${how}` : ''}: the keyboard's place in ${seq === 'browse' ? 'Browse' : 'the Downloads table'} ` +
      'shows only while the keys are in use: a key shows it, a mouse press (a row, the blank part, a Ctrl+ or Shift+click' +
      `${seq === 'browse' ? ', the header, the search box' : ', a row\'s ≡'}) hides it; Ctrl, Shift alone and Esc don't show it` +
      `${seq === 'browse' ? ', nor a volume key or a Win+ key' : ''}` +
      `${seq === 'browse' ? '; a Tab into the list and a key in the search box do' : ''}`;

    // For run_page_test.ps1's real-input pass, once this file is done (SELECTION.md 3.16).
    window.selTest = {
      // The rows with input in them (a press or a key): a row of changes only is this file's alone.
      ids: () => SEL.cases.filter((c) => actsOf(c).some((a) => a.change === undefined)).map((c) => c.id),
      // The page as the pass needs it: Browse with the room the list's rows and 48 px under them need.
      prepare() {
        const done = $('#test-out');
        if (done) done.hidden = true;
        if (settings.open) closeSettings();
        $('#downloads').style.width = '';
        state.queue = [];
        renderQueue();
        // A drag to tick never starts the browser's own drag (3.12): counted for afterDrag().
        window.dragStarts = 0;
        document.addEventListener('dragstart', () => { window.dragStarts += 1; }, true);
        return L.clientHeight;
      },
      // Whether the drag's auto-scroll has brought the list to its end or top (3.12).
      scrolled: (until) => scrolledTo(until),
      // Whether the list holds the pointer (a drag going captures it).
      captured: () => L.hasPointerCapture(tickDrag ? tickDrag.pointerId : 1),
      // After a real drag: the picks, the pointer let go, no drag left, no browser drag started in the
      // whole pass, no text selected, the drop overlay never shown.
      afterDrag: () => JSON.stringify([pickedNow(), L.hasPointerCapture(1), !!tickDrag, window.dragStarts, String(document.getSelection()),
        $('#drop-overlay').hidden]),
      // The case set up; how many steps it has, each worked out by step() when its turn comes: a
      // press { x, y, button, mods, count, first } or a key { key, code, vk, text, mods, count }.
      setup: (id) => setup(id),
      step: (id, k) => stepOf(caseOf(id), k),
      // A change step, run by the page when its turn comes.
      change(id, k) {
        doChange(actsOf(caseOf(id))[k]);
        return true;
      },
      point: (a) => pointOf(a),
      // The live region's words now (what 400 ms later would say), for the accessibility tree.
      say() {
        sayPicks();
        return $('#sel-said').textContent;
      },
      // The footer with picks hidden (L15: Select all over the words, its line gone), a long Save to
      // and the list's source shown, as run_page_test.ps1 sees it in a window 744 px wide (a media
      // query the page can't narrow itself): whether Download stays inside the footer and its count
      // and the hidden picks' words show, whole (the list's source gives way first).
      narrowFooter() {
        setup('L15');
        state.destinations = { Main: 'C:\\Users\\someone\\AppData\\Local\\Temp\\scratch\\a-long-folder\\downloads\\save-here' };
        doChange(actsOf(caseOf('L15'))[0]);
        pickAll();
        ops.result = null;
        renderOps();
        renderRows();
        state.resultNote = '0 folders, 8 files';
        renderSummary();
        $('#browse-status').textContent = 'listed from the server 2 min ago';
        fitFooterCuts(); // as the footer's observer does before the window shows it
        const f = rect($('footer.action'));
        const dl = rect($('#download'));
        const words = $('#sel-hidden');
        const got = [dl.right <= f.right + 0.5, document.documentElement.scrollWidth <= innerWidth, $('#download').textContent, $('#sel-hidden').textContent,
          words.getClientRects().length > 0 && words.scrollWidth <= words.clientWidth];
        $('#query').value = '';
        state.resultNote = '';
        setup('M7');
        renderBrowseBar();
        return JSON.stringify(got);
      },
      // The footer's texts cut short with an ellipsis (what Cut or Copy holds, #summary's note, the rows'
      // or results' source, " · 2 more hidden", the Undo line's words), which run_page_test.ps1 sees at 1264 px down to 744
      // px, light and dark: a state set (`name` as below, in a folder or search results, with a
      // long list's note), then how each text shows: whole, cut (40 px or more, with its ellipsis),
      // away (not shown) or "N px": cut to a fragment (the chunk 3 lander's lone "l…" of "listed from
      // the server 2 min ago" at 744 px with 5 ticked).
      footerSet(name, kind = 'folder', long = false) {
        clearClip();
        setup(kind === 'results' ? 'M29' : 'M1');
        if (kind === 'results') {
          state.lists = [{ remote: 'Main', age: 300 }]; // "from the file list, 5 min old" and Refresh
        } else {
          Object.assign(b, { source: 'live', age: 120 }); // "listed from the server 2 min ago"
          state.lists = [];
        }
        const ticks = (n) => Array.from({ length: n }, (_, i) => i + 2);
        // i.mkv and j.png (rows 8 and 9) hidden by a size filter.
        const hide = () => {
          state.filters = { kinds: new Set(), min: null, max: 7500, minText: '', maxText: '7.5 KB' };
          refilter();
        };
        // 1,300 rows of about 7 MiB.
        const big = () => {
          const rows = (kind === 'results' ? state.results : b.items).slice();
          for (let i = rows.length; i < 1300; i++) rows.push({ ...rows[3], name: `k${i}.bin`, path: `${rows[3].path}.k${i}`, size: 7340032 + i, ord: i });
          if (kind === 'results') {
            state.searchId += 1;
            onSearchResult({ type: 'searchResult', id: state.searchId, hits: rows, lists: [], elapsedMs: 5 });
            state.lists = [{ remote: 'Main', age: 300 }];
          } else {
            b.items = rows;
            showFolder();
          }
        };
        switch (name) {
          case 'none': setPicks([]); break;
          case 'one': setPicks([4]); break;
          case 'five': setPicks(ticks(5), true); break;
          case 'five-hidden': setPicks([...ticks(5), 8, 9], true); hide(); break;
          case 'undo-clear': setPicks(ticks(5), true); $('#sel-clear').click(); break; // "5 unselected · Undo"
          case 'undo-all': setPicks(ticks(5), true); pickAll(); break; // "All 10 selected · Undo"
          case 'undo-all-hidden': setPicks([...ticks(5), 8, 9], true); hide(); pickAll(); break;
          case 'big': big(); setPicks(ticks(1232), true); break;
          case 'big-undo': big(); setPicks(ticks(1232), true); pickAll(); break;
          case 'clip': holdRows('copy', (kind === 'results' ? state.results : b.items).slice(2, 4)); setPicks(ticks(5), true); break; // "2 items ready to paste · Esc clears"
          default: throw new Error(`no footer state ${name}`);
        }
        renderRows();
        if (long) state.resultNote = kind === 'results' ? '13377 results in 12.4 s' : '1204 folders, 13377 files';
        renderSummary();
        renderBrowseBar();
        renderListStatus();
        return true;
      },
      footerSee() {
        const footer = rect($('footer.action'));
        const shown = (el) => el.getClientRects().length > 0;
        const look = (el) => {
          if (!el.textContent || !shown(el)) return 'away';
          // The width on screen: the summary's grid clips its items too.
          const r = rect(el);
          let [left, right] = [r.left, r.right];
          for (let p = el.parentElement; p !== document.body; p = p.parentElement) {
            if (getComputedStyle(p).overflowX === 'visible') continue;
            left = Math.max(left, rect(p).left);
            right = Math.min(right, rect(p).right);
          }
          const w = Math.max(0, right - left);
          if (el.scrollWidth <= el.clientWidth && w + 0.5 >= r.width) return 'whole';
          if (w < 0.5) return 'away'; // cut to nothing: nothing of it on screen
          return w >= 40 ? 'cut' : `${Math.round(w * 10) / 10} px`;
        };
        const texts = Object.fromEntries(['clip', 'summary-note', 'browse-status', 'list-status', 'sel-hidden', 'ops-text'].map((id) => [id, look($(`#${id}`))]));
        return { ...texts, refresh: shown($('#refresh-lists')), dot: shown($('#ops-sep')), undo: shown($('#ops-act')), label: shown($('.dest .label')),
          field: Math.round(rect($('#dest')).width), tag: shown($('#dest-once')) && $('#dest-once').scrollWidth <= Math.ceil(rect($('#dest-once')).width),
          inside: rect($('#download')).right <= footer.right + 0.5,
          stepped: [...document.querySelectorAll('footer.action .cut-away')].map((el) => el.id) };
      },
      // Every state, each read once the footer has worked out its cut texts (a task later): the texts
      // cut to a fragment, as "results five long: list-status 26.1 px".
      async footerScan() {
        const frags = [];
        for (const kind of ['folder', 'results']) {
          for (const long of [false, true]) {
            for (const name of ['none', 'one', 'five', 'five-hidden', 'undo-clear', 'undo-all', 'undo-all-hidden', 'big', 'big-undo', 'clip']) {
              selTest.footerSet(name, kind, long);
              await tick();
              for (const [id, how] of Object.entries(selTest.footerSee())) {
                if (typeof how === 'string' && how.endsWith(' px')) frags.push(`${kind} ${name}${long ? ' long' : ''}: ${id} ${how}`);
              }
            }
          }
        }
        return JSON.stringify(frags);
      },
      // The footer's room in every state footerScan sets, at the window's width (run_page_test.ps1:
      // 1300 down to 700 px, light and dark; the footer fragment fix's run saw Download pushed out at
      // 901 px in search results with picks hidden, and the Undo line's words cut between 901 and 1000
      // px, where the 900 px give-way steps were off): `bad`, what must stay whole and doesn't, as
      // "results five-hidden: Download 27 px out" (Download with its count, Choose… inside the footer's
      // content box; the count's tag whole and uncovered, Clear whole after it; the give-way steps
      // (`tight`, app.js fitFooterCuts) taken where everything fitted without them, which moves what
      // had no need to; " · 2 more hidden" cut to a fragment or nothing while the steps are off);
      // `cut`, the states whose Undo line's words aren't whole; `steps`, the states that took the steps;
      // `over`, the states whose activity's bar is drawn over the Undo line (an activity running,
      // "+busy": the review of the mid-width fix saw it at 901 to about 1015 px).
      async footerFit() {
        const footer = $('footer.action');
        const shown = (el) => el.getClientRects().length > 0;
        const out = (el) => {
          const f = rect(footer);
          return Math.round((rect(el).right - f.right + parseFloat(getComputedStyle(footer).paddingRight)) * 10) / 10;
        };
        const words = $('#ops-text');
        const wordsCut = () => $('#ops').classList.contains('picks') && !(shown(words) && words.scrollWidth <= words.clientWidth);
        const act = $('#activity');
        const actSqueezed = () => shown(act) && act.scrollWidth > act.clientWidth;
        const hid = $('#sel-hidden');
        const hidFrag = () => footer.classList.contains('hiding') && !!hid.textContent &&
          !(shown(hid) && (hid.scrollWidth <= hid.clientWidth || rect(hid).width >= 40));
        const quiet = () => {
          activities.clear();
          drawActivity();
        };
        const [bad, cut, steps, over] = [[], [], [], []];
        for (const kind of ['folder', 'results']) {
          for (const long of [false, true]) {
            for (const st of ['none', 'one', 'five', 'five-hidden', 'undo-clear', 'undo-all', 'undo-all-hidden', 'big', 'big-undo', 'clip',
              'undo-all+busy', 'undo-all-hidden+busy', 'big-undo+busy']) {
              const busy = st.endsWith('+busy');
              const name = st.replace('+busy', '');
              quiet();
              selTest.footerSet(name, kind, long);
              if (busy) {
                // Shown at once (not after SHOW_AFTER), its bar and its words as while listing a folder.
                onActivity({ id: 'fit', text: 'Listing /srv/media/television/Some Long Show Name (2019)', estimate: 60000 });
                activities.get('fit').start -= SHOW_AFTER + 50;
                drawActivity();
              }
              await tick();
              const at = `${kind} ${st}${long ? ' long' : ''}`;
              for (const [what, el] of [['Download', $('#download')], ['Choose', $('#choose-dest')]]) {
                const o = out(el);
                if (o > 0.5) bad.push(`${at}: ${what} ${o} px out`);
              }
              const tag = $('#sel-count');
              const t = rect(tag);
              const s = rect($('#summary'));
              if (tag.textContent && !(shown(tag) && tag.scrollWidth <= Math.ceil(t.width) && t.left >= s.left - 0.5 && t.right <= s.right + 0.5)) {
                bad.push(`${at}: the tag cut`);
              }
              const clear = $('#sel-clear-box');
              const c = rect(clear);
              if (!clear.hidden && !(shown(clear) && c.left >= t.right - 0.5 && clear.scrollWidth <= Math.ceil(c.width))) bad.push(`${at}: Clear cut or covered`);
              if (wordsCut()) cut.push(at);
              if (busy && $('#ops').classList.contains('picks') && rect(act.querySelector('.act-bar')).right > rect($('#ops')).left + 0.5) over.push(at);
              if (footer.classList.contains('tight')) {
                steps.push(at);
                // Without the steps (and the texts stepped aside after them): all of it fitted?
                const away = [...footer.querySelectorAll('.cut-away')];
                footer.classList.remove('tight');
                for (const el of away) el.classList.remove('cut-away');
                if (out($('#download')) <= 0.5 && !wordsCut() && !actSqueezed() && !hidFrag()) bad.push(`${at}: the steps taken where everything fitted`);
                footer.classList.add('tight');
                for (const el of away) el.classList.add('cut-away');
              } else if (hidFrag()) {
                bad.push(`${at}: " · 2 more hidden" cut to a fragment or nothing`);
              }
            }
          }
        }
        quiet();
        await tick();
        return JSON.stringify({ bad, cut, steps, over });
      },
      // "This time" in Save to's field, with its tag (SAVETO.md 3.6), or not.
      footerOnce(on = true) {
        destField.once = on ? { folder: 'D:\\This time', at: destPlace() } : null;
        renderDest();
        return true;
      },
      // One state's look, read after two frames (the footer's ResizeObserver has had a window resize).
      async footerLook(name, kind, long = false) {
        if (name) selTest.footerSet(name, kind, long);
        await frame();
        await frame();
        return JSON.stringify(selTest.footerSee());
      },
      footerEnd() {
        clearClip();
        $('#query').value = '';
        state.resultNote = '';
        state.lists = [];
        setup('M7');
        renderBrowseBar();
        renderListStatus();
        return true;
      },
      // An empty folder on screen (its words describe the grid).
      empty() {
        setup('M7');
        b.items = [];
        showFolder();
        return $('#empty').textContent;
      },
      verdict(id, how) {
        const c = caseOf(id);
        const { got, want } = result(c);
        const ok = JSON.stringify(got) === JSON.stringify(want);
        return `${ok ? 'PASS' : 'FAIL'} ${nameOf(c, how)}${ok ? '' : `: got ${JSON.stringify(got)}, want ${JSON.stringify(want)}`}`;
      },
      // A box's outline as drawn now (row i, or -1 for Select all's): the hover look.
      outline(i) {
        const s = getComputedStyle(i < 0 ? $('#select-all') : row(i).querySelector('.tick input'));
        return s.outlineStyle === 'none' ? 'none' : `${s.outlineStyle} ${s.outlineWidth}`;
      },
      // Every row box's outline as drawn now (3.7: none on any box while ticking, wherever the
      // pointer is): [ticking, the rows under the pointer, the strips under it, whether any box is
      // drawn, the boxes with an outline drawn ("row: style width")]. A box has none when its
      // outline-style is none (Chromium keeps the width at medium, 3px, then: nothing is drawn) or
      // its width is 0.
      rings() {
        const rows = [...document.querySelectorAll('#rows .row')];
        const boxes = rows.filter((r) => r.querySelector('.tick input'));
        const under = (sel) => rows.filter((r) => { const el = sel ? r.querySelector(sel) : r; return !!el && el.matches(':hover'); })
          .map((r) => Number(r.dataset.i));
        return [L.classList.contains('ticking'), under(''), under('.tick'), boxes.length > 0, boxes.flatMap((r) => {
          const s = getComputedStyle(r.querySelector('.tick input'));
          return s.outlineStyle === 'none' || parseFloat(s.outlineWidth) === 0 ? [] : [`${r.dataset.i}: ${s.outlineStyle} ${s.outlineWidth}`];
        })];
      },
      cursor: () => state.cursor,
      // The keyboard's place with real input: a sequence (MARKS) set up, each step worked out and
      // read after it is sent, then its PASS/FAIL line.
      marksSetup: (seq) => marksSetup(seq),
      marksStep: (seq, k) => marksStep(seq, k),
      marksRead: (seq, k) => marksRead(seq, k),
      marksVerdict(seq, how) {
        const { got, want } = marksResult(seq);
        const ok = JSON.stringify(got) === JSON.stringify(want);
        return `${ok ? 'PASS' : 'FAIL'} ${marksName(seq, how)}${ok ? '' : `: got ${JSON.stringify(got)}, want ${JSON.stringify(want)}`}`;
      },
    };

    check('selection: the case table is loaded, with the rows the chunks build (1c: the L rows of the list\'s changes, M43, M45)',
      [SEL.rows.length, SEL.cases.length > 30, SEL.cases.filter((c) => /^L\d+$/.test(c.id)).length, ['M43', 'M45'].every((id) => caseOf(id))],
      [10, true, 18, true]);
    for (const c of SEL.cases) {
      for (const kind of c.lists || (c.list === 'folder' ? ['folder', 'results'] : [c.list])) {
        let got;
        let want;
        try {
          const steps = setup(c.id, kind);
          for (let k = 0; k < steps; ++k) runStep(c, k);
          ({ got, want } = result(c));
        } catch (e) {
          got = String(e);
          want = 'no error';
        }
        check(nameOf(c, kind === c.list ? '' : 'in search results'), got, want);
      }
    }
    // The keyboard's place, with synthetic events (a real Tab or a press into the search box moves
    // the focus: moved here by hand).
    const recentHad = state.recent;
    for (const seq of Object.keys(MARKS)) {
      let got;
      let want;
      try {
        const steps = marksSetup(seq);
        for (let k = 0; k < steps; ++k) {
          const s = marksStep(seq, k);
          if (s.vk) sendKey(s); else press(s);
          if (s.to || s.focus) $(s.to || s.focus).focus();
          marksRead(seq, k);
        }
        ({ got, want } = marksResult(seq));
      } catch (e) {
        got = String(e);
        want = 'no error';
      }
      check(marksName(seq, ''), got, want);
    }
    state.recent = recentHad;

    // The strip: the row's left 44 x 32 px, from its edge to the name's icon; the box 16 px in it,
    // where the 22 px column had it; the header's the same. A point 1 px inside each edge is on it;
    // the name's first pixel and the row under it are not.
    setup('M1');
    const r2 = rect(row(2));
    const strip2 = rect(row(2).querySelector('.tick'));
    const box2 = rect(row(2).querySelector('.tick input'));
    const head = rect($('.results-head'));
    const headStrip = rect($('#select-all-strip'));
    const rel = (r, o) => [r.left - o.left, r.top - o.top, r.width, r.height].map((v) => Math.round(v));
    const [bx, by] = mid(box2);
    const on = (x, y) => !!document.elementFromPoint(x, y).closest('#rows .row[data-i="2"] .tick');
    check('selection: the tick strip is a row\'s left 44 x 32 px, to the name\'s icon; its box 16 px where the column had it; Select all\'s strip the same in the header',
      [rel(strip2, r2), rel(box2, r2), Math.round(rect(row(2).querySelector('.name')).left - r2.left), rel(headStrip, head), rel(rect($('#select-all')), head)],
      [[0, 0, 44, 32], [15, 8, 16, 16], 44, [0, 0, 44, 32], [15, 8, 16, 16]]);
    check('selection: ... 1 px inside each of its edges is on it; the name\'s first pixel and the row below are not',
      [on(r2.left + 1, by), on(strip2.right - 1, by), on(bx, r2.top + 1), on(bx, r2.bottom - 1), on(r2.left + 44, by), on(bx, r2.bottom)],
      [true, true, true, true, false, false]);

    // The ticking state's cue: the count an accent tag with its title; no box gets an outline (the
    // user's choice, 2026-12-10: no cue on the boxes). Picks made by clicks (Explorer's state) show
    // no tag either. (The pointer's part, a ring or none, is the real-input pass's.)
    const accentHover = (() => {
      const probe = document.createElement('span');
      probe.style.color = 'var(--accent-hover)';
      document.body.append(probe);
      const c = getComputedStyle(probe).color;
      probe.remove();
      return c;
    })();
    const tagLook = () => {
      const s = getComputedStyle($('#sel-count'));
      return [s.borderTopStyle, s.color === accentHover, $('#sel-count').title];
    };
    const boxLooks = () => { const [ticking, , , drawn, outlined] = selTest.rings(); return [ticking, drawn, outlined]; };
    setup('M1');
    const tickingLook = [boxLooks(), selTest.outline(-1), tagLook()];
    setup('M11');
    const explorerLook = [boxLooks(), tagLook()];
    check('selection: while ticking no row\'s box has an outline and the count is an accent tag with its title; picks made by clicks show no tag',
      [tickingLook, explorerLook],
      [[[true, true, []], 'none', ['solid', true, 'Selecting: a click on a row adds or removes it. Esc unselects all.']], [[false, true, []], ['none', false, '']]]);
    // In a narrow window the list's note gives way and the tag stays whole (it was cut to
    // "3 selecte..." at 760 DIP): the note is cut short, the tag ends inside the summary.
    setup('M1');
    const noteWas = state.resultNote;
    state.resultNote = '3 folders, 33 files, listed from the server';
    renderSummary();
    $('#summary').style.width = '160px';
    const tagBox = rect($('#sel-count'));
    const noteEl = $('#summary-note');
    const narrow = [tagBox.right <= rect($('#summary')).right + 0.5, $('#sel-count').scrollWidth <= Math.ceil(tagBox.width),
      noteEl.scrollWidth > noteEl.clientWidth, noteEl.textContent.endsWith(' · ')];
    $('#summary').style.width = '';
    state.resultNote = noteWas;
    renderSummary();
    check('selection: in a narrow footer the list\'s note is cut short and the count\'s tag stays whole', narrow, [true, true, true, true]);
    // Select all's strip: its tooltip says what a press does.
    setup('M32');
    const titles = [$('#select-all-strip').title];
    press(presses(caseOf('M32'))[0]);
    titles.push($('#select-all-strip').title, $('#select-all').title);
    check('selection: Select all\'s tooltip is on its strip: "Select all (Ctrl+A)", "Unselect all (Esc)" once all are ticked', titles,
      ['Select all (Ctrl+A)', 'Unselect all (Esc)', '']);
    // A press right on Select all's box (which takes no pointer) is the strip's, once: all, then none.
    const onHeadBox = () => {
      const [x, y] = mid(rect($('#select-all')));
      press({ x, y, button: 'left', mods: [], count: 1 });
      return [pickIndexes().length, state.picks.ticking, $('#select-all').checked];
    };
    setup('M32');
    const headBox = [onHeadBox(), onHeadBox()];
    // A server row (All servers' top) has nothing to tick: a press on its strip picks it as a click.
    setup('M38');
    press(presses({ act: { row: 2, at: 'box' } })[0]);
    const serverStrip = [pickIndexes(), state.picks.ticking];
    check('selection: a press on Select all\'s box ticks all, the next unticks all (never twice at once); a server row\'s strip picks the server alone, no ticking',
      [headBox, serverStrip], [[[10, true, true], [0, false, false]], [[2], false]]);
    // Picks by key: a sort, a search's update and a rename in the results keep the same rows ticked
    // (and the ticking state); a new list starts in Explorer's state with nothing picked.
    setup('M1', 'results');
    const names = () => pickIndexes().map((i) => state.hits[i].name);
    clickSort('size');
    const sorted = [names(), state.picks.ticking];
    clickSort('size');
    clickSort('size');
    onSearchResult({ type: 'searchResult', id: state.searchId, update: true, hits: listOf('results').reverse(), lists: [], elapsedMs: 5 });
    const updated = [names(), state.picks.ticking];
    afterChange('Main', [], [[`${dir}/sub/d.bin`, `${dir}/sub/d2.bin`]]);
    const renamed = [names(), state.picks.ticking];
    setup('M1');
    browseTo('Main', `${dir}/alpha`, false);
    onBrowseResult({ type: 'browseResult', id: b.id, remote: 'Main', path: `${dir}/alpha`, top: false, crumbs: [],
      items: [{ name: 'x.bin', path: `${dir}/alpha/x.bin`, size: 1 }, { name: 'y.bin', path: `${dir}/alpha/y.bin`, size: 1 }] });
    const opened = [pickIndexes(), state.picks.keys.size, state.picks.ticking, state.picks.dropped];
    state.sort = { key: '', dir: 'asc', then: null };
    check('selection: the picks are kept by row key: a sort, a search\'s update and a rename in the results keep the same rows ticked and the ticking state; a folder opened starts over in Explorer\'s state with nothing picked',
      [sorted, updated, renamed, opened],
      [[['f.bin', 'd.bin', 'beta'], true], [['f.bin', 'd.bin', 'beta'], true], [['f.bin', 'd2.bin', 'beta'], true], [[], 0, false, null]]);

    // The 8 px under the last row: a press there is the last row's, with the same x rules (on the
    // strip a tick; elsewhere a click, which ticks while ticking); 9 px under, the blank part; none
    // when the blank part is 8 px or less.
    const under = (id, dy, atBox) => {
      setup(id);
      const n = state.hits.length;
      const last = rect(row(n - 1));
      const x = atBox ? mid(rect(row(n - 1).querySelector('.tick input')))[0] : last.left + 120;
      press({ x, y: last.bottom + dy, button: 'left', mods: [], count: 1 });
      return [pickIndexes(), state.picks.ticking];
    };
    const underSeven = under('M27', 7, true);
    const underNine = under('M27', 9, true);
    const underName = under('M8', 4, false);
    const underNameTicking = under('M27', 4, false);
    const underBoxExplorer = under('M8', 4, true);
    setup('M27');
    L.style.flex = 'none';
    L.style.height = `${state.hits.length * ROW + 6 + L.offsetHeight - L.clientHeight}px`;
    const lastRow = rect(row(state.hits.length - 1));
    press({ x: lastRow.left + 120, y: lastRow.bottom + 3, button: 'left', mods: [], count: 1 });
    const shortBlank = [L.clientHeight - state.hits.length * ROW, pickIndexes(), state.picks.ticking];
    L.style.flex = '';
    L.style.height = '';
    check('selection: 7 px under the last row is its strip (a tick), 9 px the blank part; at the name it is a click on the row: Explorer\'s (the row alone) or, while ticking, a tick; a blank part of 8 px or less is all blank',
      [underSeven, underNine, underName, underNameTicking, underBoxExplorer, shortBlank],
      [[[1, 3, 9], true], [[], false], [[9], false], [[1, 3, 9], true], [[4, 9], true], [6, [], false]]);

    // Chunk 1b beside the table's rows: Clear's words and place, the Undo line's words and time (over
    // a server change's progress too), Undo after a refresh and after another folder opened, a second
    // Ctrl+Z, the Folder link's look while ticking, the right-click target's menu, where Esc goes,
    // Clear and Undo pressed by keys.
    const run = (id, kind) => {
      const c = caseOf(id);
      const steps = setup(id, kind);
      for (let k = 0; k < steps; ++k) runStep(c, k);
    };
    const keyIn = (k, mods = []) => sendKey(keyStepOf({ key: k, mods }));
    const clearNow = () => [$('#sel-clear-box').hidden, $('#sel-clear').title];
    setup('M7');
    const clearFresh = clearNow()[0];
    setup('M8');
    const clearOne = clearNow();
    setup('M11');
    const clearTwo = clearNow();
    setup('M6');
    const clearTick = clearNow();
    check('selection: the footer\'s Clear shows while anything is selected, titled "Unselect" for one row picked by a click (Esc leaves it), "Unselect all (Esc)" for two or more or while ticking; none on a fresh list',
      [clearFresh, clearOne, clearTwo, clearTick], [true, [false, 'Unselect'], [false, 'Unselect all (Esc)'], [false, 'Unselect all (Esc)']]);

    // A new list nothing was picked or moved in yet (the user's choice, 2026-12-10: nothing picked until
    // a click or a key): type-ahead's first letter may match its first row, as the first ↓ lands there;
    // after a blank click it looks past the cursor row, as before. A sort puts the cursor on the new
    // first row and the list at its top (no row of its own to follow); a picked row keeps the cursor
    // and is scrolled to, as before.
    {
      setup('M7');
      b.items = ['ab.txt', 'ac.txt', 'b.txt'].map((name, i) => ({ name, path: `${dir}/${name}`, size: i + 1, remote: 'Main', ord: i }));
      showFolder();
      L.focus();
      keyIn('a');
      endTypeAhead();
      const typedNew = [pickIndexes(), state.cursor];
      press(pressOf({ at: 'blank+40' }));
      keyIn('a');
      endTypeAhead();
      const typedBlank = [pickIndexes(), state.cursor];
      setup('G4'); // 60 rows, nothing picked: by size the folders alpha and beta go last
      clickSort('size');
      const sortedNew = [state.cursor, state.hits[0].name, L.scrollTop, pickIndexes(), L.getAttribute('aria-activedescendant')];
      setup('G4');
      setPicks([0]); // alpha picked
      renderRows();
      clickSort('size');
      const sortedPicked = [state.cursor, state.hits[state.cursor].name, L.scrollTop > 0];
      state.sort = { key: '', dir: 'asc', then: null };
      check('selection: a new list (nothing picked yet): type-ahead\'s first letter matches its first row, as the first ↓ lands there; after a blank click the row after the cursor, as before; a sort puts the cursor on the new first row and the list at its top, a picked row keeps the cursor and is scrolled to, as before',
        [typedNew, typedBlank, sortedNew, sortedPicked], [[[0], 0], [[1], 1], [0, 'j.png', 0, [], 'res-r0'], [58, 'alpha', true]]);
    }
    setup('M1');
    state.resultNote = '3 folders, 33 files, listed from the server';
    renderSummary();
    $('#summary').style.width = '160px';
    const clearBox = rect($('#sel-clear'));
    const clearWhole = [$('#sel-clear').scrollWidth <= Math.ceil(clearBox.width), clearBox.left >= rect($('#summary')).right - 0.5,
      $('#sel-clear-box').textContent];
    $('#summary').style.width = '';
    state.resultNote = noteWas;
    renderSummary();
    check('selection: " · Clear" sits after the summary and stays whole when the summary is cut short', clearWhole, [true, true, '·Clear']);

    run('M35');
    const cleared = [lineNow(), $('#ops').title, ops.result && ops.result.until - ops.result.from];
    run('M34');
    const allLine = [lineNow(), $('#ops').title];
    check('selection: the Undo line: "3 unselected · Undo" (its title: Ctrl+Z brings them back) for 8 s; after Select all over picks made by hand "All 10 selected · Undo" (the 2 you had)',
      [cleared, allLine], [['3 unselected · Undo', '3 unselected\nCtrl+Z brings them back', 8000],
        ['All 10 selected · Undo', 'All 10 selected\nCtrl+Z brings back the 2 you had']]);
    setup('M35');
    ops.running = { token: 999, op: 'copy', text: 'Copying holiday to Main:/srv', progress: null };
    renderOps();
    runStep(caseOf('M35'), 0);
    const overProgress = [lineNow(), $('#ops').classList.contains('running')];
    keyIn('z', ['ctrl']);
    const progressBack = [names(), $('#ops-text').textContent, $('#ops-act').hidden];
    ops.running = null;
    renderOps();
    check('selection: the Undo line shows over a server change\'s progress; Ctrl+Z brings the picks back and the progress shows again',
      [overProgress, progressBack], [['3 unselected · Undo', true], [['beta', 'd.bin', 'f.bin'], 'Copying holiday to Main:/srv…', true]]);

    // Undo brings back the rows still in the list (by key): the folder listed again without d.bin.
    run('M35');
    b.items = listOf('folder').filter((h) => h.name !== 'd.bin');
    showFolder({ keep: true });
    keyIn('z', ['ctrl']);
    const refreshed = [names(), state.picks.ticking];
    // Another folder opened: the line goes and Ctrl+Z has nothing to bring back.
    run('M35');
    browseTo('Main', `${dir}/alpha`, false);
    onBrowseResult({ type: 'browseResult', id: b.id, remote: 'Main', path: `${dir}/alpha`, top: false, crumbs: [],
      items: [{ name: 'x.bin', path: `${dir}/alpha/x.bin`, size: 1 }, { name: 'y.bin', path: `${dir}/alpha/y.bin`, size: 1 }] });
    const lineGone = lineNow();
    L.focus();
    keyIn('z', ['ctrl']);
    check('selection: Undo brings back the rows still in the list (a refresh dropped one); another folder opened ends it: the line goes, Ctrl+Z brings nothing',
      [refreshed, [lineGone, pickIndexes(), state.picks.ticking, state.picks.dropped]], [[['beta', 'f.bin'], true], ['', [], false, null]]);
    // A second Ctrl+Z swaps back: Select all over two ticks, then Ctrl+Z, Ctrl+Z.
    run('M34');
    keyIn('z', ['ctrl']);
    const undoOnce = [pickedNow(), lineNow()];
    keyIn('z', ['ctrl']);
    check('selection: a second Ctrl+Z swaps back: Select all over two ticks, Ctrl+Z gives the two ("8 unselected · Undo"), Ctrl+Z again all ten',
      [undoOnce, [pickedNow(), lineNow(), state.picks.ticking]], [[[1, 3], '8 unselected · Undo'], [[0, 1, 2, 3, 4, 5, 6, 7, 8, 9], '', true]]);

    // The results' Folder link: no link look while ticking, its tooltip saying how to open it.
    const goLook = () => [getComputedStyle(row(5).querySelector('.go')).cursor, row(5).querySelector('.go').title];
    setup('M29');
    const goTicking = goLook();
    setup('M30');
    check('selection: while ticking the results\' Folder link has no link look and its tooltip says how to open the folder; otherwise a link',
      [goTicking, goLook()], [['default', 'Selecting: use Open folder location in the right-click menu'], ['pointer', `Open ${dir}/sub`]]);

    // The right-click target (M23): outlined, its own menu (one row's: Copy path, Properties
    // enabled); an entry chosen acts on it alone after the menu has closed, and the ticks stay.
    run('M23');
    const outlined = `${getComputedStyle(row(5)).outlineStyle} ${getComputedStyle(row(5)).outlineWidth}`;
    const entries = [...$('#menu').querySelectorAll('button')].map((x) => [x.querySelector('.text').textContent, x.disabled]);
    sent.length = 0;
    const downloadEntry = [...$('#menu').querySelectorAll('button')].find((x) => x.querySelector('.text').textContent === 'Download');
    if (downloadEntry) downloadEntry.click();
    const took = [sent.filter((m) => m.type === 'enqueue').flatMap((m) => m.groups.flatMap((g) => g.items.map((it) => it.name))), pickedNow(),
      state.picks.ticking, $('#menu').hidden, document.querySelectorAll('#rows .row.menu-target').length];
    check('selection: a right-click on an unticked row while ticking: the row outlined (1 px), its own menu (Copy path, Properties enabled), and Download there takes that row alone; the menu gone, the outline goes and the ticks stay',
      [outlined, entries.find(([l]) => l.startsWith('Copy path')), entries.find(([l]) => l === 'Properties'), took],
      ['solid 1px', ['Copy path', false], ['Properties', false], [['f.bin'], [1, 3], true, true, 0]]);
    // A right press whose menu never opens (released outside the window: no contextmenu) leaves no
    // menu row behind: no outline, and F2, Del and the menus take the ticks.
    setup('M23');
    {
      const [x, y] = pointOf({ row: 5, at: 'name' });
      document.elementFromPoint(x, y).dispatchEvent(new MouseEvent('mousedown',
        { bubbles: true, cancelable: true, view: window, button: 2, detail: 1, clientX: x, clientY: y }));
    }
    check('selection: a right press whose menu never opens leaves no menu row: no outline, the keys and menus take the ticks',
      [document.querySelectorAll('#rows .row.menu-target').length, menuRows().map((h) => h.name), pickedNow(), state.cursor], [0, ['beta', 'd.bin'], [1, 3], 5]);

    // An Esc that unselects does nothing more: the window's own Esc (which stops a search) never sees
    // it. With one row picked by a click it goes on there.
    const escReach = (id) => {
      setup(id);
      L.focus();
      let reached = false;
      const spy = (ev) => { if (ev.key === 'Escape') reached = true; };
      document.addEventListener('keydown', spy);
      keyIn('Escape');
      document.removeEventListener('keydown', spy);
      return [reached, pickIndexes()];
    };
    check('selection: an Esc that unselects goes no further than the list; with one row picked by a click Esc goes on to the window',
      [escReach('M19'), escReach('M8')], [[false, []], [true, [4]]]);

    // Clear and Undo pressed by keys (Tab to them, Enter or Space): the focus goes back to the list.
    setup('M35');
    $('#sel-clear').focus();
    $('#sel-clear').click();
    const clearFocus = document.activeElement === L;
    $('#ops-act').focus();
    $('#ops-act').click();
    check('selection: Clear and Undo pressed by keys hand the focus to the list as they go', [clearFocus, document.activeElement === L, pickedNow()],
      [true, true, [1, 3, 5]]);

    // A press on Undo hands the focus to the list also when it was on a button (Choose…; Download
    // is greyed with nothing selected): the arrows and Ctrl+Z go on there. A field being typed in
    // keeps it (its own Ctrl+Z).
    run('M35');
    $('#choose-dest').focus();
    const onButton = document.activeElement === $('#choose-dest');
    press(pressOf({ at: 'undo' }));
    const undoFromButton = [onButton, document.activeElement === L, pickedNow()];
    run('M35');
    $('#query').focus();
    press(pressOf({ at: 'undo' }));
    const undoFromField = [document.activeElement === $('#query'), pickedNow()];
    L.focus();
    check('selection: a press on Undo puts the focus in the list when it was on a button, not when a field was being typed in',
      [undoFromButton, undoFromField], [[true, true, [1, 3, 5]], [true, [1, 3, 5]]]);

    // A double-click on Clear or Undo is one press: its second click (detail 2) lands on what shows
    // in their place and must not press it (Undo after Clear, the swapped-back Undo, Clear again).
    const clickDetail = (el, detail) => el.dispatchEvent(new MouseEvent('click', { bubbles: true, cancelable: true, view: window, detail }));
    run('M35');
    clickDetail($('#ops-act'), 2);
    const clearThenUndo2 = [pickedNow(), lineNow()];
    run('M34');
    clickDetail($('#ops-act'), 1);
    clickDetail($('#ops-act'), 2);
    const undoTwice = [pickedNow(), lineNow()];
    setup('M35');
    clickDetail($('#sel-clear'), 2);
    check('selection: the second click of a double-click presses neither Undo nor Clear (Undo after Clear, the swapped-back Undo, Clear)',
      [clearThenUndo2, undoTwice, pickedNow()], [[[], '3 unselected · Undo'], [[1, 3], '8 unselected · Undo'], [1, 3, 5]]);

    // Select all's strip says "(Esc)" only where Esc unselects: a one-row list with its row picked
    // by a click is "Unselect all".
    setup('M8');
    b.items = listOf('folder').slice(0, 1);
    showFolder({ keep: true });
    setPicks([0]);
    renderRows();
    const oneRowTitle = [$('#select-all').checked, $('#select-all-strip').title];
    setPicks([0], true);
    renderRows();
    check('selection: Select all\'s tooltip says Esc only where Esc unselects: one row picked by a click "Unselect all", ticked "Unselect all (Esc)"',
      [oneRowTitle, $('#select-all-strip').title], [[true, 'Unselect all'], 'Unselect all (Esc)']);

    // A row renamed in the results while its pick is in the last drop: Undo brings it back under its
    // new name with the others.
    run('K14', 'results');
    afterChange('Main', [], [[`${dir}/sub/d.bin`, `${dir}/sub/d2.bin`]]);
    L.focus();
    keyIn('z', ['ctrl']);
    check('selection: a renamed row in the last drop comes back with Undo under its new name', [names().sort(), state.picks.ticking],
      [['beta', 'd2.bin', 'f.bin'], true]);

    // The footer in a narrow window with the tag, " · Clear" and the Undo line all showing (the live
    // check at 744 px cut the Undo line to "3." and hid the tag's end under Clear): the list's note
    // and the rows' source give way first, the tag stays whole and uncovered, the Undo line keeps its
    // words, and Download stays inside.
    const footer = $('footer.action');
    const footerAt = (w) => {
      run('M34b');
      state.resultNote = '3 folders, 31 files, listed from the server';
      renderSummary();
      $('#browse-status').textContent = 'listed from the server 5 minutes ago';
      footer.style.width = `${w}px`;
      fitFooterCuts(); // as the footer's observers do before the window shows it
      const tagBox = rect($('#sel-count'));
      const text = $('#ops-text');
      const got = [tagBox.right <= rect($('#summary')).right + 0.5, $('#sel-count').scrollWidth <= Math.ceil(tagBox.width),
        rect($('#sel-clear')).left >= tagBox.right, text.getClientRects().length > 0 && text.scrollWidth <= text.clientWidth, rect($('#download')).right <= rect(footer).right + 0.5,
        lineNow()];
      footer.style.width = '';
      state.resultNote = noteWas;
      renderBrowseBar();
      renderSummary();
      return got;
    };
    // (Save to gives way while the line shows below 900 px, a media query, which the live check covers
    // at 760 DIP, and in a footer short of room at any width, checked below; here the narrower footer
    // is checked for the tag.)
    const narrowFooter = footerAt(840);
    check('selection: in a narrow footer the tag stays whole and uncovered by Clear, the Undo line keeps its words (the note and the source give way first), Download stays inside',
      [footerAt(960), [...narrowFooter.slice(0, 3), narrowFooter[4], $('footer.action').classList.contains('saying')]],
      [[true, true, true, true, true, '8 unselected · Undo'], [true, true, true, true, true]]);
    // The Undo line's words with no room left (app.js fitFooterCuts): never cut to a fragment under
    // 40 px; they step aside whole with their dot, its Undo staying. At each footer width from 960 down
    // to 600 px (the footer's ResizeObserver does it a frame later; the real-input pass checks that).
    {
      run('M34b');
      state.resultNote = '3 folders, 31 files';
      renderSummary();
      const shown = (el) => el.getClientRects().length > 0;
      const looks = new Set();
      const wrong = [];
      for (let w = 960; w >= 600; w -= 4) {
        footer.style.width = `${w}px`;
        fitFooterCuts();
        const t = $('#ops-text');
        const look = !shown(t) ? 'away' : t.scrollWidth <= t.clientWidth ? 'whole' : rect(t).width >= 40 ? 'cut' : 'fragment';
        looks.add(look);
        if (look === 'fragment' || shown($('#ops-sep')) === (look === 'away') || !shown($('#ops-act'))) wrong.push(`${w} px: ${look}`);
      }
      footer.style.width = '';
      fitFooterCuts();
      const lineBack = [lineNow(), shown($('#ops-text')), shown($('#ops-sep'))];
      state.resultNote = noteWas;
      renderBrowseBar();
      renderSummary();
      check('selection: in a narrowing footer the Undo line\'s words are whole, cut at 40 px or more, or gone with their dot, Undo staying; back whole in a wide one',
        [[...looks], wrong, lineBack], [['whole', 'cut', 'away'], [], ['8 unselected · Undo', true, true]]);
    }
    // The give-way steps go by the footer's room, not only by the window's width (app.js
    // fitFooterCuts): a footer 840 px wide in a wider window, the Undo line showing, takes them (Save
    // to's label steps aside, its field narrows) so the line keeps its words, and gives them back once
    // wide again.
    {
      run('M34b');
      state.resultNote = '3 folders, 31 files';
      renderSummary();
      const look = () => {
        fitFooterCuts();
        const t = $('#ops-text');
        return [t.getClientRects().length > 0 && t.scrollWidth <= t.clientWidth, $('.dest .label').getClientRects().length > 0, Math.round(rect($('#dest')).width)];
      };
      const wide = look();
      footer.style.width = '840px';
      const narrow = look();
      // A path typed past the field's end, scrolled to it: a pass in the tight footer (which lays the
      // field out wide and narrow again) leaves it there.
      const dest = $('#dest');
      const destWas = dest.value;
      dest.value = 'D:\Media\Television\Some Long Show Name (2019)\Season 01\Extras\Behind the scenes';
      dest.scrollLeft = dest.scrollWidth;
      const scrolled = dest.scrollLeft;
      fitFooterCuts();
      const kept = [scrolled > 0, dest.scrollLeft, footer.classList.contains('tight')];
      dest.value = destWas;
      check('selection: a pass over a tight footer keeps a long path in Save to\'s field scrolled where it was',
        kept, [true, scrolled, true]);
      footer.style.width = '';
      const back = look();
      state.resultNote = noteWas;
      renderBrowseBar();
      renderSummary();
      check('selection: a footer 840 px wide in a wide window gives Save to\'s label and field\'s room to the Undo line, which keeps its words; wide again, Save to is back whole',
        [wide, narrow, back], [[true, true, 300], [true, false, 150], [true, true, 300]]);
    }
    // A count of a thousand or more reads as the Undo line's does ("All 1,300 selected"): the tag,
    // Download's count and the menu's Download.
    {
      const counts = () => [$('#sel-count').textContent.replace(/ \(.*/, ''), $('#download').textContent,
        resultMenu().map((i) => i.label).find((l) => /^Download \d/.test(l)), lineNow()];
      selTest.footerSet('big', 'folder');
      const ticked = counts();
      selTest.footerSet('big-undo', 'results');
      const all = counts();
      selTest.footerEnd();
      check('selection: the tag, Download and the menu\'s Download count 1,232 and 1,300 with a thousands separator, as the Undo line does',
        [ticked, all], [['1,232 selected', 'Download 1,232', 'Download 1,232', ''], ['1,300 selected', 'Download 1,300', 'Download 1,300', 'All 1,300 selected · Undo']]);
      // The list's note beside them, and the Downloads menus' counts.
      const notes = [];
      selTest.footerSet('big', 'results');
      notes.push(state.resultNote);
      selTest.footerSet('big', 'folder');
      notes.push(state.resultNote);
      selTest.footerEnd();
      const many = Array.from({ length: 1300 }, (_, i) => ({ status: 'queued', id: `sep${i}`, bytes: 1 }));
      const first = (items, word) => items.map((i) => i.label).find((l) => new RegExp(`^${word} [0-9]`).test(l || ''));
      const menu = downloadsMenu(many);
      const dl = [first(menu, 'Pause'), first(menu, 'Cancel'), first(downloadsMenu(many.map((q) => ({ ...q, status: 'failed' }))), 'Retry')];
      menu.find((m) => m.label && m.label === dl[1])?.act?.(); // started: it asks
      dl.push($('#modal-title').textContent, $('#modal-ok').textContent);
      closeModal(false);
      // A folder download's 1,300 files, all picked: their menu and Skip's question.
      const n = 1300;
      const st = { gen: 1, status: Array(n).fill(FS.queued), bytes: Array(n).fill(1), path: Array.from({ length: n }, (_, i) => `f${i}.bin`), prio: Array(n).fill(0) };
      const fq = { id: 'sepF', status: 'running', mode: 'folder', path: '/srv/sep', files: { total: n }, gen: 1 };
      const fmenu = filesMenu(fq, st, [...st.path.keys()]);
      const files = [first(fmenu, 'Pause'), first(fmenu, 'Skip')];
      fmenu.find((m) => m.label && m.label === files[1])?.act?.();
      files.push($('#modal-title').textContent, $('#modal-ok').textContent);
      closeModal(false);
      check('selection: the list\'s note and the Downloads menus and their questions count 1,300 with a thousands separator too',
        [notes, dl, files], [['1,300 results', '2 folders, 1,298 files'], ['Pause 1,300', 'Cancel 1,300', 'Retry 1,300', 'Cancel 1,300 downloads?', 'Cancel 1,300'],
          ['Pause 1,300', 'Skip 1,300', 'Skip 1,300 files?', 'Skip 1,300']]);
    }
    setPicks([]);
    ops.result = null;
    renderOps();

    // Chunk 1c beside the table's rows: the grid's ARIA (3.13), the live region's words, the footer's
    // "more hidden", Select all greyed at All servers' top, Back's scroll and its "all" flag, Esc out
    // of search results with the scroll.
    {
      // The grid: its role, name, the rows' count and selection, the cursor row named; the header
      // outside it; the rows' cells; the box hidden (aria-selected says it).
      run('M1');
      const cellRoles = [...row(2).children].map((x) => x.getAttribute('role'));
      check('selection: Browse\'s list is a grid (role, name "Files", multiselectable, its rows counted), #rows its rowgroup, #spacer presentation, the header outside it',
        [L.getAttribute('role'), L.getAttribute('aria-label'), L.getAttribute('aria-multiselectable'), L.getAttribute('aria-rowcount'),
          $('#rows').getAttribute('role'), $('#spacer').getAttribute('role'), !!L.querySelector('.results-head, #select-all')],
        ['grid', 'Files', 'true', '10', 'rowgroup', 'presentation', false]);
      check('selection: ... each row a row (its id, aria-rowindex from 1, aria-selected by the ticks), its five cells gridcells, the box aria-hidden; the cursor row named by aria-activedescendant',
        [row(2).id, row(2).getAttribute('role'), row(2).getAttribute('aria-rowindex'), row(7).getAttribute('aria-selected'), row(2).getAttribute('aria-selected'),
          cellRoles, row(2).querySelector('.tick input').getAttribute('aria-hidden'), L.getAttribute('aria-activedescendant'), state.cursor],
        ['res-r2', 'row', '3', 'true', 'false', ['gridcell', 'gridcell', 'gridcell', 'gridcell', 'gridcell'], 'true', 'res-r7', 7]);
      // A new list: nothing picked, its first row the active descendant and not "selected".
      setup('M7');
      const fresh = [pickIndexes(), row(0).getAttribute('aria-selected'), L.getAttribute('aria-activedescendant')];
      setup('M29');
      const inResults = L.getAttribute('aria-label');
      setup('M38');
      check('selection: a new list\'s first row (the cursor\'s, nothing picked) is the active descendant, not aria-selected; search results are named "Search results"; All servers\' top "Servers", one at a time (not multiselectable), its rows without a box',
        [fresh, inResults, L.getAttribute('aria-label'), L.getAttribute('aria-multiselectable'), row(1).querySelector('.tick').children.length, row(1).querySelector('input')],
        [[[], 'false', 'res-r0'], 'Search results', 'Servers', 'false', 0, null]);
      // An empty folder: its words describe the grid; with rows, nothing does.
      const emptyWords = selTest.empty();
      const describedEmpty = [L.getAttribute('aria-describedby'), emptyWords, L.getAttribute('aria-rowcount'), L.getAttribute('aria-activedescendant')];
      setup('M1');
      check('selection: an empty folder\'s words describe the grid (no rows, no cursor row named); a list with rows has no description',
        [describedEmpty, L.getAttribute('aria-describedby')], [['empty', 'This folder is empty.', '0', null], null]);
      // The cursor row is drawn where it is even when the list is scrolled far from it.
      Object.assign(b, { items: Array.from({ length: 300 }, (_, i) => ({ name: `r${String(i).padStart(3, '0')}.bin`, path: `${dir}/r${i}.bin`, size: i + 1, remote: 'Main', ord: i })) });
      showFolder();
      setPicks([5], true);
      state.cursor = 5;
      renderRows();
      L.scrollTop = 250 * ROW;
      scrollFrame();
      const away = document.getElementById('res-r5');
      const awayNow = [!!away, away && Math.round(rect(away).top - rect(L).top - L.clientTop + L.scrollTop), away && away.getAttribute('aria-selected'),
        L.getAttribute('aria-activedescendant'), document.querySelectorAll('#rows .row.away').length];
      // Shift+F10 then opens the row's menu on screen, the row scrolled into view.
      L.focus();
      keyIn('F10', ['shift']);
      const menuBox = rect($('#menu'));
      const menuShown = [!$('#menu').hidden, menuBox.top >= 0 && menuBox.bottom <= innerHeight, cursorShown()];
      closeMenu();
      check('selection: the cursor row scrolled far out of view is still drawn in its own place, so aria-activedescendant names a row that is there; Shift+F10 then opens its menu on screen, the row scrolled into view',
        [awayNow, menuShown], [[true, 5 * ROW, 'true', 'res-r5', 1], [true, true, true]]);
      L.scrollTop = 0;

      // The live region: 400 ms after a change, what the picks are; entering the ticking state says
      // how it works; a drop what went; an Undo the picks back; a filter the hidden ones; a new list
      // nothing.
      const region = $('#sel-said');
      const said = () => {
        sayPicks();
        return region.textContent;
      };
      setup('M10');
      region.textContent = '';
      runStep(caseOf('M10'), 0);
      const before = region.textContent;
      await new Promise((r) => setTimeout(r, SAY_PICKS_AFTER + 100));
      const tickSaid = region.textContent;
      run('M35');
      const clearSaid = said();
      keyIn('z', ['ctrl']);
      const undoSaid = said();
      run('L2');
      const hiddenSaid = said();
      run('M1');
      region.textContent = 'as it was';
      doChange({ change: 'go', path: `${dir}/alpha` });
      await new Promise((r) => setTimeout(r, SAY_PICKS_AFTER + 100));
      check('selection: the live region (a polite status, read only by screen readers) says after 400 ms: entering ticking and the count; a drop; an Undo; hidden picks; a new list nothing',
        [region.getAttribute('role'), region.getAttribute('aria-live'), region.classList.contains('sr-only'), before, tickSaid, clearSaid, undoSaid, hiddenSaid, region.textContent],
        ['status', 'polite', true, '', 'Selecting several: a click or Ctrl+Space adds or removes a row. Esc unselects all. 1 selected.',
          '3 unselected. Ctrl+Z brings them back.', 'Selecting several: a click or Ctrl+Space adds or removes a row. Esc unselects all. 3 selected.',
          '1 selected, 2 more hidden.', 'as it was']);
      // Only after changes: an arrow in Explorer's state (its row's aria-selected says it), the folder
      // listed again with nothing changed, a word typed that hides no pick, Back to a place with its
      // picks: the region is left as it was. Every pick hidden reads as the footer: "0 selected".
      const quiet = async (id, act) => {
        run(id);
        await new Promise((r) => setTimeout(r, SAY_PICKS_AFTER + 100));
        region.textContent = 'as it was';
        act();
        await new Promise((r) => setTimeout(r, SAY_PICKS_AFTER + 100));
        return region.textContent;
      };
      const quietArrow = await quiet('M8', () => { L.focus(); keyIn('ArrowDown'); keyIn('ArrowDown'); });
      const arrowPick = pickedNow();
      const quietRelist = await quiet('M1', () => doChange({ change: 'relist' }));
      const quietWord = await quiet('M1', () => doChange({ change: 'words', text: 'b' })); // beta and the .bin files: every pick shown
      const wordPicks = [pickedNow().length, pickedRows().hidden];
      $('#query').value = '';
      const quietBack = await quiet('M1', () => { doChange({ change: 'go', path: `${dir}/alpha` }); navGo(-1); answer(); });
      const backPicks = pickedNow();
      run('L2');
      doChange({ change: 'words', text: 'zzz' });
      const allHiddenSaid = said();
      $('#query').value = '';
      check('selection: the live region is left alone when nothing about the picks changed: arrows in Explorer\'s state, the folder listed again, a word that hides no pick, Back; every pick hidden says "0 selected"',
        [quietArrow, arrowPick, quietRelist, quietWord, wordPicks, quietBack, backPicks, allHiddenSaid],
        ['as it was', [8], 'as it was', 'as it was', [4, 0], 'as it was', [1, 3, 5, 7], '0 selected, 3 more hidden.']);

      // The footer with hidden picks: " · 2 more hidden" with its title after the count; every pick
      // hidden: "0 selected", still the ticking tag, Clear, Download greyed.
      run('L2');
      const shownAfter = () => {
        const words = $('#sel-hidden');
        return getComputedStyle(words).display !== 'none' && rect(words).left >= rect($('#sel-count')).right - 0.5 && rect(words).width > 0;
      };
      const hiddenFooter = [$('#sel-count').textContent.startsWith('1 selected'), $('#sel-hidden').textContent, shownAfter(), $('#sel-hidden').title,
        $('#sel-clear-box').hidden];
      doChange({ change: 'words', text: 'zzz' });
      const allHidden = [$('#sel-count').textContent, $('#sel-count').classList.contains('ticking'), $('#sel-hidden').textContent, shownAfter(),
        $('#sel-clear-box').hidden, $('#download').disabled, pickIndexes()];
      check('selection: picks the words hide: " · 2 more hidden" shown after the count, with its title; all hidden: "0 selected" still the ticking tag, Clear shown, Download greyed',
        [hiddenFooter, allHidden],
        [[true, ' · 2 more hidden', true, 'Selected rows that the search words or the filters hide. Download takes only the rows shown.', false],
          ['0 selected', true, ' · 3 more hidden', true, false, true, []]]);
      $('#query').value = '';

      // A narrow footer with picks hidden and the Undo line ("All 2 selected · Undo" after Select all
      // over the words): the line keeps its words and the tag stays whole, the hidden picks' words
      // giving way meanwhile; once the line goes they are whole again.
      run('L15');
      state.resultNote = '3 folders, 31 files, listed from the server';
      renderSummary();
      $('#browse-status').textContent = 'listed from the server 5 minutes ago';
      footer.style.width = '960px';
      fitFooterCuts(); // as the footer's observers do before the window shows it
      const whole = (el) => el.scrollWidth <= el.clientWidth;
      const tagRect = rect($('#sel-count'));
      // Cut short, the hidden picks' words end in "…" inside their own box, never running under Clear.
      const hiddenWords = $('#sel-hidden');
      const clipped = whole(hiddenWords) || (getComputedStyle(hiddenWords).overflowX === 'hidden' && getComputedStyle(hiddenWords).textOverflow === 'ellipsis');
      const withLine = [lineNow(), whole($('#ops-text')), $('#sel-count').scrollWidth <= Math.ceil(tagRect.width), tagRect.right <= rect($('#summary')).right + 0.5,
        rect($('#download')).right <= rect(footer).right + 0.5, whole(hiddenWords), clipped, rect(hiddenWords).right <= rect($('#sel-clear')).left + 0.5];
      ops.result = null;
      renderOps();
      const afterLine = [footer.classList.contains('saying'), whole($('#sel-hidden')), rect($('#sel-hidden')).right <= rect($('#summary')).right + 0.5];
      footer.style.width = '';
      state.resultNote = noteWas;
      renderBrowseBar();
      renderSummary();
      // (" · 2 more hidden" would be cut to nothing here: Save to gives way instead, so they are whole.)
      check('selection: a narrow footer with picks hidden and the Undo line: the line keeps its words, the tag whole, Download inside, " · 2 more hidden" whole (Save to giving way) before Clear; once the line goes it is whole',
        [withLine, afterLine], [['All 2 selected · Undo', true, true, true, true, true, true, true], [false, true, true]]);

      // Select all at All servers' top: greyed, its strip saying why, a press there doing nothing.
      run('M43d');
      check('selection: at All servers\' top Select all is greyed, its strip titled "Servers can’t be selected"; in a folder it is back',
        [$('#select-all').disabled, $('#select-all-strip').title, (setup('M7'), $('#select-all').disabled)],
        [true, 'Servers can’t be selected', false]);

      // Back gives the place's scroll as well as its picks; every row picked is kept as a flag, not
      // the keys; Esc out of search results gives the folder's scroll back.
      const long = Array.from({ length: 200 }, (_, i) => ({ name: `s${String(i).padStart(3, '0')}.bin`, path: `${dir}/s${i}.bin`, size: i + 1 }));
      setup('M1');
      answer(long, true);
      setPicks([130, 140], true);
      state.cursor = 130;
      L.scrollTop = 4000;
      renderRows();
      doChange({ change: 'go', path: `${dir}/alpha` });
      navGo(-1);
      answer(long);
      const backScroll = [L.scrollTop, pickedNow(), state.picks.ticking, state.cursor];
      // Over NOTE_KEYS_MAX rows: the flag. A shorter list keeps its keys (L9a: a row added meanwhile
      // doesn't come back picked).
      const longer = Array.from({ length: NOTE_KEYS_MAX + 200 }, (_, i) => ({ name: `t${String(i).padStart(4, '0')}.bin`, path: `${dir}/t${i}.bin`, size: i + 1 }));
      setup('M1');
      answer(longer, true);
      pickAll();
      renderRows();
      doChange({ change: 'go', path: `${dir}/alpha` });
      const note = state.nav.back[state.nav.back.length - 1].picks;
      navGo(-1);
      answer(longer);
      const backAll = [note.all, note.keys, pickedNow().length, state.picks.ticking];
      setup('M1');
      answer(long, true);
      pickAll();
      renderRows();
      doChange({ change: 'go', path: `${dir}/alpha` });
      const shortNote = state.nav.back[state.nav.back.length - 1].picks;
      const shortAll = [shortNote.all, shortNote.keys && shortNote.keys.size];
      setup('M1');
      answer(long, true);
      setPicks([130, 140], true);
      state.cursor = 130;
      L.scrollTop = 4000;
      renderRows();
      doChange({ change: 'search' });
      L.scrollTop = 0;
      L.focus();
      keyIn('Escape');
      const escScroll = [L.scrollTop, pickedNow(), state.picks.ticking, state.cursor, !b.under];
      check('selection: Back gives the place\'s scroll with its picks; every row of a long list picked is kept as a flag (no keys) and comes back all, of a shorter one as its keys; Esc out of search results gives the folder\'s scroll and picks',
        [backScroll, backAll, shortAll, escScroll], [[4000, [130, 140], true, 130], [true, null, NOTE_KEYS_MAX + 200, true], [false, 200], [4000, [130, 140], true, 130, true]]);
      // A search started from the words typed (which filtered the folder at once, moving its cursor
      // and scroll): Esc and Back out of its results give the folder's cursor and scroll from before
      // the first word, with its picks.
      const typedSearch = (out) => {
        setup('M1');
        answer(long, true);
        setPicks([130, 140], true);
        state.cursor = 130;
        L.scrollTop = 4000;
        renderRows();
        doChange({ change: 'words', text: 's01' });
        doChange({ change: 'enter' });
        L.focus();
        if (out === 'back') navGo(-1); else keyIn('Escape');
        return [L.scrollTop, pickedNow(), state.picks.ticking, state.cursor, !b.under];
      };
      check('selection: a search from the words typed: Esc and Back out of its results give the folder\'s scroll and cursor from before the words, and its picks',
        [typedSearch('esc'), typedSearch('back')], [[4000, [130, 140], true, 130, true], [4000, [130, 140], true, 130, true]]);
    }

    // Chunk 2 beside the D rows (SELECTION.md 3.11): the head's note (its words, title, 8 s, its Undo,
    // the summary back after it), where Esc goes, the Undo pressed by keys, from a button or a field
    // and by a double-click, a held Ctrl+Z, a later note, a click's drop taking an older note away, a
    // folder listed anew, the menus after an Undo, the note in a narrow head.
    {
      const dlLine = () => ($('#dl-note').hidden ? '' : $('#dl-note').textContent + ($('#dl-note-act-box').hidden ? '' : ` · ${$('#dl-note-act').textContent}`));
      const dlPicked = () => Array.from({ length: dl.n }, (_, i) => dlRow(i)).flatMap((r, i) => (isSel(r) ? [i] : []));
      const shows = (el) => getComputedStyle(el).display !== 'none';
      const ids = SEL.cases.filter((c) => c.list === 'downloads').map((c) => c.id);
      check('selection downloads: the case table has the Downloads table and its D rows (D1-D10 of 3.11 and the ones chunk 2 adds)',
        [SEL.downloads.length, ['D1', 'D2', 'D3', 'D4', 'D5', 'D6', 'D7', 'D8', 'D9', 'D10'].every((id) => ids.includes(id)), ids.length >= 30],
        [11, true, true]);

      // The note after a press on the blank part: its words and title, an Undo button, the summary's
      // place for 8 s; then the summary back, the Undo gone, Ctrl+Z still bringing them back.
      const timers = [];
      const realTimeout = window.setTimeout;
      window.setTimeout = (fn, ms, ...more) => {
        timers.push({ fn, ms });
        return realTimeout(fn, ms, ...more);
      };
      try {
        run('D1');
      } finally {
        window.setTimeout = realTimeout;
      }
      const ends = timers.filter((t) => t.fn === dlNoteEnd);
      const during = [dlLine(), $('#dl-note').title, $('#dl-note-act-box').title, $('#dl-note-act').tagName, shows($('#dl-note-act-box')),
        shows($('#dl-summary')), dlPanel.classList.contains('noting'), ends.map((t) => t.ms)];
      if (ends.length) ends[ends.length - 1].fn(); // the 8 s are up
      const after8 = [dlLine(), shows($('#dl-note-act-box')), shows($('#dl-summary')), dlPanel.classList.contains('noting')];
      keyIn('z', ['ctrl']);
      check('selection downloads: after a press on the blank part the head says "3 unselected · Undo" (title: Ctrl+Z brings them back), an Undo button, in the summary\'s place for 8 s',
        during, ['3 unselected · Undo', '3 unselected\nCtrl+Z brings them back', 'Ctrl+Z brings them back', 'BUTTON', true, false, true, [8000]]);
      check('selection downloads: ... then the summary is back and the Undo gone; Ctrl+Z still brings the three back',
        [after8, dlPicked()], [['', false, true, false], [2, 4, 5]]);

      // Esc with two or more selected goes no further than the table (Settings, a search); with one or
      // none it goes on to the window's, as before.
      const escReach = (id) => {
        setup(id);
        let reached = false;
        const spy = (ev) => { if (ev.key === 'Escape') reached = true; };
        document.addEventListener('keydown', spy);
        keyIn('Escape');
        document.removeEventListener('keydown', spy);
        return [reached, dlPicked()];
      };
      check('selection downloads: an Esc that unselects goes no further than the table; with one row selected or none it goes on to the window',
        [escReach('D2'), escReach('D2o'), escReach('D2n')], [[false, []], [true, [3]], [true, []]]);

      // aria-selected on the treegrid's rows follows an Undo.
      run('D3');
      const aria = [2, 3, 4, 5].map((i) => dlRowEl(i).getAttribute('aria-selected'));
      check('selection downloads: after Ctrl+Z the treegrid\'s rows say aria-selected again', aria, ['true', 'false', 'true', 'true']);

      // The Undo pressed by keys (Tab to it, Enter) hands the focus to the table; a press on it moves
      // the focus there from a button, not from a field being typed in; a double-click's second click
      // doesn't press it.
      run('D1');
      $('#dl-note-act').focus();
      $('#dl-note-act').click();
      const byKeys = [document.activeElement === grid, dlPicked(), dlLine()];
      const pressUndo = (from) => {
        run('D1');
        from.focus();
        const [x, y] = dlPointOf({ at: 'undo' });
        press({ x, y, button: 'left', mods: [], count: 1 });
        return [document.activeElement === grid, document.activeElement === from, dlPicked()];
      };
      const fromButton = pressUndo($('#pause-all'));
      const fromField = pressUndo($('#query'));
      run('D1');
      clickDetail($('#dl-note-act'), 2);
      const second = [dlPicked(), dlLine()];
      check('selection downloads: the head\'s Undo pressed by keys hands the focus to the table; pressed, from a button too, not from a field; a double-click\'s second click is no press',
        [byKeys, fromButton, fromField, second],
        [[true, [2, 4, 5], ''], [true, false, [2, 4, 5]], [false, true, [2, 4, 5]], [[], '3 unselected · Undo']]);
      $('#query').value = '';

      // Ctrl+Z held down doesn't swap back and forth.
      run('D5w');
      grid.dispatchEvent(new KeyboardEvent('keydown', { key: 'z', code: 'KeyZ', ctrlKey: true, repeat: true, bubbles: true, cancelable: true }));
      check('selection downloads: a held Ctrl+Z (its repeats) swaps nothing', dlPicked(), [2, 4, 5]);

      // A later note takes the Undo's place (no button), Ctrl+Z still working; a click that takes two or
      // more takes an older note away (its Undo would bring back these now); a folder listed anew takes
      // its files' Undo.
      run('D1');
      dlNote('Moves follow the queue order: click the Size title.');
      const later = [dlLine(), shows($('#dl-note-act-box')), dlPanel.classList.contains('undoing')];
      keyIn('z', ['ctrl']);
      later.push(dlPicked());
      dlNoteEnd();
      run('D1');
      for (const [i, mods] of [[7, ['ctrl']], [8, ['ctrl']], [9, []]]) press(pressOf({ row: i, at: 'name', mods }));
      const replaced = [dlLine(), dlPicked()];
      keyIn('z', ['ctrl']);
      replaced.push(dlPicked());
      run('D2f');
      const folderId = dlRow(10).id;
      onFiles({ type: 'files', id: folderId, gen: 2, from: 0, total: 5, rows: ['x1.bin', 'x2.bin', 'x3.bin', 'x4.bin', 'x5.bin'].map((p) => [p, 1000, FS.queued, 0, 2, null, null, 0, 0]) });
      const anew = [dlLine(), dl.dropped];
      keyIn('z', ['ctrl']);
      anew.push(dlPicked());
      check('selection downloads: a later note takes the Undo\'s place, Ctrl+Z still working; a click that takes two or more takes an older Undo away; a folder listed anew ends its files\' Undo',
        [later, replaced, anew],
        [['Moves follow the queue order: click the Size title.', false, false, [2, 4, 5]], ['', [9], [7, 8]], ['', null, []]]);

      // The Downloads menu and When done act on the selection an Undo brought back (AFTER-DOWNLOAD.md 9.3).
      run('D5z');
      const labels = dlMenu().filter((m) => m.label).map((m) => m.label);
      check('selection downloads: after an Undo the menu acts on the rows it brought back: Pause 3, Cancel 3, When done',
        ['Pause 3', 'Cancel 3', 'When done'].map((l) => labels.includes(l)), [true, true, true]);

      // A narrow head (716 px, a 760 DIP window): the title, and At once's label in the narrowest,
      // give way while the Undo shows, so its words and button fit whole and nothing is pushed out;
      // they come back with the summary.
      run('D1');
      // The dot sits as far from the note's words as from Undo, wide and narrow (the narrow head's
      // gap is 6 px, not 10: the live check read "3 unselected· Undo" at 744 px).
      const dotGaps = () => {
        const dot = rect($('#dl-note-act-box .ops-sep'));
        return Math.abs((dot.left - rect($('#dl-note')).right) - (rect($('#dl-note-act')).left - dot.right)) <= 1;
      };
      const wideDot = dotGaps();
      dlPanel.style.width = '716px';
      updateDlStep();
      const narrowDot = dotGaps();
      const head = $('.downloads-head');
      const note = $('#dl-note');
      const narrowNote = [head.scrollWidth <= head.clientWidth, note.scrollWidth <= note.clientWidth, rect($('#dl-note-act-box')).right <= rect($('.dl-show')).left,
        shows($('.downloads-head .title')), shows($('.stepper .label')), rect($('#clear-finished')).right <= rect(head).right + 0.5];
      dlNoteEnd();
      const narrowAfter = [shows($('.downloads-head .title')), shows($('.stepper .label'))];
      dlPanel.style.width = '';
      updateDlStep();
      check('selection downloads: in a narrow head (716 px) the note and its Undo fit whole, nothing pushed out (the title and At once\'s label give way meanwhile, and come back)',
        [narrowNote, narrowAfter], [[true, true, true, false, false, true], [true, true]]);
      check('selection downloads: "3 unselected · Undo" has the same room on both sides of its dot, wide and in a narrow head', [wideDot, narrowDot], [true, true]);

      // Ctrl+Z and Ctrl+A by the key's place with a non-Latin layout active (Russian: Я on Z, Ф on A),
      // in the table and in Browse; a Latin layout keeps its own letters (AZERTY: Q on the A key).
      const ctrlAt = (el, key, code) => el.dispatchEvent(new KeyboardEvent('keydown', { key, code, bubbles: true, cancelable: true, ctrlKey: true }));
      run('D1');
      ctrlAt(grid, 'я', 'KeyZ');
      const layoutDl = [dlPicked()];
      ctrlAt(grid, 'ф', 'KeyA');
      layoutDl.push(dlPicked().length);
      run('D1');
      ctrlAt(grid, 'q', 'KeyA');
      layoutDl.push(dlPicked());
      dlCaseEnd();
      setup('M1');
      setPicks([1, 3]);
      renderRows();
      L.focus();
      ctrlAt(L, 'ф', 'KeyA');
      const layoutBrowse = [pickedNow().length === state.hits.length];
      ctrlAt(L, 'я', 'KeyZ');
      layoutBrowse.push(pickedNow());
      check('selection: with a non-Latin layout Ctrl+Z and Ctrl+A go by the key\'s place, in the Downloads table and in Browse; a Latin layout\'s own letter stays',
        [layoutDl, layoutBrowse], [[[2, 4, 5], 11, []], [true, [1, 3]]]);
    }

    // Chunk 3 beside the G rows: drag to tick (3.12). Its auto-scroll by a timer stepped by hand, the
    // live region's one message, the wheel and a new list while dragging, a release the page never
    // saw, keys and another button while dragging.
    {
      const drag = {
        down: (i, at = 'box', mods = []) => {
          const p = pressOf({ row: i, at, mods, down: true });
          pressAt = [p.x, p.y];
          dragAt = [p.x, p.y];
          press(p);
        },
        to: (m) => {
          const [x, y] = moveTarget(m);
          dragMove({ x0: dragAt[0], y0: dragAt[1], x, y });
          dragAt = [x, y];
        },
        up: () => release({ x: dragAt[0], y: dragAt[1] }),
      };
      const bounds = () => {
        const top = rect(L).top + L.clientTop;
        return { top, bottom: top + L.clientHeight };
      };
      check('selection: the case table has the drag rows (3.12: G1-G7 and the extras), one of them in the Downloads table',
        [['G1', 'G2', 'G3', 'G4', 'G5', 'G6', 'G7'].every((id) => caseOf(id)), SEL.cases.filter((c) => /^G/.test(c.id)).length,
          SEL.cases.filter((c) => /^G/.test(c.id) && c.list === 'downloads').length],
        [true, 30, 1]);

      // The auto-scroll: no timer in the middle of the list; within 24 px of its bottom edge a timer
      // starts, each step scrolling more the closer the pointer is to the edge and past it (two rows
      // at most, up near the top), ticking the rows it brings under the pointer; out of the edge it
      // stops, back in it starts again; the release stops it. The timer is the page's dragClock,
      // recorded here and stepped by hand.
      {
        const clockWas = { start: dragClock.start, stop: dragClock.stop };
        const timers = [];
        dragClock.start = (fn) => {
          timers.push(fn === dragScrollTick ? 'start' : 'start another');
          return 7;
        };
        dragClock.stop = (t) => timers.push(`stop ${t}`);
        let got;
        try {
          setup('G4');
          drag.down(2);
          drag.to({ row: 8 });
          const inMiddle = timers.length;
          const { top, bottom } = bounds();
          drag.to({ dy: bottom - 4 - dragAt[1] });
          const started = [...timers];
          const speeds = [bottom - 24, bottom - 20, bottom - 1, bottom + 40, bottom + 400, top + 30, top + 10, top - 40].map(dragScrollStep);
          drag.to({ edge: 'bottom', by: 40 });
          const before = L.scrollTop;
          for (let k = 0; k < 3; ++k) dragScrollTick();
          const scrolled = L.scrollTop - before;
          const last = dragRowAt(dragAt[1]);
          const ticked = JSON.stringify(pickedNow()) === JSON.stringify(Array.from({ length: last - 1 }, (_, k) => k + 2));
          drag.to({ dy: top + 200 - dragAt[1] });
          const held = L.scrollTop;
          dragScrollTick();
          const out = [timers.at(-1), L.scrollTop === held, dragTimer];
          drag.to({ dy: bottom - 2 - dragAt[1] });
          const again = timers.at(-1);
          drag.up();
          got = [inMiddle, started, speeds, scrolled, ticked, last > 18, out, again, timers.at(-1), dragTimer, tickDrag];
        } finally {
          Object.assign(dragClock, clockWas);
        }
        check('selection: dragging into the list\'s bottom edge starts the auto-scroll\'s timer (none in the middle); its step grows with the distance into the edge and past it, two rows at most, upwards near the top; each step scrolls and ticks the rows under the pointer; out of the edge it stops, back in it starts again; the release stops it',
          got, [0, ['start'], [0, 2, 12, 32, 64, 0, -7, -32], 96, true, true, ['stop 7', true, 0], 'start', 'stop 7', 0, null]);
      }

      // The live region says one message once a drag ends (400 ms after), not one per row or per
      // pause: the press's own words wait for the drag's end; a drag that unticks two or more says the
      // drop with the count.
      {
        const said = [];
        const obs = new MutationObserver(() => said.push($('#sel-said').textContent));
        const wait = (ms) => new Promise((r) => setTimeout(r, ms));
        setup('M7');
        await wait(0);
        obs.observe($('#sel-said'), { childList: true, characterData: true, subtree: true });
        drag.down(2);
        drag.to({ row: 3 });
        await wait(450);
        drag.to({ row: 5 });
        await wait(450);
        // The footer caught up by its trailing redraw meanwhile (at most every DRAG_FOOTER_MS).
        const footerMid = [$('#sel-count').textContent.split(' (')[0], $('#download').textContent];
        drag.to({ row: 7 });
        const during = said.length;
        drag.up();
        await wait(500);
        const one = [...said];
        said.length = 0;
        setup('G2');
        await wait(0);
        drag.down(4, 'strip-right');
        drag.to({ row: 6 });
        await wait(450);
        drag.to({ row: 8 });
        drag.up();
        await wait(500);
        obs.disconnect();
        check('selection: the live region says one message when a drag ends, none while it goes (also over pauses longer than its 400 ms); a drag that unticks two or more says the drop',
          [during, one, said],
          [0, ['Selecting several: a click or Ctrl+Space adds or removes a row. Esc unselects all. 6 selected.'], ['3 unselected. Ctrl+Z brings them back. 2 selected.']]);
        check('selection: while a drag pauses the footer catches up (its count and Download N), not only on the drag\'s first row and at the release',
          footerMid, ['4 selected', 'Download 4']);
        // A drag that empties the picks on the way and fills them again (T{3,4}: row 3 pressed, over
        // row 4 and back) was ticking before the press: it doesn't say it entered the ticking state.
        setup('G14');
        setPicks([3, 4], true);
        renderRows();
        picksQuiet();
        await wait(0);
        said.length = 0;
        obs.observe($('#sel-said'), { childList: true, characterData: true, subtree: true });
        drag.down(3);
        drag.to({ row: 4 });
        drag.to({ row: 3 });
        drag.up();
        await wait(500);
        obs.disconnect();
        check('selection: a drag that empties the picks on the way and ticks again, from the ticking state, doesn\'t say it entered it again',
          [pickedNow(), said], [[4], ['1 selected.']]);
      }

      // The cursor (the grid's aria-activedescendant) stays on the row pressed while dragging, so a
      // screen reader isn't told every row passed; the release puts it on the row the drag ended on.
      setup('G1');
      drag.down(2);
      const active = [];
      for (const r of [3, 4, 5, 6]) {
        drag.to({ row: r });
        active.push(L.getAttribute('aria-activedescendant'));
      }
      drag.up();
      active.push(L.getAttribute('aria-activedescendant'));
      check('selection: while dragging the cursor (aria-activedescendant) stays on the row pressed; the release puts it on the row the drag ended on',
        active, ['res-r2', 'res-r2', 'res-r2', 'res-r2', 'res-r6']);

      // The wheel while dragging: the rows under the pointer change with the scroll and take the
      // drag's state. A new list under the drag (the folder listed again) ends it as it is; a move with
      // the button up (its release unseen) ends it too; later moves change nothing.
      setup('G4');
      drag.down(2);
      drag.to({ row: 5 });
      L.scrollTop += 3 * ROW;
      L.dispatchEvent(new Event('scroll'));
      const wheel = pickedNow();
      drag.up();
      setup('G1');
      drag.down(2);
      drag.to({ row: 5 });
      doChange({ change: 'relist' });
      drag.to({ row: 8 });
      const relisted = [pickedNow(), tickDrag];
      drag.up();
      setup('G1');
      drag.down(2);
      drag.to({ row: 5 });
      const [ux, uy] = moveTarget({ row: 7 });
      L.dispatchEvent(new PointerEvent('pointermove', { bubbles: true, clientX: ux, clientY: uy, buttons: 0, pointerId: 1, pointerType: 'mouse' }));
      const unseen = [pickedNow(), tickDrag];
      drag.to({ row: 8 });
      const after = pickedNow();
      check('selection: while dragging the wheel\'s scroll ticks the rows it brings under the pointer; a new list under the drag ends it as it is; a move with the button up ends it (its release unseen), and later moves change nothing',
        [wheel, relisted, unseen, after], [[2, 3, 4, 5, 6, 7, 8], [[2, 3, 4, 5], null], [[2, 3, 4, 5], null], [2, 3, 4, 5]]);
      // A new list while a press is only held (before it drags): it stays a press, and its row, gone
      // from the list, doesn't come back as a pick.
      setup('G1');
      drag.down(2);
      doChange({ change: 'relist', without: [2] });
      drag.to({ row: 5 });
      const heldRelist = [pickedNow(), state.picks.keys.size, tickDrag];
      drag.up();
      check('selection: a new list while a press is only held ends it as a press: no drag, and the pressed row gone from the list doesn\'t come back as a pick',
        heldRelist, [[], 0, null]);
      // The same folder listed again under a drag that unticked two or more: released with no move
      // after it, or ended by the next move, the drop is kept (the Undo line, Ctrl+Z). Esc with no move
      // after it still puts the rows back. A new folder under it: nothing to undo there, the cursor in
      // its list.
      const relistEnd = (move) => {
        setup('G2');
        drag.down(4, 'strip-right');
        drag.to({ row: 8 });
        doChange({ change: 'relist' });
        if (move) drag.to({ row: 9 });
        drag.up();
        const got = [pickedNow(), tickDrag, lineNow()];
        L.focus();
        keyIn('z', ['ctrl']);
        got.push(pickedNow());
        return got;
      };
      setup('G2');
      drag.down(4, 'strip-right');
      drag.to({ row: 8 });
      doChange({ change: 'relist' });
      keyIn('Escape');
      const relistEsc = [pickedNow(), tickDrag, state.cursor];
      drag.up();
      const newListEnd = (path) => {
        setup('G2');
        drag.down(4, 'strip-right');
        drag.to({ row: 8 });
        doChange({ change: 'go', path });
        drag.up();
        return [tickDrag, lineNow(), state.cursor >= 0 && state.cursor < state.hits.length, state.picks.dropped];
      };
      // Another folder, and the same folder opened anew (its rows the same keys): a new list either way.
      const newList = [newListEnd('/tmp/grab-sel-t/alpha'), newListEnd(dir)];
      check('selection: the folder listed again under a drag that unticked two or more keeps its drop (the Undo line, Ctrl+Z), released with no move after it or ended by the next move; Esc with no move after it puts the rows back; a new folder under it has nothing to undo and its cursor in its list',
        [relistEnd(false), relistEnd(true), relistEsc, newList],
        [[[2, 3], null, '3 unselected · Undo', [2, 3, 4, 5, 6]], [[2, 3], null, '3 unselected · Undo', [2, 3, 4, 5, 6]], [[2, 3, 4, 5, 6], null, 6],
          [[null, '', true, null], [null, '', true, null]]]);
      // Only a mouse drags: a pen's or a finger's press on the strip is a tick (they scroll the list).
      setup('G1');
      {
        const [px, py] = pointOf({ row: 2, at: 'box' });
        const at = { bubbles: true, cancelable: true, view: window, button: 0, buttons: 1, detail: 1, clientX: px, clientY: py };
        document.elementFromPoint(px, py).dispatchEvent(new PointerEvent('pointerdown', { ...at, pointerId: 2, pointerType: 'pen', isPrimary: true }));
        document.elementFromPoint(px, py).dispatchEvent(new MouseEvent('mousedown', at));
        pressAt = [px, py];
        dragAt = [px, py];
      }
      const penArmed = tickDrag;
      drag.to({ row: 6 });
      drag.up();
      check('selection: a pen\'s press on the strip ticks its row and never drags',
        [penArmed, pickedNow(), tickDrag], [null, [2], null]);
      // A right press on a row while a left press is held (not yet a drag): no menu.
      setup('G1');
      drag.down(2);
      {
        const [cx, cy] = pointOf({ row: 5, at: 'name' });
        const at = { bubbles: true, cancelable: true, view: window, button: 2, buttons: 3, clientX: cx, clientY: cy };
        row(5).dispatchEvent(new MouseEvent('mousedown', at));
        row(5).dispatchEvent(new MouseEvent('contextmenu', at));
      }
      const heldMenu = $('#menu').hidden;
      drag.up();
      closeMenu();
      check('selection: a right press on a row while a left press is held opens no menu', heldMenu, true);
      // The pointer taken from the drag (pointercancel, the list's capture lost, the window left): it
      // ends as it is, and later moves change nothing.
      const endsBy = (fire) => {
        setup('G1');
        drag.down(2);
        drag.to({ row: 5 });
        fire();
        drag.to({ row: 8 });
        const got = [pickedNow(), tickDrag];
        drag.up();
        return got;
      };
      check('selection: a drag whose pointer is taken (pointercancel, the capture lost, the window left) ends as it is; later moves change nothing',
        [endsBy(() => L.dispatchEvent(new PointerEvent('pointercancel', { bubbles: true, pointerId: 1, pointerType: 'mouse' }))),
          endsBy(() => L.dispatchEvent(new PointerEvent('lostpointercapture', { bubbles: true, pointerId: 1, pointerType: 'mouse' }))),
          endsBy(() => window.dispatchEvent(new Event('blur')))],
        [[[2, 3, 4, 5], null], [[2, 3, 4, 5], null], [[2, 3, 4, 5], null]]);

      // Keys and other buttons while dragging: a key waits for the release (no move, no Select all,
      // no tick); a right press opens no menu and the drag goes on; a left press whose drag's release
      // went unseen ends that drag (its auto-scroll's timer stopped) and is a press of its own.
      setup('G1');
      drag.down(2);
      drag.to({ row: 5 });
      keyIn('ArrowDown');
      keyIn('a', ['ctrl']);
      keyIn(' ');
      const keys = [state.cursor, pickedNow()];
      const [rx, ry] = dragAt;
      L.dispatchEvent(new MouseEvent('mousedown', { bubbles: true, cancelable: true, view: window, button: 2, buttons: 3, clientX: rx, clientY: ry }));
      L.dispatchEvent(new MouseEvent('contextmenu', { bubbles: true, cancelable: true, view: window, button: 2, buttons: 3, clientX: rx, clientY: ry }));
      const menu = !$('#menu').hidden;
      drag.to({ row: 7 });
      drag.up();
      const right = [menu, pickedNow()];
      closeMenu();
      setup('G2');
      drag.down(4, 'strip-right');
      drag.to({ edge: 'bottom', by: 20 }); // rows 4-9 unticked, the timer going
      const timing = dragTimer !== 0;
      const [nx, ny] = pointOf({ row: 9, at: 'box' });
      press({ x: nx, y: ny, button: 'left', mods: [], count: 1 }); // a press: the old drag's release went unseen
      const dropped = state.picks.dropped ? state.hits.flatMap((h, i) => (state.picks.dropped.keys.has(rowKey(h)) ? [i] : [])) : null;
      const left = [timing, dragTimer, tickDrag, pickedNow(), dropped, lineNow()];
      check('selection: while dragging a key waits for the release (no move, no Select all, no tick); a right press opens no menu and the drag goes on; a left press after a release the page never saw ends that drag where it was (its timer stopped, its drop kept for Undo) and ticks its own row',
        [keys, right, left], [[2, [2, 3, 4, 5]], [false, [2, 3, 4, 5, 6, 7]], [true, 0, null, [2, 3, 9], [2, 3, 4, 5, 6], '3 unselected · Undo']]);
    }

    // Timings on 10,000 rows (3.16): Select all and unselect all by the header's strip, a click
    // while all are ticked (one frame at most), and a scroll frame with all ticked against one with
    // none (no slower than 10 %, plus the timer's grain). Before this chunk, on the PC it was written
    // on: Select all 1.9 ms, a click 0.8 ms, a scroll frame 0.8 ms, unselect all 1.0 ms.
    {
      setup('M1');
      Object.assign(b, { items: Array.from({ length: 10000 }, (_, i) => ({ name: `e${String(i).padStart(5, '0')}.bin`, path: `${dir}/e${i}.bin`,
        size: 1000 + i, modified: 1700000000 + i, remote: 'Main', ord: i })) });
      L.scrollTop = 0;
      showFolder();
      await frame();
      const [hx, hy] = pointOf({ at: 'header-strip' });
      const at = (x, y) => document.elementFromPoint(x, y).dispatchEvent(new MouseEvent('mousedown',
        { bubbles: true, cancelable: true, view: window, button: 0, detail: 1, clientX: x, clientY: y }));
      const med = (v) => [...v].sort((x, y) => x - y)[Math.floor(v.length / 2)];
      const runs = { all: [], click: [], ticked: [], none: [], clear: [] };
      // What a scroll runs once a frame (scheduleRows' frame), measured as such.
      const frames = (into) => {
        const each = [];
        for (let k = 1; k <= 40; ++k) {
          L.scrollTop = k * 7 * ROW;
          const t0 = performance.now();
          scrollFrame();
          each.push(performance.now() - t0);
        }
        into.push(med(each));
        L.scrollTop = 0;
        scrollFrame();
      };
      for (let rep = 0; rep < 7; ++rep) {
        frames(runs.none);
        let t0 = performance.now();
        at(hx, hy);
        runs.all.push(performance.now() - t0);
        const [nx, ny] = pointOf({ row: 5, at: 'name' });
        t0 = performance.now();
        at(nx, ny);
        runs.click.push(performance.now() - t0);
        at(nx, ny); // ticked again
        pressBefore = null;
        frames(runs.ticked);
        t0 = performance.now();
        at(hx, hy);
        runs.clear.push(performance.now() - t0);
        await frame();
      }
      const m = Object.fromEntries(Object.entries(runs).map(([k, v]) => [k, med(v)]));
      out.push(`INFO selection: 10,000 rows: Select all ${m.all.toFixed(2)} ms, a click while all are ticked ${m.click.toFixed(2)} ms, ` +
        `a scroll frame ${m.ticked.toFixed(2)} ms ticked / ${m.none.toFixed(2)} ms not, unselect all ${m.clear.toFixed(2)} ms`);
      // A scroll frame draws the rows only: the footer's numbers (and Save to's, Download's) are kept
      // per change, never worked out again per frame.
      at(hx, hy);
      $('#sel-count').textContent = 'as it was';
      scrollFrame();
      const footerKept = $('#sel-count').textContent;
      renderSummary();
      check('selection: 10,000 rows: Select all and unselect all by the strip <= 50 ms, a click while all are ticked <= one frame (16 ms), a scroll frame with all ticked no slower than with none (10 % and 0.3 ms), and it leaves the footer alone',
        [m.all <= 50, m.clear <= 50, m.click <= 16, m.ticked <= m.none * 1.1 + 0.3, footerKept], [true, true, true, true, 'as it was']);
    }

    // A drag over 10,000 rows with its auto-scroll (3.12): every move and every step of the timer
    // draws the rows in view only, and the footer (Save to's rules, Download's count) at most every
    // DRAG_FOOTER_MS, so each stays well inside a frame; the release draws the footer once. Over
    // none ticked (it ticks) and over all ticked (it unticks: one drop).
    {
      setup('M1');
      Object.assign(b, { items: Array.from({ length: 10000 }, (_, i) => ({ name: `e${String(i).padStart(5, '0')}.bin`, path: `${dir}/e${i}.bin`,
        size: 1000 + i, modified: 1700000000 + i, remote: 'Main', ord: i })) });
      L.scrollTop = 0;
      showFolder();
      await frame();
      const summaryWas = renderSummary;
      let footers = 0;
      // eslint-disable-next-line no-global-assign
      renderSummary = () => {
        footers += 1;
        summaryWas();
      };
      const pct = (v, q) => [...v].sort((x, y) => x - y)[Math.min(v.length - 1, Math.floor(v.length * q))];
      const runs = [];
      try {
        for (const all of [false, true]) {
          L.scrollTop = 0;
          setPicks(all ? state.hits.map((_, i) => i) : [], all);
          state.picks.dropped = null;
          renderRows();
          const p = pressOf({ row: 0, at: 'box', down: true });
          pressAt = [p.x, p.y];
          dragAt = [p.x, p.y];
          press(p);
          const bottom = rect(L).top + L.clientTop + L.clientHeight;
          const steps = [];
          let most = 0;
          footers = 0;
          for (let y = p.y + 4; y <= bottom + 30; y += 4) {
            const t0 = performance.now();
            L.dispatchEvent(new PointerEvent('pointermove', { bubbles: true, clientX: p.x, clientY: y, buttons: 1, pointerId: 1, pointerType: 'mouse' }));
            steps.push(performance.now() - t0);
            most = Math.max(most, $('#rows').children.length);
          }
          dragAt = [p.x, bottom + 30];
          for (let k = 0; k < 300; ++k) {
            const t0 = performance.now();
            dragScrollTick();
            steps.push(performance.now() - t0);
            most = Math.max(most, $('#rows').children.length);
          }
          const during = footers;
          const scrolled = L.scrollTop;
          const t0 = performance.now();
          release({ x: dragAt[0], y: dragAt[1] });
          const end = performance.now() - t0;
          const last = dragRowAt(dragAt[1]);
          const want = all ? 10000 - (last + 1) : last + 1;
          runs.push({ p50: pct(steps, 0.5), p95: pct(steps, 0.95), max: Math.max(...steps), end, during, after: footers - during, most, scrolled,
            right: pickedNow().length === want && (all ? !isPicked(last) && isPicked(last + 1) : isPicked(last) && !isPicked(last + 1)),
            drop: all ? !!state.picks.dropped && state.picks.dropped.why === 'drag' : !state.picks.dropped });
        }
      } finally {
        // eslint-disable-next-line no-global-assign
        renderSummary = summaryWas;
      }
      const inView = Math.ceil(L.clientHeight / ROW) + 22; // the rows in view, 10 above and below, the cursor's
      out.push(`INFO selection: a drag over 10,000 rows (none ticked / all ticked): a step ${runs.map((r) => `${r.p50.toFixed(2)} ms median, ` +
        `${r.p95.toFixed(2)} ms p95, ${r.max.toFixed(2)} ms at most`).join(' / ')}; the release ${runs.map((r) => r.end.toFixed(2)).join(' / ')} ms; ` +
        `scrolled ${runs.map((r) => r.scrolled).join(' / ')} px`);
      check('selection: 10,000 rows: a drag\'s every move and auto-scroll step draws the rows in view only and the footer at most every 150 ms (once in this run), within half a frame at the 95th percentile; the release draws the footer once within 50 ms; the rows passed are ticked (or, over all ticked, unticked as one drop)',
        runs.map((r) => [r.p95 <= 8, r.during, r.after, r.most <= inView, r.end <= 50, r.scrolled > 5000, r.right, r.drop]),
        [[true, 1, 1, true, true, true, true, true], [true, 1, 1, true, true, true, true, true]]);
    }

    dlCaseEnd();
    closeViewer();
    Object.assign(b, browseWas);
    state.hits = hitsWas;
    state.remotes = remotesWas;
    state.remote = remoteWas;
    state.destinations = destinationsWas;
    state.sort = sortWas;
    state.filters = filtersWas;
    takeSaveTo({ servers: saveToWas });
    state.nav = navWas;
    state.browsePaths = pathsWas;
    lastDownload = lastWas;
    $('#query').value = '';
    L.scrollTop = 0;
    setPicks([]);
    state.cursor = -1;
    pressBefore = null;
    renderRows();
    renderBrowseBar();
    sent.length = 0;
  }

  // ---- when the queue ends (AFTER-DOWNLOAD.md chunk 4b): the head's control, the countdown, keep-awake --
  // The "Then:" control before Pause all: the choices the host's power allows, the others greyed with
  // its reason; what a choice sends; the armed look; the icon in a narrow head; the keys. The countdown
  // over an open dialog: its words, Cancel's focus, Esc, Tab, Now, the notes as text, gone with the
  // host's word; init's whenDone. Settings → Transfers → Sleep → Keep the PC awake. The speed limits'
  // boxes in a theme's colours at once.
  {
    const queueWas = state.queue;
    const btn = $('#when-done');
    const shown = (sel) => getComputedStyle($(sel)).display !== 'none';
    const probe = (css, prop = 'color') => {
      const p = document.createElement('span');
      p.style[prop] = css;
      document.body.append(p);
      const c = getComputedStyle(p)[prop];
      p.remove();
      return c;
    };
    const power = {
      sleep: { offered: true, ready: true },
      hibernate: { offered: false, ready: false, why: 'Hibernation is off on this PC.' },
      shutdown: { offered: true, ready: false, why: 'Someone else is signed in to this PC, so grab won\'t shut it down.' },
    };
    const host = (action, over = {}) => onWhenDone({ type: 'whenDone', action, power, ...over });
    const key = (k, target = document.activeElement, mods = {}) => {
      const ev = new KeyboardEvent('keydown', { key: k, bubbles: true, cancelable: true, ...mods });
      target.dispatchEvent(ev);
      return ev.defaultPrevented;
    };
    const mouse = (target) => {
      target.dispatchEvent(new MouseEvent('mousedown', { bubbles: true, cancelable: true, detail: 1 }));
      target.focus();
      target.dispatchEvent(new MouseEvent('click', { bubbles: true, cancelable: true, detail: 1 }));
    };
    const choices = () => sent.filter((m) => m.type !== 'whenDoneLook').map((m) => JSON.stringify(m)); // what was chosen
    const entries = () => [...$('#menu').querySelectorAll('button')].map((b) =>
      [b.querySelector('.text').textContent, b.getAttribute('role'), b.getAttribute('aria-checked'), b.disabled, b.title]);
    state.queue = [file(400, { status: 'running', bytes: 5, total: 100, speed: 9, eta: 5 })];
    panel.style.width = '1250px';
    renderQueue();
    updateDlStep();
    host('none');
    check('when done: the control sits before Pause all: "Then: Do nothing", a menu button, its tooltip in plain words',
      [btn.parentElement.classList.contains('downloads-head'), btn.nextElementSibling === $('#pause-all'), btn.textContent.replace(/\s+/g, ' ').trim(),
        btn.getAttribute('aria-haspopup'), btn.getAttribute('aria-expanded'), btn.getAttribute('aria-label'), btn.classList.contains('armed'), btn.title,
        shown('#when-done .wd-text'), shown('#when-done .wd-icon')],
      [true, true, 'Then: Do nothing', 'menu', 'false', 'Then: Do nothing', false,
        'When the queue ends: Do nothing. A choice is for once; paused rows and failures don\'t hold it.', true, false]);
    sent.length = 0;
    mouse(btn);
    const byMouse = [entries(), $('#menu').hidden, btn.getAttribute('aria-expanded'), document.activeElement === $('#menu')];
    const looked = sent.map((m) => JSON.stringify(m));
    check('when done: a click opens grab\'s menu under it, nothing shaded: the five choices, the current one checked; what this PC can\'t do greyed with the host\'s reason',
      byMouse, [[['Do nothing', 'menuitemradio', 'true', false, ''], ['Close grab', 'menuitemradio', 'false', false, ''],
        ['Sleep', 'menuitemradio', 'false', false, ''], ['Hibernate', 'menuitemradio', 'false', true, 'Hibernation is off on this PC.'],
        ['Shut down', 'menuitemradio', 'false', true, 'Someone else is signed in to this PC, so grab won\'t shut it down.']], false, 'true', true]);
    const sleepEntry = [...$('#menu').querySelectorAll('button')].find((b) => b.textContent.includes('Sleep'));
    if (sleepEntry) sleepEntry.click();
    const chose = [choices(), $('#menu').hidden, btn.getAttribute('aria-expanded'), document.activeElement === btn,
      $('#when-done-word').textContent];
    host('sleep');
    check('when done: a choice sends whenDone; the menu goes, the focus back on the control, which shows the host\'s word, not its own',
      [chose, $('#when-done-word').textContent], [[[JSON.stringify({ type: 'whenDone', action: 'sleep' })], true, 'false', true, 'Do nothing'], 'Sleep']);
    check('when done: opening the menu asks the host to look again at what this PC can do (3.13)', looked, [JSON.stringify({ type: 'whenDoneLook' })]);
    check('when done: set: "Then: Sleep" in the Limit set badge\'s colours, its tooltip saying it is for once',
      [btn.textContent.replace(/\s+/g, ' ').trim(), btn.getAttribute('aria-label'), btn.classList.contains('armed'), btn.title,
        getComputedStyle(btn).borderTopColor === probe('var(--ok)'), getComputedStyle(btn).backgroundColor === probe('color-mix(in srgb, var(--ok) 12%, var(--panel))', 'backgroundColor')],
      ['Then: Sleep', 'Then: Sleep', true, 'When the queue ends (once): Sleep. Paused rows and failures don\'t hold it.', true, true]);
    // The keys: Enter or Space (a click with no pointer) and ↓ open it with the current choice shaded.
    sent.length = 0;
    btn.focus();
    btn.dispatchEvent(new MouseEvent('click', { bubbles: true, cancelable: true, detail: 0 }));
    const byEnter = document.activeElement && document.activeElement.textContent;
    key('ArrowDown');
    const next = document.activeElement.textContent;
    key('Escape');
    const escaped = [$('#menu').hidden, document.activeElement === btn, btn.getAttribute('aria-expanded')];
    const arrowed = key('ArrowDown', btn);
    const byArrow = [arrowed, !$('#menu').hidden, document.activeElement.textContent];
    const again = [...$('#menu').querySelectorAll('button')].find((b) => b.textContent.includes('Sleep'));
    if (again) again.click();
    btn.focus();
    const upKey = key('ArrowUp', btn);
    const byUp = [upKey, !$('#menu').hidden, document.activeElement.textContent];
    closeMenu(true);
    check('when done: by the keys: Enter or Space and ↓ or ↑ open it on the current choice, ↓ goes on past the greyed ones, Esc goes back; the same choice sends nothing',
      [byEnter, next, escaped, byArrow, byUp, choices()], ['✓Sleep', 'Do nothing', [true, true, 'false'], [true, true, '✓Sleep'], [true, true, '✓Sleep'], []]);
    // The host's power data changing while the menu is open (its answer to whenDoneLook): built again,
    // the shaded entry kept, the focus going back to the control.
    btn.focus();
    btn.dispatchEvent(new MouseEvent('click', { bubbles: true, cancelable: true, detail: 0 }));
    host('sleep', { power: { ...power, shutdown: { offered: true, ready: true } } });
    const refreshed = [!$('#menu').hidden, wd.menu, btn.getAttribute('aria-expanded'), entries().map((e) => e[3]), document.activeElement.textContent];
    key('Escape');
    check('when done: news from the host while the menu is open builds it again: Shut down ready now; the shaded entry and the way back kept',
      [refreshed, document.activeElement === btn], [[true, true, 'true', [false, false, false, true, false], '✓Sleep'], true]);
    host('sleep');
    // A press on the control with its menu open, dragged off it (no click): Enter opens it at once.
    mouse(btn);
    btn.dispatchEvent(new MouseEvent('mousedown', { bubbles: true, cancelable: true, detail: 1 }));
    const closedByPress = $('#menu').hidden;
    btn.focus();
    btn.dispatchEvent(new MouseEvent('click', { bubbles: true, cancelable: true, detail: 0 }));
    check('when done: a press dragged off the control leaves nothing behind: the next Enter opens the menu',
      [closedByPress, !$('#menu').hidden, wd.pressed], [true, true, false]);
    closeMenu(true);
    // A press on the control while its menu is open closes it, as a select's does.
    mouse(btn);
    const opened = !$('#menu').hidden;
    mouse(btn);
    check('when done: a second press on the control closes its menu', [opened, $('#menu').hidden, btn.getAttribute('aria-expanded')], [true, true, 'false']);
    // Another menu taking its place: the control says it's closed.
    mouse(btn);
    showMenu(10, 10, [{ label: 'x', act: () => {} }]);
    check('when done: another menu in its place: the control says closed', [btn.getAttribute('aria-expanded'), wd.menu], ['false', false]);
    closeMenu();
    // A narrow head: an icon, the choice in its name and tooltip; one line at 716 px.
    panel.style.width = '716px';
    updateDlStep();
    const h = $('.downloads-head');
    const narrow = [panel.classList.contains('narrow-head'), shown('#when-done .wd-text'), shown('#when-done .wd-icon'), btn.getAttribute('aria-label'),
      btn.title.includes('Sleep'), h.scrollWidth <= h.clientWidth, getComputedStyle(btn.querySelector('.wd-icon')).color === probe('var(--ok)')];
    panel.style.width = '1250px';
    updateDlStep();
    check('when done: below 900 px an icon (in the set colour), its name and tooltip saying the choice; the head on one line',
      narrow, [true, false, true, 'Then: Sleep', true, true, true]);
    // Every width from the narrowest window's up, with the longest choice set and a running row's
    // summary: nothing spills out of the head and nothing in it wraps onto a second line.
    host('close');
    // The longest summary the head can have (it gives way first, with an ellipsis), shown (no note in its place).
    $('#downloads').classList.remove('noting');
    $('#dl-note').hidden = true;
    $('#dl-summary').textContent = '12 running · 30 queued · 4 paused · 2 uploading';
    const widths = [716, 760, 902, 916, 960, 1000, 1250];
    const heads = widths.map((px) => {
      panel.style.width = `${px}px`;
      updateDlStep();
      const tall = [...h.querySelectorAll('*')].filter((el) => el.getClientRects().length && el.getBoundingClientRect().height > 30)
        .map((el) => el.id || el.className || el.tagName);
      return [px, h.scrollWidth <= h.clientWidth, tall];
    });
    panel.style.width = '1250px';
    updateDlStep();
    renderQueue();
    host('sleep');
    check('when done: the head on one line at every width, "Then: Close grab" set and the longest summary shown', heads, widths.map((px) => [px, true, []]));
    // Refused: why beside the summary, unless the banner says it already (Windows' refusal).
    host('sleep', { error: 'Hibernation is off on this PC.' });
    const noted = [$('#dl-note').hidden, $('#dl-note').textContent];
    showBanner('Windows didn\'t let grab put the PC to sleep: no.');
    $('#dl-note').hidden = true;
    $('#dl-note').textContent = '';
    host('none', { error: 'Windows didn\'t let grab put the PC to sleep: no.' });
    check('when done: a refusal is said beside the summary, once (not again when the banner says it)',
      [noted, $('#dl-note').hidden, $('#when-done-word').textContent], [[false, 'Hibernation is off on this PC.'], true, 'Do nothing']);
    showBanner('');
    $('#downloads').classList.remove('noting');
    $('#dl-note').hidden = true;
    // With no Downloads panel (an empty list) or no room in a narrow head, the banner says it.
    $('#downloads').hidden = true;
    host('none', { error: 'This PC can\'t hibernate.' });
    const hiddenPanel = [$('#banner').hidden, $('#banner').textContent, $('#dl-note').hidden];
    showBanner('');
    $('#downloads').hidden = false;
    panel.style.width = '716px';
    updateDlStep();
    host('none', { error: 'This PC can\'t hibernate.' });
    const narrowNote = [$('#banner').hidden, $('#banner').textContent, $('#dl-note').hidden];
    showBanner('');
    panel.style.width = '1250px';
    updateDlStep();
    check('when done: a refusal with no Downloads panel or in a narrow head is the banner', [hiddenPanel, narrowNote],
      [[false, 'This PC can\'t hibernate.', true], [false, 'This PC can\'t hibernate.', true]]);
    // An action grab doesn't know is Do nothing.
    onWhenDone({ type: 'whenDone', action: 'reboot', power });
    check('when done: an action from the host grab doesn\'t know is Do nothing', [$('#when-done-word').textContent, btn.classList.contains('armed')], ['Do nothing', false]);
    // Choices the PC can't do at all; nothing from the host yet: only Do nothing and Close grab.
    host('none', { power: { ...power, sleep: { offered: false, ready: false, why: 'This PC uses Modern Standby; grab can\'t put it to sleep.' } } });
    mouse(btn);
    const greyed = entries().map((e) => [e[0], e[3], e[4]]);
    closeMenu();
    check('when done: the host\'s reasons for each choice it can\'t make; one it says nothing of is greyed', greyed,
      [['Do nothing', false, ''], ['Close grab', false, ''], ['Sleep', true, 'This PC uses Modern Standby; grab can\'t put it to sleep.'],
        ['Hibernate', true, 'Hibernation is off on this PC.'], ['Shut down', true, 'Someone else is signed in to this PC, so grab won\'t shut it down.']]);
    state.whenDone.power = {};
    mouse(btn);
    const unknown = entries().map((e) => e[3]);
    closeMenu();
    check('when done: no power from the host yet: only Do nothing and Close grab', unknown, [false, false, true, true, true]);

    // The countdown, over an open dialog.
    showModal({ title: 'Already there', html: '<p>keep?</p>', ok: 'Replace', onOk: () => {}, onCancel: () => {} });
    const inDialog = document.activeElement;
    sent.length = 0;
    const countdown = (over = {}) => ({ action: 'sleep', left: 47, of: 60, endsAt: Date.now() + 47000, downloaded: 12, uploaded: 0, failed: 1,
      notes: ['Play is still streaming.', '1 download waits for your answer.'], ...over });
    host('sleep', { countdown: countdown() });
    const ov = $('#when-done-overlay');
    const cancel = $('#wd-cancel');
    const at = cancel.getBoundingClientRect();
    const first = [ov.hidden, $('#wd-title').textContent, $('#wd-counts').textContent, [...$('#wd-notes').children].map((li) => li.textContent),
      $('#wd-going').textContent, $('#wd-now').textContent, cancel.textContent, document.activeElement === cancel, $('#menu').hidden,
      $('#modal').hidden, document.elementFromPoint(at.left + at.width / 2, at.top + at.height / 2) === cancel,
      Number(getComputedStyle(ov).zIndex) > Number(getComputedStyle($('#modal')).zIndex), ov.tagName, $('.wd-box').getAttribute('role'),
      $('.wd-box').getAttribute('aria-modal')];
    check('when done: the countdown over the open dialog (which stays): what the queue came to, the notes, the time, Sleep now and Cancel; Cancel focused',
      first, [false, 'The queue is done', '12 downloaded, 1 failed.', ['Play is still streaming.', '1 download waits for your answer.'],
        'The PC goes to sleep in 0:47.', 'Sleep now', 'Cancel', true, true, false, true, true, 'DIV', 'alertdialog', 'true']);
    check('when done: ... in the theme\'s colours', [getComputedStyle($('.wd-box')).backgroundColor === probe('var(--panel)', 'backgroundColor'),
      getComputedStyle($('#wd-notes')).color === probe('var(--warn)'), getComputedStyle($('.wd-box')).color === probe('var(--text)')], [true, true, true]);
    host('sleep', { countdown: countdown({ left: 46 }) });
    const ticked = [$('#wd-going').textContent, document.activeElement === cancel];
    const tabbed = [key('Tab'), document.activeElement === $('#wd-now')];
    const tabbedBack = [key('Tab', document.activeElement, { shiftKey: true }), document.activeElement === cancel];
    const settingsWas = settings.open;
    key(',', document.activeElement, { ctrlKey: true });
    key('f', document.activeElement, { ctrlKey: true });
    const swallowed = [settings.open === settingsWas, document.activeElement === cancel];
    // A key on a dialog button under it (the dialog took the focus) does nothing there.
    sent.length = 0;
    $('#modal-ok').focus();
    const underKey = [key('Enter', $('#modal-ok')), sent.length, $('#modal').hidden];
    cancel.focus();
    // A press on the backdrop or the box's words keeps the focus on its buttons; on a button it doesn't.
    const press = (el) => {
      const ev = new MouseEvent('mousedown', { bubbles: true, cancelable: true, detail: 1 });
      el.dispatchEvent(ev);
      return ev.defaultPrevented;
    };
    const pressed = [press(ov), press($('.wd-box h2')), press($('#wd-going')), press(cancel), press($('#wd-now'))];
    check('when done: under the countdown a dialog\'s button takes no key; a press outside its buttons keeps the focus on them',
      [underKey, pressed, document.activeElement === cancel], [[true, 0, false], [true, true, true, false, false], true]);
    const escaped2 = key('Escape');
    check('when done: each second the host\'s seconds; Tab between its two buttons; no other key reaches the window; Esc is Cancel and the dialog under it stays',
      [ticked, tabbed, tabbedBack, swallowed, escaped2, sent.map((m) => m.type), $('#modal').hidden, modal !== null],
      [['The PC goes to sleep in 0:46.', true], [true, true], [true, true], [true, true], true, ['whenDoneCancel'], false, true]);
    sent.length = 0;
    $('#wd-now').click();
    cancel.click();
    check('when done: Sleep now sends whenDoneNow, Cancel whenDoneCancel; the overlay waits for the host\'s word',
      [sent.map((m) => m.type), ov.hidden], [['whenDoneNow', 'whenDoneCancel'], false]);
    host('none');
    check('when done: gone with the host\'s word, the focus back in the dialog; the control says Do nothing',
      [ov.hidden, document.activeElement === inDialog, $('#when-done-word').textContent, btn.classList.contains('armed')], [true, true, 'Do nothing', false]);
    closeModal(false);
    // A menu open when it starts goes, and the focus comes back to where the menu was opened from.
    mouse(btn);
    host('sleep', { countdown: countdown() });
    const menuGone = [$('#menu').hidden, wd.menu, document.activeElement === cancel];
    // No dialog under it this time: no key reaches the window either.
    key(',', document.activeElement, { ctrlKey: true });
    key('f', document.activeElement, { ctrlKey: true });
    const swallowedAlone = [settings.open, document.activeElement === cancel];
    host('none');
    check('when done: a menu open as the countdown starts goes; the focus back where it was opened from afterwards',
      [menuGone, document.activeElement === btn], [[true, false, true], true]);
    check('when done: with no dialog under the countdown, Ctrl+, and Ctrl+F still don\'t reach the window', swallowedAlone, [false, true]);
    // The other actions' words; nothing counted; names from the host as text.
    const words = ['close', 'hibernate', 'shutdown'].map((a) => {
      host(a, { countdown: countdown({ action: a, left: 60, downloaded: 0, failed: 0, notes: ['<b>x</b>'] }) });
      return [$('#wd-going').textContent, $('#wd-now').textContent, $('#wd-counts').textContent, shown('#wd-counts'),
        $('#wd-notes').children[0].textContent, $('#wd-notes').children[0].children.length];
    });
    host('none');
    check('when done: Close grab, Hibernate and Shut down in their words; nothing to count, no line; a note as text',
      words, [['grab closes in 1:00.', 'Close now', '', false, '<b>x</b>', 0], ['The PC hibernates in 1:00.', 'Hibernate now', '', false, '<b>x</b>', 0],
        ['The PC shuts down in 1:00.', 'Shut down now', '', false, '<b>x</b>', 0]]);
    host('sleep', { countdown: countdown({ uploaded: 2, notes: [] }) });
    const withUploads = [$('#wd-counts').textContent, shown('#wd-notes')];
    host('none');
    check('when done: uploads counted; no notes, no list', withUploads, ['12 downloaded, 2 uploaded, 1 failed.', false]);
    // A page loaded again during a countdown: init's whenDone, the message's object, shows it.
    onInit({ type: 'init', version: '0.0.0', remotes: state.remotes, remote: state.remote, destinations: {}, theme: state.theme,
      connection: { connectTimeout: null, ioTimeout: null, retries: null, nameReplace: null,
        builtin: { connectTimeout: 30, ioTimeout: 30, retries: 6, maxRetries: 30, proxyConnect: 120 },
        autoRetry: { on: false, times: 3, minutes: 5 } }, keepAwake: false, queueEndCountdown: 90, power,
      whenDone: { action: 'hibernate', power, countdown: countdown({ action: 'hibernate', left: 12 }) } });
    const reloaded = [ov.hidden, $('#wd-going').textContent, $('#when-done-word').textContent, document.activeElement === cancel];
    host('none');
    check('when done: init\'s whenDone during a countdown shows it', reloaded, [false, 'The PC hibernates in 0:12.', 'Hibernate', true]);

    // Settings → Transfers → Sleep → Keep the PC awake (decision 8).
    settings.asked.clear();
    openSettings(false, 'transfers');
    const status = () => $('#settings-status').textContent;
    const quiet = () => { clearTimeout(settings.savedTimer); settings.saved = null; renderStatus(); };
    quiet();
    const flat = (sel) => $(sel).textContent.replace(/\s+/g, ' ').trim();
    check('keep awake: a switch of its own under Sleep, as init says, in plain words',
      [$('#keep-awake-on').checked, $('#keep-awake-on').getAttribute('role'), $('#keep-awake-panel').tagName,
        $('#keep-awake-panel').classList.contains('setting'), flat('#keep-awake-panel .section-title'), flat('#keep-awake-panel .switch'),
        $('#keep-awake-on').tabIndex],
      [false, 'switch', 'SECTION', true, 'Sleep', 'Keep the PC awake while grab downloads or uploads', 0]);
    check('keep awake: the hint: what keeps it awake (the queue-end countdown too), idle sleep only, the screen, the lid and Start',
      ['(a download, an upload, a finished download it moves to its folder, the countdown when the queue ends)',
        'Windows doesn\'t put the PC to sleep for being idle', 'so a download isn\'t cut in the middle and the countdown runs to its end.',
        'The screen can still turn off', 'the lid, the power button and Start → Sleep'].map((w) => flat('#keep-awake-hint').includes(w)),
      [true, true, true, true, true]);
    sent.length = 0;
    $('#keep-awake-on').click();
    const asked = [sent.map((m) => JSON.stringify(m)), status()];
    onSetting({ type: 'setting', key: 'keepAwake', value: true, token: conn.token });
    check('keep awake: the switch sends setSetting keepAwake; "✓ Saved" only with the backend\'s answer',
      [asked, status(), $('#keep-awake-on').checked], [[[JSON.stringify({ type: 'setSetting', key: 'keepAwake', value: true, token: conn.token })], ''], '✓ Saved', true]);
    quiet();
    $('#keep-awake-on').click();
    onSetting({ type: 'setting', key: 'keepAwake', value: true, token: conn.token, error: 'C:\\x\\gui.json: Access is denied.' });
    check('keep awake: refused: what grab holds, and Not saved', [$('#keep-awake-on').checked, status()], [true, 'Not saved: C:\\x\\gui.json: Access is denied.']);
    quiet();
    check('keep awake: Find a setting reaches it by its words',
      [['sleep', 'awake', 'standby', 'lid', 'battery', 'hibernate'].map((w) => (findSettings(w)[0] || {}).id), findSettings('lid').length],
      [['keep-awake-panel', 'keep-awake-panel', 'keep-awake-panel', 'keep-awake-panel', 'keep-awake-panel', 'keep-awake-panel'], 1]);
    // Find's outline (2 px, drawn inside) has room around the switch and the hint.
    const ka = getComputedStyle($('#keep-awake-panel'));
    check('keep awake: room inside it for Find\'s outline', ['paddingTop', 'paddingLeft', 'paddingBottom'].every((k) => parseFloat(ka[k]) >= 4), true);
    revealSetting('keep-awake-panel');
    check('keep awake: a match opens Transfers with the focus on the switch', [settings.page, document.activeElement === $('#keep-awake-on')],
      ['transfers', true]);
    clearTimeout(settings.foundTimer);
    $('#keep-awake-panel').classList.remove('found');

    // Settings → Transfers → When the queue ends → Countdown before grab acts (gui.json's
    // queueEndCountdown, 10 to 300 s, 60 at first): a number saved on Enter or leaving its box, as
    // Connection's (the speed limits' rule): the pending look, why under it, Esc, "Saved" only with
    // the backend's answer; init's value; the countdown's words at 10 s and 5 minutes; Find.
    {
      const cd = $('#queue-end-countdown');
      const cdPress = (k) => {
        const ev = new KeyboardEvent('keydown', { key: k, bubbles: true, cancelable: true });
        cd.dispatchEvent(ev);
        return ev.defaultPrevented;
      };
      const cdType = (text) => {
        cd.focus();
        cd.value = text;
        cd.dispatchEvent(new Event('input', { bubbles: true }));
      };
      const cdWhy = () => [$('#queue-end-countdown-why').hidden, $('#queue-end-countdown-why').textContent, cd.getAttribute('aria-invalid')];
      const cdSent = () => sent.filter((m) => m.type === 'setSetting').map((m) => [m.key, m.value]);
      const pending = () => $('#queue-end-countdown-set').classList.contains('pending');
      const refusal = 'Type a whole number of seconds from 10 to 300 (5 minutes).';
      // init's value (onInit above: 90) is in the box already.
      check('countdown setting: its own line after Keep the PC awake, under "When the queue ends": a labelled box with seconds, init\'s value in it',
        [$('#keep-awake-panel').nextElementSibling === $('#queue-end-panel'), $('#queue-end-panel').classList.contains('setting'),
          flat('#queue-end-panel .section-title'), flat('#queue-end-panel label'), $('#queue-end-panel label').htmlFor, cd.value,
          flat('#queue-end-countdown-set .unit'), cd.getAttribute('inputmode'), cd.getAttribute('aria-describedby'), $('#queue-end-panel .num-default')],
        [true, true, 'When the queue ends', 'Countdown before grab acts', 'queue-end-countdown', '90', 'seconds', 'numeric',
          'queue-end-countdown-why queue-end-hint', null]);
      check('countdown setting: the hint: the four actions, --then, a countdown going kept, idle sleep only with Keep the PC awake off, the range and the default',
        ['Close grab, Sleep, Hibernate or Shut down', 'the grab command\'s --then waits as long too', 'A countdown already going keeps its length',
          'With Keep the PC awake off, Windows may put the PC to sleep for being idle before the countdown ends, and then grab does nothing when it wakes.',
          '10 to 300 seconds (5 minutes).', 'Default: 60 s.', '3600', 'an hour'].map((w) => flat('#queue-end-hint').includes(w)),
        [true, true, true, true, true, true, false, false]);
      // Enter sets; "Saved" only with the backend's answer.
      quiet();
      sent.length = 0;
      cdType('12');
      const typed = [pending(), cdSent()];
      const entered = cdPress('Enter');
      const asked = [sent.map((m) => JSON.stringify(m)), status()];
      onSetting({ type: 'setting', key: 'queueEndCountdown', value: 12, token: conn.token });
      check('countdown setting: typing edits only (the pending look); Enter sends setSetting queueEndCountdown; "✓ Saved" with the answer',
        [typed, entered, asked, status(), cd.value, pending(), conn.queueEnd.queueEndCountdown],
        [[true, []], true, [[JSON.stringify({ type: 'setSetting', key: 'queueEndCountdown', value: 12, token: conn.token })], ''], '✓ Saved', '12', false, 12]);
      quiet();
      // Leaving the box sets too; the ends of the range are taken.
      sent.length = 0;
      cdType('45');
      cd.blur();
      const away = cdSent();
      onSetting({ type: 'setting', key: 'queueEndCountdown', value: 45, token: conn.token });
      cdType('10');
      cdPress('Enter');
      cdType('300');
      cdPress('Enter');
      cd.blur();
      check('countdown setting: leaving the box sets it; 10 and 300 (5 minutes) are taken', [away, cdSent(), status()],
        [[['queueEndCountdown', 45]], [['queueEndCountdown', 45], ['queueEndCountdown', 10], ['queueEndCountdown', 300]], '✓ Saved']);
      onSetting({ type: 'setting', key: 'queueEndCountdown', value: 45, token: conn.token });
      quiet();
      // A value it can't take: why under the box, nothing sent, the held value back.
      const refused = ['5', '301', '3600', '3601', '0', '-10', '12.5', 'abc', ''].map((text) => {
        sent.length = 0;
        cdType(text);
        const pend = pending();
        cdPress('Enter');
        const r = [text, pend, cdWhy(), cdSent().length, cd.value, conn.queueEnd.queueEndCountdown];
        showNumWhy(connNum('queue-end-countdown'), '');
        return r;
      });
      check('countdown setting: 5, 301, 3600 and the like say why under the box and send nothing; the held value stays',
        refused, ['5', '301', '3600', '3601', '0', '-10', '12.5', 'abc', ''].map((text) => [text, false, [false, refusal, 'true'], 0, '45', 45]));
      // The most, typed in the box's own words: 5 minutes, and a second more refused.
      check('countdown setting: its range is 10 to 300 seconds', [connNum('queue-end-countdown').least, connNum('queue-end-countdown').most,
        numValue(connNum('queue-end-countdown'), '300').value, numValue(connNum('queue-end-countdown'), '301').why], [10, 300, 300, refusal]);
      sent.length = 0;
      cdType('9');
      cd.blur();
      const awayRefused = [cdWhy(), cdSent().length, cd.value];
      showNumWhy(connNum('queue-end-countdown'), '');
      check('countdown setting: one it can\'t take left by a click elsewhere says why too, and sends nothing', awayRefused, [[false, refusal, 'true'], 0, '45']);
      // Esc: the held value back, nothing sent, Settings stays open.
      sent.length = 0;
      cdType('30');
      const escaped = cdPress('Escape');
      const afterEsc = [cd.value, pending(), cdSent().length, settings.open, $('#queue-end-countdown-why').hidden];
      cd.blur();
      check('countdown setting: Esc puts the held value back, sends nothing and leaves Settings open; leaving the box then sends nothing',
        [escaped, afterEsc, cdSent().length], [true, ['45', false, 0, true, true], 0]);
      // The backend's refusal to write gui.json: Not saved, the value grab holds in the box.
      cdType('20');
      cdPress('Enter');
      onSetting({ type: 'setting', key: 'queueEndCountdown', value: 20, token: conn.token, error: 'C:\\x\\gui.json: Access is denied.' });
      const notWritten = [cd.value, status()];
      quiet();
      // The host refusing the value: the one it holds back in the box.
      cdType('25');
      cdPress('Enter');
      onSetting({ type: 'setting', key: 'queueEndCountdown', value: 20, token: conn.token, error: 'a whole number of seconds from 10 to 300 (5 minutes)' });
      check('countdown setting: not written, or refused by the host: what grab holds in the box, and Not saved',
        [notWritten, cd.value, conn.queueEnd.queueEndCountdown, status()],
        [['20', 'Not saved: C:\\x\\gui.json: Access is denied.'], '20', 20, 'Not saved: a whole number of seconds from 10 to 300 (5 minutes)']);
      quiet();
      cd.blur();
      // init's value, only a whole number.
      takeQueueEnd({ queueEndCountdown: '30' });
      const kept = cd.value;
      takeQueueEnd({ queueEndCountdown: 300 });
      check('countdown setting: init\'s value shows; one that isn\'t a whole number is left out', [kept, cd.value], ['20', '300']);
      // The countdown itself at the ends of the range, in the window's time style.
      const ends = [10, 300].map((s) => {
        host('sleep', { countdown: countdown({ left: s, of: s, endsAt: Date.now() + s * 1000 }) });
        return $('#wd-going').textContent;
      });
      host('none');
      check('countdown setting: the countdown at 10 s and at 5 minutes: "0:10", "5:00"', ends,
        ['The PC goes to sleep in 0:10.', 'The PC goes to sleep in 5:00.']);
      // Find a setting.
      const found = (text) => findSettings(text).map((s) => s.id);
      // "countdown" lists Keep the PC awake second: its hint says it keeps the PC awake through one.
      check('countdown setting: Find reaches it by countdown, wait, delay, timer, shut down, sleep, hibernate, close and --then',
        [found('countdown')[0], ...['wait', 'delay', 'timer', 'shut down', 'sleep', 'hibernate', 'close grab', '--then', 'seconds'].map((w) => found(w).includes('queue-end-panel')),
          found('sleep')[0], found('countdown')],
        ['queue-end-panel', true, true, true, true, true, true, true, true, true, 'keep-awake-panel', ['queue-end-panel', 'keep-awake-panel']]);
      revealSetting('queue-end-panel');
      check('countdown setting: a match opens Transfers with the focus in the box', [settings.page, document.activeElement === cd], ['transfers', true]);
      clearTimeout(settings.foundTimer);
      $('#queue-end-panel').classList.remove('found');
      cd.blur();
      takeQueueEnd({ queueEndCountdown: 60 });
      sent.length = 0;
    }

    // For run_page_test.ps1's real-input pass: the countdown box with real clicks and keys (Enter, a
    // click elsewhere, Esc, Find). setup() opens Settings → Transfers with 60 held and says where the
    // box, a plain place beside it (the page's title) and Find are; read() what the box and the page
    // show and what was sent since; answer(v) the host's word; verdict() the PASS/FAIL line.
    window.cdTest = {
      setup() {
        const done = $('#test-out');
        if (done) done.hidden = true;
        if (!$('#when-done-overlay').hidden) host('none');
        closeMenu();
        if (!settings.open) openSettings(false, 'transfers');
        showSettingsPage('transfers');
        takeQueueEnd({ queueEndCountdown: 60 });
        showNumWhy(connNum('queue-end-countdown'), '');
        $('#queue-end-panel').scrollIntoView({ block: 'center' });
        sent.length = 0;
        const mid = (el) => {
          const r = el.getBoundingClientRect();
          return [Math.round(r.left + r.width / 2), Math.round(r.top + r.height / 2)];
        };
        const title = $('#queue-end-panel .section-title');
        return { box: mid($('#queue-end-countdown')), away: mid(title), find: mid($('#find-setting')) };
      },
      read() {
        const why = $('#queue-end-countdown-why');
        return JSON.stringify({
          value: $('#queue-end-countdown').value,
          why: why.hidden ? '' : why.textContent,
          sent: sent.filter((m) => m.type === 'setSetting').map((m) => [m.key, m.value]),
          focus: document.activeElement ? document.activeElement.id : '',
          open: settings.open,
          page: settings.page,
          found: [...$('#find-list').querySelectorAll('.opt')].map((o) => o.textContent),
        });
      },
      answer(v) {
        onSetting({ type: 'setting', key: 'queueEndCountdown', value: v, token: conn.token });
        showNumWhy(connNum('queue-end-countdown'), '');
        sent.length = 0;
        return true;
      },
      // `want`: the fields of read() to compare, as they should be now.
      verdict(name, want) {
        const now = JSON.parse(this.read());
        const got = Object.fromEntries(Object.keys(want).map((k) => [k, now[k]]));
        const ok = JSON.stringify(got) === JSON.stringify(want);
        return `${ok ? 'PASS' : 'FAIL'} countdown setting real input: ${name}${ok ? '' : `: got ${JSON.stringify(got)}, want ${JSON.stringify(want)}`}`;
      },
      end() {
        clearTimeout(settings.foundTimer);
        $('#queue-end-panel').classList.remove('found');
        if (document.activeElement) document.activeElement.blur();
        if (settings.open) closeSettings();
        sent.length = 0;
        return true;
      },
    };
    closeSettings();

    // The speed limits' boxes take a theme's colours at once (a fade of their own showed the light
    // theme's white in dark mode).
    const limitBox = $('#limit-value');
    const disabledWas = limitBox.disabled;
    $('#limit-box').classList.remove('set', 'pending');
    limitBox.disabled = false;
    const root = document.documentElement.style;
    root.setProperty('--input', 'rgb(1, 2, 3)');
    root.setProperty('--line', 'rgb(4, 5, 6)');
    await frame();
    await frame();
    const seen = (e) => {
      for (let x = e; x; x = x.parentElement) {
        const bg = getComputedStyle(x).backgroundColor;
        if (bg !== 'rgba(0, 0, 0, 0)') return bg;
      }
      return '';
    };
    const themed = [seen(limitBox), getComputedStyle(limitBox).borderTopColor];
    limitBox.disabled = true;
    const dimmed = getComputedStyle($('#limit-box')).backgroundColor === probe('color-mix(in srgb, rgb(1, 2, 3) 50%, transparent)', 'backgroundColor');
    root.removeProperty('--input');
    root.removeProperty('--line');
    limitBox.disabled = disabledWas;
    check('limits: the MiB/s boxes in the theme\'s colours at once, a greyed one dimmed', [themed, dimmed], [['rgb(1, 2, 3)', 'rgb(4, 5, 6)'], true]);

    state.queue = queueWas;
    renderQueue();
    sent.length = 0;
  }

  // ---- When done per download (AFTER-DOWNLOAD.md section 9, chunk 7b): the rows' submenu, the row --
  // The "When done" submenu in the Downloads row menu for unfinished downloads (one row or several, the
  // checks for all, some or none, one setAfter per change, Move to… through the folder picker, Don't
  // move); its keys and pointer; the row's tooltip line; the Move's word, bar, slots and message rows on a
  // finished download; the head's counts and buttons; the filter and sort; the move's question; the
  // host's afterSet answer; names as text.
  {
    const queueWas = state.queue;
    const showWas = dl.show;
    const wait = (ms) => new Promise((r) => setTimeout(r, ms));
    const none = { open: false, show: false, moveTo: null };
    const down = (id, status, after = none, over = {}) => file(id, { status, bytes: status === 'done' ? 100 : 40, total: 100, after, ...over });
    const labelsOf = (items) => items.filter((m) => m && m.label).map((m) => m.label);
    const isSub = (m) => !!m && typeof m === 'object' && Array.isArray(m.sub); // '-'.sub is String.prototype.sub
    const subOf = (items) => (items.find(isSub) || {}).sub || [];
    const subView = (items) => subOf(items).map((m) => [m.label, m.check === undefined ? null : m.check]);
    const sentNow = () => sent.map((m) => JSON.stringify(m));
    const key = (k, target = document.activeElement, mods = {}) => {
      const ev = new KeyboardEvent('keydown', { key: k, bubbles: true, cancelable: true, ...mods });
      target.dispatchEvent(ev);
      return ev.defaultPrevented;
    };
    const click = (el, detail = 1) => el.dispatchEvent(new MouseEvent('click', { bubbles: true, cancelable: true, detail }));
    const hover = (el) => el.dispatchEvent(new PointerEvent('pointermove', { bubbles: true, cancelable: true }));
    const btnOf = (sel, label) => [...$(sel).querySelectorAll('button')].find((b) => b.querySelector('.text').textContent === label);
    const shadedIn = (sel) => (document.activeElement && document.activeElement.closest(sel) && document.activeElement.matches('button')
      ? document.activeElement.querySelector('.text').textContent : null);
    const domEntries = (sel) => [...$(sel).querySelectorAll('button')].map((b) =>
      [b.querySelector('.text').textContent, b.getAttribute('role'), b.getAttribute('aria-checked'), b.querySelector('.check').textContent]);
    panel.style.width = '1250px';
    dl.show = 'all';
    // ↓ on the menu until `label` is shaded (at most 30 keys).
    const keyTo = (label) => { for (let k = 0; k < 30 && shadedIn('#menu') !== label; k++) key('ArrowDown'); };

    // One running download: the entry after Cancel, its three checkable items, none on.
    const running = down(701, 'running');
    state.queue = [running];
    renderQueue();
    const one = downloadsMenu([running]);
    check('row when done: one running download: the entry after Cancel, the exact menu',
      labelsOf(one), ['Pause', 'Cancel', 'When done', 'High', 'Normal', 'Low', 'Show in folder', 'Copy path']);
    check('row when done: its submenu: Open, Move to…, Show in Explorer, each a checkbox, none on',
      subView(one), [['Open', false], ['Move to…', false], ['Show in Explorer', false]]);
    sent.length = 0;
    subOf(one)[0]?.act();
    subOf(one)[2]?.act();
    check('row when done: a choice sends one setAfter for the row; the page waits for the host (the row unchanged)',
      [sentNow(), running.after.open, running.after.show],
      [[JSON.stringify({ type: 'setAfter', ids: [701], what: 'open', value: true }), JSON.stringify({ type: 'setAfter', ids: [701], what: 'show', value: true })], false, false]);

    // No submenu on finished rows, cancelled or skipped ones, nor uploads.
    const up = { ...down(702, 'running'), dir: 'up', source: 'C:\\x\\a.bin', into: '/tmp', after: undefined };
    check('row when done: none on a finished, cancelled or skipped download, nor an upload',
      [down(703, 'done'), down(704, 'cancelled'), down(705, 'skipped'), up].map((q) => labelsOf(downloadsMenu([q])).filter((l) => l.startsWith('When done'))),
      [[], [], [], []]);

    // Several rows (decision 5): 4 of 6 take it; the checks for all, some or none.
    const six = [
      down(711, 'queued', { open: true, show: true, moveTo: 'E:\\Series' }),
      down(712, 'running', { open: true, show: false, moveTo: null }),
      down(713, 'paused', { open: true, show: true, moveTo: 'E:\\Series' }),
      down(714, 'failed', { open: true, show: false, moveTo: null }),
      down(715, 'done', { open: false, show: false, moveTo: null }),
      { ...down(716, 'queued'), dir: 'up', source: 'C:\\x\\b.bin', into: '/tmp', after: undefined },
    ];
    state.queue = six;
    renderQueue();
    const many = downloadsMenu(six);
    check('row when done: several rows: "When done (4 of 6)", its tooltip naming who is left out',
      [labelsOf(many).find((l) => l.startsWith('When done')), many.find(isSub).tip],
      ['When done (4 of 6)', 'For the 4 still to finish: uploads and finished rows are left out']);
    check('row when done: several rows: on for all checked, for some a dash, the folder named',
      subView(many), [['Open', true], ['Move to E:\\Series', 'mixed'], ['Don’t move', null], ['Show in Explorer', 'mixed']]);
    sent.length = 0;
    subOf(many).find((m) => m.label === 'Open')?.act();
    subOf(many).find((m) => m.label === 'Show in Explorer')?.act();
    subOf(many).find((m) => m.label === 'Don’t move')?.act();
    check('row when done: a checked item off for all, a dash on for all, Don\'t move clears all: one setAfter each, the 4 ids only',
      sentNow(), [JSON.stringify({ type: 'setAfter', ids: [711, 712, 713, 714], what: 'open', value: false }),
        JSON.stringify({ type: 'setAfter', ids: [711, 712, 713, 714], what: 'show', value: true }),
        JSON.stringify({ type: 'setAfter', ids: [711, 712, 713, 714], what: 'moveTo', value: null })]);
    // Move to… asks for one folder (grab's picker, never a native <select>) and sets it on all.
    sent.length = 0;
    subOf(many).find((m) => m.label.startsWith('Move to'))?.act();
    const asked = sentNow();
    onFolderPicked({ type: 'folderPicked', purpose: 'moveTo', path: 'F:\\Films' });
    onFolderPicked({ type: 'folderPicked', purpose: 'moveTo', path: 'F:\\Other' }); // a second answer with nothing asked
    check('row when done: Move to… opens the folder picker at the rows\' folder; its answer sets it on all of them, once',
      [asked, sentNow().slice(1)], [[JSON.stringify({ type: 'pickFolder', current: 'E:\\Series', purpose: 'moveTo' })],
        [JSON.stringify({ type: 'setAfter', ids: [711, 712, 713, 714], what: 'moveTo', value: 'F:\\Films' })]]);
    // Every row moving, to two folders; all of them Open-less: none checked.
    const two = [down(721, 'queued', { open: false, show: false, moveTo: 'E:\\Series' }), down(722, 'paused', { open: false, show: false, moveTo: 'F:\\Films' })];
    check('row when done: two folders: "Move to (2 folders)", checked for all, the folders in its tooltip; nothing on: empty checks',
      [subView(downloadsMenu(two)), subOf(downloadsMenu(two))[1].tip],
      [[['Open', false], ['Move to (2 folders)', true], ['Don’t move', null], ['Show in Explorer', false]], 'E:\\Series\nF:\\Films\nChoose another folder']);
    sent.length = 0;
    subOf(downloadsMenu(two))[1]?.act();
    check('row when done: two folders: the picker starts at the first row\'s Save to', sentNow(),
      [JSON.stringify({ type: 'pickFolder', current: 'C:\\D', purpose: 'moveTo' })]);
    const long = 'E:\\Videos\\Series\\Some very long folder name here\\Season 1';
    check('row when done: a long folder cut in the middle, whole in the tooltip',
      [subOf(downloadsMenu([down(723, 'queued', { open: false, show: false, moveTo: long })]))[1].label,
        subOf(downloadsMenu([down(723, 'queued', { open: false, show: false, moveTo: long })]))[1].tip],
      [`Move to ${cutMiddle(long, MOVE_LABEL_MAX)}`, `${long}\nChoose another folder`]);

    // The menu as drawn: the entry opens its submenu beside it; checkboxes with ✓, a dash or nothing.
    state.queue = six;
    renderQueue();
    showMenu(100, 100, downloadsMenu(six));
    const parent = btnOf('#menu', 'When done (4 of 6)');
    const parentLook = [parent.getAttribute('aria-haspopup'), parent.getAttribute('aria-expanded'), parent.querySelector('.sub-arrow') !== null,
      parent.title, $('#submenu').hidden];
    click(parent);
    const opened = [$('#submenu').hidden, parent.getAttribute('aria-expanded'), parent.classList.contains('open'), shadedIn('#submenu'),
      $('#submenu').getAttribute('aria-label'), domEntries('#submenu')];
    const sr = $('#submenu').getBoundingClientRect();
    const mr = $('#menu').getBoundingClientRect();
    const pr = parent.getBoundingClientRect();
    check('row when done: drawn: the entry a menu button with ›, closed; a click opens the submenu beside it, nothing in it shaded; ✓, a dash, nothing',
      [parentLook, opened, Math.abs(sr.left - (mr.right - 2)) < 1, Math.abs(sr.top - (pr.top - 5)) < 1],
      [['menu', 'false', true, 'For the 4 still to finish: uploads and finished rows are left out', true],
        [false, 'true', true, null, 'When done (4 of 6)',
          [['Open', 'menuitemcheckbox', 'true', '✓'], ['Move to E:\\Series', 'menuitemcheckbox', 'mixed', '–'], ['Don’t move', 'menuitem', null, ''],
            ['Show in Explorer', 'menuitemcheckbox', 'mixed', '–']]], true, true]);
    // The pointer: in the submenu its entries shade; a click acts and closes both.
    hover(btnOf('#submenu', 'Show in Explorer'));
    const shadedSub = shadedIn('#submenu');
    sent.length = 0;
    click(btnOf('#submenu', 'Show in Explorer'));
    check('row when done: the pointer shades a submenu entry; its click sends setAfter and closes both menus',
      [shadedSub, sentNow(), $('#menu').hidden, $('#submenu').hidden],
      ['Show in Explorer', [JSON.stringify({ type: 'setAfter', ids: [711, 712, 713, 714], what: 'show', value: true })], true, true]);
    // Resting on the entry opens it; on another entry it closes a moment later, unless the pointer went into it.
    showMenu(100, 100, downloadsMenu(six));
    hover(btnOf('#menu', 'When done (4 of 6)'));
    const beforeOpen = $('#submenu').hidden;
    await wait(SUB_OPEN_MS + 80);
    const afterRest = $('#submenu').hidden;
    hover(btnOf('#menu', 'Cancel 5'));
    if ($('#submenu').querySelector('button')) hover($('#submenu').querySelector('button'));
    await wait(SUB_CLOSE_MS + 80);
    const keptByInside = $('#submenu').hidden;
    hover(btnOf('#menu', 'Cancel 5'));
    await wait(SUB_CLOSE_MS + 80);
    const closedByOther = [$('#submenu').hidden, btnOf('#menu', 'When done (4 of 6)').getAttribute('aria-expanded'), $('#menu').hidden];
    closeMenu();
    check('row when done: resting on the entry opens it; another entry closes it a moment later, unless the pointer went into it',
      [beforeOpen, afterRest, keptByInside, closedByOther], [true, false, false, [true, 'false', false]]);
    // The keys: → or Enter on the entry opens it with its first entry shaded; ↓ moves; ← or Esc go back to
    // the entry; Enter on an item acts and closes both, the focus back where it was.
    const before = document.activeElement;
    showMenu(100, 100, downloadsMenu(six), true);
    keyTo('When done (4 of 6)');
    key('ArrowRight');
    const byRight = [$('#submenu').hidden, shadedIn('#submenu')];
    key('ArrowDown');
    const down1 = shadedIn('#submenu');
    key('ArrowLeft');
    const back = [$('#submenu').hidden, shadedIn('#menu'), $('#menu').hidden];
    click(document.activeElement, 0); // Enter: a click without a pointer
    const byEnter = [$('#submenu').hidden, shadedIn('#submenu')];
    const esc = key('Escape');
    const escBack = [esc, $('#submenu').hidden, shadedIn('#menu'), $('#menu').hidden];
    key('ArrowRight');
    key('End');
    const end = shadedIn('#submenu');
    sent.length = 0;
    click(document.activeElement, 0);
    check('row when done: by the keys: → and Enter open it on its first entry, ↓ and End move, ← and Esc go back to the entry, Enter acts and closes both',
      [byRight, down1, back, byEnter, escBack, end, sentNow(), $('#menu').hidden, $('#submenu').hidden, document.activeElement === before],
      [[false, 'Open'], 'Move to E:\\Series', [true, 'When done (4 of 6)', false], [false, 'Open'], [true, true, 'When done (4 of 6)', false],
        'Show in Explorer', [JSON.stringify({ type: 'setAfter', ids: [711, 712, 713, 714], what: 'show', value: true })], true, true, true]);
    showMenu(100, 100, downloadsMenu(six), true);
    keyTo('When done (4 of 6)');
    key('ArrowRight');
    key('Tab');
    check('row when done: Tab in the submenu closes both', [$('#menu').hidden, $('#submenu').hidden], [true, true]);
    // A mousedown outside closes both; inside the submenu it doesn't.
    showMenu(100, 100, downloadsMenu(six));
    click(btnOf('#menu', 'When done (4 of 6)'));
    $('#submenu').querySelector('button').dispatchEvent(new MouseEvent('mousedown', { bubbles: true, cancelable: true }));
    const inside = [$('#menu').hidden, $('#submenu').hidden];
    document.body.dispatchEvent(new MouseEvent('mousedown', { bubbles: true, cancelable: true }));
    check('row when done: a press in the submenu keeps it; one outside closes both', [inside, $('#menu').hidden, $('#submenu').hidden], [[false, false], true, true]);
    // A folder named like markup is text, never an element.
    const bad = '<img src=x onerror="window.__afterXss=1">';
    showMenu(100, 100, downloadsMenu([down(731, 'queued', { open: false, show: false, moveTo: `E:\\${bad}` })]));
    click(btnOf('#menu', 'When done'));
    const named = [$('#submenu').querySelector('img') === null, btnOf('#submenu', `Move to ${cutMiddle(`E:\\${bad}`, MOVE_LABEL_MAX)}`) !== undefined];
    closeMenu();
    check('row when done: a folder\'s name is text in the submenu', named, [true, true]);
    // Light and dark: the menus' own tokens (an open entry shaded as a hovered one; the submenu over the menu).
    showMenu(100, 100, downloadsMenu(six));
    click(btnOf('#menu', 'When done (4 of 6)'));
    const openBg = getComputedStyle(btnOf('#menu', 'When done (4 of 6)')).backgroundColor;
    const hoverBg = (() => { const p = document.createElement('span'); p.style.backgroundColor = 'var(--hover)'; document.body.append(p); const c = getComputedStyle(p).backgroundColor; p.remove(); return c; })();
    const plainBg = getComputedStyle(btnOf('#menu', 'Cancel 5')).backgroundColor;
    check('row when done: the open entry shaded with --hover, the others not until hovered; the submenu over the menu',
      [openBg === hoverBg, plainBg === 'rgba(0, 0, 0, 0)', Number(getComputedStyle($('#submenu')).zIndex) > Number(getComputedStyle($('#menu')).zIndex)],
      [true, true, true]);
    closeMenu();

    // The row's tooltip: what it does when done, in the order it runs.
    check('row when done: the row\'s tooltip line: move, open, show in Explorer; none without a choice',
      [dlView(down(741, 'running', { open: true, show: true, moveTo: 'E:\\Series' })).statusTip.split('\n').pop(),
        dlView(down(742, 'queued', { open: true, show: false, moveTo: null })).statusTip.split('\n').pop(),
        dlView(down(743, 'running')).statusTip.includes('When done')],
      ['When done: move to E:\\Series, open, show in Explorer', 'When done: open', false]);

    // The Move on a finished download: word, bar, slots, look, tooltip, message rows.
    const mv = (state, over = {}, after = {}) => down(750, 'done', { open: true, show: false, moveTo: 'E:\\Series', state, ...after }, over);
    const look = (q) => { const v = dlView(q); return [v.word, v.wordCls, v.statusCls, v.cls, v.frac, v.pct, v.slots.map((s) => (s ? s[0] : null)), v.count]; };
    check('row when done: waiting for its turn: "Waiting to move", the download\'s full bar, Pause and Cancel',
      look(mv('turn')), ['Waiting to move', '', 'wide', 'st-done', 1, '100%', ['pause', 'cancel'], '']);
    check('row when done: moving: "Moving 45%", its own bar, the running look, Pause and Cancel',
      look(mv('moving', {}, { done: 45, total: 100 })), ['Moving 45%', '', 'wide', 'st-running', 0.45, '45%', ['pause', 'cancel'], '']);
    state.queue = [folder({ id: 757, status: 'done', bytes: 4000, after: { open: false, show: false, moveTo: 'E:\\Series', state: 'moving', done: 1, total: 4 } }),
      folder({ id: 758 }), down(759, 'done', { open: false, show: false, moveTo: 'E:\\a\u202Eb', state: 'moved', to: 'E:\\a\u202Eb\\x759.bin' })];
    renderQueue();
    await frame();
    const countShown = (id) => getComputedStyle($(`.dl-row[data-key="d${id}"] .dl-count`)).display !== 'none';
    const cell = (id) => $(`.dl-row[data-key="d${id}"] .c-status`);
    check('row when done: drawn: a Move\'s words take the count\'s place (a folder\'s n/m hidden); a bidi control in a folder\'s name shown as a mark',
      [countShown(757), countShown(758), cell(757).classList.contains('wide'), cell(757).querySelector('.dl-word').textContent,
        cell(759).querySelector('.dl-word').textContent, cell(759).title.split('\n')[0]],
      [false, true, true, 'Moving 25%', 'Moved to E:\\a⟨U+202E⟩b', 'Moved to E:\\a⟨U+202E⟩b\\x759.bin']);
    check('row when done: moving, its tooltip: where to, how much, then the download\'s lines and the When done line',
      dlView(mv('moving', { check: 'ok', note: 'checksum verified (MD5)' }, { done: 47185920, total: 104857600 })).statusTip.split('\n'),
      [`Moving to E:\\Series: ${fmtSize(47185920)} of ${fmtSize(104857600)}`, 'checksum verified (MD5)', 'When done: move to E:\\Series, open']);
    check('row when done: paused: "Move paused", Resume and Cancel; after a restart its tooltip says so',
      [look(mv('paused')), dlView(mv('paused', {}, { restart: true })).statusTip.split('\n').slice(0, 2)],
      [['Move paused', '', 'wide', 'st-paused', 1, '100%', ['resume', 'cancel'], ''],
        ['Move to E:\\Series paused', 'It was waiting or moving when grab closed. Resume moves it.']]);
    const moved = mv('moved', { local: 'E:\\Series\\x750.bin' }, { to: 'E:\\Series\\x750.bin' });
    check('row when done: moved: "Moved to E:\\Series", the new folder under the name, Show',
      [look(moved), dlView(moved).dest, dlView(moved).statusTip.split('\n')[0], dlView(moved).nameTip.split('\n')[1]],
      [['Moved to E:\\Series', '', 'wide', 'st-done', 1, '100%', ['show', null], ''], '→ E:\\Series', 'Moved to E:\\Series\\x750.bin', '→ E:\\Series\\x750.bin']);
    const notMoved = mv('notMoved', {}, { error: 'Not moved: E:\\Series isn\'t there.' });
    check('row when done: not moved: "Not moved" in the warning colour, why in a message row, Show',
      [look(notMoved), dlMessages(notMoved), msgView(notMoved, { what: 'after' })],
      [['Not moved', 'warn', 'wide', 'st-done', 1, '100%', ['show', null], ''], ['after'], { msg: 'Not moved: E:\\Series isn\'t there.', cls: 'm-warn' }]);
    check('row when done: cancelled: "Done · not moved", Show', look(mv('cancelled')), ['Done · not moved', '', 'wide', 'st-done', 1, '100%', ['show', null], '']);
    const program = down(751, 'done', { open: true, show: false, moveTo: null, state: 'done', note: 'Not opened: it\'s a program. Open it from the row.' });
    check('row when done: ran without a Move: the download\'s own look; what Open said in a message row of its own',
      [dlView(program).word, dlView(program).statusCls, dlMessages(program), msgView(program, { what: 'afterNote' })],
      ['Done', '', ['afterNote'], { msg: 'Not opened: it\'s a program. Open it from the row.', cls: 'm-note' }]);
    const asking = mv('paused', {}, { error: 'x750.bin is already in E:\\Series. Resume to choose: replace it, keep both, or skip.',
      ask: { count: 1, files: [{ name: 'x750.bin', size: 100, modified: 1765000000, mineSize: 50, mineModified: 1764000000, kind: 'file', mineKind: 'file', folder: 'E:\\Series' }] } });
    check('row when done: the question: Move paused, its words in a message row, Resume asks it',
      [look(asking)[0], dlMessages(asking), msgView(asking, { what: 'after' }), dlSlots(asking)[0]],
      ['Move paused', ['after'], { msg: 'x750.bin is already in E:\\Series. Resume to choose: replace it, keep both, or skip.', cls: 'm-note' },
        ['resume', 'Resume', 'Choose what happens to the one already there']]);
    const partly = mv('paused', {}, { error: 'Partly moved: 2 of 5 files are in E:\\Series\\f; the rest stayed in C:\\D\\f: Access is denied.', done: 40, total: 100 });
    check('row when done: partly moved: its words as a warning, the bar as left', [msgView(partly, { what: 'after' }).cls, dlView(partly).frac], ['m-warn', 0.4]);
    // A failed folder that wasn't moved: its own look; why in the tooltip and a message row.
    const ff = folder({ id: 752, status: 'failed', error: '1 file failed', after: { open: false, show: true, moveTo: 'E:\\Series', state: 'notMoved',
      error: 'Not moved: some of its files failed. It moves once Retry brings them in.' } });
    check('row when done: a failed folder not moved: Failed stays its word; why under it',
      [dlView(ff).word, dlMessages(ff)], ['Failed', ['error', 'after']]);

    // The rows' menu on a finished download's Move: Pause move, Resume move, Cancel move; Delete cancels it.
    state.queue = [mv('moving', {}, { done: 5, total: 100 })];
    renderQueue();
    const movingMenu = labelsOf(downloadsMenu(state.queue));
    state.queue = [mv('paused')];
    renderQueue();
    check('row when done: a moving row\'s menu: Pause move and Cancel move, no When done; a paused one: Resume move',
      [movingMenu, labelsOf(downloadsMenu(state.queue))],
      [['Open', 'Pause move', 'Cancel move', 'Show in folder', 'Copy path'], ['Open', 'Resume move', 'Cancel move', 'Show in folder', 'Copy path']]);
    state.queue = [mv('moving', {}, { done: 5, total: 100 }), { ...asking, id: 753 }, { ...mv('paused'), id: 754 }, down(755, 'running')];
    renderQueue();
    sent.length = 0;
    const mixed = downloadsMenu(state.queue);
    mixed.find((m) => m.label === 'Resume 1')?.act();
    mixed.find((m) => m.label === 'Pause 2')?.act();
    check('row when done: several: Pause stops a move too, Resume skips one that asks (its own Resume asks), Cancel counts the moves',
      [labelsOf(mixed).filter((l) => /^(Pause|Resume|Cancel)/.test(l)), sentNow()],
      [['Pause 2', 'Resume 1', 'Cancel 4'], [JSON.stringify({ type: 'resumeItem', id: 754 }), JSON.stringify({ type: 'pauseItem', id: 750 }),
        JSON.stringify({ type: 'pauseItem', id: 755 })]]);
    sent.length = 0;
    cancelDownloads([mv('turn')], false);
    check('row when done: Cancel on a waiting move sends cancelItem at once (nothing is deleted)', sentNow(), [JSON.stringify({ type: 'cancelItem', id: 750 })]);

    // The head: the moves counted; Pause all, Resume all, Cancel all and Clear finished take them in.
    state.queue = [mv('moving', {}, { done: 5, total: 100 }), { ...asking, id: 753 }];
    renderQueue();
    const head1 = [$('#dl-summary').textContent, $('#pause-all').textContent, $('#pause-all').disabled, $('#cancel-all').disabled, $('#clear-finished').disabled];
    state.queue = [{ ...mv('paused'), id: 754 }, down(756, 'done', { ...none, state: 'done' })];
    renderQueue();
    const head2 = [$('#dl-summary').textContent, $('#pause-all').textContent, $('#pause-all').disabled, $('#clear-finished').disabled];
    state.queue = [{ ...asking, id: 753 }];
    renderQueue();
    const head3 = [$('#pause-all').textContent, $('#pause-all').disabled, $('#cancel-all').disabled];
    check('row when done: the head: "1 moving · 1 move paused", Pause all while one moves, Resume all for a paused one, Cancel all; Clear finished keeps rows still moving',
      [head1, head2, head3], [['1 moving · 1 move paused', 'Pause all', false, false, true], ['1 move paused', 'Resume all', false, false],
        ['Pause all', true, false]]);

    // The filter and the sort.
    const filtered = (show, q) => { dl.show = show; const m = dlMatches(q); dl.show = showWas; return m; };
    check('row when done: Unfinished shows a Move still to come, Failed one not moved; a moved one neither',
      [filtered('unfinished', mv('turn')), filtered('unfinished', mv('paused')), filtered('unfinished', moved), filtered('failed', notMoved), filtered('failed', moved)],
      [true, true, false, true, false]);
    check('row when done: the Status sort: moving with the running ones, waiting with the queued, not moved with the failed',
      [dlSortValue(mv('moving', {}, { done: 5, total: 100 }), 'status'), dlSortValue(mv('turn'), 'status'), dlSortValue(notMoved, 'status'),
        dlSortValue(mv('moving', {}, { done: 5, total: 100 }), 'progress')],
      [DL_STATUS_RANK.running, DL_STATUS_RANK.queued, DL_STATUS_RANK.failed, 0.05]);

    // The move's question: the download's own dialog in words for a move; the answer with move: true.
    state.queue = [asking];
    renderQueue();
    sent.length = 0;
    resumeItem(asking);
    const paras = () => [...$('#modal-body').querySelectorAll('p')].map((x) => x.textContent.replace(/\s+/g, ' ').trim());
    const fileAsk = [$('#modal').hidden, $('#modal-title').textContent, paras(),
      [...$('#modal-body').querySelectorAll('th, td')].map((t) => t.textContent),
      [...$('#modal .modal-actions').querySelectorAll('button')].filter((b) => !b.hidden).map((b) => [b.textContent, b.disabled])];
    [...$('#modal').querySelectorAll('button')].find((b) => b.textContent === 'Keep both')?.click();
    check('row when done: a file already there: its words for a move, Already there and This download, Replace, Skip, Keep both; Keep both answers with move',
      [fileAsk, sentNow(), $('#modal').hidden],
      [[false, '“x750.bin” is already there',
        ['A file of that name is already in E:\\Series, where this download moves:',
          'Replace puts this one in its place. Keep both moves it in as “name (2)”. Skip leaves it where it is.'],
        ['', 'Already there', 'This download', 'x750.bin', `${fmtSize(50)} · ${fmtDate(1764000000)}`, `${fmtSize(100)} · ${fmtDate(1765000000)}`],
        [['Cancel', false], ['Skip', false], ['Keep both', false], ['Replace', false]]],
      [JSON.stringify({ type: 'resolveExisting', id: 750, choice: 'both', move: true })], true]);
    const folderAsk = mv('paused', {}, { error: 'f is already in E:\\Series.', ask: { count: 1, files: [{ name: 'f', size: 300, modified: null, mineSize: 0, mineModified: null, kind: 'folder', mineKind: 'folder', folder: 'E:\\Series' }] } });
    sent.length = 0;
    moveExistingDialog(folderAsk);
    const folderWords = paras();
    const folderTable = $('#modal-body').querySelector('table') === null;
    $('#modal-ok').click();
    check('row when done: a folder already there: Replace merges, said so; Replace answers with move',
      [folderWords, folderTable, sentNow()],
      [['A folder of that name is already in E:\\Series, where this download moves.',
        'Replace moves its files into that folder: files of the same name there are replaced, and nothing else in it is touched. Keep both moves it in as “name (2)”. Skip leaves it where it is.'],
      true, [JSON.stringify({ type: 'resolveExisting', id: 750, choice: 'replace', move: true })]]);
    const kindsAsk = mv('paused', {}, { error: 'x is already in E:\\Series.', ask: { count: 1, files: [{ name: 'x750.bin', size: 100, modified: null, mineSize: 0, mineModified: null, kind: 'file', mineKind: 'folder', folder: 'E:\\Series' }] } });
    sent.length = 0;
    moveExistingDialog(kindsAsk);
    const kindsLook = [paras(), $('#modal-ok').disabled, $('#modal-ok').title];
    [...$('#modal').querySelectorAll('button')].find((b) => b.textContent === 'Skip')?.click();
    showModal({ title: 't', html: '', ok: 'OK' });
    const nextOk = [$('#modal-ok').disabled, $('#modal-ok').hasAttribute('title')];
    closeModal(false);
    check('row when done: a folder where the file goes: said so, Replace greyed with the reason; Skip answers; the next dialog\'s OK is plain again',
      [kindsLook, sentNow(), nextOk],
      [[['A folder of that name is already in E:\\Series, where this download moves, and this download is a file.',
        'A file can’t replace a folder. Keep both moves it in as “name (2)”. Skip leaves it where it is.'],
        true, 'A file can’t replace a folder'], [JSON.stringify({ type: 'resolveExisting', id: 750, choice: 'skip', move: true })], [false, false]]);
    const badName = mv('paused', {}, { error: 'x', ask: { count: 1, files: [{ name: '<b>x</b>', size: 1, modified: null, mineSize: 1, mineModified: null, kind: 'file', mineKind: 'file', folder: 'E:\\<i>s</i>' }] } });
    moveExistingDialog(badName);
    check('row when done: names in the question are text', [$('#modal-body').querySelector('b, i') === null, $('#modal-title').textContent], [true, '“<b>x</b>” is already there']);
    closeModal(false);

    // The host's afterSet answer: a refusal, or rows that finished meanwhile, in the Downloads head.
    state.queue = [running];
    renderQueue();
    onAfterSet({ type: 'afterSet', what: 'moveTo', value: 'x', applied: [], left: [], error: 'not a folder grab can move to' });
    const refused = $('#dl-note').textContent;
    onAfterSet({ type: 'afterSet', what: 'open', value: true, applied: [711], left: [712, 713] });
    const leftOut = $('#dl-note').textContent;
    $('#dl-note').textContent = '';
    onAfterSet({ type: 'afterSet', what: 'open', value: true, applied: [711], left: [] });
    check('row when done: afterSet: a refusal and rows left out said in the head; nothing when all took it',
      [refused, leftOut, $('#dl-note').textContent],
      ['When done wasn’t changed: not a folder grab can move to', 'When done wasn’t set on 2 downloads: they have finished.', '']);

    // Review findings (chunk 7b): the 'ended' state, a Move with no total yet, the status tooltips, a
    // plain pause's bar, Not moved after Don't move, Cancel of moves only, the filter, the plural head,
    // the singular afterSet, Cancel all's question, the countdown's focus, the submenu's place and labels.
    check('row when done: ended: "Waiting to move", only a Cancel slot',
      look(mv('ended')), ['Waiting to move', '', 'wide', 'st-done', 1, '100%', [null, 'cancel'], '']);
    check('row when done: moving with no total yet: "Moving", no percent', [look(mv('moving'))[0], look(mv('moving'))[5]], ['Moving', '']);
    check('row when done: the status tooltip\'s first lines: waiting, not moved, cancelled, a plain pause',
      [dlView(mv('turn')).statusTip.split('\n')[0], dlView(notMoved).statusTip.split('\n')[0], dlView(mv('cancelled')).statusTip.split('\n')[0],
        dlView(mv('paused')).statusTip.split('\n').slice(0, 2)],
      ['Waiting to move to E:\\Series: one download moves at a time', 'Not moved: E:\\Series isn\'t there.', 'The move was cancelled: it stays where it is.',
        ['Move to E:\\Series paused', 'Resume moves it.']]);
    const plainPause = mv('paused', {}, { done: 45, total: 100 });
    check('row when done: a plain pause threw its copy away: the whole download\'s bar and sort value, not 45%',
      [dlView(plainPause).frac, dlView(plainPause).pct, dlSortValue(plainPause, 'progress')], [1, '100%', 1]);
    const ffCleared = folder({ id: 760, status: 'failed', error: '1 file failed', after: { open: false, show: true, moveTo: null, state: 'notMoved',
      error: 'Not moved: some of its files failed. It moves once Retry brings them in.' } });
    check('row when done: a failed folder after Don\'t move: no "Not moved" line promising a move; queued again, not under Failed by it',
      [dlMessages(ffCleared), filtered('failed', { ...ffCleared, status: 'queued', error: undefined, files: { ...ffCleared.files, failed: 0 } })],
      [['error'], false]);
    sent.length = 0;
    cancelDownloads([mv('turn'), { ...mv('paused'), id: 761 }], true);
    check('row when done: Cancel of moves only, from several rows: no question (nothing is deleted), one cancelItem each',
      [sentNow(), $('#modal').hidden], [[JSON.stringify({ type: 'cancelItem', id: 750 }), JSON.stringify({ type: 'cancelItem', id: 761 })], true]);
    check('row when done: Unfinished shows a Move about to wait and one moving',
      [filtered('unfinished', mv('ended')), filtered('unfinished', mv('moving', {}, { done: 5, total: 100 }))], [true, true]);
    state.queue = [{ ...mv('paused'), id: 762 }, { ...mv('paused'), id: 763 }];
    renderQueue();
    check('row when done: the head: "2 moves paused"', $('#dl-summary').textContent, '2 moves paused');
    onAfterSet({ type: 'afterSet', what: 'open', value: true, applied: [], left: [712] });
    check('row when done: afterSet: one row left out, in the singular', $('#dl-note').textContent, 'When done wasn’t set on 1 download: it has finished.');
    // Cancel all: its question says moves stop too; with only moves to stop it asks nothing.
    state.queue = [mv('turn'), down(764, 'running')];
    renderQueue();
    sent.length = 0;
    cancelAll();
    const allWords = [$('#modal').hidden, paras().join(' ').includes('Moves still to come stop too: those downloads stay where they are.')];
    closeModal(false);
    state.queue = [down(765, 'running')];
    renderQueue();
    cancelAll();
    const noMoveWords = paras().join(' ').includes('Moves still to come');
    closeModal(false);
    state.queue = [mv('turn')];
    renderQueue();
    cancelAll();
    check('row when done: Cancel all\'s question says moves stop too (only with moves); moves alone go without a question',
      [allWords, noMoveWords, $('#modal').hidden, sentNow()], [[false, true], false, true, [JSON.stringify({ type: 'cancelAll' })]]);
    // The queue's countdown appearing while the focus is in the submenu: the focus back where it was before the menu.
    state.queue = six;
    renderQueue();
    $('#query').focus();
    showMenu(100, 100, downloadsMenu(six), true);
    keyTo('When done (4 of 6)');
    key('ArrowRight');
    const inSub = shadedIn('#submenu');
    const pw = { sleep: { offered: true, ready: true }, hibernate: { offered: true, ready: true }, shutdown: { offered: true, ready: true } };
    onWhenDone({ type: 'whenDone', action: 'sleep', power: pw, countdown: { action: 'sleep', left: 47, of: 60, endsAt: Date.now() + 47000,
      downloaded: 1, uploaded: 0, failed: 0, notes: [] } });
    const during = [$('#when-done-overlay').hidden, $('#menu').hidden, $('#submenu').hidden];
    onWhenDone({ type: 'whenDone', action: 'none', power: pw });
    check('row when done: a countdown over the open submenu: both menus go; after it the focus is back where it was before the menu',
      [inSub, during, document.activeElement === $('#query')], ['Open', [false, true, true], true]);
    $('#query').blur();
    // The submenu's place: beside its menu, never over it; near the right edge to its left; with
    // room on neither side (a 680-pixel window) on the wider one, narrower, the folder cut to fit.
    const longRow = [down(766, 'queued', { open: false, show: false, moveTo: long })];
    const besides = () => {
      const s = $('#submenu').getBoundingClientRect();
      const m = $('#menu').getBoundingClientRect();
      const t = btnOf('#submenu', subOf(downloadsMenu(longRow))[1].label) || [...$('#submenu').querySelectorAll('button')][1];
      const text = t.querySelector('.text');
      return { left: s.right <= m.left + 2.5, right: s.left >= m.right - 2.5, inside: s.left >= 3.5 && s.right <= innerWidth - 3.5,
        fits: text.scrollWidth <= text.clientWidth, label: text.textContent };
    };
    showMenu(100, 100, downloadsMenu(longRow));
    click(btnOf('#menu', 'When done'));
    const wide = besides();
    closeMenu();
    showMenu(innerWidth - 210, 100, downloadsMenu(longRow));
    click(btnOf('#menu', 'When done'));
    const nearEdge = besides();
    closeMenu();
    // [Replaceable]: shadowed for openSub, then the window's own put back. (A delete took it away for
    // the rest of the page, so every menu opened later threw: the selection's real right-clicks did.)
    const innerWidthWas = Object.getOwnPropertyDescriptor(window, 'innerWidth');
    window.innerWidth = 680;
    showMenu(200, 100, downloadsMenu(longRow));
    click(btnOf('#menu', 'When done'));
    const narrow = besides();
    closeMenu();
    if (innerWidthWas) Object.defineProperty(window, 'innerWidth', innerWidthWas);
    else delete window.innerWidth;
    check('row when done: the window\'s innerWidth is its own again after the narrow check', typeof innerWidth === 'number' && innerWidth > 680, true);
    check('row when done: the submenu beside its menu (to the left near the right edge), never over it; a long folder fits, cut in the middle, its end kept',
      [[wide.right, wide.fits, wide.label], [nearEdge.left, nearEdge.inside, nearEdge.fits],
        [narrow.right || narrow.left, narrow.inside, narrow.fits, narrow.label.startsWith('Move to E:\\'), narrow.label.includes('…'), narrow.label.endsWith('1')]],
      [[true, true, `Move to ${cutMiddle(long, MOVE_LABEL_MAX)}`], [true, true, true], [true, true, true, true, true, true]]);

    clearTimeout(dlNoteTimer);
    $('#dl-note').hidden = true;
    $('#downloads').classList.remove('noting');
    dl.show = showWas;
    state.queue = queueWas;
    renderQueue();
    sent.length = 0;
  }

  // ---- the message strips' × (the user, 2026-12-09: "there's no x button to close the error") ----
  // The banner over Browse, Settings' banner, the update banner (but while an update runs) and the
  // import notice: a real button after the message (Tab reaches it there; Enter and Space press it,
  // nothing of the page's stops them on it), named and tipped "Close", the size of the other small
  // icon buttons; it hides the strip until its next message (the same one said again too), and the
  // keys, when they were on it, go on from Browse's list or Settings' category. The message is text.
  {
    const xOf = (sel) => $(sel).querySelector('button.strip-x');
    const textIn = (sel) => { const t = $(sel).querySelector('.banner-text'); return t ? t.textContent : null; };
    const looks = (sel) => {
      const x = xOf(sel);
      if (!x) return null;
      const text = $(sel).querySelector('.banner-text, .text');
      const r = x.getBoundingClientRect();
      return { type: x.type, name: x.getAttribute('aria-label'), tip: x.title, words: x.textContent, glyph: !!x.querySelector('svg path'),
        tab: x.tabIndex, disabled: x.disabled, last: [...$(sel).querySelectorAll('button')].pop() === x,
        afterText: !!text && !!(text.compareDocumentPosition(x) & Node.DOCUMENT_POSITION_FOLLOWING), size: [Math.round(r.width), Math.round(r.height)] };
    };
    const want = { type: 'button', name: 'Close', tip: 'Close', words: '', glyph: true, tab: 0, disabled: false, last: true, afterText: true, size: [26, 26] };
    // Enter and Space on the focused ×: nothing of the page's takes them (the browser presses it).
    const keysPass = (x) => !x ? null : ['Enter', ' '].map((k) => {
      const ev = new KeyboardEvent('keydown', { key: k, bubbles: true, cancelable: true });
      x.focus();
      x.dispatchEvent(ev);
      return !ev.defaultPrevented && document.activeElement === x;
    });
    // The × pressed with the keys (on it, so they move on) or the pointer (a click elsewhere had them).
    // None there: nothing pressed (its checks fail, the run goes on).
    const xClick = (sel) => { const x = xOf(sel); if (x) x.click(); };
    const byKeys = (sel) => { const x = xOf(sel); if (!x) return null; x.focus(); x.click(); return document.activeElement; };
    // A pointer press on the cross (its path too) is cancelled, so the browser doesn't hand it the keys:
    // a real press would, and the cross would then pass them to the list. Not cancelled: no element.
    const pressKept = (sel) => {
      const x = xOf(sel);
      if (!x) return false;
      return [x.querySelector('svg path'), x].every((el) => {
        const ev = new MouseEvent('mousedown', { bubbles: true, cancelable: true, button: 0 });
        el.dispatchEvent(ev);
        return ev.defaultPrevented;
      });
    };
    const byPointer = (sel, had = '#query') => {
      $(had).focus();
      const kept = pressKept(sel);
      xClick(sel);
      const at = document.activeElement;
      $(had).blur();
      return kept ? at : null;
    };
    if (settings.open) closeSettings();
    sent.length = 0;

    // The banner over Browse: a search's error, a refused Download, the host's "error".
    const said = 'Main can’t be reached: connection refused';
    showBanner(said);
    const bBox = $('#banner').getBoundingClientRect();
    const bText = $('#banner .banner-text') ? $('#banner .banner-text').getBoundingClientRect() : { height: -99 };
    const bShown = [$('#banner').hidden, looks('#banner'), textIn('#banner'), Math.abs(bBox.height - bText.height - 18) < 1];
    const bKeys = keysPass(xOf('#banner'));
    const bFocus = byKeys('#banner') === $('#results');
    const bClosed = $('#banner').hidden;
    showBanner(said);
    const bSame = $('#banner').hidden;
    const bPointer = byPointer('#banner') === $('#query');
    const bClosed2 = $('#banner').hidden;
    showBanner('Couldn’t save gui.json: access denied'); // the host's "error"
    const bNew = [$('#banner').hidden, textIn('#banner')];
    showBanner('<img src=x> & “x”');
    const bText2 = [$('#banner img'), textIn('#banner')];
    check('strips: the banner\'s × (a Close button after the message, keys and pointer); it hides it until the next message, the same one too',
      [bShown, bKeys, bFocus, bClosed, bSame, bPointer, bClosed2, bNew, bText2],
      [[false, want, said, true], [true, true], true, true, false, true, true, [false, 'Couldn’t save gui.json: access denied'], [null, '<img src=x> & “x”']]);
    // Refused at the queue's end with the banner already saying it: not said twice; after its ×, said again.
    showBanner('Windows didn\'t let grab put the PC to sleep: no.');
    xClick('#banner');
    const refusedAgain = [$('#banner').hidden];
    $('#downloads').hidden = true; // no panel: the banner says it
    whenDoneRefused('Windows didn\'t let grab put the PC to sleep: no.');
    refusedAgain.push($('#banner').hidden, textIn('#banner'));
    $('#downloads').hidden = false;
    showBanner('');
    check('strips: a refusal the banner said, closed, is said again', refusedAgain, [true, false, 'Windows didn\'t let grab put the PC to sleep: no.']);

    // Settings' banner: a server change the backend refused, with no field of the form to show it under.
    openSettings();
    showSettingsPage('servers');
    const refused = 'grab.conf couldn’t be written: access denied';
    onServerError({ type: 'serverError', message: refused });
    const sShown = [$('#settings-banner').hidden, looks('#settings-banner'), textIn('#settings-banner')];
    const sKeys = keysPass(xOf('#settings-banner'));
    const sFocus = byKeys('#settings-banner') === $('#tab-servers');
    const sClosed = $('#settings-banner').hidden;
    onServerError({ type: 'serverError', message: refused });
    const sSame = $('#settings-banner').hidden;
    const sPointer = byPointer('#settings-banner', '#find-setting') === $('#find-setting');
    const sClosed2 = $('#settings-banner').hidden;
    showSettingsBanner('<b>x</b>');
    const sText = [$('#settings-banner b'), textIn('#settings-banner'), $('#settings-banner').hidden];
    showSettingsBanner('');
    closeSettings();
    check('strips: Settings\' banner\'s × (keys go on from the category); the same refusal again shows it',
      [sShown, sKeys, sFocus, sClosed, sSame, sPointer, sClosed2, sText],
      [[false, want, refused], [true, true], true, true, false, true, true, [null, '<b>x</b>', false]]);

    // A server that can't be reached (ADD-SERVER.md 5.6): what to check under what happened, then the
    // library's own words as a muted Details line, each on a line of its own; in Settings' banner, in
    // the one over Browse once Settings is closed, and under a field of the form. What a server said is
    // text, its bidi controls marked, never markup.
    const closedPort = { type: 'serverError', message: '127.0.0.1 refused the connection on port 1',
      hint: 'Check the port your provider gives.', detail: '127.0.0.1:1: 10061 (refused)' };
    const linesOf = (sel) => {
      const el = $(sel);
      return [el.firstChild ? el.firstChild.textContent : '', ...[...el.children].map((x) => `${x.className}|${x.textContent}|${getComputedStyle(x).display}`)];
    };
    const wantLines = [closedPort.message, 'problem-hint|Check the port your provider gives.|block', 'problem-detail|Details: 127.0.0.1:1: 10061 (refused)|block'];
    openSettings(true); // the Add form open: a scan's failure has no field yet, so the banner says it
    onServerError(closedPort);
    const inSettings = [$('#settings-banner').hidden, linesOf('#settings-banner .banner-text'),
      [...document.querySelectorAll('.field-error')].every((x) => !x.textContent)];
    const mutedNow = [...$('#settings-banner .banner-text').children].map((x) => getComputedStyle(x).color === getComputedStyle($('.muted')).color);
    onServerError({ type: 'serverError', message: 'no server called Box' });
    const without = linesOf('#settings-banner .banner-text');
    onServerError({ ...closedPort, form: settings.form.id, field: 'port' });
    const underField = [linesOf('.field-error[data-for="port"]'), document.activeElement === $('#f-port')];
    clearFieldErrors();
    const cleared = linesOf('.field-error[data-for="port"]');
    const odd = 'x:1 answered, but not as an SSH server: it said "<b>\u202Egnp.exe</b>"';
    onServerError({ type: 'serverError', message: odd, hint: '<i>h</i>', detail: '<i>\u202Ed</i>' });
    const asText = [$('#settings-banner').querySelectorAll('b, i').length, linesOf('#settings-banner .banner-text')];
    showSettingsBanner('');
    const gone = linesOf('#settings-banner .banner-text');
    closeSettings();
    onServerError(closedPort);
    const overBrowse = linesOf('#banner .banner-text');
    showBanner('');
    // The same for a search or a folder that failed so: in the banner, or where the rows would be.
    const place = [state.searchId, state.browse, state.hits];
    state.browse = { ...state.browse, under: null, loading: false, error: '', id: 77, typed: null, server: 'Main' };
    state.hits = [];
    onSearchError({ type: 'searchError', id: state.searchId, message: closedPort.message, hint: closedPort.hint, detail: closedPort.detail });
    const searchSays = linesOf('#banner .banner-text');
    showBanner('');
    const rowsPlace = () => { renderEmpty(); return linesOf('#empty > div'); };
    state.browse.under = { query: 'x', name: 'tv', all: false };
    onSearchError({ type: 'searchError', id: state.searchId, message: closedPort.message, hint: closedPort.hint, detail: closedPort.detail });
    const belowSays = [rowsPlace(), $('#banner').hidden];
    onSearchError({ type: 'searchError', id: state.searchId, message: 'search cancelled', cancelled: true });
    const stopSays = rowsPlace();
    state.browse.under = null;
    onBrowseResult({ type: 'browseResult', id: 77, remote: 'Main', path: '/srv', top: false, items: [], error: closedPort.message, hint: closedPort.hint,
      detail: closedPort.detail });
    const folderSays = rowsPlace();
    onBrowseResult({ type: 'browseResult', id: 77, remote: 'Main', path: '/srv', top: false, items: [] });
    const folderThen = $('#empty').textContent.includes(closedPort.message);
    // Browse asked again by itself after an Edit or a Test that works (5.3): the same request's answer, as an update.
    onBrowseResult({ type: 'browseResult', id: 77, remote: 'Main', path: '/srv', top: false, items: [], error: closedPort.message, hint: closedPort.hint });
    const againFrom = rowsPlace();
    onBrowseResult({ type: 'browseResult', id: 77, remote: 'Main', path: '/srv', top: false, update: true, source: 'live', age: 0,
      items: [{ name: 'back.mkv', path: '/srv/back.mkv', size: 1 }] });
    const againTo = [state.browse.error, state.browse.items.map((it) => it.name), $('#results').textContent.includes('back.mkv'),
      $('#browse-status').textContent];
    check('server words: a folder that was out of reach is shown once its server answers a new request made by itself',
      [againFrom.length > 0, againTo], [true, ['', ['back.mkv'], true, 'listed from the server']]);
    [state.searchId, state.browse, state.hits] = place;
    renderEmpty();
    renderBrowseBar();
    check('server: a search or a folder that can\'t reach it says the same, and nothing of it after',
      [searchSays, belowSays, stopSays, folderSays, folderThen], [wantLines, [wantLines, true], ['Search stopped.'], wantLines, false]);
    check('server: one that can\'t be reached says what to check and the library\'s words under what happened, in Settings\' banner',
      [inSettings, mutedNow, without], [[false, wantLines, true], [true, true], ['no server called Box']]);
    check('server: the same under a field of the form, and over Browse with Settings closed', [underField, cleared, overBrowse],
      [[wantLines, true], [''], wantLines]);
    check('server: what a server said is shown as text, its bidi controls marked', [asText, gone],
      [[0, ['x:1 answered, but not as an SSH server: it said "<b>⟨U+202E⟩gnp.exe</b>"', 'problem-hint|<i>h</i>|block',
        'problem-detail|Details: <i>⟨U+202E⟩d</i>|block']], ['']]);

    // A server being reached for its host keys (ADD-SERVER.md 5.3): what the head says while it waits, and
    // Cancel. The clock is the page's own, moved by hand.
    const statusEl = $('#settings-status');
    const says = () => statusEl.textContent;
    const waited = (s) => { settings.wait.from = performance.now() - s * 1000 - 50; renderStatus(); return says(); };
    const reaching = (over) => onServerReaching({ type: 'serverReaching', host: 'box.example', port: 23, through: '', address: '', ...over });
    openSettings(true);
    onSettingsBusy({ type: 'settingsBusy', busy: true });
    reaching();
    const waitSays = [says(), waited(4), waited(5), waited(12)];
    const spinning = [!!statusEl.querySelector('.spinner'), $('#settings-cancel').hidden, $('#form-save').disabled];
    check('server wait: the head says where grab connects, and from 5 s on that it still waits, counting; Cancel is there, Save is not',
      [waitSays, spinning], [['Connecting to box.example:23…', 'Connecting to box.example:23…', 'Still waiting for box.example:23… 5 s',
        'Still waiting for box.example:23… 12 s'], [true, false, true]]);
    // A second more changes the seconds alone, which a screen reader isn't told.
    const wordsNode = statusEl.firstChild;
    waited(13);
    const secs = statusEl.querySelector('.waited');
    check('server wait: only the seconds change, hidden from the live region',
      [statusEl.firstChild === wordsNode, secs.textContent, secs.getAttribute('aria-hidden')], [true, ' 13 s', 'true']);
    // Several addresses: the one being tried is named, the count going on; an IPv6 host has its brackets.
    reaching({ address: '2001:db8::1' });
    const named = [says()];
    reaching({ address: '203.0.113.7' });
    named.push(says());
    endWait();
    reaching({ host: '2001:db8::1', port: 22 });
    named.push(says());
    reaching({ host: '<b>x</b>', port: 22, through: '<i>y</i>' });
    named.push(says(), statusEl.querySelectorAll('b, i').length);
    check('server wait: the address being tried is named, with the seconds going on; text is text', named,
      ['Still waiting for box.example:23 (2001:db8::1)… 13 s', 'Still waiting for box.example:23 (203.0.113.7)… 13 s',
        'Connecting to [2001:db8::1]:22…', 'Connecting to <b>x</b>:22 through <i>y</i>…', 0]);
    // Cancel: said at once, asked of the host once; what comes of the wait meanwhile isn't shown any more.
    endWait();
    reaching();
    sent.length = 0;
    $('#settings-cancel').click();
    const pressed = [says(), sent.map((m) => m.type)];
    reaching({ address: '203.0.113.7' });
    pressed.push(says(), settings.wait);
    onServerCancelled({ type: 'serverCancelled', test: false });
    const cancelledSays = [says()];
    onSettingsBusy({ type: 'settingsBusy', busy: false });
    cancelledSays.push(says(), !!statusEl.querySelector('.good, .bad, .spinner'), $('#settings-cancel').hidden, $('#form-save').disabled,
      !!settings.form);
    check('server wait: Cancel says Cancelling… at once, then Cancelled.; the form stays and Save works again', [pressed, cancelledSays],
      [['Cancelling…', ['serverCancel'], 'Cancelling…', null], ['Cancelled.', 'Cancelled.', false, true, false, true]]);
    $('#f-name').value = 'Again';
    $('#f-host').value = 'box.example';
    $('#f-user').value = 'u';
    $('#f-secret').value = 'fake-pw';
    sent.length = 0;
    saveForm();
    check('server wait: Save after a Cancel sends the form again', sent.map((m) => [m.type, m.name]), [['serverSave', 'Again']]);
    // The keys that crossed a Cancel on the way: no question, and the host is told no. What the Cancel
    // before said goes as this one begins, and doesn't come back as its wait ends.
    onSettingsBusy({ type: 'settingsBusy', busy: true });
    reaching();
    const nextSays = [says()];
    onSettingsBusy({ type: 'settingsBusy', busy: false });
    check('server wait: an earlier Cancelled. is gone once something runs again', [...nextSays, says()], ['Connecting to box.example:23…', '']);
    onSettingsBusy({ type: 'settingsBusy', busy: true });
    reaching();
    $('#settings-cancel').click();
    sent.length = 0;
    onHostKeys({ type: 'hostKeys', kind: 'add', form: settings.form.id, name: 'Again', host: 'box.example', port: 23,
      fingerprints: [{ type: 'ED25519', hash: 'SHA256:x' }], lines: [], note: '' });
    check('server wait: host keys that come after Cancel ask nothing and trust nothing', [$('#modal').hidden, sent, says()],
      [true, [{ type: 'serverConfirm', trust: false }], 'Cancelled.']);
    onSettingsBusy({ type: 'settingsBusy', busy: false });
    // The next thing that runs is not a cancelled one: its keys are asked about.
    onHostKeys({ type: 'hostKeys', kind: 'add', form: settings.form.id, name: 'Again', host: 'box.example', port: 23,
      fingerprints: [{ type: 'ED25519', hash: 'SHA256:x' }], lines: [], note: '' });
    check('server wait: the next Save\'s keys are asked about', $('#modal').hidden, false);
    closeModal(false);
    // A failure ends the wait; so does whatever else ends the task. The form's own Cancel stops it too.
    onSettingsBusy({ type: 'settingsBusy', busy: true });
    reaching();
    onServerError({ type: 'serverError', message: 'box.example refused the connection on port 23' });
    const afterFailure = settings.wait;
    showSettingsBanner('');
    reaching();
    onSettingsBusy({ type: 'settingsBusy', busy: false });
    const afterEnd = settings.wait;
    onSettingsBusy({ type: 'settingsBusy', busy: true });
    reaching();
    settings.saved = { ok: true, text: '✓ Saved' }; // another setting's answer, still said: the Cancel's comes first
    sent.length = 0;
    $('#form-cancel').click();
    const formCancel = [sent.map((m) => m.type), !!settings.form, settings.wait, says()];
    // A Test that was stopped: the server is saved, so it says what was stopped. Trust… sends its name only.
    onServerCancelled({ type: 'serverCancelled', test: true });
    onSettingsBusy({ type: 'settingsBusy', busy: false });
    const testCancelled = says();
    sent.length = 0;
    onSettingsAction('trust', 'Main');
    check('server wait: a failure or the end of the task ends it, the form\'s Cancel stops it, a stopped Test says so',
      [afterFailure, afterEnd, formCancel, testCancelled, sent, settings.wait],
      [null, null, [['serverCancel', 'serverFormClosed'], false, null, 'Cancelling…'], 'Test cancelled.', [{ type: 'serverTrust', name: 'Main' }], null]);

    // A changed host key (ADD-SERVER.md 5.4): the cards, Host key…, its dialog, and the keys trusted already.
    const keyServers = settings.servers;
    const keyTests = settings.tests;
    const box = (over) => ({ name: 'Box', host: 'box.example', port: 23, user: 'u', auth: 'agent', roots: ['~'], depth: 4, pinned: true,
      keyChanged: false, isDefault: false, error: '', guard: '', jump: '', jumpFor: [], jumpOnly: false, route: '', search: 'find',
      connections: null, defaultConnections: 12, connectionKeys: '', proxyOffer: null, jumpOffer: '', ...over });
    const cardOf = (name) => [...document.querySelectorAll('#server-list .server')].find((c) => c.querySelector('.server-name').textContent === name);
    const actsOf = (name) => [...cardOf(name).querySelectorAll('.server-actions button')].map((b) => b.textContent);
    const statusOf = (name) => [...cardOf(name).querySelectorAll('.server-status > span')].map((x) => x.textContent);
    settings.tests = {};
    settings.servers = [box(), box({ name: 'New', host: 'new.example', pinned: false }), box({ name: 'Twin' }),
      box({ name: 'Behind', host: 'in.example', jump: 'Box' }), box({ name: 'Barred', guard: 'why' })];
    renderServers();
    check('host key: every pinned card has Host key…, one with no key Trust…, one grab can\'t use neither',
      ['Box', 'New', 'Barred'].map((n) => actsOf(n).filter((x) => x.startsWith('Host') || x.startsWith('Trust'))),
      [['Host key…'], ['Trust…'], []]);
    sent.length = 0;
    showSettingsBanner('Box refused the connection on port 23');
    cardOf('Box').querySelector('[data-act="host-key"]').click();
    check('host key: the button asks the host to read that server\'s key, and the last failure\'s banner goes', [sent, $('#settings-banner').hidden],
      [[{ type: 'serverHostKey', name: 'Box' }], true]);
    // It is the trusted one: said under the buttons, and to a screen reader; gone with the next thing done.
    const trustedSaid = 'The host key is the one grab trusted (ED25519 SHA256:aa).';
    onHostKeys({ type: 'hostKeys', kind: 'trust', name: 'Box', known: true, said: trustedSaid, detail: 'It also shows RSA SHA256:<b>r</b>' });
    const heardIt = [$('#modal').hidden, cardOf('Box').querySelector('.key-said').textContent, $('#key-said').textContent,
      !!cardOf('Twin').querySelector('.key-said'), !!cardOf('Box').querySelector('.key-said b')];
    onSettingsAction('test', 'Twin');
    delete settings.tests.Twin;
    check('host key: the trusted one is said on its card alone, with no question, until the next thing done', [heardIt, !!cardOf('Box').querySelector('.key-said'),
      $('#key-said').textContent], [[true, `✓ ${trustedSaid}Details: It also shows RSA SHA256:<b>r</b>`, trustedSaid, false, false], false, '']);
    // A login somewhere met another key: every card at that address, the one behind it, and nothing stale.
    settings.tests = { Box: { ok: true, listed: '' }, Behind: { ok: false, grabError: 'x\'s host key has changed', keyFailed: true } };
    const changedLine = '✗ The host key has changed: Host key… to check it';
    onKeyChanged({ type: 'keyChanged', host: 'box.example', port: 23, changed: true });
    const metChanged = [statusOf('Box'), statusOf('Twin'), statusOf('Behind').slice(0, 2), statusOf('New').length,
      !!settings.tests.Behind, cardOf('Box').querySelector('.server-status .bad') !== null];
    onKeyChanged({ type: 'keyChanged', host: 'box.example', port: 22, changed: false }); // another port's
    metChanged.push(statusOf('Box'));
    onKeyChanged({ type: 'keyChanged', host: 'box.example', port: 23, changed: false });
    check('host key: a changed one is on every card at its address and on the one behind it, until it is over',
      [metChanged, statusOf('Box'), statusOf('Behind'), settings.tests],
      [[[changedLine], [changedLine], ['✓ Host key pinned', '✗ Box\'s host key has changed: Host key… on Box\'s card to check it'], 1, true, true,
        [changedLine]], ['✓ Host key pinned'], ['✓ Host key pinned'], {}]);
    // The dialog: what differs one under the other, every server there, and Cancel first.
    const keyRow = (trusted, type, hash, same = false) => ({ trusted, type, hash, same });
    const changedMsg = (over) => ({ type: 'hostKeys', kind: 'trust', name: 'Box', host: 'box.example', port: 23, case: 'changed', fingerprints: [], lines: [],
      note: '', servers: ['Box', 'Twin'], rows: [keyRow(true, 'ED25519', 'SHA256:old'), keyRow(false, 'ED25519', 'SHA256:new'),
        keyRow(true, 'RSA', 'SHA256:r', true), keyRow(false, 'RSA', 'SHA256:r', true), keyRow(true, 'ECDSA', ''), keyRow(false, 'ECDSA', 'SHA256:e')], ...over });
    onHostKeys(changedMsg());
    const lines = () => [...$('#modal-body').querySelectorAll('p')].map((p) => p.textContent);
    const table = () => [...$('#modal-body').querySelectorAll('tr')].map((r) => [...r.cells].map((c) => c.textContent));
    check('changed key: the dialog\'s words, its keys one under the other and every server at the address', [$('#modal-title').textContent, lines(), table()],
      ['The host key has changed', ['box.example:23 presents a different host key than the one grab trusted for Box.',
        'Either the server\'s keys were replaced (a reinstall, a move), or something else is answering at this address and could read what grab ' +
          'sends. Ask the server\'s owner before you trust it.', 'Trusting replaces the old key for every server at this address: Box, Twin.'],
      [['Trusted', 'ED25519', 'SHA256:old'], ['Now', 'ED25519', 'SHA256:new'], ['Trusted', 'RSA', 'SHA256:r'], ['Now', 'RSA', 'SHA256:r (the same)'],
        ['Trusted', 'ECDSA', 'no key of this type'], ['Now', 'ECDSA', 'SHA256:e']]]);
    const lefts = [...$('#modal-body').querySelectorAll('code')].map((c) => Math.round(c.getBoundingClientRect().left));
    check('changed key: danger, its fingerprints in one column, Cancel with the focus',
      [$('#modal .modal').classList.contains('alarm'), $('#modal-ok').classList.contains('danger'), new Set(lefts).size, document.activeElement.id,
        $('#modal-ok').textContent], [true, true, 1, 'modal-cancel', 'Trust the new key']);
    sent.length = 0;
    const copy = $('#modal-body .copy-prints');
    copy.click();
    check('changed key: Copy fingerprints copies the address and every key, and the dialog stays', [sent, copy.textContent, $('#modal').hidden],
      [[{ type: 'copyText', text: 'box.example:23\ntrusted: ED25519 SHA256:old\nnow: ED25519 SHA256:new\ntrusted: RSA SHA256:r\nnow: RSA SHA256:r\n' +
        'now: ECDSA SHA256:e' }], 'Copied', false]);
    const refusals = [];
    for (const no of [() => document.dispatchEvent(new KeyboardEvent('keydown', { key: 'Escape', bubbles: true })), () => document.activeElement.click()]) {
      onHostKeys(changedMsg());
      sent.length = 0;
      no();
      refusals.push([sent.map((m) => [m.type, m.trust]), $('#modal').hidden]);
    }
    onHostKeys(changedMsg());
    sent.length = 0;
    $('#modal').click(); // beside the dialog
    refusals.push([sent.length, $('#modal').hidden]);
    $('#modal-ok').click();
    refusals.push(sent.map((m) => [m.type, m.trust]));
    check('changed key: Esc and the focused Cancel trust nothing, a click beside it does nothing, OK trusts', refusals,
      [[[['serverConfirm', false]], true], [[['serverConfirm', false]], true], [0, false], [['serverConfirm', true]]]);
    openForm(null);
    const kinds = ['add', 'edit'].map((kind) => {
      onHostKeys(changedMsg({ kind, form: settings.form.id, name: 'Fresh', note: 'Read through Main.', servers: kind === 'add' ? ['Box', '<i>T</i>'] : [] }));
      const said = [$('#modal-ok').textContent, lines()[0], lines()[2], lines()[3], $('#modal-body').querySelectorAll('i').length];
      closeModal(false);
      return said;
    });
    check('changed key: on Add and Edit, and with no server saved there; a note stays, names are text', kinds,
      [['Trust the new key and log in', 'box.example:23 presents a different host key than the one grab trusted for Box, <i>T</i>.', 'Read through Main.',
        'grab logs in with the new key first. When this server is saved, it replaces the old key for every server at this address: Box, <i>T</i>.', 0],
      ['Trust the new key and log in', 'box.example:23 presents a different host key than the one grab trusted there.', 'Read through Main.',
        'grab logs in with the new key first. When this server is saved, it replaces the old key of this address.', 0]]);
    // Keys that arrive while another question is open are not asked over it: its OK never trusts a key.
    const over = [['trust', 'Box', {}], ['add', 'Fresh', {}], ['trust', 'New', { case: 'new' }]].map(([kind, name, more]) => {
      let deleted = 0;
      showModal({ title: 'Delete 2 downloads?', html: '<p>x</p>', ok: 'Delete', onOk: () => { deleted++; } });
      sent.length = 0;
      onHostKeys(changedMsg({ kind, name, ...(kind === 'add' ? { form: settings.form.id } : {}), ...more }));
      const still = $('#modal-title').textContent;
      $('#modal-ok').click();
      const said = [still, sent.map((m) => [m.type, m.trust]), deleted, $('#modal').hidden, $('#settings-banner .banner-text').textContent];
      showSettingsBanner('');
      return said;
    });
    const wasRead = 'The host key of box.example:23 was read while another question was open: nothing was changed. Choose ';
    check('host key: keys that come while another question is open are not asked over it, and trust nothing', over,
      ['Host key… on Box\'s card', 'Save', 'Trust… on New\'s card'].map((x) =>
        ['Delete 2 downloads?', [['serverConfirm', false]], 1, true, `${wasRead}${x} again.`]));
    // A new key's dialog: not the warning's look any more, and its own Copy fingerprints.
    onHostKeys({ type: 'hostKeys', kind: 'add', form: settings.form.id, name: 'Fresh', host: '2001:db8::1', port: 22, case: 'new',
      fingerprints: [{ type: 'ED25519', hash: 'SHA256:x' }, { type: 'RSA', hash: 'SHA256:y' }], lines: [], note: '' });
    sent.length = 0;
    $('#modal-body .copy-prints').click();
    check('host key: a new key\'s dialog copies its fingerprints too, with no alarm left', [sent[0] && sent[0].text, $('#modal .modal').classList.contains('alarm'),
      $('#modal-ok').classList.contains('danger'), $('#modal-ok').textContent], ['[2001:db8::1]:22\nED25519 SHA256:x\nRSA SHA256:y', false, false, 'Trust and log in']);
    closeModal(false);
    // Add: the keys are trusted already for another server there: no question; beside Save, then on the card.
    openForm(null);
    const willSave = 'Saving checks the host key, then logs in once. Nothing is saved until that works.';
    const before = $('#form-key').textContent;
    const sameSaid = 'Host key: the one already trusted for Box.';
    sent.length = 0;
    onHostKeys({ type: 'hostKeys', kind: 'form', form: settings.form.id - 1, name: 'Twin', known: true, said: 'Host key: another form\'s.', detail: '' });
    const notOurs = $('#form-key').textContent;
    onHostKeys({ type: 'hostKeys', kind: 'form', form: settings.form.id, name: 'Twin', known: true, said: sameSaid, detail: '' });
    const besideSave = [before, notOurs, $('#modal').hidden, sent.length, $('#form-key').textContent];
    onServerSaved({ type: 'serverSaved', form: settings.form.id, name: 'Twin' });
    const onCard = cardOf('Twin').querySelector('.key-said').textContent;
    openForm(null);
    check('host key: the same key on Add asks nothing, and is said beside Save, then on the card', [besideSave, onCard, $('#form-key').textContent],
      [[willSave, willSave, true, 0, `✓ ${sameSaid}`], `✓ ${sameSaid}`, willSave]);
    closeForm();
    check('host key: Browse names a jump host\'s key, not its login', ['jumpKeyChanged', 'jumpKey', 'jump'].map((w) => refusedWords('Box', w)),
      ['the host key of Box’s jump host has changed', 'grab can’t check the host key of Box’s jump host', 'the login of Box’s jump host was refused']);
    {
      // The login before the save (ADD-SERVER.md 5.5, 5.7): a failure under its field, both passwords kept, Save anyway,
      // Try again, and what ends a form. `fail`: the host's word on the login the form just sent.
      const slotOf = (field) => $(`#server-form .field-error[data-for="${field}"]`);
      const slotsSaying = () => [...document.querySelectorAll('#server-form .field-error')].filter((x) => x.textContent).map((x) => x.dataset.for);
      const passwords = () => [$('#f-secret').value, $('#f-proxy-secret').value];
      const beside = () => [$('#form-save').textContent, !$('#form-anyway').hidden];
      const put = (id, v) => { $(id).value = v; $(id).dispatchEvent(new Event('input', { bubbles: true })); };
      const fill = (name = 'box') => {
        openForm(null);
        put('#f-name', name);
        put('#f-host', 'box.example');
        put('#f-user', 'tester');
        put('#f-secret', ' fake-wrong ');
        $('#f-proxy button[data-proxy="socks5"]').click();
        put('#f-proxy-host', '127.0.0.1');
        put('#f-proxy-port', '1080');
        put('#f-proxy-user', 'pu');
        put('#f-proxy-secret', ' fake-proxy ');
        sent.length = 0;
      };
      const refusal = { field: 'secret', what: 'box.example:22 didn\'t accept this user name and password', hint: 'Check both.', detail: 'libssh2 -18: x',
        warning: 'Many servers block an address for a while.', saveAnyway: true, refused: true };
      const fail = (over) => onServerLoginFailed({ type: 'serverLoginFailed', form: settings.form.id, ...refusal, ...over });
      const saveFails = (over) => { submitForm(true); fail(over); onSettingsBusy({ type: 'settingsBusy', busy: false }); };
      const typesSent = () => sent.map((m) => m.type);

      // Every failure under the field it is about, the focus there; the rest beside Save.
      fill();
      const under = ['name', 'host', 'port', 'user', 'secret', 'auth', 'proxy', 'proxyPort', 'proxyUser', 'proxySecret'].map((field) => {
        saveFails({ field, what: `fake ${field}`, refused: false });
        const el = document.activeElement;
        return [slotsSaying().join(), linesOf(`#server-form .field-error[data-for="${field}"]`)[0], el.id || el.dataset.auth];
      });
      check('login first: each failure is under the field at fault, which takes the focus', under,
        [['name', 'f-name'], ['host', 'f-host'], ['port', 'f-port'], ['user', 'f-user'], ['secret', 'f-secret'], ['auth', 'password'], ['proxy', 'f-proxy-host'],
          ['proxyPort', 'f-proxy-port'], ['proxyUser', 'f-proxy-user'], ['proxySecret', 'f-proxy-secret']].map(([f, id]) => [f, `fake ${f}`, id]));
      $('#f-auth button[data-auth="key"]').click();
      saveFails({ field: 'keyFile', what: 'fake keyFile' });
      const keyField = [slotsSaying(), document.activeElement.id];
      const nowhere = ['', 'jump', 'keyFile2'].map((field) => {
        saveFails({ field, what: 'fake <b>slot</b>', hint: 'h', detail: 'd', warning: '' });
        return [slotsSaying(), linesOf('#server-form .field-error[data-for="form"]'), document.activeElement === slotOf('form'),
          getComputedStyle($('#form-key')).display];
      });
      const wantSlot = [['form'], ['fake <b>slot</b>', 'problem-hint|h|block', 'problem-detail|Details: d|block'], true, 'none'];
      check('login first: a key file\'s under it; one with no field, or a field that isn\'t shown, beside Save in place of what a Save does', [keyField, nowhere],
        [[['keyFile'], 'f-key'], [wantSlot, wantSlot, wantSlot]]);
      $('#f-auth button[data-auth="password"]').click();
      // What happened, what to check, the block warning, then the library's words; the field in the middle of the view.
      const scroller = (() => {
        let e = $('#server-form').parentElement;
        while (e && !/auto|scroll/.test(getComputedStyle(e).overflowY)) e = e.parentElement;
        return e;
      })();
      const heightWas = scroller.style.maxHeight;
      scroller.style.maxHeight = '360px';
      scroller.scrollTop = 0;
      saveFails({ field: 'connections', what: 'fake low' });
      const view = scroller.getBoundingClientRect();
      const lowAt = $('#f-conns').getBoundingClientRect();
      const middle = Math.abs((lowAt.top + lowAt.bottom) / 2 - (view.top + view.bottom) / 2) <= 2;
      scroller.style.maxHeight = heightWas;
      const pageAt = () => [document.scrollingElement.scrollTop, document.body.scrollTop, Math.round($('#settings-back').getBoundingClientRect().top)];
      const pageWas = pageAt();
      const fits = document.scrollingElement.scrollHeight <= innerHeight;
      const tall = document.createElement('div'); // the page could scroll now
      tall.style.cssText = 'position: absolute; top: 0; width: 1px; height: 5000px';
      document.body.append(tall);
      const pageAfter = ['name', 'secret', 'connections', 'ioTimeout', ''].map((field) => { saveFails({ field, what: 'fake' }); return pageAt(); });
      tall.remove();
      check('login first: only the form\'s own area scrolls to a failure, never the page', [fits, pageAfter], [true, pageAfter.map(() => pageWas)]);
      // Text of a proxy or a server may be one long word; an error of the port's leaves the host's box as wide.
      const wide = () => ['#f-host', '#f-proxy-host'].map((id) => Math.round($(id).getBoundingClientRect().width));
      const wideWas = wide();
      const long = ['port', 'proxyPort', 'secret', ''].map((field) => {
        saveFails({ field, what: 'x'.repeat(400), hint: `${'y'.repeat(300)} is anything listening there?`, detail: 'z'.repeat(400), warning: 'w'.repeat(300) });
        const slot = slotOf(field || 'form');
        return [JSON.stringify(wide()) === JSON.stringify(wideWas), slot.scrollWidth <= slot.clientWidth, scroller.scrollWidth <= scroller.clientWidth];
      });
      check('login first: a long error wraps under its field and squeezes nothing', long, long.map(() => [true, true, true]));
      saveFails();
      check('login first: a refused password says what to check and that servers block, its Details last; the field is in the middle of the view',
        [linesOf('#server-form .field-error[data-for="secret"]'), getComputedStyle($('#server-form .problem-warning')).color === getComputedStyle($('.warn')).color, middle],
        [[refusal.what, 'problem-hint|Check both.|block', `problem-warning|${refusal.warning}|block`, 'problem-detail|Details: libssh2 -18: x|block'],
          true, true]);
      // What a screen reader is told; and the user is marked with a refused password, as servers don't say which it was.
      const marks = (...ids) => ids.map((id) => [$(id).getAttribute('aria-invalid'), $(id).getAttribute('aria-describedby')]);
      saveFails({ userToo: true });
      const marked = [marks('#f-secret', '#f-user'), slotOf('secret').getAttribute('role'),
        getComputedStyle($('#f-user')).borderTopColor === getComputedStyle(slotOf('secret')).color];
      const saidNode = slotOf('secret').firstChild;
      submitForm(); // Enter: said again, as new text
      marked.push(slotOf('secret').firstChild !== saidNode, marks('#f-secret', '#f-user'));
      put('#f-user', 'other');
      marked.push(marks('#f-user'));
      put('#f-user', 'tester');
      marked.push(marks('#f-user'));
      saveFails({ field: 'port', userToo: false });
      marked.push(marks('#f-secret', '#f-user', '#f-port'));
      submitForm(true);
      marked.push(marks('#f-port'));
      onSettingsBusy({ type: 'settingsBusy', busy: false });
      const [on, off, user] = [['true', 'error-secret'], [null, null], ['true', null]];
      check('login first: the field at fault says so to a screen reader, and the user with a refused password, until they change', marked,
        [[on, user], 'alert', true, true, [on, user], [off], [user], [off, off, ['true', 'error-port']], [off]]);
      // The passphrase shares the password's box: a refused password isn't said of a key file, and is again of the password.
      saveFails();
      const auth = (to) => { $(`#f-auth button[data-auth="${to}"]`).click(); return [slotsSaying(), $('#f-secret').value, beside()]; };
      check('login first: another way to log in takes a refused password\'s error away, and back again it is said', [auth('key'), auth('password')],
        [[[], ' fake-wrong ', ['Save', false]], [['secret'], ' fake-wrong ', ['Try again', true]]]);
      // The host keeps no failure any more: its login worked since and then the save failed, or it was for other details.
      saveFails();
      submitForm(true);
      onServerError({ type: 'serverError', form: settings.form.id, message: 'a server named box exists already', failureOver: true });
      onSettingsBusy({ type: 'settingsBusy', busy: false });
      const over = [beside(), slotsSaying()];
      sent.length = 0;
      submitForm();
      check('login first: once its login worked, a save that failed is tried again by any Save, with no Save anyway', [over, typesSent()],
        [[['Save', false], ['form']], ['serverSave']]);
      onSettingsBusy({ type: 'settingsBusy', busy: false });
      saveFails();

      // Both passwords stay typed after a failure, an error and a Cancel; Save anyway sends the whole form with them.
      const typedBoth = [' fake-wrong ', ' fake-proxy '];
      const stay = [passwords()];
      submitForm(true);
      onServerError({ type: 'serverError', form: settings.form.id, field: 'name', message: 'taken' });
      onSettingsBusy({ type: 'settingsBusy', busy: false });
      stay.push(passwords());
      onSettingsBusy({ type: 'settingsBusy', busy: false });
      submitForm(true);
      onSettingsBusy({ type: 'settingsBusy', busy: true });
      const whileRuns = [$('#form-save').disabled, $('#form-anyway').disabled, slotsSaying()];
      $('#settings-cancel').click();
      onServerCancelled({ type: 'serverCancelled', test: false });
      onSettingsBusy({ type: 'settingsBusy', busy: false });
      stay.push(passwords());
      check('login first: both passwords stay typed after a failure, an error and a Cancel, with the refusal said again', [stay, whileRuns, beside(), slotsSaying()],
        [[typedBoth, typedBoth, typedBoth], [true, true, []], ['Try again', true], ['secret']]);
      sent.length = 0;
      submitForm(true);
      const saveMsg = sent[0];
      onSettingsBusy({ type: 'settingsBusy', busy: false });
      sent.length = 0;
      $('#form-anyway').click();
      $('#form-anyway').click();
      const anywayMsg = sent[0];
      check('login first: Save anyway sends the whole form once, its passwords as typed and no key',
        [sent.length, anywayMsg.type, JSON.stringify({ ...anywayMsg, type: '', again: false }) === JSON.stringify({ ...saveMsg, type: '', again: false }),
          anywayMsg.secret, anywayMsg.proxySecret, anywayMsg.form === settings.form.id, /SHA256|ssh-/.test(JSON.stringify(anywayMsg))],
        [1, 'serverSaveAnyway', true, ' fake-wrong ', ' fake-proxy ', true, false]);
      // A save that couldn't be written: beside Save, all as it was, to be tried once more.
      onServerError({ type: 'serverError', form: settings.form.id, message: 'grab.conf couldn’t be written: access denied' });
      onSettingsBusy({ type: 'settingsBusy', busy: false });
      check('login first: a save that couldn\'t be written leaves the form as it was, its reason beside Save', [slotsSaying(), beside(), passwords(), $('#settings-banner').hidden],
        [['form'], ['Try again', true], typedBoth, true]);

      // Save anyway and Try again are for the login that failed: each of its fields withdraws them, and typed back they return.
      const withdrawn = [['#f-host', 'other.example'], ['#f-port', '23'], ['#f-user', 'other'], ['#f-secret', 'fake-wrong'], ['#f-proxy-host', '::1'], ['#f-proxy-port', '1081'],
        ['#f-proxy-user', 'other'], ['#f-proxy-secret', 'x'], ['#f-bind', '127.0.0.1']].map(([id, v]) => {
        const was = $(id).value;
        put(id, v);
        const changed = beside();
        put(id, was);
        return [changed, beside()];
      });
      const clicked = [['#f-auth button[data-auth="agent"]', '#f-auth button[data-auth="password"]'], ['#f-proxy button[data-proxy="none"]', '#f-proxy button[data-proxy="socks5"]']].map(([to, back]) => {
        $(to).click();
        const changed = beside();
        $(back).click();
        return [changed, beside()];
      });
      check('login first: Save anyway and Try again go as soon as a login field changes, and come back with it',
        [...withdrawn, ...clicked].every((x) => JSON.stringify(x) === '[["Save",false],["Try again",true]]'), true);
      // A key file, typed or chosen with Browse; a jump host chosen from the list.
      $('#f-auth button[data-auth="key"]').click();
      put('#f-key', 'C:/k1');
      saveFails({ field: 'keyFile' });
      const byKey = [beside()];
      put('#f-key', 'C:/k2');
      byKey.push(beside());
      onFilePicked({ type: 'filePicked', path: 'C:/k1' });
      byKey.push(beside());
      onFilePicked({ type: 'filePicked', path: 'C:/k3' });
      byKey.push(beside());
      $('#f-auth button[data-auth="password"]').click();
      $('#f-proxy button[data-proxy="jump"]').click();
      const through = (name) => {
        const list = $('#f-jump');
        if (![...list.options].some((o) => o.value === name)) list.append(new Option(name, name));
        list.value = name;
        list.dispatchEvent(new Event('change', { bubbles: true }));
      };
      through('Hop1');
      saveFails({ field: 'jump' });
      const byJump = [beside(), $('#f-jump').getAttribute('aria-describedby')];
      through('Hop2');
      byJump.push(beside());
      through('Hop1');
      byJump.push(beside());
      clearFieldErrors();
      byJump.push($('#f-jump').getAttribute('aria-describedby'));
      check('login first: ... so do another key file, typed or chosen, and another jump host', [byKey, byJump],
        [[['Try again', true], ['Save', false], ['Try again', true], ['Save', false]],
          [['Try again', true], 'error-jump jump-hint', ['Save', false], ['Try again', true], 'jump-hint']]);
      $('#f-proxy button[data-proxy="socks5"]').click();
      saveFails();
      put('#f-name', 'box2');
      put('#f-depth', '9');
      put('#f-conns', '3');
      put('#f-roots', '/srv');
      check('login first: ... the name, the depth, the connections and the folders are no login\'s', beside(), ['Try again', true]);
      put('#f-name', 'box');
      // One that can't be saved so; one that is down, which any Save asks again.
      saveFails({ saveAnyway: false });
      const refusedOnly = beside();
      saveFails({ field: 'host', refused: false, warning: '' });
      const down = beside();
      sent.length = 0;
      submitForm();
      onSettingsBusy({ type: 'settingsBusy', busy: false });
      check('login first: a failure that can\'t be saved shows no Save anyway; after one the server didn\'t refuse, Enter goes again', [refusedOnly, down, typesSent()],
        [['Try again', false], ['Save', true], ['serverSave']]);

      // Enter after a refused login says it again and sends nothing; a click does, marked as one.
      saveFails();
      sent.length = 0;
      clearFieldErrors();
      for (let i = 0; i < 3; i++) submitForm();
      const byEnter = [sent.length, slotsSaying(), passwords(), document.activeElement.id];
      submitForm(true);
      submitForm(true); // once more before the answer
      check('login first: Enter after a refused login says it again and never logs in; Try again does, once',
        [byEnter, sent.map((m) => [m.type, m.again])], [[0, ['secret'], typedBoth, 'f-secret'], [['serverSave', true]]]);
      fail();
      onSettingsBusy({ type: 'settingsBusy', busy: false });
      // A double click whose first login was refused before its second click.
      sent.length = 0;
      const clickAs = (detail) => $('#form-save').dispatchEvent(new MouseEvent('click', { detail, bubbles: true, cancelable: true }));
      clickAs(2);
      const bySecond = sent.length;
      clickAs(1);
      check('login first: the second click of a double click never makes another login', [bySecond, typesSent()], [0, ['serverSave']]);
      fail();
      onSettingsBusy({ type: 'settingsBusy', busy: false });
      // Enter held down is one Enter, also where the login that failed isn't one the server counted.
      const goesOn = (field, repeat) => $(field).dispatchEvent(new KeyboardEvent('keydown', { key: 'Enter', repeat, bubbles: true, cancelable: true }));
      check('login first: a held Enter saves once; in the folders\' box it goes on making lines',
        [goesOn('#f-secret', false), goesOn('#f-secret', true), goesOn('#f-roots', true)], [true, false, true]);
      document.dispatchEvent(new KeyboardEvent('keyup', { key: 'Enter' }));
      put('#f-secret', 'fake-other');
      sent.length = 0;
      submitForm();
      check('login first: another password goes by Enter too, as a new try', sent.map((m) => [m.type, m.again, m.secret]), [['serverSave', false, 'fake-other']]);
      onSettingsBusy({ type: 'settingsBusy', busy: false });

      // The question: a No leaves the form as it was; a Yes answers, then sends the whole form again (never a key).
      const ask = (over) => onHostKeys({ type: 'hostKeys', kind: 'add', form: settings.form.id, name: 'box', host: 'box.example', port: 22, case: 'new',
        fingerprints: [{ type: 'ED25519', hash: 'SHA256:x' }], lines: [], note: '', ...over });
      saveFails();
      submitForm(true);
      ask();
      const newWords = [$('#modal-title').textContent, $('#modal-ok').textContent, lines().slice(-1)[0]];
      sent.length = 0;
      closeModal(false);
      onSettingsBusy({ type: 'settingsBusy', busy: false });
      const no = [sent.map((m) => [m.type, m.trust]), passwords(), beside(), slotsSaying()];
      submitForm(true);
      ask();
      onSettingsBusy({ type: 'settingsBusy', busy: false });
      sent.length = 0;
      closeModal(true);
      const yes = [sent.map((m) => [m.type, m.trust, m.again]), sent[1].secret, sent[1].proxySecret, JSON.stringify(sent).includes('SHA256')];
      check('login first: Trust and log in answers, then sends the form again; Cancel leaves it as typed', [newWords, no, yes],
        [['Trust this server?', 'Trust and log in', 'grab logs in next, and keeps the key when this server is saved. From then on, searches and downloads refuse a ' +
          'server that presents another key.'], [[['serverConfirm', false]], [' fake-other', ' fake-proxy '].map((x, i) => (i ? x : 'fake-other')), ['Try again', true], ['secret']],
        [[['serverConfirm', true, null], ['serverSave', null, true]], 'fake-other', ' fake-proxy ', false]]);
      onSettingsBusy({ type: 'settingsBusy', busy: false });

      // A form that is left: both passwords empty, the host told which one; its late answers change nothing.
      const leave = [['Back', () => $('#settings-back').click()], ['Esc', () => document.dispatchEvent(new KeyboardEvent('keydown', { key: 'Escape', bubbles: true }))],
        ['Cancel', () => $('#form-cancel').click()], ['Settings closed', closeSettings], ['another form', () => openForm('Box')]].map(([, act]) => {
        if (!settings.open) openSettings();
        fill();
        submitForm(true);
        onSettingsBusy({ type: 'settingsBusy', busy: true });
        const { id } = settings.form;
        sent.length = 0;
        act();
        const told = [typesSent().slice(0, 2), sent[1] && sent[1].form === id, passwords()];
        onSettingsBusy({ type: 'settingsBusy', busy: false });
        return told;
      });
      check('login first: Back, Esc, Cancel, closing Settings and another form empty both passwords, stop what runs and tell the host',
        leave, leave.map(() => [['serverCancel', 'serverFormClosed'], true, ['', '']]));
      fill();
      const late = settings.form.id - 1;
      onServerLoginFailed({ type: 'serverLoginFailed', form: late, ...refusal });
      onServerError({ type: 'serverError', form: late, field: 'name', message: 'late' });
      onServerSaved({ type: 'serverSaved', form: late, name: 'Late' });
      onHostKeys({ type: 'hostKeys', kind: 'add', form: late, name: 'Late', host: 'x', port: 22, case: 'new', fingerprints: [], lines: [], note: '' });
      setStatus('');
      onServerCancelled({ type: 'serverCancelled', test: false, form: late });
      const lateCancel = says();
      onServerCancelled({ type: 'serverCancelled', test: false, form: settings.form.id });
      check('login first: Cancelled. of a form left before isn\'t said in the next one', [lateCancel, says()], ['', 'Cancelled.']);
      setStatus('');
      check('login first: late answers of a closed form change nothing in the next, and its keys aren\'t trusted',
        [!!settings.form, slotsSaying(), beside(), passwords(), $('#modal').hidden, $('#settings-banner').hidden, sent.map((m) => [m.type, m.trust])],
        [true, [], ['Save', false], typedBoth, true, true, [['serverConfirm', false]]]);

      // Hidden to the tray: the passwords go, the rest stays, and the form is another one for the host.
      saveFails();
      submitForm(true);
      ask();
      const hid = settings.form.id;
      sent.length = 0;
      onWindowHidden();
      onSettingsBusy({ type: 'settingsBusy', busy: false });
      const hidden = [typesSent(), sent[0].form === hid, passwords(), $('#modal').hidden, slotsSaying(), beside(), $('#f-host').value, $('#f-user').value,
        settings.form.id > hid];
      fail({ form: hid });
      check('login first: the window hidden to the tray empties both passwords, ends the question and the failure, and keeps the rest as typed',
        [hidden, slotsSaying()], [[['serverFormClosed'], true, ['', ''], true, [], ['Save', false], 'box.example', 'tester', true], []]);

      // Passwords go as typed, whatever they hold.
      const odd = ['Grüße-äöü', 'ტესტი', 'it\'s "quoted" \\ <b>', '🔑👨‍💻', ' at both ends '].map((pw) => {
        put('#f-secret', pw);
        put('#f-proxy-secret', pw);
        sent.length = 0;
        submitForm();
        onSettingsBusy({ type: 'settingsBusy', busy: false });
        return sent[0].secret === pw && sent[0].proxySecret === pw;
      });
      check('login first: umlauts, Georgian, quotes, emoji and spaces at the ends go to the host as typed', odd, [true, true, true, true, true]);

      // Another category in front: the banner says the failure as well, and nothing takes the focus.
      submitForm();
      showSettingsPage('updates');
      $('#update-auto').focus();
      fail();
      onSettingsBusy({ type: 'settingsBusy', busy: false });
      check('login first: with another category shown, the banner says the failure too and the focus stays', [$('#settings-banner .banner-text').firstChild.textContent,
        document.activeElement.id, slotsSaying()], [refusal.what, 'update-auto', ['secret']]);
      showSettingsBanner('');
      showSettingsPage('servers');

      // Saved: the form closes, both passwords gone, and the card has the login's line, with no Test on its way.
      settings.tests = {};
      const done = settings.form.id;
      sent.length = 0;
      onServerSaved({ type: 'serverSaved', form: done, name: 'Box' });
      const between = !!settings.tests.Box;
      settings.tests.Box = { type: 'serverTested', name: 'Box', ok: true, listed: '' };
      renderServers();
      const saved = [!!settings.form, passwords(), between, statusOf('Box')[1], typesSent()];
      settings.tests.Box = { type: 'serverTested', name: 'Box', ok: false, notYet: true, grabError: 'Box didn\'t <i>accept</i> it', grabHint: 'Check both.', grabDetail: 'd' };
      renderServers();
      check('login first: a save closes the form with the login\'s line on the card, or why it doesn\'t work yet', [saved, statusOf('Box')[1]],
        [[false, ['', ''], false, '✓ Connection OK', []], '✗ Not working yet: Box didn\'t <i>accept</i> itCheck both.Details: d']);
      onServerSaved({ type: 'serverSaved', name: 'Box', testing: true });
      check('login first: Trust… still says its Test runs', statusOf('Box')[1], 'Testing the connection…');
      settings.tests = {};
      openForm('Box');
      check('login first: Edit says that only a changed login is tried', $('#form-key').textContent,
        'If you change how grab logs in, saving logs in once first. Nothing is saved until that works.');
      closeForm();

      // The same with real clicks, keys and typed text: run_page_test.ps1's Invoke-FormPass.
      window.formTest = {
        open() {
          const over = $('#test-out');
          if (over) over.hidden = true;
          if (!settings.open) openSettings();
          settings.servers = [];
          onSettingsBusy({ type: 'settingsBusy', busy: false });
          openForm(null);
          sent.length = 0;
          return true;
        },
        at(sel) {
          const el = $(sel);
          el.scrollIntoView({ block: 'nearest' });
          const r = el.getBoundingClientRect();
          return [Math.round(r.left + Math.min(r.width / 2, 60)), Math.round(r.top + r.height / 2)];
        },
        // The host's word on what the form sent, `ms` later (0: at once).
        refuse(ms) {
          const say = () => { fail(); onSettingsBusy({ type: 'settingsBusy', busy: false }); };
          if (ms) setTimeout(say, ms); else say();
          return true;
        },
        // `ms` after each Save it is refused, as a server beside this PC does.
        refuseEach(ms) {
          const push = sent.push.bind(sent);
          sent.push = (m) => { const n = push(m); if (m.type === 'serverSave') this.refuse(ms); return n; };
          return true;
        },
        take() {
          const all = sent.splice(0).filter((m) => m.type.startsWith('serverSave'));
          return JSON.stringify({ sent: all.map((m) => [m.type, m.again, m.secret, m.host]), focus: document.activeElement.id, says: slotsSaying(), save: beside(),
            typed: $('#f-secret').value });
        },
        verdict(name, got, want) {
          const now = JSON.parse(got);
          const ok = Object.keys(want).every((k) => JSON.stringify(now[k]) === JSON.stringify(want[k]));
          return `${ok ? 'PASS' : 'FAIL'} server form real input: ${name}${ok ? '' : `: got ${got}, want ${JSON.stringify(want)}`}`;
        },
        end() {
          delete sent.push;
          if (settings.open) closeSettings();
          sent.length = 0;
          return true;
        },
      };
    }

    settings.servers = keyServers;
    settings.tests = keyTests;
    setStatus('');
    renderServers();
    clearTimeout(settings.savedTimer);
    settings.saved = null;
    closeSettings();

    // The update banner: × in each of its states but while an update runs; Later stays. The × hides
    // it until the backend's next word ('update', also sent on every page load), not until a queue
    // change draws it again; on a failure it is the old Close (the backend forgets it).
    const ub = $('#update-banner');
    const laterWas = state.updateLater;
    const updateWas = state.update;
    state.updateLater = '';
    // The host's 'update' message (as a page without onUpdate took it: its checks fail, the run goes on).
    const word = (over) => {
      const m = { type: 'update', version: '0.31.0', page: 'https://github.com/x/grab/releases/tag/v0.31.0', phase: '', error: '',
        completing: false, note: '', ...over };
      if (typeof onUpdate === 'function') onUpdate(m); else { state.update = m; renderUpdate(); }
    };
    const acts = () => [...ub.querySelectorAll('[data-act]')].map((b) => b.dataset.act);
    word({ state: 'available' });
    const uAvail = [ub.hidden, looks('#update-banner'), acts()];
    const uKeys = keysPass(xOf('#update-banner'));
    const uFocus = byKeys('#update-banner') === $('#results');
    const uClosed = [ub.hidden, state.update.state];
    renderUpdate(); // a queue change draws it again
    const uRedrawn = ub.hidden;
    word({ state: 'available' });
    const uSame = ub.hidden;
    word({ state: 'running', phase: 'downloading' });
    const uRunning = [ub.hidden, xOf('#update-banner'), ub.textContent];
    word({ state: 'installed' });
    const uInstalled = [ub.hidden, looks('#update-banner'), acts()];
    const uPointer = byPointer('#update-banner') === $('#query');
    renderUpdate();
    const uInstalledClosed = ub.hidden;
    // Beside running downloads every queue change draws it again: the cross, with the keys on it, stays
    // the same button (Restart grab too), so the keys and a press half done aren't lost.
    const queueWas = state.queue;
    state.queue = [file(901, { status: 'running', bytes: 1, total: 9 })];
    word({ state: 'installed' });
    const xHeld = xOf('#update-banner');
    if (xHeld) xHeld.focus();
    renderUpdate();
    onQueueDelta({ type: 'queueDelta', items: [{ ...state.queue[0], bytes: 2 }] });
    renderUpdate();
    const uKept = [!!xHeld && xOf('#update-banner') === xHeld, !!xHeld && document.activeElement === xHeld,
      ub.textContent.includes('running downloads continue')];
    if (xHeld) xHeld.blur();
    state.queue = queueWas;
    renderQueue();
    word({ state: 'installed' });
    const uInstalledBack = ub.hidden;
    word({ state: 'failed', error: '<b>SHA256SUMS.txt</b> didn’t match' });
    const uFailed = [ub.hidden, looks('#update-banner'), acts(), ub.textContent.includes('Close'), ub.querySelector('.text b'),
      ub.querySelector('.text').textContent];
    sent.length = 0;
    byKeys('#update-banner');
    const uDismissed = [ub.hidden, state.update.state, sent.map((m) => m.type)];
    word({ state: 'available' });
    ub.querySelector('[data-act="later"]').focus();
    ub.querySelector('[data-act="later"]').click();
    const uLater = [ub.hidden, document.activeElement === $('#results')];
    word({ state: 'available', version: '0.32.0' });
    const uNewer = ub.hidden;
    onUpdateChecked({ type: 'updateChecked', ok: true, available: true, text: 'grab 0.32.0 is available' });
    const uChecked = ub.hidden;
    xClick('#update-banner');
    onUpdateChecked({ type: 'updateChecked', ok: true, available: true, text: 'grab 0.32.0 is available' });
    const uCheckedAfterX = ub.hidden;
    check('strips: the update banner\'s × after its buttons (not while it runs); hidden until the next word on the update',
      [uAvail, uKeys, uFocus, uClosed, uRedrawn, uSame, uRunning, uInstalled, uPointer, uInstalledClosed, uInstalledBack],
      [[false, want, ['notes', 'update', 'later', 'close']], [true, true], true, [true, 'available'], true, false,
        [false, null, 'Updating to 0.31.0: downloading…'], [false, want, ['restart', 'close']], true, true, false]);
    check('strips: ... while installed, queue changes keep the button the keys are on', uKept, [true, true, true]);
    check('strips: ... a failure\'s × is its Close (sent once, the text escaped); Later stays; Check now finding one shows it again',
      [uFailed, uDismissed, uLater, uNewer, uChecked, uCheckedAfterX],
      [[false, want, ['update', 'close'], false, null, 'Update failed: <b>SHA256SUMS.txt</b> didn’t match'],
        [true, '', ['updateDismiss']], [true, true], false, false, false]);
    state.update = updateWas;
    state.updateLater = laterWas;
    state.updateClosed = false;
    renderUpdate();
    $('#update-result').className = 'muted';
    $('#update-result').textContent = '';

    // The import notice: Settings and the × (the old OK).
    const ib = $('#import-banner');
    const notice = 'Moved 2 servers from rclone.conf into grab.conf.\nrclone.conf is left as it was.';
    showImportBanner(notice);
    const iShown = [ib.hidden, looks('#import-banner'), [...ib.querySelectorAll('[data-act]')].map((b) => b.dataset.act), ib.querySelector('.text').textContent];
    const iKeys = keysPass(xOf('#import-banner'));
    const iFocus = byKeys('#import-banner') === $('#results');
    const iClosed = ib.hidden;
    showImportBanner(notice);
    const iSame = ib.hidden;
    const iPointer = byPointer('#import-banner') === $('#query');
    const iClosed2 = ib.hidden;
    showImportBanner('<img src=x>');
    const iText = [ib.querySelector('img'), ib.querySelector('.text').textContent];
    showImportBanner('');
    check('strips: the import notice\'s × (its OK); the notice said again shows it',
      [iShown, iKeys, iFocus, iClosed, iSame, iPointer, iClosed2, iText],
      [[false, want, ['settings', 'close'], notice], [true, true], true, true, false, true, true, [null, '<img src=x>']]);
    $('#results').blur();
    sent.length = 0;
  }

  panel.style.width = '1250px';
  state.queue = [
    folder({ id: 11, name: 'season', phase: '', files: { total: 304, queued: 290, running: 4, paused: 0, done: 8, failed: 1, skipped: 1 }, bytes: 31457280, total: 104857600 }),
    file(12, { status: 'queued', position: 1, total: 20971520 }),
    file(13, { status: 'paused', bytes: 5242880, total: 20971520, waiting: '1 file already here differs from the server’s. Resume to choose: replace, keep both, or skip.', ask: { count: 1, files: [] } }),
    file(14, { status: 'failed', bytes: 0, total: 20971520, error: 'the server keeps refusing connections' }),
    file(15, { status: 'done', bytes: 20971520, total: 20971520, check: 'ok', note: 'checksum verified (MD5)' }),
    folder({ id: 16, name: 'other', status: 'paused', speed: 0, eta: null }),
  ];
  renderQueue();
  feed(11, [
    { path: 'S01/e01.mkv', size: 31457280, status: 'done', bytes: 31457280, verified: true },
    { path: 'S01/e02.mkv', size: 31457280, status: 'running', bytes: 10485760 },
    { path: 'S01/e03.mkv', size: 31457280, status: 'failed', bytes: 0, error: 'permission denied' },
    { path: 'S01/e04.mkv', size: 31457280, status: 'queued', bytes: 0, local: 'S01\\e04 (2).mkv', named: true },
    { path: 'S01/notes.txt', size: 2048, status: 'skipped', bytes: 0 },
  ]);
  feed(16);
  delta(11, [[1, FS.running, 10485760, 2097152, 10, 2]]);
  window.shotReady = true;
} catch (e) {
  failed++;
  out.push(`EXCEPTION ${e && e.stack}`);
}
const pre = document.createElement('pre');
pre.id = 'test-out';
pre.textContent = `${failed ? 'FAILED' : 'ALL PASS'} (${failed})\n${out.join('\n')}`;
document.body.append(pre);
})();
