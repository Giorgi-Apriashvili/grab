'use strict';
// grab-gui front end. Talks to the C++ backend (src/gui/app.cpp) with JSON messages:
//   to backend:   init, prefs, search, cancelSearch, refreshLists, browse, suggest, pickFolder, enqueue, cancelItem,
//                 pauseItem, resumeItem, retryItem {id} (or {ids}: several rows, one click), pauseAll, resumeAll, cancelAll,
//                 setParallel, setLimit, setSchedule, setVerify, moveItem, setPriority, clearFinished, openFolder, copyText,
//                 watchFiles, unwatchFiles, fileAction, setFilePriority, showFile, openFile, openDir, setExpanded,
//                 resolveExisting (a When done Move's: {move: true}), play, previewCancel, uploadPick, uploadDrop,
//                 uploadCheckCancel, uploadStart, setUploadExisting, setTheme,
//                 When done per download: setAfter {ids, what, value} (AFTER-DOWNLOAD.md section 9),
//                 Browse's changes on servers: filesAccount, filesRename, filesMkdir, filesLook, filesPaste,
//                 filesSize, filesDelete, filesProps, filesHash, filesCancel,
//                 Quick access: pinsAdd, pinsRemove, pinsRename, pinsMove, pinsClear,
//                 save-to rules: saveToAdd, saveToChange, saveToRemove (Browse's menus and Settings → Transfers, SAVETO.md 3.5),
//                 updates: updateCheckNow, setUpdateCheck, updateStart, updateRestart, updateDismiss, openReleasePage,
//                 settings: servers, serverSave, serverSaveAnyway, serverFormClosed, serverConfirm, serverCancel, serverTrust, serverHostKey,
//                 serverTest, serverForgetLimit, serverRemove, serverDefault, pickFile, openConfig, setSetting,
//                 logging: pickSaveFile, openFolder {which: 'log'}, clearLogs,
//                 about and What's new: openLink {which}, licence {which}, copyVersionInfo, openFolder {which: 'settings'}
//   from backend: init, searchResult, searchError, browseResult, listFailed (a file list's refresh that a refused
//                 login ended: nothing runs again), suggestions, activity, folderPicked, queue, queueDelta,
//                 files, fileDelta, speed, openAsk, downloadsNote, error, update, spaceShort, existing,
//                 updateChecked, limit, played, uploadCheck, uploadExisting, theme, pageRestored (from the window itself),
//                 afterSet (the answer to setAfter),
//                 filesAccount, filesDone, filesProgress, pins, saveTo,
//                 Settings' answers to its changes: verify, updateCheck, parallel, schedule, setting (and theme, uploadExisting),
//                 locale (Windows' date patterns again, after a change in Region settings),
//                 settings: servers, settingsBusy, serverReaching, serverCancelled, hostKeys, keyChanged, serverSaved,
//                 serverLoginFailed, serverTested, limitForgotten, serverError, filePicked, importBanner,
//                 windowHidden (to the tray: an open server form's passwords go),
//                 logging: fileSaved, logStatus, logsCleared,
//                 updates' last check: updateStatus; about: licence, versionInfoCopied

const $ = (sel) => document.querySelector(sel);
const ROW = 32; // keep in sync with --row in app.css

const state = {
  remotes: [],
  remote: '',
  destinations: {},
  defaultDest: '',
  hits: [],
  // Browse's picks, by row key, and the ticking state (SELECTION.md; "selection" below).
  picks: newPicks(),
  cursor: -1, // the keyboard's place: a row index (never a pick by itself: a new list has none)
  // The rows' order: key '' (the default), name, size or modified. A Size sort's `then` is the
  // sort before it, which orders the folders (they have no size); null for their default order.
  sort: { key: '', dir: 'asc', then: null },
  // What the list shows: file types (icon kinds, 'folder', 'file' for others) and size bounds in
  // bytes (null: none), with the size fields' text. For the window's run; a recent search
  // brings its own.
  filters: { kinds: new Set(), min: null, max: null, minText: '', maxText: '' },
  results: [],           // the search's hits before the filters
  filterTotal: 0,        // the rows before the filters (after the words that filter a folder)
  recent: [],            // recent searches, newest first (the backend keeps them sealed)
  recentLoaded: false,
  recentSel: -1,
  pendingSearch: null,   // a recent search, run once its folder is open
  searchId: 0,
  searching: false,
  searchStarted: 0,
  lastQuery: '',
  queue: [],
  parallel: 4,
  totalSpeed: 0,         // what all downloads receive now, bytes/s (the backend's 'speed')
  upSpeed: 0,            // what the servers acknowledged of all uploads now (its 'up')
  // The two limits that apply now, downloads' (↓) and uploads' (↑), as the backend's "limit"
  // message has them: on, mibps (own setting, speed schedule or a change), source, until, nextMiBps.
  limits: { down: { on: false, mibps: 5 }, up: { on: false, mibps: 5 } },
  schedule: [],          // speed schedule rules, as the backend keeps them ('mibps' ↓, 'upMiBps' ↑)
  uploadExisting: 'ask', // Settings → Uploads: a file already on the server (ask, replace, different, newer, skip, both)
  theme: 'auto',         // Settings → Appearance: auto (follow Windows), light or dark
  browseLive: false,     // Settings → Interface: each folder opened is listed from the server (freshly)
  // What grab does when the queue ends, as the host's whenDone says it (AFTER-DOWNLOAD.md 3.14): the
  // choice, what this PC can do ({ sleep|hibernate|shutdown: { offered, ready, why } }) and the
  // countdown while one runs.
  whenDone: { action: 'none', power: {}, countdown: null },
  update: { state: '' }, // the backend's update banner: state, version, page, phase, error, completing, note
  lists: [],             // the last search's sources per server: age, live, refreshing, error, notes
  updateLater: '',       // "Later": the version it was pressed for, hidden until grab starts again
  updateClosed: false,   // its ×: hidden until the backend's next word on the update
  // Browse mode: the folder shown, and what it holds. `server` '' is All servers' own top (the
  // servers themselves); `top` a server's top; `under` a search below the folder, while its
  // results show; `typed` the server of an address typed in the path bar, until its answer;
  // `wordsFrom` the folder's place before the search box's words filtered it (placeNow); `refused`
  // why the server couldn't be asked for the folder, and `listRefused` why its list's refresh failed,
  // when that was a refused login (refusedWords).
  browse: {
    id: 0, server: '', path: '', top: true, crumbs: [], items: [], severalRoots: false,
    source: '', age: 0, unreached: false, refused: '', refreshing: false, listError: '', listRefused: '', error: '', hint: '', detail: '', loading: false,
    under: null, pendingSelect: null, pendingUnpicked: false, pendingPicks: null, keepSelection: false, typed: null, wordsFrom: null,
    uploadable: false, // the backend's word: the folder shown takes uploads (not the made-up top of several roots)
  },
  // The path bar as a field (the address bar): `typed` the text typed (the suggestions follow
  // it; '' untouched), `field` the field's own text (what was typed, or the address it opened
  // with), `shown` the suggestions ({ label, text, server } or a pin's { label, text, where, pin:
  // { server, path } }), `sel` the highlighted one, `cache` the folder names per "server\nparent"
  // (null while asked), `want` the key last needed, `error` why the last address (or pin) failed,
  // `unpin` the pin it was when it isn't there or can't be listed ({ server, path }, else null).
  addr: { editing: false, typed: '', field: '', shown: [], sel: -1, cache: new Map(), want: '', error: '', unpin: null },
  // Browse's last folder per server while the window runs (absent: its top); '*' -> the server
  // All servers had open. Not kept across starts: each start opens a server at its top.
  browsePaths: {},
  // The save-to rules as the backend has them (SAVETO.md 3.4): { server: { home, rules: [{ folder,
  // to }] } }, `home` the login folder it matches them by. From every init and after every change
  // ("saveTo"); the backend owns the list, the page never sends it.
  saveTo: {},
  // Back and Forward: one history for the window (all servers) while it runs. `cur` the place
  // Browse is at or opening; `back` and `fwd` the places before and after it, nearest last. A
  // place: { remote (the server picker's choice), server, path, top, cursorKey, scroll, shown }.
  nav: { back: [], fwd: [], cur: null },
};

// Browse's changes on servers (SERVER-OPS.md, chunk 2; see "Browse's changes on a server" below).
const ops = {
  token: 0,
  // Each server's account as the backend said once Browse opened it: { readOnly, free }. Absent:
  // not asked yet, or the last ask failed (asked again the next time). `asking`: asked now.
  accounts: new Map(),
  asking: new Set(),
  // What Cut or Copy holds: { server, op: 'cut' | 'copy', items: [{ path, name, dir }], keys: the
  // cut rows' rowKey, faded until pasted }.
  clip: null,
  running: null,    // the change (or a paste's look) running: { token, op, what, text, progress }
  result: null,     // the last one's result in the footer: { text, bad, title, until }
  // Said while one runs (a refusal, a pin's "Unpinned tv · Undo"), over its progress for a while:
  // { text, bad, title, act, until, queue }; `queue`: the change that just ended says its result
  // after it, rather than cut an Undo short.
  over: null,
  waits: new Map(), // token -> { done(msg), progress(msg) }: who takes the backend's answers
};

// Quick access (PINS.md, chunk 2; see "Quick access" below). `pins`: each server's pinned folders
// in the user's order, as the backend keeps them ({ server: [{ path, name? }] }, grab.conf's servers
// only); `gone`: "server\npath" -> why a pin didn't open this session ('not found', 'can’t be
// listed'), dimmed until it opens again; `open`: the list shown, `sel` its highlighted row (-1
// none); `drag`: a press or drag on a row; `want`: the change asked for, said in the footer once
// the backend's list shows it done ({ done(), text, act }); `follow`: "server\npath" of a pin
// moved, whose row stays highlighted.
const quick = { pins: {}, gone: new Map(), open: false, sel: -1, drag: null, want: null, follow: '', asking: null };
// Beside a pin's "Not found on Main: …" (the footer, the address field's list).
const UNPIN_GONE = ' · <button type="button" class="link" data-act="unpin-gone">Unpin</button>';

// ---- helpers -----------------------------------------------------------------------------

const webview = window.chrome && window.chrome.webview;
function send(msg) { if (webview) webview.postMessage(msg); }

// Bidi controls in a server's text shown as marks, so a name can't read backwards:
// "invoice⟨U+202E⟩fdp.exe", not "invoiceexe.pdf" (review G51; the tray does the same).
// So are the characters that only make a name look like another: the zero-width space, the word joiner and
// the invisible operators, the BOM, the soft hyphen. Not the joiners and variation selectors, which Persian and
// Indic words and emoji are written with (local_name.cpp's zero_width).
const HIDDEN = /[\u00AD\u061C\u200B\u200E\u200F\u202A-\u202E\u2060-\u2064\u2066-\u2069\uFEFF]/g;
const hiddenMark = (c) => `⟨U+${c.codePointAt(0).toString(16).toUpperCase().padStart(4, '0')}⟩`;
function bidiVisible(s) {
  return String(s).replace(HIDDEN, hiddenMark);
}

// Text as an attribute's value, exactly as it is: a server's name to find it by (data-name, an option's value).
function escAttr(s) {
  return String(s).replace(/[&<>"']/g, (c) => ({ '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c]));
}

function esc(s) {
  return escAttr(bidiVisible(s));
}

// A server's name or user shown by itself: every character that shows nothing and every space that isn't the plain
// one marked, as Add refuses them. The same ones as local::shown's (local_name.cpp: invisible, is_bidi and
// hidden's spaces): change both together.
const UNSEEN = new RegExp('[\\u00A0\\u00AD\\u034F\\u061C\\u115F\\u1160\\u1680\\u17B4\\u17B5\\u180B-\\u180E\\u2000-\\u200F\\u2028-\\u202F' +
  '\\u205F-\\u206F\\u3000\\u3164\\uFE00-\\uFE0F\\uFEFF\\uFFA0\\uFFF9-\\uFFFB\\u{E0000}-\\u{E007F}\\u{E0100}-\\u{E01EF}]', 'gu');
function nameVisible(s) {
  return String(s).replace(UNSEEN, hiddenMark);
}
function escName(s) {
  return escAttr(nameVisible(s));
}

// ---- formats: Settings → Interface's dates and sizes (SETTINGS.md 3.6) ----------------------
// How the window writes what it shows: `date` 'iso' ("2026-11-30 14:05", grab's own) or 'windows'
// (the user's own short date and time from Windows' regional format: `locale`, the patterns and
// names the backend reads at init and again when Windows says they changed); `size` 'iec' (KiB,
// MiB: 1024, grab's own), 'explorer' (KB, MB as File Explorer writes them: 1024) or 'si' (kB, MB:
// 1000). What is typed stays MiB whatever this says: the speed limits, the schedule, the size
// filter. The grab command keeps ISO and KiB.
const formats = { date: 'iso', size: 'iec', locale: null };
const SIZE_STYLES = {
  iec: { base: 1024, units: ['KiB', 'MiB', 'GiB', 'TiB', 'PiB'] },
  explorer: { base: 1024, units: ['KB', 'MB', 'GB', 'TB', 'PB'] },
  si: { base: 1000, units: ['kB', 'MB', 'GB', 'TB', 'PB'] },
};
const sizeStyle = (style) => SIZE_STYLES[style] || SIZE_STYLES.iec;
// As written with one decimal: 1023.96 KiB would read "1024.0 KiB", which is the next unit's 1.0.
const fullStep = (v, base) => Math.round(v * 10) / 10 >= base;

// "512 B", "1.5 KiB", "12.4 GiB" (util::format_size's rules), in the window's style or `style`.
function fmtSize(bytes, style = formats.size) {
  if (bytes == null) return '';
  const s = sizeStyle(style);
  if (bytes < s.base) return `${bytes} B`;
  let v = bytes / s.base, u = 0;
  while (fullStep(v, s.base) && u < s.units.length - 1) { v /= s.base; ++u; }
  return `${v.toFixed(1)} ${s.units[u]}`;
}

function fmtEta(sec) {
  if (sec == null || !isFinite(sec)) return '';
  sec = Math.round(sec);
  if (sec < 60) return `${sec} s left`;
  const m = Math.round(sec / 60);
  if (m < 60) return `${m} min left`;
  return `${Math.floor(m / 60)} h ${m % 60} min left`;
}

function parentOf(path) {
  const i = path.lastIndexOf('/');
  return i <= 0 ? (i === 0 ? '/' : '') : path.slice(0, i);
}

function currentRemote() { return state.remotes.find((r) => r.name === state.remote); }
const ALL = '*'; // "All servers" in the server picker

// "45 s", "12 min", "3 h", "2 days"
function fmtAge(sec) {
  if (sec < 90) return `${Math.max(0, Math.round(sec))} s`;
  if (sec < 90 * 60) return `${Math.round(sec / 60)} min`;
  if (sec < 36 * 3600) return `${Math.round(sec / 3600)} h`;
  return `${Math.round(sec / 86400)} days`;
}

const pad2 = (n) => String(n).padStart(2, '0');

// A last-modified time (Unix seconds) in local time: "2026-10-16 14:32", with `seconds`
// "2026-10-16 14:32:05"; like Windows (`style` 'windows', the window's choice by default) the
// user's short date and short time ("16.10.2026 14:32"), with `seconds` their long time; '' when
// unknown. Columns sort by the time, never by this text.
function fmtDate(sec, seconds = false, style = formats.date) {
  if (!Number.isFinite(sec) || sec <= 0) return '';
  const d = new Date(sec * 1000);
  if (Number.isNaN(d.getTime())) return '';
  const l = formats.locale;
  if (style === 'windows' && l && l.shortDate) {
    const time = (seconds && l.longTime) || l.shortTime || 'HH:mm';
    return `${fmtPattern(d, l.shortDate, l)} ${fmtPattern(d, time, l)}`;
  }
  const text = `${d.getFullYear()}-${pad2(d.getMonth() + 1)}-${pad2(d.getDate())} ${pad2(d.getHours())}:${pad2(d.getMinutes())}`;
  return seconds ? `${text}:${pad2(d.getSeconds())}` : text;
}

// Date `d` in a Windows date or time pattern (LOCALE_SSHORTDATE and the like): d dd ddd dddd, M
// MM MMM MMMM, y yy yyyy, h hh H HH, m mm, s ss, t tt, g gg (the era), and text in single quotes
// ('' is a quote). Anything else is written as it stands. `names`: the locale's months, days, AM/PM
// and era as the backend sends them (English when it has none; no era then); a month written out
// takes its genitive form in a pattern that has the day's number ("d MMMM": "1 января").
const EN_NAMES = {
  months: ['January', 'February', 'March', 'April', 'May', 'June', 'July', 'August', 'September', 'October', 'November', 'December'],
  monthsShort: ['Jan', 'Feb', 'Mar', 'Apr', 'May', 'Jun', 'Jul', 'Aug', 'Sep', 'Oct', 'Nov', 'Dec'],
  days: ['Sunday', 'Monday', 'Tuesday', 'Wednesday', 'Thursday', 'Friday', 'Saturday'],
  daysShort: ['Sun', 'Mon', 'Tue', 'Wed', 'Thu', 'Fri', 'Sat'],
  am: 'AM',
  pm: 'PM',
};
function fmtPattern(d, pattern, names = {}) {
  const own = (list, i) => (Array.isArray(names[list]) && names[list][i]) || '';
  const name = (list, i) => own(list, i) || EN_NAMES[list][i];
  const ampm = d.getHours() < 12 ? (names.am ?? EN_NAMES.am) : (names.pm ?? EN_NAMES.pm);
  const plain = String(pattern).replace(/'(?:[^']|'')*'?/g, '');
  const genitive = /(?:^|[^d])d{1,2}(?!d)/.test(plain);
  let out = '';
  for (let i = 0; i < pattern.length;) {
    const c = pattern[i];
    if (c === "'") {
      if (pattern[i + 1] === "'") { out += "'"; i += 2; continue; }
      // Quoted text, to the next lone quote (or the end); '' inside it is a quote.
      let j = i + 1;
      while (j < pattern.length) {
        if (pattern[j] !== "'") out += pattern[j++];
        else if (pattern[j + 1] === "'") { out += "'"; j += 2; } else { ++j; break; }
      }
      i = j;
      continue;
    }
    let n = 1;
    while (pattern[i + n] === c) ++n;
    i += n;
    const y = d.getFullYear();
    const h = d.getHours();
    switch (c) {
      case 'd': out += n === 1 ? d.getDate() : n === 2 ? pad2(d.getDate()) : name(n === 3 ? 'daysShort' : 'days', d.getDay()); break;
      case 'M':
        out += n === 1 ? d.getMonth() + 1 : n === 2 ? pad2(d.getMonth() + 1)
          : n === 3 ? name('monthsShort', d.getMonth()) : (genitive && own('monthsGenitive', d.getMonth())) || name('months', d.getMonth());
        break;
      case 'y': out += n === 1 ? y % 100 : n === 2 ? pad2(y % 100) : String(y).padStart(4, '0'); break;
      case 'h': out += n === 1 ? (h % 12 || 12) : pad2(h % 12 || 12); break;
      case 'H': out += n === 1 ? h : pad2(h); break;
      case 'm': out += n === 1 ? d.getMinutes() : pad2(d.getMinutes()); break;
      case 's': out += n === 1 ? d.getSeconds() : pad2(d.getSeconds()); break;
      case 't': out += n === 1 ? [...ampm].slice(0, 1).join('') : ampm; break;
      case 'g': out += names.era ?? ''; break; // the era ("A.D."), as Windows writes it; none: nothing
      default: out += c.repeat(n);
    }
  }
  return out;
}

// ---- header: the server ------------------------------------------------------------------

function renderRemotes() {
  const sel = $('#remote');
  const all = state.remotes.length > 1
    ? `<option value="${ALL}"${state.remote === ALL ? ' selected' : ''}>All servers</option>` : '';
  sel.innerHTML = all + state.remotes.map((r) =>
    `<option value="${escAttr(r.name)}"${r.name === state.remote ? ' selected' : ''}>${escName(r.name)}</option>`).join('');
  renderRemoteInfo();
}

function renderRemoteInfo() {
  const info = $('#remote-info');
  const r = currentRemote();
  renderDest(); // this server's Save to, or where its rules send the selection
  if (state.remote === ALL) {
    info.hidden = false;
    info.classList.remove('error');
    info.textContent = `${state.remotes.length} servers · from their file lists`;
    info.title = '';
    return;
  }
  if (!r) { info.hidden = true; return; }
  info.hidden = false;
  info.classList.toggle('error', !!r.error);
  info.textContent = r.error ? 'misconfigured' : `${nameVisible(r.user)}@${bidiVisible(r.host)} · ${SEARCH_TEXT[r.method] || SEARCH_TEXT.probe}`;
  info.title = r.error || '';
}

// The search box: its placeholder names the folder; ✕ shows with words typed, results shown or
// a search running, and a spinner while one runs.
function renderSearchBox() {
  const q = $('#query');
  const top = state.browse.server && !state.browse.crumbs.length; // a server's name, else a folder's
  q.placeholder = `Search ${top ? nameVisible(browseHere()) : bidiVisible(browseHere())}`;
  q.title = 'Typing filters this folder. Enter searches it and every folder below it; Esc goes back.';
  $('#search-clear').hidden = !q.value && !state.browse.under && !state.searching;
  $('#search-spin').hidden = !state.searching;
}

function exactOn() { return $('#exact').getAttribute('aria-pressed') === 'true'; }

// ---- banner and search -------------------------------------------------------------------

// A message strip's × (the banners over Browse and Settings, the update and import notices): a
// button after the message, so Tab reaches it there and Enter or Space press it. It hides the strip
// until its next message: a new one, or the same one said again, shows it again. The update banner
// while it runs has none: it ends by itself, and with grab closing and opening again.
const STRIP_X = '<button type="button" class="strip-x" data-act="close" title="Close" aria-label="Close"><svg viewBox="0 0 16 16" ' +
  'width="12" height="12" aria-hidden="true"><path d="M4 4l8 8M12 4l-8 8" stroke="currentColor" stroke-width="1.6" stroke-linecap="round"/></svg></button>';

// Closes a strip by its × (`hide` hides it): the keys, on the × then, go on from Settings' category
// or from Browse's list, never the page's body.
function closeStrip(strip, hide) {
  const held = strip.contains(document.activeElement);
  hide();
  if (held) (settings.open ? $(`#tab-${settings.page}`) : $('#results')).focus({ preventScroll: true });
}
// A pointer press on a × leaves the keys where they were (the search box, the address bar), as Exact
// and the search box's ✕ do: only a × the keyboard was on hands them to the list or the category.
for (const id of ['#banner', '#settings-banner', '#update-banner', '#import-banner']) {
  $(id).addEventListener('mousedown', (ev) => { if (ev.target.closest('.strip-x')) ev.preventDefault(); });
}

// `text` into `el` and, for a server that can't be reached (ADD-SERVER.md 5.6), what to check under it
// and the library's own words in a Details line; `warning`: what to know before trying again. A server's
// words may be in any of them.
function showProblem(el, text, hint = '', detail = '', warning = '') {
  el.textContent = bidiVisible(text || '');
  for (const [cls, line] of [['problem-hint', hint], ['problem-warning', warning], ['problem-detail', detail && `Details: ${detail}`]]) {
    if (!line) continue;
    const more = document.createElement('span');
    more.className = cls;
    more.textContent = bidiVisible(line);
    el.append(more);
  }
}

// A server's address with its port, an IPv6 one in brackets: "[2001:db8::1]:22".
function hostPort(host, port) {
  return `${String(host).includes(':') ? `[${host}]` : host}:${port}`;
}

function showBanner(text, hint = '', detail = '') {
  const b = $('#banner');
  b.hidden = !text;
  showProblem(b.querySelector('.banner-text'), text, hint, detail);
}
$('#banner').addEventListener('click', (ev) => {
  if (ev.target.closest('.strip-x')) closeStrip(ev.currentTarget, () => showBanner(''));
});

function setSearching(on) {
  state.searching = on;
  renderSearchBox();
  renderEmpty();
}

// A search still running stops, and its answer, still on its way, is ignored.
function stopSearch() {
  if (state.searching) {
    send({ type: 'cancelSearch' });
    setSearching(false);
  }
  state.searchId += 1;
}

// Enter in the search box: this folder and every folder below it (searchBelow); with no words,
// back to the folder.
function startSearch() {
  const query = $('#query').value.trim();
  if (!query) {
    closeBelow();
    $('#query').focus();
    return;
  }
  searchBelow(query);
}

// Where the results came from: "from the file list, 3 min old · refreshing…", per server under
// All servers; failures in red.
function renderListStatus() {
  const el = $('#list-status');
  const lists = state.lists;
  const refreshing = lists.filter((l) => l.refreshing).map((l) => l.remote);
  const parts = [];
  if (state.remote === ALL) {
    const aged = lists.filter((l) => typeof l.age === 'number');
    if (aged.length) parts.push(`from file lists, up to ${fmtAge(Math.max(...aged.map((l) => l.age)))} old`);
    const missing = lists.filter((l) => typeof l.age !== 'number' && !l.live && l.refreshing).map((l) => l.remote);
    if (missing.length) parts.push(`fetching the lists of ${missing.join(', ')}`);
    else if (refreshing.length) parts.push(`refreshing ${refreshing.join(', ')}`);
  } else if (lists.length) {
    const l = lists[0];
    if (typeof l.age === 'number') parts.push(`from the file list, ${fmtAge(l.age)} old`);
    if (l.refreshing) parts.push(l.live || typeof l.age !== 'number' ? 'building the file list' : 'refreshing');
  }
  // What a lookup couldn't look at (folders it couldn't read, a search root, link loops): the
  // first, and all of them in the tooltip.
  const notes = lists.flatMap((l) => (l.notes || []).map((n) => `${state.remote === ALL ? `${l.remote}: ` : ''}${n}`));
  if (notes.length) parts.push(`not searched: ${notes[0]}${notes.length > 1 ? ` (and ${notes.length - 1} more)` : ''}`);
  const errors = lists.filter((l) => l.error).map((l) => `${state.remote === ALL ? `${l.remote}: ` : ''}${l.error}`);
  el.innerHTML = (refreshing.length ? '<span class="spinner"></span>' : '') + esc(parts.join(' · ')) +
    (errors.length ? `${parts.length ? ' · ' : ''}<span class="bad">list refresh failed: ${esc(errors.join('; '))}</span>` : '');
  el.title = [...errors, ...notes].join('\n');
  $('#refresh-lists').hidden = !lists.some((l) => typeof l.age === 'number') || refreshing.length > 0;
}

function onSearchResult(msg) {
  if (msg.id !== state.searchId) return;
  if (!state.browse.under) return; // the results were closed
  // An update (the same search after a list refresh) keeps the picks and cursor by path.
  const cursorKey = msg.update && cursorFollows() && state.hits[state.cursor] ? rowKey(state.hits[state.cursor]) : null;
  const shown = msg.update && cursorShown(); // a sorted update can move the cursor row far away
  msg.hits.forEach((h, i) => { h.ord = i; }); // best match first: the default order
  state.results = msg.hits;
  state.filterTotal = msg.hits.length;
  state.hits = sortRows(applyFilters(msg.hits, false));
  state.lists = msg.lists || [];
  if (msg.update) {
    const c = cursorKey ? state.hits.findIndex((h) => rowKey(h) === cursorKey) : -1;
    state.cursor = c >= 0 ? c : (state.hits.length ? 0 : -1);
    picksFollowList();
  } else {
    state.cursor = state.hits.length ? 0 : -1;
    picksNew();
  }
  // The hits' servers' accounts, for the menus' greying (each asked once a session): an All
  // servers search can hold hits of a server Browse hasn't opened.
  for (const s of new Set(msg.hits.map(serverOf))) if (state.remotes.some((r) => r.name === s)) askAccount(s);
  // Before rendering: an empty result shows "No files matching …" from these.
  const n = msg.hits.length;
  const noun = `result${n === 1 ? '' : 's'}`;
  const live = state.lists.length && state.lists.every((l) => l.live);
  state.resultNote = live ? `${fmtNum(n)} ${noun} in ${(msg.elapsedMs / 1000).toFixed(1)} s` : `${fmtNum(n)} ${noun}`;
  renderBrowseBar();
  renderListStatus();
  if (state.searching) setSearching(false);
  if (!msg.update) $('#results').scrollTop = 0;
  renderRows(); // also renders the summary
  if (shown) keepInView(state.cursor); // after renderRows sized the list; scrolling draws again
  if (!msg.update && state.hits.length) $('#results').focus();
}

function onSearchError(msg) {
  if (msg.id !== state.searchId) return;
  const u = state.browse.under;
  // Shown where results would be.
  if (u) Object.assign(u, { error: msg.cancelled ? 'Search stopped.' : msg.message, hint: msg.hint || '', detail: msg.detail || '' });
  else if (!msg.cancelled) showBanner(msg.message, msg.hint, msg.detail);
  state.resultNote = msg.cancelled ? 'Search stopped' : '';
  setSearching(false);
  renderSummary();
}

// ---- results list (virtualized: only rows in view exist in the DOM) ---------------------

// A scroll or a new size: the rows in view drawn again, nothing else (the footer's numbers change
// only with the picks or the list).
let renderQueued = false;
function scheduleRows() {
  if (renderQueued) return;
  renderQueued = true;
  requestAnimationFrame(scrollFrame);
}

function scrollFrame() {
  renderQueued = false;
  drawRows();
}

// The Modified column fits the dates as the window writes them: ISO's 108 px, wider for a Windows
// pattern with names or AM/PM ("Wed 30.11.2026 10:58 PM"), at most DATE_COL.max, past which a date
// ends in "…" with the whole of it in its tooltip. Measured over a date in each month and on each
// weekday, two-digit days and hours. The probe goes in the body, which is always laid out: a date
// format changes in Settings, which hides the list (the rows have the body's font).
const DATE_COL = { min: 108, max: 220 };
function fitDateColumn() {
  const probe = document.createElement('span');
  probe.className = 'modified';
  probe.style.cssText = 'position: absolute; left: -9999px; top: 0; visibility: hidden; white-space: nowrap;';
  document.body.append(probe);
  let width = 0;
  for (let m = 0; m < 12; ++m) {
    probe.textContent = fmtDate(new Date(2026, m, 28 - (m % 7), 22, 58).getTime() / 1000);
    width = Math.max(width, probe.getBoundingClientRect().width);
  }
  probe.remove();
  const px = Math.min(DATE_COL.max, Math.max(DATE_COL.min, Math.ceil(width) + 4));
  document.documentElement.style.setProperty('--date-col', `${px}px`);
}

// The keyboard's place (the cursor row's bar and frame, in Browse's list and the Downloads table)
// shows only while the keys are in use, as Windows shows focus rings to keyboard users: html.keys,
// set by a key anywhere (a Tab into a list, an arrow, a word typed in the search box) and cleared by
// any press of the mouse or a pen. The cursor stays where it is, so the next key shows it again on
// the same row and the arrows go on from it. Ctrl, Shift and the like alone don't count (a
// Ctrl+click or Shift+click holds one, and Windows repeats it while held), nor does Esc, which
// unselects and closes: the frame it left would be the one a click took away. :focus-visible won't
// do (Edge 158): a click on a list that already has the focus leaves it on, Shift alone turns it on
// and Ctrl+↓ (the cursor moved alone) doesn't; and the bar shows with the focus elsewhere too (in
// the search box). Nor do the keys that are not use of the page: volume and media keys (Chromium
// sends them to the focused page), the launch keys, Print Screen, and a Win+ combination whose key
// reaches the page; the Browser Back and Forward keys do count (they move in Browse).
const NOT_KEYS = new Set(['Shift', 'Control', 'Alt', 'AltGraph', 'Meta', 'CapsLock', 'NumLock', 'ScrollLock', 'Escape', 'PrintScreen']);
function keysInUse(on) { document.documentElement.classList.toggle('keys', on); }
window.addEventListener('keydown', (ev) => {
  if (!NOT_KEYS.has(ev.key) && !ev.metaKey && !/^(Audio|Media|Launch)/.test(ev.key)) keysInUse(true);
}, true);
for (const type of ['pointerdown', 'mousedown']) window.addEventListener(type, () => keysInUse(false), true);

// The list after a change of its rows or picks: the rows in view, the empty list's words, the footer.
function renderRows() {
  drawRows();
  renderEmpty();
  renderSummary();
}

// An attribute set only when it changes (drawRows runs on every scroll frame).
function setAttr(el, name, value) {
  if (value === null) {
    if (el.hasAttribute(name)) el.removeAttribute(name);
  } else if (el.getAttribute(name) !== value) {
    el.setAttribute(name, value);
  }
}

function drawRows() {
  const list = $('#results');
  const n = state.hits.length;
  $('#spacer').style.height = `${n * ROW}px`;
  const first = Math.max(0, Math.floor(list.scrollTop / ROW) - 10);
  const last = Math.min(n, Math.ceil((list.scrollTop + list.clientHeight) / ROW) + 10);
  let html = '';
  const under = state.browse.under;
  $('#dir-head').textContent = under ? (under.all ? 'Server · Folder' : 'Folder') : state.browse.server ? 'Contents' : 'Login';
  // The ticking state (SELECTION.md 3.7) on the list: no ring on a hovered strip's box, the results'
  // Folder link part of the row (app.css).
  list.classList.toggle('ticking', state.picks.ticking);
  // The grid as a screen reader has it (3.13): what it shows, how many rows, whether several can be
  // selected (one server at a time at All servers' top), and the cursor row (kept drawn below).
  const servers = serversTop();
  setAttr(list, 'aria-label', under ? 'Search results' : servers ? 'Servers' : 'Files');
  setAttr(list, 'aria-rowcount', String(n));
  setAttr(list, 'aria-multiselectable', String(!servers));
  setAttr(list, 'aria-activedescendant', state.hits[state.cursor] ? `res-r${state.cursor}` : null);
  const now = Date.now() / 1000;
  // The cursor row while nothing is picked (a new list's first row, after a press on the blank part):
  // the keyboard's place only, framed without the bar, and only while the keys are in use (html.keys).
  const unpicked = !state.picks.keys.size ? ' unpicked' : '';
  // The row a right-click while ticking opened its own menu for: outlined while it shows (3.8).
  const target = state.picks.menu;
  // The rows in view, and the cursor row wherever it is (in its own place, out of view), so
  // aria-activedescendant always names a row that is there.
  const drawn = [];
  for (let i = first; i < last; ++i) drawn.push(i);
  if (state.cursor >= 0 && state.cursor < n && (state.cursor < first || state.cursor >= last)) drawn.push(state.cursor);
  for (const i of drawn) {
    const h = state.hits[i];
    const sel = isPicked(i);
    let third;
    if (under) {
      // A search result's folder, from the folder searched (its own name when the hit is right
      // in it), with its server under All servers: a link that opens it with the hit picked.
      // While ticking it is part of the row (3.10): a press there ticks, the menu opens the folder.
      const parent = parentOf(h.path);
      const shown = under.whole ? (parent || '~') : (relativeTo(parent, under.path) || under.name);
      const goTitle = state.picks.ticking ? 'Selecting: use Open folder location in the right-click menu' : `Open ${parent || '~'}`;
      third = `${under.all ? `<span class="srv">${esc(h.remote)}</span>` : ''}` +
        `<span class="go" data-go="${i}" title="${esc(goTitle)}">${esc(shown)}</span>`;
    } else if (h.server) {
      third = esc(h.info);
    } else {
      third = h.items != null ? `${h.items} item${h.items === 1 ? '' : 's'}` : '';
    }
    // The date; its title adds the seconds and the age: "2026-10-16 14:32:05 · 3 days ago" (a
    // date ahead of this PC's clock: "in 2 days").
    const date = fmtDate(h.modified);
    const age = now - h.modified;
    const dateTitle = date ? ` title="${esc(fmtDate(h.modified, true))} · ${age >= 0 ? `${fmtAge(age)} ago` : `in ${fmtAge(-age)}`}"` : '';
    const cut = ops.clip && ops.clip.keys.has(rowKey(h)); // faded until pasted
    // The tick strip (SELECTION.md 3.5): the row's left part around its box; the box itself takes
    // no pointer, the row's press decides.
    const menuTarget = target !== null && rowKey(h) === target ? ' menu-target' : '';
    // The cursor row out of view sits in its own place, apart from the rows in view (placed below:
    // the page's CSP takes no style attribute).
    const away = i < first || i >= last ? ' away' : '';
    // A grid row (3.13): aria-selected follows the picks (a new list's first row, the cursor's with
    // nothing picked, is not selected); the box is hidden from screen readers, which hear
    // aria-selected. A server row has no box: nothing ticks it (3.10).
    html += `<div class="row${sel ? ' sel' : ''}${i === state.cursor ? ` cursor${unpicked}` : ''}${h.dir ? ' folder' : ''}${cut ? ' cut' : ''}${menuTarget}${away}" data-i="${i}"` +
      ` id="res-r${i}" role="row" aria-rowindex="${i + 1}" aria-selected="${sel}">` +
      `<span class="tick" role="gridcell">${h.server ? '' : `<input type="checkbox" tabindex="-1" aria-hidden="true"${sel ? ' checked' : ''}>`}</span>` +
      `<span class="name" role="gridcell" title="${esc(h.path || h.name)}">${itemIcon(h.name, h.dir)}${esc(h.name)}</span>` +
      `<span class="size" role="gridcell">${fmtSize(h.size)}</span>` +
      `<span class="modified" role="gridcell"${dateTitle}>${esc(date)}</span>` +
      `<span class="dir" role="gridcell">${third}</span></div>`;
  }
  const rows = $('#rows');
  rows.style.transform = `translateY(${first * ROW}px)`;
  rows.innerHTML = html;
  const away = rows.querySelector('.row.away');
  if (away) away.style.top = `${(state.cursor - first) * ROW}px`;
}

// Why there is nothing to show, with what to check when the server couldn't be reached.
function emptyProblem(empty, { error, hint, detail }) {
  const words = document.createElement('div');
  showProblem(words, error, hint, detail);
  empty.replaceChildren(words);
}

// The empty list's words; while they show, the grid is described by them (3.13), so a screen reader
// hears "This folder is empty." with the list's name.
function renderEmpty() {
  const empty = $('#empty');
  setAttr($('#results'), 'aria-describedby', state.hits.length ? null : 'empty');
  if (state.hits.length) { empty.hidden = true; return; }
  empty.hidden = false;
  const b = state.browse;
  const filter = $('#query').value.trim();
  const u = b.under;
  if (filtersOn() && state.filterTotal > 0 && !state.searching && !b.loading) {
    empty.textContent = `None of the ${state.filterTotal} ${u ? 'results' : 'items here'} ${state.filterTotal === 1 ? 'matches' : 'match'} the filters.`;
  } else if (state.searching && u) {
    empty.innerHTML = `<span><span class="spinner"></span>Searching ${u.all ? 'every server' : `${esc(u.name)} and its folders`}` +
      ` for “${esc(state.lastQuery)}”…</span>`;
  } else if (u && u.error) {
    emptyProblem(empty, u);
  } else if (u) {
    empty.textContent = bidiVisible(`Nothing ${u.all ? 'on any server' : `in ${u.name} or its folders`} matches “${u.query}”.`);
  } else if (b.loading) {
    empty.innerHTML = `<span><span class="spinner"></span>Opening ${esc(browseHere())}…</span>`;
  } else if (b.error) {
    emptyProblem(empty, b);
  } else if (!state.remotes.length) {
    empty.innerHTML = '<div>No servers yet. Add the Linux server you want to download from.<br>' +
      '<button type="button" class="primary" data-act="add-server">Add a server</button></div>';
  } else if (filter) {
    empty.textContent = bidiVisible(`Nothing in ${browseHere()} matches “${filter}”. Enter searches its folders too.`);
  } else {
    empty.textContent = 'This folder is empty.';
  }
}

// ---- selection (SELECTION.md): Browse's picks, kept by row key ----------------------------

// Browse's picks (3.2), for the list it shows (a folder, search results, All servers' top):
// - `keys`: the picked rows' keys (rowKey), so the picks stay on their rows when the list is sorted,
//   filtered or listed again. A Set that is replaced, never changed in place, so a snapshot or a drop
//   keeps the old one as it was.
// - `anchor`: the key a Shift range starts from, and `base`, the keys as they were when it was set:
//   a range is laid over them, so moving its end redraws it.
// - `ticking`: the ticking state. A tick (a press on a box or its strip, Select all) starts it; while
//   it lasts a click anywhere on a row adds or removes that row; it ends with the last tick.
//   Otherwise Explorer's rules: a plain click picks that row alone.
// - `dropped`: what the last drop took (two or more picks gone in one step, or a Select all over two
//   or more picked by hand), for the footer's Undo and Ctrl+Z: { keys, anchor, base, cursorKey,
//   ticking, why }.
// - `menu`: the key of the row a right-click while ticking opened its menu for, when it isn't ticked
//   (3.8): the menu acts on that row alone and it is outlined; null once the menu closes.
// - `fresh`: a new list with nothing picked whose keyboard's place nothing has used or moved yet, as
//   Explorer's folder just opened: the first ↓ or ↑ lands on the cursor row (the first row) instead
//   of moving past it, and type-ahead's first letter may match it. Any change of the picks (a click,
//   a key that picks) or a move of the cursor ends it; a refresh or a search's update with nothing
//   picked keeps it (the cursor staying on the first row: cursorFollows), and so does a press that
//   changes nothing (a blank click, Ctrl+ on the blank part, the middle button).
// - `v`: counts the changes, which the numbers kept below follow.
// A new list has nothing picked: Download is greyed until a click or a key picks a row (the user's
// choice, 2026-12-10: no first row picked unseen).
function newPicks() {
  return { keys: new Set(), anchor: null, base: new Set(), ticking: false, dropped: null, menu: null, fresh: true, v: 0 };
}

// Whether the list is All servers' top: its rows are servers, picked one at a time, never ticked
// (3.10).
function serversTop() {
  // By the rows on screen (a list is all server rows or none): a server being opened keeps them until
  // its answer comes.
  return state.hits.length ? !!state.hits[0].server : !state.browse.under && !state.browse.server;
}

// Every row of the list, the ones the search box's words or the filters hide too: the folder's items,
// or the search's results. A pick whose row is here stays picked while it is hidden (3.9); one whose
// row has gone (a refresh, a delete) goes with it.
function listRows() {
  return state.browse.under ? state.results : state.browse.items;
}

// Whether Esc unselects (section 2): while ticking, or with two or more picked. One row picked by a
// click is left alone, as in Explorer, so Esc goes on to close search results or leave Settings.
function escUnselects() {
  return state.picks.ticking || state.picks.keys.size >= 2;
}

const keyOf = (i) => (state.hits[i] ? rowKey(state.hits[i]) : null);

// Whether row i is picked (ticked): asked for the rows in view only.
function isPicked(i) {
  const keys = state.picks.keys;
  return keys.size > 0 && !!state.hits[i] && keys.has(rowKey(state.hits[i]));
}

// The picked rows' indexes in the list's order and their bytes, and how many picks the words or the
// filters hide (`hidden`), kept per change of the picks or of the list, never per scroll frame
// (search results can hold 10,000 rows).
const pickCache = { v: -1, hits: null, n: -1, idx: [], bytes: 0, unknown: false, hidden: 0 };
function pickedRows() {
  const c = pickCache;
  const p = state.picks;
  if (c.v === p.v && c.hits === state.hits && c.n === state.hits.length) return c;
  Object.assign(c, { v: p.v, hits: state.hits, n: state.hits.length, idx: [], bytes: 0, unknown: false, hidden: 0 });
  if (p.keys.size) {
    state.hits.forEach((h, i) => {
      if (!p.keys.has(rowKey(h))) return;
      c.idx.push(i);
      c.bytes += h.size || 0;
      if (h.size == null) c.unknown = true; // folders have no size: at least this much
    });
  }
  // The picks not shown that are still in the list (a renamed row's new key waits for the list).
  if (p.keys.size > c.idx.length) {
    const shown = new Set(c.idx.map((i) => rowKey(state.hits[i])));
    for (const h of listRows()) {
      const k = rowKey(h);
      if (p.keys.has(k) && !shown.has(k)) c.hidden += 1;
    }
  }
  return c;
}

// The picked rows' indexes in the list's order: the picks shown (none in a new list: the cursor row
// alone is never the pick).
function pickIndexes() {
  return state.picks.keys.size ? pickedRows().idx.slice() : [];
}

function pickCount() {
  return state.picks.keys.size ? pickedRows().idx.length : 0;
}

function selectedHits() {
  return pickIndexes().map((i) => state.hits[i]).filter((h) => h && !h.server); // a server row is not downloadable
}

// The row the anchor is on, -1 when it isn't in the list.
function anchorIndex() {
  const a = state.picks.anchor;
  return a === null ? -1 : state.hits.findIndex((h) => rowKey(h) === a);
}

// Every change of the picks goes through here: `keys` the new picks (a new Set; a drag to tick
// changes its own Set in place, 3.12). `drop`: the step took two or more picks at once (or buried
// them under Select all), so what was there is kept for Undo and the footer says so; every step that
// can drop says so here, so the Undo can't be forgotten (3.2). `quiet`: the live region waits (a
// drag says it once, when it ends). `fresh`: the list stays one nothing has been picked in yet (the
// same list again, a place come back to with nothing picked); any other change ends it.
function picksSet(keys, { ticking = state.picks.ticking, anchor = state.picks.anchor, base = keys, drop = false, why = '', quiet = false, fresh = false } = {}) {
  const p = state.picks;
  const was = p.ticking;
  if (drop) pickDrop(why);
  p.keys = keys;
  p.ticking = ticking && keys.size > 0; // the last tick ends it (a hidden pick still counts)
  p.anchor = anchor;
  p.base = base;
  p.fresh = fresh && !keys.size;
  p.v += 1;
  if (!was && p.ticking) picksSaid.entered = true;
  if (drop) sayDrop();
  if (!quiet) sayPicksSoon();
}

// The list's live region (3.13), for screen readers: 400 ms after the last change of the picks, what
// they are now ("3 selected"), after the words for entering the ticking state when it began, or for
// what a drop took ("3 unselected. Ctrl+Z brings them back."). Only when something changed: the
// counts last said (`n`, `hidden`) differ, the ticking state began or a drop was made. A row picked
// alone by a click (an arrow, type-ahead) says nothing: its own aria-selected says it. A new list says
// nothing.
const SAY_PICKS_AFTER = 400;
const picksSaid = { timer: 0, entered: false, drop: '', n: 0, hidden: 0 };
function sayPicksSoon() {
  clearTimeout(picksSaid.timer);
  picksSaid.timer = setTimeout(sayPicks, SAY_PICKS_AFTER);
}

function sayPicks() {
  clearTimeout(picksSaid.timer);
  picksSaid.timer = 0;
  const c = pickedRows();
  const n = c.idx.length;
  const p = state.picks;
  const lone = !p.ticking && p.keys.size <= 1 && !c.hidden; // Explorer's one pick, or none
  const same = n === picksSaid.n && c.hidden === picksSaid.hidden;
  const parts = [];
  if (picksSaid.entered && p.ticking) parts.push('Selecting several: a click or Ctrl+Space adds or removes a row. Esc unselects all.');
  if (picksSaid.drop) parts.push(picksSaid.drop);
  if (!parts.length && (same || (lone && n))) {
    Object.assign(picksSaid, { n, hidden: c.hidden });
    return;
  }
  if (n || c.hidden || !picksSaid.drop) parts.push(`${n || c.hidden ? fmtNum(n) : 'Nothing'} selected${c.hidden ? `, ${fmtNum(c.hidden)} more hidden` : ''}.`);
  Object.assign(picksSaid, { entered: false, drop: '', n, hidden: c.hidden });
  $('#sel-said').textContent = parts.join(' ');
}

// Nothing to say: a new list, a place come back to, or a change put back (a double-click's first
// press). The picks as they are now are what was last said.
function picksQuiet() {
  clearTimeout(picksSaid.timer);
  const c = pickedRows();
  Object.assign(picksSaid, { timer: 0, entered: false, drop: '', n: c.idx.length, hidden: c.hidden });
}

// What a drop took, before the step that takes it: the picks, the anchor and its base, the cursor
// row and the state, for Undo.
function pickDrop(why) {
  const p = state.picks;
  p.dropped = { keys: p.keys, anchor: p.anchor, base: p.base, cursorKey: keyOf(state.cursor), ticking: p.ticking, why };
}

// The footer's line for the drop just made (decision 3, 3.6): "3 unselected · Undo", or after Select
// all over picks made by hand "All 40 selected · Undo", for 8 s (opsSay: over a server change's
// progress too); its Undo is Ctrl+Z's. An Undo that takes fewer than two is kept for Ctrl+Z only.
function sayDrop() {
  const d = state.picks.dropped;
  const now = state.picks.keys;
  let gone = 0;
  for (const k of d.keys) if (!now.has(k)) gone += 1;
  const all = d.why === 'all' && !gone;
  if (!all && gone < 2) return;
  const act = {
    label: 'Undo',
    picks: true, // the selection's own (dropLineGone)
    run: () => {
      if (pickUndo()) renderRows();
    },
  };
  // "All": the rows shown, which Select all goes by (picks the words or filters hide stay apart).
  const text = all ? `All ${fmtNum(pickedRows().idx.length)} selected` : `${fmtNum(gone)} unselected`;
  const title = all ? `Ctrl+Z brings back the ${fmtNum(d.keys.size)} you had` : 'Ctrl+Z brings them back';
  opsSay(text, false, title, act);
  picksSaid.drop = `${text}. ${title}.`;
}

// The footer's Undo line of a drop, while it shows: gone once its picks can't come back (a new
// list), once they are back (Undo, Ctrl+Z), or with a double-click's first press put back. A result
// waiting behind it comes now, with its own time (as #ops-act's click does).
function dropLineGone() {
  const mine = (said) => !!(said && said.act && said.act.picks);
  let gone = false;
  if (mine(ops.over)) {
    ops.over = null;
    const now = Date.now();
    const res = ops.result;
    if (res && res.from > now) {
      res.until -= res.from - now;
      res.from = now;
    }
    gone = true;
  }
  if (mine(ops.result)) {
    ops.result = null;
    gone = true;
  }
  if (gone) renderOps();
}

// Undo and Ctrl+Z (3.6): the picks before the last drop come back with their anchor, cursor and
// state, the rows still in the list (by key). What they replace becomes the last drop when it held
// two or more, so a second Ctrl+Z swaps back. False with nothing to bring back.
function pickUndo() {
  const p = state.picks;
  const d = p.dropped;
  if (!d) return false;
  // The rows still in the list: those the words or filters hide come back hidden (3.6).
  const there = new Set(listRows().map(rowKey));
  const inList = (set) => new Set([...set].filter((k) => there.has(k)));
  const keys = inList(d.keys);
  dropLineGone();
  if (!keys.size) {
    p.dropped = null;
    return false;
  }
  const c = d.cursorKey === null ? -1 : state.hits.findIndex((h) => rowKey(h) === d.cursorKey);
  const swap = p.keys.size >= 2;
  if (!swap) p.dropped = null;
  const anchor = anchorKept(d.anchor, d.ticking, there, c >= 0 ? c : state.cursor);
  picksSet(keys, { ticking: d.ticking, anchor, base: inList(d.base), drop: swap, why: 'undo' });
  if (c >= 0) state.cursor = c;
  return true;
}

// How many of the picks `keys` leaves out.
function picksGone(keys) {
  let gone = 0;
  for (const k of state.picks.keys) if (!keys.has(k)) gone += 1;
  return gone;
}

// Row i alone, as Explorer's plain click: Explorer's state.
function pickOnly(i) {
  const k = keyOf(i);
  const keys = new Set([k]);
  picksSet(keys, { ticking: false, anchor: k, drop: picksGone(keys) >= 2, why: 'click' });
  state.cursor = i;
}

// Row i added or removed: a tick (`tick`: a press on its box or strip, which starts the ticking
// state), a Ctrl+click, or any click while ticking. The last one removed leaves nothing picked, as
// Explorer's blank click does. The anchor moves there, with the row's new state.
function pickToggle(i, { tick = false } = {}) {
  const k = keyOf(i);
  const keys = new Set(state.picks.keys);
  if (keys.has(k)) keys.delete(k); else keys.add(k);
  picksSet(keys, { ticking: state.picks.ticking || tick, anchor: k });
  state.cursor = i;
}

// A Shift range from the anchor to row i, laid over the picks as they were when the anchor was set:
// - while ticking, or from a tick (`tick`: Shift on a box or its strip, which starts it), the rows
//   take the anchor's state and the other picks stay (Explorer's state has no unticked anchor of its
//   own to give: its range picks);
// - a Ctrl+Shift click (`add`) adds the range to the picks, as in Explorer;
// - else, as Explorer's Shift+click, the range replaces the picks.
// The anchor stays: while ticking the next range is drawn over the same picks; an Explorer range
// leaves its result as what a later range (or a tick with Shift) is laid over. False without an
// anchor in the list (the press is then a press without Shift).
function pickRange(i, { tick = false, add = false } = {}) {
  const a = anchorIndex();
  if (a < 0 || serversTop()) return false; // servers: one at a time (3.10)
  const p = state.picks;
  const over = tick || p.ticking;
  const on = p.ticking ? p.keys.has(p.anchor) : true;
  // Explorer's ranges leave their own result underneath, so a later Ctrl+Shift range adds to it.
  const base = over ? p.base : add ? p.keys : new Set();
  const keys = new Set(base);
  const [lo, hi] = a < i ? [a, i] : [i, a];
  for (let k = lo; k <= hi; ++k) {
    const key = rowKey(state.hits[k]);
    if (on) keys.add(key); else keys.delete(key);
  }
  picksSet(keys, { ticking: over, base: over ? base : keys, drop: picksGone(keys) >= 2, why: 'range' });
  state.cursor = i;
  return true;
}

// Ctrl+Space and Insert on row i: a tick, which starts the ticking state. Before it, one row picked
// by a click on the cursor row is where the ticks start (K7c): it is ticked, not taken away, so a
// click, then Insert three times, ticks three rows.
function pickTick(i) {
  const p = state.picks;
  const k = keyOf(i);
  if (!p.ticking && p.keys.size === 1 && p.keys.has(k)) {
    picksSet(new Set(p.keys), { ticking: true, anchor: k });
    state.cursor = i;
    return;
  }
  pickToggle(i, { tick: true });
}

// Every row shown but server rows, as Select all and its strip: the ticking state. Picks the words or
// the filters hide stay picked (3.9). Over two or more rows picked by hand it buries them, so it
// counts as a drop (3.6).
function pickAll() {
  const p = state.picks;
  const shown = state.hits.filter((h) => !h.server);
  if (!shown.length) return; // All servers' top: servers can't be selected
  const keys = new Set(p.keys);
  for (const h of shown) keys.add(rowKey(h));
  picksSet(keys, { ticking: true, drop: p.keys.size >= 2 && keys.size > p.keys.size, why: 'all' });
}

// Nothing picked, as after a click on Explorer's blank part or Select all unticked: the cursor
// row stays the keyboard's place (the arrows go on from it: ↓ picks the row after it). In a list
// nothing was picked in yet (`fresh`) nothing changes: it stays new, the first ↓ picking the cursor
// row (Explorer, a blank click in a folder just opened).
function pickClear(why) {
  picksSet(new Set(), { ticking: false, drop: state.picks.keys.size >= 2, why, fresh: state.picks.fresh });
}

// The picks as a snapshot (picksNow) had them: a double-click's first press put back, a drag's Esc.
function pickRestore(s) {
  Object.assign(state.picks, { keys: s.keys, anchor: s.anchor, base: s.base, ticking: s.ticking, dropped: s.dropped, fresh: s.fresh });
  state.picks.v += 1;
  picksQuiet(); // nothing changed in the end: the first press's words go unsaid
}

function picksNow() {
  const p = state.picks;
  return { keys: p.keys, anchor: p.anchor, base: p.base, ticking: p.ticking, dropped: p.dropped, fresh: p.fresh };
}

// A new list (a folder, a search or a server opened): nothing picked (Download greyed until a click or
// a key picks), Explorer's state, nothing to undo (the footer's Undo line goes); the cursor row is
// the anchor, and the first ↓ or ↑ lands on it (`fresh`).
function picksNew() {
  state.picks = { ...newPicks(), anchor: keyOf(state.cursor), v: state.picks.v + 1 };
  dropLineGone();
  picksQuiet();
}

// The anchor to keep on a list as it is now: its row while it shows; while ticking, also while the
// words or the filters only hide it, so a Shift press is a press without Shift until it shows again
// (a range from the cursor row would take its unticked state); else the cursor's row.
function anchorKept(anchor, ticking, there, cursor = state.cursor) {
  if (anchor !== null && (state.hits.some((h) => rowKey(h) === anchor) || (ticking && there.has(anchor)))) return anchor;
  return keyOf(cursor);
}

// The same list again (sorted, filtered, listed again, a search's update): the picks stay on their
// rows by key, those the search box's words or the filters hide too (3.9: they show again when the
// words or filters go); a pick whose row has gone from the list (a refresh, a delete) goes, as does
// the ticking state with the last of them. The anchor as anchorKept says. A list nothing was picked in
// yet stays so (`fresh`), its anchor on the cursor's row.
function picksFollowList() {
  const p = state.picks;
  const there = new Set(listRows().map(rowKey));
  const keys = new Set();
  for (const k of p.keys) if (there.has(k)) keys.add(k);
  picksSet(keys, { anchor: p.fresh ? keyOf(state.cursor) : anchorKept(p.anchor, p.ticking && keys.size > 0, there), fresh: p.fresh });
}

// Whether the cursor follows its row by key when the same list comes again (a refresh, a search's
// update, a filter, the search box's words): not in a new list whose cursor waits on its first row
// (`fresh`), which has no row of its own to follow there; the cursor stays on the first row of the
// list as it is now (as resort does). A place come back to with its cursor further down follows it.
function cursorFollows() {
  return !(state.picks.fresh && state.cursor <= 0);
}

// A place's picks as navNote keeps them for Back and Forward (and a search's folder for Esc): the
// keys, the ticking state and the anchor; `all` instead of the keys when every row of a long list
// (over NOTE_KEYS_MAX rows) was picked, so 50 places of 10,000 rows don't keep 500,000 keys. A shorter
// list keeps its keys, so a row added on the server meanwhile doesn't come back picked.
const NOTE_KEYS_MAX = 1000;
function picksNote() {
  const p = state.picks;
  const rows = listRows().filter((h) => !h.server);
  const all = rows.length > NOTE_KEYS_MAX && p.keys.size >= rows.length && rows.every((h) => p.keys.has(rowKey(h)));
  return { keys: all ? null : p.keys, all, ticking: p.ticking, anchor: p.anchor };
}

// The picks a place had (picksNote), on its list as it is now: the rows still there, hidden ones
// too; nothing to undo. With none it is a new list again (`fresh`: the first ↓ lands on its cursor
// row, where it was left).
function picksBack(note) {
  const rows = listRows();
  const there = new Set(rows.map(rowKey));
  const keys = note.all ? new Set(rows.filter((h) => !h.server).map(rowKey)) : new Set([...note.keys].filter((k) => there.has(k)));
  picksSet(keys, { ticking: note.ticking, anchor: anchorKept(note.anchor, note.ticking && keys.size > 0, there), fresh: true });
}

// A row renamed on the server, in search results or the open folder: its pick follows it to its new
// path (L18; in a folder the new key waits for the folder to come again).
function picksRenamed(server, from, to) {
  const p = state.picks;
  const at = (path) => path === from || path.startsWith(from.endsWith('/') ? from : `${from}/`);
  const move = (k) => {
    const bar = k.indexOf('|'); // none in a server row's key
    const path = k.slice(bar + 1);
    return bar >= 0 && k.slice(0, bar) === server && at(path) ? `${server}|${to}${path.slice(from.length)}` : k;
  };
  // What the last drop took follows too, so Undo and Ctrl+Z bring the renamed row back.
  const d = p.dropped;
  if (d) {
    p.dropped = { ...d, keys: new Set([...d.keys].map(move)), base: new Set([...d.base].map(move)),
      anchor: d.anchor === null ? null : move(d.anchor), cursorKey: d.cursorKey === null ? null : move(d.cursorKey) };
  }
  if (![...p.keys].some((k) => move(k) !== k)) return;
  picksSet(new Set([...p.keys].map(move)), { anchor: p.anchor === null ? null : move(p.anchor) });
}

function renderSummary() {
  renderFilterStrip();
  const c = pickedRows();
  const n = c.idx.length;
  const ticking = state.picks.ticking;
  const note = state.resultNote || '';
  // With every pick hidden the count still shows ("0 selected"), so the hidden ones and the ticking
  // state's tag are read beside it.
  const count = n || c.hidden ? `${fmtNum(n)} selected${c.bytes ? ` (${fmtSize(c.bytes)}${c.unknown ? '+' : ''})` : ''}` : '';
  $('#summary-note').textContent = bidiVisible(note + (note && count ? ' · ' : ''));
  // The ticking state's cue (3.7): the count as an accent tag.
  const tag = $('#sel-count');
  tag.textContent = count;
  $('#summary').classList.toggle('has-count', !!count); // the tag stays whole (app.css)
  tag.classList.toggle('ticking', ticking && !!count);
  tag.title = ticking && count ? 'Selecting: a click on a row adds or removes it. Esc unselects all.' : '';
  // The picks the search box's words or the filters hide (3.9): Download and the menus leave them
  // out; Clear, Esc and a blank click take them too.
  const hidden = $('#sel-hidden');
  hidden.hidden = !c.hidden;
  hidden.textContent = c.hidden ? ` · ${fmtNum(c.hidden)} more hidden` : '';
  hidden.closest('footer').classList.toggle('hiding', !!c.hidden); // a narrow footer makes room (app.css)
  // Clear (3.7) while anything is selected: what Esc does, which leaves one row picked by a click.
  $('#sel-clear-box').hidden = !state.picks.keys.size;
  $('#sel-clear').title = escUnselects() ? 'Unselect all (Esc)' : 'Unselect';
  const picks = selectedHits();
  const many = picks.length;
  renderDest(picks); // the Save to field follows the selection (SAVETO.md 3.6)
  const btn = $('#download');
  btn.disabled = many === 0 || !state.remote;
  btn.textContent = many > 1 ? `Download ${fmtNum(many)}` : 'Download';
  // Select all goes by the rows shown (3.9); greyed at All servers' top, whose servers can't be
  // selected (3.10).
  const all = $('#select-all');
  const servers = serversTop();
  all.disabled = servers;
  all.checked = !servers && state.hits.length > 0 && n === state.hits.length;
  all.indeterminate = !servers && n > 0 && n < state.hits.length;
  // "(Esc)" only where Esc unselects: one row picked by a click (a one-row list) is left alone.
  $('#select-all-strip').title = servers ? 'Servers can’t be selected'
    : all.checked ? (escUnselects() ? 'Unselect all (Esc)' : 'Unselect all') : 'Select all (Ctrl+A)';
}

// The keys' moves and picks: `extend` a Shift range from the anchor (`add`: Ctrl+Shift adds it in
// Explorer's state), `toggle` the row added or removed, `keep` the cursor moved alone (Ctrl, and
// every move while ticking); else the row alone. The keyboard's place is in use from now on (a new
// list's `fresh` ends).
function setCursor(i, { extend = false, add = false, toggle = false, keep = false } = {}) {
  const n = state.hits.length;
  if (!n) return;
  state.picks.fresh = false;
  i = Math.max(0, Math.min(n - 1, i));
  if (!(extend && pickRange(i, { add }))) {
    if (toggle) pickToggle(i);
    else if (!keep) pickOnly(i);
  }
  state.cursor = i;
  keepInView(i);
  renderRows();
}

// Whether a press on the list was on its scroll bar (the gutter beside the rows).
function onScrollBar(ev) {
  const list = $('#results');
  return ev.clientX >= list.getBoundingClientRect().left + list.clientLeft + list.clientWidth;
}

// Scrolls the list just enough to show row `i`.
// Whether the cursor row is on screen now: an update that moves it keeps it there, but a list
// scrolled away from it stays where the user put it.
function cursorShown() {
  const list = $('#results');
  return state.cursor >= 0 && state.cursor * ROW >= list.scrollTop &&
    (state.cursor + 1) * ROW <= list.scrollTop + list.clientHeight;
}

function keepInView(i) {
  const list = $('#results');
  const top = i * ROW;
  if (top < list.scrollTop) list.scrollTop = top;
  else if (top + ROW > list.scrollTop + list.clientHeight) list.scrollTop = top + ROW - list.clientHeight;
}

function rowIndex(ev) {
  const row = ev.target.closest('.row');
  return row ? Number(row.dataset.i) : -1;
}

// A row's identity across a new order or a refreshed list: its server's row in All servers' top,
// else its server and path.
function rowKey(h) {
  return h.server ? `srv:${h.server}` : `${h.remote || ''}|${h.path}`;
}

// ---- sorting: a click on Name, Size or Modified ------------------------------------------

// The first click's direction: names A to Z, the largest and the newest first. The second click
// reverses it; the third returns to the default order.
const SORT_FIRST = { name: 'asc', size: 'desc', modified: 'desc' };

// The column the rows are sorted by, '' for the default order (best match for search results,
// folders first A to Z in a folder).
function sortKey() {
  return state.sort.key;
}

// A saved sort from the backend; anything else is the default order. A Size sort's `then` must
// be a Name or Modified sort; another is dropped.
function sortFrom(v) {
  const ok = (s) => s && typeof s === 'object' && typeof s.key === 'string' && Object.hasOwn(SORT_FIRST, s.key) &&
    (s.dir === 'asc' || s.dir === 'desc');
  if (!ok(v)) return { key: '', dir: 'asc', then: null };
  const then = v.key === 'size' && ok(v.then) && v.then.key !== 'size' ? { key: v.then.key, dir: v.then.dir } : null;
  return { key: v.key, dir: v.dir, then };
}

// The sort as gui.json keeps it: null for the default order.
function sortToSave(s) {
  if (!s.key) return null;
  return s.then ? { key: s.key, dir: s.dir, then: { key: s.then.key, dir: s.then.dir } } : { key: s.key, dir: s.dir };
}

// `s` with A to Z in lower case, and nothing else changed (as browse::natural_less compares).
function asciiLower(s) {
  return /[A-Z]/.test(s) ? s.replace(/[A-Z]+/g, (m) => m.toLowerCase()) : s;
}

const isDigit = (c) => c >= 48 && c <= 57; // '0' to '9'

// browse::natural_less as a three-way compare: digit runs as whole numbers ("file 9" before
// "file 10"), A to Z without case, any other character by code unit. `la` and `lb` are `a` and
// `b` through asciiLower (the same length).
function naturalCompare(a, b, la = asciiLower(a), lb = asciiLower(b)) {
  let i = 0;
  let j = 0;
  while (i < la.length && j < lb.length) {
    const x = la.charCodeAt(i);
    const y = lb.charCodeAt(j);
    if (isDigit(x) && isDigit(y)) {
      // Whole numbers: without leading zeros, the longer one is bigger.
      let ai = i;
      let bj = j;
      while (ai < la.length && la.charCodeAt(ai) === 48) ++ai;
      while (bj < lb.length && lb.charCodeAt(bj) === 48) ++bj;
      let ae = ai;
      let be = bj;
      while (ae < la.length && isDigit(la.charCodeAt(ae))) ++ae;
      while (be < lb.length && isDigit(lb.charCodeAt(be))) ++be;
      if (ae - ai !== be - bj) return (ae - ai) - (be - bj);
      for (let k = 0; k < ae - ai; ++k) {
        const d = la.charCodeAt(ai + k) - lb.charCodeAt(bj + k);
        if (d) return d;
      }
      i = ae;
      j = be;
      continue;
    }
    // Code points, as the backend's UTF-8 byte order has them (UTF-16 units differ above U+FFFF).
    if (x !== y) return la.codePointAt(i) - lb.codePointAt(j);
    ++i;
    ++j;
  }
  const rest = (la.length - i) - (lb.length - j);
  if (rest) return rest;
  return a < b ? -1 : a > b ? 1 : 0; // only case or leading zeros differ: still a strict order
}

// The rows in the chosen order, as a new array (`rows` may be the folder's own items). Browse
// keeps folders above files. Folders have no size, so a Size sort puts the files first, by size,
// and the folders after them in the sort before it (`then`), or in their default order.
function sortRows(rows) {
  const key = sortKey();
  if (key !== 'size') return ordered(rows, key, state.sort.dir, true);
  const then = state.sort.then || { key: '', dir: 'asc' };
  return [...ordered(rows.filter((h) => !h.dir), 'size', state.sort.dir, false),
    ...ordered(rows.filter((h) => h.dir), then.key, then.dir, false)];
}

// `rows` by `key` ('' for the default order) in direction `dir`, as a new array; folders above
// files when `folders`. Rows without a size or date go last both ways; ties keep the default
// order (`ord`, stamped where the rows arrive).
function ordered(rows, key, dir, folders) {
  if (!key) return rows.slice().sort((x, y) => x.ord - y.ord);
  const desc = dir === 'desc';
  // What each row is compared by, worked out once rather than in every comparison.
  const value = key === 'name' ? (h) => asciiLower(h.name)
    : key === 'size' ? (h) => (Number.isFinite(h.size) ? h.size : null)
      : (h) => (Number.isFinite(h.modified) && h.modified > 0 ? h.modified : null);
  const items = rows.map((h) => ({ h, folder: folders && !!h.dir, v: value(h) }));
  items.sort((x, y) => {
    if (x.folder !== y.folder) return x.folder ? -1 : 1;
    let c = 0;
    if (key === 'name') c = naturalCompare(x.h.name, y.h.name, x.v, y.v);
    else if (x.v !== null && y.v !== null) c = x.v - y.v;
    else if (x.v !== y.v) return x.v === null ? 1 : -1; // unknown last, both ways
    if (c) return desc ? -c : c;
    return x.h.ord - y.h.ord;
  });
  return items.map((x) => x.h);
}

// The header's arrow on the sorted column.
function renderSortHead() {
  const key = sortKey();
  for (const b of document.querySelectorAll('.results-head [data-sort]')) {
    if (b.dataset.sort === key) b.dataset.dir = state.sort.dir;
    else delete b.dataset.dir;
  }
}

// The rows in the current order: the picks and anchor (by key) and the cursor stay on the same
// rows, and the cursor row in view. In a new list nothing was picked or moved in yet (`fresh`) the
// cursor goes to the new first row and the list to its top: no row of its own to follow there.
function resort() {
  const cursorKey = keyOf(state.cursor);
  state.hits = sortRows(state.hits);
  const fresh = state.picks.fresh;
  if (fresh) {
    state.cursor = state.hits.length ? 0 : -1;
    state.picks.anchor = keyOf(state.cursor);
    $('#results').scrollTop = 0;
  } else {
    state.cursor = cursorKey === null ? -1 : state.hits.findIndex((h) => rowKey(h) === cursorKey);
  }
  if (state.cursor >= 0 && !fresh) keepInView(state.cursor);
  renderSortHead();
  renderRows();
}

// A click on a column: its first direction, then the other, then the default order; kept in
// gui.json for the next searches, folders and starts.
function clickSort(key) {
  const s = state.sort;
  if (s.key !== key) {
    // Size orders the files; the folders after them keep the sort before it.
    const then = key === 'size' && s.key ? { key: s.key, dir: s.dir } : null;
    state.sort = { key, dir: SORT_FIRST[key], then };
  } else if (s.dir === SORT_FIRST[key]) {
    state.sort = { ...s, dir: s.dir === 'asc' ? 'desc' : 'asc' };
  } else {
    state.sort = { key: '', dir: 'asc', then: null };
  }
  resort();
  send({ type: 'prefs', sort: sortToSave(state.sort) });
}

// The mouse leaves the focus where it was (the arrow keys go on moving in the results; Select all's
// strip puts it in the list); Tab reaches the headers and Select all's box, and Enter or Space
// clicks them.
$('.results-head').addEventListener('mousedown', (ev) => ev.preventDefault());
$('.results-head').addEventListener('click', (ev) => {
  const b = ev.target.closest('button[data-sort]');
  if (b && !b.disabled) clickSort(b.dataset.sort);
});

// ---- browse mode: a server's folders -----------------------------------------------------

// ---- the status bar's activity: what grab is doing while it takes a while -----------------

// From the backend's `activity` messages: { id, text, detail, bg, estimate, done, total }, then
// { id, end }. Kept here with when each started, showed and ended.
const activities = new Map();
let activityFrame = 0;
const SHOW_AFTER = 100;    // ms: instant work never shows
const SHOW_AT_LEAST = 400; // ms on screen once shown, so it doesn't flash
const FADE = 350;          // ms, after the bar filled

function onActivity(msg) {
  const now = performance.now();
  let a = activities.get(msg.id);
  if (msg.end) {
    if (!a) return;
    a.end = now;
    if (!a.shown) activities.delete(msg.id); // over before it showed: nothing to see
  } else if (!a) {
    a = { id: msg.id, text: msg.text, detail: msg.detail || '', bg: !!msg.bg, estimate: msg.estimate || 3000,
      done: msg.done, total: msg.total, start: now, shown: 0, end: 0 };
    activities.set(msg.id, a);
  } else {
    if (msg.text) a.text = msg.text;
    if (msg.detail) a.detail = msg.detail;
    if (msg.estimate) a.estimate = msg.estimate; // the step turned out to be another (find, a walk)
    if (msg.total) {
      // Counted from now on: the real numbers fill what the estimate left, so the bar goes on.
      if (!a.total) a.base = a.fill || 0;
      a.done = msg.done;
      a.total = msg.total;
    }
  }
  if (!activityFrame) activityFrame = requestAnimationFrame(drawActivity);
}

// How full the bar is: real progress where it was counted (filling what an estimate before it
// left); else the time so far against the time the same step took before, 85% by then and
// creeping on after, never quite full until it ends.
function activityFraction(a, now) {
  if (a.end) return 1;
  if (a.total > 0) return (a.base || 0) + (1 - (a.base || 0)) * Math.min(1, a.done / a.total);
  const t = now - a.start;
  const est = Math.max(300, a.estimate);
  return t < est ? 0.85 * (t / est) : 0.85 + 0.14 * (1 - Math.exp(-(t - est) / (est * 1.5)));
}

// Every frame while anything runs: the latest thing waited on (else background work), its bar,
// its message with the seconds so far, "+N" for the others (listed on hover with the command).
function drawActivity() {
  activityFrame = 0;
  const now = performance.now();
  for (const [id, a] of activities) {
    if (a.end && (!a.shown || now > Math.max(a.end, a.shown + SHOW_AT_LEAST) + FADE)) activities.delete(id);
  }
  const all = [...activities.values()];
  const live = all.filter((a) => !a.end);
  const latest = (list) => list.filter((a) => a.shown || now - a.start >= SHOW_AFTER)
    .sort((x, y) => y.start - x.start)[0];
  const shown = latest(live.filter((a) => !a.bg)) || latest(all.filter((a) => !a.bg)) || latest(live) || latest(all);
  // A bar never goes back: when real numbers take over from the estimate, it waits for them.
  for (const a of all) a.fill = Math.max(a.fill || 0, activityFraction(a, now));
  const el = $('#activity');
  el.hidden = !shown;
  $('footer.action').classList.toggle('busy', !!shown);
  if (shown) {
    if (!shown.shown) shown.shown = now;
    const fading = !!shown.end && now >= Math.max(shown.end, shown.shown + SHOW_AT_LEAST);
    el.classList.toggle('bg', shown.bg);
    el.classList.toggle('done', !!shown.end);
    el.classList.toggle('fading', fading);
    $('#act-fill').style.width = `${(shown.fill * 100).toFixed(1)}%`;
    const secs = Math.floor((now - shown.start) / 1000);
    const text = bidiVisible(shown.text + (!shown.end && secs >= 2 ? ` · ${secs} s` : ''));
    if ($('#act-text').textContent !== text) $('#act-text').textContent = text;
    const others = live.filter((a) => a !== shown);
    $('#act-more').hidden = !others.length;
    $('#act-more').textContent = `+${others.length}`;
    el.title = bidiVisible([shown.detail, ...others.map((a) => `Also: ${a.text}`)].filter(Boolean).join('\n'));
  }
  if (activities.size) activityFrame = requestAnimationFrame(drawActivity);
}

// ---- previews: play a video or audio file, view an image, text file or PDF ---------------

// The same lists as the backend's (src/preview.cpp).
const KIND_OF = new Map();
for (const [kind, list] of Object.entries({
  video: 'mkv mp4 m4v avi mov wmv flv webm ts m2ts mts mpg mpeg vob ogv 3gp divx rmvb',
  audio: 'mp3 flac m4a m4b aac ogg oga opus wav wma ape aiff aif alac mka dts ac3 wv',
  image: 'jpg jpeg jfif png gif webp avif bmp ico svg',
  text: 'nfo txt srt ass ssa vtt log md ini cfg conf json xml csv cue sfv m3u m3u8 yml yaml toml diz',
  pdf: 'pdf',
})) for (const ext of list.split(' ')) KIND_OF.set(ext, kind);

// '' for a folder, a server or a file without a preview.
function kindOf(h) {
  if (!h || h.dir || h.server) return '';
  const dot = h.name.lastIndexOf('.');
  return dot < 0 ? '' : KIND_OF.get(h.name.slice(dot + 1).toLowerCase()) || '';
}
const plays = (kind) => kind === 'video' || kind === 'audio';
const views = (kind) => kind === 'image' || kind === 'text' || kind === 'pdf';

// Double-click, Space or the menu's Play / Preview: a video or audio file plays in the program
// Windows uses for it; an image, text file or PDF opens in the viewer. False for other files.
function openFile(h) {
  const kind = kindOf(h);
  if (plays(kind)) {
    send({ type: 'play', remote: h.remote || state.remote, path: h.path, size: h.size });
    return true;
  }
  if (views(kind)) {
    openViewer(h);
    return true;
  }
  return false;
}

// A short note in the footer, e.g. "Playing x.mkv in mpc-hc64.exe".
function flash(text, ms = 6000) {
  state.flash = { text, until: Date.now() + ms };
  renderBrowseBar();
  setTimeout(renderBrowseBar, ms + 50);
}

// The row's size and time go along, so the backend knows whether a preview it kept still holds;
// `ahead`: a neighbour fetched before it is shown (it waits for a free connection).
function previewUrl(h, ahead = false) {
  const q = [];
  if (Number.isFinite(h.size)) q.push(`size=${h.size}`);
  if (Number.isFinite(h.modified)) q.push(`modified=${h.modified}`);
  if (ahead) q.push('ahead');
  const base = `https://grab.ui/preview/${encodeURIComponent(h.remote || state.remote)}/${encodeURIComponent(h.path)}`;
  return q.length ? `${base}?${q.join('&')}` : base;
}

// The viewer goes through the list's images, text files and PDFs, as they were when it opened.
// `blob`: the image shown, as a blob: URL, let go when it goes.
const viewer = { open: false, list: [], index: -1, token: 0, returnTo: null, blob: null, dims: '' };

function dropViewerBlob() {
  if (viewer.blob) URL.revokeObjectURL(viewer.blob);
  viewer.blob = null;
}

// The backend stops fetching what the viewer no longer wants: all but the one shown and its
// neighbours, or everything once it closes.
function cancelPreviews() {
  const keep = viewer.open
    ? [viewer.list[viewer.index], viewer.list[viewer.index + 1], viewer.list[viewer.index - 1]]
      .filter((n) => views(kindOf(n))).map((n) => previewUrl(n))
    : [];
  send({ type: 'previewCancel', keep });
}

function openViewer(h) {
  viewer.list = state.hits.filter((x) => views(kindOf(x)));
  viewer.index = Math.max(0, viewer.list.indexOf(h));
  viewer.open = true;
  viewer.returnTo = document.activeElement;
  $('#viewer').hidden = false;
  showViewerItem();
  $('#viewer-body').focus();
}

function closeViewer() {
  if (!viewer.open) return;
  viewer.open = false;
  viewer.token += 1;
  cancelPreviews();
  $('#viewer').hidden = true;
  $('#viewer-body').replaceChildren();
  dropViewerBlob();
  // The list's cursor goes to the last one viewed, as in Explorer; it becomes the pick only with one
  // pick or none (L17). While ticking, or with two or more picked, the picks stay (L8; 3.15 item 11).
  const last = viewer.list[viewer.index];
  const key = last ? rowKey(last) : null;
  const i = key === null ? -1 : state.hits.findIndex((h) => rowKey(h) === key);
  if (i >= 0) setCursor(i, { keep: escUnselects() });
  $('#results').focus();
}

function moveViewer(step) {
  const i = viewer.index + step;
  if (!viewer.open || i < 0 || i >= viewer.list.length) return;
  viewer.index = i;
  showViewerItem();
}

// The viewer's header beside the name: "1.5 MiB · 2026-10-16 14:32", in the window's formats.
function viewerInfo(h) {
  return [fmtSize(h.size), fmtDate(h.modified)].filter(Boolean).join(' · ');
}

// The viewer's header line: an image's 'W × H' once it has loaded (`viewer.dims`), then viewerInfo.
function viewerLine(h) {
  return [viewer.dims, viewerInfo(h)].filter(Boolean).join(' · ');
}

function showViewerItem() {
  const h = viewer.list[viewer.index];
  const kind = kindOf(h);
  const url = previewUrl(h);
  const token = ++viewer.token;
  $('#viewer-name').textContent = bidiVisible(h.name);
  $('#viewer-name').title = bidiVisible(h.path);
  viewer.dims = '';
  $('#viewer-info').textContent = viewerLine(h);
  $('#viewer-pos').textContent = viewer.list.length > 1 ? `${viewer.index + 1} / ${viewer.list.length}` : '';
  $('#viewer-prev').disabled = viewer.index <= 0;
  $('#viewer-next').disabled = viewer.index >= viewer.list.length - 1;
  const body = $('#viewer-body');
  body.className = `viewer-body ${kind}`;
  body.innerHTML = '<span class="spinner"></span>';
  dropViewerBlob();
  cancelPreviews();
  const failed = (text) => {
    if (token !== viewer.token) return;
    const p = document.createElement('div');
    p.className = 'viewer-error';
    p.textContent = bidiVisible(text || 'Couldn’t load the preview.');
    body.replaceChildren(p);
  };
  if (kind === 'image') {
    const img = new Image();
    img.className = 'fit';
    img.alt = h.name;
    img.onload = () => {
      if (token !== viewer.token) return;
      body.replaceChildren(img);
      viewer.dims = `${img.naturalWidth} × ${img.naturalHeight}`;
      $('#viewer-info').textContent = viewerLine(h);
      fetchAhead();
    };
    // Bytes that aren't a picture the browser can show: a fixed message, never the bytes (G38).
    img.onerror = () => failed('This image can’t be shown.');
    img.draggable = false; // a drag moves the view (below), never the picture itself
    // A click: the full size (scroll or drag to see the rest), the spot clicked staying under
    // the pointer. A click on it at full size goes back (the panning handlers below).
    img.addEventListener('click', (ev) => {
      if (!img.classList.contains('fit')) return;
      const was = img.getBoundingClientRect();
      const fx = (ev.clientX - was.left) / was.width;
      const fy = (ev.clientY - was.top) / was.height;
      img.classList.remove('fit');
      body.classList.add('full');
      const now = img.getBoundingClientRect(); // at full size, centred where it fits
      body.scrollLeft += now.left + fx * now.width - ev.clientX;
      body.scrollTop += now.top + fy * now.height - ev.clientY;
    });
    // One request gives the picture or, failing, why: a failed or cancelled one isn't fetched
    // again for its reason (G38).
    fetch(url).then(async (r) => {
      if (token !== viewer.token) return;
      if (!r.ok) return failed(await r.text());
      const blob = await r.blob();
      if (token !== viewer.token) return;
      viewer.blob = URL.createObjectURL(blob);
      img.src = viewer.blob;
    }).catch(() => failed(''));
  } else if (kind === 'text') {
    fetch(url).then(async (r) => {
      const text = await r.text();
      if (token !== viewer.token) return;
      if (!r.ok) return failed(text);
      const pre = document.createElement('pre');
      pre.className = 'viewer-text';
      pre.textContent = text;
      body.replaceChildren(pre);
      fetchAhead();
      const total = Number(r.headers.get('X-Grab-Total'));
      if (total) {
        const note = document.createElement('div');
        note.className = 'viewer-note';
        note.textContent = `Showing the first ${fmtSize(1048576)} of ${fmtSize(total)}`;
        body.append(note);
      }
    }, () => failed(''));
  } else {
    const frame = document.createElement('iframe');
    frame.className = 'viewer-pdf';
    frame.title = bidiVisible(h.name);
    frame.src = url;
    body.replaceChildren(frame);
    fetchAhead();
  }
  // The neighbours' images and text, fetched ahead once this one is in (so they don't slow it
  // down); the backend keeps them.
  function fetchAhead() {
    if (token !== viewer.token) return;
    for (const n of [viewer.list[viewer.index + 1], viewer.list[viewer.index - 1]]) {
      const k = kindOf(n);
      if (k === 'image' || k === 'text') fetch(previewUrl(n, true)).catch(() => {});
    }
  }
}

$('#viewer-prev').addEventListener('click', () => moveViewer(-1));
$('#viewer-next').addEventListener('click', () => moveViewer(1));
$('#viewer-close').addEventListener('click', closeViewer);
$('#viewer-download').addEventListener('click', () => {
  const h = viewer.list[viewer.index];
  if (h) download([h]);
});

// A zoomed image moves with the pointer, dragged with any button; a left click on it without
// moving goes back to the fitted image. Right and middle start no menu or auto-scroll there.
const pan = { id: null, x: 0, y: 0, left: 0, top: 0, moved: false, onImage: false };
{
  const body = $('#viewer-body');
  const zoomed = () => body.classList.contains('full');
  body.addEventListener('pointerdown', (ev) => {
    if (!zoomed() || ev.button > 2 || pan.id !== null) return;
    // Not on a scrollbar: those still scroll.
    const r = body.getBoundingClientRect();
    if (ev.clientX - r.left >= body.clientLeft + body.clientWidth || ev.clientY - r.top >= body.clientTop + body.clientHeight) {
      return;
    }
    ev.preventDefault();
    Object.assign(pan, { id: ev.pointerId, x: ev.clientX, y: ev.clientY, left: body.scrollLeft, top: body.scrollTop,
      moved: false, onImage: ev.target.tagName === 'IMG' });
    body.setPointerCapture(ev.pointerId);
    body.classList.add('panning');
  });
  body.addEventListener('pointermove', (ev) => {
    if (ev.pointerId !== pan.id) return;
    const dx = ev.clientX - pan.x;
    const dy = ev.clientY - pan.y;
    if (Math.abs(dx) + Math.abs(dy) > 3) pan.moved = true;
    body.scrollLeft = pan.left - dx;
    body.scrollTop = pan.top - dy;
  });
  const endPan = (ev) => {
    if (ev.pointerId !== pan.id) return;
    pan.id = null;
    body.classList.remove('panning');
    if (ev.type === 'pointerup' && ev.button === 0 && !pan.moved && pan.onImage) {
      body.querySelector('img')?.classList.add('fit');
      body.classList.remove('full');
    }
  };
  body.addEventListener('pointerup', endPan);
  body.addEventListener('pointercancel', endPan);
  body.addEventListener('mousedown', (ev) => { if (ev.button === 1 && zoomed()) ev.preventDefault(); });
  body.addEventListener('contextmenu', (ev) => { if (zoomed()) ev.preventDefault(); });
}
// Esc or Space closes, ←/→ go through the others; nothing else reaches the list meanwhile.
document.addEventListener('keydown', (ev) => {
  if (!viewer.open || modal) return;
  if (ev.key === 'Escape' || (ev.key === ' ' && !(ev.target instanceof HTMLInputElement))) {
    ev.preventDefault();
    ev.stopImmediatePropagation();
    closeViewer();
  } else if (ev.key === 'ArrowLeft' || ev.key === 'ArrowRight') {
    ev.preventDefault();
    ev.stopImmediatePropagation();
    moveViewer(ev.key === 'ArrowLeft' ? -1 : 1);
  } else if (ev.key !== 'Tab') {
    ev.stopImmediatePropagation();
  }
}, true);

const FOLDER_ICON = '<svg class="ico" viewBox="0 0 16 16" aria-hidden="true"><path d="M1 3.5C1 2.7 1.7 2 2.5 2h3.6l1.6 1.6h5.8c.8 0 1.5.7 1.5 1.5v7.4c0 .8-.7 1.5-1.5 1.5h-11C1.7 14 1 13.3 1 12.5z"/></svg>';

// A file's type for its icon: the preview lists (KIND_OF) and more; 'file' for anything else.
const ICON_KIND = new Map(KIND_OF);
ICON_KIND.set('pdf', 'document');
for (const [kind, list] of Object.entries({
  image: 'tif tiff heic heif psd cr2 nef dng arw',
  text: 'sub idx html htm rtf',
  document: 'epub mobi azw3 djvu doc docx xls xlsx ppt pptx odt ods odp',
  archive: 'zip rar 7z tar gz tgz bz2 tbz2 xz txz zst lz lzma cab',
  program: 'exe msi msix appx bat cmd ps1 sh apk jar deb rpm',
  disc: 'iso img mdf mds nrg dmg vhd vhdx vmdk',
})) for (const ext of list.split(' ')) ICON_KIND.set(ext, kind);

function iconKind(name) {
  const dot = name.lastIndexOf('.');
  if (dot <= 0) return 'file';
  const ext = name.slice(dot + 1).toLowerCase();
  // Split archives: .r00, .z01, .001
  return ICON_KIND.get(ext) || (/^(r\d\d|z\d\d|\d{3})$/.test(ext) ? 'archive' : 'file');
}

// A page in the type's colour, with a mark cut out of it in the panel's colour.
const FILE_ICONS = (() => {
  const page = '<path d="M3.5 1h6L14 5.5v8c0 .8-.7 1.5-1.5 1.5h-9C2.7 15 2 14.3 2 13.5v-11C2 1.7 2.7 1 3.5 1z"/>' +
    '<path class="fold" d="M9.5 1v3c0 .8.7 1.5 1.5 1.5h3z"/>';
  const marks = {
    video: '<path d="M6.5 7.6v5l4-2.5z"/>',
    audio: '<path d="M8.9 6.8h1.4l1.4 1v1.1l-1.4-.8v3.6a1.6 1.6 0 1 1-1.4-1.6z"/>',
    image: '<path d="M4.5 12.8l2.4-3.1 1.6 1.9 1.3-1.4 1.7 2.6z"/><circle cx="10.1" cy="7.9" r="1"/>',
    text: '<path d="M5 7.3h6v1H5zm0 2h6v1H5zm0 2h4v1H5z"/>',
    document: '<path d="M5 7.3h6v1H5zm0 2h6v1H5zm0 2h6v1H5z"/>',
    archive: '<path d="M7 1.6h1v1H7zm1 1h1v1H8zm-1 1h1v1H7zm1 1h1v1H8zm-1 1h1v1H7zm-.6 2.4h3.2v4H6.4zm.9 1.2v1.4h1.4V8.2z" fill-rule="evenodd"/>',
    program: '<path d="M4.5 7.2h7v5.6h-7zm1 1.8v2.8h5V9z" fill-rule="evenodd"/>',
    disc: '<path d="M8 6.8a3 3 0 1 1 0 6 3 3 0 0 1 0-6zm0 2.2a.8.8 0 1 0 0 1.6.8.8 0 0 0 0-1.6z" fill-rule="evenodd"/>',
    file: '',
  };
  return Object.fromEntries(Object.entries(marks).map(([k, m]) =>
    [k, `<svg class="ico f-${k}" viewBox="0 0 16 16" aria-hidden="true">${page}<g class="mark">${m}</g></svg>`]));
})();

// The icon of a file (its name or path), or of a folder.
function itemIcon(name, dir) {
  return dir ? FOLDER_ICON : FILE_ICONS[iconKind(name.slice(name.lastIndexOf('/') + 1))];
}

// ---- filters: file types and sizes ---------------------------------------------------------

const FILTER_LABEL = {
  folder: 'folders', video: 'video', audio: 'audio', image: 'images', text: 'text', document: 'documents',
  archive: 'archives', program: 'programs', disc: 'disc images', file: 'other files',
};

const filtersOn = () => state.filters.kinds.size > 0 || state.filters.min !== null || state.filters.max !== null;

// A size as typed: 700M, 700 MB, 1.5G, 20GiB, 500B (K/M/G/T are 1024-based); a bare number is
// MiB. null for anything else. The same rules as the command's --min-size (src/file_type.cpp).
function parseSize(text) {
  let s = text.replace(/\s+/g, '').toLowerCase();
  if (!s) return null;
  let unit = 2 ** 20;
  if (s.endsWith('ib')) {
    s = s.slice(0, -2);
    if (!/[kmgt]$/.test(s)) return null;
  } else if (s.endsWith('b')) {
    s = s.slice(0, -1);
    if (!s) return null;
    if (!/[kmgt]$/.test(s)) unit = 1;
  }
  const m = /^(\d+(?:\.\d*)?|\.\d+)([kmgt])?$/.exec(s);
  if (!m) return null;
  if (m[2]) unit = 1024 ** ('kmgt'.indexOf(m[2]) + 1);
  return Math.round(Number(m[1]) * unit);
}

// Whether a row shows. Types and sizes pick files; folders show with Folders, or with no type
// picked, and always in a folder view (`inFolder`), to keep moving through them. A file of
// unknown size doesn't show while a size bound is set.
function passesFilters(h, inFolder) {
  const f = state.filters;
  if (h.server) return true;
  if (h.dir) return inFolder || f.kinds.size === 0 || f.kinds.has('folder');
  if (f.kinds.size && !f.kinds.has(iconKind(h.name))) return false;
  if (f.min !== null || f.max !== null) {
    if (typeof h.size !== 'number') return false;
    if (f.min !== null && h.size < f.min) return false;
    if (f.max !== null && h.size > f.max) return false;
  }
  return true;
}
const applyFilters = (list, inFolder) => (filtersOn() ? list.filter((h) => passesFilters(h, inFolder)) : list.slice());

// "video or audio · at least 1.0 GiB": the size bounds as typed, in KiB, MiB and GiB whatever the
// window's sizes (Settings → Interface), as the size boxes take them.
function filtersText() {
  const f = state.filters;
  const parts = [];
  if (f.kinds.size) parts.push([...f.kinds].map((k) => FILTER_LABEL[k]).join(' or '));
  if (f.min !== null && f.max !== null) parts.push(`${fmtSize(f.min, 'iec')} to ${fmtSize(f.max, 'iec')}`);
  else if (f.min !== null) parts.push(`at least ${fmtSize(f.min, 'iec')}`);
  else if (f.max !== null) parts.push(`at most ${fmtSize(f.max, 'iec')}`);
  return parts.join(' · ');
}

// The list again with the filters as they are now; the selection and cursor stay on their rows.
function refilter() {
  if (!state.browse.under) {
    showFolder({ keep: true });
  } else {
    const cursorKey = cursorFollows() && state.hits[state.cursor] ? rowKey(state.hits[state.cursor]) : null;
    state.hits = sortRows(applyFilters(state.results, false));
    const c = cursorKey ? state.hits.findIndex((h) => rowKey(h) === cursorKey) : -1;
    state.cursor = c >= 0 ? c : (state.hits.length ? 0 : -1);
    picksFollowList();
    renderRows();
  }
  renderFilters();
}

// The button, the panel's chips and fields, and the strip above the list.
function renderFilters() {
  const f = state.filters;
  const n = f.kinds.size + (f.min !== null || f.max !== null ? 1 : 0);
  const btn = $('#filters-btn');
  btn.innerHTML = n ? `Filters<span class="f-count">${n}</span>` : 'Filters';
  btn.setAttribute('aria-pressed', String(n > 0));
  btn.title = n ? `Showing only ${filtersText()}` : 'Show only some file types or sizes';
  for (const chip of document.querySelectorAll('#f-kinds .chip')) {
    chip.setAttribute('aria-pressed', String(f.kinds.has(chip.dataset.kind)));
  }
  for (const chip of document.querySelectorAll('#f-presets .chip')) {
    const on = (parseSize(chip.dataset.min) ?? null) === f.min && (parseSize(chip.dataset.max) ?? null) === f.max;
    chip.setAttribute('aria-pressed', String(on && n > 0));
  }
  for (const [id, text] of [['#f-min', f.minText], ['#f-max', f.maxText]]) {
    const input = $(id);
    if (document.activeElement !== input) input.value = text;
    input.classList.toggle('bad', !!input.value.trim() && parseSize(input.value) === null);
  }
  renderFilterStrip();
}

function renderFilterStrip() {
  const strip = $('#filter-strip');
  const on = filtersOn() && (!!state.browse.under || !!state.browse.server);
  strip.hidden = !on;
  if (!on) return;
  strip.innerHTML = `<span class="what">Showing ${state.hits.length} of ${state.filterTotal} · ${esc(filtersText())}</span>` +
    '<button type="button" class="link" data-act="clear-filters">Clear filters</button>';
}

function clearFilters() {
  state.filters = { kinds: new Set(), min: null, max: null, minText: '', maxText: '' };
  refilter();
}

function openFilters(open) {
  $('#filters').hidden = !open;
  $('#filters-btn').setAttribute('aria-expanded', String(open));
  if (open) {
    showRecent(false);
    renderFilters();
  }
}

// A size field typed: applied when it reads as a size (or is empty); red otherwise.
function onSizeInput(which) {
  const input = $(which === 'min' ? '#f-min' : '#f-max');
  const text = input.value.trim();
  const bytes = text ? parseSize(text) : null;
  input.classList.toggle('bad', !!text && bytes === null);
  if (text && bytes === null) return;
  state.filters[which] = bytes;
  state.filters[`${which}Text`] = text;
  refilter();
}

// ---- recent searches -----------------------------------------------------------------------

const RECENT_MAX = 20;

const recentKey = (e) => [e.q, e.remote, e.server, e.top ? '' : e.path, e.exact].join('\u0001');

// A search that runs (Enter, or a recent one again) goes to the top, with where it ran and the
// filters on at the time.
function recordRecent(query) {
  const b = state.browse;
  const f = state.filters;
  const e = {
    q: query, remote: state.remote, server: b.server, path: b.top ? '' : b.path, top: !b.server || b.top,
    exact: exactOn(), kinds: [...f.kinds], min: f.min, max: f.max, minText: f.minText, maxText: f.maxText,
  };
  const key = recentKey(e);
  state.recent = [e, ...state.recent.filter((r) => recentKey(r) !== key)].slice(0, RECENT_MAX);
  send({ type: 'setRecent', items: state.recent });
}

// "Main › downloads/tv · Exact · video, at least 1.0 GiB"
function recentWhere(e) {
  const where = e.server ? (e.top || !e.path ? e.server : `${e.server} › ${e.path}`) : 'All servers';
  const extra = [];
  if (e.exact) extra.push('Exact');
  const kinds = (e.kinds || []).map((k) => FILTER_LABEL[k]).filter(Boolean);
  if (kinds.length) extra.push(kinds.join(' or '));
  // The size filter's bounds as it takes them: KiB, MiB, GiB (filtersText).
  if (typeof e.min === 'number' && typeof e.max === 'number') extra.push(`${fmtSize(e.min, 'iec')} to ${fmtSize(e.max, 'iec')}`);
  else if (typeof e.min === 'number') extra.push(`≥ ${fmtSize(e.min, 'iec')}`);
  else if (typeof e.max === 'number') extra.push(`≤ ${fmtSize(e.max, 'iec')}`);
  return [where, ...extra].join(' · ');
}

function showRecent(open) {
  const box = $('#recent');
  if (open && !state.recent.length) open = false;
  box.hidden = !open;
  if (!open) {
    state.recentSel = -1;
    return;
  }
  $('#filters').hidden = true;
  $('#filters-btn').setAttribute('aria-expanded', 'false');
  box.innerHTML = '<div class="r-head"><span>Recent searches</span></div>' + state.recent.map((e, i) =>
    `<div class="opt${i === state.recentSel ? ' on' : ''}" role="option" data-i="${i}" title="${esc(`${e.q} — ${recentWhere(e)}`)}">` +
    `<span class="r-q">${esc(e.q)}</span><span class="r-where">${esc(recentWhere(e))}</span>` +
    `<button type="button" class="r-del" data-del="${i}" title="Remove from recent searches" aria-label="Remove">×</button></div>`).join('') +
    '<div class="r-foot"><span></span><button type="button" class="link" data-act="clear-recent">Clear history</button></div>';
}

// Runs a recent search again where it ran: that server and folder, Exact and the filters.
function runRecent(e) {
  showRecent(false);
  const known = e.remote === ALL ? state.remotes.length > 1 : state.remotes.some((r) => r.name === e.remote);
  if (!known || (e.server && !state.remotes.some((r) => r.name === e.server))) {
    showBanner(`“${e.q}” was searched on a server that isn't configured any more.`);
    return;
  }
  state.filters = {
    kinds: new Set((e.kinds || []).filter((k) => FILTER_LABEL[k])),
    min: typeof e.min === 'number' ? e.min : null, max: typeof e.max === 'number' ? e.max : null,
    minText: e.minText || '', maxText: e.maxText || '',
  };
  $('#exact').setAttribute('aria-pressed', String(!!e.exact));
  renderFilters();
  if (e.remote !== state.remote) pickRemote(e.remote, false);
  const b = state.browse;
  const here = b.inited && !b.loading && (b.server || '') === (e.server || '') &&
    (!e.server || (b.top ? e.top : !e.top && b.path === e.path));
  state.pendingSearch = e.q;
  if (here) {
    runPendingSearch(true);
    return;
  }
  browseTo(e.server || '', e.path || '', !!e.top);
  if (!state.browse.loading) runPendingSearch(true); // All servers' top opens at once
}

function runPendingSearch(ok) {
  const q = state.pendingSearch;
  state.pendingSearch = null;
  if (!ok || !q) return;
  $('#query').value = q;
  renderSearchBox();
  searchBelow(q);
}

function removeRecent(i) {
  state.recent.splice(i, 1);
  send({ type: 'setRecent', items: state.recent });
  if (state.recentSel >= state.recent.length) state.recentSel = state.recent.length - 1;
  showRecent(state.recent.length > 0);
  $('#query').focus();
}

// Sets an icon element's SVG, only when it changes (queue rows are updated in place often).
function setIcon(el, name, dir) {
  const key = dir ? ':dir' : iconKind(name.slice(name.lastIndexOf('/') + 1));
  if (el.dataset.k === key) return;
  el.dataset.k = key;
  el.innerHTML = itemIcon(name, dir);
}

// `path` without its `folder` prefix, for search results below a folder ('' for the folder itself).
function relativeTo(path, folder) {
  if (path === folder) return '';
  if (!folder) return path;
  const base = folder.endsWith('/') ? folder : `${folder}/`;
  return path.startsWith(base) ? path.slice(base.length) : path;
}

// The folder's name for messages: "movies", the server at its top, "All servers".
function browseHere() {
  const b = state.browse;
  if (!b.server) return 'All servers';
  return b.crumbs.length ? b.crumbs[b.crumbs.length - 1].name : b.server;
}

// The folder's rows: its items, filtered by the words typed (every word, in any order).
function filteredItems() {
  const words = $('#query').value.trim().toLowerCase().split(/\s+/).filter(Boolean);
  const named = !words.length ? state.browse.items : state.browse.items.filter((it) => {
    const name = it.name.toLowerCase();
    return words.every((w) => name.includes(w));
  });
  state.filterTotal = named.length;
  return applyFilters(named, true);
}

// Shows the folder in the results table. `keep`: the picks and cursor stay on the same items (a
// filter change, a refreshed list); `select`: the item with that path (or server) gets the cursor,
// picked alone unless `unpicked` (a place left with nothing picked, come back to by Back or Forward).
// `picks`: a place come back to (Back, Forward, Esc out of search results) gets its picks back
// (picksNote), `select` then only placing the cursor. A row named in the same list (`keep`: the folder
// again after New folder or Rename) is picked alone only with one pick or none; while ticking, or
// with two or more picked, it only gets the cursor (3.9; 3.15 item 14).
function showFolder({ keep = false, select = null, unpicked = false, picks = null } = {}) {
  const cursorKey = keep && cursorFollows() && state.hits[state.cursor] ? rowKey(state.hits[state.cursor]) : null;
  const shown = keep && select === null && cursorShown();
  state.hits = sortRows(filteredItems());
  let cursor = cursorKey ? state.hits.findIndex((h) => rowKey(h) === cursorKey) : -1;
  let selected = -1; // the row asked for, found
  if (select !== null) {
    selected = state.hits.findIndex((h) => (h.server ? h.server === select : h.path === select));
    if (selected >= 0) cursor = selected;
  }
  state.cursor = cursor >= 0 ? cursor : (state.hits.length ? 0 : -1);
  if (keep) picksFollowList(); else picksNew();
  if (picks) picksBack(picks);
  else if (selected >= 0 && !(keep && escUnselects())) picksSet(new Set(unpicked ? [] : [keyOf(selected)]), { ticking: false, anchor: keyOf(selected), fresh: unpicked });
  if (!keep) picksQuiet(); // a new list, or a place come back to with its picks: nothing said
  const folders = state.hits.filter((h) => h.dir).length;
  const files = state.hits.length - folders;
  state.resultNote = state.browse.server ? `${counted(folders, 'folder')}, ${counted(files, 'file')}` : '';
  const list = $('#results');
  if (state.cursor >= 0 && select !== null) {
    list.scrollTop = Math.max(0, state.cursor * ROW - list.clientHeight / 2);
  } else if (!keep) {
    list.scrollTop = 0;
  }
  renderRows();
  if (shown && state.cursor >= 0) keepInView(state.cursor);
}

// Settings → Interface's "List each folder from the server when I open it" (gui.json browseLive):
// every way into a folder (a click, Up, Back and Forward, the crumbs, a typed address, a pin) asks
// for it listed from the server ({ fresh: true }), unless Refresh or F5 already does (`live`). The
// backend doesn't list one again that it listed in the last few seconds, and opens one from the
// file list (saying so) when the server can't be reached.
function freshly(live = false) {
  return state.browseLive && !live ? { fresh: true } : {};
}

// Opens a folder: `server` '' is All servers' own top; `top` a server's top. The answer comes
// as "browseResult"; the old rows stay until then.
// `history`: a move Back or Forward (not a new place), with the `scroll` the place had, `unpicked`
// when it was left with nothing picked, and its `picks` (picksNote).
function browseTo(server, path, top, { select = null, unpicked = false, live = false, keep = false, history = false, scroll = null, picks = null } = {}) {
  const b = state.browse;
  // Another place: the words in the search box were for the last one, as in Explorer.
  const elsewhere = server !== b.server || (top || !server ? !b.top : b.top || path !== b.path);
  if (elsewhere) $('#query').value = '';
  if (!history) navTo({ remote: state.remote, server, path: top ? '' : path, top: !server || top });
  b.inited = true;
  if (b.under) {
    stopSearch();
    state.lists = []; // the search's sources: the footer shows the folder's own from now on
    renderListStatus();
  }
  b.under = null;
  b.typed = null;
  b.wordsFrom = null;
  b.pendingScroll = scroll;
  state.addr.error = '';
  state.addr.unpin = null;
  if (state.addr.editing) endEdit(false);
  if (!server) {
    Object.assign(b, { server: '', path: '', top: true, crumbs: [], error: '', loading: false, source: '', uploadable: false });
    b.items = state.remotes.map((r, i) => ({ name: r.name, path: '', dir: true, server: r.name, remote: r.name,
      info: r.error ? 'misconfigured' : `${r.user}@${r.host}`, ord: i }));
    remember();
    showFolder({ select, unpicked, picks });
    navShown();
    renderBrowseBar();
    return;
  }
  b.id += 1;
  const sameFolder = b.server === server && b.path === path && b.top === top;
  if (b.server !== server || top) b.crumbs = []; // the bar shows the new place's path when it opens
  Object.assign(b, { server, path, top, loading: true, error: '', pendingSelect: select, pendingUnpicked: unpicked, pendingPicks: picks,
    keepSelection: keep || (live && sameFolder) });
  renderBrowseBar();
  renderEmpty();
  send({ type: 'browse', id: b.id, remote: server, path, top, live, ...freshly(live) });
}

// Where browse is, to reopen there while the window runs.
function remember() {
  const b = state.browse;
  if (state.remote === ALL) state.browsePaths[ALL] = b.server;
  if (b.server) {
    if (b.top) delete state.browsePaths[b.server];
    else state.browsePaths[b.server] = b.path;
  }
  // For a page opened again by the window (onPageRestored): it outlives the page, not grab.
  try { sessionStorage.setItem('grab.paths', JSON.stringify(state.browsePaths)); } catch (e) { /* no storage */ }
}

// Browse mode starts where it last was for the server picked in this run (All servers: in the
// server it had open, else its list of servers); the first time, at the server's top.
function enterBrowse() {
  const all = state.remote === ALL;
  const server = all ? (state.browsePaths[ALL] || '') : state.remote;
  if (!server || !state.remotes.some((r) => r.name === server)) { browseTo('', '', true); return; }
  const path = state.browsePaths[server];
  browseTo(server, path === undefined ? '' : path, path === undefined);
}

function onBrowseResult(msg) {
  const b = state.browse;
  if (msg.id !== b.id) return; // an older request
  const wasLoading = b.loading;
  if (msg.typed || msg.pin) {
    // An address typed in the path bar, or a pin opened (its path as saved): a failure leaves the
    // folder on screen as it was, and says why there (with Unpin when the pin's folder isn't there
    // or can't be listed: its pin dims in Quick access until it opens again).
    if (!b.typed || b.typed.server !== msg.remote) return;
    const pin = msg.pin && typeof b.typed.pin === 'string' ? b.typed.pin : null;
    b.typed = null;
    b.loading = false;
    if (pin !== null) {
      const key = goneKey(msg.remote, pin);
      if (msg.error && msg.failure) quick.gone.set(key, msg.failure === 'denied' ? 'can’t be listed' : 'not found');
      else if (!msg.error) quick.gone.delete(key);
    }
    if (msg.error) {
      state.addr.error = msg.error;
      state.addr.unpin = pin !== null && msg.failure ? { server: msg.remote, path: pin } : null;
      renderBrowseBar();
      renderSuggest();
      return;
    }
    navNote(); // the place on screen, before it goes
    if (msg.remote !== state.remote && state.remote !== ALL) pickRemote(msg.remote, false);
    navTo({ remote: state.remote, server: msg.remote, path: msg.top ? '' : msg.path, top: msg.top });
    b.server = msg.remote;
    b.pendingSelect = msg.select || null;
    b.pendingUnpicked = false;
    b.pendingPicks = null;
    b.pendingScroll = null;
    b.keepSelection = false;
    if (state.addr.editing) endEdit(document.activeElement === $('#address'));
  } else if (msg.remote !== b.server || b.typed) {
    return;
  }
  Object.assign(b, {
    loading: false, error: msg.error || '', hint: msg.hint || '', detail: msg.detail || '', path: msg.path, top: msg.top, crumbs: msg.crumbs || [],
    source: msg.source || '', age: msg.age || 0, unreached: !!msg.unreached, refused: msg.refused || '',
    refreshing: !!msg.refreshing, listError: msg.listError || '', listRefused: msg.listRefused || '',
    severalRoots: !!msg.severalRoots, uploadable: !!msg.uploadable && !msg.error,
  });
  // `ord`: the backend's order (folders first, A to Z), the default one.
  b.items = (msg.items || []).map((it, i) => ({ ...it, remote: msg.remote, ord: i }));
  // Read-only or not, once a session per server: the menus grey what it refuses.
  if (!msg.error) askAccount(msg.remote);
  if (!b.under) {
    showFolder({ keep: msg.update || b.keepSelection, select: b.pendingSelect, unpicked: b.pendingUnpicked, picks: b.pendingPicks });
    if (!msg.error && wasLoading) remember();
    navShown();
    if (state.pendingSearch && wasLoading) runPendingSearch(!msg.error);
  }
  b.pendingSelect = null;
  b.pendingUnpicked = false;
  b.pendingPicks = null;
  b.keepSelection = false;
  renderBrowseBar();
}

// A server that refuses grab, in a few words; `why` as the backend names it (refusal::cause).
function refusedWords(server, why) {
  switch (why) {
    case 'hostKeyChanged': return `${server}’s host key has changed`;
    case 'hostKey': return `grab can’t check ${server}’s host key`;
    case 'jump': return `the login of ${server}’s jump host was refused`;
    case 'jumpKeyChanged': return `the host key of ${server}’s jump host has changed`;
    case 'jumpKey': return `grab can’t check the host key of ${server}’s jump host`;
    default: return `${server}’s login was refused`;
  }
}

// A file list's refresh ended on a refused login: neither the folder nor the search is asked again
// (nothing on that server gets in until someone acts), so what says "refreshing" ends here, with why.
function onListFailed(msg) {
  const b = state.browse;
  if (b.server === msg.remote) {
    Object.assign(b, { refreshing: false, listError: msg.error || '', listRefused: msg.refused || '' });
    renderBrowseBar();
  }
  const waiting = state.lists.filter((l) => l.remote === msg.remote);
  if (!waiting.length) return;
  for (const l of waiting) Object.assign(l, { refreshing: false, error: msg.error || '' });
  renderListStatus();
}

// ---- back and forward: the places Browse opened -------------------------------------------

const NAV_MAX = 50; // places kept behind

function samePlace(a, b) {
  return !!a && !!b && a.remote === b.remote && a.server === b.server && a.top === b.top && (a.top || a.path === b.path);
}

// The place on screen as it is now: the cursor row, whether it was picked (nothing picked after a
// press on the blank part), the scroll, and the picks with the ticking state (3.9). Null when its rows
// were just cleared (a server switch, which has dropped the picks too); with every row hidden by the
// words or the filters it is noted all the same, for its hidden picks.
function placeNow() {
  if (!state.hits.length && !state.picks.keys.size) return null;
  const h = state.hits[state.cursor];
  return { cursorKey: h ? (h.server || h.path) : null, unpicked: !pickIndexes().length, scroll: $('#results').scrollTop, picks: picksNote() };
}

// The folder's place for a search started from the words typed in the search box: its cursor row
// and scroll as they were before the first word filtered it (`wordsFrom`, noted by the box's input),
// with the picks as they are now.
function placeBeforeWords() {
  const from = state.browse.wordsFrom;
  const now = placeNow();
  if (!from || !now) return now || from;
  return { ...now, cursorKey: from.cursorKey, scroll: from.scroll, unpicked: from.unpicked && now.unpicked };
}

// Notes the place on screen (placeNow), to come back to it. While a search's results below it show,
// the folder as it was when the search began: the results are no place of their own.
function navNote() {
  const c = state.nav.cur;
  if (!c || !c.shown) return;
  const u = state.browse.under;
  const now = u ? u.before : placeNow();
  if (now) Object.assign(c, now);
}

// A new place opens (not by Back or Forward): the one before goes on the back list, and Forward
// empties. The same place again (Refresh, back to Browse from Files) changes nothing.
function navTo(place) {
  const n = state.nav;
  if (samePlace(n.cur, place)) return;
  navNote();
  if (n.cur) {
    n.back.push(n.cur);
    if (n.back.length > NAV_MAX) n.back.shift();
  }
  n.fwd = [];
  n.cur = { ...place, cursorKey: null, scroll: null, shown: false };
}

// The place opened is on screen: its row and scroll can be noted from now on. A move Back or
// Forward gets its scroll back (and its row, picked when it opened).
function navShown() {
  const b = state.browse;
  const c = state.nav.cur;
  if (c && samePlace(c, { remote: state.remote, server: b.server, path: b.path, top: b.top })) c.shown = true;
  if (b.pendingScroll != null) {
    $('#results').scrollTop = b.pendingScroll;
    if (state.cursor >= 0) keepInView(state.cursor);
    renderRows();
  }
  b.pendingScroll = null;
}

// Back (-1) or Forward (+1). Back first closes the results of a search, as Esc does; Forward
// closes them and goes on. Another server's place switches the server picker to it; a place on
// a server no longer configured is skipped.
function navGo(dir) {
  if (settings.open || modal) return;
  if (viewer.open) { // Back (or Forward) leaves the viewer first
    closeViewer();
    return;
  }
  const n = state.nav;
  if (state.browse.under) {
    closeBelow();
    if (dir < 0) return;
  }
  const from = dir < 0 ? n.back : n.fwd;
  const to = dir < 0 ? n.fwd : n.back;
  let place = null;
  while (from.length && !place) {
    const p = from.pop();
    if (!p.server || state.remotes.some((r) => r.name === p.server)) place = p;
  }
  if (!place) {
    renderBrowseBar();
    return;
  }
  navNote();
  if (n.cur) to.push(n.cur);
  n.cur = { ...place, shown: false };
  if (place.remote !== state.remote) pickRemote(place.remote, false);
  // The place's picks come back with it, ticking state and all (3.9; 3.15 item 8).
  browseTo(place.server, place.path, place.top, { select: place.cursorKey, unpicked: !!place.unpicked, history: true, scroll: place.scroll,
    picks: place.picks || null });
}

// A place's name for the buttons' hints: the folder, the server at its top, "All servers"; with
// the server added when it isn't the one on screen.
function placeName(p) {
  if (!p.server) return 'All servers';
  const name = p.top ? nameVisible(p.server) : bidiVisible(p.path.split('/').filter(Boolean).pop() || '/');
  return p.server === state.browse.server || p.top ? name : `${name} on ${nameVisible(p.server)}`;
}

function openRow(h) {
  if (h.server) browseTo(h.server, '', true);
  else if (h.dir) browseTo(state.browse.server || h.remote, h.path, false);
}

function browseUp() {
  const b = state.browse;
  if (b.under) { closeBelow(); return; }
  if (!b.server) return;
  if (b.top) {
    if (state.remote === ALL) browseTo('', '', true, { select: b.server });
    return;
  }
  const c = b.crumbs;
  if (c.length >= 2) browseTo(b.server, c[c.length - 2].path, false, { select: b.path });
  else browseTo(b.server, '', true, { select: b.path });
}

// A search result's folder: it opens with the result picked, and the results close, with their
// words.
function openHitFolder(h) {
  const server = h.remote || state.remote;
  if (state.browse.under) {
    stopSearch();
    state.lists = [];
    renderListStatus();
    $('#query').value = '';
  }
  if (state.remote === ALL) state.browsePaths[ALL] = server;
  browseTo(server, parentOf(h.path), false, { select: h.path });
}

// Enter in the search box: the folder and everything below it, folders and files, from the
// server's list (or live, for a folder deeper than the list). At All servers' top that is every
// server, and at the top of a server with several search roots, all of them (`whole`: no one
// folder holds them).
function searchBelow(query) {
  const b = state.browse;
  const all = !b.server;
  const whole = all || (b.top && b.severalRoots);
  showBanner('');
  // `before`: the folder as the search found it (its picks, cursor and scroll), for Esc, ✕ and Back
  // out of the results, and for Back's history (navNote); a search again over results keeps it. The
  // words typed for it filtered the folder at once, moving its cursor and scroll: those come from
  // before the first word (`wordsFrom`), the picks as they are now.
  const before = b.under ? b.under.before : placeBeforeWords();
  b.under = { query, path: b.path, all, whole, name: browseHere(), before };
  state.addr.error = ''; // a failed address is behind us
  state.addr.unpin = null;
  recordRecent(query);
  state.results = [];
  state.filterTotal = 0;
  state.searchId += 1;
  state.lastQuery = query;
  state.searchStarted = performance.now();
  state.hits = [];
  state.cursor = -1;
  picksNew();
  state.lists = [];
  renderListStatus();
  renderBrowseBar();
  setSearching(true);
  renderRows();
  const msg = { type: 'search', id: state.searchId, remote: all ? ALL : b.server, query, mode: 'any', exact: exactOn() };
  if (!whole) msg.under = b.path;
  send(msg);
}

// Back from search results to the folder (Esc, ✕, Back): the folder's picks, cursor and scroll as the
// search found them (L6, L13; 3.15 item 9); the results' own picks go with them.
function closeBelow() {
  const b = state.browse;
  if (!b.under) return;
  const before = b.under.before;
  stopSearch();
  b.under = null;
  b.wordsFrom = null;
  state.lists = [];
  renderListStatus();
  $('#query').value = '';
  if (before) {
    showFolder({ select: before.cursorKey, unpicked: before.unpicked, picks: before.picks });
    const list = $('#results');
    list.scrollTop = before.scroll;
    if (state.cursor >= 0) keepInView(state.cursor);
    renderRows();
  } else {
    showFolder();
  }
  renderBrowseBar();
}

function renderBrowseBar() {
  const a = state.addr;
  $('#crumbs').hidden = a.editing;
  $('#browse-blank').hidden = a.editing;
  $('#address-box').hidden = !a.editing;
  const b = state.browse;
  // The path: [All servers ›] server › folder › folder; every step but the last opens.
  const steps = [];
  if (state.remote === ALL) steps.push({ name: 'All servers', server: '' });
  if (b.server) {
    steps.push({ name: b.server, server: b.server, top: true });
    for (const c of b.crumbs) steps.push({ name: c.name, server: b.server, path: c.path });
  }
  // Search results end the path, as in Explorer.
  if (b.under) steps.push({ name: `Search results for “${b.under.query}”`, results: true });
  b.steps = steps;
  const said = (s) => (s.top ? escName(s.name) : esc(s.name));
  // `data-menu`: each step's right-click menu (crumbMenu).
  $('#crumbs').innerHTML = steps.map((s, i) => (s.results
    ? `<button type="button" class="crumb here results" data-edit data-menu="${i}" tabindex="-1">${esc(s.name)}</button>`
    : i === steps.length - 1
    ? `<button type="button" class="crumb here" data-edit data-menu="${i}" tabindex="-1" title="${s.path == null ? said(s) : esc(s.path)}">${said(s)}</button>`
    : `<button type="button" class="crumb" data-step="${i}" data-menu="${i}" title="${s.path == null ? said(s) : esc(s.path)}">${said(s)}</button>`))
    .join('<span class="sep">›</span>');
  $('#browse-up').disabled = !b.under && (!b.server || (b.top && state.remote !== ALL));
  const n = state.nav;
  const back = $('#browse-back');
  const fwd = $('#browse-fwd');
  back.disabled = !b.under && !n.back.length;
  back.title = b.under ? 'Back to the folder (Alt+←)'
    : n.back.length ? `Back to ${placeName(n.back[n.back.length - 1])} (Alt+←)` : 'Back (Alt+←)';
  fwd.disabled = !n.fwd.length;
  fwd.title = n.fwd.length ? `Forward to ${placeName(n.fwd[n.fwd.length - 1])} (Alt+→)` : 'Forward (Alt+→)';
  $('#browse-refresh').hidden = !b.server || !!b.under;
  $('#browse-refresh').disabled = b.loading;
  renderSearchBox();
  renderQuick();
  // Where the folder's rows came from, in the footer (search results have their own, beside it).
  // An address (or pin) that didn't open says why here once the field is closed (in its list
  // while it is open), until Browse goes somewhere.
  const status = $('#browse-status');
  // A long error shrinks on its own: the Unpin link after it stays in sight.
  const unpinLink = a.error && !b.under && !a.editing && !!a.unpin && !(state.flash && state.flash.until > Date.now());
  status.classList.toggle('has-link', unpinLink);
  if (state.flash && state.flash.until > Date.now()) {
    status.textContent = bidiVisible(state.flash.text);
  } else if (a.error && !b.under && !a.editing) {
    status.innerHTML = `<span class="bad" title="${esc(a.error)}">${esc(a.error)}</span>` +
      (a.unpin ? `<span class="tail">${UNPIN_GONE}</span>` : '');
  } else if (b.under) {
    status.textContent = '';
  } else if (b.loading) {
    status.textContent = ''; // a folder listed from the server shows as an activity
  } else if (!b.server) {
    status.textContent = '';
  } else {
    const parts = [];
    if (b.source === 'list') parts.push(`from the file list, ${fmtAge(b.age)} old`);
    else if (b.source === 'live') parts.push(b.age < 5 ? 'listed from the server' : `listed from the server ${fmtAge(b.age)} ago`);
    // Settings → Interface lists each folder from the server: this one couldn't be, so it shows what
    // grab had ("from the file list, 5 min old: Main can't be reached", or "... Main's login was
    // refused": the server is there then).
    const unreached = b.unreached && parts.length
      ? `: <span class="bad">${esc(b.refused ? refusedWords(b.server, b.refused) : `${b.server} can’t be reached`)}</span>` : '';
    // The list's own failure, with its cause when the login was refused (once, if said already).
    const listWhy = b.listRefused && !(unreached && b.refused) ? `: ${refusedWords(b.server, b.listRefused)}` : '';
    if (b.refreshing) parts.push('refreshing the list');
    status.innerHTML = (b.refreshing ? '<span class="spinner"></span>' : '') + esc(parts[0] || '') + unreached +
      esc(parts.slice(1).map((p) => ` · ${p}`).join('')) +
      (b.listError ? ` · <span class="bad" title="${esc(b.listError)}">${esc(`list refresh failed${listWhy}`)}</span>` : '');
  }
  status.title = status.textContent; // in full, when a narrow window cuts it short
}

// ---- the address bar: the path bar turned into a field ------------------------------------

// The place shown, as an address: the folder's path ('' at a server's top); in All servers
// "Server:path".
function currentAddress() {
  const b = state.browse;
  const path = b.top ? '' : b.path;
  if (state.remote !== ALL) return path;
  return b.server ? `${b.server}:${path}` : '';
}

// A configured server's name, matched without case; '' when there is none.
function findRemote(name) {
  const n = name.trim().toLowerCase();
  const r = state.remotes.find((x) => x.name.toLowerCase() === n);
  return r ? r.name : '';
}

// The server and path a typed address names: "Server:path" when the part before the first ':'
// is a server's name (so "Star Wars: x" stays a path), else a path on the server on screen.
function parseAddress(text) {
  const t = text.trim();
  const colon = t.indexOf(':');
  const named = colon > 0 ? findRemote(t.slice(0, colon)) : '';
  if (named) return { server: named, path: t.slice(colon + 1).trim() };
  return { server: state.remote === ALL ? state.browse.server : state.remote, path: t };
}

// A click on the path bar's empty part or its current folder, Ctrl+L, Alt+D or F4: the path as
// text, all of it selected, and Quick access's pins listed under it.
function startEdit() {
  if (settings.open || modal) return;
  const a = state.addr;
  const input = $('#address');
  closePins();
  if (!a.editing) {
    Object.assign(a, { editing: true, typed: '', field: currentAddress(), shown: [], sel: -1, cache: new Map(), want: '', error: '', unpin: null });
    input.value = a.field;
    const example = state.remotes.length ? state.remotes[0].name : 'Main';
    input.placeholder = state.remote === ALL ? `A server and a path, e.g. ${example}:downloads`
      : `Type a path on ${state.remote}`;
    renderBrowseBar();
    updateSuggest();
  }
  input.focus();
  input.select();
}

// The path bar again; `focus`: the results take the keyboard (Esc, a folder opened). An error
// shown in the field's list goes to the footer (PINS.md 3.10), as one for an address still being
// opened does when it comes.
function endEdit(focus = true) {
  const a = state.addr;
  if (!a.editing) return;
  Object.assign(a, { editing: false, shown: [], sel: -1 });
  renderSuggest();
  renderBrowseBar();
  if (focus) $('#results').focus();
}

// Enter: opens the typed address. A server's top opens at once; a path goes to the backend,
// which also opens a file's folder with it picked. The folder on screen stays until the answer.
function goAddress() {
  const a = state.addr;
  const { server, path } = parseAddress($('#address').value);
  a.shown = [];
  a.sel = -1;
  renderSuggest();
  if (!server) {
    const example = state.remotes.length ? state.remotes[0].name : 'Main';
    a.error = `Start with a server's name, e.g. ${example}:downloads`;
    a.unpin = null;
    renderBrowseBar();
    renderSuggest();
    return;
  }
  const b = state.browse;
  if (b.under) closeBelow();
  if (!path) {
    endEdit();
    if (server !== state.remote && state.remote !== ALL) pickRemote(server, false);
    browseTo(server, '', true);
    return;
  }
  a.error = '';
  a.unpin = null;
  renderSuggest();
  b.id += 1;
  b.typed = { server };
  b.loading = true;
  renderBrowseBar();
  send({ type: 'browse', id: b.id, remote: server, path, typed: true, ...freshly() });
}

const SUGGEST_MAX = 12;   // rows in the address field's list
const SUGGEST_PINS = 5;   // pins among them once something is typed

// Quick access's pins for the address field's list, as Quick access shows them: all of them (up
// to SUGGEST_MAX) while nothing is typed; else those whose name or path holds the text, ignoring
// case (up to SUGGEST_PINS). In All servers (or for another server's pin) as "Server:path".
function addressPins(text) {
  const t = text.trim().toLowerCase();
  const list = pinRows().map((r) => {
    const where = state.remote === ALL || r.server !== state.remote ? `${r.server}:${r.path}` : r.path;
    return { label: r.name, text: where, where, pin: { server: r.server, path: r.path } };
  });
  if (!t) return list.slice(0, SUGGEST_MAX);
  return list.filter((s) => [s.label, s.pin.path, s.text].some((x) => x.toLowerCase().includes(t))).slice(0, SUGGEST_PINS);
}

// The suggestions for the text typed: Quick access's pins first (addressPins), then the folders of
// its parent that start with its last part (from the list and this session's live listings, asked
// once per folder), up to 12 in all; in All servers' own top, the servers.
function updateSuggest() {
  const a = state.addr;
  a.sel = -1;
  a.shown = [];
  const text = a.typed;
  const pinned = addressPins(text);
  if (!text.trim()) {
    a.shown = pinned;
    renderSuggest();
    return;
  }
  const colon = text.indexOf(':');
  const named = colon > 0 ? findRemote(text.slice(0, colon)) : '';
  if (!named && state.remote === ALL && !state.browse.server) {
    const word = text.trim().toLowerCase();
    a.shown = [...pinned, ...state.remotes.filter((r) => r.name.toLowerCase().startsWith(word))
      .map((r) => ({ label: r.name, text: `${r.name}:`, server: true }))].slice(0, SUGGEST_MAX);
    renderSuggest();
    return;
  }
  const server = named || (state.remote === ALL ? state.browse.server : state.remote);
  const rest = (named ? text.slice(colon + 1) : text).trimStart();
  const slash = rest.lastIndexOf('/');
  const parent = rest.slice(0, slash + 1);
  const word = rest.slice(slash + 1).toLowerCase();
  if (!server || (slash < 0 && !word)) {
    a.shown = pinned;
    renderSuggest();
    return;
  }
  const key = `${server}\n${parent}`;
  a.want = key;
  if (!a.cache.has(key)) {
    a.cache.set(key, null);
    send({ type: 'suggest', remote: server, path: parent });
  }
  const prefix = named ? `${named}:` : '';
  a.shown = [...pinned, ...(a.cache.get(key) || []).filter((n) => n.toLowerCase().startsWith(word)).slice(0, SUGGEST_MAX - pinned.length)
    .map((n) => ({ label: n, text: `${prefix}${parent}${n}` }))];
  renderSuggest();
}

function onSuggestions(msg) {
  const a = state.addr;
  const key = `${msg.remote}\n${msg.path}`;
  if (!a.cache.has(key)) return; // asked during an earlier edit
  a.cache.set(key, msg.folders || []);
  if (a.editing && a.want === key && a.sel < 0) updateSuggest();
  // The server's list is being fetched: the next keystroke asks again.
  if (msg.later) a.cache.delete(key);
}

// The field's list: the pins under "Quick access", the folders (or servers), and why the last
// address or pin didn't open (PINS.md 3.10: the field keeps the focus after Enter, so it shows
// here; the footer shows it once the field closes).
function renderSuggest() {
  const a = state.addr;
  const box = $('#suggest');
  const input = $('#address');
  const why = a.editing && !!a.error;
  const open = a.editing && (a.shown.length > 0 || why);
  box.hidden = !open;
  input.setAttribute('aria-expanded', String(open));
  if (why) input.setAttribute('aria-describedby', 'address-why');
  else input.removeAttribute('aria-describedby');
  if (!open) {
    box.innerHTML = '';
    return;
  }
  const option = (s, i) => `<div class="opt${i === a.sel ? ' on' : ''}" role="option" data-i="${i}" aria-selected="${i === a.sel}"` +
    `${s.pin ? ` title="${esc(s.where)}"` : ''}>${s.server ? '' : FOLDER_ICON}` +
    `${s.pin ? `<span class="s-name">${esc(s.label)}</span><span class="s-path">${esc(s.where)}</span>` : `<span>${esc(s.label)}</span>`}</div>`;
  const pins = a.shown.filter((s) => s.pin).length; // first
  box.innerHTML = (pins ? '<div role="group" aria-labelledby="suggest-qa"><div class="s-head" id="suggest-qa">Quick access</div>' +
    `${a.shown.slice(0, pins).map(option).join('')}</div>` : '') +
    a.shown.slice(pins).map((s, k) => option(s, pins + k)).join('') +
    (why ? `<div class="err" id="address-why" role="alert">${esc(a.error)}${a.unpin ? UNPIN_GONE : ''}</div>` : '');
  const on = box.querySelector('.on');
  if (on) on.scrollIntoView({ block: 'nearest' });
}

$('#browse-bar').addEventListener('click', (ev) => {
  if (state.addr.editing) return;
  const t = ev.target;
  if (t.closest('[data-edit], .address-ico') || ['crumbs', 'browse-blank', 'browse-bar'].includes(t.id) ||
    t.classList.contains('sep')) {
    startEdit();
  }
});
$('#address').addEventListener('input', () => {
  const a = state.addr;
  a.typed = $('#address').value;
  a.field = a.typed;
  if (a.error) {
    a.error = '';
    a.unpin = null;
    renderBrowseBar();
  }
  updateSuggest();
});
$('#address').addEventListener('keydown', (ev) => {
  const a = state.addr;
  const input = $('#address');
  if (ev.key === 'Enter') {
    // A pin highlighted opens as saved; anything else as typed.
    ev.preventDefault();
    const s = a.shown[a.sel];
    if (s && s.pin) openPin(s.pin.server, s.pin.path);
    else goAddress();
  } else if (ev.key === 'Escape') {
    // The suggestions close first (the field's own text comes back), then the field.
    ev.preventDefault();
    ev.stopPropagation();
    if (a.shown.length) {
      if (a.sel >= 0) input.value = a.field;
      a.shown = [];
      a.sel = -1;
      renderSuggest();
    } else {
      endEdit();
    }
  } else if ((ev.key === 'ArrowDown' || ev.key === 'ArrowUp') && a.shown.length) {
    // Through the suggestions and back to the field's own text; the field shows the one highlighted.
    ev.preventDefault();
    const n = a.shown.length;
    if (ev.key === 'ArrowDown') a.sel = a.sel + 1 >= n ? -1 : a.sel + 1;
    else a.sel = a.sel < 0 ? n - 1 : a.sel - 1;
    input.value = a.sel >= 0 ? a.shown[a.sel].text : a.field;
    renderSuggest();
  } else if (ev.key === 'Tab' && !ev.shiftKey && !ev.ctrlKey && !ev.altKey && a.shown.length) {
    // Completes the highlighted suggestion (a pin only when highlighted), else the first folder or
    // server, and goes on into it; with none, Tab leaves the field as usual.
    const pick = a.sel >= 0 ? a.shown[a.sel] : a.shown.find((s) => !s.pin);
    if (!pick) return;
    ev.preventDefault();
    input.value = pick.server ? pick.text : `${pick.text}/`;
    a.typed = input.value;
    a.field = a.typed;
    updateSuggest();
  }
});
$('#address').addEventListener('blur', () => endEdit(false));
$('#suggest').addEventListener('mousedown', (ev) => ev.preventDefault()); // the field keeps the focus
$('#suggest').addEventListener('click', (ev) => {
  if (ev.target.closest('[data-act="unpin-gone"]')) {
    unpinGone();
    return;
  }
  const o = ev.target.closest('[data-i]');
  if (!o) return;
  const s = state.addr.shown[Number(o.dataset.i)];
  if (s.pin) {
    openPin(s.pin.server, s.pin.path);
    return;
  }
  $('#address').value = s.text;
  goAddress();
});
$('#browse-status').addEventListener('click', (ev) => {
  if (ev.target.closest('[data-act="unpin-gone"]')) unpinGone();
});

$('#crumbs').addEventListener('click', (ev) => {
  const btn = ev.target.closest('[data-step]');
  if (!btn) return;
  $('#results').focus(); // the crumbs are drawn again: the keyboard goes on in the folder
  const s = state.browse.steps[Number(btn.dataset.step)];
  if (!s.server) browseTo('', '', true, { select: state.browse.server });
  else if (s.top) browseTo(s.server, '', true);
  else browseTo(s.server, s.path, false);
});
// A crumb's own menu, by the mouse, the menu key or Shift+F10 (on a crumb that has the focus).
$('#crumbs').addEventListener('contextmenu', (ev) => {
  const btn = ev.target instanceof Element ? ev.target.closest('[data-menu]') : null;
  if (!btn) return;
  ev.preventDefault();
  showMenu(ev.clientX, ev.clientY, crumbMenu(state.browse.steps[Number(btn.dataset.menu)]));
});
$('#crumbs').addEventListener('keydown', (ev) => {
  if (!((ev.key === 'F10' && ev.shiftKey) || ev.key === 'ContextMenu')) return;
  const btn = ev.target instanceof Element ? ev.target.closest('[data-menu]') : null;
  if (!btn) return;
  ev.preventDefault();
  const r = btn.getBoundingClientRect();
  showMenu(r.left, r.bottom, crumbMenu(state.browse.steps[Number(btn.dataset.menu)]), true);
});

// A crumb's menu: Quick access and its save-to rule for a folder's (not the server's top, All
// servers or search results), its path, and the address bar to type in.
function crumbMenu(s) {
  const items = [];
  const folder = !!s && !!s.server && !s.top && !s.results && !!s.path;
  if (folder) {
    const b = state.browse;
    const here = !b.under && b.server === s.server && !b.top && b.path === s.path;
    items.push(pinEntry(s.server, s.path, here), ...saveToEntries(s.server, s.path), '-',
      { label: 'Copy path', act: () => copyText([s.path]) });
  }
  items.push({ label: 'Edit address', key: 'Ctrl+L', act: () => startEdit() });
  return items;
}

// ---- Quick access: pinned folders per server (PINS.md, chunk 2) ------------------------------
// The Quick access button between Up and the address bar opens the pins of the server on screen
// (under All servers, every server's under its name, the one on screen first); the same pins come
// first in the address field's list. A folder row's, a folder hit's, the list's empty part's and a
// crumb's menus pin and unpin, as Ctrl+D pins the open folder (never unpins); Alt+1 to Alt+9 open
// the first nine; Unpin all… unpins a server's every pin after a question. The backend owns the
// list: the page asks one change at a time (pinsAdd, pinsRemove, pinsRename, pinsMove, pinsClear)
// and shows what "pins" posts back, also after grab's own renames, moves and deletes carried pins
// along. Nothing asks a server anything but opening a pin, which goes as a typed address does: its
// folder exactly as saved, the window where it was until the answer, a failure said in the footer
// with Unpin beside it.

const pinsOf = (server) => (server && Array.isArray(quick.pins[server]) ? quick.pins[server] : []);
const goneKey = (server, path) => `${server}\n${path}`;

// The name a pin shows: its own, else its folder's last name (pins::shown_name).
function pinName(p) {
  if (p.name) return p.name;
  let path = p.path;
  while (path.length > 1 && path.endsWith('/')) path = path.slice(0, -1);
  return path.slice(path.lastIndexOf('/') + 1) || path;
}

// The index of `server`'s pin of `path`, -1 for none: the same spelling first, else the same folder
// as server_files::canonical makes it with the account's home (pins::find).
function pinIndex(server, path) {
  const list = pinsOf(server);
  const same = list.findIndex((p) => p.path === path);
  if (same >= 0 || !list.length) return same;
  const a = ops.accounts.get(server);
  const home = (a && a.home) || '';
  const at = serverCanonical(path, home);
  return list.findIndex((p) => serverCanonical(p.path, home) === at);
}

// The pins as the list shows them, in groups: the server picked's; under All servers each server's
// with any, the one on screen first, then the picker's order. A row: { server, path, name, own (its
// own name, '' none), i (its place in its server's list), gone (why it didn't open, '' none) }.
function pinGroups() {
  const names = state.remotes.map((r) => r.name);
  if (state.remote !== ALL) {
    return names.includes(state.remote) ? [{ server: state.remote, pins: pinRowsOf(state.remote) }] : [];
  }
  const on = state.browse.server;
  const order = names.includes(on) ? [on, ...names.filter((n) => n !== on)] : names;
  return order.map((server) => ({ server, pins: pinRowsOf(server) })).filter((g) => g.pins.length);
}

function pinRowsOf(server) {
  return pinsOf(server).map((p, i) => ({ server, path: p.path, name: pinName(p), own: p.name || '', i,
    gone: quick.gone.get(goneKey(server, p.path)) || '' }));
}

const pinRows = () => pinGroups().flatMap((g) => g.pins);

// `server`'s pins at or below `paths`, compared as server_files::canonical makes them with the
// account's home (pins::drop_below): what a delete of `paths` unpins.
function pinsBelow(server, paths) {
  const a = ops.accounts.get(server);
  const home = (a && a.home) || '';
  const gone = paths.map((p) => serverCanonical(p, home));
  return pinsOf(server).filter((p) => {
    const at = serverCanonical(p.path, home);
    return gone.some((g) => at === g || at.startsWith(g.endsWith('/') ? g : `${g}/`));
  });
}

// Why the open folder can't be pinned now, or '': one folder of one server (not a server's top,
// All servers' or search results, nor the login folder '~' of several roots, which has no path),
// opened.
function pinHereWhy() {
  const b = state.browse;
  if (!b.server || b.under || b.top || !b.path) return 'Open a folder of a server first.';
  if (b.loading) return `${browseHere()} is still opening.`;
  return '';
}

// "Pin to Quick access" or "Unpin from Quick access" for `path` of `server`, as it is now; `here`:
// the open folder's, whose Pin is Ctrl+D (which never unpins).
function pinEntry(server, path, here = false) {
  if (pinIndex(server, path) >= 0) return { label: 'Unpin from Quick access', act: () => unpinFolder(server, path) };
  const why = here ? pinHereWhy() : '';
  return { label: 'Pin to Quick access', key: here ? 'Ctrl+D' : '', disabled: !!why, why, act: () => pinFolder(server, path) };
}

// Pins `path` of `server`, last; Undo gives the pin's own `name` and its place `at` back. Said once
// the backend's list holds it ("Pinned tv to Quick access"); a folder pinned already says so.
function pinFolder(server, path, { name = '', at = null } = {}) {
  const there = pinIndex(server, path);
  if (there >= 0) {
    opsSay(`${pinName(pinsOf(server)[there])} is already in Quick access`, true);
    return;
  }
  const msg = { type: 'pinsAdd', server, path };
  if (name) msg.name = name;
  if (at !== null) msg.at = at;
  quick.want = { done: () => pinIndex(server, path) >= 0, text: `Pinned ${name || pinName({ path })} to Quick access`, act: null };
  send(msg);
}

// Ctrl+D and the footer's "Pin this folder": the open folder.
function pinHere() {
  const why = pinHereWhy();
  if (why) {
    opsSay(why, true);
    return;
  }
  pinFolder(state.browse.server, state.browse.path);
}

// Unpins without asking: "Unpinned tv · Undo" in the footer for a while, Undo pinning it back
// with its name and place.
function unpinFolder(server, path) {
  const i = pinIndex(server, path);
  if (i < 0) return;
  const p = pinsOf(server)[i];
  quick.gone.delete(goneKey(server, p.path));
  quick.want = { done: () => pinIndex(server, p.path) < 0, text: `Unpinned ${pinName(p)}`,
    act: { label: 'Undo', run: () => pinFolder(server, p.path, { name: p.name || '', at: i }) } };
  send({ type: 'pinsRemove', server, path: p.path });
}

// Unpin beside a pin's "Not found on Main: …": that pin, and the message goes.
function unpinGone() {
  const a = state.addr;
  const u = a.unpin;
  if (!u) return;
  a.error = '';
  a.unpin = null;
  unpinFolder(u.server, u.path);
  renderBrowseBar();
  renderSuggest();
}

// Unpin all… (the list's footer with a server picked, a server's heading under All servers, a
// pin's menu): every pin of `server`, after a question naming how many, the focus on its Cancel.
// One pinsClear, which the backend makes one change to the file. Only the pins go, so no Undo.
function askUnpinAll(server) {
  const n = pinsOf(server).length;
  if (!n) return;
  showModal({
    title: `Unpin all from Quick access on ${server}?`,
    html: unpinAllText(server, n),
    ok: 'Unpin all',
    danger: true,
    onOk: () => {
      quick.asking = null;
      unpinAll(server);
    },
    onCancel: () => { quick.asking = null; },
  });
  quick.asking = { server, modal };
}

function unpinAllText(server, n) {
  return `<p>${esc(n === 1 ? `The pin of 1 folder goes from Quick access. The folder on ${server} stays as it is.`
    : `The pins of all ${fmtNum(n)} folders go from Quick access. The folders on ${server} stay as they are.`)}</p>`;
}

// The question still open while that server's pins changed (a rename, move or delete elsewhere
// carried them): its count follows; with none left, it goes, as it would have nothing to do.
function followUnpinAll() {
  const a = quick.asking;
  if (!a) return;
  if (modal !== a.modal) { // closed, or another dialog took its place
    quick.asking = null;
    return;
  }
  const n = pinsOf(a.server).length;
  if (n) {
    $('#modal-body').innerHTML = unpinAllText(a.server, n);
    return;
  }
  quick.asking = null;
  // The list keeps the keys (the entry or link that asked goes when it's drawn again).
  if (quick.open && modalReturn && $('#pins').contains(modalReturn)) modalReturn = $('#pins-list');
  dropModal();
}

// "Unpinned 7 folders from Quick access on Main" once the backend's list has none there.
function unpinAll(server) {
  const list = pinsOf(server);
  if (!list.length) return;
  for (const p of list) quick.gone.delete(goneKey(server, p.path));
  quick.want = { done: () => !pinsOf(server).length, text: `Unpinned ${counted(list.length, 'folder')} from Quick access on ${server}`, act: null };
  send({ type: 'pinsClear', server });
}

// A pin one place up (-1) or down (+1) in its server's list (Alt+↑/↓, Move up/down), or to `to`
// (a drop); its row stays highlighted.
function movePin(r, to) {
  if (to < 0 || to >= pinsOf(r.server).length || to === r.i) return;
  quick.follow = goneKey(r.server, r.path);
  send({ type: 'pinsMove', server: r.server, path: r.path, to });
}

// Opens a pin as a typed address opens (PINS.md 3.3): its folder exactly as saved, the folder on
// screen staying until the answer (onBrowseResult); a failure leaves the window where it was.
// Under All servers it stays there; else the server picker follows once it opened.
function openPin(server, path) {
  if (!state.remotes.some((r) => r.name === server)) {
    opsSay(`${server} isn’t one of your servers any more.`, true);
    return;
  }
  if (settings.open) closeSettings();
  // From the list: the keyboard goes on in the folder, as after any folder opened.
  if (quick.open) {
    closePins();
    $('#results').focus({ preventScroll: true });
  }
  const b = state.browse;
  if (b.under) closeBelow();
  const a = state.addr;
  Object.assign(a, { error: '', unpin: null, shown: [], sel: -1 });
  b.id += 1;
  b.typed = { server, pin: path };
  b.loading = true;
  renderBrowseBar();
  renderSuggest();
  send({ type: 'browse', id: b.id, remote: server, path, pin: true, ...freshly() });
}

// Alt+1 to Alt+9: the nth pin as the list shows it.
function openNthPin(n) {
  const rows = pinRows();
  if (n > rows.length) {
    const where = state.remote === ALL ? '' : ` on ${state.remote}`;
    opsSay(`Quick access has ${rows.length ? counted(rows.length, 'pin') : 'no pins'}${where}.`, true);
    return;
  }
  openPin(rows[n - 1].server, rows[n - 1].path);
}

// Alt+1 to Alt+9's digit (the top row's, whatever the layout: its code; not the numpad's, which
// types Alt codes), else 0.
function pinDigit(ev) {
  const m = /^Digit([1-9])$/.exec(ev.code || '');
  if (m) return Number(m[1]);
  return !ev.code && /^[1-9]$/.test(ev.key) ? Number(ev.key) : 0;
}

// A pin's own menu (right-click or Shift+F10 in the list).
function pinMenu(r) {
  const last = pinsOf(r.server).length - 1;
  return [
    { label: 'Open', key: 'Enter', act: () => openPin(r.server, r.path) },
    { label: 'Rename…', key: 'F2', act: () => renamePin(r) },
    '-',
    { label: 'Move up', key: 'Alt+↑', disabled: r.i === 0, why: r.i === 0 ? `${r.name} is first in Quick access on ${r.server}` : '',
      act: () => movePin(r, r.i - 1) },
    { label: 'Move down', key: 'Alt+↓', disabled: r.i === last, why: r.i === last ? `${r.name} is last in Quick access on ${r.server}` : '',
      act: () => movePin(r, r.i + 1) },
    '-',
    { label: 'Copy path', act: () => copyText([r.path]) },
    '-',
    { label: 'Unpin from Quick access', key: 'Del', act: () => unpinFolder(r.server, r.path) },
    { label: `Unpin all on ${r.server}…`, act: () => askUnpinAll(r.server) },
  ];
}

// Why `name` can't be a pin's own name, or '' (pins::bad_name; empty is the folder's own name).
function pinBadName(name) {
  if ([...name].length > 255) return 'A pin’s name can be at most 255 characters.';
  for (const c of name) {
    const n = c.codePointAt(0);
    if (n < 0x20 || (n >= 0x7f && n <= 0x9f)) return 'A pin’s name can’t hold control characters.';
  }
  return '';
}

// Rename…: the pin's own name in the name box that Rename uses; empty (or the folder's own name)
// is the folder's name again, which then follows the folder's renames. Only the pin changes.
function renamePin(r) {
  const folder = pinName({ path: r.path });
  showModal({
    title: `Rename the pin ${r.name}`,
    ok: 'Rename',
    html: `<p>${esc(`Only the pin’s name changes: the folder on ${r.server} keeps its name.`)}</p>` +
      '<div class="fo-name"><label for="pin-name">Name</label>' +
      '<input id="pin-name" type="text" spellcheck="false" autocomplete="off" aria-describedby="pin-why">' +
      '<div id="pin-why" class="fo-why" role="alert"></div></div>',
    onOk: () => {
      const typed = $('#pin-name').value;
      const name = typed === folder ? '' : typed;
      if (name === r.own || pinBadName(name)) return;
      quick.want = null;
      send({ type: 'pinsRename', server: r.server, path: r.path, name });
    },
  });
  const input = $('#pin-name');
  input.value = r.name;
  input.placeholder = folder;
  input.focus();
  input.select();
}

$('#modal-body').addEventListener('input', (ev) => {
  if (ev.target.id !== 'pin-name') return;
  const why = pinBadName(ev.target.value);
  $('#pin-why').textContent = why;
  $('#modal-ok').disabled = !!why;
});
$('#modal-body').addEventListener('keydown', (ev) => {
  if (ev.target.id !== 'pin-name' || ev.key !== 'Enter') return;
  ev.preventDefault();
  if (!$('#modal-ok').disabled) $('#modal-ok').click();
});

// ---- save-to rules: making them (SAVETO.md 3.5, chunk 2a) -----------------------------------------
// "Always save tv to…" in a folder's menus (a folder row or folder hit, on its own server; the list's
// empty part for the open folder; a crumb), beside Pin to Quick access, opens the folder picker and
// makes the rule; a folder with a rule of its own offers "Change where tv saves…" and "Stop saving tv
// to E:\Series" instead. Never on files, server rows, a server's top or the login folder: the whole
// server is Save to's. Shown on read-only servers (a rule is local). Settings → Transfers lists
// every rule by server with Change… and ✕, and Add a rule types one. The backend owns the list: the
// page asks one change at a time and says it once the answer ("saveTo") shows it done, with Undo,
// in Browse's footer or under Settings' list; a refusal there too, or in the Add dialog beside the
// box it is about. Where downloads go by the rules shows in chunk 2b.

const SAVETO_NAME_MAX = 20;   // a folder's name in a menu entry, at most: cut in the middle beyond
const SAVETO_TARGET_MAX = 24; // a rule's folder on this PC in "Stop saving tv to …"

// `picking`: the folder picker asked for a rule ({ server, folder, to: the rule's now ('' none),
// where }); `want`: the change asked for ({ where: 'ops' Browse's footer, 'settings' the line under
// Settings' list, 'dialog' the Add dialog; outcome(): what to say once the answer shows it, { text,
// act }, else null }); `said`: Settings' line ({ text, bad, act }) and its timer; `adding`: the Add
// dialog open ({ modal, busy: its change sent and not answered yet }); `rows`: the rules Settings'
// list shows, by row ({ server, folder }).
const saveTo = { picking: null, want: null, said: null, saidTimer: 0, adding: null, rows: [] };

// The save-to rules as the backend has them now: in every init ({ servers }), and after every
// change, follow or Remove ("saveTo").
function takeSaveTo(from) {
  const s = from && from.servers;
  state.saveTo = s && typeof s === 'object' && !Array.isArray(s) ? s : {};
  renderSaveToList();
  renderDest(); // where the selection goes, by these
}

const saveToRules = (server) => {
  const s = server && Object.hasOwn(state.saveTo, server) ? state.saveTo[server] : null;
  return s && Array.isArray(s.rules) ? s.rules : [];
};

// The login folder `server`'s rules match by: the backend's (saveTo's `home`), else the account's.
function saveToHome(server) {
  const s = Object.hasOwn(state.saveTo, server) ? state.saveTo[server] : null;
  if (s && s.home) return s.home;
  const a = ops.accounts.get(server);
  return (a && a.home) || '';
}

// `server`'s rule for `folder`, or null: the same spelling first, else the same folder as
// server_files::canonical makes it (saveto::find).
function saveToRuleOf(server, folder) {
  const list = saveToRules(server);
  const same = list.find((r) => r.folder === folder);
  if (same || !list.length) return same || null;
  const home = saveToHome(server);
  const at = serverCanonical(folder, home);
  return list.find((r) => serverCanonical(r.folder, home) === at) || null;
}

// Whether `path` of `server` is the whole server, which no rule can be (saveto::bad_folder): its top
// ('' or '~'), '/' or the login folder however spelled.
function saveToWhole(server, path) {
  if (!path || path === '~') return true;
  const home = saveToHome(server);
  const at = serverCanonical(path, home);
  return !at || at === '/' || at === serverCanonical('', home);
}

// A folder's last name, as the words name it ("tv" of "downloads/tv/").
const saveToName = (folder) => pinName({ path: folder });

// `text` cut in the middle to `max` characters ("Lioness.S0…H-WEB-GRP"), whole when it fits.
function cutMiddle(text, max) {
  const chars = [...text];
  if (chars.length <= max) return text;
  const head = Math.ceil((max - 1) / 2);
  return `${chars.slice(0, head).join('')}…${chars.slice(chars.length - (max - 1 - head)).join('')}`;
}

// A folder's menu entries for its rule (`folder` of `server`): "Always save tv to…", or "Change where
// tv saves…" and "Stop saving tv to E:\Series" when it has one; none for the whole server.
function saveToEntries(server, folder) {
  if (!server || saveToWhole(server, folder)) return [];
  const name = cutMiddle(saveToName(folder), SAVETO_NAME_MAX); // shown as esc() writes it: bidi controls as marks
  const rule = saveToRuleOf(server, folder);
  if (!rule) return [{ label: `Always save ${name} to…`, act: () => pickSaveTo(server, folder) }];
  return [
    { label: `Change where ${name} saves…`, act: () => pickSaveTo(server, rule.folder, rule.to) },
    { label: `Stop saving ${name} to ${cutMiddle(rule.to, SAVETO_TARGET_MAX)}`, act: () => stopSaveTo(server, rule.folder) },
  ];
}

// The folder picker for the rule of `folder` on `server`, titled by it, starting at the rule's folder
// (`to`, a change) or else at where its downloads go now: by the rule over it, else Save to
// (saveToStart). OK makes or changes the rule ("folderPicked"); Cancel does nothing. `where`: whose
// line says the outcome.
function pickSaveTo(server, folder, to = '', where = 'ops') {
  saveTo.picking = { server, folder, to, where };
  send({ type: 'pickFolder', current: to || saveToStart(server, folder), purpose: 'saveToRule', folder });
}

// The picker's folder: the rule made, or (it had one) its folder changed; the same one changes nothing.
function pickedSaveTo(path) {
  const p = saveTo.picking;
  saveTo.picking = null;
  if (!p || !path || path === p.to) return;
  const { server, folder, to, where } = p;
  const name = saveToName(folder);
  if (!to) {
    askSaveTo({ type: 'saveToAdd', server, folder, to: path }, where, () => {
      const r = saveToRuleOf(server, folder);
      return r && { text: `Downloads from ${name} now go to ${r.to}`, act: { label: 'Undo', run: () => unmakeSaveTo(server, r.folder, where) } };
    });
    return;
  }
  askSaveTo({ type: 'saveToChange', server, folder, to: path }, where, () => {
    const r = saveToRuleOf(server, folder);
    return r && r.to !== to && { text: `Downloads from ${name} now go to ${r.to}`, act: { label: 'Undo', run: () => {
      askSaveTo({ type: 'saveToChange', server, folder: r.folder, to }, where, () => {
        const back = saveToRuleOf(server, r.folder);
        return back && back.to === to && { text: `Downloads from ${name} now go to ${to}`, act: null };
      });
    } } };
  });
}

// One change sent; said once the backend's answer shows it (`outcome`, onSaveTo).
function askSaveTo(msg, where, outcome) {
  saveTo.want = { where, outcome };
  send(msg);
}

// Stop saving…: the rule goes without a question, "Downloads from tv go to Save to again · Undo";
// Undo makes it again as it was.
function stopSaveTo(server, folder, where = 'ops') {
  const r = saveToRuleOf(server, folder);
  if (!r) return;
  const name = saveToName(r.folder);
  askSaveTo({ type: 'saveToRemove', server, folder: r.folder }, where, () => !saveToRuleOf(server, r.folder) && {
    text: `Downloads from ${name} go to Save to again`,
    act: { label: 'Undo', run: () => askSaveTo({ type: 'saveToAdd', server, folder: r.folder, to: r.to }, where, () =>
      !!saveToRuleOf(server, r.folder) && { text: `Downloads from ${name} now go to ${r.to}`, act: null }) },
  });
}

// A rule just made, taken back (its Undo).
function unmakeSaveTo(server, folder, where) {
  const name = saveToName(folder);
  askSaveTo({ type: 'saveToRemove', server, folder }, where, () => !saveToRuleOf(server, folder) &&
    { text: `Downloads from ${name} go to Save to again`, act: null });
}

// The backend's answer to a change (or its own word after a follow, a Remove, a login folder
// learned): the list, and the change asked for said once it shows it, a refusal said where it was
// asked (the Add dialog's beside its box; else Browse's footer, or Settings' line while it is open).
function onSaveTo(msg) {
  // Settings' list is drawn again: the keys go on from the same row's button, else the Undo.
  const panel = $('#saveto-panel');
  const had = panel.contains(document.activeElement) ? document.activeElement : null;
  const was = saveToRowOf(had);
  const act = had && had.dataset.act;
  takeSaveTo(msg);
  const w = saveTo.want;
  const a = saveTo.adding;
  const inDialog = !!w && w.where === 'dialog' && !!a && a.busy && modal === a.modal;
  // The Add dialog closed meanwhile: its outcome under Settings' list.
  const where = !w ? (settings.open ? 'settings' : 'ops') : w.where === 'dialog' ? 'settings' : w.where;
  if (msg.error) {
    saveTo.want = null;
    if (a) a.busy = false;
    if (inDialog) {
      $('#modal-ok').disabled = false;
      showSaveToWhy(['server', 'folder', 'to'].includes(msg.field) ? msg.field : '', msg.error, true);
    } else {
      saveToSay(where, msg.error, true);
    }
  } else if (w) {
    // Not shown yet (a follow's list came first): it waits for the next.
    const said = w.outcome();
    if (said) {
      saveTo.want = null;
      if (a) a.busy = false;
      if (inDialog) {
        saveTo.adding = null;
        dropModal();
      }
      saveToSay(where, said.text, false, said.act);
    }
  }
  if (had && !had.isConnected) {
    const k = was ? saveTo.rows.findIndex((r) => r.server === was.server && r.folder === was.folder) : -1;
    const again = k >= 0 ? $(`#saveto-list .saveto-rule[data-k="${k}"] [data-act="${act}"]`) : null;
    (again || $('#saveto-said [data-act="undo"]') || $('#saveto-add')).focus({ preventScroll: true });
  }
}

// A change's outcome or a refusal: in Browse's footer (`where` 'ops', as Quick access's), else in
// the line under Settings' list for as long, its Undo once.
function saveToSay(where, text, bad = false, act = null) {
  if (where === 'ops') {
    opsSay(text, bad, '', act);
    return;
  }
  clearTimeout(saveTo.saidTimer);
  saveTo.said = { text, bad, act };
  renderSaveToSaid();
  saveTo.saidTimer = setTimeout(() => {
    saveTo.said = null;
    renderSaveToSaid();
  }, bad ? OPS_ERROR_MS : OPS_RESULT_MS);
}

// The line drawn again (its Undo gone once used or with the line): the keys that were on its Undo
// go on from Add a rule, else the list's first button, else the panel (focusable, not in the Tab
// order), never the page's body.
function renderSaveToSaid() {
  const el = $('#saveto-said');
  const s = saveTo.said;
  const held = el.contains(document.activeElement);
  el.classList.toggle('bad', !!s && s.bad);
  el.innerHTML = !s ? '' : `<span class="saveto-said-text">${esc(s.text)}</span>` +
    (s.act ? `<span class="ops-sep" aria-hidden="true">·</span><button type="button" class="link" data-act="undo">${esc(s.act.label)}</button>` : '');
  if (!held || el.contains(document.activeElement)) return;
  const add = $('#saveto-add');
  (!add.disabled ? add : $('#saveto-list button') || $('#saveto-panel')).focus({ preventScroll: true }); // the panel: tabindex -1
}

$('#saveto-said').addEventListener('click', (ev) => {
  const s = saveTo.said;
  if (!ev.target.closest('[data-act="undo"]') || !s || !s.act) return;
  const run = s.act.run;
  saveTo.said = { ...s, act: null };
  renderSaveToSaid();
  $('#saveto-add').focus({ preventScroll: true });
  run();
});

// Settings → Transfers' list: the servers with rules in grab.conf's order (the window's list of
// servers), each one's rules by folder, "downloads/tv → E:\Series" with Change… and ✕; the paths
// whole on hover. `saveTo.rows`: each row's { server, folder } by its data-k (names and paths go
// into the page as esc() shows them, never read back from it).
function renderSaveToList() {
  const list = $('#saveto-list');
  $('#saveto-add').disabled = !state.remotes.length;
  const groups = state.remotes.map((r) => r.name).filter((n) => saveToRules(n).length);
  saveTo.rows = [];
  if (!groups.length) {
    list.innerHTML = '<div class="saveto-none muted">No rules yet. Right-click a folder in Browse and choose Always save … to…, ' +
      'or add one here.</div>';
    return;
  }
  list.innerHTML = groups.map((server, g) => {
    const rules = saveToRules(server).slice().sort((x, y) => naturalCompare(x.folder, y.folder));
    return `<div class="saveto-group" role="group" aria-labelledby="saveto-g${g}">` +
      `<div class="saveto-server" id="saveto-g${g}">${esc(server)}</div>` +
      rules.map((r) => saveToRow(server, r, saveTo.rows.push({ server, folder: r.folder }) - 1)).join('') + '</div>';
  }).join('');
}

function saveToRow(server, r, k) {
  const name = saveToName(r.folder);
  return `<div class="saveto-rule" data-k="${k}">` +
    `<span class="saveto-folder" id="saveto-r${k}" title="${esc(r.folder)}">${esc(r.folder)}</span>` +
    '<span class="saveto-arrow" aria-hidden="true">→</span>' +
    `<span class="saveto-to" title="${esc(r.to)}">${esc(r.to)}</span>` +
    `<button type="button" data-act="change" aria-describedby="saveto-r${k}" title="Choose another folder for ${esc(name)}">Change…</button>` +
    `<button type="button" class="subtle icon-btn" data-act="remove" title="Stop saving ${esc(name)} to ${esc(r.to)}" ` +
    `aria-label="Stop saving ${esc(name)} on ${esc(server)} to ${esc(r.to)}">✕</button></div>`;
}

// The rule a row of the list shows ({ server, folder }), or null.
const saveToRowOf = (el) => {
  const row = el && el.closest('.saveto-rule');
  return (row && saveTo.rows[Number(row.dataset.k)]) || null;
};

$('#saveto-list').addEventListener('click', (ev) => {
  const btn = ev.target.closest('button[data-act]');
  const at = saveToRowOf(btn);
  const r = at && saveToRuleOf(at.server, at.folder);
  if (!r) return;
  if (btn.dataset.act === 'change') pickSaveTo(at.server, r.folder, r.to, 'settings');
  else stopSaveTo(at.server, r.folder, 'settings');
});
$('#saveto-add').addEventListener('click', () => addSaveTo());

// Add a rule: the server (those Browse shows: read-only ones too, none used only as a jump host),
// the folder on it as Browse's address bar takes it, and the folder on this PC typed or chosen. The
// backend checks it and answers with the list, or a refusal said beside the box it is about.
function addSaveTo() {
  const names = state.remotes.map((r) => r.name);
  if (!names.length) return;
  const b = state.browse;
  const first = names.includes(b.server) ? b.server : names.includes(state.remote) ? state.remote : names[0];
  // Each server by its place in `names` (a name goes into the page as esc() shows it).
  showModal({
    title: 'Add a save-to rule',
    ok: 'Add',
    stay: true,
    html: '<div class="sr-form">' +
      `<label for="sr-server">Server</label><select id="sr-server" aria-describedby="sr-server-why">${
        names.map((n, i) => `<option value="${i}">${esc(n)}</option>`).join('')}</select>` +
      '<div id="sr-server-why" class="fo-why" role="alert"></div>' +
      '<label for="sr-folder">Folder on the server</label>' +
      '<input id="sr-folder" type="text" spellcheck="false" autocomplete="off" placeholder="downloads/tv" aria-describedby="sr-folder-why">' +
      '<div id="sr-folder-why" class="fo-why" role="alert"></div>' +
      '<label for="sr-to">Save to on this PC</label>' +
      '<div class="sr-to"><input id="sr-to" type="text" spellcheck="false" autocomplete="off" placeholder="E:\\Series" ' +
      'aria-describedby="sr-to-why"><button id="sr-choose" type="button">Choose…</button></div>' +
      '<div id="sr-to-why" class="fo-why" role="alert"></div>' +
      '<div id="sr-why" class="fo-why sr-why" role="alert"></div>' +
      '<p class="hint">The folder as Browse’s address bar shows it, without the server’s name: downloads/tv below the ' +
      'login folder, or /srv/media/tv from the server’s top.</p></div>',
    onOk: () => submitSaveTo(),
    onCancel: () => { saveTo.adding = null; },
  });
  saveTo.adding = { modal, busy: false, names };
  $('#sr-server').value = String(names.indexOf(first));
  $('#sr-folder').focus();
}

// The server the Add dialog's list has picked.
const addingServer = () => saveTo.adding.names[Number($('#sr-server').value)];

// A refusal beside the box it is about (`field` 'server', 'folder' or 'to'; '' under them all), or
// none ('' why); `focus`: that box takes the keys.
function showSaveToWhy(field, why, focus = false) {
  const el = $(field ? `#sr-${field}-why` : '#sr-why');
  if (!el) return;
  el.textContent = bidiVisible(why);
  const box = field ? $(`#sr-${field}`) : null;
  if (box && why) box.setAttribute('aria-invalid', 'true');
  else if (box) box.removeAttribute('aria-invalid');
  if (box && why && focus) box.focus();
}

function submitSaveTo() {
  const a = saveTo.adding;
  if (!a || a.busy) return; // its answer is on its way
  for (const f of ['server', 'folder', 'to', '']) showSaveToWhy(f, '');
  const server = addingServer();
  let folder = $('#sr-folder').value;
  const to = $('#sr-to').value;
  // Copied from the address bar under All servers ("Main:downloads/tv"): read as parseAddress does,
  // the server's name taken off when it is the one chosen, else said ("Star Wars: x" stays a folder).
  const t = folder.trim();
  const colon = t.indexOf(':');
  const named = colon > 0 ? findRemote(t.slice(0, colon)) : '';
  if (named && named !== server) {
    showSaveToWhy('folder', `The folder starts with ${named}:, another of your servers: choose ${named} above, or type the folder without it.`, true);
    return;
  }
  if (named) folder = t.slice(colon + 1);
  if (!folder.trim()) {
    showSaveToWhy('folder', 'Type a folder on the server, such as downloads/tv.', true);
    return;
  }
  if (!to.trim()) {
    showSaveToWhy('to', 'Type or choose a folder on this PC, such as E:\\Series.', true);
    return;
  }
  a.busy = true;
  $('#modal-ok').disabled = true;
  // The rule made is the one whose folder the server didn't have (the backend reads the folder as
  // the address bar does, so not by its text; and the same write may drop another rule, one that
  // turned out to be the login folder or one `grab server` changed meanwhile).
  const had = new Set(saveToRules(server).map((r) => r.folder));
  askSaveTo({ type: 'saveToAdd', server, folder, to, typed: true }, 'dialog', () => {
    const r = saveToRules(server).find((x) => !had.has(x.folder));
    return r && { text: `Downloads from ${saveToName(r.folder)} now go to ${r.to}`,
      act: { label: 'Undo', run: () => unmakeSaveTo(server, r.folder, 'settings') } };
  });
}

$('#modal-body').addEventListener('click', (ev) => {
  if (!ev.target.closest('#sr-choose') || !saveTo.adding) return;
  const server = addingServer();
  send({ type: 'pickFolder', current: $('#sr-to').value.trim() || state.destinations[server] || state.defaultDest,
    purpose: 'saveToTarget', folder: $('#sr-folder').value });
});
$('#modal-body').addEventListener('input', (ev) => {
  const m = /^sr-(folder|to)$/.exec(ev.target.id);
  if (m) showSaveToWhy(m[1], '');
});
$('#modal-body').addEventListener('change', (ev) => {
  if (ev.target.id === 'sr-server') showSaveToWhy('server', '');
});
$('#modal-body').addEventListener('keydown', (ev) => {
  if ((ev.target.id !== 'sr-folder' && ev.target.id !== 'sr-to') || ev.key !== 'Enter') return;
  ev.preventDefault();
  if (!$('#modal-ok').disabled) $('#modal-ok').click();
});

// Add's Choose…: the folder picked into its box.
function pickedSaveToTarget(path) {
  if (!saveTo.adding || !path || !$('#sr-to')) return;
  $('#sr-to').value = path;
  showSaveToWhy('to', '');
  $('#sr-to').focus();
}

// ---- where a download goes: the rules' twin and the Save to field (SAVETO.md 3.6, 3.7, chunk 2b) ----
// The Save to field shows where the selection goes; with nothing to download, where a file of the
// open folder would go (Save to at a top and in search results). Under a save-to rule it holds the
// rule's folder with the server's folders below it, under the server's own names (only the backend
// makes Windows' names: the Downloads row shows the real one), and a "Rule" tag that shows the rule
// in Settings; picks going to several folders leave it empty, "2 folders (by rule)", its title
// saying each and why. Typing or Choose… there makes "This time ×": the next Download goes there,
// once, whatever the rules, and neither a rule nor Save to changes; ×, Esc, or another folder or
// search takes it back. Outside every rule the field is this server's Save to, as before rules:
// Choose… and typing change it. Save to itself lives in state.destinations, never in the field's
// text. The page matches as saveto::covering does (tests/saveto-cases.json is the case table of
// both), by the login folder the backend sends with the rules; the backend decides at Download.

// `once`: "This time" ({ folder: as typed or picked, at: destPlace() it is for }), else null;
// `choosing`: the place Choose… asked the picker for "This time" from ('' none); `shown`: what the
// field shows now (destView()).
const destField = { once: null, choosing: '', shown: null };
const FOLDERS_SHOWN = 10; // folders the several-folders title names, at most

// Whether canonical `path` is below canonical `folder` by whole names (browse::is_below).
function serverBelow(path, folder) {
  if (!folder) return !!path && !path.startsWith('/');
  if (folder === '/') return path.length > 1 && path.startsWith('/');
  return path.length > folder.length + 1 && path.startsWith(folder) && path[folder.length] === '/';
}

// `server`'s rules ready to match: their folders as canonical spells them by the login folder they
// match by, worked out once per list and login folder (a Ctrl+A over 10 000 hits stays instant);
// null for a server without rules.
const saveToReady = new Map();
function saveToPrepared(server) {
  const rules = saveToRules(server);
  if (!rules.length) return null;
  const home = saveToHome(server);
  let p = saveToReady.get(server);
  if (!p || p.rules !== rules || p.home !== home) {
    p = { rules, home, login: serverCanonical('', home), folders: rules.map((r) => serverCanonical(r.folder, home)) };
    saveToReady.set(server, p);
  }
  return p;
}

// `server`'s rule covering `path` (grab's form), as saveto::covering finds it: the deepest whose
// folder is the path or holds it by whole names, the first made of two that are one folder, never
// one that is the whole server. { index, rule, below: the path below the rule's folder ('' the
// folder itself) }, else null.
function saveToCovering(server, path) {
  const p = saveToPrepared(server);
  if (!p) return null;
  const at = serverCanonical(path, p.home);
  let best = null;
  let depth = 0; // the best's canonical folder's length
  for (let i = 0; i < p.folders.length; ++i) {
    const f = p.folders[i];
    if (!f || f === '/' || f === p.login) continue; // the whole server, never a rule's
    if (best && f.length <= depth) continue; // the first of two that are one folder decides
    if (at === f) best = { index: i, rule: p.rules[i], below: '' };
    else if (serverBelow(at, f)) best = { index: i, rule: p.rules[i], below: at.slice(f.length + 1) };
    else continue;
    depth = f.length;
  }
  return best;
}

// `folder` on this PC with the server's folders `rel` ("a/b", '' none) below it.
function localBelow(folder, rel) {
  if (!rel) return folder;
  return `${folder}${/[\\/]$/.test(folder) ? '' : '\\'}${rel.split('/').join('\\')}`;
}

// The folder a pick goes to by `rule` (decision 1, saveto::folder_of): the rule's folder with the
// server's folders between the rule's and the pick; a pick right in the rule's folder, or the rule's
// own folder (its files go into the rule's folder), the rule's folder itself.
function ruleFolder(rule, below) {
  const slash = below.lastIndexOf('/');
  return slash < 0 ? rule.to : localBelow(rule.to, below.slice(0, slash));
}

// Save to: the server picker's choice's (a server's, or All servers' '*'); one emptied by typing stays
// empty (a Download then asks for a folder, as before rules).
const saveToNow = () => state.destinations[state.remote] ?? (state.defaultDest || '');

// A pick's save-to rule and the folder it goes to by it ({ server, rule, folder, key: placeKey of
// it }), else null (Save to); kept with the hit while its server's rules and its path stay.
const pickRuled = new WeakMap();
function ruleOfPick(h) {
  const server = h.remote;
  const p = server ? saveToPrepared(server) : null;
  if (!p) return null;
  let c = pickRuled.get(h);
  if (!c || c.p !== p || c.path !== h.path) {
    const cov = saveToCovering(server, h.path);
    const folder = cov ? ruleFolder(cov.rule, cov.below) : '';
    c = { p, path: h.path, at: cov ? { server, rule: cov.rule, folder, key: placeKey(folder) } : null };
    pickRuled.set(h, c);
  }
  return c.at;
}

// Where Browse is, for "This time": the server picked, the folder open, the search shown.
function destPlace() {
  const b = state.browse;
  return JSON.stringify([state.remote, b.server, b.top ? null : b.path, b.under ? state.searchId : 0]);
}

// Where the picks go (`hits`; none: a file of the open folder): { kind: 'save' (Save to, no rule),
// 'rule' (one folder, by a rule) or 'several' (folders, by rules and Save to), value: the field's
// text, rules: the rules the "Rule" tag stands for ({ server, rule }; none: no tag), places: [{ folder,
// rules: [{ server, rule }], saveTo }] }; 'once' over any of them while "This time" is set
// (`behind`: what it stands in front of).
function destView(hits) {
  const saveTo = saveToNow();
  const places = new Map(); // placeKey -> { folder, rules: Map, saveTo }
  const place = (key, folder) => {
    let e = places.get(key);
    if (!e) places.set(key, (e = { folder, rules: new Map(), saveTo: false }));
    return e;
  };
  let saved = false; // a pick goes to Save to
  if (hits.length && !Object.keys(state.saveTo).length) {
    saved = true; // no rules at all: Save to, without a look at each pick
  } else if (hits.length) {
    for (const h of hits) {
      const at = ruleOfPick(h);
      if (at) place(at.key, at.folder).rules.set(`${at.server}\n${at.rule.folder}`, at);
      else saved = true;
    }
  } else {
    // A file of the open folder: by the rule over the folder, else Save to.
    const b = state.browse;
    // Not the made-up top of several search roots, nor search results; a server's one root opened
    // as its top is a real folder.
    const cov = b.server && !b.under && !(b.top && b.severalRoots) ? saveToCovering(b.server, b.path) : null;
    if (cov) {
      const folder = localBelow(cov.rule.to, cov.below);
      place(placeKey(folder), folder).rules.set(`${b.server}\n${cov.rule.folder}`, { server: b.server, rule: cov.rule });
    } else {
      saved = true;
    }
  }
  if (saved && places.size) place(placeKey(saveTo), saveTo).saveTo = true;
  const list = [...places.values()].map((e) => ({ folder: e.folder, rules: [...e.rules.values()], saveTo: e.saveTo }));
  const ruled = new Map(list.flatMap((e) => e.rules.map((r) => [`${r.server}\n${r.rule.folder}`, r])));
  let view;
  if (!list.length) {
    view = { kind: 'save', value: saveTo, rules: [], places: [] };
  } else {
    // The tag: one folder by rules (one, or several rules sending their picks there), or several
    // folders by one and the same rule; with Save to among them the title says why instead.
    const one = list.length === 1;
    view = { kind: one ? 'rule' : 'several', value: one ? list[0].folder : '',
      rules: !saved && (one || ruled.size === 1) ? [...ruled.values()] : [], places: list };
  }
  const once = destField.once;
  if (once && once.at !== destPlace()) destField.once = null; // another folder or search
  if (!destField.once) return view;
  return { kind: 'once', value: destField.once.folder, rules: [], places: [], behind: view };
}

// Why a place gets picks: "by the rule for downloads/tv" (with its server under All servers or when
// two servers' rules meet there), "Save to", or both.
function placeWhy(e) {
  const servers = new Set(e.rules.map((r) => r.server));
  const named = state.remote === ALL || servers.size > 1;
  const rules = e.rules.map((r) => `${r.rule.folder}${named ? ` on ${r.server}` : ''}`);
  const by = rules.length ? `by the rule${rules.length > 1 ? 's' : ''} for ${rules.length > 1
    ? `${rules.slice(0, -1).join(', ')} and ${rules[rules.length - 1]}` : rules[0]}` : '';
  return [by, e.saveTo ? 'Save to' : ''].filter(Boolean).join(', and ');
}

// The field as destView() says (`hits`: the picks, selectedHits()).
function renderDest(hits = selectedHits()) {
  const v = destView(hits);
  destField.shown = v;
  const input = $('#dest');
  // Save to being typed stays as typed (its spaces at the ends too) until the field is left, while
  // it is still this Save to (the keys can stay in the field while Browse goes to another server).
  const typing = document.activeElement === input && v.kind === 'save' && input.value.trim() === v.value;
  if (!typing && input.value !== v.value) input.value = v.value;
  input.placeholder = v.kind === 'several' ? `${v.places.length} folders (by rule)` : '';
  let title = '';
  if (v.kind === 'once') title = 'This time only: the rule and Save to stay as they are.';
  else if (v.kind !== 'save') {
    const lines = v.places.slice(0, FOLDERS_SHOWN).map((e) => `${e.folder}, ${placeWhy(e)}`);
    if (v.places.length > FOLDERS_SHOWN) lines.push(`…and ${v.places.length - FOLDERS_SHOWN} more folders`);
    title = bidiVisible(lines.join('\n'));
  }
  input.title = title;
  const tag = $('#dest-rule');
  const rules = v.rules;
  tag.hidden = !rules.length;
  const named = rules.map((r) => `${r.rule.folder} on ${r.server}`);
  tag.title = !rules.length ? ''
    : rules.length === 1 ? bidiVisible(`Save-to rule for ${named[0]}: ${rules[0].rule.to}. Click to see your rules.`)
      : bidiVisible(`Save-to rules for ${named.slice(0, -1).join(', ')} and ${named[named.length - 1]}. Click to see your rules.`);
  $('#dest-once').hidden = v.kind !== 'once';
  const back = v.kind !== 'once' ? '' : v.behind.kind === 'save' ? 'Back to Save to'
    : v.behind.kind === 'rule' ? 'Back to the rule’s folder' : 'Back to the rules’ folders';
  $('#dest-once-clear').title = back;
  $('#dest-once-clear').setAttribute('aria-label', `Clear This time: ${back.toLowerCase()}`);
  $('#choose-dest').title = v.kind === 'save' ? 'Choose the folder to save to' : 'Choose a folder for this download only';
  $('.field.dest').classList.toggle('tagged', v.kind === 'once' || !!rules.length);
}

// "This time" taken back: where the picks go shows again.
function clearThisTime(focus = true) {
  destField.once = null;
  renderDest();
  if (focus) $('#dest').focus();
}

// The "Rule" tag: Settings → Transfers with that rule outlined for a while and the keys on its
// Change…; the list outlined when it isn't there (taken back meanwhile).
function showSaveToRule(server, folder) {
  openSettings(false, 'transfers');
  const k = saveTo.rows.findIndex((r) => r.server === server && r.folder === folder);
  const row = k >= 0 ? $(`#saveto-list .saveto-rule[data-k="${k}"]`) : null;
  if (!row) {
    revealSetting('saveto-panel');
    return;
  }
  clearTimeout(settings.foundTimer);
  for (const x of document.querySelectorAll('#settings-view .found')) x.classList.remove('found');
  row.classList.add('found');
  settings.foundTimer = setTimeout(() => row.classList.remove('found'), FOUND_MS);
  row.querySelector('[data-act="change"]').focus({ preventScroll: true });
  row.scrollIntoView({ block: 'nearest' });
}

// Where `folder`'s downloads go now, the picker's start for its rule: a file of it by the rule over
// it (the outer rule's folder with the server's folders below it), else Save to.
function saveToStart(server, folder) {
  const cov = saveToCovering(server, folder);
  return cov ? localBelow(cov.rule.to, cov.below) : saveToNow() || state.defaultDest || '';
}

// The pins as the backend has them now: in every init, and after every change ("pins"); its
// refusal said in the footer, or the change asked for once done.
function takePins(pins) {
  quick.pins = pins && typeof pins === 'object' && !Array.isArray(pins) ? pins : {};
  followUnpinAll();
}

function onPins(msg) {
  takePins(msg.pins);
  const w = quick.want;
  if (msg.error) {
    quick.want = null;
    opsSay(msg.error, true);
  } else if (w && w.done()) {
    quick.want = null;
    opsSay(w.text, false, '', w.act);
  }
  if (quick.follow) {
    const i = pinRows().findIndex((r) => goneKey(r.server, r.path) === quick.follow);
    if (i >= 0 && quick.open) quick.sel = i;
    quick.follow = '';
  }
  renderQuick();
  // The address field's list, untouched (the pins it shows) and nothing highlighted.
  if (state.addr.editing && state.addr.sel < 0) updateSuggest();
}

// The button (filled while the open folder is pinned) and the list, when open.
function renderQuick() {
  const b = state.browse;
  const on = !!b.server && !b.under && !b.top && pinIndex(b.server, b.path) >= 0;
  const btn = $('#pins-btn');
  btn.classList.toggle('on', on);
  btn.setAttribute('aria-label', on ? 'Quick access (this folder is pinned)' : 'Quick access');
  if (quick.open && !quick.drag) renderPinsList();
}

function renderPinsList() {
  const groups = pinGroups();
  const rows = groups.flatMap((g) => g.pins);
  if (quick.sel >= rows.length) quick.sel = rows.length - 1;
  const option = (p) => {
    const k = rows.indexOf(p);
    const on = k === quick.sel;
    return `<div class="opt${on ? ' on' : ''}${p.gone ? ' gone' : ''}" role="option" id="pin-o${k}" data-i="${k}" aria-selected="${on}"` +
      ` aria-label="${esc(`${p.name}, ${p.path}${p.gone ? `, ${p.gone}` : ''}`)}"${k < 9 ? ` aria-keyshortcuts="Alt+${k + 1}"` : ''}` +
      ` title="${esc(`${p.server}:${p.path}`)}">${FOLDER_ICON}<span class="p-name">${esc(p.name)}</span>` +
      `<span class="p-path">${esc(p.path)}</span>${p.gone ? `<span class="p-note">${esc(p.gone)}</span>` : ''}` +
      `${k < 9 ? `<span class="p-key">Alt+${k + 1}</span>` : ''}` +
      `<button type="button" class="p-del" data-del="${k}" tabindex="-1" title="Unpin from Quick access" aria-hidden="true">×</button></div>`;
  };
  // Under All servers each server's heading has its own Unpin all… (the keys have it in a pin's
  // menu, so it is hidden from a screen reader as the × is).
  const whole = state.remote === ALL;
  const clear = (g, gi) => (whole ? `<button type="button" class="link p-clear" data-clear="${gi}" tabindex="-1" aria-hidden="true"` +
    ` title="${esc(`Unpin all on ${g.server}…`)}">Unpin all…</button>` : '');
  const list = $('#pins-list');
  // A dialog open from a heading's Unpin all…: its focus comes back to the list, as that link is
  // drawn again here.
  if (modalReturn && modalReturn !== list && list.contains(modalReturn)) modalReturn = list;
  list.innerHTML = !groups.length
    ? '<div class="p-empty">Nothing pinned yet. Right-click a folder and choose Pin to Quick access.</div>'
    : groups.map((g, gi) => `<div role="group" aria-labelledby="pins-g${gi}"><div class="p-headrow">` +
      `<div class="p-head" id="pins-g${gi}">${esc(`Quick access on ${g.server}`)}</div>${clear(g, gi)}</div>` +
      (g.pins.length ? g.pins.map(option).join('')
        : `<div class="p-empty">${esc(`Nothing pinned on ${g.server} yet. Right-click a folder and choose Pin to Quick access.`)}</div>`) +
      '</div>').join('');
  if (quick.sel >= 0) list.setAttribute('aria-activedescendant', `pin-o${quick.sel}`);
  else list.removeAttribute('aria-activedescendant');
  // The footer: the open folder, pinned or not (greyed with the reason where none is open); under
  // it Unpin all… for the server picked, there only while it has pins, and greyed under All
  // servers, whose headings have their own.
  const b = state.browse;
  const why = pinHereWhy();
  const pinned = !why && pinIndex(b.server, b.path) >= 0;
  const here = $('#pins-here');
  const all = $('#pins-all');
  const allWhy = whole ? 'Use Unpin all beside a server’s name.' : '';
  // An entry the keys are on that goes or greys: the keys back in the list first, so the list
  // keeps the focus (and stays open).
  const hereOff = !!why;
  const allOff = !rows.length || !!allWhy;
  const off = (el, gone) => gone && document.activeElement === el;
  if (off(here, hereOff) || off(all, allOff)) {
    shadeFoot(null);
    list.focus({ preventScroll: true });
  }
  // Nor is it shaded any more (the keys may have left it for a dialog it opened).
  if (hereOff) here.classList.remove('hot');
  if (allOff) all.classList.remove('hot');
  // The same for the dialog an entry opened (Unpin all…'s question), whose focus comes back to it.
  if ((modalReturn === here && hereOff) || (modalReturn === all && allOff)) modalReturn = list;
  all.hidden = !rows.length;
  all.disabled = !!allWhy;
  all.title = allWhy;
  if (allWhy) all.setAttribute('aria-description', allWhy);
  else all.removeAttribute('aria-description');
  all.innerHTML = `<span class="text">Unpin all…</span>${allWhy ? `<span class="note">${esc(allWhy)}</span>` : ''}`;
  here.disabled = !!why;
  here.title = why;
  if (why) here.setAttribute('aria-description', why);
  else here.removeAttribute('aria-description');
  here.innerHTML = `<span class="text">${pinned ? 'Unpin this folder' : 'Pin this folder'}</span>` +
    `${why ? `<span class="note">${esc(why)}</span>` : ''}${pinned ? '' : '<span class="key">Ctrl+D</span>'}`;
  const on = list.querySelector('.opt.on');
  if (on) on.scrollIntoView({ block: 'nearest' });
}

// Opens the list (the focus in it, so its keys work) or closes it. `at`: the row highlighted,
// 'first' or 'last' (by the keys); none by the mouse until the pointer is on a row.
function showPins(open, at = '') {
  quick.open = open;
  $('#pins').hidden = !open;
  $('#pins-btn').setAttribute('aria-expanded', String(open));
  if (!open) {
    endPinDrag(false);
    quick.sel = -1;
    shadeFoot(null);
    return;
  }
  const n = pinRows().length;
  quick.sel = !n ? -1 : at === 'first' ? 0 : at === 'last' ? n - 1 : -1;
  renderPinsList();
  $('#pins-list').focus({ preventScroll: true });
}

// The list closed; `focusButton`: the keyboard back on the button (Esc, Tab).
function closePins(focusButton = false) {
  if (!quick.open) return;
  showPins(false);
  if (focusButton) $('#pins-btn').focus();
}

function setPinSel(i) {
  quick.sel = i;
  renderPinsList();
}

// The footer's entries the keys reach after the last pin (↓) and back (↑): shown and not greyed,
// as a menu's keys skip a greyed entry.
const pinFoot = () => [$('#pins-here'), $('#pins-all')];
const footEntries = () => pinFoot().filter((el) => !el.hidden && !el.disabled);

// The footer entry shaded (null: none), by the pointer or the keys: one shaded entry in the whole
// list, as in the menus.
function shadeFoot(el) {
  for (const f of pinFoot()) f.classList.toggle('hot', f === el);
}

// The keys onto a footer entry: no row highlighted, the entry shaded and focused (Enter and Space
// press it).
function footTo(el) {
  quick.sel = -1;
  renderPinsList();
  shadeFoot(el);
  el.focus({ preventScroll: true });
}

// Dragging a pin within its server's pins: the pointer captured from the press, a drop line
// between the rows; a press that doesn't move is a click, which opens the pin. Pointer events
// only: the uploads' drops from Explorer (HTML5 drags, whose dragover the page takes) never meet it.
const PIN_SLOP = 4; // px a press moves before it drags

function pinDropAt(y) {
  const d = quick.drag;
  const list = $('#pins-list');
  // Near the list's top or bottom edge it scrolls.
  const lr = list.getBoundingClientRect();
  if (y < lr.top + 16) list.scrollTop -= 8;
  else if (y > lr.bottom - 16) list.scrollTop += 8;
  const rows = pinRows();
  const els = [...list.querySelectorAll('.opt[data-i]')].filter((el) => {
    const r = rows[Number(el.dataset.i)];
    return r && r.server === d.row.server;
  });
  if (!els.length) return;
  const count = pinsOf(d.row.server).length;
  // The gap before the row whose middle is below the pointer; after the last, the end.
  let gap = count;
  let mark = els[els.length - 1].getBoundingClientRect().bottom;
  for (const el of els) {
    const r = el.getBoundingClientRect();
    if (y < r.top + r.height / 2) {
      gap = rows[Number(el.dataset.i)].i;
      mark = r.top;
      break;
    }
  }
  d.to = gap > d.row.i ? gap - 1 : gap;
  const line = $('#pins-drop');
  line.hidden = d.to === d.row.i;
  line.style.top = `${mark - $('#pins').getBoundingClientRect().top}px`;
}

function endPinDrag(drop) {
  const d = quick.drag;
  if (!d) return;
  quick.drag = null;
  document.documentElement.classList.remove('pins-dragging');
  $('#pins-drop').hidden = true;
  if (!drop) {
    if (quick.open) renderPinsList();
    return;
  }
  if (!d.moved) openPin(d.row.server, d.row.path);
  else if (d.to !== null && d.to !== d.row.i) movePin(d.row, d.to);
  else renderPinsList();
}

{
  const btn = $('#pins-btn');
  const box = $('#pins');
  const list = $('#pins-list');
  const rowAt = (ev) => {
    const o = ev.target instanceof Element ? ev.target.closest('#pins-list .opt[data-i]') : null;
    return o ? Number(o.dataset.i) : -1;
  };
  btn.addEventListener('click', () => (quick.open ? closePins(true) : showPins(true)));
  // On the button: Enter, Space or ↓ open the list on its first row, ↑ on its last.
  btn.addEventListener('keydown', (ev) => {
    if (ev.altKey || ev.ctrlKey || ev.metaKey) return;
    const at = { Enter: 'first', ' ': 'first', ArrowDown: 'first', ArrowUp: 'last' }[ev.key];
    if (!at) return;
    ev.preventDefault();
    showPins(true, at);
  });
  box.addEventListener('mousedown', (ev) => ev.preventDefault()); // the list keeps the focus
  // A click outside closes it (not one in a pin's menu or a dialog the list opened).
  document.addEventListener('mousedown', (ev) => {
    if (quick.open && ev.target instanceof Element && !ev.target.closest('#pins, #pins-btn, #menu, #modal')) closePins();
  });
  // The keys (PINS.md 3.6): ↑/↓, Home/End, PageUp/PageDown move (↓ past the last pin to the
  // footer's entries); Enter opens; Esc (and Tab) close, the focus back on the button; Del unpins
  // (with Undo), F2 renames, Alt+↑/↓ move the pin; a letter goes to the next pin whose name starts
  // with it; Shift+F10 or the menu key open its menu.
  list.addEventListener('keydown', (ev) => {
    const rows = pinRows();
    const n = rows.length;
    const r = rows[quick.sel];
    const k = ev.key;
    const page = 10;
    let to = null;
    if (ev.altKey && !ev.ctrlKey && !ev.metaKey && !ev.shiftKey && (k === 'ArrowUp' || k === 'ArrowDown')) {
      if (r) movePin(r, r.i + (k === 'ArrowUp' ? -1 : 1));
    } else if (ev.altKey || ev.ctrlKey || ev.metaKey) {
      return; // Alt+1-9, Ctrl+D and the window's keys
    } else if (k === 'ArrowDown' && quick.sel >= n - 1 && footEntries().length) {
      footTo(footEntries()[0]); // past the last pin (or with none): Pin this folder, Unpin all…
    } else if (k === 'ArrowDown') {
      to = quick.sel < 0 ? 0 : quick.sel + 1;
    } else if (k === 'ArrowUp' && !n && footEntries().length) {
      footTo(footEntries().at(-1));
    } else if (k === 'ArrowUp') {
      to = quick.sel < 0 ? n - 1 : quick.sel - 1;
    } else if (k === 'PageDown' || k === 'PageUp') {
      to = Math.max(0, quick.sel) + (k === 'PageDown' ? page : -page);
    } else if (k === 'Home' || k === 'End') {
      to = k === 'Home' ? 0 : n - 1;
    } else if (k === 'Enter') {
      if (r) openPin(r.server, r.path);
    } else if (k === 'Escape' || k === 'Tab') {
      closePins(true);
    } else if (k === 'Delete') {
      if (r) unpinFolder(r.server, r.path);
    } else if (k === 'F2' && !ev.shiftKey) {
      if (r) renamePin(r);
    } else if ((k === 'F10' && ev.shiftKey) || k === 'ContextMenu') {
      const el = r && list.querySelector(`.opt[data-i="${quick.sel}"]`);
      if (el) {
        const box2 = el.getBoundingClientRect();
        showMenu(box2.left + 40, box2.bottom, pinMenu(r), true);
      }
    } else if ([...k].length === 1 && k !== ' ' && n) {
      // The next pin whose name starts with the letter, from the highlighted one on and around.
      const want = k.toLowerCase();
      for (let j = 1; j <= n; ++j) {
        const at = (Math.max(quick.sel, -1) + j + n) % n;
        if (rows[at].name.toLowerCase().startsWith(want)) {
          to = at;
          break;
        }
      }
    } else {
      return;
    }
    ev.preventDefault();
    ev.stopPropagation(); // not also the window's (Esc stops a search)
    if (to !== null && n) {
      shadeFoot(null); // the keys' row is the one shaded
      setPinSel(Math.max(0, Math.min(n - 1, to)));
    }
  });
  // On a footer entry (the keys brought it there): ↑/↓ move among them, ↑ from the first back to
  // the last pin; Home and Page Up back to the pins, End and Page Down to the last entry; Enter and
  // Space press it; Esc and Tab close the list.
  $('#pins .pins-foot').addEventListener('keydown', (ev) => {
    if (ev.altKey || ev.ctrlKey || ev.metaKey) return; // Alt+1-9, Ctrl+D and the window's keys
    const foot = footEntries();
    const at = foot.indexOf(ev.target);
    const n = pinRows().length;
    const k = ev.key;
    if (k === 'ArrowDown' || k === 'End' || k === 'PageDown') {
      const to = foot[k === 'ArrowDown' ? Math.min(at + 1, foot.length - 1) : foot.length - 1];
      if (to) footTo(to);
    } else if (k === 'ArrowUp' && at > 0) {
      footTo(foot[at - 1]);
    } else if (k === 'ArrowUp' || k === 'Home' || k === 'PageUp') {
      if (n) {
        shadeFoot(null);
        list.focus({ preventScroll: true });
        setPinSel(k === 'Home' ? 0 : k === 'PageUp' ? Math.max(0, n - 10) : n - 1);
      } else if (foot.length) {
        footTo(foot[0]);
      }
    } else if (k === 'Escape' || k === 'Tab') {
      closePins(true);
    } else if (k === 'Enter' || k === ' ') {
      ev.stopPropagation(); // the button's own press, not also the window's keys
      return;
    } else {
      return;
    }
    ev.preventDefault();
    ev.stopPropagation(); // not also the window's (Esc stops a search)
  });
  // A footer entry is shaded while the pointer is on it, until the keys move the highlight: one
  // entry shaded, as in the menus. The keys go on from the one under the pointer; over a greyed
  // one or off them, from the list with nothing highlighted.
  for (const el of pinFoot()) {
    el.addEventListener('pointerenter', () => {
      // A row the keys highlighted loses it first (the pointer may come from below, never
      // crossing the list).
      if (quick.sel >= 0) setPinSel(-1);
      shadeFoot(el.disabled ? null : el);
      if (!$('#pins .pins-foot').contains(document.activeElement)) return;
      (el.disabled ? list : el).focus({ preventScroll: true });
    });
    el.addEventListener('pointerleave', () => {
      el.classList.remove('hot');
      if (document.activeElement === el) list.focus({ preventScroll: true });
    });
  }
  // The focus gone elsewhere by the keyboard (Ctrl+F, say), or the window left: the list closes.
  // Not for a pin's menu or a dialog it opened, nor the button.
  box.addEventListener('focusout', (ev) => {
    const to = ev.relatedTarget;
    if (quick.open && !(to instanceof Element && to.closest('#pins, #pins-btn, #menu, #modal'))) closePins();
  });
  window.addEventListener('blur', () => closePins());
  // The highlighted row follows the pointer (none outside the rows), so one row is shaded at most.
  list.addEventListener('pointermove', (ev) => {
    const d = quick.drag;
    if (d && ev.pointerId === d.pointerId) {
      if (!d.moved) {
        if (Math.abs(ev.clientY - d.y0) < PIN_SLOP) return;
        d.moved = true;
        document.documentElement.classList.add('pins-dragging');
      }
      pinDropAt(ev.clientY);
      return;
    }
    // The pointer in the list: no footer entry shaded, the keys going on from the list.
    if ($('#pins .pins-foot').contains(document.activeElement)) list.focus({ preventScroll: true });
    shadeFoot(null);
    const i = rowAt(ev);
    if (i !== quick.sel) setPinSel(i);
  });
  list.addEventListener('pointerleave', () => {
    if (!quick.drag && quick.sel >= 0) setPinSel(-1);
  });
  list.addEventListener('pointerdown', (ev) => {
    const i = rowAt(ev);
    const r = pinRows()[i];
    if (!r || ev.button !== 0 || quick.drag || ev.target.closest('.p-del')) return;
    closeMenu();
    quick.sel = i;
    quick.drag = { row: r, pointerId: ev.pointerId, y0: ev.clientY, moved: false, to: null };
    list.setPointerCapture(ev.pointerId);
  });
  list.addEventListener('pointerup', (ev) => {
    if (quick.drag && ev.pointerId === quick.drag.pointerId) endPinDrag(true);
  });
  list.addEventListener('pointercancel', (ev) => {
    if (quick.drag && ev.pointerId === quick.drag.pointerId) endPinDrag(false);
  });
  list.addEventListener('lostpointercapture', (ev) => {
    if (quick.drag && ev.pointerId === quick.drag.pointerId) endPinDrag(false);
  });
  // The ×: unpin; a heading's Unpin all…: its question. A click with no pointer behind it (a screen
  // reader's) opens the row's pin.
  list.addEventListener('click', (ev) => {
    const del = ev.target instanceof Element ? ev.target.closest('[data-del]') : null;
    const clear = ev.target instanceof Element ? ev.target.closest('[data-clear]') : null;
    const rows = pinRows();
    if (clear) {
      const g = pinGroups()[Number(clear.dataset.clear)];
      if (g) askUnpinAll(g.server);
      return;
    }
    if (del) {
      const r = rows[Number(del.dataset.del)];
      if (r) unpinFolder(r.server, r.path);
      return;
    }
    const r = rows[rowAt(ev)];
    if (r && ev.detail === 0) openPin(r.server, r.path);
  });
  list.addEventListener('contextmenu', (ev) => {
    ev.preventDefault();
    const i = rowAt(ev);
    const r = pinRows()[i];
    if (!r) return;
    setPinSel(i);
    showMenu(ev.clientX, ev.clientY, pinMenu(r));
  });
  $('#pins-here').addEventListener('click', () => {
    const b = state.browse;
    if (!pinHereWhy() && pinIndex(b.server, b.path) >= 0) unpinFolder(b.server, b.path);
    else pinHere();
    // The keys stay on it (pressed by Enter or Space); else the list keeps the focus.
    if (document.activeElement !== $('#pins-here')) list.focus({ preventScroll: true });
  });
  // Unpin all… of the server picked (greyed under All servers): the question first.
  $('#pins-all').addEventListener('click', () => {
    if (state.remote !== ALL) askUnpinAll(state.remote);
  });
}
$('#browse-up').addEventListener('click', browseUp);
$('#browse-back').addEventListener('click', () => navGo(-1));
$('#browse-fwd').addEventListener('click', () => navGo(1));
// The mouse's side buttons: Back and Forward, on release as in browsers (the press does nothing).
document.addEventListener('mousedown', (ev) => { if (ev.button === 3 || ev.button === 4) ev.preventDefault(); }, true);
document.addEventListener('mouseup', (ev) => {
  if (ev.button !== 3 && ev.button !== 4) return;
  ev.preventDefault();
  navGo(ev.button === 3 ? -1 : 1);
}, true);
// ⟳ and F5: the open folder listed from the server again.
function refreshFolder() {
  const b = state.browse;
  if (!b.server) return enterBrowse(); // the list of servers: built again
  const server = b.server;
  // The listing first: it ends a login refused before, for both, so one login decides for the two.
  browseTo(server, b.path, b.top, { live: true });
  askAccount(server, true); // read-only or not, asked again too
}
$('#browse-refresh').addEventListener('click', refreshFolder);
// Each press of it is one click, so one login at a server that refused the last: not one for each
// repeat of a held Enter.
$('#browse-refresh').addEventListener('keydown', (ev) => { if (ev.key === 'Enter' && ev.repeat) ev.preventDefault(); });
$('#query').addEventListener('input', () => {
  showRecent(false);
  const b = state.browse;
  if (!b.under) {
    // The folder's cursor and scroll before the first word filtered it, for a search the words then
    // start (searchBelow): Esc, ✕ and Back out of its results put them back.
    const words = !!$('#query').value.trim();
    if (!words) b.wordsFrom = null;
    else if (!b.wordsFrom) b.wordsFrom = placeNow();
    showFolder({ keep: true });
  }
  renderSearchBox();
});
// Esc anywhere in the search box: a search running stops, then the results close, then the
// words go.
$('#search-form').addEventListener('keydown', (ev) => {
  if (ev.key !== 'Escape') return;
  ev.preventDefault();
  ev.stopPropagation();
  clearSearch();
});
// Exact and ✕ leave the typing where it is.
for (const id of ['#exact', '#search-clear', '#filters-btn']) $(id).addEventListener('mousedown', (ev) => ev.preventDefault());
function clearSearch() {
  if (state.searching) {
    stopSearch();
    if (state.browse.under) {
      Object.assign(state.browse.under, { error: 'Search stopped. Enter searches again; Esc goes back to the folder.', hint: '', detail: '' });
    }
    renderEmpty();
  } else if (state.browse.under) {
    closeBelow();
  } else if ($('#query').value) {
    $('#query').value = '';
    state.browse.wordsFrom = null;
    showFolder({ keep: true });
    renderSearchBox();
  }
}
$('#search-clear').addEventListener('click', () => {
  clearSearch();
  $('#query').focus();
});
// Exact: on until turned off; results on screen are searched again with it.
$('#exact').addEventListener('click', () => {
  $('#exact').setAttribute('aria-pressed', String(!exactOn()));
  if (state.browse.under && $('#query').value.trim()) startSearch();
});

// ---- right-click menus -------------------------------------------------------------------

let menuItems = null;  // the open menu's entries
let menuReturn = null; // where the focus goes back to
let menuClosed = null; // called once when the open menu closes or another takes its place (a menu button's aria-expanded)
// The open submenu (#submenu, beside an entry with `sub`: a download's When done): its entry's place
// in menuItems and its own entries; null while none is open. The pointer resting on such an entry
// opens it after SUB_OPEN_MS, and on another entry closes it after SUB_CLOSE_MS, so a pointer on its
// way into it, across a neighbour, doesn't close it (`subTimer` for `subWant`, -1: closing).
let subMenu = null;
let subTimer = 0;
let subWant = -1;
const SUB_OPEN_MS = 200;
const SUB_CLOSE_MS = 300;

// Separators only between entries: none first, last or twice in a row (a finished download has no
// actions before "Show in folder", say).
function menuEntries(entries) {
  const items = [];
  for (const it of entries) {
    if (it === '-' && (!items.length || items[items.length - 1] === '-')) continue;
    items.push(it);
  }
  while (items[items.length - 1] === '-') items.pop();
  return items;
}

// One entry's element (see showMenu), `i` its place among the menu's entries; `headingId` for the
// menu's first heading.
function menuEntryHtml(it, i, headingId = '') {
  if (it === '-') return '<hr>';
  if (it.heading) return `<div class="heading"${headingId ? ` id="${headingId}"` : ''}>${esc(it.heading)}</div>`;
  const radio = it.checked !== undefined;
  const box = it.check !== undefined;
  const role = box ? 'menuitemcheckbox' : radio ? 'menuitemradio' : 'menuitem';
  const state = box ? (it.check === 'mixed' ? 'mixed' : String(it.check === true)) : radio ? String(it.checked) : '';
  const mark = box ? (it.check === 'mixed' ? '–' : it.check === true ? '✓' : '') : it.checked ? '✓' : '';
  const tip = it.disabled ? it.why : it.tip;
  return `<button type="button" role="${role}" data-i="${i}"${state ? ` aria-checked="${state}"` : ''}` +
    `${it.sub ? ' aria-haspopup="menu" aria-expanded="false"' : ''}${it.disabled ? ' disabled' : ''}` +
    `${tip ? ` title="${esc(tip)}"` : ''}${it.disabled && it.why ? ` aria-description="${esc(it.why)}"` : ''}>` +
    `<span class="check">${mark}</span><span class="text">${esc(it.label)}</span>` +
    `${it.disabled && it.note ? `<span class="note">${esc(it.note)}</span>` : ''}` +
    `${it.key ? `<span class="key">${esc(it.key)}</span>` : ''}` +
    `${it.sub ? '<span class="sub-arrow" aria-hidden="true">›</span>' : ''}</button>`;
}

// items: { label, act, key, disabled, checked, check, why, note, tip, sub } entries, '-' for a
// separator, { heading }. `checked` true or false makes an entry one of a group (a check mark on the
// current one); `check` true, false or 'mixed' a checkbox of its own (✓, a dash when it is on for some
// of the rows it acts on, or nothing). A greyed entry's `why` is its tooltip, `note` a few words of it
// beside its label; `tip` an entry's tooltip otherwise. `sub`: the entries of a submenu, which opens
// beside it (a click, the pointer resting on it, → or Enter) and closes with ←, Esc or the pointer
// on another entry. `byKeys`: opened by the menu key or Shift+F10, so the first entry starts shaded
// for Enter; opened by the mouse, nothing is shaded until the pointer is on an entry.
function showMenu(x, y, entries, byKeys = false) {
  menuGone();
  closeSub();
  const items = menuEntries(entries);
  const menu = $('#menu');
  menuItems = items;
  menuReturn = document.activeElement;
  // A heading (a read-only server's reason) describes the whole menu to a screen reader, and a
  // greyed entry carries its own reason: the arrow keys never reach either.
  const heading = items.findIndex((it) => it && it.heading);
  if (heading >= 0) menu.setAttribute('aria-describedby', 'menu-heading');
  else menu.removeAttribute('aria-describedby');
  menu.innerHTML = items.map((it, i) => menuEntryHtml(it, i, i === heading ? 'menu-heading' : '')).join('');
  menu.hidden = false;
  // Inside the window: to the left of the pointer near the right edge, above it near the bottom.
  const r = menu.getBoundingClientRect();
  menu.style.left = `${Math.max(4, Math.min(x, innerWidth - r.width - 4))}px`;
  menu.style.top = `${Math.max(4, y + r.height > innerHeight - 4 ? y - r.height : y)}px`;
  // The shaded entry is the focused one (app.css), and the focus follows the pointer (below), so
  // only one entry is ever shaded. Opened by the mouse the menu itself has the focus: the arrow
  // keys and Escape work, and nothing is shaded.
  const first = byKeys ? menu.querySelector('button:not(:disabled)') : null;
  (first || menu).focus();
}

// Opens the submenu of the entry at `i` beside it (once: again, it stays); `byKeys` shades its first
// entry, else nothing in it is shaded until the pointer is there.
function openSub(i, byKeys = false) {
  clearTimeout(subTimer);
  subTimer = 0;
  subWant = i;
  const it = menuItems && menuItems[i];
  const b = $('#menu').querySelector(`button[data-i="${i}"]`);
  if (!it || !it.sub || !b || b.disabled) return;
  const sub = $('#submenu');
  if (!subMenu || subMenu.parent !== i) {
    closeSub();
    subWant = i;
    const items = menuEntries(it.sub);
    subMenu = { parent: i, items };
    sub.innerHTML = items.map((e, k) => menuEntryHtml(e, k)).join('');
    sub.setAttribute('aria-label', it.label);
    sub.hidden = false;
    b.setAttribute('aria-expanded', 'true');
    b.classList.add('open');
    // Beside its entry, inside the window: right of the menu, or left of it near the right edge; never
    // over its menu (its entry and the pointer that opened it): where neither side has room, on the
    // wider side, narrower, an entry's long folder cut in the middle to fit.
    const m = $('#menu').getBoundingClientRect();
    const e = b.getBoundingClientRect();
    const right = m.right - 2;
    const roomRight = innerWidth - 4 - right;
    const roomLeft = m.left + 2 - 4;
    sub.style.maxWidth = '';
    let w = sub.getBoundingClientRect().width;
    if (w > roomRight && w > roomLeft) sub.style.maxWidth = `${Math.max(roomRight, roomLeft)}px`;
    fitSubLabels(sub, items);
    const r = sub.getBoundingClientRect();
    w = r.width;
    const toRight = w <= roomRight || (w > roomLeft && roomRight >= roomLeft);
    sub.style.left = `${toRight ? right : Math.max(4, m.left + 2 - w)}px`;
    sub.style.top = `${Math.max(4, Math.min(e.top - 5, innerHeight - r.height - 4))}px`;
  }
  const first = byKeys ? sub.querySelector('button:not(:disabled)') : null;
  if (first) first.focus();
}

// An entry with `fit(n)` (a folder cut in the middle at n characters) shorter until its label fits,
// rather than its end cut off.
function fitSubLabels(sub, items) {
  items.forEach((it, k) => {
    if (!it || typeof it.fit !== 'function') return;
    const t = sub.querySelector(`button[data-i="${k}"] .text`);
    for (let n = MOVE_LABEL_MAX; t && t.scrollWidth > t.clientWidth && n > 8; n -= 2) t.textContent = it.fit(n);
  });
}

// Closes the submenu; `back` puts the focus on its entry (← and Esc), as it does when the focus was in it.
function closeSub(back = false) {
  clearTimeout(subTimer);
  subTimer = 0;
  subWant = -1;
  if (!subMenu) return;
  const sub = $('#submenu');
  const had = sub.contains(document.activeElement);
  const b = $('#menu').querySelector(`button[data-i="${subMenu.parent}"]`);
  subMenu = null;
  sub.hidden = true;
  sub.innerHTML = '';
  sub.removeAttribute('aria-label');
  if (!b) return;
  b.setAttribute('aria-expanded', 'false');
  b.classList.remove('open');
  if (back || had) b.focus();
}

function closeMenu(restoreFocus = false) {
  const menu = $('#menu');
  if (menu.hidden) return;
  closeSub();
  menu.hidden = true;
  menu.innerHTML = '';
  menuItems = null;
  if (restoreFocus && menuReturn) menuReturn.focus();
  menuReturn = null;
  menuGone();
}

function menuGone() {
  const f = menuClosed;
  menuClosed = null;
  if (f) f();
}

// The keys of a menu or its submenu: ↓ ↑ Home End move the shaded entry (round past the greyed ones).
// Where the focus goes, or -1.
function menuArrow(ev, buttons) {
  const at = buttons.indexOf(document.activeElement);
  const n = buttons.length;
  if (!n) return -1;
  if (ev.key === 'ArrowDown') return (at + 1) % n;
  if (ev.key === 'ArrowUp') return at < 0 ? n - 1 : (at + n - 1) % n; // nothing shaded yet: the last
  if (ev.key === 'Home') return 0;
  if (ev.key === 'End') return n - 1;
  return -1;
}

$('#menu').addEventListener('click', (ev) => {
  const b = ev.target.closest('button[data-i]');
  if (!b || b.disabled) return;
  const i = Number(b.dataset.i);
  const it = menuItems[i];
  // A submenu's entry opens it at once; by Enter or Space (a click without a pointer) on its first entry.
  if (it.sub) {
    openSub(i, ev.detail === 0);
    return;
  }
  closeMenu(true);
  it.act();
});
$('#menu').addEventListener('keydown', (ev) => {
  const buttons = [...$('#menu').querySelectorAll('button:not(:disabled)')];
  const at = buttons.indexOf(document.activeElement);
  const shaded = at >= 0 ? menuItems[Number(buttons[at].dataset.i)] : null;
  const to = menuArrow(ev, buttons);
  if (to >= 0) {
    closeSub();
    buttons[to].focus();
  } else if (shaded && shaded.sub && ev.key === 'ArrowRight') {
    openSub(Number(buttons[at].dataset.i), true);
  } else if (subMenu && (ev.key === 'Escape' || ev.key === 'ArrowLeft')) {
    closeSub(true); // the submenu first, as in Windows' menus
  } else if (ev.key === 'Escape' || ev.key === 'Tab' || (ev.key === 'F10' && ev.shiftKey) || ev.key === 'ContextMenu') {
    closeMenu(true);
  } else if (at >= 0 || (ev.key !== 'Enter' && ev.key !== ' ')) {
    return; // Enter and Space press the shaded entry; with none shaded they do nothing
  }
  ev.preventDefault();
  ev.stopPropagation(); // not also the window's keys (Escape closes Settings, say)
});
// The shaded entry follows the pointer: the one under it, none over a greyed entry, a line or
// outside the menu. The keys go on from there, as in Windows' menus. Resting on an entry with a
// submenu opens it; on another entry, the open one closes a moment later.
$('#menu').addEventListener('pointermove', (ev) => {
  const b = ev.target instanceof Element ? ev.target.closest('#menu button') : null;
  const to = b && !b.disabled ? b : $('#menu');
  if (document.activeElement !== to) to.focus();
  const i = to === $('#menu') ? -1 : Number(to.dataset.i);
  const want = i >= 0 && menuItems && menuItems[i] && menuItems[i].sub ? i : -1;
  if (subMenu && subMenu.parent === want) {
    clearTimeout(subTimer);
    subTimer = 0;
    subWant = want;
    return;
  }
  if (want < 0 && !subMenu) {
    clearTimeout(subTimer);
    subTimer = 0;
    subWant = -1;
    return;
  }
  if (subTimer && subWant === want) return; // on its way
  clearTimeout(subTimer);
  subWant = want;
  subTimer = setTimeout(() => {
    subTimer = 0;
    if (want >= 0) openSub(want); else closeSub();
  }, want >= 0 ? SUB_OPEN_MS : SUB_CLOSE_MS);
});
$('#menu').addEventListener('pointerleave', () => {
  if (!$('#menu').hidden && document.activeElement !== $('#menu') && !$('#submenu').contains(document.activeElement)) $('#menu').focus();
});
$('#submenu').addEventListener('click', (ev) => {
  const b = ev.target.closest('button[data-i]');
  if (!b || b.disabled || !subMenu) return;
  const it = subMenu.items[Number(b.dataset.i)];
  closeMenu(true);
  it.act();
});
$('#submenu').addEventListener('keydown', (ev) => {
  const buttons = [...$('#submenu').querySelectorAll('button:not(:disabled)')];
  const at = buttons.indexOf(document.activeElement);
  const to = menuArrow(ev, buttons);
  if (to >= 0) {
    buttons[to].focus();
  } else if (ev.key === 'Escape' || ev.key === 'ArrowLeft') {
    closeSub(true);
  } else if (ev.key === 'Tab' || (ev.key === 'F10' && ev.shiftKey) || ev.key === 'ContextMenu') {
    closeMenu(true);
  } else if (at >= 0 || (ev.key !== 'Enter' && ev.key !== ' ')) {
    return;
  }
  ev.preventDefault();
  ev.stopPropagation();
});
// The pointer in the submenu keeps it open; its entries shade as the menu's do.
$('#submenu').addEventListener('pointermove', (ev) => {
  if (subMenu) {
    clearTimeout(subTimer);
    subTimer = 0;
    subWant = subMenu.parent;
  }
  const b = ev.target instanceof Element ? ev.target.closest('#submenu button') : null;
  const to = b && !b.disabled ? b : $('#submenu');
  if (document.activeElement !== to) to.focus();
});
$('#submenu').addEventListener('pointerleave', () => {
  const sub = $('#submenu');
  if (!sub.hidden && sub.contains(document.activeElement) && document.activeElement !== sub) sub.focus();
});
document.addEventListener('mousedown', (ev) => { if (!ev.target.closest('#menu, #submenu')) closeMenu(); }, true);
document.addEventListener('wheel', () => closeMenu(), { passive: true });
window.addEventListener('blur', () => closeMenu());
window.addEventListener('resize', () => closeMenu());

// Download to...: the folder picker first (from where the field says the picks go, else Save to);
// Save to and the rules stay.
let downloadToPicks = null;
function downloadTo(picks) {
  downloadToPicks = picks;
  send({ type: 'pickFolder', current: $('#dest').value.trim() || saveToNow(), purpose: 'downloadTo' });
}

function onFolderPicked(msg) {
  if (msg.purpose === 'downloadTo') {
    if (downloadToPicks) download(downloadToPicks, msg.path);
    downloadToPicks = null;
    return;
  }
  // When done's Move to… (AFTER-DOWNLOAD.md section 9): the folder for every row it was chosen for.
  if (msg.purpose === 'moveTo') {
    if (moveToIds) send({ type: 'setAfter', ids: moveToIds, what: 'moveTo', value: msg.path });
    moveToIds = null;
    return;
  }
  // A save-to rule's folder (SAVETO.md 3.5): from a folder's menu or Settings' list, or into the Add
  // dialog's box.
  if (msg.purpose === 'saveToRule') {
    pickedSaveTo(msg.path);
    return;
  }
  if (msg.purpose === 'saveToTarget') {
    pickedSaveToTarget(msg.path);
    return;
  }
  // Choose… under a rule: "This time", for the place it was asked from (none once Browse moved on:
  // destView), SAVETO.md 3.6.
  if (msg.purpose === 'thisTime') {
    if (destField.choosing) destField.once = { folder: msg.path, at: destField.choosing };
    destField.choosing = '';
    renderDest();
    return;
  }
  state.destinations[state.remote] = msg.path;
  renderDest();
}

function copyText(lines) {
  send({ type: 'copyText', text: lines.join('\n') });
}

// The rows a menu acts on: the selection (none in a new list: the cursor row alone never is); while a
// right-click's menu for a row outside the ticks shows (3.8), that row alone.
function menuRows() {
  const m = state.picks.menu;
  const h = m === null ? null : state.hits.find((x) => rowKey(x) === m);
  if (h) return [h];
  return pickIndexes().map((i) => state.hits[i]).filter(Boolean);
}

// A search result or Browse row: open, download, show it in Browse, copy its path or name.
function resultMenu() {
  const rows = menuRows();
  const one = rows.length === 1 ? rows[0] : null;
  if (one && one.server) return [{ label: 'Open', key: 'Enter', act: () => openRow(one) }];
  const picks = rows.filter((h) => !h.server);
  if (!picks.length) return [];
  const opens = one && one.dir;
  const items = [];
  if (opens) items.push({ label: 'Open', key: 'Enter', act: () => openRow(one) });
  // Quick access (PINS.md): one folder row (a search hit on its own server), pinned or not; not the
  // login folder '~' of several roots, which has no path.
  if (opens && one.path) items.push(pinEntry(serverOf(one), one.path));
  const kind = kindOf(one);
  if (kind) items.push({ label: plays(kind) ? 'Play' : 'Preview', key: 'Space', act: () => openFile(one) });
  items.push({ label: picks.length > 1 ? `Download ${fmtNum(picks.length)}` : 'Download', key: opens ? '' : 'Enter',
    act: () => download(picks) });
  items.push({ label: 'Download to…', act: () => downloadTo(picks) });
  // Its save-to rule (SAVETO.md 3.5): one folder row (a hit on its own server), not the whole server.
  if (opens) items.push(...saveToEntries(serverOf(one), one.path));
  // In a folder the row is already where it lives.
  if (one && state.browse.under) items.push({ label: 'Open folder location', act: () => openHitFolder(one) });
  // Changes on the server (SERVER-OPS.md): Cut, Copy, Paste, Rename, Delete.
  items.push('-', ...changeEntries(picks, one));
  // Into one folder (UPLOADS.md 5.10); a search result says why not.
  if (opens) {
    items.push('-', ...uploadEntries(state.browse.server || one.remote, one.path,
      state.browse.under ? 'Uploads go into a folder you have open, not into search results: open this folder first.' : ''));
  } else if (state.browse.server) {
    // Else the open folder's own, named so they aren't taken for the row's: a folder whose rows
    // fill the list has no empty part to right-click.
    items.push('-', ...uploadEntries(state.browse.server, state.browse.path, uploadRefusal(), browseHere()));
  }
  items.push('-');
  items.push({ label: picks.length > 1 ? `Copy ${picks.length} paths` : 'Copy path', act: () => copyText(picks.map((h) => h.path)) });
  items.push({ label: picks.length > 1 ? `Copy ${picks.length} names` : 'Copy name', act: () => copyText(picks.map((h) => h.name)) });
  const propsWhy = picks.length > 1 ? 'Properties shows one item at a time: pick one.' : '';
  items.push('-', { label: 'Properties', key: 'Alt+Enter', disabled: !!propsWhy, why: propsWhy, act: () => rowProps(one) });
  return items;
}

$('#rows').addEventListener('contextmenu', (ev) => {
  const i = rowIndex(ev);
  if (i < 0) return;
  ev.preventDefault();
  if (tickDrag) return; // a right press while dragging to tick (3.12): no menu
  // While ticking, a row outside the ticks is the menu's own (3.8): its entries take it alone (each
  // keeps the rows it was built with), and it is outlined while the menu shows. showMenu ends any
  // menu before it, whose close may have taken the target: it is put back.
  const target = state.picks.ticking && !isPicked(i) ? keyOf(i) : null;
  state.picks.menu = target;
  const items = resultMenu();
  if (items.length) showMenu(ev.clientX, ev.clientY, items);
  state.picks.menu = items.length ? target : null;
  if (target === null) return;
  if (items.length) {
    menuClosed = () => {
      state.picks.menu = null;
      drawRows();
    };
  }
  drawRows();
});
// The list's empty part: the open folder's own menu (UPLOADS.md 5.10), its press having picked
// nothing.
$('#results').addEventListener('contextmenu', (ev) => {
  if (ev.target.closest('.row') || ev.target.closest('button')) return;
  ev.preventDefault();
  if (tickDrag) return; // a right press while dragging to tick (3.12): no menu
  showMenu(ev.clientX, ev.clientY, folderMenu());
});

// ---- uploads (UPLOADS.md 5.10): into a folder of a server, from this PC ----------------------

// Why the folder Browse shows takes no upload, or '': uploads go into one folder of one server,
// never into search results, All servers' list of servers or the made-up top of several roots.
function uploadRefusal() {
  const b = state.browse;
  if (!b.server) return 'Open a folder of a server first: uploads go into one folder of one server.';
  if (b.under) return 'Search results aren’t a folder: close the search (Esc) to upload into the folder.';
  if (b.loading) return `${browseHere()} is still opening.`;
  if (b.top && b.severalRoots && !b.uploadable) return 'This is the list of the server’s search roots, not a folder: open one of them first.';
  if (b.error || !b.uploadable) return `Uploads can’t go into ${browseHere()} now.`;
  return '';
}

// "Upload files here…" and "Upload folder here…" into `dir` of `server` (with `name`: "Upload
// files to <name>…"), or, with `why`, saying why not.
function uploadEntries(server, dir, why, name = '') {
  const go = (folders) => () => {
    if (why) flash(why);
    else pickUpload(server, dir, folders);
  };
  const where = name ? `to ${name}` : 'here';
  return [{ label: `Upload files ${where}…`, act: go(false) }, { label: `Upload folder ${where}…`, act: go(true) }];
}

// The open folder's menu, on the list's empty part: Quick access and its save-to rule, Paste and
// New folder into it, its uploads, its Properties.
function folderMenu() {
  const b = state.browse;
  const items = [];
  // Pinned or not; never at a top or in search results, which aren't a folder to pin or to save by.
  if (b.server && !b.under && !b.top) items.push(pinEntry(b.server, b.path, true), ...saveToEntries(b.server, b.path), '-');
  const readOnly = b.server && !b.under ? readOnlyWhy(b.server) : '';
  if (readOnly) items.push({ heading: readOnly });
  const here = hereWhy();
  const paste = here ? { why: here, note: '' } : pasteWhy(b.server);
  items.push({ label: 'Paste', key: 'Ctrl+V', disabled: !!paste, why: paste ? paste.why : '', note: paste ? paste.note : '',
    act: () => pasteInto(b.server, b.path, browseHere()) });
  items.push({ label: 'New folder…', key: 'Ctrl+Shift+N', disabled: !!here, why: here, act: () => newFolder() });
  items.push('-', ...uploadEntries(b.server, b.path, uploadRefusal()));
  const props = folderPropsWhy();
  items.push('-', { label: 'Properties', key: 'Alt+Enter', disabled: !!props, why: props, act: () => folderProps() });
  return items;
}

// The dialog's pick: its token, and the server folder. The backend opens Windows' file dialog,
// then checks what was picked and the folder ("uploadCheck").
const upload = { token: 0, pending: null };
function pickUpload(server, dir, folders) {
  const token = ++upload.token;
  upload.pending = { token, server, dir };
  send({ type: 'uploadPick', token, server, dir, folders });
}

const fmtNum = (n) => Number(n || 0).toLocaleString('en-US');
const counted = (n, one, many = `${one}s`) => `${fmtNum(n)} ${n === 1 ? one : many}`;
// A path in a server folder, grab's form: "" is the login folder.
const serverChild = (dir, rel) => (!dir ? rel : dir.endsWith('/') ? `${dir}${rel}` : `${dir}/${rel}`);

// The confirm dialog's text (UPLOADS.md 5.10): what goes (each item, its files and size; links left
// out, names too long for a server), where (a new folder, or merged into one there), whether the
// server takes it, and the files already there with the question about them (`clash`, clashHtml).
function uploadHtml(m, clash = null) {
  const where = `${m.server}:${m.dir || '~'}`;
  const items = m.items || [];
  let html = '<div class="up-check">';
  if (!items.length) html += '<p class="muted"><span class="spinner"></span>Looking at what you picked…</p>';
  else {
    html += '<ul class="up-what">';
    for (const it of items.slice(0, 5)) {
      const size = it.dir ? `${counted(it.files, 'file')}, ${fmtSize(it.bytes)}` : fmtSize(it.bytes);
      html += `<li>${itemIcon(it.name, it.dir)}<span class="up-name">${esc(it.name)}${it.dir ? '/' : ''}</span>` +
        `${it.error ? `<span class="up-bad">${esc(it.error)}</span>` : `<span class="muted">${esc(size)}</span>`}</li>`;
    }
    if (m.count > 5) html += `<li class="muted">…and ${fmtNum(m.count - 5)} more</li>`;
    html += '</ul>';
  }
  const notes = [];
  if (m.phase === 'local' && items.length) notes.push(`Looking at your files… ${counted(m.files, 'file')} so far`);
  else if (m.count > 1) notes.push(`${counted(m.files, 'file')}, ${fmtSize(m.bytes)} in all`);
  if (m.skippedLinks) notes.push(`${counted(m.skippedLinks, 'link')} left out: grab doesn’t follow links or junctions`);
  if (m.unreadable) notes.push(`${counted(m.unreadable, 'folder or name', 'folders or names')} couldn’t be read: left out`);
  if (m.longNames) notes.push(`${counted(m.longNames, 'name')} longer than a server takes (255 bytes): ${m.longNames === 1 ? 'that file fails' : 'those files fail'}`);
  if (notes.length) html += `<p class="muted up-notes">${notes.map(esc).join('<br>')}</p>`;
  // Where it goes: a new folder, or merged into one there (known once the server was looked at).
  const looked = m.phase === 'ready';
  const folders = items.filter((it) => it.dir && !it.error);
  html += `<p class="up-where">To <b>${esc(where)}</b>`;
  if (looked && folders.length === 1) html += folders[0].merging ? `: merged into the folder “${esc(folders[0].name)}” there` : ': a new folder';
  else if (looked && folders.length > 1) {
    const merged = folders.filter((it) => it.merging).length;
    if (merged) html += `: ${counted(merged, 'folder')} merged into ${merged === 1 ? 'one' : 'those'} of the same name there`;
  }
  html += '</p>';
  // The server's side.
  if (m.phase === 'server') {
    html += `<p class="up-server muted"><span class="spinner"></span>Checking ${esc(m.server)}…</p>`;
  } else if (m.phase === 'ready') {
    html += `<p class="up-server up-ok">✓ You can write here${m.free != null ? ` · ${esc(fmtSize(m.free))} free` : ''}</p>`;
    if (m.short) {
      html += `<p class="up-server up-warn">Not enough space: ${esc(fmtSize(m.free))} free, ${esc(fmtSize(m.bytes))} needed. ` +
        'Upload anyway only if room will be made first.</p>';
    }
  } else if (m.phase === 'refused') {
    html += `<p class="up-server up-bad">${esc(m.why || 'This can’t be uploaded.')}</p>`;
  }
  // The files already there, and what happens to them.
  const e = m.existing || {};
  if (looked && e.count > 0 && clash) html += clashHtml(clash);
  else if (looked) html += '<p class="up-existing muted">Nothing of it is there yet.</p>';
  return `${html}</div>`;
}

// ---- the files already on the server (UPLOADS.md decision 3, chunk 5) ----------------------------
// The upload dialog's question, and the one an upload waits with when files turned up at their
// names later: what is there and yours, how they compare, one choice for all of them (Skip first
// under the setting Ask, else the setting) and one per file, what that does, and "Always do this",
// which saves the choice for all as the setting. With the setting not Ask, the dialog says it and
// its Change opens the question for this upload. Nothing there is replaced unless chosen.

const UP_CHOICES = [['replace', 'Replace'], ['different', 'Replace if different'], ['newer', 'Replace if newer'],
  ['skip', 'Skip'], ['both', 'Keep both']];
const upChoiceName = (c) => (c === 'ask' ? 'Ask' : (UP_CHOICES.find(([k]) => k === c) || [c, c])[1]);
const UP_KINDS = { same: 'the same', newer: 'newer here', older: 'older here', differs: 'another size', folder: 'a folder there' };
const UP_EFFECTS = { replace: 'replaced', skip: 'skipped', both: 'second copy' };
// The same question for a paste on the server (SERVER-OPS.md decision 4): the one copied or moved
// against the one already there.
const PASTE_KINDS = { ...UP_KINDS, newer: 'newer', older: 'older' };
// How a file there is taken: a folder moved or copied onto a file of its name is never put in its
// place, as a folder there isn't (server_files decide_whole).
const clashKind = (f) => (f && f.fromDir ? 'folder' : f && f.kind);

// What `choice` does to a file of `kind` (upload_existing.cpp decide): 'replace', 'skip' or
// 'both'. A folder of that name there is never replaced.
function upEffect(choice, kind) {
  if (choice === 'both') return 'both';
  if (kind === 'folder' || choice === 'skip') return 'skip';
  if (choice === 'replace') return 'replace';
  if (choice === 'different') return kind === 'same' ? 'skip' : 'replace';
  if (choice === 'newer') return kind === 'newer' ? 'replace' : 'skip';
  return 'skip';
}

// The question's state: `ex` the files there ({count, same, newer, older, differs, folders,
// files: [first ones]}), `forAll`, `own` (a listed file's place -> its own choice), `always`, and
// `open`: the full question shown (always under Ask; with a setting, after Change).
function clashState(ex, server, setting) {
  const ask = !setting || setting === 'ask';
  return { ex, server, setting: setting || 'ask', forAll: ask ? 'skip' : setting, own: new Map(), always: false, open: ask };
}

// What the dialog's answer sends: the choice for all, the listed files' own, "Always do this".
function clashAnswer(c) {
  return { choice: c.forAll, overrides: Object.fromEntries(c.own), always: c.always };
}

// "37 already there: 30 the same, 5 newer here, 2 older here" (a paste's: "5 newer, 2 older")
function clashSummary(ex, paste = '') {
  const parts = [[ex.same, 'the same'], [ex.newer, paste ? 'newer' : 'newer here'], [ex.older, paste ? 'older' : 'older here'], [ex.differs, 'of another size'],
    [ex.folders, ex.folders === 1 ? 'a folder there' : 'folders there']].filter(([n]) => n > 0).map(([n, w]) => `${fmtNum(n)} ${w}`);
  return `${fmtNum(ex.count)} already there${parts.length ? `: ${parts.join(', ')}` : ''}`;
}

// The names taken by kind as a choice meets them: a paste's folders onto a file of their name
// (`foldersOntoFiles`, counted in their kinds too) taken out of their kinds, as 'folder' (never
// replaced, as a folder there isn't).
function clashKinds(ex) {
  const o = ex.foldersOntoFiles || {};
  const n = (k) => Math.max(0, (ex[k] || 0) - (o[k] || 0));
  return { same: n('same'), newer: n('newer'), older: n('older'), differs: n('differs'), folder: (ex.folders || 0) + (o.count || 0) - (o.folders || 0) };
}

// How many a choice for all replaces, of every file there (not only those listed).
function replacedBy(choice, ex) {
  const k = clashKinds(ex);
  return { replace: k.same + k.newer + k.older + k.differs, different: k.newer + k.older + k.differs, newer: k.newer, skip: 0,
    both: 0 }[choice];
}

// What happens to all of them: each listed file by its own choice or the one for all, the rest by
// the one for all, counted by their kinds less the listed ones'.
function clashOutcome(c) {
  const ex = c.ex;
  const files = ex.files || [];
  const tally = { replace: 0, skip: 0, both: 0 };
  const rest = clashKinds(ex);
  files.forEach((f, i) => {
    const kind = clashKind(f);
    tally[upEffect(c.own.get(i) || c.forAll, kind)]++;
    if (rest[kind] > 0) rest[kind]--;
  });
  for (const [kind, n] of Object.entries(rest)) tally[upEffect(c.forAll, kind)] += n;
  const parts = [];
  if (tally.replace) parts.push(`${fmtNum(tally.replace)} replaced`);
  if (tally.both) parts.push(`${fmtNum(tally.both)} ${c.paste ? 'put beside as' : 'sent as a second copy'} (“name (2)”)`);
  if (tally.skip) parts.push(`${fmtNum(tally.skip)} skipped`);
  const none = tally.replace ? '' : `: nothing on ${c.server} is replaced`;
  return `${parts.join(', ')}${none}`;
}

// A listed file's row: its name and how it compares, yours, the server's, its choice, what it does.
function clashRow(c, f, i) {
  const when = (sec) => (fmtDate(sec) ? `<span class="muted">${esc(fmtDate(sec))}</span>` : '');
  const folder = f.kind === 'folder';
  const own = c.own.get(i) || '';
  const options = [['', 'As for all'], ...UP_CHOICES.filter(([k]) => clashKind(f) !== 'folder' || k === 'skip' || k === 'both')]
    .map(([k, label]) => `<option value="${k}"${k === own ? ' selected' : ''}>${esc(label)}</option>`).join('');
  const effect = upEffect(own || c.forAll, clashKind(f));
  const kinds = c.paste ? PASTE_KINDS : UP_KINDS;
  return `<tr data-i="${i}"><td><span class="up-file">${esc(f.name)}${f.fromDir ? '/' : ''}</span> <span class="up-kind k-${esc(f.kind)}">${esc(kinds[f.kind] || '')}</span></td>` +
    `<td>${f.fromDir ? '<span class="muted">a folder</span>' : `${esc(fmtSize(f.mineSize))}<br>${when(f.mineModified)}`}</td>` +
    `<td>${folder ? '<span class="muted">a folder</span>' : `${esc(fmtSize(f.size))}<br>${when(f.modified)}`}</td>` +
    `<td><select data-i="${i}" aria-label="${esc(`What to do with ${f.name}`)}">${options}</select></td>` +
    `<td class="up-effect e-${effect}">${UP_EFFECTS[effect]}</td></tr>`;
}

// The question (or, with a setting and no Change yet, the setting and Change).
function clashHtml(c) {
  const ex = c.ex;
  let html = `<section class="up-clash" aria-labelledby="up-clash-sum"><p id="up-clash-sum" class="up-existing">${esc(clashSummary(ex, c.paste))}</p>`;
  if (!c.open) {
    html += `<p class="up-setting">Files already there: <b>${esc(upChoiceName(c.setting))}</b> (your setting) · ` +
      '<button type="button" class="link" data-act="up-change" aria-expanded="false">Change</button></p>' +
      `<p class="up-outcome muted" aria-live="polite">${esc(clashOutcome(c))}</p></section>`;
    return html;
  }
  html += '<fieldset class="up-all"><legend>For all of them</legend>';
  for (const [k, label] of UP_CHOICES) {
    const n = replacedBy(k, ex);
    const what = k === 'skip' ? 'nothing replaced' : k === 'both' ? `${c.paste ? 'this one' : 'yours'} as “name (2)”`
      : n === 0 ? 'none replaced' : `${fmtNum(n)} replaced`;
    html += `<label><input type="radio" name="up-all" value="${k}"${k === c.forAll ? ' checked' : ''}> ${esc(label)}` +
      ` <span class="muted">${esc(what)}</span></label>`;
  }
  html += '</fieldset>';
  const files = ex.files || [];
  if (files.length) {
    html += `<div class="up-clash-list"><table class="existing up-clashes" aria-label="${esc(`Files already on ${c.server}`)}">` +
      `<thead><tr><th scope="col">Name</th><th scope="col">${c.paste ? (c.paste === 'copy' ? 'Copying' : 'Moving') : 'Yours'}</th>` +
      `<th scope="col">${c.paste ? 'Already there' : 'On the server'}</th>` +
      '<th scope="col">What to do</th><th scope="col"><span class="sr-only">Then</span></th></tr></thead><tbody>' +
      files.map((f, i) => clashRow(c, f, i)).join('') + '</tbody></table></div>';
  }
  const more = ex.count - files.length;
  if (more > 0) html += `<p class="muted up-more">…and ${fmtNum(more)} more, which go as for all.</p>`;
  if (ex.folders) html += `<p class="muted up-more">A folder of that name there is never replaced: Replace skips it.</p>`;
  html += `<p class="up-outcome" aria-live="polite">${esc(clashOutcome(c))}</p>`;
  // A paste has no setting to keep: it asks each time (SERVER-OPS.md decision 4).
  if (!c.paste) {
    html += `<label class="up-always"><input type="checkbox" id="up-always"${c.always ? ' checked' : ''}> Always do this: ` +
      `<span class="up-always-what">${esc(upChoiceName(c.forAll))}</span> without asking (Settings → Transfers)</label>`;
  }
  return `${html}</section>`;
}

// A choice changed in the open question: what it does is said again where it shows.
function onClashChange(ev) {
  const c = modal && modal.clash;
  const el = ev.target;
  if (!c || !(el instanceof HTMLElement)) return;
  if (el.name === 'up-all') {
    c.forAll = el.value;
    const what = $('#modal-body .up-always-what');
    if (what) what.textContent = upChoiceName(c.forAll);
  } else if (el.id === 'up-always') {
    c.always = el.checked;
    return;
  } else if (el.tagName === 'SELECT' && el.dataset.i != null) {
    const i = Number(el.dataset.i);
    if (el.value) c.own.set(i, el.value); else c.own.delete(i);
  } else {
    return;
  }
  const files = c.ex.files || [];
  for (const td of document.querySelectorAll('#modal-body .up-clashes td.up-effect')) {
    const i = Number(td.parentElement.dataset.i);
    const effect = upEffect(c.own.get(i) || c.forAll, clashKind(files[i]));
    td.className = `up-effect e-${effect}`;
    td.textContent = UP_EFFECTS[effect];
  }
  const out = $('#modal-body .up-outcome');
  if (out) out.textContent = clashOutcome(c);
}

// Change, with the setting shown: the question for this upload, its choice for all the setting's.
function onClashClick(ev) {
  const c = modal && modal.clash;
  const btn = ev.target instanceof Element ? ev.target.closest('[data-act="up-change"]') : null;
  if (!c || !btn) return;
  c.open = true;
  const section = $('#modal-body .up-clash');
  if (section) section.outerHTML = clashHtml(c);
  $('#modal .modal').classList.add('wide');
  const checked = $('#modal-body .up-all input:checked');
  if (checked) checked.focus();
}

// An upload waiting with the question about files that turned up on its server after its check
// (UPLOADS.md 5.5): the same question, starting on Skip; Resume sends the answer.
function upLateDialog(q) {
  const ask = q.ask;
  const one = ask.count === 1;
  const c = clashState(ask, q.remote, 'ask');
  showModal({
    title: one && ask.files.length ? `“${ask.files[0].name}” is already on ${q.remote}` : `${fmtNum(ask.count)} files are already on ${q.remote}`,
    html: `<p>${one ? 'A file of that name is' : 'Files of those names are'} on ${esc(q.remote)} now that weren’t there when ` +
      `the upload was checked. Nothing of ${one ? 'it' : 'theirs'} was touched: choose what happens.</p>` + clashHtml(c),
    ok: 'Resume',
    wide: true,
    onOk: () => {
      if (c.always) setUploadExisting(c.forAll, false);
      send({ type: 'resolveExisting', id: q.id, ...clashAnswer(c) });
    },
  });
  modal.clash = c;
}

// Settings → Transfers → Uploads: what an upload does with a file already on the server. `tell`:
// the backend too (it says so back with "uploadExisting", and Settings says "Saved").
function setUploadExisting(choice, tell = true) {
  state.uploadExisting = choice;
  const sel = $('#up-existing-set');
  if (sel && sel.value !== choice) sel.value = choice;
  if (!tell) return;
  askSaved('uploadExisting');
  send({ type: 'setUploadExisting', choice });
}

// The backend's check of a pick (UPLOADS.md 5.10): the dialog opens with the first, shows each
// next, and Upload is enabled once the server takes it ("Upload anyway" when it says it has too
// little room). Cancel or Esc drops it.
function onUploadCheck(msg) {
  const p = upload.pending;
  if (!p || msg.token !== p.token) return; // an older pick, or one cancelled
  try { sessionStorage.removeItem('grab.drag'); } catch (e) { /* no storage */ } // a drop's files reached grab
  if (msg.phase === 'cancelled') { // the file dialog was closed
    upload.pending = null;
    return;
  }
  // A drop refused before anything was looked at (nothing came with it, or only WebView2's copies
  // of files from inside a .zip): said in the footer, no dialog.
  if (msg.phase === 'refused' && !msg.count && !(modal && modal.upload === msg.token)) {
    upload.pending = null;
    flash(msg.why || 'This can’t be uploaded.', 12000);
    return;
  }
  const ours = modal && modal.upload === msg.token;
  if (!ours && modal) { // another question is open: this one isn't asked over it
    upload.pending = null;
    send({ type: 'uploadCheckCancel', token: msg.token });
    return;
  }
  // The files already there (once the server was looked at): the question, its choices kept
  // should the check say more.
  const ex = msg.existing || {};
  const setting = msg.setting || state.uploadExisting;
  let clash = ours ? modal.clash : null;
  if (msg.phase === 'ready' && ex.count > 0 && !clash) clash = clashState(ex, msg.server, setting);
  if (ours) {
    $('#modal-body').innerHTML = uploadHtml(msg, clash);
  } else {
    let dialog = null; // this dialog's modal: gone from `modal` once it closes
    showModal({ title: `Upload to ${msg.server}:${msg.dir || '~'}`, html: uploadHtml(msg, clash), ok: 'Upload',
      onOk: () => {
        upload.pending = null;
        // Nothing there now: the setting goes with it (Ask: one that turns up later is asked about).
        const c = dialog.clash;
        const answer = c ? clashAnswer(c) : { choice: dialog.setting, overrides: {}, always: false };
        if (answer.always) setUploadExisting(answer.choice, false);
        send({ type: 'uploadStart', token: msg.token, ...answer });
      },
      onCancel: () => { upload.pending = null; send({ type: 'uploadCheckCancel', token: msg.token }); } });
    dialog = modal;
    modal.upload = msg.token;
  }
  modal.clash = clash;
  modal.setting = setting;
  $('#modal .modal').classList.toggle('wide', !!clash && clash.open);
  const ok = $('#modal-ok');
  const ready = msg.phase === 'ready';
  ok.disabled = !ready;
  ok.textContent = ready && msg.short ? 'Upload anyway' : 'Upload';
  ok.classList.toggle('danger', ready && !!msg.short);
}

// Browse at an upload's folder on its server, the upload (or its file `index`) picked: its row's
// menu and Show button, Enter once it is done, a double-click.
function showOnServer(q, index = null) {
  const st = index === null ? null : dl.stores.get(q.id);
  const target = st ? serverChild(q.path, st.path[index]) : q.path;
  const folder = st ? parentOf(target) : q.into || '';
  if (!state.remotes.some((r) => r.name === q.remote)) {
    dlNote(`${q.remote} isn’t one of your servers any more.`);
    return;
  }
  if (settings.open) closeSettings();
  if (state.remote !== q.remote && state.remote !== ALL) pickRemote(q.remote, false);
  browseTo(q.remote, folder, false, { select: target });
}

// Where a download lands on this PC: DEST\<name>, and a folder's file `i` below that (5.10): the
// name grab saved it under when it isn't the server's.
function localPath(q, st, i) {
  const base = q.local || `${q.dest.replace(/[\\/]+$/, '')}\\${q.name}`;
  if (!st) return base;
  return `${base}\\${st.local.get(i) || st.path[i].replace(/\//g, '\\')}`;
}

// ---- Browse's changes on a server (SERVER-OPS.md, chunk 2) -------------------------------------
// Right-click entries and Explorer's keys on Browse rows and search results (each carries its
// server and path): Cut, Copy and Paste (a move or copy by the server itself, same server only),
// Rename (F2), Delete (Del, after a confirmation), New folder (Ctrl+Shift+N) and Properties
// (Alt+Enter). A server whose statvfs says read-only (Box.Guest) greys every change, saying why;
// elsewhere grab tries, and says the server's refusal. Cut and Copy fill the page's own clipboard:
// cut rows fade until pasted, the footer says what it holds, Esc clears it, a move empties it and a
// copy keeps it for more pastes. One change at a time: its progress in the footer with Cancel,
// then a short result there. Rename and New folder keep their name box open for a name taken.

const OPS_RESULT_MS = 8000;  // a result stays in the footer this long
const OPS_ERROR_MS = 20000;  // a refusal or failure longer
const OPS_SHOWN = 5;         // names a dialog lists, at most

const serverOf = (h) => h.remote || state.browse.server;
const baseName = (path) => path.slice(path.lastIndexOf('/') + 1);
// "holiday", or "3 items": what a change of `items` ({ name }) is called.
const itemsName = (items) => (items.length === 1 ? items[0].name : `${fmtNum(items.length)} items`);
const serverPlace = (server, dir) => `${server}:${dir || '~'}`;

// Browse opened `server` (Refresh: `again`): its account, once a session, for the menus' greying.
function askAccount(server, again = false) {
  if (!server || ops.asking.has(server) || (ops.accounts.has(server) && !again)) return;
  ops.asking.add(server);
  send({ type: 'filesAccount', server, again });
}

function onFilesAccount(msg) {
  ops.asking.delete(msg.server);
  if (msg.error) ops.accounts.delete(msg.server); // asked again the next time Browse opens it
  else {
    ops.accounts.set(msg.server, { readOnly: !!msg.readOnly, free: msg.free ?? null, home: msg.home || '',
      copyData: msg.copyData !== false });
  }
  renderQuick(); // the login folder's real path: a pin spelled another way is the open folder too
  renderDest(); // ... and a rule spelled another way covers the selection
}

// Why nothing may change on `server`, or '': statvfs says its file system is read-only for this
// account (upload::refusal's words).
function readOnlyWhy(server) {
  const a = ops.accounts.get(server);
  return a && a.readOnly ? `${server} is read-only for this account` : '';
}

// `path` (grab's form) as one spelling for its place, as server_files::canonical makes it: below
// `home` (the login folder's real path) when it doesn't start with '/', its "." and ".." taken away
// by their names ("a/../x" is "x").
function serverCanonical(path, home) {
  const whole = home && !path.startsWith('/') ? serverChild(home, path) : path;
  const absolute = whole.startsWith('/');
  const parts = [];
  for (const part of whole.split('/')) {
    if (!part || part === '.') continue;
    if (part === '..' && parts.length && parts[parts.length - 1] !== '..') parts.pop();
    else if (part !== '..' || !absolute) parts.push(part); // ".." above "/" is "/"
  }
  return (absolute ? '/' : '') + parts.join('/');
}

// Why `path` of `server` can't be cut, renamed or deleted, or '': the server's top folder, the login
// folder, or a folder holding the login folder, however each is spelled (the login folder's real
// path from the account; the backend refuses them too).
function topWhy(server, path) {
  const a = ops.accounts.get(server);
  const home = (a && a.home) || '';
  const at = serverCanonical(path, home);
  const login = serverCanonical('', home);
  if (at === '/') return 'the server’s top folder can’t be renamed, moved or deleted';
  if (at === login) return 'the login folder can’t be renamed, moved or deleted';
  if (login.startsWith('/') && login.startsWith(`${at}/`)) return `${baseName(path)} holds the login folder, which can’t be renamed, moved or deleted`;
  return '';
}

// Why another change can't start now, or '': one runs (the backend refuses a second too).
function opsBusyWhy() {
  return ops.running ? `${ops.running.what} is still going: wait until it ends, or cancel it first` : '';
}

// Why the picked rows can't be cut, renamed or deleted, or '': rows of one server it may change,
// none of them the login folder, "/" or a folder holding the login folder.
function changeWhy(picks) {
  if (!picks.length) return 'Pick a file or folder first.';
  if (new Set(picks.map(serverOf)).size > 1) return 'Pick items of one server at a time.';
  for (const h of picks) {
    const top = topWhy(serverOf(h), h.path);
    if (top) return top;
  }
  return readOnlyWhy(serverOf(picks[0]));
}

// Why nothing can go into the open folder (a paste, a new folder), or '': one folder of one server,
// open, listed, and writable.
function hereWhy() {
  const b = state.browse;
  if (!b.server) return 'Open a folder of a server first.';
  if (b.under) return 'Search results aren’t a folder: close the search (Esc) first.';
  if (b.loading) return `${browseHere()} is still opening.`;
  if (b.top && b.severalRoots && !b.uploadable) return 'This is the list of the server’s search roots, not a folder: open one of them first.';
  if (b.error || !b.uploadable) return `Nothing can go into ${browseHere()} now.`;
  return readOnlyWhy(b.server);
}

// Why the clipboard can't be pasted on `server`, with a few words of it for the greyed entry; null
// when it can.
function pasteWhy(server) {
  const c = ops.clip;
  if (!c) return { why: 'Nothing to paste: Cut or Copy files or folders first.', note: 'nothing cut or copied' };
  if (c.server !== server) {
    return { why: `Not yet: copies between servers. What you cut or copied is on ${c.server}: paste it in a folder of ${c.server}.`,
      note: 'not yet: copies between servers' };
  }
  const readOnly = readOnlyWhy(server);
  if (readOnly) return { why: readOnly, note: 'read-only' };
  // A copy needs the server's copy-data (OpenSSH 9.0 and later); a move is a rename, which any does.
  const a = ops.accounts.get(server);
  if (c.op === 'copy' && a && !a.copyData) {
    return { why: `${server} doesn’t copy files itself (its SSH server is older than OpenSSH 9.0)`, note: 'the server can’t copy' };
  }
  return null;
}

// Cut, Copy, Paste, Rename and Delete for the menu of the rows `picks` (`one`: the only one).
function changeEntries(picks, one) {
  const b = state.browse;
  const why = changeWhy(picks);
  const readOnly = readOnlyWhy(serverOf(picks[0]));
  const mixed = new Set(picks.map(serverOf)).size > 1 ? 'Pick items of one server at a time.' : '';
  const items = [];
  if (readOnly) items.push({ heading: readOnly });
  items.push({ label: 'Cut', key: 'Ctrl+X', disabled: !!why, why, act: () => holdRows('cut', picks) });
  items.push({ label: 'Copy', key: 'Ctrl+C', disabled: !!mixed, why: mixed, act: () => holdRows('copy', picks) });
  // Paste: into a folder row (one you have open, not a search result), else into the open folder,
  // named so it isn't taken for the row's (a folder whose rows fill the list has no empty part).
  if (one && one.dir) {
    const p = b.under ? { why: 'Paste goes into a folder you have open, not into search results: open this folder first.', note: 'open it first' }
      : pasteWhy(serverOf(one));
    items.push({ label: 'Paste', key: '', disabled: !!p, why: p ? p.why : '', note: p ? p.note : '', act: () => pasteInto(serverOf(one), one.path, one.name) });
  } else if (b.server && !b.under) {
    const here = hereWhy();
    const p = here ? { why: here, note: '' } : pasteWhy(b.server);
    items.push({ label: `Paste into ${browseHere()}`, key: 'Ctrl+V', disabled: !!p, why: p ? p.why : '', note: p ? p.note : '',
      act: () => pasteInto(b.server, b.path, browseHere()) });
  }
  items.push('-');
  const renameWhy = why || (picks.length > 1 ? 'Rename one item at a time.' : '');
  items.push({ label: 'Rename…', key: 'F2', disabled: !!renameWhy, why: renameWhy, act: () => renameRow(picks[0]) });
  items.push({ label: picks.length > 1 ? `Delete ${picks.length}…` : 'Delete…', key: 'Del', disabled: !!why, why, act: () => deleteRows(picks) });
  return items;
}

// ---- the clipboard ----

// Cut or Copy: the rows are held for a paste on their server (one server at a time).
function holdRows(op, picks) {
  const why = op === 'cut' ? changeWhy(picks) : (new Set(picks.map(serverOf)).size > 1 ? 'Pick items of one server at a time.' : '');
  if (!picks.length || why) {
    opsSay(why || 'Pick a file or folder first.', true);
    return;
  }
  const server = serverOf(picks[0]);
  ops.clip = { server, op, items: picks.map((h) => ({ path: h.path, name: h.name, dir: !!h.dir })),
    keys: new Set(op === 'cut' ? picks.map((h) => `${server}|${h.path}`) : []) };
  renderClip();
  renderRows();
}

function clearClip() {
  if (!ops.clip) return;
  ops.clip = null;
  renderClip();
  renderRows();
}

// The footer's hint: "2 items ready to paste · Esc clears", the names and what Paste does on hover.
function renderClip() {
  const el = $('#clip');
  const c = ops.clip;
  el.hidden = !c;
  if (!c) {
    el.textContent = '';
    el.title = '';
    return;
  }
  const n = c.items.length;
  el.textContent = `${n === 1 ? '1 item' : `${fmtNum(n)} items`} ready to paste · Esc clears`;
  const names = c.items.slice(0, 10).map((i) => i.name).join(', ') + (n > 10 ? ` and ${fmtNum(n - 10)} more` : '');
  el.title = bidiVisible(`${c.op === 'cut' ? 'Cut' : 'Copied'} on ${c.server}: ${names}. Paste (Ctrl+V) in a folder of ${c.server} ` +
    `${c.op === 'cut' ? 'moves' : 'copies'} ${n === 1 ? 'it' : 'them'} there.`);
}

// ---- the footer's line: the change running, then its result ----

// An Undo showing (or waiting behind a change's result) keeps the rest of its time.
function liveAct(said, now) {
  return said && said.act && (said.from || 0) <= now && said.until > now ? said : null;
}

function setRunning(r) {
  const now = Date.now();
  const keep = liveAct(ops.over, now) || liveAct(ops.result, now);
  ops.over = keep ? { ...keep, queue: false } : null;
  ops.running = r;
  ops.result = null;
  renderOps();
}

function endRunning(token) {
  if (!ops.running || ops.running.token !== token) return;
  ops.running = null;
  const keep = liveAct(ops.over, Date.now());
  ops.over = keep ? { ...keep, queue: true } : null;
  renderOps();
}

// A result or refusal in the footer, for a while (`title`: more on hover). Anything said while a
// change or look runs (another change asked for meanwhile, a pin's "Unpinned tv · Undo") shows over
// its progress for a while, Cancel kept; the progress comes back after it (the browse bar's flash
// hides while the list refreshes). `act`: its own action beside it while it shows ({ label, run }:
// Unpin's Undo). A change that ends while an Undo shows says its result once the Undo has had its
// time.
function opsSay(text, bad = false, title = '', act = null) {
  const now = Date.now();
  if (ops.running) {
    ops.over = { text, bad, title, act, until: now + OPS_RESULT_MS, queue: false };
    renderOps();
    setTimeout(renderOps, OPS_RESULT_MS + 50);
    return;
  }
  const ms = bad ? OPS_ERROR_MS : OPS_RESULT_MS;
  const over = ops.over && ops.over.until > now ? ops.over : null;
  const from = over && over.queue ? over.until : now;
  if (over && over.queue) over.queue = false;
  else ops.over = null;
  ops.result = { text, bad, title, from, until: from + ms, act };
  renderOps();
  if (from > now) setTimeout(renderOps, from - now + 50);
  setTimeout(renderOps, from - now + ms + 50);
}

// "1.2 of 3.4 GiB": the bytes done in the unit of their total, as fmtSize writes it.
function fmtSizeOf(done, total, style = formats.size) {
  const s = sizeStyle(style);
  if (total < s.base) return `${done} of ${total} B`;
  let d = done / s.base, t = total / s.base, u = 0;
  while (fullStep(t, s.base) && u < s.units.length - 1) { d /= s.base; t /= s.base; ++u; }
  return `${d.toFixed(1)} of ${t.toFixed(1)} ${s.units[u]}`;
}

// What the change running says now: "Copying holiday to Main:/srv · 1.2 of 3.4 GiB", "Deleting
// 1,204 of 2,000 files".
function runningText(r) {
  const p = r.progress;
  if (r.op === 'delete' && p && p.totalFiles > 0) return `Deleting ${fmtNum(p.files)} of ${counted(p.totalFiles, 'file')}`;
  if (r.op === 'copy' && p && p.totalBytes > 0) return `${r.text} · ${fmtSizeOf(p.bytes, p.totalBytes)}`;
  if (r.op === 'copy' && p && p.totalFiles > 0) return `${r.text} · ${fmtNum(p.files)} of ${counted(p.totalFiles, 'file')}`;
  return `${r.text}…`;
}

function renderOps() {
  const el = $('#ops');
  const now = Date.now();
  const r = ops.running;
  const over = ops.over && ops.over.until > now ? ops.over : null;
  const res = !r && !over && ops.result && (ops.result.from || 0) <= now && ops.result.until > now ? ops.result : null;
  el.hidden = !r && !res && !over;
  el.classList.toggle('bad', over ? !!over.bad : !!res && !!res.bad);
  el.classList.toggle('running', !!r);
  $('#ops-cancel').hidden = !r;
  const act = over ? over.act : res && res.act;
  // The selection's Undo line keeps its words in a narrow window: the others give way first, and
  // below 900 px Save to too while it shows, as it does for an activity (app.css).
  el.classList.toggle('picks', !!act && !!act.picks);
  el.closest('footer').classList.toggle('saying', !!act && !!act.picks);
  $('#ops-act').hidden = !act;
  $('#ops-sep').hidden = !act;
  if (act && $('#ops-act').textContent !== act.label) $('#ops-act').textContent = act.label;
  const text = over ? over.text : r ? runningText(r) : res ? res.text : '';
  const shown = bidiVisible(text);
  if ($('#ops-text').textContent !== shown) $('#ops-text').textContent = shown;
  el.title = bidiVisible(over ? [over.text, r ? runningText(r) : over.title].filter(Boolean).join('\n')
    : r ? text : res ? [res.text, res.title].filter(Boolean).join('\n') : '');
}

// Cancel stops the change running. A paste's look is only a look: its answer is dropped at once
// (one crossing the Cancel then starts nothing) and nothing changed.
$('#ops-cancel').addEventListener('click', () => {
  const r = ops.running;
  if (!r) return;
  if (r.op === 'look') {
    dropAsk(r.token);
    endRunning(r.token);
    opsSay('Paste cancelled: nothing changed');
    return;
  }
  send({ type: 'filesCancel', token: r.token });
});
// The action the line shows now ({ label, run }), or null: as renderOps picks it.
function shownAct() {
  const now = Date.now();
  const over = ops.over && ops.over.until > now ? ops.over : null;
  const res = !ops.running && !over && ops.result && (ops.result.from || 0) <= now && ops.result.until > now ? ops.result : null;
  return (over ? over.act : res && res.act) || null;
}
// The selection's Undo leaves the focus in the list (SELECTION.md 3.6), so the arrows and Ctrl+Z go
// on there: also when it was on a button (Download) before; a field being typed in keeps it.
function focusListFromFooter() {
  if (!textField(document.activeElement)) $('#results').focus();
}
$('#ops-act').addEventListener('mousedown', (ev) => {
  const act = shownAct();
  if (!act || !act.picks) return;
  ev.preventDefault();
  focusListFromFooter();
});
// A result's action (Undo): once, while it shows.
$('#ops-act').addEventListener('click', (ev) => {
  const now = Date.now();
  const over = liveAct(ops.over, now);
  const said = over || (!ops.over || ops.over.until <= now ? liveAct(ops.result, now) : null);
  if (!said) return;
  // A double-click's second click would undo the Undo (the swap shows it again where the pointer
  // is): only a single click, or keys (detail 0), press the selection's Undo.
  if (said.act.picks && ev.detail > 1) return;
  // Pressed by keys, the selection's Undo hands the focus back to the list as it goes.
  if (said.act.picks && document.activeElement === ev.currentTarget) $('#results').focus();
  if (over) {
    ops.over = null;
    // A result waiting behind the Undo comes now, with its own time.
    const res = ops.result;
    if (res && res.from > now) {
      res.until -= res.from - now;
      res.from = now;
    }
  } else {
    ops.result = null;
  }
  renderOps();
  said.act.run();
});

function onFilesDone(msg) {
  const w = ops.waits.get(msg.token);
  if (!w) return;
  ops.waits.delete(msg.token);
  w.done(msg);
}

function onFilesProgress(msg) {
  const w = ops.waits.get(msg.token);
  if (w && w.progress) w.progress(msg);
  if (ops.running && ops.running.token === msg.token) {
    ops.running.progress = msg;
    renderOps();
  }
}

// A task's answers go to `done` (and `progress`); its token.
function filesAsk(msg, done, progress = null) {
  const token = ++ops.token;
  ops.waits.set(token, { done, progress });
  send({ ...msg, token });
  return token;
}

// A dialog's task no longer wanted: stopped, its answer dropped.
function dropAsk(token) {
  if (!token || !ops.waits.has(token)) return;
  ops.waits.delete(token);
  send({ type: 'filesCancel', token });
}

// ---- what a change did ----

// "1,204 files and 25 folders", "nothing".
function filesAndFolders(files, folders) {
  return [files ? counted(files, 'file') : '', folders ? counted(folders, 'folder') : ''].filter(Boolean).join(' and ') || 'nothing';
}

// The result of a move, copy or delete (`msg`: the backend's report) in a line: what it did, what
// it skipped or couldn't do with the first reason, why it ended early; every entry on hover.
function reportText(op, msg, job) {
  const done = filesAndFolders(msg.files, msg.folders);
  const to = job ? ` to ${serverPlace(job.server, job.dir)}` : '';
  let text;
  if (msg.error) {
    // A delete's says what went and what is left; a copy's or move's gets what it did first.
    text = op !== 'delete' && (msg.files || msg.folders) ? `${msg.error} (${done} ${op === 'copy' ? 'copied' : 'moved'} first)` : msg.error;
  } else if (msg.stopped) {
    const verb = { copy: 'Copy', move: 'Move', delete: 'Delete' }[op];
    const did = { copy: 'copied', move: 'moved', delete: 'deleted' }[op];
    text = `${verb} cancelled: ${done} ${did}${op === 'delete' && msg.left ? `, ${fmtNum(msg.left)} still there` : ''}`;
  } else if (op === 'delete') {
    text = `Deleted ${done}`;
  } else if (op === 'copy') {
    text = `Copied ${done}${msg.bytes ? ` (${fmtSize(msg.bytes)})` : ''}${to}`;
  } else {
    text = job && job.paths.length === 1 && msg.files + msg.folders === 1 ? `Moved ${job.clip.items[0].name}${to}` : `Moved ${done}${to}`;
  }
  const entries = msg.entries || [];
  const first = (state) => entries.find((e) => e.state === state);
  const said = (state, n) => {
    const e = first(state);
    return `; ${counted(n, 'item')} ${state}${e ? `: ${baseName(e.from)}: ${e.why}` : ''}`;
  };
  if (msg.skipped) text += said('skipped', msg.skipped);
  if (msg.failed) text += said('failed', msg.failed);
  const more = msg.skipped + msg.failed - entries.length;
  const title = entries.map((e) => `${e.from}: ${e.state}, ${e.why}`).join('\n') + (more > 0 ? `\n…and ${fmtNum(more)} more` : '');
  return { text, title, bad: !!msg.error || msg.failed > 0 };
}

// After a change on `server`: search results drop what went (`gone`, each with all below it) and
// show what was renamed (`renamed`: [from, to]) by its new name. Browse's own folder comes again
// from the backend (files_changed).
function afterChange(server, gone, renamed = []) {
  if (!state.browse.under) return;
  const at = (p, g) => p === g || p.startsWith(g.endsWith('/') ? g : `${g}/`);
  const before = state.results.length;
  state.results = state.results.filter((h) => serverOf(h) !== server || !gone.some((g) => at(h.path, g)));
  let changed = state.results.length !== before;
  for (const [from, to] of renamed) {
    for (const h of state.results) {
      if (serverOf(h) !== server || !at(h.path, from)) continue;
      h.path = to + h.path.slice(from.length);
      if (h.path === to) h.name = baseName(to);
      changed = true;
    }
    picksRenamed(server, from, to); // a picked row stays picked under its new name
  }
  if (!changed) return;
  state.filterTotal = state.results.length;
  refilter();
}

// ---- paste ----

// The clipboard into `dir` of `server` (`name`: the folder's, for the words): the names taken
// there looked at first; none, it goes at once (a name taken meanwhile is skipped); else the
// uploads' question, relabelled, starting on Skip.
function pasteInto(server, dir, name) {
  const p = pasteWhy(server);
  const why = (p && p.why) || opsBusyWhy();
  if (why) {
    opsSay(why, true);
    return;
  }
  const c = ops.clip;
  const job = { op: c.op === 'cut' ? 'move' : 'copy', server, dir, name, clip: c, paths: c.items.map((i) => i.path) };
  const token = filesAsk({ type: 'filesLook', server, op: job.op, paths: job.paths, dir }, (msg) => onPasteLook(job, msg));
  setRunning({ token, op: 'look', what: `Looking at ${itemsName(c.items)}`, text: `Looking at ${itemsName(c.items)} and ${name}` });
}

function onPasteLook(job, msg) {
  endRunning(msg.token);
  if (msg.stopped) {
    opsSay('Paste cancelled: nothing changed');
    return;
  }
  if (msg.error) {
    opsSay(msg.error, true);
    return;
  }
  const ex = msg.existing || { count: 0 };
  if (!ex.count) {
    startPaste(job, 'skip', []);
    return;
  }
  const c = clashState(ex, job.server, 'ask');
  c.paste = job.op;
  for (const f of ex.files || []) f.fromDir = job.clip.items.some((i) => i.dir && i.path === f.from);
  const verb = job.op === 'copy' ? 'Copy' : 'Move';
  const counts = msg.folders ? `${filesAndFolders(msg.files, 0)} in ${counted(msg.folders, 'folder')}` : filesAndFolders(msg.files, 0);
  showModal({
    title: `${verb} ${itemsName(job.clip.items)} to ${serverPlace(job.server, job.dir)}`,
    html: `<p>${esc(`${job.op === 'copy' ? 'Copying' : 'Moving'} ${counts}${job.op === 'copy' && msg.bytes ? `, ${fmtSize(msg.bytes)}` : ''}.`)} ` +
      `${esc(job.server)} has some of these names in ${esc(job.name)} already: choose what happens to them.</p>` + clashHtml(c),
    ok: verb,
    wide: true,
    onOk: () => startPaste(job, c.forAll, [...c.own].map(([i, choice]) => ({ from: ex.files[i].from, to: ex.files[i].to, choice }))),
    onCancel: () => opsSay('Paste cancelled: nothing changed'),
  });
  modal.clash = c;
}

function startPaste(job, choice, own) {
  const token = filesAsk({ type: 'filesPaste', server: job.server, op: job.op, paths: job.paths, dir: job.dir, choice, own },
    (msg) => onPasteDone(job, msg));
  const verb = job.op === 'copy' ? 'Copying' : 'Moving';
  setRunning({ token, op: job.op, what: `${verb} ${itemsName(job.clip.items)}`,
    text: `${verb} ${itemsName(job.clip.items)} to ${serverPlace(job.server, job.dir)}` });
}

function onPasteDone(job, msg) {
  endRunning(msg.token);
  if (msg.ok === undefined) { // refused before anything was looked at
    opsSay(msg.error, true);
    return;
  }
  const r = reportText(job.op, msg, job);
  if (job.op === 'move') {
    // Moved: what left its place goes from the results; a move that ran to its end empties the
    // clipboard (what it skipped stays where it was).
    afterChange(job.server, msg.moved || []);
    if (msg.ok && ops.clip === job.clip) clearClip();
  }
  opsSay(r.text, r.bad, r.title);
}

// ---- rename and new folder ----

// Why `name` can't be a file's or folder's name on the server, or '' (server_files::bad_name: '／'
// is a '/' there, '␀' a NUL, '．' a '.', unless quoted by ‛).
function badName(name) {
  const raw = name.replace(/‛./gu, 'q').replace(/／/g, '/').replace(/␀/g, '\0').replace(/．/g, '.');
  if (!name) return 'A name can’t be empty.';
  if (raw === '.' || raw === '..') return `“${raw}” can’t be a name.`;
  if (raw.includes('/')) return 'A name can’t hold a /.';
  if (raw.includes('\0')) return 'A name can’t hold a NUL character.';
  return '';
}

// The small dialog with a name box: bad names said as they are typed; OK (or Enter) sends
// `message(name)`; a name taken or a refusal keeps it open and says so; Esc cancels. `after(msg)`
// once the backend did it.
function nameDialog({ title, ok, value, select, message, after }) {
  const d = { token: 0 };
  showModal({
    title,
    ok,
    stay: true,
    html: '<div class="fo-name"><label for="fo-name">Name</label>' +
      '<input id="fo-name" type="text" spellcheck="false" autocomplete="off" aria-describedby="fo-why">' +
      '<div id="fo-why" class="fo-why" role="alert"></div></div>',
    onOk: () => {
      if (d.token) return; // its answer is on its way
      const name = $('#fo-name').value;
      const why = badName(name);
      if (why) {
        showNameWhy(why);
        return;
      }
      if (name === value && ok === 'Rename') { // the same name: nothing to do
        dropModal();
        return;
      }
      const busy = opsBusyWhy();
      if (busy) {
        showNameWhy(busy);
        return;
      }
      $('#modal-ok').disabled = true;
      $('#fo-name').disabled = true;
      d.token = filesAsk(message(name), (msg) => {
        d.token = 0;
        const mine = modal && modal.name === d;
        if (msg.ok) {
          if (mine) dropModal();
          after(msg);
          return;
        }
        if (!mine) {
          opsSay(msg.taken || msg.error, true);
          return;
        }
        $('#fo-name').disabled = false;
        showNameWhy(msg.taken || msg.error);
        $('#fo-name').focus();
        $('#fo-name').select();
      });
    },
    onCancel: () => { d.token = 0; },
  });
  modal.name = d;
  const input = $('#fo-name');
  input.value = value;
  input.focus();
  input.setSelectionRange(0, select);
  $('#modal-ok').disabled = !!badName(value);
}

function showNameWhy(why) {
  const el = $('#fo-why');
  if (!el) return;
  el.textContent = bidiVisible(why || '');
  $('#modal-ok').disabled = !!why;
}

$('#modal-body').addEventListener('input', (ev) => {
  if (ev.target.id !== 'fo-name') return;
  showNameWhy(badName(ev.target.value));
});
$('#modal-body').addEventListener('keydown', (ev) => {
  if (ev.target.id !== 'fo-name' || ev.key !== 'Enter') return;
  ev.preventDefault();
  if (!$('#modal-ok').disabled) $('#modal-ok').click();
});

function renameRow(h) {
  const why = changeWhy(h ? [h] : []) || opsBusyWhy();
  if (why) {
    opsSay(why, true);
    return;
  }
  const server = serverOf(h);
  const dot = h.dir ? -1 : h.name.lastIndexOf('.');
  nameDialog({
    title: `Rename ${h.name}`,
    ok: 'Rename',
    value: h.name,
    select: dot > 0 ? dot : h.name.length, // a file's name without its extension, as Explorer picks it
    message: (name) => ({ type: 'filesRename', server, path: h.path, name }),
    after: (msg) => {
      // The row's own path and name, before they change with it (search results rename their rows).
      const from = h.path;
      const was = h.name;
      afterChange(server, [], [[from, msg.path]]);
      const b = state.browse;
      if (!b.under && b.server === server) {
        // The row under its new name at once, a ticked one keeping its tick (L18); it gets the cursor
        // once the folder comes again, picked alone only with one pick or none (showFolder).
        const it = b.items.find((x) => x.path === from);
        if (it) Object.assign(it, { path: msg.path, name: baseName(msg.path) });
        picksRenamed(server, from, msg.path);
        showFolder({ keep: true });
        b.pendingSelect = msg.path;
      }
      if (ops.clip && ops.clip.server === server && ops.clip.items.some((i) => i.path === from)) clearClip();
      opsSay(`Renamed ${was} to ${baseName(msg.path)}`);
    },
  });
}

// A name for a new folder in the open folder no row has: "New folder", "New folder (2)", ...
function freeFolderName() {
  const taken = new Set(state.browse.items.map((it) => it.name));
  let name = 'New folder';
  for (let n = 2; taken.has(name); ++n) name = `New folder (${n})`;
  return name;
}

function newFolder() {
  const b = state.browse;
  const why = hereWhy() || opsBusyWhy();
  if (why) {
    opsSay(why, true);
    return;
  }
  const server = b.server;
  const dir = b.path;
  const name = freeFolderName();
  nameDialog({
    title: `New folder in ${browseHere()}`,
    ok: 'Create',
    value: name,
    select: name.length,
    message: (n) => ({ type: 'filesMkdir', server, dir, name: n }),
    after: (msg) => {
      const shown = state.browse;
      if (!shown.under && shown.server === server && shown.path === dir) shown.pendingSelect = msg.path;
      opsSay(`Made the folder ${baseName(msg.path)} in ${serverPlace(server, dir)}`);
    },
  });
}

// ---- delete ----

// The confirmation: what goes (files, folders, the total size, the first names), for good; a red
// Delete, the focus on Cancel. With folders, the backend counts them first (with Cancel), and
// refuses a path a transfer or Play uses before anything is asked.
function deleteRows(picks) {
  const why = changeWhy(picks) || opsBusyWhy();
  if (why) {
    opsSay(why, true);
    return;
  }
  const server = serverOf(picks[0]);
  // `pins`: Quick access's pins at or below what goes, which go with it (PINS.md decision 6).
  const d = { server, picks, counting: picks.some((h) => h.dir), counts: null, progress: null, error: '', token: 0,
    pins: pinsBelow(server, picks.map((h) => h.path)) };
  if (!d.counting) d.counts = { files: picks.length, folders: 0, links: 0, bytes: picks.reduce((n, h) => n + (h.size || 0), 0), unreadableCount: 0 };
  showModal({
    title: picks.length === 1 ? `Delete ${picks[0].name}?` : `Delete ${fmtNum(picks.length)} items?`,
    html: deleteHtml(d),
    ok: 'Delete',
    danger: true,
    onOk: () => startDelete(d),
    onCancel: () => dropAsk(d.token),
  });
  modal.del = d;
  $('#modal-ok').disabled = d.counting;
  if (!d.counting) return;
  d.token = filesAsk({ type: 'filesSize', server, paths: picks.map((h) => h.path), check: true }, (msg) => {
    d.token = 0;
    d.counting = false;
    if (msg.error) d.error = msg.error;
    else d.counts = msg;
    showDelete(d);
  }, (msg) => {
    d.progress = msg;
    showDelete(d);
  });
}

function showDelete(d) {
  if (!modal || modal.del !== d) return;
  $('#modal-body').innerHTML = deleteHtml(d);
  $('#modal-ok').disabled = d.counting || !!d.error || !d.counts || d.counts.unreadableCount > 0;
}

function deleteHtml(d) {
  const shown = d.picks.slice(0, OPS_SHOWN);
  let html = '<div class="fo-del">' +
    `<p>${esc(`From ${d.server}, for good: a server has no Recycle Bin to bring ${d.picks.length === 1 ? 'it' : 'them'} back from.`)}</p>` +
    '<ul class="up-what">' + shown.map((h) => `<li>${itemIcon(h.name, h.dir)}<span class="up-name">${esc(h.name)}${h.dir ? '/' : ''}</span>` +
      `<span class="muted">${h.dir ? '' : esc(fmtSize(h.size))}</span></li>`).join('');
  if (d.picks.length > OPS_SHOWN) html += `<li class="muted">…and ${fmtNum(d.picks.length - OPS_SHOWN)} more</li>`;
  html += '</ul>';
  if (d.pins.length) {
    html += `<p class="fo-pins">${esc(d.pins.length === 1 ? `${pinName(d.pins[0])} is in Quick access: its pin goes too.`
      : `${fmtNum(d.pins.length)} of these folders are in Quick access: their pins go too.`)}</p>`;
  }
  if (d.error) {
    html += `<p class="up-bad">${esc(d.error)}</p>`;
  } else if (d.counting) {
    const p = d.progress;
    html += `<p class="fo-counts muted"><span class="spinner"></span>Counting what is in ${d.picks.length === 1 ? 'the folder' : 'the folders'}…` +
      `${p && p.files ? ` ${esc(counted(p.files, 'file'))} so far` : ''}</p>`;
  } else {
    const c = d.counts;
    const parts = [c.files ? counted(c.files, 'file') : '', c.links ? counted(c.links, 'link') : '', c.folders ? counted(c.folders, 'folder') : '']
      .filter(Boolean);
    const what = parts.length > 1 ? `${parts.slice(0, -1).join(', ')} and ${parts[parts.length - 1]}` : parts[0] || 'nothing';
    html += `<p class="fo-counts"><b>${esc(what)}</b>${c.bytes ? ` · ${esc(fmtSize(c.bytes))}` : ''}</p>`;
    if (c.unreadableCount > 0) {
      html += `<p class="up-warn">${esc(`${counted(c.unreadableCount, 'folder')} below can’t be read, so nothing would be deleted: ` +
        `${(c.unreadable || [])[0] || ''}`)}</p>`;
    }
  }
  return `${html}</div>`;
}

function startDelete(d) {
  const busy = opsBusyWhy();
  if (busy) {
    opsSay(busy, true);
    return;
  }
  const paths = d.picks.map((h) => h.path);
  const token = filesAsk({ type: 'filesDelete', server: d.server, paths }, (msg) => {
    endRunning(msg.token);
    if (msg.ok === undefined) { // refused before anything was looked at
      opsSay(msg.error, true);
      return;
    }
    afterChange(d.server, msg.ok ? paths : []);
    if (ops.clip && ops.clip.server === d.server && ops.clip.items.some((i) => paths.includes(i.path))) clearClip();
    const r = reportText('delete', msg);
    // A delete that ran to its end unpinned what it deleted (the backend's "pins" shows it).
    if (msg.ok && d.pins.length) r.text += `; unpinned ${d.pins.length === 1 ? pinName(d.pins[0]) : counted(d.pins.length, 'folder')}`;
    opsSay(r.text, r.bad, r.title);
  });
  setRunning({ token, op: 'delete', what: `Deleting ${itemsName(d.picks)}`, text: `Deleting ${itemsName(d.picks)}` });
}

// ---- Properties ----

const KIND_WORD = { file: 'File', folder: 'Folder', link: 'Link', other: 'Other (a device, socket or pipe)' };

// "rwxr-xr-x" from a mode's permission bits (set-id and sticky as ls shows them).
function rwx(mode) {
  const letters = 'rwxrwxrwx';
  const s = [...letters].map((c, i) => (mode & (1 << (8 - i)) ? c : '-'));
  if (mode & 0o4000) s[2] = mode & 0o100 ? 's' : 'S';
  if (mode & 0o2000) s[5] = mode & 0o010 ? 's' : 'S';
  if (mode & 0o1000) s[8] = mode & 0o001 ? 't' : 'T';
  return s.join('');
}

function rowProps(h) {
  if (!h || h.server) return;
  showProps(serverOf(h), h.path, h.name);
}

// Why the open folder has no Properties, or ''.
function folderPropsWhy() {
  const b = state.browse;
  if (!b.server) return 'Open a folder of a server first.';
  if (b.under) return 'Search results aren’t a folder: close the search (Esc) first.';
  if (b.top && b.severalRoots && !b.uploadable) return 'This is the list of the server’s search roots, not a folder: open one of them first.';
  return '';
}

function folderProps() {
  const why = folderPropsWhy();
  if (why) {
    opsSay(why, true);
    return;
  }
  showProps(state.browse.server, state.browse.path, browseHere());
}

// The read-only dialog: name, where, type, size, times, permissions, owner and group, a link's
// target, the server's free space; a folder's size and a file's MD5 or SHA-256 on buttons, each
// with its progress and Cancel.
function showProps(server, path, name) {
  const p = { server, path, name, data: null, error: '', task: null, size: null, md5: null, sha256: null, token: 0 };
  showModal({ title: `Properties of ${name}`, html: propsHtml(p), ok: 'Close', cancel: null, onOk: () => endProps(p), onCancel: () => endProps(p) });
  modal.props = p;
  p.token = filesAsk({ type: 'filesProps', server, path }, (msg) => {
    p.token = 0;
    if (msg.error) p.error = msg.error;
    else p.data = msg;
    showPropsAgain(p);
  });
}

function endProps(p) {
  dropAsk(p.token);
  if (p.task) dropAsk(p.task.token);
}

function showPropsAgain(p) {
  if (!modal || modal.props !== p) return;
  const focused = document.activeElement && document.activeElement.dataset ? document.activeElement.dataset.act : '';
  $('#modal-body').innerHTML = propsHtml(p);
  const again = focused && $(`#modal-body [data-act="${focused}"]`);
  (again && !again.disabled ? again : $('#modal-ok')).focus();
}

function propsHtml(p) {
  const row = (label, value) => `<tr><th scope="row">${esc(label)}</th><td>${value}</td></tr>`;
  let html = '<table class="fo-props"><tbody>' + row('Name', `<span class="fo-text">${esc(p.name)}</span>`) +
    row('Where', `<span class="fo-text">${esc(serverPlace(p.server, p.path))}</span>`);
  if (p.error) return `${html}</tbody></table><p class="up-bad">${esc(p.error)}</p>`;
  const d = p.data;
  if (!d) return `${html}</tbody></table><p class="muted"><span class="spinner"></span>Looking at it on ${esc(p.server)}…</p>`;
  const t = d.target;
  const file = d.kind === 'file' || (d.kind === 'link' && t && t.kind === 'file');
  html += row('Type', esc(d.kind === 'link' ? `Link to ${t ? (t.kind === 'folder' ? 'a folder' : t.kind === 'file' ? 'a file' : 'something else') : 'nothing (its target is gone)'}`
    : KIND_WORD[d.kind] || d.kind));
  if (d.kind === 'link') html += row('Points to', `<span class="fo-text">${esc(d.link || '')}</span>`);
  const bytes = d.kind === 'link' ? t && t.size : d.size;
  if (file && bytes != null) html += row('Size', esc(`${fmtSize(bytes)} (${fmtNum(bytes)} bytes)`));
  if (d.kind === 'folder') html += row('Size', sizeCell(p));
  if (d.modified) html += row('Modified', esc(fmtDate(d.modified, true)));
  if (d.accessed) html += row('Accessed', esc(fmtDate(d.accessed, true)));
  if (d.mode != null) html += row('Permissions', `<code>${esc(rwx(d.mode))}</code> <span class="muted">${(d.mode & 0o7777).toString(8).padStart(3, '0')}</span>`);
  if (d.owner) html += row('Owner', esc(d.owner));
  if (d.group) html += row('Group', esc(d.group));
  if (file) html += row('Checksums', sumCell(p, 'md5', 'MD5') + sumCell(p, 'sha256', 'SHA-256'));
  if (d.free != null) html += row(`Free on ${p.server}`, esc(`${fmtSize(d.free)}${d.readOnly ? ' · read-only for this account' : ''}`));
  else if (d.readOnly) html += row(p.server, 'Read-only for this account');
  return `${html}</tbody></table>`;
}

// A folder's size: its button, its count running (with Cancel), or what it found.
function sizeCell(p) {
  const t = p.task;
  if (t && t.kind === 'size') {
    const pr = t.progress;
    return `<span class="spinner"></span>Counting…${pr && pr.files ? ` ${esc(counted(pr.files, 'file'))}, ${esc(fmtSize(pr.bytes))} so far` : ''} ` +
      '<button type="button" class="link" data-act="fo-cancel">Cancel</button>';
  }
  if (p.size && p.size.error) return `<span class="up-bad">${esc(p.size.error)}</span> <button type="button" data-act="fo-size">Folder size</button>`;
  if (p.size) {
    const s = p.size;
    const parts = [counted(s.files, 'file'), s.links ? counted(s.links, 'link') : '', counted(s.folders, 'folder')].filter(Boolean);
    return esc(`${fmtSize(s.bytes)} (${fmtNum(s.bytes)} bytes) · ${parts.join(', ')}`) +
      (s.unreadableCount ? `<br><span class="up-warn">${esc(`${counted(s.unreadableCount, 'folder')} couldn’t be read: not counted`)}</span>` : '');
  }
  return `<button type="button" data-act="fo-size"${p.task ? ' disabled' : ''}>Folder size</button>`;
}

// A file's sum on the server: its button, the server computing it (with Cancel), or the sum.
function sumCell(p, sum, label) {
  const t = p.task;
  if (t && t.kind === sum) {
    return `<div class="fo-sum"><span class="spinner"></span>${esc(label)}: computing on ${esc(p.server)}… ` +
      '<button type="button" class="link" data-act="fo-cancel">Cancel</button></div>';
  }
  const got = p[sum];
  if (got && got.hash) return `<div class="fo-sum">${esc(label)}: <code class="fo-hash">${esc(got.hash)}</code></div>`;
  return `<div class="fo-sum"><button type="button" data-act="fo-${sum}"${p.task ? ' disabled' : ''}>${esc(label)}</button>` +
    `${got && got.error ? ` <span class="up-bad">${esc(got.error)}</span>` : ''}</div>`;
}

$('#modal-body').addEventListener('click', (ev) => {
  const p = modal && modal.props;
  const btn = ev.target instanceof Element ? ev.target.closest('button[data-act^="fo-"]') : null;
  if (!p || !btn || btn.disabled) return;
  const act = btn.dataset.act;
  if (act === 'fo-cancel') {
    if (p.task) dropAsk(p.task.token);
    p.task = null;
    showPropsAgain(p);
    return;
  }
  if (p.task || !p.data) return;
  const kind = act.slice(3);
  if (kind === 'size') {
    const task = { kind, token: 0, progress: null };
    task.token = filesAsk({ type: 'filesSize', server: p.server, paths: [p.path] }, (msg) => {
      if (p.task === task) p.task = null;
      p.size = msg.error ? { error: msg.error } : msg;
      showPropsAgain(p);
    }, (msg) => {
      task.progress = msg;
      showPropsAgain(p);
    });
    p.task = task;
  } else if (kind === 'md5' || kind === 'sha256') {
    const d = p.data;
    const bytes = d.kind === 'link' ? d.target && d.target.size : d.size;
    const task = { kind, token: 0 };
    task.token = filesAsk({ type: 'filesHash', server: p.server, path: p.path, size: bytes || 0, sum: kind }, (msg) => {
      if (p.task === task) p.task = null;
      p[kind] = msg.error ? { error: msg.error } : { hash: msg.hash };
      showPropsAgain(p);
    });
    p.task = task;
  }
  showPropsAgain(p);
});

// ---- the keys (in the list only: never in a text field; the Downloads table and the recent
// searches keep their own Del) ----

// Explorer's keys for these in the list; whether one was taken.
function opsKey(ev) {
  const k = ev.key;
  const plain = !ev.ctrlKey && !ev.altKey && !ev.metaKey;
  const ctrl = ev.ctrlKey && !ev.altKey && !ev.metaKey;
  const b = state.browse;
  const picks = () => menuRows().filter((h) => !h.server);
  if (k === 'F2' && plain && !ev.shiftKey) {
    const p = picks();
    if (p.length > 1) opsSay('Rename one item at a time.', true);
    else renameRow(p[0]);
  } else if (k === 'Delete' && plain) {
    deleteRows(picks());
  } else if (ctrl && !ev.shiftKey && (k === 'x' || k === 'X')) {
    holdRows('cut', picks());
  } else if (ctrl && !ev.shiftKey && (k === 'c' || k === 'C')) {
    holdRows('copy', picks());
  } else if (ctrl && !ev.shiftKey && (k === 'v' || k === 'V')) {
    // Into the open folder, as in Explorer (a folder row's menu pastes into that folder).
    const here = hereWhy();
    if (here) opsSay(here, true);
    else pasteInto(b.server, b.path, browseHere());
  } else if (ctrl && ev.shiftKey && (k === 'n' || k === 'N')) {
    newFolder();
  } else if (k === 'Enter' && ev.altKey && !ev.ctrlKey && !ev.metaKey) {
    const p = picks();
    if (p.length > 1) opsSay('Properties shows one item at a time: pick one.', true);
    else if (p.length === 1) rowProps(p[0]);
    else folderProps();
  } else {
    return false;
  }
  return true;
}

// ---- downloads ---------------------------------------------------------------------------

// Each pick to its folder (SAVETO.md 3.7): with `to` (Download to…) or "This time" that folder,
// this once; else its save-to rule's (the page's twin: the backend decides for real); else Save to.
// A folder as Windows names it, for telling two downloads to one place: one kind of separator,
// none at the end, case ignored ("D:\Media\" and "d:/media" are one folder).
const placeKey = (dest) => dest.replace(/\//g, '\\').replace(/\\+$/, '').toLowerCase();

function download(hits, to = null) {
  if (!hits.length) return;
  const thisTime = !to && !!destField.once && destField.once.at === destPlace();
  const isOnce = !!to || thisTime;
  const once = to || (thisTime ? destField.once.folder.trim() : '');
  const saveTo = saveToNow();
  const folders = hits.map((h) => {
    if (isOnce) return once;
    const at = ruleOfPick(h);
    return at ? at.folder : null; // null: Save to
  });
  // A full path wherever one is used: Save to only when a pick goes there, "This time" always.
  if (isOnce || folders.includes(null)) {
    const dest = isOnce ? once : saveTo;
    if (!/^[a-zA-Z]:[\\/]|^\\\\[^\\]/.test(dest)) {
      showBanner(dest ? `“${dest}” is not a full folder path. Use something like C:\\Users\\you\\Downloads, or pick one with Choose.`
                      : 'Choose a folder to save to.');
      $('#dest').focus();
      return;
    }
  }
  showBanner('');
  // Skip anything already waiting or running for the same place, and two downloads into the same
  // file (the same name from two servers under All servers, or into one rule's folder): they would
  // write it at once. Each pick by its own folder: two of one name going to two folders are fine.
  const active = state.queue.filter((q) => ['queued', 'running', 'paused'].includes(q.status));
  const busy = new Set(active.map((q) => `${q.remote}|${q.path}|${placeKey(q.dest)}`));
  const targets = new Set(active.map((q) => `${placeKey(q.dest)}|${q.name.toLowerCase()}`));
  const clashes = [];
  let savedTo = false; // a pick queued here goes to Save to
  // Each hit goes to its own server's queue (they differ under All servers).
  const groups = new Map();
  hits.forEach((h, k) => {
    const folder = placeKey(folders[k] ?? saveTo);
    if (busy.has(`${h.remote}|${h.path}|${folder}`)) return;
    const target = `${folder}|${h.name.toLowerCase()}`;
    if (targets.has(target)) { clashes.push(h.name); return; }
    targets.add(target);
    if (folders[k] === null) savedTo = true;
    // Folders and files mix: each goes as its own kind of download.
    const mode = h.dir ? 'folder' : 'file';
    const key = `${h.remote}|${mode}`;
    if (!groups.has(key)) groups.set(key, { remote: h.remote, mode, items: [] });
    groups.get(key).items.push({ path: h.path, name: h.name, size: h.size, modified: h.modified });
  });
  if (clashes.length) {
    showBanner(`Not downloaded again into the same folder: ${clashes.join(', ')}. ` +
      'A download to that name is already in the queue; pick another folder for the other copy.');
  }
  if (!groups.size) return;
  // One request: the backend gives each pick its folder (a save-to rule's, else Save to) from its own
  // rules and checks the free space for all of it, per drive (see onSpaceShort). Download to… and
  // "This time" go to their folder this once (`once`); otherwise Save to is remembered for the
  // picker's choice, a server or All servers ('*', never each pick's server), when a pick goes to it
  // (`rememberAs`, SAVETO.md 3.7, 3.10): a Download that goes only by rules changes no Save to.
  lastDownload = { dest: isOnce ? once : saveTo, once: isOnce, ...(savedTo ? { rememberAs: state.remote } : {}), groups: [...groups.values()] };
  send({ type: 'enqueue', ...lastDownload });
  if (state.remote === ALL) send({ type: 'prefs', remote: ALL }); // stay on All servers next time
  if (thisTime) clearThisTime(false); // a Download uses it up
}

let lastDownload = null; // the last Download, to send again with "Download anyway" or the existing-file answer

// The selection won't fit on its drive (with what downloads already queued there still need):
// nothing was queued; "Download anyway" queues it without the check. Picks going to folders on
// several drives (save-to rules, SAVETO.md 3.7): every drive short of space, a line each
// (`drives`: [{ drive, need, queued, free, partial }]); one is said as before rules.
function onSpaceShort(msg) {
  const d = lastDownload;
  if (!d) return;
  const many = d.groups.reduce((n, g) => n + g.items.length, 0) > 1;
  const later = '<p class="muted">Free some space first, or download anyway if you’ll make room before it’s needed.</p>';
  const onOk = () => send({ type: 'enqueue', ...d, force: true });
  // In the drives' order (C: before Y:), not the picks' the backend lists them in.
  const drives = Array.isArray(msg.drives) && msg.drives.length > 1
    ? [...msg.drives].sort((a, b) => String(a.drive).localeCompare(String(b.drive), undefined, { sensitivity: 'base' })) : null;
  if (drives) {
    const names = drives.map((x) => x.drive);
    const all = `${names.slice(0, -1).join(', ')} and ${names[names.length - 1]}`;
    const line = (x) => `<li>${esc(x.drive)} has ${esc(fmtSize(x.free))} free; ${many ? 'they need' : 'it needs'} about ` +
      `${esc(fmtSize(x.need))}${x.partial ? ' (at least)' : ''} there` +
      `${x.queued > 0 ? `, and downloads already queued there still need ${esc(fmtSize(x.queued))}` : ''}.</li>`;
    const atLeast = drives.some((x) => x.partial) ? '<p class="muted">At least: the file list doesn’t hold all of a folder.</p>' : '';
    showModal({
      title: `Not enough space on ${all}`,
      html: `<p>${many ? 'These downloads need' : 'This download needs'} more space than ${esc(all)} have free:</p>` +
        `<ul class="space-drives">${drives.map(line).join('')}</ul>${atLeast}${later}`,
      ok: 'Download anyway',
      onOk,
    });
    return;
  }
  const queued = msg.queued > 0 ? `, and downloads already queued there still need ${fmtSize(msg.queued)}` : '';
  const atLeast = msg.partial ? ' (at least: the file list doesn’t hold all of a folder)' : '';
  showModal({
    title: `Not enough space on ${msg.drive}`,
    html: `<p>${many ? 'These downloads need' : 'This download needs'}` +
      ` about ${esc(fmtSize(msg.need))}${esc(atLeast)}${esc(queued)}. ${esc(msg.drive)} has ${esc(fmtSize(msg.free))} free.</p>${later}`,
    ok: 'Download anyway',
    onOk,
  });
}

// Different files already where a download goes (another size, or older than the server's):
// replace them, keep both (the new one as "name (2).ext"), or skip them and keep yours.
// `ask`: {count, files: [{name, size, modified, mineSize, mineModified, folder?}]}; `folder` when the
// picks go to several folders (save-to rules, SAVETO.md 3.7), dimmed under the name.
function existingDialog(ask, onChoice) {
  const when = (sec) => (fmtDate(sec) ? ` · ${esc(fmtDate(sec))}` : '');
  const where = (f) => (f.folder ? `<span class="ex-folder">in ${esc(f.folder)}</span>` : '');
  const rows = ask.files.map((f) => `<tr><td>${esc(f.name)}${where(f)}</td><td>${esc(fmtSize(f.mineSize))}${when(f.mineModified)}</td>` +
    `<td>${esc(fmtSize(f.size))}${when(f.modified)}</td></tr>`).join('');
  const more = ask.count > ask.files.length ? `<p class="muted">…and ${ask.count - ask.files.length} more.</p>` : '';
  const one = ask.count === 1;
  const folders = ask.files.some((f) => f.folder);
  showModal({
    title: one && ask.files.length ? `“${ask.files[0].name}” is already there` : `${ask.count} files are already there`,
    html: `<p>${one ? 'A different file of that name is' : 'Different files of those names are'} already ${folders ? 'there' : 'in the folder'}:</p>` +
      `<table class="existing"><tr><th></th><th>Yours</th><th>The server’s</th></tr>${rows}</table>${more}` +
      `<p class="muted">Keep both saves the new ${one ? 'one' : 'ones'} as “name (2)”. Skip keeps yours and doesn’t download ${one ? 'it' : 'them'}.</p>`,
    ok: 'Replace',
    danger: true,
    onOk: () => onChoice('replace'),
    extra: [{ label: 'Skip', act: () => onChoice('skip') }, { label: 'Keep both', act: () => onChoice('both') }],
  });
}

// Nothing was queued: files are already there. The answer sends the same Download again.
function onExisting(msg) {
  const d = lastDownload;
  if (!d) return;
  existingDialog(msg.ask, (choice) => {
    d.existing = choice;
    send({ type: 'enqueue', ...d });
  });
}

// Resume; a download waiting with that question asks it first, an upload its own (upLateDialog), and
// a When done Move paused with the question about the name taken in its folder asks that.
function resumeItem(q) {
  if (q.ask && isUp(q)) upLateDialog(q);
  else if (q.ask) existingDialog(q.ask, (choice) => send({ type: 'resolveExisting', id: q.id, choice }));
  else if (moveAsks(q)) moveExistingDialog(q);
  else send({ type: 'resumeItem', id: q.id });
}

// ---- the Downloads table (DOWNLOADS-UI.md 5): a header row over a virtual body ---------------
//
// A row per download, its message rows under it (5.5) and, under an open folder, every one of its
// files, which stay when they are done (decision 2): they come by subscription (6.3), once in full
// ("files", in chunks) and then the rows that changed ("fileDelta"), into a store of columns per
// folder. Every row is 28 px. Only the rows in view, and 10 more each side, have an element, from
// a pool reused as the list scrolls. Columns have fixed widths and numbers fixed formats, and a
// cell is written only when its value changes: nothing moves while downloading, and a button under
// the mouse stays the same button.

const DL_POOL = 150; // row elements at most
const DL_OVER = 10;  // rows drawn beyond the view on each side
// The columns in CSS px, as app.css's .downloads --w-* (keep in sync), with .dl-grid's gap and its
// padding each side. Narrow panels hide ETA, then Speed, then Priority, then go compact (5.2):
// steps 0-3 by the body's width alone, never the data, so the layout can't flicker as values
// change. Compact columns need 604 px, which the smallest window's panel has.
const DL_W = { handle: 44, name: 160, status: 180, progress: 112, size: 156, speed: 84, eta: 64, priority: 84, actions: 132 };
const DL_GAP = 8;
const DL_PAD = 8;
const DL_HIDES = [[], ['eta'], ['eta', 'speed'], ['eta', 'speed', 'priority']];
const DL_NEED = DL_HIDES.map((hide) => {
  const shown = Object.entries(DL_W).filter(([k]) => !hide.includes(k)).map(([, px]) => px);
  return 2 * DL_PAD + shown.reduce((a, b) => a + b, 0) + DL_GAP * (shown.length - 1);
});
const DL_COMPACT = DL_HIDES.length; // the last step
const DL_HEAD_NARROW = 900;         // px of panel: the head's summary moves into the title's tooltip
const DL_HEAD_MID = 1000;           // px of panel: Go to running says Running

// The status words (5.3); a running upload's is Uploading (UPLOADS.md 5.10).
const DL_WORD = { queued: 'Queued', running: 'Downloading', paused: 'Paused', done: 'Done', failed: 'Failed',
  cancelled: 'Cancelled', skipped: 'Skipped', uploading: 'Uploading' };
const PHASE_WORD = { listing: 'Listing', checking: 'Checking', verifying: 'Verifying' };
const PHASE_TIP = { listing: 'Listing the folder on the server', verifying: 'Verifying against the server’s checksums',
  checking: 'Checking the files already here and the free space' };
const UP_PHASE_TIP = { listing: 'Listing your folder', verifying: 'Verifying against the server’s checksums',
  checking: 'Looking at the folder on the server: the files already there' };
// An upload's row (UPLOADS.md 5.10): "↑ name → Server:/folder" in the same table.
const isUp = (q) => q.dir === 'up';
const PRIORITIES = [['high', 'High'], ['normal', 'Normal'], ['low', 'Low']];
const prioLabel = (p) => (PRIORITIES.find(([k]) => k === p) || PRIORITIES[1])[1];
const UNFINISHED = ['queued', 'running', 'paused', 'failed']; // what Cancel, the priority and the moves apply to
const startedBytes = (q) => UNFINISHED.includes(q.status) && q.bytes > 0;

// The action slots' icons, shown instead of the words in compact columns.
const slotSvg = (body, stroke) => `<svg viewBox="0 0 16 16" aria-hidden="true"${stroke
  ? ' fill="none" stroke="currentColor" stroke-width="1.6" stroke-linecap="round" stroke-linejoin="round"'
  : ' fill="currentColor"'}>${body}</svg>`;
const SLOT_ICONS = {
  pause: slotSvg('<path d="M4.5 3h2.5v10H4.5zM9 3h2.5v10H9z"/>'),
  resume: slotSvg('<path d="M5 2.8v10.4L13 8z"/>'),
  retry: slotSvg('<path d="M12.8 8.6a4.8 4.8 0 1 1-1.4-4"/><path d="M12 1.8v3h-3"/>', true),
  cancel: slotSvg('<path d="M4 4l8 8M12 4l-8 8"/>', true),
  show: slotSvg('<path d="M1.8 4.2c0-.7.5-1.2 1.2-1.2h3l1.4 1.4H13c.7 0 1.2.5 1.2 1.2v6.2c0 .7-.5 1.2-1.2 1.2H3c-.7 0-1.2-.5-1.2-1.2z"/>', true),
  skip: slotSvg('<path d="M3 3v10l7-5z"/><path d="M11 3h2v10h-2z"/>'),
  stopretry: slotSvg('<rect x="4" y="4" width="8" height="8" rx="1"/>'),
};

// The fixed formats (5.1): sizes with 1 decimal, a whole percent rounded down (99.6 shows 99%),
// a speed, and a time left as a clock.
function fmtSizePair(done, total) { return `${fmtSize(done)} / ${fmtSize(total)}`; }
// A file count that fits the Status cell's fixed 74 px: from 100,000 in thousands, rounded down so
// the done side never reaches the total early. The tooltip has the exact numbers.
function fmtCount(n) { return n < 100000 ? String(n) : `${Math.floor(n / 1000)}k`; }
function fmtPct(done, total) { return `${Math.min(100, Math.floor((100 * done) / total))}%`; }
function fmtSpeed(bytesPerSec) { return `${fmtSize(Math.round(bytesPerSec))}/s`; }
function fmtClock(sec) {
  if (sec == null || !isFinite(sec) || sec < 0) return '';
  sec = Math.round(sec);
  if (sec >= 100 * 3600) return '>99 h';
  const h = Math.floor(sec / 3600);
  const m = Math.floor(sec / 60) % 60;
  return h ? `${h}:${pad2(m)}:${pad2(sec % 60)}` : `${m}:${pad2(sec % 60)}`;
}

// The rows (rebuilt only when their structure changes), the elements showing them, the narrow
// step, the selection (downloads by row key, or files of one folder by index), the keyboard's
// cursor, a drag by the ≡ handle and the column widths dragged by hand.
//
// The rows are entries (dl.top): a download, a message row, or an open folder's files as one block
// that stands for the rows of its store's view, so a 177,000-file folder makes no row objects until
// they show (dlRow). Row keys: 'd<id>' a download, 'm<id>:<what>' a message row, 'f<id>:<index>'
// a file, by its index in the folder's listing (stable, also across restarts).
const dl = {
  top: [],               // { kind: 'dl' | 'msg' | 'block', key, id, what, sub, scope, n }
  starts: [],            // each entry's first row
  n: 0,                  // rows in all
  topIndex: new Map(),   // a download or message row's key -> its entry
  blockAt: new Map(),    // folder id -> its block's entry
  shape: '',             // the entries' keys and the blocks' views: a new one means the structure changed
  byId: new Map(),       // download id -> its item in state.queue
  stores: new Map(),     // folder id -> its files (newStore), while it is open
  watching: new Set(),   // folders whose files the backend sends (watchFiles)
  pool: [],              // every row element made
  bound: new Map(),      // row key -> the element showing it
  step: 0,
  need: DL_NEED,         // the panel width each step needs, with the widths below
  frame: 0,
  filesFrame: 0,         // a frame asked for by "fileDelta"
  sel: new Set(),        // downloads' keys (a message row stands for its download)
  fsel: null,            // or files of one folder: { id, on: Uint8Array by index }
  anchor: '',
  // The selection before the last step that took two or more rows at once, for Ctrl+Z and the
  // head's Undo (SELECTION.md 3.11): dlSnap's { sel, fsel, anchor, cursor }, or null.
  dropped: null,
  // A plain left press on a row, for the double-click its next press may make: { key, before, count }.
  press: null,
  // The cursor row's key ('' before the first click or key), and its download and index, where
  // it goes when its row goes (a folded folder's file goes to the folder).
  cursor: '',
  cursorId: 0,
  cursorAt: 0,
  drag: null,
  follow: null,          // a download moved from the menu or the keys: { id, order } until it moved
  widths: {},            // column -> px dragged by hand (gui.json downloads.widths); absent: DL_W
  resize: null,          // while a title's edge is dragged
  keyAt: 0,              // when the table last had a key (performance.now())
  show: 'all',           // the filter, for the session: 'all', 'unfinished', 'failed', 'downloads' or 'uploads'
  lastRun: -1,           // the row 'Go to running' went to, and where the body was scrolled then
  lastRunTop: -1,
  goPending: 0,          // a folder 'Go to running' opened: the jump comes with its files
  // The first row in view at the last paint (its entry's key, its download's, its row in the entry,
  // its index, and how far the body is scrolled into it): rows coming or going above it don't
  // move it (dlKeepView).
  viewKey: '',
  viewDl: '',
  viewPos: 0,
  viewAt: 0,
  viewOff: 0,
  moving: null,          // a download the user moved: { id, order } until the new order came
};
const folderOpen = new Map(); // folder id -> expanded, as the user toggled it in this window

// A row as the selection counts it: a message row stands for its download; and its level, which a
// selection keeps to: downloads ('d'), or the files of one folder.
const selKey = (r) => (r.kind === 'msg' ? `d${r.id}` : r.key);
const scopeOf = (r) => (r.kind === 'file' ? r.scope : 'd');

// Whether a key press is Ctrl's letter `c` (lower case) for the lists' Ctrl+A and Ctrl+Z. With a
// non-Latin layout (Georgian, Russian) Chromium reports the layout's own letter in `key`, so the key's
// place (`code`) stands in then; a Latin layout (AZERTY, Dvorak) keeps its own letter.
function ctrlLetter(ev, c) {
  return ev.key.toLowerCase() === c || (ev.code === `Key${c.toUpperCase()}` && !/^[a-z]$/i.test(ev.key));
}

// The table keeps the keyboard focus (one Tab stop, 5.8): a row's button never holds it.
function dlFocus() { $('#queue').focus({ preventScroll: true }); }

// Open while the folder is active, folded when it is finished, unless the user toggled it (kept in
// queue.json: 'expanded').
function folderIsOpen(q) {
  if (folderOpen.has(q.id)) return folderOpen.get(q.id);
  return typeof q.expanded === 'boolean' ? q.expanded : !['done', 'cancelled'].includes(q.status);
}

// ---- a folder's files (6.1, 6.3) ----------------------------------------------------------------
//
// A store of columns by the file's index: typed arrays for the numbers, arrays for the names, maps
// for what few files have (a local name, an error). `view` holds the indices shown, in order (the
// filter, then the sort), `pos` each index's place in it (-1: not shown).

// folder::State's order, as "files" and "fileDelta" send it, then 'waiting': a big file that has
// its place but waits for the folder's small files, which hold the connections (queue_view.hpp
// held_code). The folder counts it as queued.
const FILE_STATES = ['queued', 'running', 'paused', 'done', 'failed', 'skipped', 'waiting'];
const FS = { queued: 0, running: 1, paused: 2, done: 3, failed: 4, skipped: 5, waiting: 6 };
const WAIT_WHY = 'Waits for the folder’s small files: they use its connections; big files follow';
const PRIORITY_OF_WEIGHT = { 4: 'high', 2: 'normal', 1: 'low' };
const WEIGHT_OF_PRIORITY = { high: 4, normal: 2, low: 1 };
// Above this many files a folder is sorted by a live column (Status, Progress, Speed, ETA) only
// when its title is clicked: its arrow is hollow, "the order from your click" (5.6).
const DL_LIVE_FILES = 5000;
const DL_LIVE_COLS = new Set(['status', 'progress', 'speed', 'eta', 'priority']);

function newStore(id, gen, total) {
  return {
    id, gen, total, loaded: 0,
    path: new Array(total), local: new Map(), named: new Set(), errors: new Map(),
    size: new Float64Array(total), bytes: new Float64Array(total),
    speed: new Float32Array(total), eta: new Float32Array(total).fill(NaN),
    status: new Uint8Array(total), prio: new Uint8Array(total).fill(2), verified: new Uint8Array(total),
    mixed: false,          // priorities differ: the default order isn't the folder order
    mixedChanged: false,   // a priority changed since the view was made
    keys: null,            // lowercased paths, made for the first sort by name
    order: null,           // every file in the order of the sort (the view before the filter)
    view: new Int32Array(0), pos: new Int32Array(total).fill(-1), viewVer: 0,
    at: 0,                 // when the view last changed from the data
    changed: false,        // data came since the view was last made
  };
}

// File `i` as one object, for a row's cells and tooltips.
function fileOf(st, i) {
  return {
    path: st.path[i] || '', local: st.local.get(i) || '', named: st.named.has(i), status: FILE_STATES[st.status[i]] || 'queued',
    bytes: st.bytes[i], size: st.size[i], speed: st.speed[i], eta: Number.isNaN(st.eta[i]) ? null : st.eta[i],
    error: st.errors.get(i) || '', verified: !!st.verified[i], priority: PRIORITY_OF_WEIGHT[st.prio[i]] || 'normal',
  };
}

// A file's size: as listed, or once done as fetched (its bytes).
const fileSize = (st, i) => (st.status[i] === FS.done ? st.bytes[i] || st.size[i] : st.size[i]);

// The filter (decision 2): what a download or a file must be to show. Unfinished is what still
// comes (queued, running, paused, failed), and a When done Move waiting, moving or paused; Failed the
// failed ones, folders with failed files and downloads Not moved (AFTER-DOWNLOAD.md section 9);
// Downloads and Uploads one direction (UPLOADS.md 5.10), every file of its folders.
function dlMatches(q) {
  if (dl.show === 'all') return true;
  if (dl.show === 'downloads') return !isUp(q);
  if (dl.show === 'uploads') return isUp(q);
  if (dl.show === 'failed') {
    return q.status === 'failed' || !!(q.files && q.files.failed > 0) || notMovedShown(q);
  }
  return UNFINISHED.includes(q.status) || moveCancels(q);
}
function fileMatches(st, i) {
  if (dl.show === 'all' || dl.show === 'downloads' || dl.show === 'uploads') return true;
  const s = st.status[i];
  return dl.show === 'failed' ? s === FS.failed : s !== FS.done && s !== FS.skipped;
}

// What file `i` sorts by on `key`, as its row shows it; NaN when it shows none (those go last both
// ways). Status by the file's own state.
const FILE_RANK = [1, 0, 2, 6, 3, 5, 0.5]; // by FILE_STATES: running first, as DL_STATUS_RANK; waiting next
function fileSortValue(st, i, key) {
  const s = st.status[i];
  switch (key) {
    case 'status': return FILE_RANK[s];
    case 'progress':
      if (s === FS.done) return 1;
      return st.size[i] > 0 ? Math.min(1, st.bytes[i] / st.size[i]) : NaN;
    case 'size': { const n = fileSize(st, i); return n > 0 ? n : NaN; }
    case 'speed': return s === FS.running && st.speed[i] > 0 ? st.speed[i] : NaN;
    case 'eta': return s === FS.running && st.eta[i] >= 0 ? st.eta[i] : NaN;
    case 'priority': return s === FS.done || s === FS.skipped ? NaN : st.prio[i];
    default: return NaN;
  }
}

// The loaded files in order: the default order is the start order (priority first, then folder
// order); a sort keeps ties in it. Names compare naturally on keys made once per file. While the
// list still comes (`sorted` false) the default order: sorting 177,000 rows at every chunk would
// take far longer than the list.
function fileOrder(st, sorted = true) {
  const n = st.loaded;
  let order = new Array(n);
  for (let i = 0; i < n; ++i) order[i] = i;
  if (st.mixed) order.sort((a, b) => st.prio[b] - st.prio[a] || a - b);
  const key = dlSort.key;
  if (!key || !sorted) return order;
  const rank = new Int32Array(n);
  order.forEach((i, k) => { rank[i] = k; });
  const desc = dlSort.dir === 'desc';
  if (key === 'name') {
    if (!st.keys || st.keys.length < n) st.keys = Array.from({ length: n }, (_, i) => asciiLower(st.path[i] || ''));
    const keys = st.keys;
    order = order.sort((a, b) => {
      const c = naturalCompare(st.path[a], st.path[b], keys[a], keys[b]);
      return c ? (desc ? -c : c) : rank[a] - rank[b];
    });
    return order;
  }
  const v = new Float64Array(n);
  for (let i = 0; i < n; ++i) v[i] = fileSortValue(st, i, key);
  return order.sort((a, b) => {
    const x = v[a];
    const y = v[b];
    const xn = Number.isNaN(x);
    const yn = Number.isNaN(y);
    if (xn || yn) return xn === yn ? rank[a] - rank[b] : xn ? 1 : -1;
    const c = x - y;
    return c ? (desc ? -c : c) : rank[a] - rank[b];
  });
}

// The view from `order`: the files that pass the filter, and each index's place.
function setFileView(st, order) {
  const view = new Int32Array(order.length);
  let k = 0;
  for (const i of order) if (fileMatches(st, i)) view[k++] = i;
  const next = view.subarray(0, k);
  if (next.length === st.view.length && next.every((i, p) => st.view[p] === i)) return false;
  st.pos.fill(-1);
  next.forEach((i, p) => { st.pos[i] = p; });
  st.view = next;
  st.viewVer++;
  return true;
}

// The view again: at once for a click, the filter, rows arriving (`force`); from changed data (a
// live sort, rows leaving under the filter) at most once a second and not while dlResortHeld, as
// the downloads (5.6). A folder of more than DL_LIVE_FILES files keeps the order of the click and
// only lets rows leave. Returns whether the rows changed.
const liveSort = (st) => !!dlSort.key && DL_LIVE_COLS.has(dlSort.key) && st.total <= DL_LIVE_FILES;

function updateFileView(st, force) {
  const now = performance.now();
  if (!force) {
    if (!st.changed) return false;
    if (!liveSort(st) && dl.show === 'all' && !st.mixedChanged) { st.changed = false; return false; }
    const wait = st.at + DL_RESORT_MS - now;
    if (wait > 0 || dlResortHeld()) {
      setDlPending(dlSort.pendingDl);
      dlRecheckIn(Math.max(wait, 250));
      return false;
    }
  }
  const complete = st.loaded >= st.total;
  if (force || !st.order || !complete || liveSort(st) || st.mixedChanged) st.order = fileOrder(st, complete);
  // else the click's order stays (a big folder): only the filter moves rows
  st.changed = false;
  st.mixedChanged = false;
  st.at = now;
  return setFileView(st, st.order);
}

// Whether a file view waits for its second or for the pointer (the title's dot).
const filesPending = () => [...dl.stores.values()].some((st) => st.changed && st.order &&
  (liveSort(st) || dl.show !== 'all' || st.mixedChanged));

// The backend's 'files': a chunk of a folder's rows, [path, size, status, bytes, priority, local,
// error, verified, named], the first from 0. A chunk not following the last asks for all again.
function onFiles(msg) {
  if (!dl.watching.has(msg.id)) return; // folded since
  let st = dl.stores.get(msg.id);
  if (msg.from === 0) {
    st = newStore(msg.id, msg.gen, msg.total);
    dl.stores.set(msg.id, st);
    if (dl.fsel && dl.fsel.id === msg.id) dl.fsel = null;
    // Files a drop took from an older listing can't come back: their Undo goes (SELECTION.md 3.11).
    const d = dl.dropped;
    if (d && d.fsel && d.fsel.id === msg.id && d.fsel.gen !== msg.gen) {
      dl.dropped = null;
      dlUndoNoteGone();
    }
    renderDlSortHead(); // a big folder: the arrow of a live sort goes hollow
  } else if (!st || st.gen !== msg.gen || st.loaded !== msg.from) {
    send({ type: 'watchFiles', id: msg.id });
    return;
  }
  const rows = msg.rows;
  for (let k = 0; k < rows.length; ++k) {
    const r = rows[k];
    const i = msg.from + k;
    if (i >= st.total) break;
    st.path[i] = r[0];
    st.size[i] = r[1];
    st.status[i] = r[2];
    st.bytes[i] = r[3];
    st.prio[i] = r[4];
    if (r[4] !== 2) st.mixed = true;
    if (r[5] != null) st.local.set(i, r[5]);
    if (r[6] != null) st.errors.set(i, r[6]);
    if (r[7]) st.verified[i] = 1;
    if (r[8]) st.named.add(i);
  }
  st.loaded = Math.min(st.total, msg.from + rows.length);
  st.keys = null;
  updateFileView(st, true);
  buildDlRows();
  renderDlBody();
  if (dl.goPending === msg.id && st.loaded === st.total) { dl.goPending = 0; goToRunning(); }
}

// The backend's 'fileDelta': the rows that changed since the last flush, [index, status, bytes,
// speed, eta, priority, error, verified]. Drawn in the next frame, with the others of this flush.
function onFileDelta(msg) {
  const st = dl.stores.get(msg.id);
  if (!st || st.gen !== msg.gen) return; // another generation: its 'files' come
  for (const r of msg.rows) {
    const i = r[0];
    if (!(i >= 0 && i < st.total)) continue;
    st.status[i] = r[1];
    st.bytes[i] = r[2];
    st.speed[i] = r[3];
    st.eta[i] = r[4] == null ? NaN : r[4];
    if (st.prio[i] !== r[5]) {
      st.prio[i] = r[5];
      st.mixed = true;
      st.mixedChanged = true;
    }
    if (r[6] != null) st.errors.set(i, r[6]); else st.errors.delete(i);
    st.verified[i] = r[7] ? 1 : 0;
  }
  st.changed = true;
  if (!dl.filesFrame) dl.filesFrame = requestAnimationFrame(refreshFiles);
}

// Changed data in the stores: the views that follow it, and the rows in view.
function refreshFiles() {
  dl.filesFrame = 0;
  let moved = false;
  for (const st of dl.stores.values()) moved = updateFileView(st, false) || moved;
  if (moved) buildDlRows();
  if (!filesPending() && !dlSort.pendingDl) setDlPending(false);
  renderDlBody();
}

// The backend sends the files of each open, listed folder (watchFiles), and stops for a folded one
// (unwatchFiles), whose store goes: a 177,000-file folder holds tens of MB.
function syncWatches() {
  for (const q of state.queue) {
    if (!q.files || !folderIsOpen(q) || dl.watching.has(q.id)) continue;
    dl.watching.add(q.id);
    send({ type: 'watchFiles', id: q.id });
  }
  for (const id of [...dl.watching]) {
    const q = dl.byId.get(id);
    if (q && q.files && folderIsOpen(q)) continue;
    dl.watching.delete(id);
    if (dl.stores.delete(id)) renderDlSortHead();
    if (dl.fsel && dl.fsel.id === id) dl.fsel = null;
    if (q) send({ type: 'unwatchFiles', id });
  }
}

// The message rows under a download (5.5): what needs the user, ellipsized, in full in the
// tooltip. Plain information (already there, the verify summary) goes in the Status tooltip.
function dlMessages(q) {
  const out = [];
  // Waiting to be tried again by itself (Settings → Connection), above its error.
  if (q.status === 'failed' && q.retry) out.push('retry');
  if (q.status === 'failed' && q.error) out.push('error');
  // Why it waits paused: the question about different files already there, or the free space.
  if (q.status === 'paused' && q.waiting) out.push('note');
  if (q.unreadable) out.push('unreadable');
  // When done: why it wasn't moved, the move's question, a folder partly moved; what Open said.
  if (moveMessage(q)) out.push('after');
  if (afterNote(q)) out.push('afterNote');
  return out;
}

// The entries: each download (in the order shown), its message rows, and an open folder's files
// as one block: a "Loading" row while its list comes, then the rows of its store's view.
function dlEntriesOf() {
  const top = [];
  for (const q of dlOrdered()) {
    top.push({ kind: 'dl', key: `d${q.id}`, id: q.id, scope: 'd' });
    for (const what of dlMessages(q)) top.push({ kind: 'msg', key: `m${q.id}:${what}`, id: q.id, what });
    if (!q.files || !folderIsOpen(q)) continue;
    const st = dl.stores.get(q.id);
    if (!st || st.loaded < st.total) top.push({ kind: 'msg', key: `m${q.id}:loading`, id: q.id, what: 'loading', sub: true });
    if (st && st.view.length) top.push({ kind: 'block', key: `b${q.id}`, id: q.id, n: st.view.length });
  }
  return top;
}

// The rows again, when their structure changed: a download added, removed or moved, a folder
// opened or folded, a message row coming or going, a folder's view sorted, filtered or grown.
// Byte ticks leave them as they are. Returns whether they changed.
function buildDlRows() {
  const top = dlEntriesOf();
  const shape = top.map((e) => (e.kind === 'block' ? `${e.key}:${dl.stores.get(e.id).viewVer}` : e.key)).join('\0');
  if (shape === dl.shape) return false;
  dl.shape = shape;
  dl.top = top;
  dl.starts = new Array(top.length);
  dl.topIndex = new Map();
  dl.blockAt = new Map();
  let n = 0;
  top.forEach((e, k) => {
    dl.starts[k] = n;
    if (e.kind === 'block') dl.blockAt.set(e.id, k); else dl.topIndex.set(e.key, k);
    n += e.kind === 'block' ? e.n : 1;
  });
  dl.n = n;
  for (const key of dl.sel) if (!dl.topIndex.has(key)) dl.sel.delete(key);
  if (dl.fsel && !dl.blockAt.has(dl.fsel.id)) dl.fsel = null;
  // The last drop's rows all gone (cleared, removed, folded, or the Show filter took them): nothing
  // for Ctrl+Z to bring back, and its note goes (SELECTION.md 3.11).
  if (dl.dropped && !dlDropThere(dl.dropped)) {
    dl.dropped = null;
    dlUndoNoteGone();
  }
  if (dlIndexOf(dl.anchor) === undefined) dl.anchor = '';
  // A cursor row that went (a folded folder's file, one the filter took, a cleared download) goes
  // to its download, or else to the row now where it was.
  if (dl.cursor && dlIndexOf(dl.cursor) === undefined) {
    const up = dlIndexOf(`d${dl.cursorId}`);
    const i = up !== undefined ? up : Math.min(dl.cursorAt, n - 1);
    if (i >= 0) setDlCursor(dlRow(i)); else dl.cursor = '';
  } else if (dl.cursor) {
    dl.cursorAt = dlIndexOf(dl.cursor);
  }
  $('#queue').setAttribute('aria-rowcount', String(n + 1)); // and the header row
  dlKeepView();
  return true;
}

// Rows that came or went above the ones in view by themselves (a folder's list growing, a finished
// folder folding, rows the filter took) leave the view where it was: rows never move under the
// mouse (12). The entry of the first row in view (a download, a message row, a folder's files)
// stays where it was, at the same row of a folder's files, so a new order of those files shows in
// place; when the entry went, its download's row comes to the top. What the user asked for
// scrolls by itself (a sort or a filter set clears the anchor, Go to running, keeping a moved row
// in view) and still wins.
function dlKeepView() {
  if (!dl.viewKey || $('#downloads').hidden) return;
  const startOf = (key) => {
    const k = key[0] === 'b' ? dl.blockAt.get(Number(key.slice(1))) : dl.topIndex.get(key);
    return k === undefined ? undefined : [dl.starts[k], dl.top[k].kind === 'block' ? dl.top[k].n : 1];
  };
  let at = startOf(dl.viewKey);
  if (at === undefined) {
    at = startOf(dl.viewDl);
    if (at === undefined) return;
    dl.viewKey = dl.viewDl;
    dl.viewPos = 0;
    dl.viewOff = 0;
  }
  const i = at[0] + Math.min(dl.viewPos, at[1] - 1);
  if (i === dl.viewAt) return;
  dl.viewAt = i;
  $('#dl-spacer').style.height = `${dl.n * DL_ROW}px`; // before the scroll, which it bounds
  $('#dl-body').scrollTop = i * DL_ROW + dl.viewOff;
}

// The entry holding row `i` (a binary search over the entries' first rows).
function dlEntryAt(i) {
  let lo = 0;
  let hi = dl.top.length - 1;
  while (lo < hi) {
    const mid = (lo + hi + 1) >> 1;
    if (dl.starts[mid] <= i) lo = mid; else hi = mid - 1;
  }
  return lo;
}

// Row `i` of the table, or undefined past its ends. A file's row is made as it is asked for.
function dlRow(i) {
  if (!(i >= 0 && i < dl.n)) return undefined;
  const k = dlEntryAt(i);
  const e = dl.top[k];
  if (e.kind !== 'block') return e;
  const index = dl.stores.get(e.id).view[i - dl.starts[k]];
  return { kind: 'file', key: `f${e.id}:${index}`, id: e.id, index, scope: `f${e.id}` };
}

// The row index of a row key, or undefined when no row has it now.
function dlIndexOf(key) {
  if (!key) return undefined;
  if (key[0] === 'f') {
    const colon = key.indexOf(':');
    const id = Number(key.slice(1, colon));
    const index = Number(key.slice(colon + 1));
    const k = dl.blockAt.get(id);
    const st = dl.stores.get(id);
    if (k === undefined || !st || !(index >= 0 && index < st.total)) return undefined;
    const p = st.pos[index];
    return p >= 0 ? dl.starts[k] + p : undefined;
  }
  const k = dl.topIndex.get(key);
  return k === undefined ? undefined : dl.starts[k];
}

// Where the keyboard's cursor is (5.8); the selection is left as it is.
function setDlCursor(r) {
  dl.cursor = r.key;
  dl.cursorId = r.id;
  dl.cursorAt = dlIndexOf(r.key) ?? 0;
}

// ---- the selection (5.8): downloads by key, or files of one folder by index -------------------

function isSel(r) {
  if (r.kind === 'file') return !!(dl.fsel && dl.fsel.id === r.id && dl.fsel.on[r.index]);
  return dl.sel.has(selKey(r));
}
const hasSel = () => dl.sel.size > 0 || !!(dl.fsel && dl.fsel.on.some((x) => x));
function clearSel() {
  dl.sel.clear();
  dl.fsel = null;
}
// Adds a row to the selection, or drops it; a file of another folder than the selected ones (or
// a download among files) starts the selection again, which keeps to one level.
function markSel(r, on = true) {
  if (r.kind === 'file') {
    const st = dl.stores.get(r.id);
    if (!st) return;
    if (!dl.fsel || dl.fsel.id !== r.id) {
      dl.sel.clear();
      dl.fsel = { id: r.id, on: new Uint8Array(st.total) };
    }
    dl.fsel.on[r.index] = on ? 1 : 0;
  } else {
    dl.fsel = null;
    if (on) dl.sel.add(selKey(r)); else dl.sel.delete(selKey(r));
  }
}
// The rows from `a` to `b` of one level (`scope`) become the selection; with `add` (Ctrl+Shift+click,
// SELECTION.md 3.11) they join the rows of that level already selected.
function selectRows(a, b, scope, add = false) {
  if (!add) clearSel();
  if (a > b) [a, b] = [b, a];
  if (scope === 'd') {
    for (let k = dlEntryAt(a); k < dl.top.length && dl.starts[k] <= b; ++k) {
      const e = dl.top[k];
      if (e.kind !== 'block' && dl.starts[k] >= a) dl.sel.add(selKey(e));
    }
    return;
  }
  const id = Number(scope.slice(1));
  const k = dl.blockAt.get(id);
  const st = dl.stores.get(id);
  if (k === undefined || !st) return;
  const start = dl.starts[k];
  if (!add || !dl.fsel || dl.fsel.id !== id) {
    dl.sel.clear();
    dl.fsel = { id, on: new Uint8Array(st.total) };
  }
  for (let i = Math.max(a, start); i <= Math.min(b, start + st.view.length - 1); ++i) dl.fsel.on[st.view[i - start]] = 1;
}

// The selected downloads' rows in the table's order.
function selectedDl() {
  return [...dl.sel].map(dlIndexOf).filter((i) => i !== undefined).sort((a, b) => a - b).map(dlRow);
}

// The selected files shown, in the table's order: { q, st, list: [index, ...] }, or null.
function selectedFiles() {
  const f = dl.fsel;
  const st = f && dl.stores.get(f.id);
  const q = f && dl.byId.get(f.id);
  if (!st || !q) return null;
  const list = [];
  for (const i of st.view) if (f.on[i]) list.push(i);
  return list.length ? { q, st, list } : null;
}

// The first selected row in the table's order, or undefined.
function firstSelected() {
  const files = selectedFiles();
  if (files) return dlIndexOf(`f${files.q.id}:${files.list[0]}`);
  const rows = selectedDl();
  return rows.length ? dlIndexOf(rows[0].key) : undefined;
}

// ---- the selection's Undo (SELECTION.md 3.11) -------------------------------------------------
// A step that takes two or more selected rows at once (a click, a key, a right-click outside the
// selection, a pick at another level, Esc, a press on the blank part) keeps what was selected in
// dl.dropped: Ctrl+Z in the table brings back the rows still in it, until they are all gone. Only
// Esc and the blank part, the two ways to unselect, say so in the head ("3 unselected · Undo", 8 s):
// the note takes the summary's place, which a click's everyday change would blink away. Browse's own
// is pickDrop and pickUndo.

// The selection now: the downloads' keys, or a copy of one folder's files with its listing's
// generation; the anchor and the cursor.
function dlSnap() {
  const f = dl.fsel;
  const st = f && dl.stores.get(f.id);
  return { sel: new Set(dl.sel), fsel: f ? { id: f.id, gen: st ? st.gen : -1, on: f.on.slice() } : null, anchor: dl.anchor, cursor: dl.cursor };
}

// How many of its folder's files a file selection (`f`: { id, on }) marks among those shown.
function filesShownOf(f) {
  const st = f && dl.stores.get(f.id);
  if (!st) return 0;
  let n = 0;
  for (const i of st.view) if (f.on[i]) n += 1;
  return n;
}

// How many rows the table shows selected.
const dlSelCount = () => dl.sel.size + filesShownOf(dl.fsel);

// How many of the rows selected in `before` (a dlSnap) are selected no longer.
function dlGone(before) {
  let gone = 0;
  for (const k of before.sel) if (!dl.sel.has(k)) gone += 1;
  const f = before.fsel;
  const st = f && dl.stores.get(f.id);
  if (st) {
    const now = dl.fsel && dl.fsel.id === f.id ? dl.fsel.on : null;
    for (const i of st.view) if (f.on[i] && !(now && now[i])) gone += 1;
  }
  return gone;
}

// After a step that changed the selection: when it took two or more rows, `before` is kept for
// Ctrl+Z. `say` (Esc, the blank part): the head's Undo note says so; otherwise an older note goes,
// since its Undo would now bring back these.
function dlTook(before, say = false) {
  const gone = dlGone(before);
  if (gone < 2) return;
  dl.dropped = before;
  if (say) dlNote(`${fmtNum(gone)} unselected`, OPS_RESULT_MS, { label: 'Undo', title: 'Ctrl+Z brings them back', picks: true, run: dlUndo });
  else dlUndoNoteGone();
}

// Esc with two or more selected, and a press on the blank part: nothing selected, the cursor still
// the keyboard's place.
function dlUnselect() {
  const before = dlSnap();
  clearSel();
  dlTook(before, true);
  renderDlBody();
}

// The rows of a snapshot still in the table: its downloads by key, its folder's files while their
// listing is the same one.
function dlThere(s) {
  const sel = new Set([...s.sel].filter((k) => dl.topIndex.has(k)));
  const st = s.fsel && dl.blockAt.has(s.fsel.id) ? dl.stores.get(s.fsel.id) : null;
  let fsel = null;
  if (st && st.gen === s.fsel.gen) {
    const on = new Uint8Array(st.total);
    on.set(s.fsel.on.subarray(0, Math.min(st.total, s.fsel.on.length)));
    fsel = { id: s.fsel.id, on };
  }
  return { sel, fsel };
}

// Whether a row of a snapshot may still be in the table: a cheap look for each new shape of the
// rows (dlUndo counts them).
function dlDropThere(s) {
  for (const k of s.sel) if (dl.topIndex.has(k)) return true;
  const st = s.fsel && dl.blockAt.has(s.fsel.id) ? dl.stores.get(s.fsel.id) : null;
  // A folder's files: the same listing, and one of them still shown (Show may hide them all while
  // their folder stays).
  return !!st && st.gen === s.fsel.gen && filesShownOf(s.fsel) > 0;
}

// Ctrl+Z and the head's Undo: the rows selected before the last drop come back, those still in the
// table, with the anchor and the cursor, the view where it is. What they replace is the next Undo
// when it held two or more, so a second Ctrl+Z swaps back. False with nothing to bring back.
function dlUndo() {
  const d = dl.dropped;
  if (!d) return false;
  dlUndoNoteGone();
  const { sel, fsel } = dlThere(d);
  if (!sel.size && !filesShownOf(fsel)) {
    dl.dropped = null;
    return false;
  }
  dl.dropped = dlSelCount() >= 2 ? dlSnap() : null;
  dl.sel.clear();
  for (const k of sel) dl.sel.add(k);
  dl.fsel = sel.size ? null : fsel;
  const cursor = dlIndexOf(d.cursor);
  if (cursor !== undefined) setDlCursor(dlRow(cursor));
  dl.anchor = dlIndexOf(d.anchor) !== undefined ? d.anchor : selKey(dlRow(firstSelected()));
  renderDlBody();
  return true;
}

// The head's Undo note goes once it no longer says what Ctrl+Z brings back: its rows are back, gone,
// or a later drop took its place.
function dlUndoNoteGone() {
  if (dlNoteAct && dlNoteAct.picks) dlNoteEnd();
}

// File indices as the ranges "fileAction" takes: [[from, to], ...], `to` included.
function rangesOf(list) {
  const sorted = Int32Array.from(list).sort();
  const out = [];
  for (const i of sorted) {
    const last = out[out.length - 1];
    if (last && last[1] === i - 1) last[1] = i;
    else if (!last || last[1] < i) out.push([i, i]);
  }
  return out;
}

// What a progress bar and its percent show: full (done, or being verified), a part, or '-' while
// the size isn't known.
function progressOf(bytes, total, full) {
  if (full) return { frac: 1, pct: '100%' };
  if (!(total > 0)) return { frac: 0, pct: '-' };
  return { frac: Math.min(1, bytes / total), pct: fmtPct(bytes, total) };
}

// "85.7 MiB / 8.0 GiB" while partial, else the total; compact columns: the total, the pair in the
// tooltip.
function sizeOf(bytes, total, full) {
  if (!(total > 0)) return { size: bytes > 0 ? fmtSize(bytes) : '', sizeTip: '' };
  const partial = !full && bytes > 0 && bytes < total;
  if (dl.step === DL_COMPACT) return { size: fmtSize(total), sizeTip: partial ? `${fmtSize(bytes)} of ${fmtSize(total)}` : '' };
  return { size: partial ? fmtSizePair(bytes, total) : fmtSize(total), sizeTip: '' };
}

// A failed row waiting to be tried again by itself: "Failed · trying again in 4 min (2 of 3)".
function retryText(r) {
  return `Failed · trying again in ${r.minutes} min (${r.next} of ${r.of})`;
}

// ---- When done per download (AFTER-DOWNLOAD.md section 9, chunk 7b) ----------------------------
// The host's `after` on a download's row: {open, show, moveTo (a folder, or null), state?, done?, total?,
// to?, error?, note?, restart?, ask?}. `state` once the download ended: 'ended' (about to be planned),
// 'turn' (its Move waits for its turn: one moves at a time), 'moving', 'paused' (by Pause; by grab
// closing, `restart`; with the question, `ask` and its words in `error`; partly moved, why in `error`),
// 'moved' (`to`: where it is now), 'notMoved' (why in `error`), 'done' (it ran without a Move) or
// 'cancelled'; `note`: what Open said ("Not opened: it's a program. Open it from the row."). The page
// shows only what the host says: a change goes as one setAfter for the rows it applies to, and the
// rows show it once the host's queue message has it. Folder names reach the page as text only.
const MOVE_BUSY = ['turn', 'moving'];                    // waiting for its turn or moving: Pause stops it
const MOVE_OPEN = ['ended', 'turn', 'moving', 'paused']; // still to come: Cancel stops it, Clear finished keeps the row
// The row by its Move's state, as a download of that status: its bar's colour (MOVE_AS, app.css .st-*)
// and its rank in the Status sort (MOVE_RANK).
const MOVE_AS = { ended: 'done', turn: 'done', moving: 'running', paused: 'paused', moved: 'done', notMoved: 'done', cancelled: 'done' };
const MOVE_RANK = { ended: 'queued', turn: 'queued', moving: 'running', paused: 'paused', moved: 'done', notMoved: 'failed',
  cancelled: 'done' };
const MOVE_LABEL_MAX = 32; // a folder in the submenu's "Move to E:\Series", cut in the middle beyond (and more to fit)

const afterOf = (q) => (!isUp(q) && q.after && typeof q.after === 'object' ? q.after : null);
const moveToOf = (a) => (a && typeof a.moveTo === 'string' && a.moveTo ? a.moveTo : '');
// Whether When done can be chosen for the row: a download still to finish (the host's after_done::takes).
const takesAfter = (q) => !isUp(q) && UNFINISHED.includes(q.status);

// A path's folder: "E:\Series" of "E:\Series\film.mkv", "E:\" of "E:\film.mkv".
function folderOfPath(p) {
  const s = String(p).replace(/[\\/]+$/, '');
  const cut = Math.max(s.lastIndexOf('\\'), s.lastIndexOf('/'));
  if (cut < 0) return s;
  const head = s.slice(0, cut);
  return /^[A-Za-z]:$/.test(head) ? `${head}\\` : head;
}

// The status tooltip's line of what the row does when done, in the order it runs: "When done: move to
// E:\Series, open, show in Explorer"; '' for nothing.
function whenDoneLine(q) {
  const a = afterOf(q);
  if (!a) return '';
  const what = [];
  if (moveToOf(a)) what.push(`move to ${moveToOf(a)}`);
  if (a.open === true) what.push('open');
  if (a.show === true) what.push('show in Explorer');
  return what.length ? `When done: ${what.join(', ')}` : '';
}

// Whether the Move takes the row's status word, bar and slots: on a finished download whose Move waits,
// runs, is paused or is over. Its `after`, or null.
function moveShown(q) {
  const a = afterOf(q);
  if (!a || q.status !== 'done' || !moveToOf(a)) return null;
  return ['ended', 'turn', 'moving', 'paused', 'moved', 'notMoved', 'cancelled'].includes(a.state) ? a : null;
}

// The status word: "Waiting to move", "Moving 45%", "Move paused", "Moved to E:\Series", "Not moved",
// "Done · not moved".
function moveWord(a) {
  switch (a.state) {
    case 'ended':
    case 'turn': return 'Waiting to move';
    case 'moving': return a.total > 0 ? `Moving ${fmtPct(a.done || 0, a.total)}` : 'Moving';
    case 'paused': return 'Move paused';
    case 'moved': return `Moved to ${a.to ? folderOfPath(a.to) : moveToOf(a)}`;
    case 'notMoved': return 'Not moved';
    case 'cancelled': return 'Done · not moved';
    default: return '';
  }
}

// The status tooltip's first lines while the Move shows, in place of the word.
function moveTip(a) {
  const to = moveToOf(a);
  switch (a.state) {
    case 'ended':
    case 'turn': return [`Waiting to move to ${to}: one download moves at a time`];
    case 'moving': return [`Moving to ${to}${a.total > 0 ? `: ${fmtSize(a.done || 0)} of ${fmtSize(a.total)}` : ''}`];
    case 'paused':
      if (a.error) return [`Move to ${to} paused`, a.error];
      return [`Move to ${to} paused`, a.restart ? 'It was waiting or moving when grab closed. Resume moves it.' : 'Resume moves it.'];
    case 'moved': return [`Moved to ${a.to || to}`];
    case 'notMoved': return [a.error || `Not moved to ${to}`];
    case 'cancelled': return ['The move was cancelled: it stays where it is.'];
    default: return [];
  }
}

// The bar and percent while the Move shows: filling while it copies, as left when paused midway, else
// whole (the download's, all in). A plain Pause throws a copy away (Resume starts it again), so only a
// folder partly moved (paused with why, no question) keeps its bar as left.
function moveBar(a) {
  if (a.state === 'moving') return a.total > 0 ? progressOf(a.done || 0, a.total, false) : { frac: 0, pct: '' };
  if (a.state === 'paused' && a.error && !a.ask && a.total > 0 && a.done > 0) return progressOf(a.done, a.total, false);
  return { frac: 1, pct: '100%' };
}

// The two slots while the Move shows: Pause and Cancel while it waits or moves, Resume (the question
// first, when it asks) and Cancel while paused, else Show (where it is now).
function moveSlots(a) {
  const cancel = ['cancel', 'Cancel', 'Cancel the move: it stays where it is'];
  switch (a.state) {
    case 'ended': return [null, cancel]; // a moment: its Move is about to wait for its turn
    case 'turn':
    case 'moving': return [['pause', 'Pause', 'Pause the move'], cancel];
    case 'paused': return [['resume', 'Resume', a.ask ? 'Choose what happens to the one already there' : 'Move it'], cancel];
    default: return [['show', 'Show', 'Show in folder'], null];
  }
}

// The message row under a download whose When done needs words: why it wasn't moved, the move's
// question, a folder partly moved. { msg, cls } or null.
function moveMessage(q) {
  const a = afterOf(q);
  if (!a || !a.error) return null;
  if (notMovedShown(q)) return { msg: a.error, cls: 'm-warn' };
  if (a.state === 'paused' && q.status === 'done') return { msg: a.error, cls: a.ask ? 'm-note' : 'm-warn' };
  return null;
}
// Whether the row's "Not moved" still holds: on a finished download, or on one still to finish (a
// failed folder: "It moves once Retry brings them in") only while it still has a folder; after Don't
// move it promises nothing.
function notMovedShown(q) {
  const a = afterOf(q);
  return !!a && a.state === 'notMoved' && (q.status === 'done' || !!moveToOf(a));
}
// What Open said, or a Move's note ("Moved, but 2 other files stayed in …"): a message row of its own.
const afterNote = (q) => { const a = afterOf(q); return a && typeof a.note === 'string' ? a.note : ''; };

// The rows' head and buttons count these: a Move waiting for its turn or moving, one paused (Resume
// all resumes those without a question), one Cancel stops, and one with its question.
const moveBusy = (q) => { const a = moveShown(q); return !!a && MOVE_BUSY.includes(a.state); };
const movePaused = (q) => { const a = moveShown(q); return !!a && a.state === 'paused'; };
const moveCancels = (q) => { const a = moveShown(q); return !!a && MOVE_OPEN.includes(a.state); };
const moveAsks = (q) => movePaused(q) && !!moveShown(q).ask;

// The rows' "When done" submenu (decisions 1, 3 and 5): for the selected downloads that can take it,
// "When done (4 of 6)" when some are left out (uploads, finished rows). Open and Show in Explorer are
// checked when on for all of them, a dash when for some: a checked one turns off for all, a dash or an
// empty one on for all. Move to… asks for one folder (grab's folder picker) and sets it on all; once
// set it reads "Move to E:\Series" (or "Move to (2 folders)"), checked or a dash, and Don't move clears
// it. One setAfter per change; the rows show it once the host has it. null: none of them takes it.
let moveToIds = null; // the rows Move to… picks a folder for (onFolderPicked)
function whenDoneEntry(qs) {
  const rows = qs.filter(takesAfter);
  if (!rows.length) return null;
  const ids = rows.map((q) => q.id);
  const set = (what, value) => send({ type: 'setAfter', ids, what, value });
  const tri = (n) => (n === rows.length ? true : n > 0 ? 'mixed' : false);
  const on = (k) => tri(rows.filter((q) => afterOf(q) && afterOf(q)[k] === true).length);
  const open = on('open');
  const show = on('show');
  const folders = [...new Set(rows.map((q) => moveToOf(afterOf(q))).filter(Boolean))];
  const moving = rows.filter((q) => moveToOf(afterOf(q))).length;
  const sub = [
    { label: 'Open', check: open, tip: 'Open it in its app once it’s downloaded (a folder in Explorer). A program is never run by itself.',
      act: () => set('open', open !== true) },
    { label: folders.length === 1 ? `Move to ${cutMiddle(folders[0], MOVE_LABEL_MAX)}` : folders.length > 1 ? `Move to (${folders.length} folders)` : 'Move to…',
      fit: folders.length === 1 ? (n) => `Move to ${cutMiddle(folders[0], n)}` : undefined, check: tri(moving), tip: folders.length ? `${folders.join('\n')}\nChoose another folder` : 'Move it to a folder once it’s downloaded',
      act: () => pickMoveTo(ids, folders.length === 1 ? folders[0] : '', rows[0]) },
  ];
  if (moving) sub.push({ label: 'Don’t move', act: () => set('moveTo', null) });
  sub.push({ label: 'Show in Explorer', check: show, tip: 'Show it in Explorer once it’s downloaded', act: () => set('show', show !== true) });
  const left = qs.length - rows.length;
  return { label: left ? `When done (${rows.length} of ${qs.length})` : 'When done', sub,
    tip: left ? `For the ${rows.length} still to finish: uploads and finished rows are left out` : '' };
}

// Move to…: the folder picker, starting at the rows' folder when they share one, else where the first
// of them downloads to; its answer sets it on all of them (onFolderPicked).
function pickMoveTo(ids, folder, q) {
  moveToIds = ids;
  send({ type: 'pickFolder', current: folder || (q && q.dest) || saveToNow(), purpose: 'moveTo' });
}

// The host's answer to setAfter: the rows show what it holds (in its queue message after it); a
// refusal, or rows it left out because they finished meanwhile, is said in the Downloads head.
function onAfterSet(msg) {
  const left = Array.isArray(msg.left) ? msg.left.length : 0;
  if (msg.error) dlNote(`When done wasn’t changed: ${msg.error}`);
  else if (left) dlNote(`When done wasn’t set on ${left === 1 ? '1 download: it has' : `${left} downloads: they have`} finished.`);
}

// When done's Move found a file or folder of that name in its folder: Replace (a folder's merges: files
// of the same name are replaced, nothing else in it is touched), Keep both (the new one as "name (2)")
// or Skip (it stays where it is), answered with resolveExisting {move: true}. A file never replaces a
// folder, nor a folder a file: Replace is greyed then. `ask` as the host sends it: {count: 1, files:
// [{name, size, modified, mineSize, mineModified, kind, mineKind, folder}]}.
function moveExistingDialog(q) {
  const a = afterOf(q);
  const f = a && a.ask && Array.isArray(a.ask.files) ? a.ask.files[0] : null;
  if (!f) return;
  const when = (sec) => (fmtDate(sec) ? ` · ${esc(fmtDate(sec))}` : '');
  const kind = f.kind === 'folder' ? 'folder' : 'file';
  const mine = f.mineKind === 'folder' ? 'folder' : 'file';
  const where = f.folder || moveToOf(a);
  const answer = (choice) => send({ type: 'resolveExisting', id: q.id, choice, move: true });
  const rest = 'Keep both moves it in as “name (2)”. Skip leaves it where it is.';
  let html;
  if (kind !== mine) {
    html = `<p>A ${mine} of that name is already in ${esc(where)}, where this download moves, and this download is a ${kind}.</p>` +
      `<p class="muted">A ${kind} can’t replace a ${mine}. ${rest}</p>`;
  } else if (kind === 'folder') {
    html = `<p>A folder of that name is already in ${esc(where)}, where this download moves.</p>` +
      `<p class="muted">Replace moves its files into that folder: files of the same name there are replaced, and nothing else ` +
      `in it is touched. ${rest}</p>`;
  } else {
    html = `<p>A file of that name is already in ${esc(where)}, where this download moves:</p>` +
      `<table class="existing"><tr><th></th><th>Already there</th><th>This download</th></tr><tr><td>${esc(f.name)}</td>` +
      `<td>${esc(fmtSize(f.mineSize))}${when(f.mineModified)}</td><td>${esc(fmtSize(f.size))}${when(f.modified)}</td></tr></table>` +
      `<p class="muted">Replace puts this one in its place. ${rest}</p>`;
  }
  showModal({
    title: `“${f.name}” is already there`,
    html,
    ok: 'Replace',
    danger: true,
    onOk: () => answer('replace'),
    extra: [{ label: 'Skip', act: () => answer('skip') }, { label: 'Keep both', act: () => answer('both') }],
  });
  if (kind !== mine) {
    const ok = $('#modal-ok');
    ok.disabled = true;
    ok.title = `A ${kind} can’t replace a ${mine}`;
  }
}

// The two action slots (5.4): [act, label, tooltip] or null, which keeps its place. A finished
// upload's Show opens Browse where it went. A failed one waiting to be tried again by itself:
// Retry now and Stop (Cancel stays in its menu and on Delete). A Move that shows: its own.
function dlSlots(q) {
  const a = moveShown(q);
  if (a) return moveSlots(a);
  const up = isUp(q);
  const cancel = ['cancel', 'Cancel', up ? 'Cancel the upload' : 'Cancel the download'];
  if (q.status === 'failed' && q.retry) {
    return [['retry', 'Retry now', 'Try it again now'], ['stopretry', 'Stop', 'Stop trying it again by itself']];
  }
  switch (q.status) {
    case 'queued': case 'running': return [['pause', 'Pause'], cancel];
    case 'paused': return [['resume', 'Resume'], cancel];
    case 'failed': return [q.bytes > 0 ? ['retry', 'Resume', up ? 'Resume from what was sent' : 'Resume from what was downloaded'] : ['retry', 'Retry'], cancel];
    case 'cancelled': return [['retry', 'Retry'], null];
    case 'done': case 'skipped': return [['show', 'Show', up ? 'Show on server' : 'Show in folder'], null];
    default: return [null, null];
  }
}

function dlView(q) {
  const st = q.status;
  const up = isUp(q);
  const phase = st === 'running' && PHASE_WORD[q.phase] ? q.phase : '';
  const fetching = st === 'running' && !phase;
  const f = q.files;
  let word = phase ? PHASE_WORD[phase] : DL_WORD[up && st === 'running' ? 'uploading' : st] || st;
  if (st === 'queued' && q.position) word = `Queued #${q.position}`;
  const tip = [phase ? (up ? UP_PHASE_TIP : PHASE_TIP)[phase] : st === 'queued' && q.position ? `Queued: #${q.position} to start` : word];
  let count = '';
  if (phase === 'verifying' && q.verified) {
    count = `${fmtCount(q.verified.done)}/${fmtCount(q.verified.total)}`;
    tip[0] += `: ${q.verified.done} of ${q.verified.total} files`;
  } else if (f) {
    count = `${fmtCount(f.done)}/${fmtCount(f.total - f.skipped)}`;
  }
  if (f) {
    const more = [['skipped', f.skipped], ['failed', f.failed], ['paused', f.paused]].filter(([, n]) => n > 0);
    tip.push([`${f.done} of ${f.total - f.skipped} files done`, ...more.map(([w, n]) => `${n} ${w}`)].join(' · '));
    // Big files that have their places but wait for its small files (Waiting on their rows).
    if (st === 'running' && f.held > 0) {
      tip.push(`${f.held === 1 ? 'A big file waits' : `${f.held} big files wait`}${WAIT_WHY.slice('Waits'.length)}`);
    }
  }
  if (fetching) {
    const parts = [];
    if (q.speed > 0) parts.push(fmtSpeed(q.speed));
    if (fmtEta(q.eta)) parts.push(fmtEta(q.eta));
    if (q.connections > 0) parts.push(`${q.connections} connection${q.connections === 1 ? '' : 's'}`);
    if (parts.length) tip.push(parts.join(' · '));
  }
  if (q.note) tip.push(q.note);
  if (dl.step >= 3 && UNFINISHED.includes(st)) tip.push(`Priority: ${prioLabel(q.priority)}`); // its column is hidden
  const full = st === 'done' || phase === 'verifying';
  const mark = q.check === 'ok' ? '✓' : q.check === 'warn' ? '⚠︎' : '';
  const v = {
    // Dimmed while it waits to leave under the filter.
    cls: `st-${up && st === 'running' ? 'uploading' : st}${up ? ' up' : ''}${dlMatches(q) ? '' : ' leave'}`,
    grip: true,
    toggle: q.files ? (folderIsOpen(q) ? '▾' : '▸') : '',
    icon: [q.name, q.mode === 'folder'],
    text: `${up ? '↑ ' : ''}${q.name}${q.mode === 'folder' ? '/' : ''}`,
    dest: up ? `→ ${q.remote}:${q.into || '~'}` : `→ ${q.dest}`,
    // A download a save-to rule placed names it (SAVETO.md 3.6).
    nameTip: up ? `${q.source}\n→ ${q.remote}:${q.path}`
      : `${q.remote}:${q.path}\n→ ${q.local || q.dest}${q.rule ? `, by the rule for ${q.rule}` : ''}`,
    word,
    wordCls: st === 'failed' ? 'bad' : '',
    statusTip: tip.join('\n'),
    count,
    mark,
    markCls: q.check || '',
    markTip: mark ? q.note || q.error || (q.check === 'ok' ? 'Verified' : 'Not verified') : '',
    ...progressOf(q.bytes, q.total, full),
    ...sizeOf(q.bytes, q.total, full),
    speed: fetching && q.speed > 0 ? fmtSpeed(q.speed) : '',
    speedTip: fetching && q.connections > 0 ? `${q.connections} connection${q.connections === 1 ? '' : 's'}` : '',
    eta: fetching ? fmtClock(q.eta) : '',
    etaTip: fetching ? fmtEta(q.eta) : '',
    prio: UNFINISHED.includes(st) ? q.priority : '',
    prioTip: 'Bandwidth priority: how running downloads share the speed',
    slots: dlSlots(q),
    statusCls: '',
  };
  // When done (AFTER-DOWNLOAD.md section 9): the Move's word, bar and slots on a finished download, the
  // download's own lines after its own; on any download the line of what it does when done.
  const line = whenDoneLine(q);
  const a = moveShown(q);
  if (a) {
    v.word = moveWord(a);
    v.wordCls = a.state === 'notMoved' ? 'warn' : '';
    v.statusCls = 'wide'; // the words take the count's place
    v.count = '';
    v.statusTip = [...moveTip(a), ...tip.slice(1), line].filter(Boolean).join('\n');
    v.cls = `st-${MOVE_AS[a.state] || 'done'}${dlMatches(q) ? '' : ' leave'}`;
    Object.assign(v, moveBar(a));
  } else if (line) {
    v.statusTip = [...tip, line].join('\n');
  }
  // Moved: the folder it is in now (Open, Show and the name's tooltip go there: the host's `local`).
  const after = afterOf(q);
  if (after && after.state === 'moved' && after.to) v.dest = `→ ${folderOfPath(after.to)}`;
  return v;
}

// A file's status follows its folder's (5.3): queued under a paused folder it is Paused (it read
// "Queued" before), under a failed one Stopped, and unfinished under a cancelled one Cancelled,
// all muted, the tooltip saying why.
function fileStatus(q, c) {
  if (c.status === 'done') return { word: 'Done' };
  if (c.status === 'skipped') return c.error ? { word: 'Skipped', why: `Skipped: ${c.error}` } : { word: 'Skipped' };
  if (q.status === 'cancelled') return { word: 'Cancelled', muted: true, why: 'The folder was cancelled', over: true };
  if (c.status === 'running') return { word: isUp(q) ? 'Uploading' : 'Downloading' };
  if (c.status === 'waiting') return { word: 'Waiting', muted: true, why: WAIT_WHY };
  if (c.status === 'paused') return { word: 'Paused' };
  if (c.status === 'failed') return { word: 'Failed', bad: true, why: c.error || 'Failed' };
  if (q.status === 'paused') return { word: 'Paused', muted: true, why: 'The folder is paused', withFolder: true };
  if (q.status === 'failed') return { word: 'Stopped', muted: true, why: `The folder stopped: ${q.error}`, withFolder: true };
  return { word: 'Queued' };
}

// A file's two slots (5.4): Pause or Resume and Skip while it comes, Retry and Skip once failed,
// Show once done (an upload's: on the server); Skip alone while it waits with its folder; none
// once skipped or cancelled.
function fileSlots(c, s, up = false) {
  if (s.over || c.status === 'skipped') return [null, null];
  const skip = ['skip', 'Skip', 'Skip this file'];
  switch (c.status) {
    case 'done': return [['show', 'Show', up ? 'Show on server' : 'Show in folder'], null];
    case 'failed': return [['retry', 'Retry', up ? 'Upload this file again' : 'Download this file again'], skip];
    case 'paused': return [['resume', 'Resume'], skip];
    default: return [s.withFolder ? null : ['pause', 'Pause'], skip];
  }
}

// Whether file `i` has a priority to set (DOWNLOADS-UI.md 7): unfinished, its folder not cancelled.
function fileHasPrio(q, st, i) {
  const s = st.status[i];
  return q.status !== 'cancelled' && s !== FS.done && s !== FS.skipped;
}

function fileView(q, st, i) {
  const c = fileOf(st, i);
  const s = fileStatus(q, c);
  const running = c.status === 'running' && !s.over;
  const tip = [s.why || s.word];
  if (running && (c.speed > 0 || fmtEta(c.eta))) tip.push([c.speed > 0 ? fmtSpeed(c.speed) : '', fmtEta(c.eta)].filter(Boolean).join(' · '));
  const prio = fileHasPrio(q, st, i) ? c.priority : '';
  if (dl.step >= 3 && prio) tip.push(`Priority: ${prioLabel(prio)}`); // its column is hidden
  const full = c.status === 'done';
  const total = full ? c.bytes || c.size : c.size; // done: as fetched
  // Saved under another name: one grab gave it (Keep both, or another file of the folder has its
  // name on Windows), shown after an arrow; or the server's name made safe for Windows. An
  // upload's file goes under its own name.
  const up = isUp(q);
  const name = c.local.slice(c.local.lastIndexOf('\\') + 1);
  return {
    cls: `st-${up && c.status === 'running' ? 'uploading' : c.status}${s.muted ? ' w-muted' : ''}${fileMatches(st, i) ? '' : ' leave'}`,
    grip: false,
    toggle: '',
    icon: [c.path, false],
    text: c.named ? `${c.path} → ${name}` : c.path,
    dest: '',
    nameTip: up ? `${c.path}\n→ ${q.remote}:${serverChild(q.path, c.path)}`
      : c.named ? `${c.path}\nSaved as ${name}: a file with its name on Windows is there or in the folder`
        : c.local ? `${c.path}\nSaved as ${c.local}: Windows can’t take its name as it is` : c.path,
    word: s.word,
    wordCls: s.bad ? 'bad' : s.muted ? 'muted' : '',
    statusTip: tip.join('\n'),
    count: '',
    mark: c.verified ? '✓' : '',
    markCls: c.verified ? 'ok' : '',
    markTip: c.verified ? 'Verified against the server’s checksum' : '',
    ...progressOf(c.bytes, total, full),
    ...sizeOf(c.bytes, total, full),
    speed: running && c.speed > 0 ? fmtSpeed(c.speed) : '',
    speedTip: '',
    eta: running ? fmtClock(c.eta) : '',
    etaTip: running ? fmtEta(c.eta) : '',
    prio,
    prioTip: `Priority in the folder: higher ones start first, and running files of ${fmtSize(2 * 1048576)} and more share ` +
      'the folder’s connections and speed by it',
    slots: fileSlots(c, s, up),
  };
}

function msgView(q, r) {
  switch (r.what) {
    case 'error': return { msg: q.error, cls: 'm-error' };
    case 'retry': return { msg: retryText(q.retry), cls: 'm-note' };
    case 'note': return { msg: q.waiting, cls: 'm-note' };
    case 'unreadable': return { msg: q.unreadable, cls: 'm-warn' };
    case 'after': return moveMessage(q) || { msg: '', cls: 'm-note' };
    case 'afterNote': return { msg: afterNote(q), cls: 'm-note' };
    default: { // the list of a folder's files on its way
      const st = dl.stores.get(q.id);
      const total = st ? st.total : q.files ? q.files.total : 0;
      return { msg: `Loading the list of ${total.toLocaleString('en-US')} files…${st && st.loaded ? ` (${st.loaded.toLocaleString('en-US')})` : ''}`, cls: 'm-sub' };
    }
  }
}

// A row element of the pool: a treegrid row (5.8) with an id of its own, which
// aria-activedescendant names while it shows the cursor row.
function newDlRow() {
  const el = document.createElement('div');
  el.id = `dl-r${dl.pool.length}`;
  el.setAttribute('role', 'row');
  el.innerHTML = '<span class="c-handle" role="gridcell"><span class="dl-grip">≡</span>' +
    '<button type="button" class="dl-toggle" tabindex="-1" data-act="toggle"></button></span>' +
    '<span class="c-name" role="gridcell"><span class="dl-ico"></span><span class="dl-text"></span><span class="dl-dest"></span></span>' +
    '<span class="c-status" role="gridcell"><span class="dl-word"></span><span class="dl-count"></span><span class="dl-mark"></span></span>' +
    '<span class="c-progress" role="gridcell"><span class="dl-bar"><i></i></span><span class="dl-pct"></span></span>' +
    '<span class="c-size" role="gridcell"></span><span class="c-speed" role="gridcell"></span><span class="c-eta" role="gridcell"></span>' +
    '<span class="c-prio" role="gridcell"><select class="dl-prio" tabindex="-1" aria-label="Priority">' +
    PRIORITIES.map(([p, label]) => `<option value="${p}">${label}</option>`).join('') + '</select></span>' +
    '<span class="c-actions" role="gridcell"><span class="dl-slot"></span><span class="dl-slot"></span></span>' +
    '<span class="c-msg" role="gridcell"></span>';
  const one = (sel) => el.querySelector(sel);
  el.c = {
    grip: one('.dl-grip'),
    toggle: one('.dl-toggle'), name: one('.c-name'), ico: one('.dl-ico'), text: one('.dl-text'), dest: one('.dl-dest'),
    status: one('.c-status'), word: one('.dl-word'), count: one('.dl-count'), mark: one('.dl-mark'),
    bar: one('.dl-bar > i'), pct: one('.dl-pct'), size: one('.c-size'), speed: one('.c-speed'), eta: one('.c-eta'),
    prio: one('.dl-prio'), slots: [...el.querySelectorAll('.dl-slot')], msg: one('.c-msg'),
  };
  el.v = {};       // each cell's value as last written
  el.dlKey = '';   // the row it shows
  el.pinned = false;
  $('#dl-body').append(el);
  dl.pool.push(el);
  return el;
}

// Writes a cell only when its value changed (6.1): a node rewritten on every tick loses a click
// on a button under the mouse (the double-click bug of 2026-10-16).
function put(el, key, value, write) {
  if (el.v[key] === value) return;
  el.v[key] = value;
  write(value);
}

function slotHtml(s) {
  if (!s) return '';
  const [act, label, tip = label] = s;
  return `<button type="button" tabindex="-1" data-act="${act}" title="${tip}" aria-label="${tip}">${SLOT_ICONS[act]}<span>${label}</span></button>`;
}

function paintDlRow(el, r, i) {
  const q = dl.byId.get(r.id);
  const st = r.kind === 'file' ? dl.stores.get(r.id) : null;
  if (!q || (r.kind === 'file' && !st)) return;
  const c = el.c;
  put(el, 'hidden', false, (h) => { el.hidden = h; });
  put(el, 'y', i, (y) => { el.style.transform = `translateY(${y * DL_ROW}px)`; });
  put(el, 'key', r.key, (k) => { el.dataset.key = k; });
  const view = r.kind === 'dl' ? dlView(q) : r.kind === 'file' ? fileView(q, st, r.index) : msgView(q, r);
  const d = dl.drag;
  const selected = isSel(r);
  const cls = `dl-row dl-grid k-${r.kind} ${view.cls}${selected ? ' sel' : ''}${r.key === dl.cursor ? ' cursor' : ''}` +
    `${d && d.moved && d.key === r.key ? ' dragging' : ''}`;
  put(el, 'cls', cls, (v) => { el.className = v; });
  // The treegrid's row (5.8): its place counting the header row, downloads at level 1 and what is
  // under them at 2, a folder's ▸/▾ and whether it is selected (a message row: its download).
  put(el, 'rowIndex', i + 2, (v) => el.setAttribute('aria-rowindex', String(v)));
  put(el, 'level', r.kind === 'dl' ? 1 : 2, (v) => el.setAttribute('aria-level', String(v)));
  put(el, 'selected', selected, (v) => el.setAttribute('aria-selected', String(v)));
  put(el, 'expanded', r.kind === 'dl' && q.files ? String(folderIsOpen(q)) : '', (v) => {
    if (v) el.setAttribute('aria-expanded', v); else el.removeAttribute('aria-expanded');
  });
  if (r.kind === 'msg') {
    put(el, 'msg', view.msg, (t) => { c.msg.textContent = bidiVisible(t); c.msg.title = bidiVisible(t); });
    return; // its other cells are hidden
  }
  // The ≡ drags in the queue order only (5.6).
  put(el, 'grip', dlSort.key ? `Dragging works in the queue order: ${dlQueueOrderHint()}` : 'Drag to change the order',
    (t) => { c.grip.title = t; });
  put(el, 'toggle', view.toggle, (t) => {
    c.toggle.textContent = t;
    c.toggle.style.visibility = t ? '' : 'hidden';
    c.toggle.title = t === '▾' ? 'Hide files' : 'Show files';
    c.toggle.setAttribute('aria-expanded', String(t === '▾'));
  });
  setIcon(c.ico, view.icon[0], view.icon[1]);
  put(el, 'text', view.text, (t) => { c.text.textContent = bidiVisible(t); });
  put(el, 'dest', view.dest, (t) => { c.dest.textContent = bidiVisible(t); });
  put(el, 'nameTip', view.nameTip, (t) => { c.name.title = bidiVisible(t); });
  put(el, 'word', view.word, (t) => { c.word.textContent = bidiVisible(t); }); // a Move's word can hold a folder's name
  put(el, 'wordCls', view.wordCls, (v) => { c.word.className = `dl-word ${v}`; });
  put(el, 'statusTip', view.statusTip, (t) => { c.status.title = bidiVisible(t); });
  put(el, 'statusCls', view.statusCls || '', (v) => { c.status.className = v ? `c-status ${v}` : 'c-status'; });
  put(el, 'count', view.count, (t) => { c.count.textContent = t; });
  put(el, 'mark', view.mark, (t) => { c.mark.textContent = t; });
  put(el, 'markCls', view.markCls, (v) => { c.mark.className = `dl-mark ${v}`; });
  put(el, 'markTip', view.markTip, (t) => { c.mark.title = bidiVisible(t); });
  put(el, 'frac', view.frac, (f) => { c.bar.style.transform = `scaleX(${f})`; });
  put(el, 'pct', view.pct, (t) => { c.pct.textContent = t; });
  put(el, 'size', view.size, (t) => { c.size.textContent = t; });
  put(el, 'sizeTip', view.sizeTip, (t) => { c.size.title = t; });
  put(el, 'speed', view.speed, (t) => { c.speed.textContent = t; });
  put(el, 'speedTip', view.speedTip, (t) => { c.speed.title = t; });
  put(el, 'eta', view.eta, (t) => { c.eta.textContent = t; });
  put(el, 'etaTip', view.etaTip, (t) => { c.eta.title = t; });
  put(el, 'prio', view.prio, (p) => {
    c.prio.style.visibility = p ? '' : 'hidden';
    c.prio.className = `dl-prio prio-${p || 'normal'}`;
  });
  put(el, 'prioTip', view.prioTip, (t) => { c.prio.title = t; });
  if (view.prio && document.activeElement !== c.prio && c.prio.value !== view.prio) c.prio.value = view.prio;
  view.slots.forEach((s, k) => put(el, `slot${k}`, s ? s.join('|') : '', () => {
    if (c.slots[k].contains(document.activeElement)) dlFocus();
    c.slots[k].innerHTML = slotHtml(s);
  }));
}

// Binds the rows in view (and DL_OVER more each side) to elements: one already showing a row
// keeps it, so a row that only moves keeps its element; the others come from the pool. Two rows
// keep their element out of view too: the cursor row, so aria-activedescendant never names an
// element recycled for another row (5.8), and a pinned one (the row being dragged).
function renderDlBody() {
  const body = $('#dl-body');
  if ($('#downloads').hidden) return;
  const n = dl.n;
  $('#dl-spacer').style.height = `${n * DL_ROW}px`;
  const first = Math.max(0, Math.floor(body.scrollTop / DL_ROW) - DL_OVER);
  const last = Math.min(n, first + DL_POOL - 2, Math.ceil((body.scrollTop + body.clientHeight) / DL_ROW) + DL_OVER);
  const want = new Map(); // row key -> [row, index]
  const keep = (i) => { const r = dlRow(i); if (r) want.set(r.key, [r, i]); };
  for (let i = first; i < last; ++i) keep(i);
  const viewAt = Math.floor(body.scrollTop / DL_ROW);
  if (viewAt < n) {
    const k = dlEntryAt(viewAt);
    dl.viewKey = dl.top[k].key;
    dl.viewDl = `d${dl.top[k].id}`;
    dl.viewPos = viewAt - dl.starts[k];
    dl.viewAt = viewAt;
    dl.viewOff = body.scrollTop - viewAt * DL_ROW;
  } else {
    dl.viewKey = '';
  }
  const cursorAt = dlIndexOf(dl.cursor);
  if (cursorAt !== undefined) keep(cursorAt);
  for (const el of dl.pool) {
    if (!el.pinned) continue;
    const i = dlIndexOf(el.dlKey);
    if (i !== undefined) keep(i);
  }
  const free = [];
  for (const el of dl.pool) {
    if (el.dlKey && want.has(el.dlKey)) continue;
    if (el.dlKey) dl.bound.delete(el.dlKey);
    if (el.contains(document.activeElement)) dlFocus(); // keys never act on a recycled row (5.8)
    el.dlKey = '';
    // One element per data-key: a freed one loses its key, written again when it shows a row.
    if (el.v.key !== undefined) { delete el.v.key; delete el.dataset.key; }
    free.push(el);
  }
  for (const [key, [r, i]] of want) {
    let el = dl.bound.get(key);
    if (!el) {
      el = free.pop() || newDlRow();
      el.dlKey = key;
      dl.bound.set(key, el);
    }
    paintDlRow(el, r, i);
  }
  for (const el of free) put(el, 'hidden', true, (h) => { el.hidden = h; });
  const grid = $('#queue');
  const cur = dl.bound.get(dl.cursor);
  if (!cur) grid.removeAttribute('aria-activedescendant');
  else if (grid.getAttribute('aria-activedescendant') !== cur.id) grid.setAttribute('aria-activedescendant', cur.id);
}

function scheduleDl() {
  if (!dl.frame) dl.frame = requestAnimationFrame(() => { dl.frame = 0; renderDlBody(); });
}

// The narrow step and the head's summary, from the panel's width (and the widths dragged by hand,
// a setting: never the data). Not while a title's edge is dragged: a column appearing or going
// then would move the edge away from the pointer.
function updateDlStep() {
  const panel = $('#downloads');
  const width = $('#dl-body').clientWidth;
  if (panel.hidden || !width || dl.resize) return;
  let step = dl.need.findIndex((need) => width >= need);
  if (step < 0) step = DL_COMPACT;
  if (panel.dataset.step !== String(step)) {
    dl.step = step;
    panel.dataset.step = String(step);
    // A title's edge drags while a column shown follows it; compact columns keep their widths.
    const cols = dlResizable();
    for (const h of document.querySelectorAll('.dl-head .dl-resize')) {
      const k = cols.indexOf(h.dataset.col);
      h.hidden = k < 0 || k === cols.length - 1;
    }
    renderDlSortHead(); // a sorted column hidden or shown again: Name's title shows its sort
    scheduleDl(); // compact sizes, the Status tooltip's priority and the grips' tooltip follow it
  }
  panel.classList.toggle('narrow-head', panel.clientWidth < DL_HEAD_NARROW);
  panel.classList.toggle('mid-head', panel.clientWidth < DL_HEAD_MID);
}

function rowOfEl(el) {
  const i = el ? dlIndexOf(el.dlKey) : undefined;
  return i === undefined ? null : dlRow(i);
}

// Scrolls the body just enough to show row `i`.
function dlKeepInView(i) {
  const body = $('#dl-body');
  const top = i * DL_ROW;
  if (top < body.scrollTop) body.scrollTop = top;
  else if (top + DL_ROW > body.scrollTop + body.clientHeight) body.scrollTop = top + DL_ROW - body.clientHeight;
}

// ---- sorting the downloads (5.6) and the column widths (5.7) ---------------------------------
//
// A click on a title sorts the downloads by that column, a second click the other way, a third
// goes back to the queue order (the default), as in Browse. Ties keep the queue order. A folder's
// files are sorted the same way under it (updateFileView), ties in their start order. gui.json
// keeps the sort and the widths (downloads.sort, downloads.widths) through "prefs". The filter
// (Show) is for the session.

// The first click's direction: names A to Z, what runs first (DL_STATUS_RANK), the most done, the
// largest, the fastest, the least time left, High first.
const DL_SORT_FIRST = { name: 'asc', status: 'asc', progress: 'desc', size: 'desc', speed: 'desc', eta: 'asc', priority: 'desc' };
const DL_STATUS_RANK = { running: 0, queued: 1, paused: 2, failed: 3, cancelled: 4, skipped: 5, done: 6 };
const PRIORITY_RANK = { high: 3, normal: 2, low: 1 };
const DL_RESORT_MS = 1000; // a new order from changed values comes at most once a second
const DL_KEY_HOLD_MS = 2000; // and not this soon after a key in the table (the cursor's row stays put)
const DL_COL_LABEL = { name: 'Name', status: 'Status', progress: 'Progress', size: 'Size', speed: 'Speed', eta: 'ETA', priority: 'Priority' };

// The sort: `key` the column ('' for the queue order) and `dir`. Sorted or filtered, `order` holds
// the download ids as shown; `at` when a new order last came; `pending` while one waits (a dot by
// the arrow), `pendingDl` while the downloads' own does; `over` while the pointer is over the
// table; `force` makes the next order come at once (a click, the filter, gui.json); `timer` and
// `due` the next look at a waiting one.
const dlSort = { key: '', dir: 'asc', order: null, at: 0, pending: false, pendingDl: false, over: false, force: false, timer: 0, due: 0 };

// Fetching: running, past listing and checking and not yet verifying (when a speed and a time
// left show).
const dlFetching = (q) => q.status === 'running' && !PHASE_WORD[q.phase];

// What a download sorts by on `key`, as its row shows it; null when it shows none (a size not
// known yet, no speed while not fetching, no priority once finished): those go last both ways.
function dlSortValue(q, key) {
  switch (key) {
    case 'name': return asciiLower(q.name);
    case 'status': {
      const a = moveShown(q); // a Move sorts as a download of its look: moving with the running ones
      return DL_STATUS_RANK[a ? MOVE_RANK[a.state] : q.status] ?? Object.keys(DL_STATUS_RANK).length;
    }
    case 'progress':
      if (moveShown(q)) return moveBar(moveShown(q)).frac;
      if (q.status === 'done' || (q.status === 'running' && q.phase === 'verifying')) return 1;
      return q.total > 0 ? Math.min(1, q.bytes / q.total) : null;
    case 'size': return q.total > 0 ? q.total : null;
    case 'speed': return dlFetching(q) && q.speed > 0 ? q.speed : null;
    case 'eta': return dlFetching(q) && Number.isFinite(q.eta) && q.eta >= 0 ? q.eta : null;
    default: return UNFINISHED.includes(q.status) ? PRIORITY_RANK[q.priority] || PRIORITY_RANK.normal : null;
  }
}

// Compares two of { q, v (dlSortValue), ord (place in the queue) } for the sort: names naturally
// ("file 9" before "file 10"), numbers by value; no value last both ways; ties in queue order.
function dlCompare(key, dir) {
  const desc = dir === 'desc';
  return (x, y) => {
    if (x.v === null || y.v === null) return x.v === y.v ? x.ord - y.ord : x.v === null ? 1 : -1;
    const c = key === 'name' ? naturalCompare(x.q.name, y.q.name, x.v, y.v) : x.v - y.v;
    if (c) return desc ? -c : c;
    return x.ord - y.ord;
  };
}

// The downloads in the order shown.
function dlOrdered() {
  return dlSort.order ? dlSort.order.map((id) => dl.byId.get(id)).filter(Boolean) : state.queue;
}

// A look at what waits (dlRecheck) in `ms`, unless one comes sooner already.
function dlRecheckIn(ms) {
  const due = performance.now() + ms;
  if (dlSort.timer && dlSort.due <= due) return;
  clearTimeout(dlSort.timer);
  dlSort.due = due;
  dlSort.timer = setTimeout(dlRecheck, ms);
}

const sameIds = (a, b) => a.length === b.length && a.every((id, i) => id === b[i]);

// Sets the order shown from state.queue; returns whether it changed. The queue order follows the
// queue. Sorted or filtered, a click, the filter or gui.json's sort comes at once, and so does a
// download added or removed: it goes in its place, the others stay as they are. A new order from
// changed values (a status, the bytes, the speed, a priority, a size once known, a download the
// filter no longer shows) waits: at most once a second, and not while the pointer is over the
// table, a menu is open or a drag runs, so a row never moves under the mouse (5.6). The title's dot
// says one waits; it comes when the pointer leaves. A row waiting to leave is dimmed.
function updateDlOrder() {
  const shown = dlSort.order;
  if (!dlSort.key && dl.show === 'all') {
    dlSort.order = null;
    dlSort.force = false;
    setDlPending(false);
    return shown !== null;
  }
  const cmp = dlSort.key ? dlCompare(dlSort.key, dlSort.dir) : (x, y) => x.ord - y.ord;
  const items = state.queue.map((q, ord) => ({ id: q.id, q, ord, v: dlSort.key ? dlSortValue(q, dlSort.key) : 0 }));
  const want = items.filter((x) => dlMatches(x.q)).sort(cmp).map((x) => x.id);
  const now = performance.now();
  if (!shown || dlSort.force) {
    dlSort.force = false;
    dlSort.order = want;
    dlSort.at = now;
    setDlPending(false);
    return !shown || !sameIds(shown, want);
  }
  // The rows shown stay; new downloads the filter shows go before the first one they sort ahead of.
  const byId = new Map(items.map((x) => [x.id, x]));
  const kept = shown.filter((id) => byId.has(id));
  const known = new Set(kept);
  const fresh = items.filter((x) => !known.has(x.id) && dlMatches(x.q)).sort(cmp);
  let order = kept;
  if (!dlSort.key) {
    // Queue order changes only by the user's moves, adds and removes: those show at once, and only
    // rows that stopped matching the filter wait.
    order = items.filter((x) => known.has(x.id) || dlMatches(x.q)).map((x) => x.id);
  } else if (fresh.length) {
    order = [];
    let k = 0;
    for (const id of kept) {
      while (k < fresh.length && cmp(fresh[k], byId.get(id)) < 0) order.push(fresh[k++].id);
      order.push(id);
    }
    while (k < fresh.length) order.push(fresh[k++].id);
  }
  const changed = !sameIds(order, shown);
  if (sameIds(order, want)) {
    dlSort.order = want;
    setDlPending(false);
    return changed;
  }
  const wait = dlSort.at + DL_RESORT_MS - now;
  if (wait <= 0 && !dlResortHeld()) {
    dlSort.order = want;
    dlSort.at = now;
    setDlPending(false);
    return true;
  }
  dlSort.order = order;
  setDlPending(true);
  dlRecheckIn(Math.max(wait, 250));
  return changed;
}

// Whatever keeps a new order waiting besides the once-a-second rule. The pointer counts by its
// events and by :hover, which also catches it over the table once a menu above the table closes;
// the keys count for a while after the last one, so the cursor's row doesn't run off while the
// keys walk the rows.
function dlResortHeld() {
  return dlSort.over || $('#queue').matches(':hover') || !$('#menu').hidden || !!dl.drag || !!dl.resize ||
    (document.activeElement === $('#queue') && performance.now() - dl.keyAt < DL_KEY_HOLD_MS);
}

// Again, for an order that waits (the downloads', a folder's files'): its second passed, the
// pointer left, a menu closed.
function dlRecheck() {
  dlSort.timer = 0;
  if (!dlSort.pending || $('#downloads').hidden) return;
  let moved = updateDlOrder();
  for (const st of dl.stores.values()) moved = updateFileView(st, false) || moved;
  setDlPending(dlSort.pendingDl);
  if (moved) {
    buildDlRows();
    renderDlBody();
  }
}

// Whether the downloads' new order waits (`on`); the title's dot shows while it or a folder's
// files' does.
function setDlPending(on) {
  dlSort.pendingDl = on;
  const pending = on || filesPending();
  if (dlSort.pending === pending) return;
  dlSort.pending = pending;
  renderDlSortHead();
}

// The sorted column when the narrow step hides it (compact hides what step 3 does), else ''.
function dlSortHidden() {
  const hides = DL_HIDES[Math.min(dl.step, DL_HIDES.length - 1)];
  return dlSort.key && hides.includes(dlSort.key) ? dlSort.key : '';
}

// How to get back to the queue order, for the moves' note and the grip's tooltip.
function dlQueueOrderHint() {
  const col = DL_COL_LABEL[dlSort.key];
  return dlSortHidden() ? `sorted by ${col}, whose column is hidden: click Name’s title, or right-click the titles → Queue order`
    : `click the ${col} title until its arrow goes`;
}

// The titles: the arrow (and aria-sort) on the sorted one, the dot while a new order waits; the
// ≡ grips dimmed while sorted. When the narrow step hides the sorted column, Name's title shows
// the arrow and the column ("Name · by Speed"), and a click on it goes back to the queue order.
function renderDlSortHead() {
  $('#downloads').classList.toggle('sorted', !!dlSort.key);
  const hidden = dlSortHidden();
  const mark = hidden ? 'name' : dlSort.key;
  for (const b of document.querySelectorAll('.dl-head [data-sort]')) {
    const on = !!mark && b.dataset.sort === mark;
    const cell = b.parentElement;
    const lbl = b.querySelector('.lbl');
    if (b.dataset.tip === undefined) b.dataset.tip = b.title;
    if (lbl.dataset.text === undefined) lbl.dataset.text = lbl.textContent;
    if (on) {
      b.dataset.dir = dlSort.dir;
      cell.setAttribute('aria-sort', hidden ? 'other' : dlSort.dir === 'asc' ? 'ascending' : 'descending');
    } else {
      delete b.dataset.dir;
      cell.removeAttribute('aria-sort');
    }
    const text = on && hidden ? `${lbl.dataset.text} · by ${DL_COL_LABEL[hidden]}` : lbl.dataset.text;
    if (lbl.textContent !== text) lbl.textContent = text;
    // Hollow: a big folder shown keeps the order of the click (5.6).
    const frozen = on && !hidden && DL_LIVE_COLS.has(dlSort.key) && [...dl.stores.values()].some((st) => st.total > DL_LIVE_FILES);
    b.querySelector('.arrow').textContent = on ? (dlSort.dir === 'asc' ? (frozen ? '▵' : '▴') : (frozen ? '▿' : '▾')) : '';
    b.toggleAttribute('data-pending', on && dlSort.pending);
    let tip = on && hidden ? `Sorted by ${DL_COL_LABEL[hidden]} (its column is hidden): click for the queue order` : b.dataset.tip;
    if (frozen) tip += `\nA folder of more than ${DL_LIVE_FILES.toLocaleString('en-US')} files keeps the order of your click; it isn’t sorted again as the numbers change`;
    b.title = on && dlSort.pending ? `${tip}\nA new order waits until the pointer leaves the table` : tip;
  }
}

// A click on a title: its first direction, then the other, then the queue order; the cursor row
// stays in view. Name's title showing a hidden column's sort goes back to the queue order.
function clickDlSort(key) {
  if (key === 'name' && dlSortHidden()) {
    dlSort.key = '';
  } else if (dlSort.key !== key) {
    dlSort.key = key;
    dlSort.dir = DL_SORT_FIRST[key];
  } else if (dlSort.dir === DL_SORT_FIRST[key]) {
    dlSort.dir = dlSort.dir === 'asc' ? 'desc' : 'asc';
  } else {
    dlSort.key = '';
  }
  applyDlSort();
}

// The sort just set, shown at once and kept in gui.json.
function applyDlSort() {
  showDlOrder();
  saveDlView();
}

// The order and the filter just set, shown at once: the downloads and every open folder's files.
function showDlOrder() {
  dl.viewKey = ''; // the user's new order shows from where the body is scrolled
  dlSort.force = true;
  updateDlOrder();
  for (const st of dl.stores.values()) updateFileView(st, true);
  setDlPending(false);
  renderDlSortHead();
  buildDlRows();
  const cur = dlIndexOf(dl.cursor);
  if (cur !== undefined) dlKeepInView(cur);
  renderDlBody();
}

// gui.json's downloads view, as "prefs" sends it whole: the sort (null for the queue order) and
// the widths dragged by hand.
function saveDlView() {
  send({ type: 'prefs', downloads: { sort: dlSort.key ? { key: dlSort.key, dir: dlSort.dir } : null, widths: { ...dl.widths } } });
}

// The columns whose title's right edge drags, in order, each with its least width. Name stretches:
// it has no width of its own, only its least, and its edge trades with Status's width.
const DL_COLS = ['name', 'status', 'progress', 'size', 'speed', 'eta', 'priority'];
// The least widths hold the fixed formats: Status its word ("Downloading", "Queued #123") beside
// the count's 74 px and the mark's 16, Size a pair ("1023.9 MiB / 1023.9 GiB"), Speed
// "1023.9 KiB/s", ETA "99:59:59", Progress the bar's 16 px and the percent.
const DL_MIN_W = { name: DL_W.name, status: 174, progress: 64, size: 124, speed: 66, eta: 44, priority: 64 };
const DL_MAX_W = 4000; // gui_state's max_column_px

function dlWidth(col) { return dl.widths[col] ?? DL_W[col]; }

// The columns shown now that a drag can resize; none in compact columns, which keep their own.
function dlResizable() {
  return dl.step === DL_COMPACT ? [] : DL_COLS.filter((c) => !DL_HIDES[dl.step].includes(c));
}

// The panel width each narrow step needs (DL_NEED with the widths dragged by hand).
function dlNeeds() {
  return DL_HIDES.map((hide) => {
    const shown = Object.keys(DL_W).filter((k) => !hide.includes(k)).map(dlWidth);
    return 2 * DL_PAD + shown.reduce((a, b) => a + b, 0) + DL_GAP * (shown.length - 1);
  });
}

function setDlWidth(col, px) {
  px = Math.round(px);
  if (px === DL_W[col]) delete dl.widths[col];
  else dl.widths[col] = px;
}

// The widths onto the panel (app.css --u-<column>), and the narrow steps from them.
function applyDlWidths(steps = true) {
  const panel = $('#downloads');
  for (const col of DL_COLS) {
    if (col === 'name') continue;
    if (dl.widths[col] !== undefined) panel.style.setProperty(`--u-${col}`, `${dl.widths[col]}px`);
    else panel.style.removeProperty(`--u-${col}`);
  }
  dl.need = dlNeeds();
  if (steps) updateDlStep();
}

// A drag of `col`'s right edge from where it started (5.7): `col` follows the pointer and the next
// column shown gives or takes the room, so nothing else moves (Name's edge: Status gives or takes
// it). Neither gets under its least width.
function startDlResize(h, x, pointerId) {
  const cols = dlResizable();
  const col = h.dataset.col;
  const next = cols[cols.indexOf(col) + 1];
  if (!cols.includes(col) || !next) return false;
  const a0 = col === 'name' ? $('.dl-head .c-name').getBoundingClientRect().width : dlWidth(col);
  dl.resize = { pointerId, h, col, next, x0: x, a0, b0: dlWidth(next), moved: false };
  h.classList.add('dragging');
  document.documentElement.classList.add('dl-resizing');
  return true;
}

function moveDlResize(x) {
  const z = dl.resize;
  const lo = Math.ceil(DL_MIN_W[z.col] - z.a0);
  const hi = Math.floor(z.b0 - DL_MIN_W[z.next]);
  const d = lo > hi ? 0 : Math.min(hi, Math.max(lo, Math.round(x - z.x0)));
  if (z.col !== 'name') setDlWidth(z.col, z.a0 + d);
  setDlWidth(z.next, z.b0 - d);
  if (d) z.moved = true;
  applyDlWidths(false);
}

function endDlResize() {
  const z = dl.resize;
  if (!z) return;
  dl.resize = null;
  z.h.classList.remove('dragging');
  document.documentElement.classList.remove('dl-resizing');
  applyDlWidths();
  if (z.moved) saveDlView();
  dlRecheck();
}

// A double-click on the edge: the columns its drag resizes get their default widths again.
function resetDlWidths(col) {
  const cols = dlResizable();
  const next = cols[cols.indexOf(col) + 1];
  if (!cols.includes(col) || !next) return;
  const before = JSON.stringify(dl.widths);
  delete dl.widths[col];
  delete dl.widths[next];
  applyDlWidths();
  if (JSON.stringify(dl.widths) !== before) saveDlView();
}

// The titles' menu: every column at its default width. It works at every step, compact too,
// where no edge shows to double-click.
function resetAllDlWidths() {
  if (!Object.keys(dl.widths).length) return;
  dl.widths = {};
  applyDlWidths();
  saveDlView();
}

// gui.json's downloads view from the first init: a sort on a known column and direction, widths of
// known columns, each kept within its least and DL_MAX_W; anything else is the default.
function applyDlView(v) {
  const s = v && typeof v === 'object' ? v.sort : null;
  if (s && typeof s === 'object' && Object.hasOwn(DL_SORT_FIRST, s.key) && (s.dir === 'asc' || s.dir === 'desc')) {
    dlSort.key = s.key;
    dlSort.dir = s.dir;
  }
  const w = v && typeof v === 'object' ? v.widths : null;
  if (w && typeof w === 'object') {
    for (const col of DL_COLS) {
      if (col === 'name' || typeof w[col] !== 'number' || !Number.isFinite(w[col])) continue;
      setDlWidth(col, Math.min(DL_MAX_W, Math.max(DL_MIN_W[col], w[col])));
    }
  }
  dlSort.force = true;
  renderDlSortHead();
  applyDlWidths();
  renderQueue();
}

{
  const head = $('.dl-head');
  // The mouse leaves the focus where it was (the keys go on in the table); Tab reaches the titles,
  // and Enter or Space clicks them.
  head.addEventListener('mousedown', (ev) => ev.preventDefault());
  head.addEventListener('click', (ev) => {
    const b = ev.target.closest('button[data-sort]');
    if (b) clickDlSort(b.dataset.sort);
  });
  head.addEventListener('pointerdown', (ev) => {
    const h = ev.target.closest('.dl-resize');
    if (!h || ev.button !== 0 || dl.resize || dl.drag) return;
    ev.preventDefault();
    closeMenu();
    if (startDlResize(h, ev.clientX, ev.pointerId)) h.setPointerCapture(ev.pointerId);
  });
  head.addEventListener('pointermove', (ev) => {
    if (dl.resize && ev.pointerId === dl.resize.pointerId) moveDlResize(ev.clientX);
  });
  const end = (ev) => { if (dl.resize && ev.pointerId === dl.resize.pointerId) endDlResize(); };
  head.addEventListener('pointerup', end);
  head.addEventListener('pointercancel', end);
  head.addEventListener('lostpointercapture', end);
  head.addEventListener('dblclick', (ev) => {
    const h = ev.target.closest('.dl-resize');
    if (h) resetDlWidths(h.dataset.col);
  });
  // A right-click on the titles (or the menu key on one): back to the queue order, even when the
  // sorted column is hidden, and the default widths, even in compact columns.
  head.addEventListener('contextmenu', (ev) => {
    ev.preventDefault();
    let [x, y] = [ev.clientX, ev.clientY];
    const byKeys = !x && !y;
    if (byKeys) { const box = ev.target.getBoundingClientRect(); [x, y] = [box.left, box.bottom]; } // from the keys
    showMenu(x, y, [
      { label: 'Queue order', disabled: !dlSort.key, act: () => { dlSort.key = ''; applyDlSort(); } },
      { label: 'Reset column widths', disabled: !Object.keys(dl.widths).length, act: resetAllDlWidths },
    ], byKeys);
  });
}

// ---- selection, menus, moves and the confirmation ------------------------------------------

// A click selects a row, Ctrl+click toggles one, Shift+click extends from the last one clicked,
// Ctrl+Shift+click adds that range (SELECTION.md 3.11), within one scope: downloads, or the files of
// one folder. A message row stands for its download. Two or more rows taken at once can come back
// with Ctrl+Z; `before`: the selection before the press (dlSnap), its cursor where it was.
function selectDl(r, { toggle = false, extend = false, before = dlSnap() } = {}) {
  const key = selKey(r);
  const scope = scopeOf(r);
  const at = dlIndexOf(dl.anchor);
  const anchor = at === undefined ? null : dlRow(at);
  const same = anchor && scopeOf(anchor) === scope;
  // The selection's level: its anchor's row may have gone (cleared, removed, hidden by Show) while
  // the rest stay, and a Ctrl+click on that level still adds or drops one row.
  const level = dl.fsel ? `f${dl.fsel.id}` : dl.sel.size ? 'd' : '';
  if (extend && same) {
    selectRows(at, dlIndexOf(key), scope, toggle);
  } else if (toggle && (same || (!anchor && level === scope))) {
    markSel(r, !isSel(r));
    dl.anchor = key;
  } else {
    clearSel();
    markSel(r);
    dl.anchor = key;
  }
  dlTook(before);
  renderDlBody();
}

// Whether a double-click on row `r` does more than a click: a finished file opens (chunk H), an
// upload's row or file opens Browse where it goes.
function dlDoubleOpens(r) {
  const q = dl.byId.get(r.id);
  return dlOpenKind(r) === 'file' || (!!q && isUp(q) && r.kind !== 'msg');
}

// A double-click's first press put back (`first`: dl.press): the selection, its anchor and the last
// drop as they were before it; the cursor stays on the row double-clicked.
function dlPutBack(first) {
  const { sel, fsel } = dlThere(first.before);
  dl.sel.clear();
  for (const k of sel) dl.sel.add(k);
  dl.fsel = sel.size ? null : fsel;
  dl.anchor = first.before.anchor;
  dl.dropped = first.dropped;
  renderDlBody();
}

// Whether a press on the table's body was on its scroll bar (the gutter beside or under the rows).
function onDlScrollBar(ev) {
  const body = $('#dl-body');
  const r = body.getBoundingClientRect();
  return ev.clientX - r.left >= body.clientLeft + body.clientWidth || ev.clientY - r.top >= body.clientTop + body.clientHeight;
}

// The keyboard's cursor to row `i` (5.8), kept in view: the row alone becomes the selection; with
// `extend` (Shift) the rows of the anchor's level from the anchor to it; with `keep` (Ctrl) the
// selection stays. The cursor goes through every row; a message row selects its download. Two or
// more rows taken at once can come back with Ctrl+Z.
function moveDlCursor(i, { extend = false, keep = false } = {}) {
  const n = dl.n;
  if (!n) return;
  const before = dlSnap();
  i = Math.max(0, Math.min(n - 1, i));
  const at = dlIndexOf(dl.cursor);
  const from = at === undefined ? null : dlRow(at);
  const r = dlRow(i);
  setDlCursor(r);
  if (extend) {
    if (dlIndexOf(dl.anchor) === undefined) dl.anchor = selKey(from || r);
    const a = dlIndexOf(dl.anchor);
    selectRows(a, i, scopeOf(dlRow(a)));
  } else if (!keep) {
    clearSel();
    markSel(r);
    dl.anchor = selKey(r);
  }
  dlTook(before);
  dlKeepInView(i);
  renderDlBody();
}

// Ctrl+A: every row of the cursor row's level, all downloads or all files of its folder (those
// the filter shows). Rows of another level it takes can come back with Ctrl+Z.
function selectDlLevel() {
  const at = dlIndexOf(dl.cursor);
  const r = dlRow(at === undefined ? 0 : at);
  if (!r) return;
  const before = dlSnap();
  const scope = scopeOf(r);
  if (scope === 'd') {
    selectRows(0, dl.n - 1, 'd');
  } else {
    const k = dl.blockAt.get(r.id);
    selectRows(dl.starts[k], dl.starts[k] + dl.top[k].n - 1, scope);
  }
  const anchor = dlIndexOf(dl.anchor);
  if (anchor === undefined || scopeOf(dlRow(anchor)) !== scope) dl.anchor = selKey(r);
  dlTook(before);
  renderDlBody();
}

// → on a folded folder opens it, on an open one goes to its first file; ← folds an open folder,
// or from a row under a download goes up to it.
function dlRight(r) {
  const q = dl.byId.get(r.id);
  if (r.kind !== 'dl' || !q || !q.files) return;
  if (!folderIsOpen(q)) {
    setFolderOpen(q, true);
    return;
  }
  const k = dl.blockAt.get(q.id);
  if (k !== undefined) moveDlCursor(dl.starts[k]);
}

function dlLeft(r) {
  const q = dl.byId.get(r.id);
  if (r.kind !== 'dl') moveDlCursor(dlIndexOf(`d${r.id}`));
  else if (q && q.files && folderIsOpen(q)) setFolderOpen(q, false);
}

// A folder's ▸/▾ by the user: kept in queue.json, and its files asked for or let go.
function setFolderOpen(q, open) {
  folderOpen.set(q.id, open);
  send({ type: 'setExpanded', id: q.id, open });
  syncWatches();
  buildDlRows();
  renderDlBody();
}

function waiting(q) { return q.status === 'queued' || q.status === 'paused'; }

// Where a move puts a download: the `before` of moveItem (0 = the end), or undefined when it can't
// go that way.
function moveTarget(id, how) {
  const ids = state.queue.map((q) => q.id);
  const at = ids.indexOf(id);
  const last = ids.length - 1;
  if (at < 0) return undefined;
  if (how === 'up' || how === 'top') return at > 0 ? (how === 'top' ? ids[0] : ids[at - 1]) : undefined;
  if (at >= last) return undefined;
  return how === 'down' && at + 2 <= last ? ids[at + 2] : 0;
}

function moveDownload(id, how) {
  const before = moveTarget(id, how);
  if (before === undefined) return;
  dl.follow = { id, order: state.queue.map((q) => q.id).join() }; // kept in view once it moved
  dl.moving = { id, order: dl.follow.order };
  send({ type: 'moveItem', id, before });
}

// Cancel or Skip that deletes partly downloaded files asks first (5.8): Delete, and the menu on
// more than one row (`ask`). A row's own button acts at once.
// `gone`: what goes with them ("their partly downloaded files are deleted").
function confirmDelete(ask, started, title, what, ok, go, gone = 'their partly downloaded files are deleted',
  keep = 'Keep downloading') {
  if (!ask || !started) { go(); return; }
  showModal({
    title,
    html: `<p>${what}, and ${gone}.</p>`,
    ok,
    danger: true,
    cancel: keep,
    onOk: go,
  });
}

function cancelDownloads(qs, ask) {
  // And a When done Move waiting, moving or paused on a finished download: it stops, the download stays.
  const list = qs.filter((q) => UNFINISHED.includes(q.status) || moveCancels(q));
  if (!list.length) return;
  const one = list.length === 1;
  const ups = list.filter(isUp).length;
  const kind = ups === 0 ? 'downloads' : ups === list.length ? 'uploads' : 'transfers';
  const gone = ups === 0 ? 'their partly downloaded files are deleted'
    : ups === list.length ? 'what they sent but didn’t finish is removed from the server'
      : 'partly downloaded files are deleted, and what uploads sent but didn’t finish is removed from the server';
  confirmDelete(ask, list.some(startedBytes), one ? `Cancel “${list[0].name}”?` : `Cancel ${fmtNum(list.length)} ${kind}?`,
    `${one ? 'It stops' : 'They stop'} (files a folder finished are kept)`,
    one ? (ups ? 'Cancel upload' : 'Cancel download') : `Cancel ${fmtNum(list.length)}`,
    () => list.forEach((q) => send({ type: 'cancelItem', id: q.id })), gone,
    ups === 0 ? 'Keep downloading' : ups === list.length ? 'Keep uploading' : 'Keep going');
}

// What a file's slots offer (fileSlots), from its state alone.
function fileActs(q, st, i) {
  const c = { status: FILE_STATES[st.status[i]] || 'queued', error: '' };
  return fileSlots(c, fileStatus(q, c), isUp(q));
}

// Files of a folder, by index, in one "fileAction" (one save and one flush in the backend).
function fileAction(q, st, act, list) {
  send({ type: 'fileAction', id: q.id, gen: st.gen, act, ranges: rangesOf(list) });
}

// Their priority in the folder (DOWNLOADS-UI.md 7), those it changes, in one "setFilePriority".
function setFilePriority(q, st, list, priority) {
  const w = WEIGHT_OF_PRIORITY[priority];
  const changing = list.filter((i) => fileHasPrio(q, st, i) && st.prio[i] !== w);
  if (w && changing.length) send({ type: 'setFilePriority', id: q.id, gen: st.gen, ranges: rangesOf(changing), priority });
}

function skipFiles(q, st, list, ask) {
  const skipping = list.filter((i) => fileActs(q, st, i)[1]?.[0] === 'skip');
  if (!skipping.length) return;
  const one = skipping.length === 1;
  confirmDelete(ask, skipping.some((i) => st.bytes[i] > 0), one ? `Skip “${st.path[skipping[0]]}”?` : `Skip ${fmtNum(skipping.length)} files?`,
    `${one ? 'It isn’t' : 'They aren’t'} downloaded`, one ? 'Skip file' : `Skip ${fmtNum(skipping.length)}`,
    () => fileAction(q, st, 'skip', skipping));
}

// Delete: cancels the selected downloads or skips the selected files, asking first when that
// deletes partly downloaded files.
function deleteSelection() {
  const files = selectedFiles();
  if (files) {
    skipFiles(files.q, files.st, files.list, true);
    return;
  }
  const rows = selectedDl();
  if (rows.length) cancelDownloads(rows.map((r) => dl.byId.get(r.id)).filter(Boolean), true);
}

// Downloads: pause, resume or retry, cancel, When done, priority, the moves (one waiting download),
// show it, copy its path or its error. With several selected, each entry acts on the ones it applies
// to. Pause, Resume and Cancel act on a When done Move too, where it shows (AFTER-DOWNLOAD.md section 9).
function downloadsMenu(qs) {
  const n = qs.length;
  const one = n === 1 ? qs[0] : null;
  const counted = (label, list) => (n > 1 ? `${label} ${fmtNum(list.length)}` : label);
  const items = [];
  const pausing = qs.filter((q) => q.status === 'queued' || q.status === 'running' || moveBusy(q));
  // Several: those without the question about files already there (its own Resume asks it).
  const asks = (q) => !!q.ask || moveAsks(q);
  const resuming = qs.filter((q) => (q.status === 'paused' || movePaused(q)) && (one || !asks(q)));
  const retrying = qs.filter((q) => q.status === 'failed' || q.status === 'cancelled');
  const cancelling = qs.filter((q) => UNFINISHED.includes(q.status));
  const stopping = qs.filter((q) => UNFINISHED.includes(q.status) || moveCancels(q));
  // One finished download's Move: its entries say what they act on.
  const move = !!one && !!moveShown(one);
  // One finished download opens (chunk H): a file in its app, a folder in Explorer.
  if (one && dlOpenKind({ kind: 'dl', id: one.id })) {
    items.push({ label: one.mode === 'folder' ? 'Open folder' : 'Open', key: 'Ctrl+Enter', act: () => dlOpen({ kind: 'dl', id: one.id }) }, '-');
  }
  if (pausing.length) {
    items.push({ label: move ? 'Pause move' : counted('Pause', pausing), act: () => pausing.forEach((q) => send({ type: 'pauseItem', id: q.id })) });
  }
  if (resuming.length) items.push({ label: move ? 'Resume move' : counted('Resume', resuming), act: () => resuming.forEach(resumeItem) });
  if (retrying.length) {
    items.push({ label: one ? (one.status === 'failed' && one.bytes > 0 ? 'Resume' : 'Retry') : `Retry ${fmtNum(retrying.length)}`,
      // One message for them all: one click, so one more login where the server refused one.
      act: () => send(one ? { type: 'retryItem', id: one.id } : { type: 'retryItem', ids: retrying.map((q) => q.id) }) });
  }
  if (stopping.length) {
    items.push({ label: move ? 'Cancel move' : counted('Cancel', stopping), key: 'Delete', act: () => cancelDownloads(stopping, n > 1) });
  }
  // When done (AFTER-DOWNLOAD.md section 9): Open, Move to…, Show in Explorer, for those still to finish.
  const whenDone = whenDoneEntry(qs);
  if (whenDone) items.push('-', whenDone);
  if (cancelling.length) {
    items.push('-', { heading: 'Priority' });
    for (const [p, label] of PRIORITIES) {
      items.push({ label, checked: cancelling.every((q) => q.priority === p),
        act: () => cancelling.forEach((q) => { if (q.priority !== p) send({ type: 'setPriority', id: q.id, priority: p }); }) });
    }
  }
  // A listed folder's files, all at once (DOWNLOADS-UI.md 7): finished ones keep theirs.
  const folders = cancelling.filter((q) => q.mode === 'folder' && q.files && q.files.total > 0 && q.gen);
  if (folders.length) {
    items.push('-');
    for (const [p, label] of PRIORITIES) {
      items.push({ label: `Set all files to ${label}`,
        act: () => folders.forEach((q) => send({ type: 'setFilePriority', id: q.id, gen: q.gen, ranges: [[0, q.files.total - 1]], priority: p })) });
    }
  }
  // A waiting download moves in the queue (decision 4); Alt+↑/↓ does the first two. Only in the
  // queue order: sorted by a column, the rows don't show it (5.9).
  if (one && waiting(one)) {
    items.push('-');
    for (const [how, label, key] of [['up', 'Move up', 'Alt+↑'], ['down', 'Move down', 'Alt+↓'], ['top', 'Move to top'], ['bottom', 'Move to bottom']]) {
      items.push({ label, key, disabled: !!dlSort.key || moveTarget(one.id, how) === undefined, act: () => moveDownload(one.id, how) });
    }
  }
  items.push('-');
  // A download's local copy; an upload's server side (Browse there) and its source (UPLOADS.md 5.10).
  const downs = qs.filter((q) => !isUp(q));
  const ups = qs.filter(isUp);
  if (downs.length) {
    items.push({ label: 'Show in folder', act: () => send({ type: 'openFolder', id: downs[0].id }) });
    items.push({ label: downs.length > 1 ? `Copy ${downs.length} paths` : 'Copy path', act: () => copyText(downs.map((q) => localPath(q))) });
  }
  if (ups.length) {
    items.push({ label: 'Show on server', act: () => showOnServer(ups[0]) });
    items.push({ label: 'Show in Explorer', act: () => send({ type: 'openFolder', id: ups[0].id }) });
    items.push({ label: ups.length > 1 ? `Copy ${ups.length} server paths` : 'Copy server path', act: () => copyText(ups.map((q) => q.path)) });
  }
  const errors = qs.filter((q) => q.status === 'failed' && q.error);
  if (errors.length) items.push({ label: errors.length > 1 ? `Copy ${errors.length} errors` : 'Copy error', act: () => copyText(errors.map((q) => q.error)) });
  return items;
}

// Files of a folder download: their own pause, resume, retry and skip, Show in folder (the first
// of them, 5.10), their paths and errors. Each entry acts on the files it applies to, at once.
function filesMenu(q, st, list) {
  const n = list.length;
  const counted = (label, l) => (n > 1 ? `${label} ${fmtNum(l.length)}` : label);
  const by = { pause: [], resume: [], retry: [], skip: [] };
  for (const i of list) {
    for (const slot of fileActs(q, st, i)) if (slot && by[slot[0]]) by[slot[0]].push(i);
  }
  const items = [];
  // One finished file opens in its app (chunk H); double-click and Ctrl+Enter do the same. Not an
  // upload's: it isn't grab's.
  if (n === 1 && st.status[list[0]] === FS.done && !isUp(q)) {
    items.push({ label: 'Open', key: 'Ctrl+Enter', act: () => dlOpen({ kind: 'file', id: q.id, index: list[0] }) }, '-');
  }
  if (by.pause.length) items.push({ label: counted('Pause', by.pause), act: () => fileAction(q, st, 'pause', by.pause) });
  if (by.resume.length) items.push({ label: counted('Resume', by.resume), act: () => fileAction(q, st, 'resume', by.resume) });
  if (by.retry.length) items.push({ label: counted('Retry', by.retry), act: () => fileAction(q, st, 'retry', by.retry) });
  if (by.skip.length) items.push({ label: counted('Skip', by.skip), key: 'Delete', act: () => skipFiles(q, st, by.skip, n > 1) });
  // Their priority in the folder: the unfinished ones (DOWNLOADS-UI.md 7).
  const prioritizing = list.filter((i) => fileHasPrio(q, st, i));
  if (prioritizing.length) {
    items.push('-', { heading: 'Priority' });
    for (const [p, label] of PRIORITIES) {
      items.push({ label, checked: prioritizing.every((i) => st.prio[i] === WEIGHT_OF_PRIORITY[p]),
        act: () => setFilePriority(q, st, prioritizing, p) });
    }
  }
  if (items.length) items.push('-');
  if (isUp(q)) {
    items.push({ label: 'Show on server', act: () => showOnServer(q, list[0]) });
    items.push({ label: 'Show in Explorer', act: () => send({ type: 'showFile', id: q.id, gen: st.gen, index: list[0] }) });
    items.push({ label: n > 1 ? `Copy ${n} server paths` : 'Copy server path', act: () => copyText(list.map((i) => serverChild(q.path, st.path[i]))) });
  } else {
    items.push({ label: 'Show in folder', act: () => send({ type: 'showFile', id: q.id, gen: st.gen, index: list[0] }) });
    items.push({ label: n > 1 ? `Copy ${n} paths` : 'Copy path', act: () => copyText(list.map((i) => localPath(q, st, i))) });
  }
  const errors = list.filter((i) => st.status[i] === FS.failed && st.errors.get(i));
  if (errors.length) {
    items.push({ label: errors.length > 1 ? `Copy ${errors.length} errors` : 'Copy error',
      act: () => copyText(errors.map((i) => (n > 1 ? `${st.path[i]}: ${st.errors.get(i)}` : st.errors.get(i)))) });
  }
  return items;
}

function dlMenu() {
  const files = selectedFiles();
  if (files) return filesMenu(files.q, files.st, files.list);
  const rows = selectedDl();
  return rows.length ? downloadsMenu(rows.map((r) => dl.byId.get(r.id)).filter(Boolean)) : [];
}

// What Open does on a row (DOWNLOADS-UI.md, chunk H), only once it is finished: 'file' opens a
// file download's file or a folder's file in its app, 'folder' a folder download's folder in
// Explorer; '' for anything else (unfinished, failed, cancelled, skipped, a message row).
function dlOpenKind(r) {
  const q = r && dl.byId.get(r.id);
  if (!q || isUp(q)) return ''; // an upload's file is the user's own, not one grab wrote
  if (r.kind === 'file') {
    const st = dl.stores.get(r.id);
    return st && st.status[r.index] === FS.done ? 'file' : '';
  }
  if (r.kind !== 'dl' || q.status !== 'done') return '';
  if (q.kept) return ''; // Skip kept the user's own file: grab downloaded nothing to open
  return q.mode === 'folder' ? 'folder' : 'file';
}

// Opens a finished row (dlOpenKind). The backend finds the file from its own state, by the row's
// id (and a folder's generation and index), asks first for a program (openAsk) and says in the
// head when the file is gone or changed (downloadsNote). Whether it did anything.
function dlOpen(r) {
  const kind = dlOpenKind(r);
  if (kind === 'folder') send({ type: 'openDir', id: r.id });
  else if (kind === 'file' && r.kind === 'file') send({ type: 'openFile', id: r.id, gen: dl.stores.get(r.id).gen, index: r.index });
  else if (kind === 'file') send({ type: 'openFile', id: r.id });
  return kind !== '';
}

// The backend's question before a downloaded program, script, installer or shortcut runs: Run or
// Cancel, the focus on Cancel, Esc cancels.
function onOpenAsk(msg) {
  if (modal) return; // another question is open: this one isn't asked over it
  showModal({
    title: `Run “${msg.name}”?`,
    html: `<p>It came from ${esc(msg.server)}.</p>`,
    ok: 'Run',
    danger: true,
    // The same file again, by the same row; the backend runs it only if it is still finished.
    onOk: () => send({ type: 'openFile', id: msg.id, ...(msg.index === undefined ? {} : { gen: msg.gen, index: msg.index }), run: true }),
  });
}

// A row's buttons: the folder's ▸/▾ and the two slots.
function dlAct(r, act) {
  const q = dl.byId.get(r.id);
  if (!q) return;
  if (act === 'toggle') {
    setFolderOpen(q, !folderIsOpen(q));
  } else if (r.kind === 'file') {
    const st = dl.stores.get(r.id);
    if (!st) return;
    if (act === 'show' && isUp(q)) showOnServer(q, r.index);
    else if (act === 'show') send({ type: 'showFile', id: q.id, gen: st.gen, index: r.index });
    else if (['pause', 'resume', 'retry', 'skip'].includes(act)) fileAction(q, st, act, [r.index]);
  } else if (act === 'show' && isUp(q)) {
    showOnServer(q);
  } else if (act === 'resume') {
    resumeItem(q);
  } else {
    const type = { pause: 'pauseItem', retry: 'retryItem', cancel: 'cancelItem', show: 'openFolder', stopretry: 'stopRetry' }[act];
    if (type) send({ type, id: q.id });
  }
}

// ---- dragging a download by its ≡ handle (5.9) -----------------------------------------------
// With pointer capture: the rows under it are recycled as the body scrolls, which an HTML5 drag
// wouldn't survive. The drop goes before the next download row after the drop point, so a point
// among an open folder's files is after that folder.

function dragTarget() {
  const d = dl.drag;
  const body = $('#dl-body');
  const r = body.getBoundingClientRect();
  const y = Math.min(Math.max(d.y, r.top), r.bottom) - r.top + body.scrollTop;
  const n = dl.n;
  let k = Math.max(0, Math.min(n, Math.round(y / DL_ROW))); // the gap above row k
  if (k < n) { // on to the next download row: past message rows and an open folder's files
    let e = dlEntryAt(k);
    if (dl.starts[e] < k) ++e;
    while (e < dl.top.length && dl.top[e].kind !== 'dl') ++e;
    k = e < dl.top.length ? dl.starts[e] : n;
  }
  const before = k < n ? dlRow(k).id : 0;
  const ids = state.queue.map((q) => q.id);
  const at = ids.indexOf(d.id);
  const next = at >= 0 && at + 1 < ids.length ? ids[at + 1] : 0;
  d.before = at < 0 || before === d.id || before === next ? undefined : before; // undefined: it stays
  const mark = $('#dl-drop');
  mark.hidden = d.before === undefined;
  mark.style.transform = `translateY(${k * DL_ROW}px)`;
}

// Near the body's top or bottom edge the list scrolls, faster the closer the pointer.
function dragScroll() {
  const d = dl.drag;
  if (!d) return;
  const body = $('#dl-body');
  const r = body.getBoundingClientRect();
  const step = d.y < r.top + DL_ROW ? -Math.min(20, Math.ceil((r.top + DL_ROW - d.y) / 3))
    : d.y > r.bottom - DL_ROW ? Math.min(20, Math.ceil((d.y - r.bottom + DL_ROW) / 3)) : 0;
  const before = body.scrollTop;
  if (step) body.scrollTop += step;
  if (!step || body.scrollTop === before) { d.scroll = 0; return; }
  renderDlBody();
  dragTarget();
  d.scroll = requestAnimationFrame(dragScroll);
}

function endDrag(drop) {
  const d = dl.drag;
  if (!d) return;
  dl.drag = null;
  cancelAnimationFrame(d.scroll);
  d.el.pinned = false;
  document.documentElement.classList.remove('dl-dragging');
  $('#dl-drop').hidden = true;
  if (drop && d.moved && d.before !== undefined) {
    dl.moving = { id: d.id, order: state.queue.map((q) => q.id).join() };
    send({ type: 'moveItem', id: d.id, before: d.before });
  }
  renderDlBody();
}

{
  const body = $('#dl-body');
  body.addEventListener('scroll', scheduleDl, { passive: true });
  const observer = new ResizeObserver(() => { updateDlStep(); scheduleDl(); });
  observer.observe(body);
  observer.observe($('#downloads'));

  body.addEventListener('mousedown', (ev) => {
    const el = ev.target.closest('.dl-row');
    const r = rowOfEl(el);
    // A double-click's first press, kept only until the next press or key of any kind: a stale one
    // never pairs with a later press.
    const first = dl.press;
    dl.press = null;
    if (!r) {
      // The blank part under the rows (SELECTION.md 3.11, 3.15 item 12): a left press unselects, as
      // in Browse and Explorer, two or more with the head's Undo; the cursor stays the keyboard's
      // place. Not with Ctrl or Shift, nor the right or middle button, nor on the scroll bar, which
      // scrolls and gives the table the focus, as before.
      if (el || ev.button !== 0 || ev.ctrlKey || ev.shiftKey || onDlScrollBar(ev)) return;
      ev.preventDefault();
      dlFocus();
      dlUnselect();
      return;
    }
    if (ev.button !== 0 && ev.button !== 2) return;
    // A row's button acts on its click but never takes the focus: the table keeps it (one tab
    // stop, 5.8), so Delete and Alt+arrows go on working and no key lands on a recycled row.
    if (ev.target.closest('button')) { ev.preventDefault(); dlFocus(); return; }
    // The priority opens; the grip drags (in the queue order; sorted, it is part of the row).
    if (ev.target.closest('select') || (ev.target.closest('.dl-grip') && !dlSort.key)) return;
    ev.preventDefault();
    const before = dlSnap(); // with the cursor where it was, for Ctrl+Z
    const dropped = dl.dropped;
    setDlCursor(r); // first: taking the focus would otherwise put the cursor on a row in view
    dlFocus();
    // Right-click: a row outside the selection becomes the selection; inside, it stays.
    if (ev.button === 2) { if (!isSel(r)) selectDl(r, { before }); else renderDlBody(); return; }
    const plain = !ev.ctrlKey && !ev.shiftKey;
    // A double-click opens a finished file (chunk H), by the second press's click count, as in
    // Browse; a folder's row and an unfinished one do nothing more than a click. An upload's row
    // (or file) opens Browse where it goes. Two or more rows selected before its first press on
    // that row stay so (SELECTION.md 3.11): that press's change is put back. As in Browse, both
    // presses must be on the same row: a second press alone (its first closed a menu over the
    // table, or the rows moved between them) is a click.
    const opens = ev.detail === 2 && plain && !!first && first.key === r.key && dlDoubleOpens(r);
    if (opens && first.count >= 2) dlPutBack(first);
    else selectDl(r, { toggle: ev.ctrlKey, extend: ev.shiftKey, before });
    if (plain && ev.detail <= 1) dl.press = { key: r.key, before, dropped, count: before.sel.size + filesShownOf(before.fsel) };
    if (opens) {
      const q = dl.byId.get(r.id);
      if (dlOpenKind(r) === 'file') dlOpen(r);
      else showOnServer(q, r.kind === 'file' ? r.index : null);
    }
  });
  body.addEventListener('contextmenu', (ev) => {
    const r = rowOfEl(ev.target.closest('.dl-row'));
    if (!r) return;
    ev.preventDefault();
    if (!isSel(r)) selectDl(r); // on a button or the priority
    const items = dlMenu();
    if (items.length) showMenu(ev.clientX, ev.clientY, items);
  });
  body.addEventListener('click', (ev) => {
    const btn = ev.target.closest('button[data-act]');
    const r = btn && rowOfEl(btn.closest('.dl-row'));
    if (r) dlAct(r, btn.dataset.act);
  });
  body.addEventListener('change', (ev) => {
    if (!ev.target.matches('.dl-prio')) return;
    const r = rowOfEl(ev.target.closest('.dl-row'));
    if (r && r.kind === 'dl') send({ type: 'setPriority', id: r.id, priority: ev.target.value });
    if (r && r.kind === 'file') {
      const q = dl.byId.get(r.id);
      const st = dl.stores.get(r.id);
      if (q && st) setFilePriority(q, st, [r.index], ev.target.value);
    }
    dlFocus(); // back to the table: its element may show another row later
  });

  // The body scrolls but is no Tab stop of its own (tabindex -1: a scroller without one would be
  // one); a click on its empty part or its scrollbar gives the focus to the table.
  body.addEventListener('focus', dlFocus);
  const grid = $('#queue');
  // Tabbed to without a cursor: the selection's first row, or the first row in view. Drawn in the
  // next frame: the focus can come from inside renderDlBody (a recycled row's button).
  grid.addEventListener('focus', () => {
    if (dlIndexOf(dl.cursor) !== undefined || !dl.n) return;
    const i = firstSelected() ?? Math.min(dl.n - 1, Math.ceil(body.scrollTop / DL_ROW));
    setDlCursor(dlRow(i));
    scheduleDl();
  });
  // The keys (5.8): the cursor goes through the rows, Shift extends the selection, Ctrl moves the
  // cursor alone, Ctrl+Space toggles its row; → and ← open and fold folders; Enter shows a
  // finished download, Ctrl+Enter opens it (chunk H); Delete cancels or skips; Alt+↑/↓ moves a
  // waiting download; Shift+F10 or the menu key opens the menu; Esc unselects two or more, Ctrl+Z
  // brings back what a step took (SELECTION.md 3.11). Space is left free (Browse plays with it).
  grid.addEventListener('keydown', (ev) => {
    if (ev.target !== grid || modal) return; // a title's button keeps its own keys
    if (!['Shift', 'Control', 'Alt', 'Meta'].includes(ev.key)) {
      dl.keyAt = performance.now(); // holds a new order
      dl.press = null; // a key between two presses makes them no double-click
    }
    const n = dl.n;
    const at = dlIndexOf(dl.cursor);
    const r = at === undefined ? null : dlRow(at);
    const page = Math.max(1, Math.floor(body.clientHeight / DL_ROW) - 1);
    const move = { ArrowDown: 1, ArrowUp: -1, PageDown: page, PageUp: -page }[ev.key];
    if (ev.altKey && !ev.ctrlKey && !ev.shiftKey && (ev.key === 'ArrowUp' || ev.key === 'ArrowDown')) {
      ev.preventDefault();
      ev.stopPropagation();
      const rows = dl.fsel ? [] : selectedDl();
      const q = rows.length === 1 && rows[0].kind === 'dl' ? dl.byId.get(rows[0].id) : null;
      if (!q || !waiting(q)) return;
      if (dlSort.key) dlNote(`Moves follow the queue order: ${dlQueueOrderHint()}.`);
      else moveDownload(q.id, ev.key === 'ArrowUp' ? 'up' : 'down');
    } else if (ev.altKey || ev.metaKey) {
      // not the table's
    } else if (ev.key === 'Escape' && !ev.ctrlKey && dlSelCount() >= 2) {
      // Esc with two or more selected unselects them, the head's Undo bringing them back, and does
      // nothing else (SELECTION.md 3.11): not the window's Esc (Settings, a search). With one row
      // selected or none it goes on there, as before: every click in the table selects a row.
      ev.preventDefault();
      ev.stopPropagation();
      dlUnselect();
    } else if (ctrlLetter(ev, 'z') && ev.ctrlKey && !ev.shiftKey) {
      // Undo: the rows the last drop took, while they are in the table; again, back. A held key
      // doesn't swap back and forth.
      ev.preventDefault();
      if (!ev.repeat) dlUndo();
    } else if (move !== undefined && n) {
      ev.preventDefault();
      moveDlCursor(at === undefined ? 0 : at + move, { extend: ev.shiftKey, keep: ev.ctrlKey && !ev.shiftKey });
    } else if ((ev.key === 'Home' || ev.key === 'End') && n) {
      ev.preventDefault();
      moveDlCursor(ev.key === 'Home' ? 0 : n - 1, { extend: ev.shiftKey, keep: ev.ctrlKey && !ev.shiftKey });
    } else if ((ev.key === 'ArrowRight' || ev.key === 'ArrowLeft') && !ev.ctrlKey && !ev.shiftKey) {
      ev.preventDefault();
      if (r) (ev.key === 'ArrowRight' ? dlRight : dlLeft)(r);
    } else if (ev.key === ' ') {
      ev.preventDefault(); // nothing scrolls
      if (ev.ctrlKey && r) selectDl(r, { toggle: true });
    } else if (ctrlLetter(ev, 'a') && ev.ctrlKey && !ev.shiftKey) {
      ev.preventDefault();
      selectDlLevel();
    } else if (ev.key === 'Enter' && !ev.ctrlKey && !ev.shiftKey) {
      ev.preventDefault();
      const q = r && r.kind === 'dl' ? dl.byId.get(r.id) : null;
      const st = r && r.kind === 'file' ? dl.stores.get(r.id) : null;
      const fq = st ? dl.byId.get(r.id) : null;
      if (q && (q.status === 'done' || q.status === 'skipped')) {
        if (isUp(q)) showOnServer(q); else send({ type: 'openFolder', id: q.id });
      } else if (st && st.status[r.index] === FS.done) {
        if (fq && isUp(fq)) showOnServer(fq, r.index); else send({ type: 'showFile', id: r.id, gen: st.gen, index: r.index });
      }
    } else if (ev.key === 'Enter' && ev.ctrlKey && !ev.shiftKey) {
      ev.preventDefault();
      if (r) dlOpen(r); // the cursor's row, once finished
    } else if (ev.key === 'Delete' && !ev.ctrlKey) {
      ev.preventDefault();
      deleteSelection();
    } else if ((ev.key === 'F10' && ev.shiftKey) || ev.key === 'ContextMenu') {
      ev.preventDefault();
      if (!hasSel() && r) selectDl(r); // nothing selected: the cursor row
      const first = firstSelected();
      if (first === undefined) return;
      // At the cursor row when it is selected, else at the first selected one.
      const key = r && isSel(r) ? r.key : dlRow(first).key;
      dlKeepInView(dlIndexOf(key));
      renderDlBody();
      const box = dl.bound.get(key).getBoundingClientRect();
      showMenu(box.left + 40, box.bottom, dlMenu(), true);
    }
  });
  // A new order waiting for the pointer to leave the table comes once it has (5.6).
  grid.addEventListener('pointerenter', () => { dlSort.over = true; });
  grid.addEventListener('pointerleave', () => { dlSort.over = false; dlRecheck(); });

  body.addEventListener('pointerdown', (ev) => {
    const grip = ev.target.closest('.dl-grip');
    const el = grip && grip.closest('.dl-row');
    const r = rowOfEl(el);
    if (!r || r.kind !== 'dl' || ev.button !== 0 || dl.drag || dlSort.key) return;
    ev.preventDefault();
    closeMenu();
    grip.setPointerCapture(ev.pointerId);
    el.pinned = true;
    dl.drag = { id: r.id, key: r.key, pointerId: ev.pointerId, el, y0: ev.clientY, y: ev.clientY, moved: false, before: undefined, scroll: 0 };
  });
  body.addEventListener('pointermove', (ev) => {
    const d = dl.drag;
    if (!d || ev.pointerId !== d.pointerId) return;
    d.y = ev.clientY;
    if (!d.moved) {
      if (Math.abs(d.y - d.y0) < 4) return;
      d.moved = true;
      document.documentElement.classList.add('dl-dragging');
      renderDlBody();
    }
    dragTarget();
    if (!d.scroll) dragScroll();
  });
  body.addEventListener('pointerup', (ev) => { if (dl.drag && ev.pointerId === dl.drag.pointerId) endDrag(true); });
  body.addEventListener('pointercancel', (ev) => { if (dl.drag && ev.pointerId === dl.drag.pointerId) endDrag(false); });
  body.addEventListener('lostpointercapture', (ev) => { if (dl.drag && ev.pointerId === dl.drag.pointerId) endDrag(false); });
}

// A short note in the Downloads head, in place of the summary for `ms` (also in a narrow head).
// Not the footer's flash: Settings or a running activity can hide that while the table has the keys.
// `act`: its own action beside it while it shows ({ label, title, picks, run }: the selection's Undo,
// SELECTION.md 3.11); a later note takes its place.
let dlNoteTimer = 0;
let dlNoteAct = null;
function dlNote(text, ms = 6000, act = null) {
  const note = $('#dl-note');
  const box = $('#dl-note-act-box');
  clearTimeout(dlNoteTimer);
  dlNoteAct = act;
  note.hidden = false;
  note.textContent = text;
  note.title = act && act.title ? `${text}\n${act.title}` : text;
  box.hidden = !act;
  box.title = act && act.title ? act.title : '';
  $('#dl-note-act').textContent = act ? act.label : '';
  $('#downloads').classList.add('noting');
  $('#downloads').classList.toggle('undoing', !!act && !!act.picks);
  dlNoteTimer = setTimeout(dlNoteEnd, ms);
}

// The note gone, the summary back.
function dlNoteEnd() {
  const note = $('#dl-note');
  clearTimeout(dlNoteTimer);
  dlNoteAct = null;
  note.hidden = true;
  note.textContent = '';
  note.title = '';
  $('#dl-note-act-box').hidden = true;
  $('#downloads').classList.remove('noting', 'undoing');
}

// The note's action (the selection's Undo), as Browse's footer Undo: a press leaves the focus in the
// table (unless a field was being typed in), so the arrows and Ctrl+Z go on there; pressed by keys it
// hands the focus back to the table as it goes; a double-click's second click doesn't press it again.
$('#dl-note-act').addEventListener('mousedown', (ev) => {
  ev.preventDefault();
  if (!textField(document.activeElement)) dlFocus();
});
$('#dl-note-act').addEventListener('click', (ev) => {
  const act = dlNoteAct;
  if (!act || $('#dl-note').hidden || ev.detail > 1) return;
  if (document.activeElement === ev.currentTarget) dlFocus();
  dlNoteEnd();
  act.run();
});

// 'Go to running' (decision 2): the next row downloading now below the one it went to last (or
// below the top of the view, once scrolled since), around to the first: a running file of an open
// folder, or a running download that isn't one. A folded running folder opens, and the jump comes
// once its files are in.
function goToRunning() {
  const body = $('#dl-body');
  const from = body.scrollTop === dl.lastRunTop ? dl.lastRun : Math.floor(body.scrollTop / DL_ROW) - 1;
  let first = -1;
  let next = -1;
  const consider = (i) => {
    if (first < 0) first = i;
    if (next < 0 && i > from) next = i;
  };
  let folded = null;
  for (let k = 0; k < dl.top.length && next < 0; ++k) {
    const e = dl.top[k];
    if (e.kind === 'dl') {
      const q = dl.byId.get(e.id);
      if (!q || q.status !== 'running') continue;
      if (!q.files) consider(dl.starts[k]);
      else if (!folderIsOpen(q) && !folded) folded = q;
    } else if (e.kind === 'block') {
      const st = dl.stores.get(e.id);
      for (let p = 0; p < st.view.length; ++p) {
        if (st.status[st.view[p]] !== FS.running) continue;
        consider(dl.starts[k] + p);
        if (next >= 0) break;
      }
    }
  }
  const target = next >= 0 ? next : first;
  if (target < 0) {
    if (folded) {
      dl.goPending = folded.id;
      setFolderOpen(folded, true);
    } else {
      dlNote('Nothing is downloading now.', 3000);
    }
    return;
  }
  body.scrollTop = Math.max(0, (target - 1) * DL_ROW); // the second row in view
  dl.lastRun = target;
  dl.lastRunTop = body.scrollTop;
  renderDlBody();
}

// Show: All / Unfinished / Failed (decision 2) / Downloads / Uploads, for this session: rows that no
// longer pass dim and leave at most once a second, never while the pointer is over the table.
function setDlShow(show) {
  dl.show = ['unfinished', 'failed', 'downloads', 'uploads'].includes(show) ? show : 'all';
  $('#dl-show').value = dl.show;
  showDlOrder();
}

function renderQueue() {
  const panel = $('#downloads');
  // Hidden with an empty queue, its grip with it; back at the saved split.
  const shown = !panel.hidden;
  panel.hidden = state.queue.length === 0;
  if (!shown && !panel.hidden) applySplit();
  dl.byId = new Map(state.queue.map((q) => [q.id, q]));
  for (const id of folderOpen.keys()) if (!dl.byId.has(id)) folderOpen.delete(id);
  syncWatches();
  updateDlOrder();
  // A download the user moved that was the first in view: the view stays, the rows move.
  const m = dl.moving;
  if (m && state.queue.map((q) => q.id).join() !== m.order) {
    dl.moving = null;
    if (dl.viewDl === `d${m.id}`) dl.viewKey = '';
  }
  buildDlRows();
  if (!panel.hidden) {
    updateDlStep();
    renderDlBody();
    if (dl.drag && dl.drag.moved) dragTarget(); // rows may have come or gone under the pointer
    const f = dl.follow;
    if (f && state.queue.map((q) => q.id).join() !== f.order) {
      dl.follow = null;
      const i = dlIndexOf(`d${f.id}`);
      if (i !== undefined) { dlKeepInView(i); renderDlBody(); }
    }
  }
  const count = (st) => state.queue.filter((q) => q.status === st).length;
  const uploading = state.queue.filter((q) => q.status === 'running' && isUp(q)).length;
  const running = count('running');
  const queued = count('queued');
  const paused = count('paused');
  // When done's Moves (AFTER-DOWNLOAD.md section 9): waiting for their turn or moving, as the tray
  // counts them; paused (Resume all resumes those without a question).
  const moving = state.queue.filter(moveBusy).length;
  const movesPaused = state.queue.filter(movePaused).length;
  const moveHeld = state.queue.filter((q) => movePaused(q) && !moveAsks(q)).length;
  // The title stays "Downloads"; running uploads have their own count (UPLOADS.md decision 2).
  const parts = [];
  if (running - uploading) parts.push(`${running - uploading} running`);
  if (queued) parts.push(`${queued} queued`);
  if (paused) parts.push(`${paused} paused`);
  if (uploading) parts.push(`${uploading} uploading`);
  if (moving) parts.push(`${moving} moving`);
  if (movesPaused) parts.push(`${movesPaused} ${movesPaused === 1 ? 'move' : 'moves'} paused`);
  const summary = parts.join(' · ');
  if ($('#dl-summary').textContent !== summary) $('#dl-summary').textContent = summary; // announced when it changes
  $('#downloads .title').title = summary; // a narrow panel shows it only here
  // Pause all while anything runs or waits (a Move too); otherwise Resume all for paused ones.
  const pauseAll = $('#pause-all');
  const active = running + queued + moving;
  const resuming = active === 0 && paused + moveHeld > 0;
  pauseAll.textContent = resuming ? 'Resume all' : 'Pause all';
  pauseAll.dataset.act = resuming ? 'resumeAll' : 'pauseAll';
  pauseAll.disabled = active + paused + moveHeld === 0;
  $('#cancel-all').disabled = running + queued + paused + count('failed') + state.queue.filter(moveCancels).length === 0;
  // A finished row whose Move waits, moves or is paused stays: Clear finished leaves it.
  $('#clear-finished').disabled = !state.queue.some((q) => ['done', 'failed', 'cancelled'].includes(q.status) && !moveCancels(q));
  $('#dl-go').disabled = running === 0;
  renderParallel();
  renderTotalSpeed();
}

// The backend's 'queue': every download (they came, went or moved, or the page loaded).
function onQueue(msg) {
  state.queue = msg.items;
  if (msg.parallel) state.parallel = msg.parallel;
  renderQueue();
}

// The backend's 'queueDelta': only the downloads whose row changed, in their places.
function onQueueDelta(msg) {
  const at = new Map(state.queue.map((q, k) => [q.id, k]));
  for (const item of msg.items) {
    const k = at.get(item.id);
    if (k !== undefined) state.queue[k] = item;
  }
  if (msg.parallel) state.parallel = msg.parallel;
  renderQueue();
}

// ---- when the queue ends (AFTER-DOWNLOAD.md part B, chunk 4b) ----------------------------------
//
// What grab does when the queue ends: Do nothing, Close grab, Sleep, Hibernate or Shut down, once
// (decision 6: back to Do nothing after it acts, after Cancel and at every start). Chosen here in the
// Downloads head (decision 7), "Then: Sleep", and in the tray menu. The host holds the choice and its
// countdown: its whenDone ({ action, power, countdown?, error? }; init's whenDone the same) says how
// things stand, on every change and each second of a countdown. The countdown shows over everything,
// an open dialog too (3.15).

const WHEN_DONE = [['none', 'Do nothing'], ['close', 'Close grab'], ['sleep', 'Sleep'], ['hibernate', 'Hibernate'], ['shutdown', 'Shut down']];
const whenDoneLabel = (a) => (WHEN_DONE.find(([k]) => k === a) || WHEN_DONE[0])[1];
// The countdown's words for each action: its Now button, and what happens at 0 ("… in 0:47.").
const WHEN_DONE_NOW = { close: 'Close now', sleep: 'Sleep now', hibernate: 'Hibernate now', shutdown: 'Shut down now' };
const WHEN_DONE_GOING = { close: 'grab closes in', sleep: 'The PC goes to sleep in', hibernate: 'The PC hibernates in',
  shutdown: 'The PC shuts down in' };
// `menu`: its menu is open; `pressed`: the press on the control closed it (the click then doesn't
// open it again); `back`: where the focus goes when the countdown goes.
const wd = { menu: false, pressed: false, back: null };

function onWhenDone(msg) {
  if (!msg || typeof msg !== 'object') return;
  const w = state.whenDone;
  const was = JSON.stringify([w.action, w.power]);
  w.action = WHEN_DONE.some(([k]) => k === msg.action) ? msg.action : 'none';
  if (msg.power && typeof msg.power === 'object') w.power = msg.power;
  const c = msg.countdown;
  w.countdown = c && typeof c === 'object' && WHEN_DONE_NOW[c.action] ? c : null;
  renderWhenDone();
  // Its menu open (the host's answer to whenDoneLook, or the tray's choice): built again from the news.
  if (wd.menu && !w.countdown && JSON.stringify([w.action, w.power]) !== was) refreshWhenDoneMenu();
  if (typeof msg.error === 'string' && msg.error) whenDoneRefused(msg.error);
}

// Why a choice was refused, or Windows refused the act: beside the summary, unless the banner says it
// already (the host's "error" for Windows' refusal comes first).
function whenDoneRefused(text) {
  if (!$('#banner').hidden && $('#banner .banner-text').textContent === bidiVisible(text)) return;
  // An empty list hides the panel; a narrow head has no room for the note: the banner says it.
  if ($('#downloads').hidden || $('#downloads').classList.contains('narrow-head')) showBanner(text);
  else dlNote(text, 8000);
}

function renderWhenDone() {
  const w = state.whenDone;
  const label = whenDoneLabel(w.action);
  const btn = $('#when-done');
  $('#when-done-word').textContent = label;
  btn.classList.toggle('armed', w.action !== 'none');
  btn.setAttribute('aria-label', `Then: ${label}`);
  btn.title = w.action === 'none'
    ? 'When the queue ends: Do nothing. A choice is for once; paused rows and failures don\'t hold it.'
    : `When the queue ends (once): ${label}. Paused rows and failures don't hold it.`;
  renderWhenDoneCountdown();
}

// The choices, each one this PC can do (the host's power), the others greyed with the host's reason.
function whenDoneMenu() {
  const w = state.whenDone;
  return WHEN_DONE.map(([a, label]) => {
    const o = a === 'none' || a === 'close' ? { offered: true, ready: true } : (w.power[a] || { offered: false, ready: false });
    const can = !!o.offered && !!o.ready;
    return { label, checked: w.action === a, disabled: !can, why: can ? '' : String(o.why || ''), act: () => chooseWhenDone(a) };
  });
}

function chooseWhenDone(action) {
  if (action === state.whenDone.action) return; // armed again from now would forget an end already seen
  send({ type: 'whenDone', action });
}

// `byKeys`: Enter, Space or ↓ on the control: the current choice shaded. By the mouse nothing is,
// until the pointer is on an entry.
function openWhenDoneMenu(byKeys) {
  const btn = $('#when-done');
  if (!wd.menu) send({ type: 'whenDoneLook' }); // who else is signed in, looked at again: its answer may change the menu
  const r = btn.getBoundingClientRect();
  showMenu(r.left, r.bottom + 2, whenDoneMenu(), byKeys);
  wd.menu = true;
  btn.setAttribute('aria-expanded', 'true');
  menuClosed = () => {
    wd.menu = false;
    btn.setAttribute('aria-expanded', 'false');
  };
  const current = byKeys ? $('#menu').querySelector('button[aria-checked="true"]:not(:disabled)') : null;
  if (current) current.focus();
}

// The open menu built again (the host's power data changed while it was open), the shaded entry
// and where the focus goes back kept.
function refreshWhenDoneMenu() {
  const menu = $('#menu');
  const shaded = menu.contains(document.activeElement) ? document.activeElement.dataset.i : undefined;
  const back = menuReturn;
  openWhenDoneMenu(false);
  menuReturn = back;
  const again = shaded === undefined ? null : menu.querySelector(`button[data-i="${shaded}"]:not(:disabled)`);
  if (again) again.focus();
}

// The countdown, while the host's whenDone has one: "The queue is done", what it came to, the
// notes, "The PC goes to sleep in 0:47.", and Sleep now and Cancel.
function renderWhenDoneCountdown() {
  const c = state.whenDone.countdown;
  const overlay = $('#when-done-overlay');
  if (!c) {
    if (overlay.hidden) return;
    overlay.hidden = true;
    const back = wd.back;
    wd.back = null;
    if (back && back !== document.body && back.isConnected) back.focus({ preventScroll: true });
    return;
  }
  const count = (n) => (Number.isFinite(n) && n > 0 ? n : 0);
  const counts = [[c.downloaded, 'downloaded'], [c.uploaded, 'uploaded'], [c.failed, 'failed']]
    .filter(([n]) => count(n)).map(([n, what]) => `${n} ${what}`);
  $('#wd-counts').textContent = counts.length ? `${counts.join(', ')}.` : '';
  $('#wd-notes').replaceChildren(...(Array.isArray(c.notes) ? c.notes : []).map((n) => {
    const li = document.createElement('li');
    li.textContent = String(n);
    return li;
  }));
  $('#wd-going').textContent = `${WHEN_DONE_GOING[c.action]} ${fmtClock(Math.max(0, Math.round(count(c.left))))}.`;
  $('#wd-now').textContent = WHEN_DONE_NOW[c.action];
  if (!overlay.hidden) return;
  // A menu open under it goes; the focus comes back where it was (in an open dialog, say).
  const a = document.activeElement;
  wd.back = a instanceof Element && a.closest('#menu, #submenu') ? menuReturn : a;
  closeMenu();
  overlay.hidden = false;
  $('#wd-cancel').focus({ preventScroll: true });
}

const cancelWhenDone = () => send({ type: 'whenDoneCancel' });

{
  const btn = $('#when-done');
  // The press that closes its open menu (the window's own mousedown closes it first) only closes it.
  window.addEventListener('mousedown', (ev) => {
    wd.pressed = wd.menu && ev.target instanceof Element && !!ev.target.closest('#when-done');
  }, true);
  btn.addEventListener('click', (ev) => {
    // Only a pointer's click: a press dragged off the control left the flag, and Enter or Space opens.
    const pressed = wd.pressed && ev.detail !== 0;
    wd.pressed = false;
    if (pressed) return;
    openWhenDoneMenu(ev.detail === 0); // 0: Enter or Space
  });
  btn.addEventListener('keydown', (ev) => {
    if (ev.key !== 'ArrowDown' && ev.key !== 'ArrowUp') return;
    ev.preventDefault();
    openWhenDoneMenu(true);
  });
  $('#wd-now').addEventListener('click', () => send({ type: 'whenDoneNow' }));
  $('#wd-cancel').addEventListener('click', cancelWhenDone);
  // A press outside the box leaves the focus on its buttons.
  $('#when-done-overlay').addEventListener('mousedown', (ev) => {
    if (!(ev.target instanceof Element) || !ev.target.closest('.wd-box button')) ev.preventDefault();
  });
  // While it shows, no key reaches the window under it: Esc is Cancel, Tab goes between its two
  // buttons, Enter and Space press the one with the focus. First of all (the window's capture).
  window.addEventListener('keydown', (ev) => {
    if ($('#when-done-overlay').hidden) return;
    ev.stopImmediatePropagation();
    const buttons = [$('#wd-now'), $('#wd-cancel')];
    if (ev.key === 'Escape') {
      ev.preventDefault();
      cancelWhenDone();
    } else if (ev.key === 'Tab') {
      ev.preventDefault();
      (document.activeElement === buttons[1] ? buttons[0] : buttons[1]).focus();
    } else if (!buttons.includes(document.activeElement)) {
      ev.preventDefault();
    }
  }, true);
}

// ---- the split between the view above (Browse or Settings) and Downloads -----------------------

// The Downloads panel's share of H, the height the view above and the panel take together: what
// gui.json keeps (0.15–0.85, 0.45 by default), the same in Browse and Settings, so it survives
// resizing, maximizing and DPI changes. The panel's height follows from it, within limits applied
// again on every resize: Downloads keeps its head, the table's header row and 3 rows; the view
// above its fixed parts and 4 rows of its list. When both don't fit (a small window with a
// banner), Downloads gives way first, down to 1 row, then the list above shrinks.
// It moves by the grip on the panel's top edge (the separator, with the keys) and by the head's
// free space (splitZone).
const SPLIT = { def: 0.45, min: 0.15, max: 0.85 };
const SPLIT_SLOP = 3; // px a press moves before it drags: a click stays a click
const DL_HEAD_ROW = 26; // the Downloads table's header row and rows (DOWNLOADS-UI.md 5.1)
const DL_ROW = 28;
const LIST_MIN = 4 * ROW;
// `share` as last set (by gui.json, a drag, a key or a reset) and `saved` as last sent; `px` the
// panel's height now; `drag` while the mouse holds the grip or the head (`moved` once past the
// slop); `movedAt` when a drag last ended; `zonePresses` how many presses in a row landed on a zone
// (a double-click resets only when both did); `loaded` once the first init set it.
const split = { share: SPLIT.def, saved: SPLIT.def, px: 0, drag: null, movedAt: -1e9, zonePresses: 0, loaded: false,
  keyTimer: 0 };

// The height of `box`'s parts that don't stretch: its shown, in-flow children but `list`, and of
// the one holding `list` only its own borders, padding and other children.
function fixedHeight(box, list) {
  let sum = 0;
  for (const el of box.children) {
    if (el === list) continue;
    const cs = getComputedStyle(el);
    if (cs.display === 'none' || cs.position === 'absolute' || cs.position === 'fixed') continue;
    sum += parseFloat(cs.marginTop) + parseFloat(cs.marginBottom);
    if (el.contains(list)) {
      sum += parseFloat(cs.borderTopWidth) + parseFloat(cs.borderBottomWidth) + parseFloat(cs.paddingTop) +
        parseFloat(cs.paddingBottom) + fixedHeight(el, list);
    } else {
      sum += el.getBoundingClientRect().height;
    }
  }
  return sum;
}

// H and the panel's least and greatest height now, in px.
function splitLimits() {
  const view = settings.open ? $('#settings-view') : $('#search-view');
  const list = settings.open ? $('#settings-view .settings-body') : $('#results');
  const panel = $('#downloads');
  const H = document.body.clientHeight - view.getBoundingClientRect().top - $('.bar.status').getBoundingClientRect().height;
  const ps = getComputedStyle(panel);
  const around = parseFloat(ps.marginTop) + parseFloat(ps.marginBottom);
  const room = H - around - fixedHeight(view, list) - LIST_MIN; // the most Downloads may take
  const head = $('.downloads-head').getBoundingClientRect().height + parseFloat(ps.borderTopWidth) +
    parseFloat(ps.borderBottomWidth) + DL_HEAD_ROW;
  let lo = room >= head + 3 * DL_ROW ? head + 3 * DL_ROW : Math.max(head + DL_ROW, room);
  let hi = Math.max(lo, room);
  lo = Math.ceil(Math.max(lo, Math.min(SPLIT.min * H, hi)));
  hi = Math.max(lo, Math.floor(Math.min(hi, Math.max(SPLIT.max * H, lo))));
  return { H, lo, hi };
}

// Sets the panel's height to `px` within `lim`; returns the height set.
function setSplitPx(px, lim) {
  px = Math.min(lim.hi, Math.max(lim.lo, Math.round(px)));
  if (px !== split.px) {
    split.px = px;
    $('#downloads').style.setProperty('--dl-h', `${px}px`);
  }
  // Its value is the view above's share, in %, as the separator's own pane.
  const grip = $('#split-grip');
  const pct = (h) => String(Math.round(100 * (1 - h / lim.H)));
  grip.setAttribute('aria-valuenow', pct(px));
  grip.setAttribute('aria-valuemin', pct(lim.hi));
  grip.setAttribute('aria-valuemax', pct(lim.lo));
  return px;
}

function applySplit() {
  if ($('#downloads').hidden) return;
  const lim = splitLimits();
  setSplitPx(split.share * lim.H, lim);
}

// A share from the panel's height now, kept for gui.json once the mouse or the keys let go.
function takeSplit(px, lim) {
  split.share = Math.round((10000 * px) / lim.H) / 10000;
}

function saveSplit() {
  if (split.share === split.saved) return;
  split.saved = split.share;
  send({ type: 'prefs', split: split.share });
}

function resetSplit() {
  clearTimeout(split.keyTimer);
  split.share = SPLIT.def;
  applySplit();
  saveSplit();
}

// Where a press moves the split: the grip, or the Downloads head's free space (the head itself, its
// title and its spacer), never one of its controls or texts (Show, Go to running, At once, Pause
// all, Cancel all, Clear finished, the summary, the note).
function splitZone(target) {
  const head = $('.downloads-head');
  return target === $('#split-grip') || target === head ||
    (target.parentElement === head && target.matches('.title, .spacer'));
}

{
  const grip = $('#split-grip');
  const head = $('.downloads-head');
  const endDrag = (ev) => {
    const d = split.drag;
    if (!d || ev.pointerId !== d.id) return;
    split.drag = null;
    if (d.moved) { // a click changes nothing
      split.movedAt = performance.now();
      grip.classList.remove('dragging');
      document.documentElement.classList.remove('split-drag');
      saveSplit();
    }
    applySplit(); // limits that changed during the press take effect now
  };
  // Every press, wherever it lands: a double-click whose first press was on a control (the second
  // drifting a pixel or two off it) is no reset.
  document.addEventListener('pointerdown', (ev) => {
    split.zonePresses = ev.button === 0 && splitZone(ev.target) ? split.zonePresses + 1 : 0;
  }, true);
  for (const el of [grip, head]) {
    // The mouse leaves the focus where it was (the arrow keys go on moving in Browse); Tab reaches
    // the grip.
    el.addEventListener('mousedown', (ev) => { if (splitZone(ev.target)) ev.preventDefault(); });
    el.addEventListener('pointerdown', (ev) => {
      if (ev.button !== 0 || split.drag || !splitZone(ev.target)) return;
      split.drag = { id: ev.pointerId, y: ev.clientY, px: split.px, lim: splitLimits(), moved: false };
      el.setPointerCapture(ev.pointerId);
    });
    // The panel's edge follows the pointer from the press on, once it moved past the slop.
    el.addEventListener('pointermove', (ev) => {
      const d = split.drag;
      if (!d || ev.pointerId !== d.id) return;
      const dy = ev.clientY - d.y;
      if (!d.moved) {
        if (Math.abs(dy) < SPLIT_SLOP) return;
        d.moved = true;
        grip.classList.add('dragging');
        document.documentElement.classList.add('split-drag');
      }
      takeSplit(setSplitPx(d.px - dy, d.lim), d.lim);
    });
    el.addEventListener('pointerup', endDrag);
    el.addEventListener('pointercancel', endDrag);
    el.addEventListener('lostpointercapture', endDrag);
    // Back to the default when both presses were on a zone; not for the second click of a drag that
    // just ended.
    el.addEventListener('dblclick', (ev) => {
      if (splitZone(ev.target) && split.zonePresses >= 2 && !split.drag && performance.now() - split.movedAt > 500) {
        resetSplit();
      }
    });
  }
  // ↑/↓ move it 16 px, PgUp/PgDn a tenth of H, Home/End to the ends (Home: the list above at its
  // smallest); Enter goes back to the default.
  grip.addEventListener('keydown', (ev) => {
    if (ev.altKey || ev.ctrlKey || ev.metaKey || split.drag) return;
    if (ev.key === 'Enter') {
      ev.preventDefault();
      resetSplit();
      return;
    }
    const lim = splitLimits();
    const page = Math.round(lim.H / 10);
    const to = { ArrowUp: split.px + 16, ArrowDown: split.px - 16, PageUp: split.px + page, PageDown: split.px - page,
      Home: lim.hi, End: lim.lo }[ev.key];
    if (to === undefined) return;
    ev.preventDefault();
    takeSplit(setSplitPx(to, lim), lim);
    clearTimeout(split.keyTimer);
    split.keyTimer = setTimeout(saveSplit, 500); // once the keys stop
  });
  // Again whenever the window, a banner or the list above changes size (a banner inside a view
  // shrinks only the list): in the next frame, so the change it makes isn't reported back within
  // this one. The limits don't depend on the list's own height, so this settles in one round.
  let frame = 0;
  const observer = new ResizeObserver(() => {
    if (!frame) frame = requestAnimationFrame(() => { frame = 0; if (!split.drag) applySplit(); });
  });
  for (const el of [document.body, $('#search-view'), $('#settings-view'), $('#results'),
                    $('#settings-view .settings-body')]) observer.observe(el);
  // Browse draws only the rows in view: a taller list needs more of them.
  new ResizeObserver(() => scheduleRows()).observe($('#results'));
}

// ---- status bar: total speeds, their last minute, and the two speed limits -------------------

// The totals are what all downloads receive now and what the servers acknowledged of all uploads,
// measured where the bytes arrive (the backend's 'speed': recent averages over about 5 s), not the
// rows' speeds added up. While nothing uploads and the upload limit is off, the status bar reads as
// before uploads came: "↓ 12.3 MiB/s total · 2 running", the download limit after it ("· 12 MiB/s
// limit"), running or not. Otherwise both directions, in one unit, each with its limit beside it
// while that is on: "↓ 11.9 of 12 · ↑ 3.9 of 4 MiB/s · 2 running · 1 uploading"; the tooltip says
// it in words. The text gives way (…) before the limits' controls on its right do.
function renderTotalSpeed() {
  const running = state.queue.filter((q) => q.status === 'running' && !isUp(q)).length;
  const uploading = state.queue.filter((q) => q.status === 'running' && isUp(q)).length;
  const { down, up } = state.limits;
  const el = $('#total-speed');
  const limit = $('#total-limit');
  const words = (what, speed, l) => `${what}: ${fmtSpeed(speed)}${l.on ? ` (limit ${fmtMiBps(l.mibps)})` : ''}`;
  if (!uploading && !up.on) {
    limit.hidden = !down.on;
    limit.textContent = down.on ? `· ${fmtMiBps(down.mibps)} limit` : '';
    if (!running) {
      el.removeAttribute('title');
      el.textContent = 'No downloads running';
      el.classList.remove('limited');
      return;
    }
    el.title = `${words('Downloads', state.totalSpeed, down)} · ${running} running`; // when the text gives way
    el.textContent = `↓ ${fmtSpeed(state.totalSpeed)} total · ${running} running`;
    el.classList.toggle('limited', down.on);
    return;
  }
  el.classList.remove('limited'); // each direction's part says it
  el.title = `${words('Downloads', state.totalSpeed, down)} · ${words('Uploads', state.upSpeed, up)}`;
  if (!running && !uploading) {
    // Nothing moves: the limits that are on, after it.
    el.textContent = 'No downloads or uploads running';
    limit.hidden = false; // the upload limit is on here
    limit.textContent = down.on ? `· ↓ ${fmtLimit(down.mibps)} · ↑ ${fmtMiBps(up.mibps)} limits`
      : `· ↑ ${fmtMiBps(up.mibps)} upload limit`;
    return;
  }
  limit.hidden = true;
  limit.textContent = '';
  const speeds = sharedSpeeds([state.totalSpeed, state.upSpeed], down.on || up.on);
  const part = (arrow, text, l) => {
    const s = document.createElement('span');
    s.textContent = `${arrow} ${text}${l.on ? ` of ${fmtLimit(l.mibps)}` : ''}`;
    s.classList.toggle('limited', l.on);
    return s;
  };
  const counts = `${running ? ` · ${running} running` : ''}${uploading ? ` · ${uploading} uploading` : ''}`;
  el.replaceChildren(part('↓', speeds.texts[0], down), ' · ', part('↑', speeds.texts[1], up), ` ${speeds.unit}${counts}`);
}

// Speeds side by side in one unit, the larger one's (as fmtSpeed would show it, in the window's
// sizes), or MiB/s (`mib`: the limits' unit, while one shows beside them): { texts, unit }.
function sharedSpeeds(values, mib) {
  const s = sizeStyle(formats.size);
  let div = 1;
  let unit = 'B/s';
  if (mib) {
    div = 1048576;
    unit = 'MiB/s';
  } else {
    let v = Math.max(...values.map((x) => Math.round(x)));
    if (v >= s.base) {
      let u = 0;
      v /= s.base;
      div = s.base;
      while (fullStep(v, s.base) && u < s.units.length - 1) { v /= s.base; div *= s.base; ++u; }
      unit = `${s.units[u]}/s`;
    }
  }
  return { texts: values.map((x) => (div === 1 ? String(Math.round(x)) : (x / div).toFixed(1))), unit };
}

function onSpeed(msg) {
  state.totalSpeed = msg.total > 0 ? msg.total : 0;
  state.upSpeed = msg.up > 0 ? msg.up : 0;
  renderTotalSpeed();
}

// The graph left of the totals: each once a second over the last minute, the newest on the right,
// scaled to the minute's peak of both: downloads in the accent colour over a shaded area, uploads
// as a line of their own colour (only while they moved). Its size is fixed and it sits before the
// text, so nothing in the status bar moves as the numbers change; with nothing moved in the last
// minute it is blank (its place kept).
const SPEED_SAMPLES = 60;
const speedHist = [];
const upHist = [];
function sampleSpeed() {
  if (speedHist.length >= SPEED_SAMPLES) speedHist.shift();
  if (upHist.length >= SPEED_SAMPLES) upHist.shift();
  speedHist.push(state.totalSpeed);
  upHist.push(state.upSpeed);
  drawSpeedGraph();
}

function drawSpeedGraph() {
  const box = $('#speed-graph');
  const downPeak = speedHist.reduce((m, v) => Math.max(m, v), 0);
  const upPeak = upHist.reduce((m, v) => Math.max(m, v), 0);
  const peak = Math.max(downPeak, upPeak);
  box.classList.toggle('idle', !(peak > 0));
  if (!(peak > 0)) return;
  const y = (v) => (15 - (14 * v) / peak).toFixed(1); // 1 px of room at the top
  const path = (hist) => {
    const from = SPEED_SAMPLES - hist.length;
    return hist.map((v, k) => `${k ? 'L' : 'M'}${from + k} ${y(v)}`).join('');
  };
  const line = path(speedHist);
  const from = SPEED_SAMPLES - speedHist.length;
  box.querySelector('.line').setAttribute('d', line);
  box.querySelector('.area').setAttribute('d', `${line}L${SPEED_SAMPLES - 1} 16L${from} 16Z`);
  box.querySelector('.up-line').setAttribute('d', upPeak > 0 ? path(upHist) : '');
  box.title = upPeak > 0
    ? `Total speeds over the last minute: ↓ downloads (peak ${fmtSpeed(downPeak)}), ↑ uploads (peak ${fmtSpeed(upPeak)})`
    : `Total speed over the last minute (peak ${fmtSpeed(peak)})`;
}
setInterval(sampleSpeed, 1000);

// The speed schedule's part in the status bar: why a limit is what it is, and until when. The
// download limit's alone as before; the upload limit's marked ↑, both apart when they differ.
function limitHintText(l) {
  const until = l.until ? ` until ${l.until}` : '';
  if (l.source === 'schedule') return `Scheduled${until}`;
  if (l.source === 'change') return l.until ? `Schedule resumes at ${l.until}` : 'Schedule paused';
  return '';
}

function renderLimitHint() {
  const d = limitHintText(state.limits.down);
  const u = limitHintText(state.limits.up);
  const hint = $('#limit-hint');
  hint.textContent = !u ? d : !d ? `↑ ${u}` : d === u ? d : `↓ ${d} · ↑ ${u}`;
  hint.hidden = !d && !u;
  hint.title = `Speed schedule (Settings → Transfers)${d ? `\nDownloads: ${d}` : ''}${u ? `\nUploads: ${u}` : ''}`;
}

function fmtLimit(v) {
  return String(Math.round(v * 10) / 10);
}

function renderLimit() {
  for (const dir of LIMIT_DIRS) {
    const c = limitCtl[dir];
    const l = state.limits[dir];
    c.sw.checked = l.on;
    c.box.disabled = !l.on;
    // Not over what is being typed; but a box only focused shows the speed that applies, so that
    // leaving it doesn't set the one it showed before (a change by the schedule meanwhile).
    if (document.activeElement !== c.box || !c.edited) c.box.value = fmtLimit(l.mibps);
    showLimitPending(c); // the speed that applies may now be the one typed
  }
  renderLimitHint();
  renderTotalSpeed();
}

// The backend's "limit": both directions' limits that apply, the rules, and with the answer to a
// set its token and direction.
function onLimit(msg) {
  for (const dir of LIMIT_DIRS) if (msg[dir]) state.limits[dir] = msg[dir];
  // Re-rendered only when they differ (by field: WebView2 hands over objects with sorted keys),
  // so the echo of an edit doesn't take the focus from the next field.
  const rules = msg.rules || [];
  if (scheduleKey(rules) !== scheduleKey(state.schedule)) {
    state.schedule = rules;
    renderSchedule();
  }
  renderLimit();
  renderScheduleNow();
  for (const dir of LIMIT_DIRS) {
    const c = limitCtl[dir];
    if (msg.token !== undefined && (msg.dir || 'down') === dir) {
      confirmLimit(c, msg);
      continue;
    }
    // Another change meanwhile (the schedule's, or an override ending): the badge would say a
    // limit that no longer applies.
    const s = c.shown;
    const l = state.limits[dir];
    if (s && (l.on !== s.on || (s.on && Math.abs(l.mibps - s.mibps) > 1e-6))) endLimitBadge(c);
  }
}

// Sets a direction's limit to what state.limits has for it. The backend answers with a 'limit'
// message that carries the set's token and direction (sent even when nothing changed), and
// confirmLimit shows it.
function sendLimit(c) {
  const l = state.limits[c.dir];
  const token = ++c.token;
  c.asked = { token, on: l.on, mibps: l.mibps };
  send({ type: 'setLimit', dir: c.dir, on: l.on, mibps: l.mibps, token });
}

// The MiB/s boxes, ↓ downloads' (#limit-*) and ↑ uploads' (#ulimit-*), each the same control
// (limitControl) with its own switch, state and badge. Typing only edits: Enter or leaving the box
// sets the value, and Escape puts the speed that applies back and sets nothing. While the box
// holds a speed that isn't the one that applies, it looks pending: a dashed amber border and
// "Enter to set" above it. One that isn't a speed from 0.1 to 10000 MiB/s sets nothing, and the
// box says why (red, a note above it, from LIMIT_NOTE_MS after typing stops: '0' on the way to
// '0.5' is no mistake) rather than snapping back silently; leaving the box then puts the speed
// that applies back in it.
// A set is confirmed only by the backend's answer to it, with the limit asked for: the box
// flashes green with a check mark and a badge above it says "✓ Download limit · 12 MiB/s" (or
// "✓ Upload limit · 4 MiB/s"), fading after LIMIT_BADGE_MS; the status bar then shows the limit
// for as long as it applies (renderTotalSpeed). Enter on the speed that applies sets it again, for
// the reassurance; leaving the box with it sets nothing. The switch confirms the same way
// ("Download limit off", neutral). Changes made by the speed schedule keep their own hint
// (renderLimitHint), no badge.
const LIMIT_WHY_MS = 4000;   // a refusal's note, once the box was left
const LIMIT_NOTE_MS = 400;   // a refusal's note while typing, once typing stops
const LIMIT_BADGE_MS = 1800; // the confirmation, before it fades
const LIMIT_FADE_MS = 250;   // its fade (app.css .limit-badge.out)
const LIMIT_DIRS = ['down', 'up'];
const LIMIT_WORDS = { down: 'Download', up: 'Upload' };

// A direction's control: its elements, and `edited` (typed in since the box was focused, or since
// Enter or Escape), the timers, the last set asked for and `shown` (what the badge confirms,
// { on, mibps }, while it shows).
function limitControl(dir) {
  const id = (part) => $(`#${dir === 'up' ? 'ulimit' : 'limit'}-${part}`);
  return {
    dir,
    word: LIMIT_WORDS[dir],
    sw: id('on'),
    box: id('value'),
    wrap: id('box'),
    why: id('why'),
    tip: id('tip'),
    badge: id('badge'),
    edited: false,
    typed: 0,
    whyTimer: 0,
    badgeTimer: 0,
    fade: 0,
    token: 0,
    asked: null,
    shown: null,
  };
}
const limitCtl = { down: limitControl('down'), up: limitControl('up') };

// The box's text as MiB/s: { mibps } or { why }.
function limitValue(text) {
  const t = text.trim();
  const v = Number(t.replace(',', '.'));
  if (!t) return { why: 'Type a speed in MiB/s, from 0.1 to 10000' };
  if (!Number.isFinite(v)) return { why: `“${t.length > 12 ? `${t.slice(0, 12)}…` : t}” isn’t a number: type MiB/s, from 0.1 to 10000` };
  if (v < 0.1) return { why: 'At least 0.1 MiB/s' };
  if (v > 10000) return { why: 'At most 10000 MiB/s' };
  return { mibps: v };
}

// Shows why control `c`'s box value can't be set (`why`), or nothing; `ms`: hidden again after that.
function showLimitWhy(c, why, ms = 0) {
  clearTimeout(c.whyTimer);
  c.whyTimer = 0;
  c.why.textContent = why || '';
  c.why.hidden = !why;
  c.box.classList.toggle('bad', !!why && document.activeElement === c.box);
  c.box.setAttribute('aria-invalid', String(!!why && document.activeElement === c.box));
  if (why && ms) c.whyTimer = setTimeout(() => showLimitWhy(c, ''), ms);
  showLimitPending(c);
}

// The box's text is the speed that applies: not typed in (it shows that speed, rounded: '2.6' for
// 2.55), or typed as that number ('12.0' for 12; '2.6' isn't 2.55).
function isAppliedLimit(c, text) {
  const v = limitValue(text);
  return !c.edited || (v.mibps !== undefined && Math.abs(v.mibps - state.limits[c.dir].mibps) < 1e-9);
}

// The pending look, while the box (being edited) holds a speed other than the one that applies;
// a note saying why a value doesn't set takes its place above the box.
function showLimitPending(c) {
  const pending = state.limits[c.dir].on && document.activeElement === c.box &&
    limitValue(c.box.value).mibps !== undefined && !isAppliedLimit(c, c.box.value);
  c.wrap.classList.toggle('pending', pending);
  c.tip.hidden = !pending || !c.why.hidden;
  if (pending || !c.why.hidden) endLimitBadge(c);
}

function onLimitTyped(c) {
  c.edited = true;
  clearTimeout(c.typed);
  c.typed = 0;
  const v = limitValue(c.box.value);
  if (!v.why) showLimitWhy(c, '');
  else if (!c.why.hidden) showLimitWhy(c, v.why); // saying why already: the new reason at once
  else {
    c.typed = setTimeout(() => {
      c.typed = 0;
      showLimitWhy(c, v.why);
    }, LIMIT_NOTE_MS);
    showLimitPending(c);
  }
}

// Enter (`enter`) or leaving the box: a speed sets the limit (on leaving, only one typed that isn't
// the speed that applies); one that isn't a speed is said. The speed that applies goes back in the
// box.
function commitLimitValue(c, enter) {
  clearTimeout(c.typed);
  c.typed = 0;
  const l = state.limits[c.dir];
  const v = limitValue(c.box.value);
  if (enter || c.edited) {
    if (v.why) {
      showLimitWhy(c, v.why, LIMIT_WHY_MS);
    } else if (enter || !isAppliedLimit(c, c.box.value)) {
      showLimitWhy(c, '');
      // Not typed in: the speed that applies, exactly (the box shows it rounded).
      if (c.edited) l.mibps = v.mibps;
      sendLimit(c);
    }
  }
  c.edited = false;
  c.box.value = fmtLimit(l.mibps);
  c.box.classList.remove('bad');
  c.box.setAttribute('aria-invalid', 'false');
  showLimitPending(c);
}

// Escape: the speed that applies back in the box; nothing is set.
function cancelLimitEdit(c) {
  c.edited = false;
  clearTimeout(c.typed);
  c.typed = 0;
  c.box.value = fmtLimit(state.limits[c.dir].mibps);
  showLimitWhy(c, '');
}

// The backend's answer to a set (its token, for this control's direction): confirmed when the
// limit asked for is the one that applies now. An answer to an earlier set, overtaken by a later
// one, shows nothing.
function confirmLimit(c, msg) {
  const asked = c.asked;
  if (!asked || msg.token !== asked.token) return;
  c.asked = null;
  const l = state.limits[c.dir];
  if (l.on !== asked.on || (asked.on && Math.abs(l.mibps - asked.mibps) > 1e-6)) return; // not what applies
  showLimitSet(c, asked.on ? l.mibps : null);
}

// The confirmation: the box flashes green with a check mark (a limit set), and the badge above it
// says what was set (`mibps`; null: switched off, neutral) for LIMIT_BADGE_MS, then fades out.
// Another set meanwhile starts it again from the beginning. Not while a value typed meanwhile
// waits to be set (after the switch, which puts the focus in the box): "Enter to set" has the
// place above the box then.
function showLimitSet(c, mibps) {
  endLimitBadge(c);
  showLimitWhy(c, '');
  if (c.wrap.classList.contains('pending')) return;
  void c.badge.offsetWidth; // the animations start again
  const on = mibps !== null;
  const shown = c.badge.querySelector('.shown');
  if (on) {
    const mark = document.createElement('span');
    mark.className = 'mark';
    mark.textContent = '✓';
    shown.replaceChildren(mark, ` ${c.word} limit · ${fmtMiBps(mibps)}`);
  } else {
    shown.textContent = `${c.word} limit off`;
  }
  c.badge.querySelector('.said').textContent = on ? `${c.word} speed limit set to ${fmtMiBps(mibps)}`
    : `${c.word} speed limit off`;
  c.badge.classList.toggle('off', !on);
  c.badge.classList.add('show');
  c.shown = { on, mibps };
  c.wrap.classList.toggle('set', on);
  c.badgeTimer = setTimeout(() => {
    c.badgeTimer = 0;
    c.badge.classList.add('out');
    c.wrap.classList.remove('set');
    c.fade = setTimeout(() => endLimitBadge(c), LIMIT_FADE_MS);
  }, LIMIT_BADGE_MS);
}

// The badge and the box's flash gone, at once: at the end of the fade, or when what is typed
// next (pending, or why it can't be set) takes the place above the box.
function endLimitBadge(c) {
  clearTimeout(c.badgeTimer);
  clearTimeout(c.fade);
  c.badgeTimer = 0;
  c.fade = 0;
  c.shown = null;
  c.badge.classList.remove('show', 'out', 'off');
  c.wrap.classList.remove('set');
  c.badge.querySelector('.shown').textContent = '';
  c.badge.querySelector('.said').textContent = '';
}

// At once in Downloads and Files at once in Settings → Transfers: one value (gui.json parallel).
function renderParallel() {
  for (const id of ['parallel', 'set-parallel']) {
    $(`#${id}`).textContent = String(state.parallel);
    $(`#${id}-down`).disabled = state.parallel <= 1;
    $(`#${id}-up`).disabled = state.parallel >= 8;
  }
}

// `asked`: from Settings, which says "Saved" once the backend answers ("parallel").
function setParallel(n, asked = false) {
  n = Math.max(1, Math.min(8, n));
  if (n === state.parallel) return;
  state.parallel = n;
  renderParallel();
  if (asked) askSaved('parallel');
  send({ type: 'setParallel', value: n });
}

// The backend's answer to setParallel: the value it holds, in both places.
function onParallelAnswer(msg) {
  if (msg.value) state.parallel = msg.value;
  renderParallel();
  onSettingAnswer('parallel', msg);
}

function cancelAll() {
  const started = state.queue.some((q) => ['running', 'paused', 'failed'].includes(q.status) && q.bytes > 0);
  if (!started) { send({ type: 'cancelAll' }); return; }
  const ups = state.queue.some((q) => isUp(q) && UNFINISHED.includes(q.status));
  showModal({
    title: ups ? 'Cancel all downloads and uploads?' : 'Cancel all downloads?',
    html: `<p>Every running, queued and paused ${ups ? 'download and upload' : 'download'} stops, and their partly ` +
      `downloaded files are deleted${ups ? ' (what uploads sent but didn’t finish is removed from the server)' : ''}. ` +
      `Finished ${ups ? 'ones' : 'downloads'} are kept.` +
      `${state.queue.some(moveCancels) ? ' Moves still to come stop too: those downloads stay where they are.' : ''}</p>`,
    ok: 'Cancel all',
    danger: true,
    cancel: ups ? 'Keep going' : 'Keep downloading',
    onOk: () => send({ type: 'cancelAll' }),
  });
}

// ---- messages from the backend -----------------------------------------------------------

function onInit(msg) {
  if (!state.recentLoaded) {
    state.recent = Array.isArray(msg.recent) ? msg.recent : [];
    state.recentLoaded = true;
  }
  // The split and the Downloads table's view from the first init only: init comes again after
  // every server change, which must not move the panes back.
  if (!split.loaded) {
    split.loaded = true;
    if (typeof msg.split === 'number' && isFinite(msg.split)) {
      split.share = split.saved = Math.min(SPLIT.max, Math.max(SPLIT.min, msg.split));
    }
    applySplit();
    applyDlView(msg.downloads); // its sort and column widths
  }
  // Sent again after every server change; folders typed here but not used yet win, except those of
  // servers no longer listed: a Remove took its Save to from the backend, and a server of that name
  // added later starts without it (SAVETO.md 3.10). All servers' ('*') stays, and so does every one
  // while grab.conf can't be read (no servers listed then). The backend also names the servers whose
  // Save to it dropped (destinationsGone): an Add after a `grab server remove` lists the name again.
  const listed = new Set((Array.isArray(msg.remotes) ? msg.remotes : []).map((r) => r.name));
  const gone = new Set(Array.isArray(msg.destinationsGone) ? msg.destinationsGone : []);
  const own = Object.fromEntries(Object.entries(state.destinations).filter(([name]) => !gone.has(name)
    && (msg.configError || name === ALL || listed.has(name))));
  state.destinations = { ...msg.destinations, ...own };
  state.remotes = msg.remotes;
  state.remote = msg.remote;
  // Quick access's pins, from every init: a Remove or an Add changed them.
  takePins(msg.pins);
  // The save-to rules too (SAVETO.md 3.4).
  takeSaveTo(msg.saveTo);
  // Sent again after a server change: each server's account is asked again as Browse opens it,
  // and what Cut or Copy held on a server gone is let go.
  ops.accounts.clear();
  if (ops.clip && !state.remotes.some((r) => r.name === ops.clip.server)) clearClip();
  if (state.browse.server && state.remotes.some((r) => r.name === state.browse.server)) askAccount(state.browse.server);
  const sort = sortFrom(msg.sort);
  if (JSON.stringify(sortToSave(sort)) !== JSON.stringify(sortToSave(state.sort))) {
    state.sort = sort;
    resort();
  }
  state.defaultDest = msg.defaultDest;
  if (msg.parallel) state.parallel = msg.parallel;
  renderParallel();
  if (msg.limit) onLimit(msg.limit);
  $('#version').textContent = `v${msg.version}`;
  if (typeof msg.updateCheck === 'boolean') $('#update-auto').checked = msg.updateCheck;
  if (typeof msg.verifyDownloads === 'boolean') $('#verify-on').checked = msg.verifyDownloads;
  takeKeepAwake(msg); // Settings → Transfers → Sleep
  takeQueueEnd(msg); // Settings → Transfers → When the queue ends
  // The queue's end as the whenDone message has it: a page loaded again during a countdown shows it.
  if (msg.whenDone && typeof msg.whenDone === 'object') onWhenDone(msg.whenDone);
  if (msg.uploadExisting) setUploadExisting(msg.uploadExisting, false);
  setTheme(msg.theme, false);
  takeInterface(msg); // browseLive, dateFormat, sizeFormat and Windows' date patterns (locale)
  takeUpdates(msg.updates); // the last check, in the date format just taken
  takeAbout(msg.about);
  if (msg.ssh) conn.ssh = msg.ssh;
  takeConnection(msg.connection);
  renderRemotes();
  renderSortHead();
  // Sent again after a server change: browse goes on where it is, if that server still exists.
  // The list of servers (All servers' top, or nothing before the first one) is built again from
  // them: after adding the first server, it opens (it stayed an empty page until a restart).
  const b = state.browse;
  if (!b.inited || !b.server || !state.remotes.some((r) => r.name === b.server)) enterBrowse();
  renderQuick();
  renderRows();
  if (msg.configError) {
    showBanner(`${msg.configError}\n\nConfig file: ${msg.configPath}`);
    state.configBanner = true;
  } else if (state.configBanner) {
    showBanner('');
    state.configBanner = false;
  }
}

// ---- updates ------------------------------------------------------------------------------

const UPDATE_PHASE = {
  checking: 'checking the release…',
  downloading: 'downloading…',
  verified: 'verified, installing…',
  installing: 'installing; grab closes and opens again by itself…',
  done: 'finishing…',
};

// The update banner's markup as last written: a redraw that says the same (each queue change while
// 'installed') keeps its buttons, so the keys on the × or Restart grab and a press half done survive.
let updateHtml = '';

function renderUpdate() {
  const u = state.update;
  const b = $('#update-banner');
  // "Later" hides the release it was pressed for: a newer one the daily check finds while the
  // window stays open shows again. The × hides any notice until the backend's next word.
  const show = !!u.state && !state.updateClosed && !(u.state === 'available' && !!state.updateLater && state.updateLater === u.version);
  b.hidden = !show;
  b.classList.toggle('failed', u.state === 'failed');
  if (!show) {
    updateHtml = '';
    return;
  }
  const v = `<b>${esc(u.version)}</b>`;
  let html = '';
  if (u.state === 'available') {
    html = `<span class="text">${u.completing ? `This folder lacks programs grab ${v} comes with` : `grab ${v} is available`}</span>` +
      (u.page ? '<button type="button" class="link" data-act="notes">What\'s new</button>' : '') +
      `<button type="button" class="primary" data-act="update">${u.completing ? 'Add them' : 'Update'}</button>` +
      '<button type="button" class="subtle" data-act="later">Later</button>' + STRIP_X;
  } else if (u.state === 'running') {
    // A try GitHub failed says so ("GitHub answered 504 ...; trying again in 3 s (try 2 of 6)").
    const step = u.note ? esc(u.note) : UPDATE_PHASE[u.phase] || 'starting…';
    html = `<span class="text"><span class="spinner"></span>Updating to ${v}: ${step}</span>`;
  } else if (u.state === 'installed') {
    const active = state.queue.some((q) => q.status === 'running' || q.status === 'queued');
    html = `<span class="text">grab ${v} is installed. Restart grab to use it` +
      `${active ? '; running downloads continue after the restart' : ''}.</span>` +
      '<button type="button" class="primary" data-act="restart">Restart grab</button>' + STRIP_X;
  } else if (u.state === 'failed') {
    // Its × is the old Close: the backend forgets the failure, so a reloaded page doesn't show it.
    html = `<span class="text">Update failed: ${esc(u.error)}</span>` +
      '<button type="button" data-act="update">Try again</button>' + STRIP_X;
  }
  if (html !== updateHtml) {
    b.innerHTML = html;
    updateHtml = html;
  }
}

// The backend's word on the update (also on every page load): shown again after a ×.
function onUpdate(msg) {
  state.update = msg;
  state.updateClosed = false;
  updateHtml = ''; // drawn afresh: a Restart grab pressed and refused is pressable again
  renderUpdate();
}

$('#update-banner').addEventListener('click', (ev) => {
  const el = ev.target.closest('[data-act]');
  if (!el) return;
  const act = el.dataset.act;
  if (act === 'update') send({ type: 'updateStart' });
  else if (act === 'notes') send({ type: 'openReleasePage' });
  else if (act === 'restart') { el.disabled = true; send({ type: 'updateRestart' }); }
  else if (act === 'later') closeStrip(ev.currentTarget, () => { state.updateLater = state.update.version || ''; renderUpdate(); });
  else if (act === 'close' && state.update.state === 'failed') {
    closeStrip(ev.currentTarget, () => { state.update = { state: '' }; renderUpdate(); });
    send({ type: 'updateDismiss' });
  } else if (act === 'close') closeStrip(ev.currentTarget, () => { state.updateClosed = true; renderUpdate(); });
});

// ---- the one-time notice after grab moved servers from rclone.conf into grab.conf -----------

function showImportBanner(text) {
  const b = $('#import-banner');
  b.hidden = !text;
  if (!text) return;
  // Its × is the old OK: the notice comes once.
  b.innerHTML = '<span class="text"></span><button type="button" data-act="settings">Settings</button>' + STRIP_X;
  b.querySelector('.text').textContent = bidiVisible(text);
}

$('#import-banner').addEventListener('click', (ev) => {
  const el = ev.target.closest('[data-act]');
  if (!el) return;
  if (el.dataset.act === 'settings') {
    showImportBanner('');
    openSettings(false, 'servers');
  } else {
    closeStrip(ev.currentTarget, () => showImportBanner(''));
  }
});

// Settings → Updates and Transfers' Checksums: the backend answers with "updateCheck" and "verify",
// and the switch shows the value it holds.
const SWITCH_ANSWERS = { verify: '#verify-on', updateCheck: '#update-auto' };
function onSwitchAnswer(msg) {
  $(SWITCH_ANSWERS[msg.type]).checked = !!msg.on;
  onSettingAnswer(msg.type, msg);
}
$('#update-auto').addEventListener('change', (ev) => {
  askSaved('updateCheck');
  send({ type: 'setUpdateCheck', on: ev.target.checked });
});
$('#verify-on').addEventListener('change', (ev) => {
  askSaved('verify');
  send({ type: 'setVerify', on: ev.target.checked });
});

// Settings → Transfers → Sleep (AFTER-DOWNLOAD.md 3.16): gui.json's keepAwake (on by default; the host
// follows it at once), sent as setSetting; the backend's answer ("setting") says what it holds, and the
// head says "Saved".
function takeKeepAwake(m) {
  if (typeof m.keepAwake === 'boolean') $('#keep-awake-on').checked = m.keepAwake;
}
$('#keep-awake-on').addEventListener('change', (ev) => {
  askSaved('setting:keepAwake');
  send({ type: 'setSetting', key: 'keepAwake', value: ev.target.checked, token: ++conn.token });
});

// Settings → Interface → Appearance: Auto (follow Windows), Light or Dark, a radio group. The window
// applies it at once (WebView2's prefers-color-scheme, which app.css's colours follow, and the title
// bar); `tell`: the backend too (it says so back with "theme"). Anything else is Auto.
const THEMES = ['auto', 'light', 'dark'];
function setTheme(mode, tell = true) {
  if (!THEMES.includes(mode)) mode = 'auto';
  state.theme = mode;
  for (const b of $('#theme-set').querySelectorAll('button[data-mode]')) {
    const on = b.dataset.mode === mode;
    b.setAttribute('aria-checked', String(on));
    b.tabIndex = on ? 0 : -1; // one Tab stop, the chosen one; the arrows move between them
  }
  if (!tell) return;
  askSaved('theme');
  send({ type: 'setTheme', mode });
}
$('#theme-set').addEventListener('click', (ev) => {
  const b = ev.target.closest('button[data-mode]');
  if (b && b.dataset.mode !== state.theme) setTheme(b.dataset.mode);
});
// A radio group's keys: ← ↑ the one before, → ↓ the next (around the ends), Home and End the first
// and the last; each chooses as a click does. Space and Enter press the focused one.
$('#theme-set').addEventListener('keydown', (ev) => {
  if (ev.altKey || ev.ctrlKey || ev.metaKey) return;
  const at = THEMES.indexOf(state.theme);
  const to = { ArrowLeft: at - 1, ArrowUp: at - 1, ArrowRight: at + 1, ArrowDown: at + 1, Home: 0, End: THEMES.length - 1 }[ev.key];
  if (to === undefined) return;
  ev.preventDefault();
  const mode = THEMES[(to + THEMES.length) % THEMES.length];
  if (mode !== state.theme) setTheme(mode);
  $('#theme-set').querySelector(`[data-mode="${mode}"]`).focus();
});

// ---- settings: interface's folders and formats (SETTINGS.md 3.6, chunk 3) -----------------------
// gui.json's browseLive (each folder opened is listed from the server: freshly), dateFormat and
// sizeFormat (formats). A choice applies here at once and goes to the backend as setSetting, whose
// answer ("setting") says what it holds before the head says "Saved". init brings them with
// Windows' date patterns; "locale" brings the patterns again when Windows' Region settings change.
const FORMAT_SETS = {
  dateFormat: { group: '#date-set', values: ['iso', 'windows'], get: () => formats.date, set: (v) => { formats.date = v; } },
  sizeFormat: { group: '#size-set', values: ['iec', 'explorer', 'si'], get: () => formats.size, set: (v) => { formats.size = v; } },
};
const SIZE_EXAMPLE = 1572864; // 1.5 MiB: "1.5 MiB", "1.5 MB", "1.6 MB"

// The page as the settings are: the switch, each group's checked choice (its one Tab stop), the
// examples (now, as ISO and like Windows; 1.5 MiB in each size) and Windows' patterns in the hint.
function renderInterface() {
  $('#browse-live').checked = !!state.browseLive;
  for (const f of Object.values(FORMAT_SETS)) {
    for (const b of $(f.group).querySelectorAll('button[data-format]')) {
      const on = b.dataset.format === f.get();
      b.setAttribute('aria-checked', String(on));
      b.tabIndex = on ? 0 : -1;
    }
  }
  const now = Date.now() / 1000;
  for (const b of $('#date-set').querySelectorAll('button[data-format]')) {
    b.querySelector('.example').textContent = fmtDate(now, false, b.dataset.format);
    b.title = b.textContent.replace(/\s+/g, ' ').trim(); // in full when a wide date is cut short
  }
  for (const b of $('#size-set').querySelectorAll('button[data-format]')) {
    b.querySelector('.example').textContent = fmtSize(SIZE_EXAMPLE, b.dataset.format);
  }
  const l = formats.locale;
  $('#date-patterns').textContent = l && l.shortDate ? `${l.shortDate} ${l.shortTime || ''}`.trim() : 'not known';
}

// The window again in the formats chosen: Browse's rows (the Modified column fitted to them), the
// Downloads table, the status bar's speeds, the viewer's header and this page's examples. Texts
// already said (a dialog that is open, a result in the footer) keep theirs.
function applyFormats() {
  fitDateColumn();
  renderRows();
  renderQueue();
  renderTotalSpeed();
  drawSpeedGraph();
  if (viewer.open && viewer.list[viewer.index]) $('#viewer-info').textContent = viewerLine(viewer.list[viewer.index]);
  renderInterface();
  renderUpdates(); // the last check's date
}

// A date or size choice (Settings → Interface): applied at once, and sent.
function chooseFormat(key, value) {
  const f = FORMAT_SETS[key];
  if (!f.values.includes(value) || value === f.get()) return;
  f.set(value);
  applyFormats();
  askSaved(`setting:${key}`);
  send({ type: 'setSetting', key, value, token: ++conn.token });
}

// The backend's word (init, a "setting" answer, "locale"): what it holds; the formats applied
// again only when something changed. A word this page doesn't know is the default.
function takeInterface(m) {
  if (typeof m.browseLive === 'boolean') state.browseLive = m.browseLive;
  let changed = false;
  if (m.locale && typeof m.locale === 'object' && JSON.stringify(m.locale) !== JSON.stringify(formats.locale)) {
    formats.locale = m.locale;
    changed = formats.date === 'windows';
  }
  for (const [key, f] of Object.entries(FORMAT_SETS)) {
    if (!(key in m)) continue;
    const v = f.values.includes(m[key]) ? m[key] : f.values[0];
    if (v !== f.get()) {
      f.set(v);
      changed = true;
    }
  }
  if (changed) applyFormats();
  else renderInterface();
}

$('#browse-live').addEventListener('change', (ev) => {
  state.browseLive = ev.target.checked;
  askSaved('setting:browseLive');
  send({ type: 'setSetting', key: 'browseLive', value: state.browseLive, token: ++conn.token });
});
// Each format's radio group, as Appearance's: a click chooses; ← ↑ the one before, → ↓ the next
// (around the ends), Home and End the first and the last, each choosing and taking the focus.
for (const [key, f] of Object.entries(FORMAT_SETS)) {
  const group = $(f.group);
  group.addEventListener('click', (ev) => {
    const b = ev.target.closest('button[data-format]');
    if (b) chooseFormat(key, b.dataset.format);
  });
  group.addEventListener('keydown', (ev) => {
    if (ev.altKey || ev.ctrlKey || ev.metaKey) return;
    const n = f.values.length;
    const at = f.values.indexOf(f.get());
    const to = { ArrowLeft: at - 1, ArrowUp: at - 1, ArrowRight: at + 1, ArrowDown: at + 1, Home: 0, End: n - 1 }[ev.key];
    if (to === undefined) return;
    ev.preventDefault();
    const value = f.values[(to + n) % n];
    chooseFormat(key, value);
    group.querySelector(`[data-format="${value}"]`).focus();
  });
}

$('#refresh-lists').addEventListener('click', () => {
  send({ type: 'refreshLists', remote: state.remote });
  for (const l of state.lists) if (typeof l.age === 'number') l.refreshing = true;
  renderListStatus();
});
$('#update-now').addEventListener('click', () => {
  $('#update-now').disabled = true;
  const r = $('#update-result');
  r.className = 'muted';
  r.innerHTML = '<span class="spinner"></span>Checking…';
  send({ type: 'updateCheckNow' });
});

function onUpdateChecked(msg) {
  $('#update-now').disabled = false;
  const r = $('#update-result');
  r.className = msg.ok ? (msg.available ? 'good' : 'muted') : 'bad';
  r.textContent = bidiVisible(msg.text);
  if (msg.available) { state.updateLater = ''; state.updateClosed = false; renderUpdate(); }
}

// ---- settings: updates' last check, What's new (SETTINGS.md 3.8, chunk 5) ----------------------
// Under the switch: when grab last got an answer from GitHub and what it found, then a check since
// that got none (in red, with why). The daily check runs while the window stays open, so the line
// moves by itself ("updateStatus"). What's new asks the backend for the newest release's page by
// name (openLink): it knows the address, the page never says one.

// "Last checked 2026-11-30 14:05 · grab 0.28.0 is available.", in the window's date format.
function lastCheckedText(u) {
  if (!(u.last > 0)) return 'Never checked.';
  const found = !u.latest ? '' : u.newer ? ` · grab ${u.latest} is available` : ` · grab ${u.latest} is the newest release`;
  return `Last checked ${fmtDate(u.last)}${found}.`;
}

function renderUpdates() {
  const u = updates;
  $('#update-last').textContent = bidiVisible(lastCheckedText(u));
  const failed = $('#update-failed');
  failed.hidden = !(u.failed > 0);
  failed.textContent = u.failed > 0 ? bidiVisible(`The check on ${fmtDate(u.failed)} failed${u.error ? `: ${u.error}` : '.'}`) : '';
  const own = !!(u.latest && u.page);
  $('#update-notes').textContent = bidiVisible(own ? `Release notes for grab ${u.latest}` : 'Release notes');
  $('#update-notes-hint').textContent = bidiVisible(own
    ? `Opens grab ${u.latest}'s page on GitHub in your browser: what changed, and the files to install it by hand.`
    : 'Opens grab\'s releases on GitHub in your browser: what changed in each version, and the files to install one by hand.');
}

// The backend's word (init, "updateStatus"): only what it says, each as its kind.
function takeUpdates(u) {
  if (u && typeof u === 'object') {
    if (Number.isFinite(u.last)) updates.last = u.last;
    if (typeof u.latest === 'string') updates.latest = u.latest;
    if (typeof u.newer === 'boolean') updates.newer = u.newer;
    if (typeof u.page === 'boolean') updates.page = u.page;
    if (Number.isFinite(u.failed)) updates.failed = u.failed;
    if (typeof u.error === 'string') updates.error = u.error;
  }
  renderUpdates();
}

// The pages grab opens in the browser, by name: its own on GitHub (About's three) and the newest
// release's (What's new). The backend knows the addresses and opens nothing else.
const LINKS = ['repo', 'releases', 'issues', 'whatsNew'];
function openLink(which) {
  if (LINKS.includes(which)) send({ type: 'openLink', which });
}
$('#update-notes').addEventListener('click', () => openLink('whatsNew'));

// ---- settings: about (SETTINGS.md 3.10, chunk 5) ------------------------------------------------
// What this build is (init's `about`), its links, Copy version info (the backend composes the line
// from what it knows, puts it on the clipboard and answers "versionInfoCopied"), the licences (the
// backend sends a text built into grab-gui, "licence", shown in a dialog) and the folders of the
// settings and the log, each with Open folder (openFolder).

function renderAbout() {
  const a = about;
  $('#about-version').textContent = a.version;
  $('#about-debug').textContent = a.debug ? ' (debug build)' : '';
  $('#about-author').textContent = bidiVisible(a.author);
  const kind = [a.arch, a.debug ? 'debug build' : ''].filter(Boolean).join(', ');
  $('#about-grab').textContent = bidiVisible(`${a.version}${kind ? ` (${kind})` : ''}`);
  $('#about-windows').textContent = bidiVisible(a.windows || 'not known');
  $('#about-webview2').textContent = bidiVisible(a.webview2 || 'not known');
  $('#about-libs').textContent = bidiVisible([a.libssh2 && `libssh2 ${a.libssh2}`, a.openssl && `OpenSSL ${a.openssl}`]
    .filter(Boolean).join(', ') || 'not known');
  for (const [sel, path, open] of [['#about-settings-folder', a.settingsFolder, '#about-open-settings'],
    ['#about-log-folder', logs.status.folder, '#about-open-log']]) {
    $(sel).textContent = bidiVisible(path || 'not known');
    $(sel).title = path || '';
    $(open).disabled = !path;
  }
  const c = $('#about-copied');
  c.textContent = a.copied ? a.copied.text : '';
  c.className = a.copied ? (a.copied.ok ? 'good' : 'bad') : '';
}

// The backend's word in init: only what it says, as text.
function takeAbout(a) {
  if (a && typeof a === 'object') {
    for (const key of ['version', 'arch', 'author', 'windows', 'webview2', 'libssh2', 'openssl', 'settingsFolder']) {
      if (typeof a[key] === 'string') about[key] = a[key];
    }
    if (typeof a.debug === 'boolean') about.debug = a.debug;
  }
  renderAbout();
}

$('#about-links').addEventListener('click', (ev) => {
  const b = ev.target.closest('button[data-link]');
  if (b) openLink(b.dataset.link);
});
$('#about-copy').addEventListener('click', () => send({ type: 'copyVersionInfo' }));
// "✓ Copied" for a moment once the backend put the line on the clipboard, or that it couldn't.
function onVersionInfoCopied(msg) {
  clearTimeout(about.copiedTimer);
  about.copied = msg.ok ? { ok: true, text: '✓ Copied' }
    : { ok: false, text: 'Not copied: another program holds the clipboard; try again.' };
  renderAbout();
  about.copiedTimer = setTimeout(() => {
    about.copied = null;
    renderAbout();
  }, msg.ok ? SAVED_MS : NOT_SAVED_MS);
}

// The licences grab-gui has built in, by the backend's names, and what each dialog is titled.
const LICENCES = {
  grab: 'grab: MIT License',
  libssh2: 'libssh2: BSD 3-Clause License',
  openssl: 'OpenSSL: Apache License 2.0',
  rclone: 'rclone: MIT License',
};
$('#licence-list').addEventListener('click', (ev) => {
  const b = ev.target.closest('button[data-licence]');
  if (b && Object.hasOwn(LICENCES, b.dataset.licence)) send({ type: 'licence', which: b.dataset.licence });
});
// A licence's text from the backend in a dialog with Close: as written (set as text, never as
// markup; a first empty line stays), scrolling in its own box, which the keys reach.
function onLicence(msg) {
  if (!Object.hasOwn(LICENCES, msg.which) || typeof msg.text !== 'string') return;
  showModal({ title: LICENCES[msg.which], html: '<pre class="licence-text" tabindex="0"></pre>', ok: 'Close', cancel: null, wide: true });
  $('#modal-body pre').textContent = bidiVisible(msg.text.replace(/\r\n?/g, '\n'));
}
$('#about-open-settings').addEventListener('click', () => send({ type: 'openFolder', which: 'settings' }));
$('#about-open-log').addEventListener('click', () => send({ type: 'openFolder', which: 'log' }));

// ---- settings: speed schedule -------------------------------------------------------------

const DAYS = ['mon', 'tue', 'wed', 'thu', 'fri', 'sat', 'sun'];
const DAY_LABELS = ['Mo', 'Tu', 'We', 'Th', 'Fr', 'Sa', 'Su'];
const DAY_NAMES = ['Monday', 'Tuesday', 'Wednesday', 'Thursday', 'Friday', 'Saturday', 'Sunday'];
const MAX_RULES = 20; // schedule::max_rules

function fmtMiBps(mibps) { return `${fmtLimit(mibps)} MiB/s`; }

// "18", "1830", "18:30" or "8:30" as "HH:MM"; "24:00" only where `allow24`. null if not a time.
function parseTime(text, allow24) {
  const m = /^(\d{1,2})(?::?(\d{2}))?$/.exec(text.trim());
  if (!m) return null;
  const h = Number(m[1]);
  const min = m[2] === undefined ? 0 : Number(m[2]);
  if (min > 59 || h > 24 || (h === 24 && (min !== 0 || !allow24))) return null;
  return `${String(h).padStart(2, '0')}:${String(min).padStart(2, '0')}`;
}

// The end as people say it: midnight is "24:00" (kept as "00:00", the way the backend does).
function toText(to) { return to === '00:00' ? '24:00' : to; }

// A rule's speeds, by their keys in the backend's JSON: downloads (↓) 'mibps', uploads (↑)
// 'upMiBps'; a direction the rule doesn't limit has none (its box blank).
const RULE_SPEEDS = { mibps: { arrow: '↓', what: 'Download' }, upMiBps: { arrow: '↑', what: 'Upload' } };
function ruleSpeedText(r, field) { return r[field] === undefined ? '' : fmtLimit(r[field]); }

function ruleRow(r, i) {
  const days = DAYS.map((d, k) =>
    `<button type="button" data-day="${d}" aria-pressed="${r.days.includes(d)}" title="${DAY_NAMES[k]}">${DAY_LABELS[k]}</button>`).join('');
  const nextDay = r.to !== '00:00' && r.to <= r.from;
  // Each arrow with its box, so a narrow page wraps the row between the two, not inside one.
  const speeds = Object.entries(RULE_SPEEDS).map(([field, s]) =>
    `<span class="rule-speed"><span class="rule-dir" aria-hidden="true">${s.arrow}</span>` +
    `<input type="text" class="num" data-field="${field}" value="${ruleSpeedText(r, field)}" inputmode="decimal" placeholder="–" ` +
    `aria-label="${s.what} speed in MiB/s" title="${s.what}s at most this fast at these times; blank: not limited by this time"></span>`).join('');
  return `<div class="rule" data-i="${i}">` +
    `<span class="segmented days" role="group" aria-label="Days">${days}</span>` +
    `<input type="text" class="time" data-field="from" value="${r.from}" aria-label="From" spellcheck="false">` +
    '<span class="muted">–</span>' +
    `<input type="text" class="time" data-field="to" value="${toText(r.to)}" aria-label="To" spellcheck="false">` +
    `<span class="next-day muted${nextDay ? '' : ' off'}">next day</span>` +
    speeds +
    '<span class="muted">MiB/s</span>' +
    '<button type="button" class="subtle icon-btn" data-act="remove" title="Remove this time" aria-label="Remove this time">✕</button>' +
    '<span class="rule-why" role="status" hidden></span>' +
    '</div>';
}

function renderSchedule() {
  $('#schedule-rules').innerHTML = state.schedule.map(ruleRow).join('');
  $('#schedule-add').disabled = state.schedule.length >= MAX_RULES;
}

// Where the schedule has a direction at now: the limit it sets, or none and its next. With rules for
// downloads only, as before uploads came; otherwise each direction marked.
function scheduleNowText(l) {
  const until = l.until ? ` until ${l.until}` : '';
  if (l.source === 'schedule') return `Now: ${fmtMiBps(l.mibps)}${l.until ? until : ', all week'}`;
  if (l.source === 'change') return `Now: ${l.on ? fmtMiBps(l.mibps) : 'no limit'} (your change)${until}`;
  if (l.until && l.nextMiBps) return `No scheduled limit now; next: ${l.until} at ${fmtMiBps(l.nextMiBps)}`;
  return 'No scheduled limit now';
}

function renderScheduleNow() {
  const el = $('#schedule-now');
  const has = (field) => state.schedule.some((r) => r[field] !== undefined);
  const down = scheduleNowText(state.limits.down);
  const up = scheduleNowText(state.limits.up);
  if (!state.schedule.length) el.textContent = '';
  else if (!has('upMiBps')) el.textContent = down;
  else if (!has('mibps')) el.textContent = `↑ ${up}`;
  else el.textContent = `↓ ${down} · ↑ ${up}`;
}

function sendSchedule() {
  askSaved('schedule');
  send({ type: 'setSchedule', rules: state.schedule });
}

// The rules compared by field (WebView2 hands over objects with sorted keys).
function scheduleKey(rules) {
  return JSON.stringify(rules.map((r) => [r.days, r.from, r.to, r.mibps, r.upMiBps]));
}

// The backend's answer to setSchedule: the rules as it keeps them (shown again only when they
// differ, so the echo of an edit doesn't take the focus from the next field), and "Saved".
function onScheduleSaved(msg) {
  const rules = msg.rules || [];
  if (scheduleKey(rules) !== scheduleKey(state.schedule)) {
    state.schedule = rules;
    renderSchedule();
    renderScheduleNow();
  }
  onSettingAnswer('schedule', msg);
}

// Why a rule's field didn't take what was typed: said beside the row for a while.
function showRuleWhy(row, why) {
  const note = row.querySelector('.rule-why');
  clearTimeout(Number(note.dataset.timer || 0));
  note.textContent = why;
  note.hidden = !why;
  if (why) note.dataset.timer = String(setTimeout(() => { note.hidden = true; note.textContent = ''; }, LIMIT_WHY_MS));
}

// A field of a rule was edited: a valid value is kept and sent, anything else snaps back (a speed
// that isn't one says why). A blank speed box: that direction isn't limited by the rule, as long
// as the other one is.
function commitRuleField(input) {
  const row = input.closest('.rule');
  const i = Number(row.dataset.i);
  const r = state.schedule[i];
  if (!r) return;
  const field = input.dataset.field;
  let changed = false;
  if (RULE_SPEEDS[field]) {
    const other = field === 'mibps' ? 'upMiBps' : 'mibps';
    const t = input.value.trim();
    if (!t) {
      if (r[field] !== undefined && r[other] === undefined) {
        showRuleWhy(row, 'A time needs a speed: ↓ for downloads, ↑ for uploads, or both');
      } else if (r[field] !== undefined) {
        delete r[field];
        changed = true;
        showRuleWhy(row, '');
      }
    } else {
      const v = limitValue(t);
      if (v.why) showRuleWhy(row, v.why);
      else {
        changed = r[field] === undefined || Math.abs(v.mibps - r[field]) > 1e-9;
        r[field] = v.mibps;
        showRuleWhy(row, '');
      }
    }
    input.value = ruleSpeedText(r, field);
  } else {
    const t = parseTime(input.value, field === 'to');
    if (t) {
      const kept = field === 'to' && t === '24:00' ? '00:00' : t;
      changed = kept !== r[field];
      r[field] = kept;
    }
    input.value = field === 'to' ? toText(r.to) : r.from;
    input.closest('.rule').querySelector('.next-day').classList.toggle('off', !(r.to !== '00:00' && r.to <= r.from));
  }
  if (changed) sendSchedule();
}

$('#schedule-add').addEventListener('click', () => {
  if (state.schedule.length >= MAX_RULES) return;
  state.schedule.push({ days: [...DAYS], from: '18:00', to: '00:00', mibps: 5 });
  renderSchedule();
  sendSchedule();
  const rows = document.querySelectorAll('#schedule-rules .rule');
  rows[rows.length - 1].querySelector('[data-field=from]').focus();
});

$('#schedule-rules').addEventListener('click', (ev) => {
  const row = ev.target.closest('.rule');
  if (!row) return;
  const i = Number(row.dataset.i);
  const r = state.schedule[i];
  const day = ev.target.closest('[data-day]');
  if (day && r) {
    const d = day.dataset.day;
    const on = r.days.includes(d);
    if (on && r.days.length === 1) return; // a time needs at least one day
    r.days = on ? r.days.filter((x) => x !== d) : DAYS.filter((x) => x === d || r.days.includes(x));
    day.setAttribute('aria-pressed', String(!on));
    sendSchedule();
  } else if (ev.target.closest('[data-act=remove]')) {
    state.schedule.splice(i, 1);
    renderSchedule();
    sendSchedule();
  }
});

$('#schedule-rules').addEventListener('change', (ev) => {
  if (ev.target.matches('input[data-field]')) commitRuleField(ev.target);
});
$('#schedule-rules').addEventListener('keydown', (ev) => {
  const input = ev.target.closest('input[data-field]');
  if (!input) return;
  if (ev.key === 'Enter') { ev.preventDefault(); commitRuleField(input); input.blur(); }
  else if (ev.key === 'Escape') {
    const r = state.schedule[Number(input.closest('.rule').dataset.i)];
    const f = input.dataset.field;
    input.value = RULE_SPEEDS[f] ? ruleSpeedText(r, f) : f === 'to' ? toText(r.to) : r.from;
    input.blur();
  }
});

// The status bar's schedule hint: Settings → Transfers, at the schedule (a server form open on
// Servers stays as it is).
$('#limit-hint').addEventListener('click', () => {
  openSettings(false, 'transfers');
  revealSetting('schedule-panel');
});

// ---- settings: the categories and Find a setting (SETTINGS.md 3.1) ----------------------------

const settings = {
  open: false,
  // The category shown, kept while the window runs: Settings opens on it again (Servers at first).
  page: 'servers',
  servers: [],
  form: null,     // null, or { id, editing, name, origAuth, ... } while the add/edit form is shown
  auth: 'password',
  // The form's Connect choice (PROXIES.md 3.5, JUMPHOSTS.md 3.11): 'none' (directly), 'socks5',
  // 'http', 'jump' (through another server), or null while an Edit has to choose (routeStart).
  proxy: 'none',
  tests: {},      // server name -> serverTested message, or { pending: true }
  // The last reading of a server's host key that found the trusted one: { name, text, detail }, under its
  // card's buttons until the next thing done to a server; or null.
  keySaid: null,
  busy: false,
  status: '',
  // The server whose host keys are being read (onServerReaching), or null; `cancelling`: Cancel was
  // pressed, and what runs hasn't ended yet.
  wait: null,
  cancelling: false,
  // The backend's answers awaited for changes made here (their message types), and what the head
  // says of the last one for a moment: { ok, text } ("✓ Saved", "Not saved: why").
  asked: new Set(),
  saved: null,
  savedTimer: 0,
  // Find a setting: the matches listed (SETTINGS_FIND entries), the highlighted one (-1 none), and
  // the timer of the outline on the setting one opened.
  found: [],
  foundSel: -1,
  foundTimer: 0,
};

// Settings → Updates' last check (SETTINGS.md 3.8), as the backend says it in init (`updates`) and
// again as "updateStatus" after every check, the daily one's too: `last` the last check that got
// its answer (Unix seconds; 0: never), `latest` the newest release it read ("0.28.0"; '': none),
// `newer` whether that is newer than this build, `page` whether What's new has that release's own
// page to open (else grab's releases); `failed` and `error`: a check since then that got no
// answer, when and why (0 and '': none).
const updates = { last: 0, latest: '', newer: false, page: false, failed: 0, error: '' };

// Settings → About (SETTINGS.md 3.10): what this build is, from init's `about`: the version, "x64",
// whether it is a debug build, the author, Windows, the WebView2 Runtime, libssh2 and OpenSSL as
// the backend names them, and the folder that holds grab.conf. `copied`: Copy version info's
// answer for a moment ({ ok, text }).
const about = {
  version: '', arch: '', debug: false, author: 'Giorgi Apriashvili', windows: '', webview2: '', libssh2: '', openssl: '',
  settingsFolder: '', copied: null, copiedTimer: 0,
};

// The categories, in their order: each a tab (#tab-<id>) and a page (#page-<id>). About is last,
// set apart in the list (app.css).
const SETTINGS_PAGES = [
  { id: 'servers', name: 'Servers' },
  { id: 'connection', name: 'Connection' },
  { id: 'transfers', name: 'Transfers' },
  { id: 'interface', name: 'Interface' },
  { id: 'language', name: 'Language' },
  { id: 'updates', name: 'Updates' },
  { id: 'logging', name: 'Logging' },
  { id: 'about', name: 'About' },
];

// What Find a setting reaches, in the pages' order: the page ('' for the list's foot), the element
// a match opens and outlines (its id), the name the match shows, and words people may look for
// that the name, its category and its hint (the element's .hint) don't have. Kept up as settings
// come.
const SETTINGS_FIND = [
  { page: 'servers', id: 'server-list', label: 'Servers',
    words: 'server host address user login password passphrase key file ssh agent sftp port proxy socks http route test trust ' +
      'fingerprint default remove delete edit search folders depth connections bind agreed methods jump host bastion ' +
      'proxyjump through another' },
  { page: 'servers', id: 'add-server', label: 'Add a server', words: 'new server add host' },
  { page: 'connection', id: 'connect-panel', label: 'Give up connecting after',
    words: 'timeout connect_timeout contimeout time limit seconds slow proxy tor handshake reach unreachable' },
  { page: 'connection', id: 'io-panel', label: 'Give up if nothing comes for',
    words: 'timeout io_timeout no data received idle stall stalled hang hangs seconds dead silent' },
  { page: 'connection', id: 'retries-panel', label: 'Tries again before failing',
    words: 'retries retry reconnect reconnection attempts maximum number delay wait waits backoff login logins' },
  { page: 'connection', id: 'auto-retry-panel', label: 'Try failed transfers again by themselves',
    words: 'auto retry automatic reconnect later again failed minutes apart times resume' },
  { page: 'connection', id: 'security-panel', label: 'Security (SSH)',
    words: 'ssl tls ssh cipher ciphers encryption kex key exchange mac integrity algorithms methods host keys security ' +
      'curve25519 mlkem aes chacha20 sha2' },
  { page: 'transfers', id: 'parallel-panel', label: 'Files at once',
    words: 'at once parallel simultaneous concurrent transfers downloads uploads queue' },
  { page: 'transfers', id: 'downloads-panel', label: 'Verify downloads and uploads',
    words: 'checksum md5 md5sum integrity hash corrupt check' },
  { page: 'transfers', id: 'keep-awake-panel', label: 'Keep the PC awake',
    words: 'sleep sleeping idle awake wake power standby suspend hibernate laptop battery prevent stops cut keepawake' },
  { page: 'transfers', id: 'queue-end-panel', label: 'Countdown before grab acts',
    words: 'countdown count down timer wait delay seconds minutes hour cancel then queue ends end finished done close ' +
      'quit sleep hibernate shut down shutdown power off --then queueendcountdown' },
  { page: 'transfers', id: 'uploads-panel', label: 'When a file is already on the server',
    words: 'uploads existing overwrite replace skip keep both ask conflict duplicate same name' },
  { page: 'transfers', id: 'names-panel', label: 'Names Windows can\'t use',
    words: 'invalid illegal forbidden reserved characters replace replacement character underscore colon question ' +
      'asterisk quotes slash backslash pipe file names filenames sanitize look-alike fullwidth name_replace' },
  { page: 'transfers', id: 'space-panel', label: 'Disk space',
    words: 'preallocate preallocation allocate reserve sparse free space room full disk drive zeros' },
  { page: 'transfers', id: 'saveto-panel', label: 'Save-to rules',
    words: 'save folder folders destination destinations rule rules download downloads always where target directory ' +
      'per folder series movies sort route' },
  { page: 'transfers', id: 'schedule-panel', label: 'Speed schedule',
    words: 'speed limit bandwidth throttle rate schedule times night day MiB/s slow' },
  { page: 'interface', id: 'appearance-panel', label: 'Appearance',
    words: 'theme dark light auto mode colour color look windows title bar night' },
  { page: 'interface', id: 'folders-panel', label: 'List each folder from the server when I open it',
    words: 'folders refresh reload force live listing list browse f5 fresh stale up to date entering open' },
  { page: 'interface', id: 'dates-panel', label: 'Dates and times',
    words: 'date time format formats iso regional region locale windows clock 12 24 hour am pm modified day month year' },
  { page: 'interface', id: 'sizes-panel', label: 'Sizes and speeds',
    words: 'size sizes filesize file format formats units bytes kib mib gib kb mb gb kilobytes megabytes decimal ' +
      'binary 1000 1024 explorer speed speeds' },
  { page: 'language', id: 'language-panel', label: 'Language',
    words: 'languages english translation translate translated locale words' },
  { page: 'updates', id: 'updates-panel', label: 'Check for updates once a day',
    words: 'updates version release new github automatic check now upgrade last checked daily' },
  { page: 'updates', id: 'whats-new-panel', label: 'What\'s new',
    words: 'release notes changelog changes changed news whats latest version github' },
  { page: 'updates', id: 'update-privacy-panel', label: 'Privacy',
    words: 'private data telemetry tracking phone home sends sent ip address curl github api' },
  { page: 'logging', id: 'log-panel', label: 'Write a log file',
    words: 'log logs logging logfile file debug trace diagnostics record events history what happened errors ' +
      'choose folder path open explorer log_file' },
  { page: 'logging', id: 'log-keep-panel', label: 'Older log files kept',
    words: 'log logs rotate rotation rotated keep kept older archive size cap 10 mib unlimited count number log_keep' },
  { page: 'logging', id: 'log-clear-panel', label: 'Clear logs',
    words: 'log logs clear delete remove erase empty wipe clean' },
  { page: 'about', id: 'about-panel', label: 'About grab',
    words: 'author giorgi apriashvili github repository website home page links releases issues report problem bug feedback' },
  { page: 'about', id: 'version-panel', label: 'Version info',
    words: 'copy clipboard windows webview2 runtime edge libssh2 openssl build number bug report' },
  { page: 'about', id: 'licences-panel', label: 'Licences',
    words: 'licence license licenses mit apache bsd libssh2 openssl rclone third party notices legal copyright open source' },
  { page: 'about', id: 'about-folders-panel', label: 'Settings and log folders',
    words: 'folder open explorer config configuration grab.conf appdata logs path where location' },
  { page: '', id: 'open-config', label: 'Open grab.conf',
    words: 'advanced config configuration file text edit find method skip_hidden max_depth search_roots' },
];
const FIND_MAX = 10;
const FOUND_MS = 2000;    // the outline on the setting a match opened
const SAVED_MS = LIMIT_BADGE_MS; // "✓ Saved", as the speed limits' badge
const NOT_SAVED_MS = 8000;
// What takes the focus in a setting a match opened: its first control.
const TABBABLE = 'button:not(:disabled):not([tabindex="-1"]), input:not(:disabled), select:not(:disabled), ' +
  'textarea:not(:disabled), [tabindex="0"]';

// Shows category `id`'s page (one not listed: Servers) and marks its tab, the list's one Tab stop;
// `focus`: the tab takes the focus (the list's keys, a click, Ctrl+Tab).
function showSettingsPage(id, focus = false) {
  if (!SETTINGS_PAGES.some((p) => p.id === id)) id = 'servers';
  settings.page = id;
  for (const p of SETTINGS_PAGES) {
    const on = p.id === id;
    const tab = $(`#tab-${p.id}`);
    tab.setAttribute('aria-selected', String(on));
    tab.tabIndex = on ? 0 : -1;
    $(`#page-${p.id}`).hidden = !on;
  }
  if (id === 'interface') renderInterface(); // its date examples are of now
  if (id === 'updates') renderUpdates();
  if (id === 'about') renderAbout();
  if (focus) $(`#tab-${id}`).focus();
}

// Ctrl+Tab and Ctrl+PgDn (`by` 1), Ctrl+Shift+Tab and Ctrl+PgUp (-1): the next or previous category,
// around the ends.
function stepSettingsPage(by) {
  const n = SETTINGS_PAGES.length;
  const at = SETTINGS_PAGES.findIndex((p) => p.id === settings.page);
  showSettingsPage(SETTINGS_PAGES[(at + by + n) % n].id, true);
}

// A text's words, lower case: "MiB/s" is "mib" and "s", "io_timeout" "io" and "timeout".
function findWords(text) {
  return String(text).toLowerCase().split(/[^\p{L}\p{N}]+/u).filter(Boolean);
}

// A setting's words for Find, read once: its name and category (`name`), and all of them with its
// keywords and hint (`all`).
const findHay = new Map();
function findWordsOf(s) {
  let h = findHay.get(s.id);
  if (!h) {
    const el = document.getElementById(s.id);
    const hints = el ? [...el.querySelectorAll('.hint')].map((x) => x.textContent).join(' ') : '';
    const name = findWords(`${s.label} ${findWhere(s)}`);
    h = { name, all: [...name, ...findWords(`${s.words} ${hints}`)] };
    findHay.set(s.id, h);
  }
  return h;
}

// Where a match is, as its line says it before the name: the category, or Advanced for grab.conf.
function findWhere(s) {
  const p = SETTINGS_PAGES.find((x) => x.id === s.page);
  return p ? p.name : 'Advanced';
}

// The settings that have every word typed (each the start of one of theirs, in any case): those
// that have them in their name or category first, then in their hint or keywords; at most FIND_MAX.
function findSettings(text) {
  const want = findWords(text);
  if (!want.length) return [];
  const has = (words) => want.every((w) => words.some((x) => x.startsWith(w)));
  const named = [];
  const other = [];
  for (const s of SETTINGS_FIND) {
    const h = findWordsOf(s);
    if (has(h.name)) named.push(s);
    else if (has(h.all)) other.push(s);
  }
  return [...named, ...other].slice(0, FIND_MAX);
}

// The matches under the box while it has the focus and words: "Transfers › Files at once", or "No
// setting matches “xyz”".
function renderFind() {
  const input = $('#find-setting');
  const text = input.value.trim();
  const open = document.activeElement === input && text !== '';
  const list = $('#find-list');
  $('#find-pop').hidden = !open;
  input.setAttribute('aria-expanded', String(open && settings.found.length > 0));
  if (!open) {
    list.innerHTML = '';
    $('#find-none').textContent = '';
    input.removeAttribute('aria-activedescendant');
    return;
  }
  list.innerHTML = settings.found.map((s, i) => `<div class="opt" role="option" id="find-opt-${i}" data-i="${i}" ` +
    `aria-selected="false"><span class="f-where">${esc(findWhere(s))} ›</span> <span class="f-name">${esc(s.label)}</span></div>`).join('');
  $('#find-none').textContent = settings.found.length ? '' : `No setting matches “${text}”`;
  setFoundSel(settings.foundSel, true);
}

// The highlighted match (-1 none): one shaded, the keys' or the pointer's; `scroll`: kept in view.
function setFoundSel(i, scroll = false) {
  settings.foundSel = i;
  const input = $('#find-setting');
  for (const o of $('#find-list').querySelectorAll('.opt')) {
    const on = Number(o.dataset.i) === i;
    o.classList.toggle('on', on);
    o.setAttribute('aria-selected', String(on));
    if (on && scroll) o.scrollIntoView({ block: 'nearest' });
  }
  if (i >= 0) input.setAttribute('aria-activedescendant', `find-opt-${i}`);
  else input.removeAttribute('aria-activedescendant');
}

function clearFind() {
  $('#find-setting').value = '';
  settings.found = [];
  settings.foundSel = -1;
  renderFind();
}

// Match `i` chosen (Enter, a click): the box empties and the setting opens.
function chooseFound(i) {
  const s = settings.found[i];
  if (!s) return;
  clearFind();
  revealSetting(s.id);
}

// Opens the page of setting `id` (SETTINGS_FIND's), outlines it for FOUND_MS, puts the focus on its
// first control (it, when it is one) and scrolls it into view. One hidden (the list of servers
// while a form is open) only has its page shown.
function revealSetting(id) {
  const s = SETTINGS_FIND.find((x) => x.id === id);
  if (s && s.page) showSettingsPage(s.page);
  const el = document.getElementById(id);
  if (!el || el.hidden) return;
  clearTimeout(settings.foundTimer);
  for (const x of document.querySelectorAll('#settings-view .found')) x.classList.remove('found');
  el.classList.add('found');
  settings.foundTimer = setTimeout(() => el.classList.remove('found'), FOUND_MS);
  const control = el.matches(TABBABLE) ? el : el.querySelector(TABBABLE);
  if (control) control.focus({ preventScroll: true });
  el.scrollIntoView({ block: 'nearest' });
}

// A change made here waits for the backend's answer (`key`: its message type) before the head says
// "Saved".
function askSaved(key) {
  settings.asked.add(key);
}

// The backend's answer to a change: "✓ Saved" for SAVED_MS, or "Not saved: why" (gui.json couldn't
// be written; the change holds until grab closes) for longer. Answers nobody here asked for (the
// backend's own word, a change from Downloads) say nothing.
function onSettingAnswer(key, msg) {
  if (!settings.asked.delete(key) || !settings.open) return;
  clearTimeout(settings.savedTimer);
  settings.saved = msg.error ? { ok: false, text: `Not saved: ${msg.error}` } : { ok: true, text: '✓ Saved' };
  renderStatus();
  settings.savedTimer = setTimeout(() => {
    settings.saved = null;
    renderStatus();
  }, msg.error ? NOT_SAVED_MS : SAVED_MS);
}

// ---- settings: connection (SETTINGS.md 3.4, chunk 2a) --------------------------------------
// grab.conf [grab]'s connect_timeout, io_timeout and retries, the defaults of every server (null:
// not set, grab's own applies), and the auto-retry settings (gui.json); the host sends them in
// init, with every "servers" (a hand edit shows when Settings opens) and in each "setting" answer.
const conn = {
  // logKeep is Logging's (SETTINGS.md 3.9), a [grab] number saved the same way (the log's others
  // are in `logs` below).
  values: { connectTimeout: null, ioTimeout: null, retries: null, logKeep: null },
  builtin: { connectTimeout: 30, ioTimeout: 30, retries: 6, maxRetries: 30, proxyConnect: 120, logKeep: 1 },
  autoRetry: { on: false, times: 3, minutes: 5 },
  ssh: null, // the lists grab's logins offer: { kex, ciphers, macs, hostKeys }
  // Transfers' countdown before grab acts when the queue ends (gui.json's queueEndCountdown, seconds):
  // always a number, 60 at first; init's and each "setting" answer's.
  queueEnd: { queueEndCountdown: 60 },
  token: 0,
};
// The waits between a transfer's tries (transfer::backoff, transfer.hpp): the 6th and later 30 s.
const RETRY_WAITS = [2, 4, 8, 16, 30, 30];

// Each number box: the setting it shows (`key`: a value of conn.values, one of the auto-retry
// numbers, or with `queueEnd` Transfers' countdown, conn.queueEnd's), its range, the words said when
// what is typed isn't in it, and its unit for 1 and for any other number ("1 minute apart", "5
// minutes apart"). Auto-retry's numbers and the countdown always hold one: no blank, no Default.
const CONN_NUMS = [
  { key: 'connectTimeout', box: 'conn-connect', least: 0, most: 86400, unit: ['second', 'seconds'],
    why: 'Type a whole number of seconds from 0 (no limit) to 86400 (24 hours).' },
  { key: 'ioTimeout', box: 'conn-io', least: 1, most: 86400, unit: ['second', 'seconds'],
    why: 'Type a whole number of seconds from 1 to 86400 (24 hours).' },
  { key: 'retries', box: 'conn-retries', least: 0, most: 30, unit: ['time', 'times'],
    why: 'Type a whole number of tries from 0 to 30.' },
  { key: 'times', box: 'retry-times', least: 1, most: 10, auto: true, unit: ['time,', 'times,'],
    why: 'Type how many times, from 1 to 10.' },
  { key: 'minutes', box: 'retry-minutes', least: 1, most: 60, auto: true, unit: ['minute apart', 'minutes apart'],
    why: 'Type the minutes apart, from 1 to 60.' },
  { key: 'logKeep', box: 'log-keep', least: -1, most: 99, unit: ['file', 'files'],
    why: 'Type a whole number of older files from -1 (all of them) to 99; 0 keeps none.' },
  { key: 'queueEndCountdown', box: 'queue-end-countdown', least: 10, most: 300, queueEnd: true, unit: ['second', 'seconds'],
    why: 'Type a whole number of seconds from 10 to 300 (5 minutes).' },
];
for (const n of CONN_NUMS) Object.assign(n, { edited: false, typed: 0, whyTimer: 0 });
const connNum = (box) => CONN_NUMS.find((n) => n.box === box);
const whyOf = (n) => $(n.auto ? '#retry-why' : `#${n.box}-why`);

// What a number box holds now: the value grab keeps (null: not set, the box is blank with the
// default as its placeholder).
function heldOf(n) {
  return n.auto ? conn.autoRetry[n.key] : n.queueEnd ? conn.queueEnd[n.key] : conn.values[n.key];
}
// The default a blank box stands for (none where the box always holds a number).
function defaultOf(n) {
  return n.auto || n.queueEnd ? null : conn.builtin[n.key];
}

// The box's text: { value } (null: blank, Default) or { why }.
function numValue(n, text) {
  const t = text.trim();
  if (!t) return n.auto || n.queueEnd ? { why: n.why } : { value: null };
  if (!/^-?\d+$/.test(t)) return { why: n.why }; // a minus only where `least` allows it (-1: all the log files)
  const v = Number(t);
  if (v < n.least || v > n.most) return { why: n.why };
  return { value: v };
}

function showNumWhy(n, why, ms = 0) {
  clearTimeout(n.whyTimer);
  n.whyTimer = 0;
  const el = whyOf(n);
  el.textContent = why || '';
  el.hidden = !why;
  const box = $(`#${n.box}`);
  box.classList.toggle('bad', !!why);
  box.setAttribute('aria-invalid', String(!!why));
  if (why && ms) n.whyTimer = setTimeout(() => showNumWhy(n, ''), ms);
}

// Typed and not saved yet: the dashed amber look, until Enter or leaving the box saves it.
function showNumPending(n) {
  const v = numValue(n, $(`#${n.box}`).value);
  $(`#${n.box}-set`).classList.toggle('pending', n.edited && v.why === undefined && v.value !== heldOf(n));
}

// The unit after the box, for the number it shows: as typed when that is one, else the value held,
// else the default its placeholder shows ("1 minute apart", "0 seconds", "6 times").
function renderUnit(n) {
  const typed = numValue(n, $(`#${n.box}`).value);
  const shown = typed.why === undefined && typed.value !== null ? typed.value : heldOf(n) ?? defaultOf(n);
  $(`#${n.box}-set .unit`).textContent = n.key === 'logKeep' && shown === -1 ? 'files (all of them)' : n.unit[shown === 1 ? 0 : 1];
}

function onNumTyped(n) {
  n.edited = true;
  clearTimeout(n.typed);
  n.typed = 0;
  const v = numValue(n, $(`#${n.box}`).value);
  if (!v.why) showNumWhy(n, '');
  else if (!whyOf(n).hidden) showNumWhy(n, v.why);
  else n.typed = setTimeout(() => { n.typed = 0; showNumWhy(n, v.why); }, LIMIT_NOTE_MS);
  showNumPending(n);
  renderUnit(n);
  if (n.key === 'retries') renderWaits();
}

// Enter (`enter`) or leaving the box: a value other than the one held is saved (blank: Default);
// one that can't be is said, and the held one goes back in the box.
function commitNum(n, enter) {
  clearTimeout(n.typed);
  n.typed = 0;
  const v = numValue(n, $(`#${n.box}`).value);
  if (enter || n.edited) {
    if (v.why) showNumWhy(n, v.why, LIMIT_WHY_MS);
    else if (v.value !== heldOf(n)) sendNum(n, v.value);
  }
  n.edited = false;
  renderConnection();
}

function cancelNum(n) {
  clearTimeout(n.typed);
  n.typed = 0;
  n.edited = false;
  showNumWhy(n, '');
  renderConnection();
}

// setSetting {key, value, token}; the head says "Saved" with the backend's answer ("setting").
function sendNum(n, value) {
  if (n.auto) {
    conn.autoRetry = { ...conn.autoRetry, [n.key]: value };
    sendAutoRetry();
    return;
  }
  (n.queueEnd ? conn.queueEnd : conn.values)[n.key] = value;
  askSaved(`setting:${n.key}`);
  send({ type: 'setSetting', key: n.key, value, token: ++conn.token });
}

// Settings → Transfers → When the queue ends: init's countdown before grab acts (gui.json's
// queueEndCountdown, which the host checked: 10 to 300 s).
function takeQueueEnd(m) {
  if (Number.isInteger(m.queueEndCountdown)) conn.queueEnd.queueEndCountdown = m.queueEndCountdown;
  renderConnection();
}

function sendAutoRetry() {
  askSaved('setting:autoRetry');
  send({ type: 'setSetting', key: 'autoRetry', value: { ...conn.autoRetry }, token: ++conn.token });
}

// [grab]'s values and the auto-retry settings from the backend (init, servers).
function takeConnection(c) {
  if (!c) return;
  conn.values = { connectTimeout: c.connectTimeout ?? null, ioTimeout: c.ioTimeout ?? null, retries: c.retries ?? null,
    logKeep: c.logKeep ?? null };
  if (c.builtin) conn.builtin = { ...conn.builtin, ...c.builtin };
  if (c.autoRetry) conn.autoRetry = { ...c.autoRetry };
  renderConnection();
  replaceChar.replace = c.nameReplace ?? null; // Transfers', the other [grab] setting
  renderReplace();
  takeLog(c); // Logging's switch, file and standing
}

// The backend's answer to setSetting: what grab holds now ("Not saved: why" when it refused).
function onSetting(msg) {
  if (msg.key === 'autoRetry') {
    if (msg.value) conn.autoRetry = { ...msg.value };
  } else if (msg.key === 'nameReplace') {
    replaceChar.replace = msg.value ?? null;
    renderReplace();
  } else if (msg.key === 'log' || msg.key === 'logFile') {
    onLogSetting(msg);
  } else if (msg.key === 'browseLive' || msg.key in FORMAT_SETS) {
    takeInterface({ [msg.key]: msg.value });
  } else if (msg.key === 'keepAwake') {
    takeKeepAwake({ [msg.key]: msg.value });
  } else if (msg.key in conn.queueEnd) {
    if (Number.isInteger(msg.value)) conn.queueEnd[msg.key] = msg.value;
  } else if (msg.key in conn.values) {
    conn.values[msg.key] = msg.value ?? null;
  }
  renderConnection();
  onSettingAnswer(`setting:${msg.key}`, msg);
}

// "Waits 2, 4, 8, 16, 30 and 30 s between tries (about 1.5 min)" for the tries in the box (as
// typed, else held, else the default).
function waitsText(tries) {
  if (tries === 0) return 'A download or upload fails at the first error.';
  const waits = Array.from({ length: tries }, (_, i) => RETRY_WAITS[Math.min(i, RETRY_WAITS.length - 1)]);
  const total = waits.reduce((a, b) => a + b, 0);
  const about = total < 90 ? `${total} s` : `${(Math.round(total / 6) / 10).toLocaleString('en-US')} min`;
  const list = tries === 1 ? '2 s before the one try again'
    : tries <= RETRY_WAITS.length ? `${waits.slice(0, -1).join(', ')} and ${waits[waits.length - 1]} s between tries`
      : `${RETRY_WAITS.slice(0, 4).join(', ')}, then 30 s between tries`;
  return `Waits ${list} (${tries === 1 ? '' : 'about '}${about} in all); any progress starts the count again.`;
}
function renderWaits() {
  const n = connNum('conn-retries');
  const typed = numValue(n, $('#conn-retries').value);
  const tries = typed.why === undefined && typed.value !== null ? typed.value : heldOf(n) ?? conn.builtin.retries;
  $('#conn-waits').textContent = waitsText(tries);
}

const SSH_ROWS = [['kex', 'Key exchange'], ['ciphers', 'Ciphers'], ['macs', 'Integrity (MAC)'], ['hostKeys', 'Host keys']];
function renderConnection() {
  for (const n of CONN_NUMS) {
    const box = $(`#${n.box}`);
    if (!n.edited) {
      const held = heldOf(n);
      box.value = held === null || held === undefined ? '' : String(held);
    }
    const d = defaultOf(n);
    box.placeholder = d === null ? '' : String(d);
    if (!n.auto && !n.queueEnd) {
      $(`#${n.box}-set .num-default`).hidden = heldOf(n) === null;
      const word = n.key === 'retries' ? `Default: ${d} tries.` : n.key === 'logKeep' ? `Default: ${d} older file.` : `Default: ${d} s.`;
      $(`#${n.box}-default`).textContent = word;
    }
    showNumPending(n);
    renderUnit(n);
  }
  $('#retry-on').checked = !!conn.autoRetry.on;
  $('#auto-retry-panel').classList.toggle('off', !conn.autoRetry.on);
  renderWaits();
  const ssh = conn.ssh;
  $('#ssh-list').innerHTML = !ssh ? '' : SSH_ROWS.map(([k, label]) => {
    const names = (ssh[k] || []).map(esc).join(', ');
    return `<dt>${label}</dt><dd>${k === 'hostKeys' ? `the types you trusted with Trust, of: ${names}` : names}</dd>`;
  }).join('');
}

for (const n of CONN_NUMS) {
  const box = $(`#${n.box}`);
  box.addEventListener('input', () => onNumTyped(n));
  box.addEventListener('keydown', (ev) => {
    if (ev.key === 'Enter') {
      ev.preventDefault();
      commitNum(n, true);
    } else if (ev.key === 'Escape' && (n.edited || !whyOf(n).hidden)) {
      // A change not saved goes back; Esc again leaves Settings, as everywhere in it.
      ev.preventDefault();
      ev.stopPropagation();
      cancelNum(n);
    }
  });
  box.addEventListener('blur', () => commitNum(n, false));
}
// Default: the [grab] line removed (null), grab's own value applies again (Connection's numbers,
// and Logging's older files kept).
for (const page of ['#page-connection', '#page-logging']) {
  $(page).addEventListener('click', (ev) => {
    const b = ev.target.closest('.num-default[data-key]');
    if (!b) return;
    const n = CONN_NUMS.find((x) => x.key === b.dataset.key);
    if (!n) return;
    n.edited = false;
    showNumWhy(n, '');
    sendNum(n, null);
    renderConnection();
  });
}
$('#retry-on').addEventListener('change', (ev) => {
  conn.autoRetry = { ...conn.autoRetry, on: ev.target.checked };
  renderConnection();
  sendAutoRetry();
});

// ---- settings: transfers' names (SETTINGS.md 3.5, decision 4, chunk 2b) ------------------------
// grab.conf [grab] name_replace: the character downloads put in place of those Windows can't have
// in a name (null: grab's look-alikes, the default). The host sends it with Connection's values
// (nameReplace) in init and every "servers", and in each "setting" answer. The box is saved as the
// numbers are: Enter or leaving it, Esc puts the saved one back, Default clears it.
const replaceChar = { replace: null, edited: false, typed: 0, whyTimer: 0 };
// The nine characters Windows reserves in a name (local_name.cpp's reserved).
const REPLACE_RESERVED = '\\/:*?"<>|';
// Characters that show nothing: bidi controls, the soft hyphen, zero-width ones and word joiners,
// line and paragraph separators, the BOM (local_name.cpp's is_bidi and invisible).
const invisibleChar = (cp) => cp === 0xad || cp === 0x34f || cp === 0x61c || cp === 0x115f || cp === 0x1160 ||
  cp === 0x17b4 || cp === 0x17b5 || (cp >= 0x180b && cp <= 0x180e) || (cp >= 0x200b && cp <= 0x200f) ||
  (cp >= 0x2028 && cp <= 0x202e) || (cp >= 0x2060 && cp <= 0x206f) || cp === 0x3164 ||
  (cp >= 0xfe00 && cp <= 0xfe0f) || cp === 0xfeff || cp === 0xffa0 || (cp >= 0xfff9 && cp <= 0xfffb) ||
  (cp >= 0xe0000 && cp <= 0xe007f) || (cp >= 0xe0100 && cp <= 0xe01ef) ||
  // combining marks: one alone merges into the letter before it (a:b with U+0301 would be "áb")
  (cp >= 0x300 && cp <= 0x36f) || (cp >= 0x1ab0 && cp <= 0x1aff) || (cp >= 0x1dc0 && cp <= 0x1dff) ||
  (cp >= 0x20d0 && cp <= 0x20ff) || (cp >= 0xfe20 && cp <= 0xfe2f);

// What the box holds: { value } (null: blank, the look-alikes) or { why }, as local::replace_problem
// says it (the host checks again).
function replaceValue(text) {
  if (text === '') return { value: null };
  const chars = [...text];
  if (chars.length !== 1) return { why: 'Type one character, or nothing for the look-alikes.' };
  const cp = text.codePointAt(0);
  if (REPLACE_RESERVED.includes(text)) return { why: 'Windows can\'t use that character in a name either.' };
  if (cp < 0x20 || (cp >= 0x7f && cp <= 0x9f)) return { why: 'A control character can\'t be seen in a name.' };
  if (text === '.') return { why: 'A period would change a file\'s type (a:exe would become a.exe).' };
  if (invisibleChar(cp)) return { why: 'That character can\'t be seen in a name.' };
  return { value: text };
}

function showReplaceWhy(why, ms = 0) {
  clearTimeout(replaceChar.whyTimer);
  replaceChar.whyTimer = 0;
  const el = $('#name-replace-why');
  el.textContent = why || '';
  el.hidden = !why;
  const box = $('#name-replace');
  box.classList.toggle('bad', !!why);
  box.setAttribute('aria-invalid', String(!!why));
  if (why && ms) replaceChar.whyTimer = setTimeout(() => showReplaceWhy(''), ms);
}

// The box (as held unless being typed in), Default beside a character set, the pending look, and
// what a:b becomes with the character typed or held.
function renderReplace() {
  const box = $('#name-replace');
  if (!replaceChar.edited) box.value = replaceChar.replace ?? '';
  $('#name-replace-default').hidden = replaceChar.replace === null;
  const v = replaceValue(box.value);
  $('#name-replace-set').classList.toggle('pending', replaceChar.edited && v.why === undefined && v.value !== replaceChar.replace);
  const c = v.why === undefined ? v.value : replaceChar.replace;
  $('#name-replace-example').textContent = c === null ? 'a:b → a：b (the look-alikes)' : `a:b → a${c}b`;
}

function onReplaceTyped() {
  replaceChar.edited = true;
  clearTimeout(replaceChar.typed);
  replaceChar.typed = 0;
  const v = replaceValue($('#name-replace').value);
  if (!v.why) showReplaceWhy('');
  else if (!$('#name-replace-why').hidden) showReplaceWhy(v.why);
  else replaceChar.typed = setTimeout(() => { replaceChar.typed = 0; showReplaceWhy(v.why); }, LIMIT_NOTE_MS);
  renderReplace();
}

function sendReplace(value) {
  replaceChar.replace = value;
  askSaved('setting:nameReplace');
  send({ type: 'setSetting', key: 'nameReplace', value, token: ++conn.token });
}

// Enter (`enter`) or leaving the box: a character other than the one held is saved (blank:
// Default); one that can't be is said, and the held one goes back in the box.
function commitReplace(enter) {
  clearTimeout(replaceChar.typed);
  replaceChar.typed = 0;
  const v = replaceValue($('#name-replace').value);
  if (enter || replaceChar.edited) {
    if (v.why) showReplaceWhy(v.why, LIMIT_WHY_MS);
    else if (v.value !== replaceChar.replace) sendReplace(v.value);
  }
  replaceChar.edited = false;
  renderReplace();
}

$('#name-replace').addEventListener('input', onReplaceTyped);
$('#name-replace').addEventListener('keydown', (ev) => {
  if (ev.key === 'Enter') {
    ev.preventDefault();
    commitReplace(true);
  } else if (ev.key === 'Escape' && (replaceChar.edited || !$('#name-replace-why').hidden)) {
    // A change not saved goes back; Esc again leaves Settings, as everywhere in it.
    ev.preventDefault();
    ev.stopPropagation();
    clearTimeout(replaceChar.typed);
    replaceChar.typed = 0;
    replaceChar.edited = false;
    showReplaceWhy('');
    renderReplace();
  }
});
$('#name-replace').addEventListener('blur', () => commitReplace(false));
// Default: the [grab] line removed (null), the look-alikes again.
$('#name-replace-default').addEventListener('click', () => {
  replaceChar.edited = false;
  showReplaceWhy('');
  sendReplace(null);
  renderReplace();
});
renderReplace();

// ---- settings: logging (SETTINGS.md 3.9, decision 8, chunk 4) ---------------------------------
// grab.conf [grab] log (the switch), log_file (null: the default file, %LOCALAPPDATA%\grab\logs\
// grab.log) and log_keep (Connection's number boxes, logKeep). The host sends them with
// Connection's values (init, every "servers", each "setting" answer), with the log's standing
// (logStatus: the file written now, its size, why writing fails) and again as "logStatus" when that
// changes. Choose… asks the host for a Save As dialog (pickSaveFile), whose answer (fileSaved) is
// sent back as setSetting logFile: the host checks it can write there before saving the path.
// Clear logs asks first, then sends clearLogs; the host deletes grab's own log files only.
const logs = {
  on: false,
  file: null, // log_file as held; null: the default
  status: { on: false, path: '', folder: '', defaultFile: '', bytes: 0, error: '', capMiB: 10, defaultKeep: 1, minKeep: -1, maxKeep: 99 },
  said: '', // Clear logs' outcome, shown in the status line until the next change
};

// The file's name and its first two older ones, for the hints: grab.log → grab.1.log, grab.2.log;
// notes.txt → notes.1.txt, notes.2.txt.
function logNames(path) {
  const name = path.split(/[\\/]/).pop() || 'grab.log';
  const dot = name.lastIndexOf('.');
  const older = (k) => (dot > 0 ? `${name.slice(0, dot)}.${k}${name.slice(dot)}` : `${name}.${k}`);
  return { name, rotated: older(1), rotated2: older(2) };
}

function renderLog() {
  const s = logs.status;
  const path = logs.file ?? s.defaultFile ?? s.path;
  $('#log-on').checked = !!logs.on;
  $('#log-file').textContent = bidiVisible(path);
  $('#log-file').title = path;
  $('#log-file-default').hidden = logs.file === null;
  const { name, rotated, rotated2 } = logNames(path);
  $('#log-rotated').textContent = rotated;
  $('#log-rotated-2').textContent = rotated2;
  $('#log-cap').textContent = `${fmtNum(s.capMiB)} MiB`;
  $('#log-clear-names').textContent = `${name} and its older files (${rotated}, …) in ${s.folder || 'its folder'}`;
  const el = $('#log-status');
  const status = logs.said ? logs.said
    : !logs.on ? 'Off: nothing is written.'
      : s.error ? `grab can't write there: ${s.error}`
        : s.bytes > 0 ? `Writing to ${path} (${fmtSize(s.bytes)}).` : `Writing to ${path} (nothing yet).`;
  el.textContent = bidiVisible(status);
  el.classList.toggle('bad', !!(logs.on && s.error && !logs.said));
  $('#log-clear').disabled = false;
  renderAbout(); // its log folder
}

// The backend's word in init and "servers" (takeConnection): the keys and the standing.
function takeLog(c) {
  if (typeof c.log === 'boolean') logs.on = c.log;
  if ('logFile' in c) logs.file = c.logFile ?? null;
  if (c.logStatus && typeof c.logStatus === 'object') logs.status = { ...logs.status, ...c.logStatus };
  logs.said = '';
  renderLog();
}

// A "setting" answer for log or logFile: what grab holds (a refusal puts it back, and names why
// under the file when it was the file).
function onLogSetting(msg) {
  if (msg.key === 'log') logs.on = !!msg.value;
  else logs.file = msg.value ?? null;
  logs.said = '';
  const why = $('#log-file-why');
  why.textContent = msg.key === 'logFile' && msg.error ? msg.error : '';
  why.hidden = !why.textContent;
  renderLog();
}

// The host's word on the log's standing (after a change, a failure, Clear): it replaces Clear's.
function onLogStatus(msg) {
  if (msg.status && typeof msg.status === 'object') logs.status = { ...logs.status, ...msg.status };
  if (typeof logs.status.on === 'boolean') logs.on = logs.status.on;
  logs.said = '';
  renderLog();
}

function sendLog(key, value) {
  askSaved(`setting:${key}`);
  send({ type: 'setSetting', key, value, token: ++conn.token });
}

$('#log-on').addEventListener('change', (ev) => {
  logs.on = ev.target.checked;
  logs.said = '';
  renderLog();
  sendLog('log', logs.on);
});
$('#log-choose').addEventListener('click', () => {
  send({ type: 'pickSaveFile', purpose: 'log', current: logs.file ?? logs.status.defaultFile ?? '' });
});
// The dialog's pick, saved as the file (the host checks it can write there first; its refusal
// shows under the file).
function onFileSaved(msg) {
  if (msg.purpose !== 'log' || !msg.path) return;
  $('#log-file-why').hidden = true;
  sendLog('logFile', msg.path);
}
$('#log-open').addEventListener('click', () => send({ type: 'openFolder', which: 'log' }));
$('#log-file-default').addEventListener('click', () => {
  $('#log-file-why').hidden = true;
  sendLog('logFile', null);
});
// Clear logs: the question names what goes, and only OK sends.
$('#log-clear').addEventListener('click', () => {
  const path = logs.file ?? logs.status.defaultFile ?? logs.status.path;
  const { name, rotated } = logNames(path);
  showModal({
    title: 'Clear grab\'s logs?',
    html: `<p><b>${esc(name)}</b> and its older files (${esc(rotated)}, …) in <b>${esc(logs.status.folder || path)}</b> will be deleted.</p>\n` +
      '<p class="muted">Nothing else in that folder is touched. Logging goes on with a new file if it is on.</p>',
    ok: 'Clear logs',
    danger: true,
    onOk: () => send({ type: 'clearLogs' }),
  });
});
function onLogsCleared(msg) {
  if (msg.status && typeof msg.status === 'object') logs.status = { ...logs.status, ...msg.status };
  const n = msg.deleted || 0;
  logs.said = msg.error ? `Couldn't clear the logs: ${msg.error}` : n === 0 ? 'Nothing to clear: there were no log files.'
    : `Cleared: ${n === 1 ? '1 file' : `${fmtNum(n)} files`} deleted.`;
  renderLog();
  $('#log-status').classList.toggle('bad', !!msg.error);
}
renderLog();
renderUpdates(); // "Never checked." until init says otherwise

// ---- settings: servers -------------------------------------------------------------------

const AUTH_TEXT = { password: 'password', key: 'key file', agent: 'ssh-agent', stored_key: 'key in grab\'s store' };
// How a server is searched (the backend's search_method): find, the folders listed by grab, or
// find where grab's check finds it.
const SEARCH_TEXT = {
  find: 'find',
  walk: 'listing folders',
  probe: 'find or listing folders',
};
const SEARCHED_TEXT = {
  find: 'with find',
  walk: 'by listing folders',
  probe: 'with find, else by listing folders',
};

function showSettingsBanner(text, hint = '', detail = '') {
  const b = $('#settings-banner');
  b.hidden = !text;
  showProblem(b.querySelector('.banner-text'), text, hint, detail);
}
$('#settings-banner').addEventListener('click', (ev) => {
  if (ev.target.closest('.strip-x')) closeStrip(ev.currentTarget, () => showSettingsBanner(''));
});

function setStatus(text) {
  endWait();
  settings.status = text;
  renderStatus();
}

const WAIT_COUNTS_S = 5; // a wait this long says how long it has been
const CANCELLED_MS = 3000; // "Cancelled." in the head

// A server's host keys are being read, for a Save or Trust… (ADD-SERVER.md 5.3): the head says so until
// the answer. `through`: its route ("Main", "the SOCKS5 proxy"; '' directly); `address`: the one being
// tried, when the server's name has several, which comes in further messages.
function onServerReaching(msg) {
  if (settings.cancelling) return;
  if (!settings.wait) settings.wait = { from: performance.now(), timer: setInterval(renderStatus, 250) };
  Object.assign(settings.wait, { at: hostPort(msg.host, msg.port), through: msg.through || '', address: msg.address || '' });
  settings.status = '';
  renderStatus();
}

function endWait() {
  if (settings.wait) clearInterval(settings.wait.timer);
  settings.wait = null;
}

// What the head says of a wait after `seconds` of it: its words, and the seconds once it counts them.
function waitWords(w, seconds) {
  const where = `${w.at}${w.address ? ` (${w.address})` : ''}${w.through ? ` through ${w.through}` : ''}…`;
  return seconds < WAIT_COUNTS_S ? [`Connecting to ${where}`, ''] : [`Still waiting for ${where}`, ` ${seconds} s`];
}

// Cancel, the head's and an open form's: the backend stops waiting within a quarter of a second and
// answers "serverCancelled" (a login it has begun is waited for all the same).
function cancelServer() {
  settings.cancelling = true;
  clearTimeout(settings.savedTimer); // the last answer still said, an earlier Cancel's say, is over
  settings.saved = null;
  setStatus('');
  send({ type: 'serverCancel' });
}

function onServerCancelled(msg) {
  if (msg.form && settings.form && !forThisForm(msg)) return; // of the form before: nothing in this one was cancelled
  if (!msg.test) formStopped();
  setStatus('');
  clearTimeout(settings.savedTimer);
  settings.saved = { ok: null, text: msg.test ? 'Test cancelled.' : 'Cancelled.' };
  renderStatus();
  settings.savedTimer = setTimeout(() => {
    settings.saved = null;
    renderStatus();
  }, CANCELLED_MS);
}

let statusHtml = ''; // the head's status as last written: the seconds alone change without it

// The head's status: what runs (with a spinner while busy), else the last change's answer. The seconds
// of a wait are left out of what a screen reader is told: it would read every one of them.
function renderStatus() {
  const el = $('#settings-status');
  const w = settings.wait;
  const [words, waited] = w ? waitWords(w, Math.floor((performance.now() - w.from) / 1000)) : ['', ''];
  const s = settings.saved;
  const text = words || settings.status || (!settings.busy ? '' : !settings.cancelling ? 'Working…' : s ? '' : 'Cancelling…');
  const look = s && s.ok !== null ? ` class="${s.ok ? 'good' : 'bad'}"` : '';
  const html = text ? `${settings.busy ? '<span class="spinner"></span>' : ''}${esc(text)}<span class="waited" aria-hidden="true"></span>`
    : s ? `<span${look}>${esc(s.text)}</span>` : '';
  if (html !== statusHtml) {
    el.innerHTML = html;
    statusHtml = html;
  }
  const seconds = el.querySelector('.waited');
  if (seconds && seconds.textContent !== waited) seconds.textContent = waited;
  $('#settings-cancel').hidden = !settings.busy;
  renderFormActions();
  $('#add-server').disabled = settings.busy || !!settings.form;
}

function refreshServers() {
  if (!settings.busy) send({ type: 'servers' });
}

// Opens Settings on the category last shown, or on `page` (the import banner's Servers, the
// schedule hint's Transfers), or on Servers with the add form (`addFirst`: the empty Browse's Add
// server). Opened afresh it reads the servers again and the focus goes to Find a setting (to
// `page`'s tab, or the form's first field); already open, it only goes to that category.
function openSettings(addFirst = false, page = '') {
  const fresh = !settings.open;
  if (fresh) {
    settings.open = true;
    document.body.classList.add('in-settings');
    $('#search-view').hidden = true;
    $('#settings-view').hidden = false;
    showSettingsBanner('');
    refreshServers();
    closeForm();
  }
  showSettingsPage(addFirst ? 'servers' : page || settings.page);
  if (addFirst) openForm(null);
  else if (page) $(`#tab-${settings.page}`).focus();
  else if (fresh) $('#find-setting').focus();
}

function closeSettings() {
  if (settings.form) leaveForm();
  settings.open = false;
  clearFind();
  clearTimeout(settings.savedTimer);
  settings.saved = null;
  forgetKeySaid();
  renderStatus();
  document.body.classList.remove('in-settings');
  $('#settings-view').hidden = true;
  $('#search-view').hidden = false;
  $('#query').focus();
}

// ← Back, Alt+← and Esc (once Find a setting is empty): an open server form is cancelled first,
// whichever category shows (a Save logging in stops, the secrets are cleared), back to
// the servers; otherwise Settings closes.
function settingsBack() {
  if (settings.form) {
    const inForm = $('#server-form').contains(document.activeElement);
    $('#form-cancel').click();
    if (inForm || settings.page !== 'servers') $(`#tab-${settings.page}`).focus();
  } else {
    closeSettings();
  }
}

// `route`: the proxy the server's card says it goes through ("the SOCKS5 proxy 127.0.0.1:9050"), or
// its jump host ("Main"), for a test still running; a result says the one its login went through
// (`through`). A server used only as a jump host only logs in (`loginOnly`).
function testLine(t, route = '') {
  if (!t) return '';
  if (t.pending) {
    return `<span class="muted"><span class="spinner"></span>Testing the connection${route ? ` through ${esc(route)}` : ''}…</span>`;
  }
  if (t.error) return `<span><span class="bad">✗ Test failed:</span> <span class="detail">${esc(t.error)}</span></span>`;
  // A server grab doesn't connect to: why, and nothing tried.
  if (t.unusable) return `<span><span class="bad">✗ Not usable:</span> <span class="detail">${esc(t.unusable)}</span></span>`;
  const via = t.through ? ` through ${esc(t.through)}` : '';
  // As `grab server test` says it: grab's login listed the home folder, or a search folder in its place
  // (`listed`), and whether the server let it in with no password.
  if (t.ok) {
    const how = (t.withoutPassword ? ' · logged in without a password (the server asks for none)' : t.loginOnly ? ' · logged in' : '') +
      (t.loginOnly ? ' (used only as a jump host)' : ` · ${t.listed ? esc(t.listed) : 'home folder'} listed`) +
      (t.grabSearch ? ` · searches ${esc(t.grabSearch)}` : '') +
      (t.checksums ? ` · ${esc(t.checksums)}` : '') + agreedText(t.agreed);
    return `<span class="good">✓ Connection OK${via}</span><span class="muted">${how}</span>`;
  }
  // What to check then, and the library's own words, each on a line of its own (showProblem's).
  const more = (t.grabHint ? `<span class="problem-hint">${esc(t.grabHint)}</span>` : '') +
    (t.grabDetail ? `<span class="problem-detail">Details: ${esc(t.grabDetail)}</span>` : '');
  // Saved with Save anyway: what stopped the login before the save (ADD-SERVER.md 5.5).
  if (t.notYet) return `<span><span class="bad">✗ Not working yet:</span> <span class="detail">${esc(t.grabError || 'failed')}</span>${more}</span>`;
  return `<span><span class="bad">✗ Connection${via} failed:</span> <span class="detail">${esc(t.grabError || 'failed')}</span>${more}</span>`;
}

// What a server agreed to at Test (decision 3): " · agreed: curve25519-sha256 · ssh-ed25519 ·
// chacha20-poly1305@openssh.com" (a MAC only beside a cipher without its own integrity).
function agreedText(a) {
  if (!a || !a.kex) return '';
  return ` · agreed: ${[a.kex, a.hostKey, a.cipher, a.mac].filter(Boolean).map(esc).join(' · ')}`;
}

// The proxy a server goes through, never its password, and where a kept one comes from:
// " · through the SOCKS5 proxy alice@127.0.0.1:9050"; its jump host, " · through Main"
// (JUMPHOSTS.md 3.11); '' directly.
function routeText(s) {
  const kept = s.routeFrom === 'kept'
    ? ' (kept in grab\'s store: from rclone, or a proxy line since removed; Edit writes it into grab.conf)' : '';
  return (s.route ? ` · through ${esc(s.route)}${kept}` : '') + (s.jump ? ` · through ${esc(s.jump)}` : '');
}

// What a server is to those that go through it: " · jump host for Box, Lab"; '' for the rest.
function jumpForText(s) {
  return s.jumpFor && s.jumpFor.length ? ` · jump host for ${esc(s.jumpFor.join(', '))}` : '';
}

// How a server logs in, and whether what it needs is saved (never the value): "password
// (saved)", "password (none saved: enter it with Edit)".
function loginText(s) {
  const how = AUTH_TEXT[s.auth];
  if (s.auth === 'password' && s.secretSaved === true) return `${how} (saved)`;
  if (s.auth === 'password' && s.secretSaved === false) return `${how} <span class="warn">(none saved: enter it with Edit)</span>`;
  if (s.auth === 'key' && s.secretSaved === true) return `${how} (passphrase saved)`;
  if (s.auth === 'stored_key' && s.secretSaved === false) return `${how} <span class="warn">(not in the store: choose another login with Edit)</span>`;
  return how;
}

// A day (Unix seconds) as Settings → Interface writes dates: "2026-11-28", or the user's short date
// like Windows ("28.11.2026"); '' when unknown.
function fmtDay(sec, style = formats.date) {
  if (!Number.isFinite(sec) || sec <= 0) return '';
  const d = new Date(sec * 1000);
  if (Number.isNaN(d.getTime())) return '';
  const l = formats.locale;
  if (style === 'windows' && l && l.shortDate) return fmtPattern(d, l.shortDate, l);
  return `${d.getFullYear()}-${pad2(d.getMonth() + 1)}-${pad2(d.getDate())}`;
}

// When a server's learned limit was learned (s.learned.since): "on 2026-11-28", or "earlier" for one
// an older grab kept.
function learnedWhen(l) {
  const day = fmtDay(l.since);
  return day ? `on <span class="day">${esc(day)}</span>` : 'earlier';
}

// The Forget beside a learned limit (LIMITS.md 3.2): what grab learned of the server's connections
// goes, so it tries its ceiling again.
function forgetButton(s) {
  return `<button type="button" class="link" data-act="forget-limit" data-name="${escAttr(s.name)}"` +
    `${settings.busy ? ' disabled' : ''}>Forget</button>`;
}

// The connections grab goes by for a server, on its card (LIMITS.md 3.9): "up to 12 download
// connections (automatic)", "up to 3 download connections" when written; what it learned from
// refusals below that, with Forget ("up to 4 download connections (Box took no more on 2026-11-28;
// automatic 14 · Forget)"), one it goes by for now without remembering it, or a try at one more.
function connsText(s) {
  const up = (n) => `up to ${n} download connection${n === 1 ? '' : 's'}`;
  const l = s.learned;
  if (!l) return `${up(s.connections || s.maxConnections || s.autoConnections)}${s.maxConnections ? '' : ' (automatic)'}`;
  if (l.trying) return `${up(l.limit + 1)} (trying one more than the ${l.limit} learned ${learnedWhen(l)})`;
  const ceiling = `${s.maxConnections ? `yours is ${s.maxConnections}` : `automatic ${s.autoConnections}`} · ${forgetButton(s)}`;
  const name = esc(s.name);
  if (l.live === 'shared') {
    return `${up(l.limit)} for now (${name} took no more while another grab was connected to it: not remembered; ${ceiling})`;
  }
  if (l.live === 'unsaved') return `${up(l.limit)} (${name} took no more, and grab couldn't save it: until grab closes; ${ceiling})`;
  return `${up(l.limit)} (${l.since > 0 ? `${name} took no more ${learnedWhen(l)}` : 'learned earlier'}; ${ceiling})`;
}

// The form's hint beside Connections (LIMITS.md 3.9): automatic's number, and what grab goes by
// below the ceiling, with Forget: "blank = automatic (14; grab uses 4, learned on 2026-11-28 ·
// Forget)".
function connsHint(s) {
  if (!s) return 'blank = automatic';
  const l = s.learned;
  const auto = `blank = automatic (${s.autoConnections}`;
  if (!l) return `${auto})`;
  if (l.trying) return `${auto}; grab is trying ${l.limit + 1}, one more than the ${l.limit} learned ${learnedWhen(l)})`;
  if (l.live === 'shared') return `${auto}; grab uses ${l.limit} for now, while another grab is connected to ${esc(s.name)} · ${forgetButton(s)})`;
  if (l.live === 'unsaved') return `${auto}; grab uses ${l.limit} until it closes · ${forgetButton(s)})`;
  return `${auto}; grab uses ${l.limit}, learned ${learnedWhen(l)} · ${forgetButton(s)})`;
}

// The form's Connections placeholder and hint, for the server it edits as the list has it now.
function renderConnsHint() {
  const f = settings.form;
  const s = f && f.editing ? settings.servers.find((x) => x.name === f.name) : null;
  $('#f-conns').placeholder = s ? String(s.autoConnections) : '';
  $('#conns-hint').innerHTML = connsHint(s);
}

// Settings started or ended a server change: the cards, or with the form open its head and the
// hint's Forget, follow the busy state.
function onSettingsBusy(msg) {
  settings.busy = msg.busy;
  settings.cancelling = false;
  if (msg.busy) {
    if (settings.saved && settings.saved.ok === null) settings.saved = null; // the Cancel before this is over
  } else {
    settings.status = '';
    endWait();
    if (settings.form) settings.form.sending = false;
    // A test still "pending" now was cancelled: its result comes before this message.
    for (const k of Object.keys(settings.tests)) if (settings.tests[k].pending) delete settings.tests[k];
  }
  if (settings.form) {
    renderStatus();
    renderConnsHint();
  } else renderServers();
}

function serverCard(s) {
  const btn = (act, label, cls = '') =>
    `<button type="button" class="${cls}" data-act="${act}" data-name="${escAttr(s.name)}"${settings.busy ? ' disabled' : ''}>${label}</button>`;
  const actions = [];
  if (!s.error) {
    actions.push(btn('test', 'Test'));
    // Not for a server grab doesn't connect to (its card says why): Trust would be refused.
    // One with a pinned key reads it again instead: the same, or the changed one's question.
    if (!s.guard) actions.push(s.pinned ? btn('host-key', 'Host key…') : btn('trust', 'Trust…'));
  }
  // A section without connection details (or with ones grab can't read) is filled in with Edit.
  actions.push(btn('edit', 'Edit'));
  // Never one used only as a jump host: nothing is searched or downloaded there (decision 5).
  if (!s.error && !s.isDefault && !s.jumpOnly) actions.push(btn('default', 'Make default'));
  actions.push(btn('remove', 'Remove', 'danger'));

  const where = s.roots.length ? s.roots.join(', ') : '~';
  // A jump-only server's searches and downloads aren't said: it has none.
  const meta = s.error
    ? `<span class="bad">${esc(s.error)}</span>`
    : `${escName(s.user)}@${esc(hostPort(s.host, s.port))}${routeText(s)}${jumpForText(s)} · ${loginText(s)}` +
      (s.jumpOnly ? '' : ` · searched ${SEARCHED_TEXT[s.search] || SEARCHED_TEXT.probe} in ${esc(where)}, depth ${s.depth}` +
        ` · ${connsText(s)}`) +
      (s.connectionKeys ? ` · ${esc(s.connectionKeys)}` : '');
  const status = [];
  if (!s.error && !s.guard) {
    status.push(s.pinned && s.keyChanged ? '<span class="bad">✗ The host key has changed: Host key… to check it</span>'
      : s.pinned ? '<span class="good">✓ Host key pinned</span>'
      : '<span class="warn">⚠ Host key not trusted yet: grab won\'t connect to this server until you pin its key with Trust….</span>');
    // Its jump host trusted first (JUMPHOSTS.md 3.4): nothing goes through one that isn't.
    const via = s.jump ? serverNamed(s.jump) : null;
    if (via && !via.error && !via.guard && !via.pinned) {
      status.push(`<span class="warn">⚠ ${esc(via.name)}'s host key isn't trusted yet: Trust ${esc(via.name)} first, ` +
        `as ${esc(s.name)} goes through it.</span>`);
    } else if (via && !via.error && !via.guard && via.keyChanged) {
      status.push(`<span class="bad">✗ ${esc(via.name)}'s host key has changed: Host key… on ${esc(via.name)}'s card to check it</span>`);
    }
  }
  // Why grab doesn't connect to it at all (a proxy, an ssh command, a jump host it can't go
  // through...), and how to change that.
  if (!s.error && s.guard) status.push(`<span class="bad">✗ Not usable: ${esc(s.guard)}</span>`);
  const test = testLine(settings.tests[s.name], s.route || s.jump);
  const said = settings.keySaid && settings.keySaid.name === s.name ? settings.keySaid : null;
  const keySaid = !said ? '' : `<div class="key-said"><span class="good">✓ ${esc(said.text)}</span>` +
    (said.detail ? `<span class="problem-detail">Details: ${esc(said.detail)}</span>` : '') + '</div>';
  return `<div class="server">` +
    `<div class="server-top"><span class="server-name">${escName(s.name)}</span>` +
    `${s.isDefault ? '<span class="badge">default</span>' : ''}` +
    `${s.jumpOnly ? '<span class="badge">jump host only</span>' : ''}` +
    `<span class="server-actions">${actions.join('')}</span></div>${keySaid}` +
    `<div class="server-meta">${meta}</div>` +
    `<div class="server-status">${status.map((x) => `<span>${x}</span>`).join('')}${test}</div></div>`;
}

// Servers: the cards, or the add/edit form in their place, a sub-page ("Servers › Add a server")
// without Add server, kept as it is while another category is open.
function renderServers() {
  const list = $('#server-list');
  const form = !!settings.form;
  list.hidden = form;
  $('#server-form').hidden = !form;
  $('#form-crumb').hidden = !form;
  $('#add-server').hidden = form;
  renderStatus();
  if (form) return;
  list.innerHTML = settings.servers.length ? settings.servers.map(serverCard).join('')
    : '<div class="settings-empty">No servers yet. Add the Linux server you want to download from: ' +
      'grab connects over SFTP/SSH with a password, a key file or ssh-agent.<br>' +
      '<button type="button" class="primary" data-act="add">Add a server</button></div>';
}

// A saved password stays only with the user, host and port it was typed for, compared exactly
// as the backend's binding does (G40); a key's passphrase moves with the server but stays only
// with its key file.
function keepsSecret(auth) {
  const f = settings.form;
  if (!f || !f.editing || f.origAuth !== auth || !f.secretSaved) return false;
  if (auth === 'key') return $('#f-key').value.trim() === f.origKey;
  return auth !== 'password' || ($('#f-host').value.trim() === f.origHost &&
    $('#f-user').value.trim() === f.origUser && intOf('#f-port') === f.origPort);
}

function setSecretPlaceholder() {
  const auth = settings.auth;
  const f = settings.form;
  $('#f-secret').placeholder = keepsSecret(auth)
    ? (auth === 'key' ? 'Leave blank to keep the saved passphrase' : 'Leave blank to keep the saved password')
    : auth === 'key' ? 'Only if the key has one'
    : f && f.editing && f.origAuth === 'password' && f.secretSaved ? 'Enter it again for the new user, host or port' : '';
}

function setAuth(auth) {
  settings.auth = auth;
  for (const b of $('#f-auth').querySelectorAll('button')) b.setAttribute('aria-checked', String(b.dataset.auth === auth));
  for (const el of document.querySelectorAll('[data-auth-only]')) el.hidden = !el.dataset.authOnly.split(' ').includes(auth);
  $('#secret-label').textContent = auth === 'key' ? 'Passphrase' : 'Password';
  setSecretPlaceholder();
  // grab logs in by itself, with the passphrase too, and searches every server the same way: find
  // where the server has GNU find, else by listing folders.
  $('#secret-hint').textContent =
    'Kept in grab\'s own password store, encrypted for your Windows account; never in grab.conf or on a command line.';
  const searches = 'searches use find where the server has it, else grab lists its folders.';
  $('#auth-hint').textContent = {
    password: `Works without a shell (e.g. storage boxes); ${searches}`,
    key: 'Searches use find where the server has it, else grab lists its folders.',
    agent: `Uses the keys loaded in the Windows ssh-agent (ssh-add); ${searches}`,
  }[auth];
  renderFormActions();
}

// ---- the route (PROXIES.md 3.5, JUMPHOSTS.md 3.11) ---------------------------------------------
// Connect: Directly, through a SOCKS5 or HTTP proxy with its host, port, user and password, or
// through another saved server (the jump host), as `grab server add` asks. An Edit starts from the
// backend's proxyOffer and jumpOffer (what a save that keeps them leaves: its `proxy` or `jump`
// line, else a proxy grab's store keeps for it, said where from), never a saved password, only
// that one is saved; when the save can't keep its route as it is (routeStart) no choice is on until
// one is made.

// The proxy's host as typed, an IPv6 address without its brackets (grab.conf's form).
function proxyHostOf() {
  return $('#f-proxy-host').value.trim().replace(/^\[(.*)\]$/, '$1');
}

function setProxyKind(kind) {
  settings.proxy = kind;
  for (const b of $('#f-proxy').querySelectorAll('button')) b.setAttribute('aria-checked', String(b.dataset.proxy === kind));
  const via = kind === 'socks5' || kind === 'http';
  for (const el of document.querySelectorAll('[data-proxy-only]')) el.hidden = !via;
  for (const el of document.querySelectorAll('[data-through-only]')) el.hidden = kind !== 'jump';
  setProxySecretPlaceholder();
  holdForJump();
  renderFormActions();
}

// What an Edit of `s` starts Connect from: { kind, why }; kind null, with why, when the save can't
// keep its route as it is: both a proxy and a jump host (grab takes one), grab's copy of a jump host
// kept with no jump line (grab refuses it rather than go around one), proxies grab can't offer
// (proxyWhy), or a jump host where Another server can't be chosen. A new server: directly.
function routeStart(s) {
  if (!s) return { kind: 'none', why: '' };
  const o = s.proxyOffer;
  const proxied = !!o && o.kind !== 'none';
  if (proxied && s.jumpOffer) {
    return { kind: null, why: `${s.name} has both a proxy and a jump host, and grab takes one: choose Directly, SOCKS5 ` +
      'proxy, HTTP proxy or Another server.' };
  }
  if (s.jumpLost && !proxied) {
    return { kind: null, why: `${s.name} has a jump host kept in grab's store but no jump line in grab.conf: choose ` +
      'Another server and its jump host, or Directly.' };
  }
  if (!o) {
    return { kind: null, why: `${s.proxyWhy ? `${s.proxyWhy.replace(/\.$/, '')}. ` : ''}Choose Directly, SOCKS5 proxy, ` +
      'HTTP proxy or Another server.' };
  }
  if (s.jumpOffer) {
    const why = jumpWhyNot();
    return why ? { kind: null, why } : { kind: 'jump', why: '' };
  }
  return { kind: o.kind, why: '' };
}

// ---- through another server (JUMPHOSTS.md 3.11) ------------------------------------------------
// Connect's "Another server": the Through list holds the saved servers but this one, in grab.conf's
// order, one that goes through another itself greyed ("goes through Lab": grab takes one jump host);
// the choice itself is greyed on the form of a server others go through, and while there is none to
// go through. With it chosen, Connect from and being a jump host belong to the jump host: their
// fields are greyed and emptied, what they held put back when another way is chosen.

// The saved server called `name` as the backend matches it: as written, else ignoring case.
function serverNamed(name) {
  if (!name) return null;
  const lower = name.toLowerCase();
  return settings.servers.find((x) => x.name === name) || settings.servers.find((x) => x.name.toLowerCase() === lower) || null;
}

// The servers the form's server could go through: { name, via } for each saved one but itself,
// `via` the one it goes through itself ('' none).
function jumpChoices() {
  const f = settings.form;
  const self = f && f.editing ? f.name.toLowerCase() : null;
  return settings.servers.filter((x) => x.name.toLowerCase() !== self).map((x) => ({ name: x.name, via: x.jump || '' }));
}

// Why the form's server can't go through another one ('' when it can): servers go through it (one
// hop), or there's no saved server to go through.
function jumpWhyNot() {
  const f = settings.form;
  const self = f && f.editing ? serverNamed(f.name) : null;
  const others = self && self.jumpFor ? self.jumpFor : [];
  if (others.length) {
    return `${others.join(', ')} ${others.length === 1 ? 'goes' : 'go'} through ${self.name}, so ${self.name} connects ` +
      'directly or through a proxy.';
  }
  if (!jumpChoices().some((c) => !c.via)) {
    return 'To go through another server, add that server first: there\'s no saved server to go through yet (one that ' +
      'connects directly or through a proxy).';
  }
  return '';
}

// Another server greyed, and why, under Connect (not twice: the Edit's own reason may say it).
function renderJumpChoice() {
  const why = jumpWhyNot();
  const b = $('#f-proxy button[data-proxy="jump"]');
  b.disabled = !!why;
  const el = $('#jump-why');
  el.textContent = bidiVisible(why);
  el.hidden = !why || (settings.form && settings.form.routeWhy === why);
}

// The Through list, `chosen` selected: a name no saved server has (its jump host removed) shown as
// it is, greyed, so the save says why; none chosen yet, "Choose a server…".
function renderJumpList(chosen) {
  const choices = jumpChoices();
  const options = [];
  if (!chosen) options.push('<option value="" disabled selected>Choose a server…</option>');
  if (chosen && !choices.some((c) => c.name === chosen)) {
    options.push(`<option value="${escAttr(chosen)}" disabled selected>${escName(chosen)} (not one to go through)</option>`);
  }
  for (const c of choices) {
    options.push(`<option value="${escAttr(c.name)}"${c.via ? ' disabled' : ''}${c.name === chosen ? ' selected' : ''}>` +
      `${escName(c.name)}${c.via ? ` (goes through ${escName(c.via)})` : ''}</option>`);
  }
  $('#f-jump').innerHTML = options.join('');
}

// The jump host chosen ('' none yet).
function jumpOf() {
  return settings.proxy === 'jump' ? $('#f-jump').value : '';
}

// Connect from and "Use only as a jump host" are the jump host's while Another server is chosen
// (a bind there is refused, JUMPHOSTS.md 3.9; grab takes one jump host): greyed and emptied, what
// they held kept for another choice.
function holdForJump() {
  const f = settings.form;
  if (!f) return;
  const on = settings.proxy === 'jump';
  if (on && !f.held) {
    f.held = { bind: $('#f-bind').value, jumpOnly: $('#f-jump-only').checked };
    $('#f-bind').value = '';
    $('#f-jump-only').checked = false;
  } else if (!on && f.held) {
    $('#f-bind').value = f.held.bind;
    $('#f-jump-only').checked = f.held.jumpOnly;
    f.held = null;
  }
  $('#f-bind').disabled = on;
  $('#f-jump-only').disabled = on;
  renderJumpHint();
}

// The hints that name the jump host and this server: Through's, Connect from's and the jump-only
// switch's.
function renderJumpHint() {
  const f = settings.form;
  if (!f) return;
  const on = settings.proxy === 'jump';
  const j = jumpOf() || 'the jump host';
  const J = j.charAt(0).toUpperCase() + j.slice(1);
  const name = (f.editing ? f.name : $('#f-name').value.trim()) || 'this server';
  $('#jump-hint').textContent = bidiVisible(`grab logs in to ${j} first and connects to ${name} from there: write Host ` +
    `and Port as ${j} sees them (often a private address). grab never goes around ${j}. ${J} logs in as its own card ` +
    'says; its proxy, if it has one, carries the first step.');
  const held = f.held || { bind: '', jumpOnly: false };
  $('#f-bind').placeholder = on ? `set on ${j}` : 'any address';
  $('#bind-hint').textContent = bidiVisible(on
    ? `Through a jump host, connections leave this PC as ${j}'s do: set Connect from on ${j}.` +
      (held.bind ? ` Saving leaves this server's own (${held.bind}) out.` : '')
    : 'The address on this PC its connections leave from, such as a VPN\'s (blank: any).');
  $('#jump-only-hint').textContent = on
    ? 'A server that goes through another can\'t be a jump host itself (grab takes one jump host).' +
      (held.jumpOnly ? ' Saving turns this off.' : '')
    : 'Kept out of Browse, All servers and searches; Test only logs in.';
}

// The proxy's saved password stays only with the proxy and user it was typed for (as the backend
// keeps it: the same kind, host, port and user as offered); otherwise blank means none.
function keepsProxySecret() {
  const f = settings.form;
  const o = f && f.proxyOffer;
  if (!f || !f.editing || !o || !o.passwordSaved) return false;
  return settings.proxy === o.kind && proxyHostOf() === o.host && intOf('#f-proxy-port') === o.port &&
    $('#f-proxy-user').value.trim() === o.user;
}

// The password goes to the proxy only with a user (as the backend sends it).
function setProxySecretPlaceholder() {
  const f = settings.form;
  const input = $('#f-proxy-secret');
  const user = $('#f-proxy-user').value.trim() !== '';
  input.disabled = !user;
  if (!user) input.value = '';
  input.placeholder = !user ? 'Only with a proxy user'
    : keepsProxySecret() ? 'Leave blank to keep the saved password'
    : f && f.editing && f.proxyOffer && f.proxyOffer.passwordSaved ? 'Type it again for this proxy and user, or leave blank for none'
    : 'Only if the proxy wants one';
}

// Under Connect: why an Edit has to choose (routeStart), or where an offered proxy comes from.
function renderProxyFrom() {
  const f = settings.form;
  const el = $('#proxy-from');
  const o = f && f.proxyOffer;
  const choose = !!(f && f.editing && f.routeWhy);
  let text = '';
  if (choose) {
    text = f.routeWhy;
  } else if (o && o.from === 'kept') {
    text = `${f.name} goes through ${o.said}, kept in grab's store (from rclone, or a proxy line since removed): ` +
      'Save writes it into grab.conf.';
  }
  el.textContent = bidiVisible(text);
  el.hidden = !text;
  el.classList.toggle('warn', choose);
}

// The open form's errors, or those of `fields` alone, and what they say of their fields.
function clearFieldErrors(fields = null) {
  for (const el of document.querySelectorAll('.field-error')) {
    if (fields && !fields.includes(el.dataset.for)) continue;
    el.textContent = '';
    for (const input of document.querySelectorAll(`[aria-describedby~="${el.id}"]`)) markField(input, el, false);
  }
}

// For a screen reader: `input`'s text is wrong, and `slot` says why.
function markField(input, slot, wrong) {
  const by = (input.getAttribute('aria-describedby') || '').split(' ').filter((id) => id && !id.startsWith('error-'));
  if (wrong) by.unshift(slot.id);
  if (by.length) input.setAttribute('aria-describedby', by.join(' ')); else input.removeAttribute('aria-describedby');
  if (wrong && input.tagName !== 'BUTTON') input.setAttribute('aria-invalid', 'true'); else input.removeAttribute('aria-invalid');
}

let formId = 0; // the forms are numbered: the host does nothing for one that is closed, and its late answers are nobody's

function openForm(name) {
  if (settings.form) leaveForm();
  const s = name ? settings.servers.find((x) => x.name === name) : null;
  // A section without connection details (s.error) starts from a blank host and user.
  const known = s && !s.error;
  formId += 1;
  settings.form = { id: formId, editing: !!s, name: s ? s.name : '', origAuth: known ? s.auth : null,
    origHost: known ? s.host : '', origUser: known ? s.user : '', origPort: known ? s.port : 22,
    origKey: known ? (s.keyFile || '') : '', secretSaved: !!known && s.secretSaved === true,
    // What Connect starts from: a new server connects directly (PROXIES.md decision 2); an Edit
    // from its proxy or jump host (JUMPHOSTS.md 3.11), or nothing, with why (routeWhy).
    proxyOffer: s ? s.proxyOffer || null : null, proxyWhy: s ? s.proxyWhy || '' : '',
    jumpOffer: s ? s.jumpOffer || '' : '', routeWhy: '',
    // Connect from and the jump-only switch as they were before Another server was chosen.
    held: null,
    // A Save's answer is awaited, `sent` the login it went with (loginNow) and `again` whether by Try again;
    // `failed`: { login, msg } of the last login that failed ("serverLoginFailed"), or null.
    sending: false, sent: '', again: false, failed: null };
  forgetKeySaid();
  $('#form-title').textContent = s ? (known ? `Edit ${nameVisible(s.name)}` : `Fill in ${nameVisible(s.name)}'s connection details`) : 'Add a server';
  $('#f-name').value = s ? s.name : '';
  $('#f-name').disabled = !!s;
  $('#f-host').value = known ? s.host : '';
  $('#f-port').value = known ? s.port : 22;
  $('#f-user').value = known ? s.user : '';
  $('#f-key').value = known ? s.keyFile : '';
  $('#f-secret').value = '';
  $('#f-roots').value = s ? s.roots.join('\n') : '';
  $('#f-depth').value = s ? s.depth : 4;
  $('#f-conns').value = s && s.maxConnections ? s.maxConnections : '';
  renderConnsHint();
  // Its own connection keys (SETTINGS.md 3.3); blank is Settings → Connection's value.
  $('#f-bind').value = s && s.bind ? s.bind : '';
  $('#f-connect-timeout').value = s && s.connectTimeout !== null && s.connectTimeout !== undefined ? String(s.connectTimeout) : '';
  $('#f-io-timeout').value = s && s.ioTimeout !== null && s.ioTimeout !== undefined ? String(s.ioTimeout) : '';
  $('#f-jump-only').checked = !!(s && s.jumpOnly);
  $('#f-bind').disabled = false;
  $('#f-jump-only').disabled = false;
  renderFormConnection();
  setAuth(known ? s.auth : 'password');
  const offer = settings.form.proxyOffer;
  const via = !!offer && offer.kind !== 'none';
  $('#f-proxy-host').value = via ? offer.host : '';
  $('#f-proxy-port').value = via ? offer.port : '';
  $('#f-proxy-user').value = via ? offer.user : '';
  $('#f-proxy-secret').value = '';
  renderJumpList(settings.form.jumpOffer);
  const start = routeStart(s);
  settings.form.routeWhy = start.why;
  renderJumpChoice();
  setProxyKind(start.kind);
  renderProxyFrom();
  clearFieldErrors();
  showSettingsBanner('');
  renderServers();
  showSettingsPage('servers');
  (s ? $('#f-host') : $('#f-name')).focus();
}

function closeForm() {
  settings.form = null;
  $('#f-secret').value = '';
  $('#f-proxy-secret').value = '';
  renderServers();
}

// The form's Cancel, Back, Esc, Settings closed, another server's form: what runs for it is stopped, and the
// host drops the keys trusted in it.
function leaveForm() {
  const { id } = settings.form;
  if (modal && modal.keys === 'form') dropModal();
  if (settings.busy) cancelServer();
  send({ type: 'serverFormClosed', form: id });
  forgetKeySaid();
  closeForm();
}

// The window went to the tray, where nobody sees that passwords are left typed: they go, and so does what the
// host knew of the form. The rest stays as typed, for a new number.
function onWindowHidden() {
  const f = settings.form;
  if (!f) return;
  if (modal && modal.keys === 'form') dropModal();
  $('#f-secret').value = '';
  $('#f-proxy-secret').value = '';
  send({ type: 'serverFormClosed', form: f.id });
  formId += 1;
  if (f.sending) settings.cancelling = true;
  Object.assign(f, { id: formId, sending: false, sent: '', again: false, failed: null });
  clearFieldErrors();
  forgetKeySaid();
  setStatus('');
}

// Whether `msg`, the host's, is about the form that is open now.
function forThisForm(msg) {
  return !!settings.form && settings.form.id === msg.form;
}

function intOf(id) {
  const v = $(id).value.trim();
  return /^\d{1,6}$/.test(v) ? Number(v) : 0;
}

// The form's Connection group: what a blank box means, from Settings → Connection.
function renderFormConnection() {
  const c = conn.values.connectTimeout ?? conn.builtin.connectTimeout;
  const io = conn.values.ioTimeout ?? conn.builtin.ioTimeout;
  const p = conn.builtin.proxyConnect;
  $('#f-connect-timeout').placeholder = String(c);
  $('#f-io-timeout').placeholder = String(io);
  $('#f-connect-hint').textContent = `seconds; blank: as in Connection (${c === 0 ? 'no limit' : `${c} s`}` +
    `${c !== 0 && c < p ? `, ${p} s through a proxy` : ''}); 0: no limit`;
  $('#f-io-hint').textContent = `seconds; blank: as in Connection (${io} s)`;
}

// A seconds box of the form: null blank, the number, or -1 for what isn't one (the backend's
// field error says so).
function secondsOf(id) {
  const v = $(id).value.trim();
  if (!v) return null;
  return /^\d{1,5}(\.\d{1,3})?$/.test(v) ? Number(v) : -1;
}

// The form as `type`, "serverSave" or "serverSaveAnyway", takes it to the host, its passwords as typed.
function formMessage(type) {
  const through = jumpOf();
  const via = settings.proxy === 'socks5' || settings.proxy === 'http';
  return {
    type,
    form: settings.form.id,
    editing: settings.form.editing,
    name: settings.form.editing ? settings.form.name : $('#f-name').value.trim(),
    host: $('#f-host').value.trim(),
    port: intOf('#f-port'),
    user: $('#f-user').value.trim(),
    auth: settings.auth,
    keyFile: $('#f-key').value.trim(),
    secret: settings.auth === 'agent' ? '' : $('#f-secret').value,
    roots: $('#f-roots').value.split(/\r?\n/).map((r) => r.trim()).filter(Boolean),
    depth: intOf('#f-depth'),
    connections: $('#f-conns').value.trim() === '' ? 0 : (intOf('#f-conns') || -1),
    // The route, always given; a field left blank is the backend's to name.
    proxyKind: settings.proxy,
    proxyHost: via ? proxyHostOf() : '',
    proxyPort: !via || $('#f-proxy-port').value.trim() === '' ? 0 : (intOf('#f-proxy-port') || -1),
    proxyUser: via ? $('#f-proxy-user').value.trim() : '',
    // Blank keeps the saved one while the proxy and its user stay the same.
    proxySecret: via && !$('#f-proxy-secret').disabled ? $('#f-proxy-secret').value : '',
    // With proxyKind "jump": the saved server to go through (JUMPHOSTS.md 3.11).
    jump: through,
    // Used only as a jump host (decision 5): never one that goes through another itself.
    jumpOnly: settings.proxy !== 'jump' && $('#f-jump-only').checked,
    // The Connection group: blank (null) removes the server's own line.
    bind: $('#f-bind').value.trim(),
    connectTimeout: secondsOf('#f-connect-timeout'),
    ioTimeout: secondsOf('#f-io-timeout'),
  };
}

// What a login goes by, as the form holds it: Save anyway and Try again are for the very login that failed
// (the host checks it too, server_form::Open).
function loginNow() {
  const m = formMessage('');
  return JSON.stringify([m.host, m.port, m.user, m.auth, m.auth === 'key' ? m.keyFile : '', m.secret, m.proxyKind, m.proxyHost, m.proxyPort,
    m.proxyUser, m.proxySecret, m.jump, m.bind]);
}

// The failure of the login the form still holds, or null.
function failedNow() {
  const f = settings.form;
  return f && f.failed && f.failed.login === loginNow() ? f.failed.msg : null;
}

function onFilePicked(msg) {
  $('#f-key').value = msg.path;
  setSecretPlaceholder();
  renderFormActions();
}

// Beside Save: Save anyway while the login that failed is what the form holds, and Try again for one the server
// refused, which only a click makes again (ADD-SERVER.md 5.5).
function renderFormActions() {
  const failed = failedNow();
  const off = settings.busy || (!!settings.form && settings.form.sending);
  const save = $('#form-save');
  save.textContent = failed && failed.refused ? 'Try again' : 'Save';
  save.disabled = off;
  const anyway = $('#form-anyway');
  anyway.hidden = !failed || !failed.saveAnyway;
  anyway.disabled = off;
  // Servers don't say which of the two is wrong, so the user is marked with a refused password.
  const said = (field) => $(`#error-${field}`).textContent !== '';
  if (failed && failed.userToo && said('secret')) $('#f-user').setAttribute('aria-invalid', 'true');
  else if (!said('user')) $('#f-user').removeAttribute('aria-invalid');
}

// Save. `click`: by its button, which with Try again on it logs in once more with what was just refused; by
// Enter the same refusal shows again and nothing is sent, as each login refused may count at the server.
function submitForm(click = false) {
  const f = settings.form;
  if (!f || settings.busy || f.sending) return;
  const failed = failedNow();
  const refused = !!failed && !!failed.refused;
  if (refused && !click) return showFormError(failed);
  clearFieldErrors();
  showSettingsBanner('');
  forgetKeySaid();
  if (!settings.proxy) {
    showFormError({ field: 'connect', what: 'choose how grab connects to it: Directly, SOCKS5 proxy, HTTP proxy or Another server' });
    return;
  }
  if (settings.proxy === 'jump' && !jumpOf()) {
    showFormError({ field: 'jump', what: 'choose the server to go through' });
    return;
  }
  sendForm('serverSave', refused);
}

// The passwords stay typed until the server is saved or the form is left: a login that fails is tried again
// with them.
function sendForm(type, again) {
  const f = settings.form;
  Object.assign(f, { sending: true, sent: loginNow(), again });
  setStatus(''); // "serverReaching" says when the server is asked
  send({ ...formMessage(type), again });
}

// Saves the server although its login failed.
function saveAnyway() {
  const f = settings.form;
  const failed = failedNow();
  if (!failed || !failed.saveAnyway || settings.busy || f.sending) return;
  clearFieldErrors();
  showSettingsBanner('');
  forgetKeySaid();
  sendForm('serverSaveAnyway', false);
}

// The host key asked about is trusted: it stays with the host for this form, whose Save goes again and logs in.
function trustInForm() {
  send({ type: 'serverConfirm', trust: true });
  sendForm('serverSave', settings.form.again);
}

// The form's Save ended without an answer of its own (Cancel, a No): as typed, and a login that failed before
// is still said.
function formStopped() {
  const f = settings.form;
  if (!f || !f.sending) return;
  f.sending = false;
  const failed = failedNow();
  if (failed) showFormError(failed, false);
  renderFormActions();
}

const FORM_INPUTS = { name: '#f-name', host: '#f-host', port: '#f-port', user: '#f-user', auth: '#f-auth button[aria-checked="true"]',
  keyFile: '#f-key', secret: '#f-secret', depth: '#f-depth', connections: '#f-conns', connect: '#f-proxy button',
  proxy: '#f-proxy-host', proxyPort: '#f-proxy-port', proxyUser: '#f-proxy-user', proxySecret: '#f-proxy-secret', jump: '#f-jump',
  bind: '#f-bind', connectTimeout: '#f-connect-timeout', ioTimeout: '#f-io-timeout' };

// What is wrong in the open form, under the field at fault, which takes the focus in the middle of the view; one of
// no field, or of one that isn't shown now, beside Save. With another category in front the banner says it too.
function showFormError({ field = '', what = '', hint = '', detail = '', warning = '' }, focus = true) {
  const form = $('#server-form');
  let slot = field ? form.querySelector(`.field-error[data-for="${CSS.escape(field)}"]`) : null;
  const folded = slot && slot.closest('[hidden]');
  if (folded && folded !== form && form.contains(folded)) slot = null;
  const input = slot && FORM_INPUTS[field] ? form.querySelector(FORM_INPUTS[field]) : null;
  if (!slot) slot = form.querySelector('.field-error[data-for="form"]');
  clearFieldErrors();
  showProblem(slot, what, hint, detail, warning);
  if (input) markField(input, slot, true);
  renderFormActions();
  if (settings.page !== 'servers') showSettingsBanner(what, hint, detail);
  if (!focus || modal) return;
  const at = input || slot;
  at.focus({ preventScroll: true });
  // The form's own area alone: scrollIntoView would move the whole page with it.
  const area = form.closest('.settings-page');
  const [a, v] = [at.getBoundingClientRect(), area.getBoundingClientRect()];
  area.scrollTop += (a.top + a.bottom - v.top - v.bottom) / 2;
}

// The login before a save failed: nothing was saved (ADD-SERVER.md 5.5, 5.7).
function onServerLoginFailed(msg) {
  if (!forThisForm(msg)) return;
  const f = settings.form;
  f.sending = false;
  f.failed = { login: f.sent, msg };
  setStatus('');
  showFormError(msg);
}

// ---- modal -------------------------------------------------------------------------------

let modal = null; // { onOk, onCancel, stay }
let modalReturn = null; // where the focus goes back to (the Downloads table after Delete's question)

// `stay`: OK runs onOk and the dialog stays until it's closed (dropModal: Rename's answer came).
// `cancel` null: no Cancel button (Properties' only button is OK, "Close"). `alarm`: a warning, its title red.
function showModal({ title, html, ok, cancel = 'Cancel', danger = false, onOk, onCancel, extra = [], wide = false, stay = false,
  alarm = false }) {
  if (!$('#modal').contains(document.activeElement)) modalReturn = document.activeElement;
  modal = { onOk, onCancel, stay };
  $('#modal-title').textContent = bidiVisible(title);
  $('#modal-body').innerHTML = html;
  $('#modal .modal').classList.toggle('wide', wide); // a table of files (the upload question's)
  $('#modal .modal').classList.toggle('alarm', alarm);
  $('#modal-cancel').textContent = cancel || '';
  $('#modal-cancel').hidden = !cancel;
  const okBtn = $('#modal-ok');
  okBtn.textContent = ok;
  okBtn.disabled = false; // the upload dialog's waits for its checks (onUploadCheck)
  okBtn.removeAttribute('title'); // a greyed Replace's reason (moveExistingDialog)
  okBtn.classList.toggle('danger', danger);
  // More choices, between Cancel and OK: each closes the dialog and acts.
  document.querySelectorAll('#modal .modal-extra').forEach((b) => b.remove());
  for (const x of extra) {
    const b = document.createElement('button');
    b.type = 'button';
    b.className = 'modal-extra';
    b.textContent = x.label;
    b.addEventListener('click', () => {
      if (!modal) return;
      modal = null;
      $('#modal').hidden = true;
      returnFromModal();
      x.act();
    });
    okBtn.before(b);
  }
  $('#modal').hidden = false;
  (cancel ? $('#modal-cancel') : okBtn).focus(); // the safe choice is the default
}

function closeModal(accepted) {
  if (!modal) return;
  const m = modal;
  modal = null;
  $('#modal').hidden = true;
  returnFromModal();
  if (accepted) m.onOk && m.onOk(); else m.onCancel && m.onCancel();
}

// Closes the dialog without calling its choices (one that acted already: Rename's answer came).
function dropModal() {
  if (!modal) return;
  modal = null;
  $('#modal').hidden = true;
  returnFromModal();
}

// The focus back where it was before the dialog, as a menu does; first, so what the dialog's
// choice does (another dialog, a field to fill) can take it.
function returnFromModal() {
  const el = modalReturn;
  modalReturn = null;
  if (el && el !== document.body && el.isConnected) el.focus({ preventScroll: true });
}

// The server's key is one trusted already (ADD-SERVER.md 5.4): no question. Add and Edit go on by
// themselves, so theirs is said beside Save and then on the server's card.
function onKnownKeys(msg) {
  if (msg.form && !forThisForm(msg)) return;
  settings.keySaid = { name: msg.name, text: msg.said, detail: msg.detail || '' };
  if (msg.form) {
    $('#form-key').textContent = bidiVisible(`✓ ${msg.said}`);
  } else {
    setStatus('');
    $('#key-said').textContent = bidiVisible(msg.said);
    renderServers();
  }
}

// What a Save does, beside it.
const SAVE_ADDS = 'Saving checks the host key, then logs in once. Nothing is saved until that works.';
const SAVE_EDITS = 'If you change how grab logs in, saving logs in once first. Nothing is saved until that works.';

function forgetKeySaid() {
  settings.keySaid = null;
  $('#key-said').textContent = '';
  $('#form-key').textContent = settings.form && settings.form.editing ? SAVE_EDITS : SAVE_ADDS;
}

// A server's key was met changed, or it is over (trusted, or the trusted one is back): "keyChanged", for
// whatever connected there. Every server at that address has it, and those going through one of them.
function onKeyChanged(msg) {
  const there = settings.servers.filter((s) => s.host === msg.host && s.port === msg.port);
  for (const s of there) {
    s.keyChanged = !!msg.changed;
    if (!msg.changed) continue;
    if (settings.keySaid && settings.keySaid.name === s.name) forgetKeySaid();
    if (settings.tests[s.name] && settings.tests[s.name].ok) delete settings.tests[s.name];
  }
  dropKeyTests();
  if (there.length && !settings.form) renderServers();
}

// A Test that failed on a changed key says so on the card only while that key is in the way.
function dropKeyTests() {
  for (const s of settings.servers) {
    const via = s.jump ? serverNamed(s.jump) : null;
    const t = settings.tests[s.name];
    if (t && t.keyFailed && !s.keyChanged && !(via && via.keyChanged)) delete settings.tests[s.name];
  }
}

// The fingerprints as one text, for a message to the server's owner; the dialog stays.
function copyPrints(lines) {
  const b = $('#modal-body .copy-prints');
  b.addEventListener('click', () => {
    copyText(lines);
    b.textContent = 'Copied';
  });
}
const COPY_PRINTS = '<button type="button" class="copy-prints">Copy fingerprints</button>';

// The answers to a question about a server's keys, asked by the open form (Add, Edit) or a card.
function keyAnswers(msg) {
  return {
    onOk: msg.form ? trustInForm : () => { setStatus('Saving…'); send({ type: 'serverConfirm', trust: true }); },
    onCancel: () => { send({ type: 'serverConfirm', trust: false }); formStopped(); setStatus(''); },
  };
}

// Another key than the one trusted for that address (ADD-SERVER.md 5.4): Cancel has the focus, so neither
// Enter nor Esc trusts it. Add and Edit log in with it first, and it replaces the old one with the save (5.5);
// Trust… and Host key… replace it at once.
function changedKeyDialog(msg) {
  const at = hostPort(msg.host, msg.port);
  const servers = msg.servers || [];
  const whose = servers.includes(msg.name) ? [msg.name] : servers;
  const names = (list) => list.map((n) => `<b>${escName(n)}</b>`).join(', ');
  const cell = (r) => r.hash
    ? `<code>${esc(r.hash)}</code>${r.same && !r.trusted ? ' (the same)' : ''}`
    : `<span class="muted">${r.trusted ? 'no key of this type' : 'not shown'}</span>`;
  const rows = (msg.rows || []).map((r, i, all) => {
    const first = i === 0 || all[i - 1].type !== r.type;
    const cls = [first ? 'first' : '', r.same ? 'again' : ''].filter(Boolean).join(' ');
    return `<tr class="${cls}"><td>${r.trusted ? 'Trusted' : 'Now'}</td><td>${esc(r.type)}</td><td>${cell(r)}</td></tr>`;
  });
  showModal({
    title: 'The host key has changed',
    html: `<p><b>${esc(at)}</b> presents a different host key than the one grab trusted ${whose.length ? `for ${names(whose)}` : 'there'}.</p>` +
      `<table class="fingerprints changed">${rows.join('')}</table>${COPY_PRINTS}` +
      '<p>Either the server\'s keys were replaced (a reinstall, a move), or something else is answering at this address and ' +
      'could read what grab sends. Ask the server\'s owner before you trust it.</p>' +
      (msg.note ? `<p class="proxy-note">${esc(msg.note)}</p>` : '') +
      `<p>${msg.form ? 'grab logs in with the new key first. When this server is saved, it replaces' : 'Trusting replaces'} the old key ${
        servers.length ? `for every server at this address: ${names(servers)}` : 'of this address'}.</p>`,
    ok: msg.form ? 'Trust the new key and log in' : 'Trust the new key',
    danger: true,
    alarm: true,
    ...keyAnswers(msg),
  });
  modal.keys = msg.form ? 'form' : 'card';
  copyPrints([at, ...(msg.rows || []).filter((r) => r.hash).map((r) => `${r.trusted ? 'trusted' : 'now'}: ${r.type} ${r.hash}`)]);
}

function onHostKeys(msg) {
  if (msg.known) return onKnownKeys(msg);
  if (settings.cancelling) { // Cancel and the keys crossed on the way: the answer is no
    send({ type: 'serverConfirm', trust: false });
    onServerCancelled({});
    return;
  }
  if (msg.form && !forThisForm(msg)) { // its form was left meanwhile: no
    send({ type: 'serverConfirm', trust: false });
    return;
  }
  setStatus('');
  if (modal && !modal.keys) { // another question was opened meanwhile: this one isn't asked over it
    send({ type: 'serverConfirm', trust: false });
    formStopped();
    const s = serverNamed(msg.name);
    const again = msg.kind === 'trust' ? `${s && s.pinned ? 'Host key…' : 'Trust…'} on ${msg.name}'s card` : 'Save';
    return showSettingsBanner(`The host key of ${hostPort(msg.host, msg.port)} was read while another question was open: ` +
      `nothing was changed. Choose ${again} again.`);
  }
  if (msg.case === 'changed') return changedKeyDialog(msg);
  const rows = msg.fingerprints.length
    ? msg.fingerprints.map((f) => `<tr><td>${esc(f.type)}</td><td><code>${esc(f.hash)}</code></td></tr>`).join('')
    : msg.lines.map((l) => `<tr><td>key</td><td><code>${esc(l)}</code></td></tr>`).join('');
  showModal({
    title: msg.kind === 'trust' ? `Trust ${msg.name}?` : 'Trust this server?',
    html: `<p><b>${esc(hostPort(msg.host, msg.port))}</b> presents these host keys:</p>` +
      `<table class="fingerprints">${rows}</table>${COPY_PRINTS}` +
      '<p class="muted">Compare them with the fingerprints your provider shows, or run ' +
      '<code>ssh-keygen -lf /etc/ssh/ssh_host_ed25519_key.pub</code> on the server. ' +
      'If they differ, choose Cancel: something else may be answering at this address.</p>' +
      // Read through a proxy, one of them new: the proxy could have shown its own.
      (msg.note ? `<p class="proxy-note">${esc(msg.note)}</p>` : '') +
      `<p class="muted">${msg.form ? 'grab logs in next, and keeps the key when this server is saved. From then on, searches'
        : 'Once trusted, searches'} and downloads refuse a server that presents another key.</p>`,
    ok: msg.form ? 'Trust and log in' : 'Trust',
    ...keyAnswers(msg),
  });
  modal.keys = msg.form ? 'form' : 'card';
  copyPrints([hostPort(msg.host, msg.port),
    ...(msg.fingerprints.length ? msg.fingerprints.map((f) => `${f.type} ${f.hash}`) : msg.lines)]);
}

// What the host couldn't do: with `form`, a Save of that form, said in it.
function onServerError(msg) {
  if (msg.form) {
    if (!forThisForm(msg)) return;
    settings.form.sending = false;
    if (msg.failureOver) settings.form.failed = null; // the host keeps none: its login worked since, or was for other details
    setStatus('');
    return showFormError({ field: msg.field, what: msg.message, hint: msg.hint, detail: msg.detail });
  }
  setStatus('');
  if (settings.open) {
    showSettingsBanner(msg.message, msg.hint, msg.detail);
  } else {
    showBanner(msg.message, msg.hint, msg.detail);
  }
}

// Forget's answer: "Forgot what grab learned about Box's connections: up to 14 again" in the head
// for a moment, as a change's "Saved" is; why not, for longer.
function onLimitForgotten(msg) {
  clearTimeout(settings.savedTimer);
  settings.saved = { ok: !!msg.ok, text: msg.text || '' };
  renderStatus();
  settings.savedTimer = setTimeout(() => {
    settings.saved = null;
    renderStatus();
  }, msg.ok ? SAVED_MS * 2 : NOT_SAVED_MS);
}

// `testing`: its Test runs next (Trust…); a form's save logged in first and says so by itself ("serverTested").
function onServerSaved(msg) {
  if (forThisForm(msg)) closeForm();
  if (msg.testing) settings.tests[msg.name] = { pending: true };
  setStatus('');
  renderServers();
}

function onSettingsAction(act, name) {
  forgetKeySaid();
  if (act === 'add') return openForm(null);
  if (act === 'edit') return openForm(name);
  if (act === 'test') {
    settings.tests[name] = { pending: true };
    renderServers();
    return send({ type: 'serverTest', name });
  }
  if (act === 'trust') return send({ type: 'serverTrust', name });
  if (act === 'host-key') {
    showSettingsBanner(''); // why the last reading failed: what this one finds is said on the card
    return send({ type: 'serverHostKey', name });
  }
  if (act === 'default') return send({ type: 'serverDefault', name });
  // What grab learned of its connections (LIMITS.md 3.2): answered "limitForgotten", then the list.
  if (act === 'forget-limit') return send({ type: 'serverForgetLimit', name });
  if (act === 'remove') {
    // Its pins in Quick access and its save-to rules go too (PINS.md 3.4, SAVETO.md 3.4). Servers
    // that go through it are said first (JUMPHOSTS.md 3.11): they won't connect until another way is
    // chosen for them.
    const pinned = pinsOf(name).length > 0;
    const ruled = saveToRules(name).length > 0;
    const s = settings.servers.find((x) => x.name === name);
    const warning = s && s.removeWarning ? `<p class="remove-warning">${esc(s.removeWarning)}</p>` : '';
    showModal({
      title: `Remove ${name}?`,
      html: `${warning}<p>grab forgets this server: its section in grab.conf, its saved password, its file list` +
        `${pinned ? ', its pinned folders' : ''}${ruled ? ', its save-to rules' : ''} and ` +
        'what grab learned about it are deleted, and its host keys too unless another server uses that address. ' +
        'Files you already downloaded stay where they are, and rclone.conf isn\'t changed.</p>',
      ok: 'Remove',
      danger: true,
      onOk: () => { delete settings.tests[name]; send({ type: 'serverRemove', name }); },
    });
  }
}

if (webview) {
  webview.addEventListener('message', (ev) => {
    const msg = ev.data;
    switch (msg.type) {
      case 'init': onInit(msg); break;
      case 'searchResult': onSearchResult(msg); break;
      case 'searchError': onSearchError(msg); break;
      case 'browseResult': onBrowseResult(msg); break;
      case 'listFailed': onListFailed(msg); break;
      case 'spaceShort': onSpaceShort(msg); break;
      case 'existing': onExisting(msg); break;
      case 'uploadCheck': onUploadCheck(msg); break;
      case 'uploadExisting': setUploadExisting(msg.choice, false); onSettingAnswer('uploadExisting', msg); break;
      case 'filesAccount': onFilesAccount(msg); break;
      case 'filesDone': onFilesDone(msg); break;
      case 'filesProgress': onFilesProgress(msg); break;
      case 'pins': onPins(msg); break;
      case 'saveTo': onSaveTo(msg); break;
      case 'theme': setTheme(msg.mode, false); onSettingAnswer('theme', msg); break;
      case 'verify': case 'updateCheck': onSwitchAnswer(msg); break;
      case 'setting': onSetting(msg); break;
      case 'locale': takeInterface({ locale: msg.locale }); break;
      case 'parallel': onParallelAnswer(msg); break;
      case 'schedule': onScheduleSaved(msg); break;
      case 'activity': onActivity(msg); break;
      case 'suggestions': onSuggestions(msg); break;
      case 'folderPicked': onFolderPicked(msg); break;
      case 'queue':
        onQueue(msg);
        if (state.update.state === 'installed') renderUpdate();
        break;
      case 'queueDelta':
        onQueueDelta(msg);
        if (state.update.state === 'installed') renderUpdate();
        break;
      case 'files': onFiles(msg); break;
      case 'fileDelta': onFileDelta(msg); break;
      case 'speed': onSpeed(msg); break;
      case 'openAsk': onOpenAsk(msg); break;
      case 'downloadsNote': dlNote(msg.text); break;
      case 'update': onUpdate(msg); break;
      case 'updateChecked': onUpdateChecked(msg); break;
      case 'limit': onLimit(msg); break;
      case 'whenDone': onWhenDone(msg); break;
      case 'afterSet': onAfterSet(msg); break;
      case 'error':
        if (state.flash) state.flash.until = 0; // "Starting …" is over
        showBanner(msg.message);
        break;
      case 'played': flash(`Playing ${msg.name} in ${msg.program}`); break;
      case 'servers':
        settings.servers = msg.items;
        dropKeyTests(); // trusted by another grab meanwhile
        takeConnection(msg.connection);
        if (settings.form) renderConnsHint(); // a Forget from the form's hint
        renderServers();
        break;
      case 'limitForgotten': onLimitForgotten(msg); break;
      case 'settingsBusy': onSettingsBusy(msg); break;
      case 'serverReaching': onServerReaching(msg); break;
      case 'serverCancelled': onServerCancelled(msg); break;
      case 'hostKeys': onHostKeys(msg); break;
      case 'keyChanged': onKeyChanged(msg); break;
      case 'serverSaved': onServerSaved(msg); break;
      case 'serverLoginFailed': onServerLoginFailed(msg); break;
      case 'windowHidden': onWindowHidden(); break;
      case 'serverTested': settings.tests[msg.name] = msg; renderServers(); break;
      case 'serverError': onServerError(msg); break;
      case 'filePicked': onFilePicked(msg); break;
      case 'fileSaved': onFileSaved(msg); break;
      case 'logStatus': onLogStatus(msg); break;
      case 'logsCleared': onLogsCleared(msg); break;
      case 'updateStatus': takeUpdates(msg.status); break;
      case 'licence': onLicence(msg); break;
      case 'versionInfoCopied': onVersionInfoCopied(msg); break;
      case 'importBanner': showImportBanner(msg.text); break;
      case 'pageRestored': onPageRestored(msg); break;
    }
  });
}

// ---- drops from Explorer: uploads (UPLOADS.md 5.10, chunk 4) --------------------------------
// Files and folders dragged in from Explorer onto Browse go into the folder row under the pointer,
// else into the folder Browse shows: the same check and dialog as Upload files here…. Every drag
// over the window is kept from navigating it (dragover and drop are taken everywhere, but text
// over a text field, which goes in as before); a drag of text alone shows nothing, a link is refused, and Browse's refusals (search results, All servers,
// the list of a server's search roots, a folder still opening) and the places outside Browse say
// why, or where to drop. The overlay goes with the drag: a drop anywhere, the drag leaving the
// window or cancelled (Escape: WebView2 then says dragleave at 0,0), or no dragover for
// dropIdleMs (dragover comes every 50 ms while a drag is over the page, moving or not).

let dropIdleMs = 1000; // the page tests shorten it
// UPLOADS.md decision 7, as the host says it too (upload_check.hpp drop_extract_first).
const EXTRACT_FIRST = 'Extract files from a .zip first: a file inside a .zip (or a mail’s attachment) isn’t on this PC ' +
  'as a file until it is extracted or saved. Then drop it from there.';
// As the host says it too (upload_check.hpp drop_link).
const DROP_FILES = 'Drop files or folders from Explorer: grab uploads files, not links.';
// `shown`: the overlay is up; `place`: where a drop would go ({ server, dir, row } or { refusal,
// area }); `idle`: the timer that takes it down when dragovers stop.
const drops = { shown: false, place: null, idle: 0 };

// Posts `msg` with File objects beside it, which the host gets as ICoreWebView2File with their
// paths (a dropped folder too). False when this WebView2 can't. Replaceable: the page tests stub it.
function postWithObjects(msg, objects) {
  if (!webview || !webview.postMessageWithAdditionalObjects) return false;
  webview.postMessageWithAdditionalObjects(msg, objects);
  return true;
}

// What a drag carries, by its types (its names can't be read before the drop): 'files', 'link' or
// '' (text alone, or nothing). A link dragged from a page in Edge or Chrome comes as text with a
// text/uri-list and no file (the .url shortcut they offer is marked for Chromium to ignore). A
// drag with files and a URL is 'files' until the drop (linkDrop): an Internet shortcut (.url)
// dragged from Explorer carries its URL too.
function dragKind(dt) {
  const types = dt ? [...dt.types] : [];
  if (types.includes('Files')) return 'files';
  return types.includes('text/uri-list') ? 'link' : '';
}

// Whether a drop of `files` (each a File, or null for one WebView2 couldn't get) with a URL beside
// them is a link from a browser, not files from Explorer: Explorer's drags carry a URL only for an
// Internet shortcut (.url), the URL WebView2 reads from it, while a page's address dragged from
// Edge's address bar (or a link from a browser that doesn't mark its shortcut) comes with the
// shortcut WebView2 saved for the drop, named .download. One still named .url in WebView2's temp
// folder is told by grab (upload_check.hpp drop_refusal, the message's `url`).
function linkDrop(dt, files) {
  return [...dt.types].includes('text/uri-list') && !files.some((f) => f && /\.url$/i.test(f.name));
}

// Where a drop at `target` (the element under the pointer) goes: { server, dir, row } (row: the
// folder row's index, else -1), or { refusal, area } with the reason and the part of the window
// it is about ('browse', 'downloads', 'status' or 'window').
function dropPlace(target) {
  const t = target instanceof Element ? target : null;
  if (!$('#modal').hidden) return { refusal: 'Finish the open dialog first, then drop again.', area: 'window' };
  if (viewer.open) return { refusal: 'Close the preview first, then drop on a folder in Browse.', area: 'window' };
  if (settings.open) return { refusal: 'Close Settings first, then drop on a folder in Browse.', area: 'window' };
  // Outside Browse (the Downloads table, the status bar): where to drop instead.
  const outside = t && t.closest('#downloads, .bar.status');
  if (outside) {
    return { refusal: 'Drop on Browse, above, to upload: into the folder it shows, or onto a folder in it.',
      area: outside.id === 'downloads' ? 'downloads' : 'status' };
  }
  const b = state.browse;
  const el = t && t.closest('#rows .row');
  const i = el ? Number(el.dataset.i) : -1;
  const h = i >= 0 ? state.hits[i] : null;
  // A folder row (not a server at All servers' top): that folder, as its menu's Upload entries.
  if (h && h.dir && !h.server && !b.loading) {
    if (b.under) return { refusal: 'Uploads go into a folder you have open, not into search results: open this folder first.', area: 'browse' };
    return { server: b.server || h.remote, dir: h.path, row: i };
  }
  const why = uploadRefusal();
  if (why) return { refusal: why, area: 'browse' };
  return { server: b.server, dir: b.path, row: -1 };
}

// The overlay over the part of the window the drag is over, saying where a drop goes or why not;
// the folder row a drop goes into is highlighted.
function showDropPlace(place) {
  drops.shown = true;
  // A PDF preview is a frame whose drag events never reach this page: while a drag is on, the
  // frame lets them through (html.dropping), so the preview's refusal shows over it too. A drag
  // that enters the window straight onto the frame isn't seen until it crosses the bar or margin.
  document.documentElement.classList.add('dropping');
  drops.place = place;
  const o = $('#drop-overlay');
  const area = place.refusal ? place.area : 'browse';
  const el = { browse: '#results', downloads: '#downloads', status: '.bar.status' }[area];
  const r = el ? $(el).getBoundingClientRect() : { left: 0, top: 0, width: innerWidth, height: innerHeight };
  Object.assign(o.style, { left: `${r.left}px`, top: `${r.top}px`, width: `${r.width}px`, height: `${r.height}px` });
  o.classList.toggle('refused', !!place.refusal);
  const text = place.refusal || `Drop to upload to ${place.server}:${place.dir || '~'}`;
  const label = o.querySelector('.drop-label');
  if (label.textContent !== text) label.textContent = bidiVisible(text);
  o.hidden = false;
  markDropRow(place.refusal ? -1 : place.row);
}

function markDropRow(i) {
  for (const el of document.querySelectorAll('#rows .row.drop-target')) {
    if (Number(el.dataset.i) !== i) el.classList.remove('drop-target');
  }
  if (i < 0) return;
  const el = document.querySelector(`#rows .row[data-i="${i}"]`);
  if (el) el.classList.add('drop-target');
}

// The drag is over (dropped, gone, cancelled or quiet): the overlay goes. A refusal still shown
// stays a moment in the footer (`say`), so a drop let go where none is taken says why.
function endDropOverlay(say = false) {
  clearTimeout(drops.idle);
  drops.idle = 0;
  const refusal = drops.place && drops.place.refusal;
  drops.shown = false;
  drops.place = null;
  document.documentElement.classList.remove('dropping');
  $('#drop-overlay').hidden = true;
  markDropRow(-1);
  try { sessionStorage.removeItem('grab.drag'); } catch (e) { /* no storage */ }
  if (say && refusal) flash(refusal);
}

// A text field a drag of text may go into (or move within): the search box, the path bar, a form's
// field. Not a checkbox or switch (selectionStart is null there), so a link dropped on one is still
// taken and can't open a window.
function textField(target) {
  const el = target instanceof Element ? target.closest('input, textarea, [contenteditable]') : null;
  return !!el && (el.isContentEditable || (!el.readOnly && !el.disabled && el.selectionStart !== null));
}

function onDragOver(ev) {
  const dt = ev.dataTransfer;
  const kind = dragKind(dt);
  // Text, or a link (Chromium gives any text that reads as a URL a text/uri-list too: a path like
  // Main:/srv/tv or C:\Users\...): a text field takes it as it always did.
  if (kind !== 'files' && textField(ev.target)) {
    if (drops.shown) endDropOverlay();
    return;
  }
  if (!kind) { // text: nothing to say, nothing to drop
    if (drops.shown) endDropOverlay();
    ev.preventDefault();
    if (dt) dt.dropEffect = 'none';
    return;
  }
  ev.preventDefault(); // never the browser's own handling: it would open what was dropped
  if (!drops.shown) {
    // A file drag is over the page: if the page is lost now (WebView2 ends it for a file it
    // can't hand over), the page opened again says why (onPageRestored).
    try { sessionStorage.setItem('grab.drag', String(Date.now())); } catch (e) { /* no storage */ }
  }
  const place = kind === 'link' ? { refusal: DROP_FILES, area: 'window' } : dropPlace(ev.target);
  if (dt) dt.dropEffect = place.refusal ? 'none' : 'copy';
  showDropPlace(place);
  clearTimeout(drops.idle);
  drops.idle = setTimeout(() => endDropOverlay(), dropIdleMs);
}

function onDragLeave(ev) {
  // Leaving an element for another inside the page says dragleave too; out of the window (or a
  // cancelled drag, or one let go where no drop is taken) WebView2 says it at 0,0.
  const out = (ev.clientX === 0 && ev.clientY === 0) || ev.clientX < 0 || ev.clientY < 0 ||
    ev.clientX >= innerWidth || ev.clientY >= innerHeight;
  if (out && drops.shown) endDropOverlay(true);
}

function onDrop(ev) {
  const dt = ev.dataTransfer;
  const kind = dragKind(dt);
  if (kind !== 'files' && textField(ev.target)) { // text or a link into a text field: the field's own handling
    endDropOverlay();
    return;
  }
  ev.preventDefault();
  const place = kind === 'link' ? { refusal: DROP_FILES } : dropPlace(ev.target);
  endDropOverlay();
  if (!kind) return;
  // All of it read now: the drop's data is gone once the event returns.
  const items = [...dt.items].filter((i) => i.kind === 'file');
  const files = items.map((i) => i.getAsFile());
  // A link is refused wherever it is let go (not sent to Browse first).
  if (kind === 'files' && (!items.length || linkDrop(dt, files))) {
    flash(DROP_FILES);
    return;
  }
  if (place.refusal) {
    flash(place.refusal);
    return;
  }
  const entries = items.map((i) => (i.webkitGetAsEntry ? i.webkitGetAsEntry() : null));
  // A file WebView2 couldn't get (from inside a .zip whose contents didn't come): a File with no
  // entry behind it. Never posted: WebView2 ends the page for such a File.
  if (files.some((f) => !f) || entries.some((e) => !e)) {
    flash(EXTRACT_FIRST, 12000);
    return;
  }
  const token = ++upload.token;
  upload.pending = { token, server: place.server, dir: place.dir };
  // Until grab answers (onUploadCheck): if WebView2 ends the page over these files after all, the
  // page opened again says why.
  try { sessionStorage.setItem('grab.drag', String(Date.now())); } catch (e) { /* no storage */ }
  let posted = false;
  try {
    // `url`: a URL came with the files (Explorer's .url shortcuts, or a browser's), for the host's
    // refusal of WebView2's own copies.
    const url = [...dt.types].includes('text/uri-list');
    posted = postWithObjects({ type: 'uploadDrop', token, server: place.server, dir: place.dir, url }, files);
  } catch (e) { /* refused by WebView2: said below */ }
  if (!posted) {
    upload.pending = null;
    try { sessionStorage.removeItem('grab.drag'); } catch (e) { /* no storage */ }
    flash('This window can’t take dropped files: use Upload files here… instead.');
  }
}

document.addEventListener('dragenter', onDragOver, true);
document.addEventListener('dragover', onDragOver, true);
document.addEventListener('dragleave', onDragLeave, true);
document.addEventListener('drop', onDrop, true);
// The page gets no keys during a drag from another program (Escape comes as dragleave), but a
// stray overlay goes with Escape too.
document.addEventListener('keydown', (ev) => { if (ev.key === 'Escape' && drops.shown) endDropOverlay(); }, true);

// What the page before this one held, when the window opened it again (onPageRestored): Browse's
// folders (remember) and a file drag over it. sessionStorage outlives the page in the window, never
// grab itself, so a new start finds nothing. Read before anything here writes it: Browse opens
// those folders again at init.
const pageWas = (() => {
  try {
    return { paths: JSON.parse(sessionStorage.getItem('grab.paths') || 'null'), drag: Number(sessionStorage.getItem('grab.drag') || 0) };
  } catch (e) {
    return { paths: null, drag: 0 };
  }
})();
if (pageWas.paths && typeof pageWas.paths === 'object' && !Array.isArray(pageWas.paths)) state.browsePaths = { ...pageWas.paths };

// grab's page was opened again by the window (its renderer ended, or an error page came in its
// place: webview.cpp restore_page). The queue, the settings and everything else the backend holds
// came back with init, and Browse with the folders it had open (pageWas); a search, the selection
// and an open dialog are gone, as the banner says.
function onPageRestored(msg) {
  const how = msg.reason === 'error page' ? 'was replaced by an error page' : 'was ended by WebView2';
  let text = `grab’s window ${how} and was opened again: downloads and uploads went on; a search, the selection and an open dialog are gone.`;
  if (pageWas.drag && Date.now() - pageWas.drag < 60000) text += ` It happened during a drop. ${EXTRACT_FIRST}`;
  pageWas.drag = 0;
  try { sessionStorage.removeItem('grab.drag'); } catch (e) { /* no storage */ }
  showBanner(text);
}

// ---- events ------------------------------------------------------------------------------

$('#search-form').addEventListener('submit', (ev) => {
  ev.preventDefault();
  if (!$('#recent').hidden && state.recentSel >= 0) {
    runRecent(state.recent[state.recentSel]);
    return;
  }
  showRecent(false);
  openFilters(false);
  startSearch();
});

// Filters: the button opens the panel; chips, sizes and presets apply at once.
$('#filters-btn').addEventListener('click', () => openFilters($('#filters').hidden));
$('#filters').addEventListener('click', (ev) => {
  const kind = ev.target.closest('#f-kinds .chip');
  if (kind) {
    const k = kind.dataset.kind;
    if (state.filters.kinds.has(k)) state.filters.kinds.delete(k); else state.filters.kinds.add(k);
    refilter();
    return;
  }
  const preset = ev.target.closest('#f-presets .chip');
  if (preset) {
    const f = state.filters;
    const same = preset.getAttribute('aria-pressed') === 'true';
    f.minText = same ? '' : preset.dataset.min;
    f.maxText = same ? '' : preset.dataset.max;
    f.min = f.minText ? parseSize(f.minText) : null;
    f.max = f.maxText ? parseSize(f.maxText) : null;
    $('#f-min').value = f.minText;
    $('#f-max').value = f.maxText;
    refilter();
    return;
  }
  if (ev.target.closest('#f-clear')) {
    clearFilters();
    $('#f-min').value = '';
    $('#f-max').value = '';
  }
});
$('#f-min').addEventListener('input', () => onSizeInput('min'));
$('#f-max').addEventListener('input', () => onSizeInput('max'));
// Esc in the panel closes it.
$('#filters').addEventListener('keydown', (ev) => {
  if (ev.key === 'Escape') {
    ev.preventDefault();
    ev.stopPropagation();
    openFilters(false);
    $('#filters-btn').focus();
  }
});
$('#filter-strip').addEventListener('click', (ev) => {
  if (ev.target.closest('[data-act="clear-filters"]')) clearFilters();
});
// Outside the panels closes them.
document.addEventListener('mousedown', (ev) => {
  if (!$('#filters').hidden && !ev.target.closest('#filters') && !ev.target.closest('#filters-btn')) openFilters(false);
  if (!$('#recent').hidden && !ev.target.closest('#recent') && ev.target !== $('#query')) showRecent(false);
});

// Recent searches: a click into the empty search box, or ↓ there.
$('#query').addEventListener('mousedown', () => {
  if (!$('#query').value) setTimeout(() => showRecent($('#recent').hidden), 0);
});
$('#query').addEventListener('keydown', (ev) => {
  const box = $('#recent');
  if (ev.key === 'ArrowDown' || ev.key === 'ArrowUp') {
    if (box.hidden) {
      if (ev.key === 'ArrowDown' && !$('#query').value && state.recent.length) {
        ev.preventDefault();
        state.recentSel = 0;
        showRecent(true);
      }
      return;
    }
    ev.preventDefault();
    const n = state.recent.length;
    state.recentSel = ev.key === 'ArrowDown' ? (state.recentSel + 1) % n : (state.recentSel <= 0 ? n - 1 : state.recentSel - 1);
    showRecent(true);
    box.querySelector('.opt.on')?.scrollIntoView({ block: 'nearest' });
  } else if (ev.key === 'Delete' && !box.hidden && state.recentSel >= 0) {
    ev.preventDefault();
    removeRecent(state.recentSel);
  } else if (ev.key === 'Escape' && !box.hidden) {
    ev.preventDefault();
    ev.stopPropagation();
    showRecent(false);
  }
});
$('#recent').addEventListener('mousedown', (ev) => ev.preventDefault()); // the search box keeps the focus
$('#recent').addEventListener('click', (ev) => {
  const del = ev.target.closest('[data-del]');
  if (del) {
    removeRecent(Number(del.dataset.del));
    return;
  }
  if (ev.target.closest('[data-act="clear-recent"]')) {
    state.recent = [];
    send({ type: 'setRecent', items: [] });
    showRecent(false);
    return;
  }
  const opt = ev.target.closest('.opt[data-i]');
  if (opt) runRecent(state.recent[Number(opt.dataset.i)]);
});

// The server picked (also by an address typed for another server); `enter`: Browse opens its
// folder (not when a typed address opens one instead).
function pickRemote(name, enter = true) {
  navNote();
  if (state.browse.under) stopSearch();
  state.browse.under = null;
  state.remote = name;
  $('#remote').value = name;
  state.hits = [];
  picksNew();
  state.resultNote = '';
  state.lastQuery = '';
  state.lists = [];
  renderListStatus();
  showBanner('');
  renderRemoteInfo();
  $('#query').value = '';
  state.browse.wordsFrom = null;
  if (enter) enterBrowse();
  renderRows();
  send({ type: 'prefs', remote: state.remote });
}
$('#remote').addEventListener('change', (ev) => pickRemote(ev.target.value));

$('#results').addEventListener('scroll', scheduleRows, { passive: true });
$('#results').addEventListener('blur', endTypeAhead);
window.addEventListener('resize', scheduleRows);

// ---- the mouse on Browse's list (SELECTION.md 3.3) ----------------------------------------

// A left press's row and the picks before it, so a double-click's second press can put them back.
let pressBefore = null;

// The first 8 px under the last row count as that row for the left button (decision 4): a slight
// miss below a box ticks it rather than unselecting. Only while the blank part is taller than that.
const UNDER_LAST = 8;

// The row a press below the rows counts as (the last), else -1.
function underLastRow(ev) {
  const list = $('#results');
  const n = state.hits.length;
  if (!n) return -1;
  const below = ev.clientY - list.getBoundingClientRect().top - list.clientTop + list.scrollTop - n * ROW;
  const blank = list.clientHeight - (n * ROW - list.scrollTop);
  return below >= 0 && below < UNDER_LAST && blank > UNDER_LAST ? n - 1 : -1;
}

// Whether a point's x is over row i's tick strip.
function inStrip(x, i) {
  const t = document.querySelector(`#rows .row[data-i="${i}"] .tick`);
  if (!t) return false;
  const r = t.getBoundingClientRect();
  return x >= r.left && x < r.right;
}

// A left or right press on row i; `strip`: on its tick strip.
// - Right: inside the picks they stay; outside them, while ticking, the ticks stay too and the row
//   is the menu's own (outlined while it shows, 3.8); else, as in Explorer, the row is the pick.
// - Left on the strip: a tick, which starts the ticking state; with Shift, the range from the anchor.
// - Left anywhere while ticking: the row added or removed (with Shift, the range).
// - Else Explorer's: the row alone, Ctrl adds or removes it, Shift picks the range (Ctrl+Shift adds
//   it).
// - A double-click (the second press) opens the row: a folder or server opens, a file plays or
//   previews, anything else downloads alone. While ticking, or with two or more picked, the first
//   press's change is put back first, so it never drops picks. On the strip it is two ticks.
function rowPress(ev, i, strip) {
  const h = state.hits[i];
  $('#results').focus();
  state.picks.menu = null;
  if (ev.button === 2) {
    pressBefore = null;
    // The row outside the ticks is the menu's own (its contextmenu, below), only while it shows.
    if (isPicked(i) || state.picks.ticking) setCursor(i, { keep: true });
    else setCursor(i);
    return;
  }
  const tick = strip && !h.server; // a server row can't be ticked: its strip is the row's
  // Servers are picked one at a time (3.10; 3.15 item 15): Ctrl and Shift there are a plain click.
  const ctrl = ev.ctrlKey && !h.server;
  const shift = ev.shiftKey && !h.server;
  // Every press draws the rows anew, so the browser's own dblclick event never reaches a row; the
  // second press's click count says it instead.
  // Only a pair of presses on the same row of the same list, both off the strip, is a double-click:
  // one that starts on the strip, on another row or on a list since replaced is two presses.
  const before = pressBefore;
  if (ev.detail === 2 && !tick && !shift && !ctrl && before && before.i === i && !before.strip
    && before.hits === state.hits && before.key === keyOf(i)) {
    pressBefore = null;
    if (before.picks.ticking || before.count >= 2) {
      if (state.picks.dropped !== before.picks.dropped) dropLineGone(); // the first press's Undo line too
      pickRestore(before.picks);
      state.cursor = i;
      renderRows();
    }
    if (h.dir || h.server) openRow(h);
    else if (!openFile(h)) download([h]);
    return;
  }
  // `count` takes the picks the words or the filters hide too: a double-click never drops two or more.
  pressBefore = { i, key: keyOf(i), strip: tick, hits: state.hits, picks: picksNow(), cursor: state.cursor,
    count: Math.max(pickCount(), state.picks.keys.size) };
  if (!(shift && pickRange(i, { tick, add: ctrl }))) {
    if (tick || state.picks.ticking) pickToggle(i, { tick });
    else if (ctrl) pickToggle(i);
    else pickOnly(i);
  }
  // A tick on the strip (not a Shift range) may go on as a drag down or up the rows (3.12).
  if (tick && !shift) armTickDrag(ev, i, pressBefore);
  keepInView(i);
  renderRows();
}

$('#rows').addEventListener('mousedown', (ev) => {
  const i = rowIndex(ev);
  if (i < 0 || ev.button === 3 || ev.button === 4) return; // the side buttons are Back and Forward
  ev.preventDefault(); // also keeps the middle button's scrolling from starting
  if (tickDragPress(ev)) return;
  if (ev.button === 1) return; // a middle press changes nothing: the wheel's slip (3.15 item 1)
  // The results' Folder link opens its folder on a plain left click in Explorer's state; while
  // ticking, or with Ctrl or Shift, it is part of the row (3.10; 3.15 item 10).
  const go = ev.target.closest('[data-go]');
  if (go && ev.button === 0 && !state.picks.ticking && !ev.ctrlKey && !ev.shiftKey) {
    openHitFolder(state.hits[Number(go.dataset.go)]);
    return;
  }
  rowPress(ev, i, !!ev.target.closest('.tick'));
});
// A press on the list's blank part (below the rows, an empty folder's), as in Explorer: a left or
// right click picks nothing (the right one's menu is the open folder's), the keyboard's place
// staying; a left one also while ticking (decision 4; the footer's Undo brings them back), while a
// right one then keeps the ticks (3.8); with Ctrl or Shift nothing changes. A left press in the first
// 8 px under the last row is that row's. Not on the scroll bar, nor on a button there; the middle
// button does nothing.
$('#results').addEventListener('mousedown', (ev) => {
  if (ev.target.closest('.row, button')) return;
  // While a drag holds the pointer every press comes here, on the list itself.
  if (tickDrag && tickDragPress(ev)) {
    ev.preventDefault();
    return;
  }
  if ((ev.button !== 0 && ev.button !== 2) || onScrollBar(ev)) return;
  ev.preventDefault();
  const last = ev.button === 0 ? underLastRow(ev) : -1;
  if (last >= 0) {
    rowPress(ev, last, inStrip(ev.clientX, last));
    return;
  }
  $('#results').focus();
  pressBefore = null;
  if (ev.ctrlKey || ev.shiftKey || (ev.button === 2 && state.picks.ticking)) return;
  pickClear('blank');
  renderRows();
});

// ---- drag to tick (SELECTION.md 3.12) --------------------------------------------------------
// A press on a row's tick strip, then a move into another row and at least DRAG_SLOP px up or down
// from the press, is a drag: every row between the row pressed and the pointer takes the state the
// press gave that row, over the picks as they were at the press (as a Shift range is laid over its
// base); rows the pointer leaves again go back to that. Rows are found by the pointer's y, never by
// the element under it (the rows are drawn anew on every change). Near the list's top or bottom edge
// it scrolls by a timer and ticks on. Releasing ends it; Esc puts everything back as before the
// press. A drag that unticks two or more is one drop, with the footer's Undo. Only the strip drags:
// not a name, a server row or the header; the Downloads table has none. Once it drags, the pointer is
// captured on the list (never on a row: a captured element that is drawn away lets go), so the drag
// goes on outside the window; not at the press, which would take the hover look off the row until
// the pointer moved again. A Shift press is a range, never a drag.
const DRAG_SLOP = 10;        // px from the press, up or down, and another row, before a press drags
const DRAG_EDGE = 24;        // px inside the list's top or bottom edge where it scrolls by itself
const DRAG_TICK_MS = 16;     // the auto-scroll's timer
const DRAG_STEP_MAX = 64;    // px a timer's step scrolls at most (two rows)
const DRAG_FOOTER_MS = 150;  // the footer at most this often while dragging (Save to over 10,000 picks: ~15 ms)
// The auto-scroll's timer (page tests step it by hand).
const dragClock = { start: (fn) => setInterval(fn, DRAG_TICK_MS), stop: (t) => clearInterval(t) };
let dragTimer = 0;
// The last press's pointer on the list (pointerdown comes before the mousedown that decides): the
// drag captures it. { id, type }.
let pointerDown = null;
// The press that may drag, and the drag once it goes: the row pressed (`i0`, its key) and the state
// the press gave it (`tick`), the press's y and the pointer's (`y0`, `y`), the row the pointer is on
// (`at`), the rows the drag holds (`lo`..`hi`), the picks at the press (`base`, after its own tick)
// and the drag's own (`work`), the list (`hits`) and its picks object (`picks`: a new list makes a new
// one), the picks and cursor before the press (`before`, `cursor` and its key: Esc and Undo), `going`
// once it drags, whether the ticking state's words were due at the drag's start (`entered`), the
// footer's throttle.
let tickDrag = null;

$('#results').addEventListener('pointerdown', (ev) => {
  pointerDown = { id: ev.pointerId, type: ev.pointerType };
}, true);

// A tick on row i's strip just made (rowPress): it drags once the pointer moves far enough. A pen or
// a finger isn't taken (they scroll the list).
function armTickDrag(ev, i, before) {
  const p = pointerDown;
  if (p && p.type && p.type !== 'mouse') return;
  tickDrag = {
    pointerId: p ? p.id : 1, i0: i, key0: keyOf(i), tick: isPicked(i), y0: ev.clientY, y: ev.clientY, at: i, lo: i, hi: i,
    base: state.picks.keys, work: null, hits: state.hits, picks: state.picks, before: before.picks, cursor: before.cursor,
    cursorKey: keyOf(before.cursor), going: false, entered: false, footer: 0, footerDue: false,
  };
}

// The row under the pointer's y, kept inside the list (above or below it: its first or last row in
// view), by the list's scroll and the row height.
function dragRowAt(y) {
  const list = $('#results');
  const top = list.getBoundingClientRect().top + list.clientTop;
  const inside = Math.min(Math.max(y - top, 0), list.clientHeight - 1);
  return Math.max(0, Math.min(state.hits.length - 1, Math.floor((list.scrollTop + inside) / ROW)));
}

// The row line at the pointer's y, not kept inside the list (above it negative, below it past the
// rows in view): whether a press has left its row, also outward from the row at the list's edge.
function dragLineAt(y) {
  const list = $('#results');
  const top = list.getBoundingClientRect().top + list.clientTop;
  return Math.floor((list.scrollTop + y - top) / ROW);
}

// How far a timer's step scrolls at the pointer's y: 0 outside the edges' 24 px, more the closer to
// the edge and past it (up negative), two rows at most.
function dragScrollStep(y) {
  const list = $('#results');
  const top = list.getBoundingClientRect().top + list.clientTop;
  const bottom = top + list.clientHeight;
  const into = y < top + DRAG_EDGE ? -(top + DRAG_EDGE - y) : y > bottom - DRAG_EDGE ? y - (bottom - DRAG_EDGE) : 0;
  return Math.sign(into) * Math.min(DRAG_STEP_MAX, Math.ceil(Math.abs(into) / 2));
}

// The press goes on as a drag: the pointer captured on the list, the drag's own picks (a copy,
// changed in place as it goes), nothing said until it ends, no double-click after it.
function startTickDrag() {
  const d = tickDrag;
  d.going = true;
  try {
    $('#results').setPointerCapture(d.pointerId);
  } catch {
    // Not a pressed pointer (a made-up event): the moves the page sees still come.
  }
  d.work = new Set(d.base);
  pressBefore = null;
  clearTimeout(picksSaid.timer); // the press's own words wait for the drag's end
  picksSaid.timer = 0;
  d.entered = picksSaid.entered;
  picksSet(d.work, { ticking: true, anchor: d.key0, base: d.base, quiet: true });
  picksSaid.entered = d.entered;
}

// The rows from the row pressed to the pointer's take the press's state; rows left behind go back to
// theirs at the press. Only the rows that change are touched, and only the rows in view are drawn
// (the footer follows at most every DRAG_FOOTER_MS). The list or the picks changed by something else
// meanwhile (a search's update, a refresh) end the drag as it is.
function tickDragTo() {
  const d = tickDrag;
  if (state.hits !== d.hits || state.picks.keys !== d.work) {
    endTickDrag(true);
    return;
  }
  const to = dragRowAt(d.y);
  if (to === d.at) return;
  d.at = to;
  const keys = d.work;
  const put = (from, upto, on) => {
    for (let i = from; i <= upto; ++i) {
      const k = rowKey(state.hits[i]);
      if (on === null ? d.base.has(k) : on) keys.add(k); else keys.delete(k);
    }
  };
  const [lo, hi] = to < d.i0 ? [to, d.i0] : [d.i0, to];
  if (lo < d.lo) put(lo, d.lo - 1, d.tick); else put(d.lo, lo - 1, null);
  if (hi > d.hi) put(d.hi + 1, hi, d.tick); else put(hi + 1, d.hi, null);
  d.lo = lo;
  d.hi = hi;
  picksSet(keys, { ticking: true, anchor: d.key0, base: d.base, quiet: true });
  // Emptied and filled again on the way, the drag hasn't entered the ticking state: only the press can.
  picksSaid.entered = d.entered;
  drawRows(); // the cursor stays on the row pressed until the release: a screen reader isn't told every row passed
  tickDragFooter();
}

// The footer while dragging: at once, then at most every DRAG_FOOTER_MS (Save to's rules over 10,000
// picks take ~15 ms); the drag's end draws it whole.
function tickDragFooter() {
  const d = tickDrag;
  if (d.footer) {
    d.footerDue = true;
    return;
  }
  renderSummary();
  d.footer = setTimeout(() => {
    d.footer = 0;
    if (d.footerDue && tickDrag === d) {
      d.footerDue = false;
      tickDragFooter();
    }
  }, DRAG_FOOTER_MS);
}

// One step of the auto-scroll: the list scrolled by the pointer's distance into the edge, and the
// rows ticked on; it stops outside the edges and at the list's top or end.
function dragScrollTick() {
  const d = tickDrag;
  const list = $('#results');
  const step = d && d.going ? dragScrollStep(d.y) : 0;
  const top = list.scrollTop;
  const max = list.scrollHeight - list.clientHeight;
  if (!step || (step < 0 ? top <= 0 : top >= max - 0.5)) {
    stopDragScroll();
    return;
  }
  list.scrollTop = Math.max(0, Math.min(max, top + step));
  tickDragTo();
}

function stopDragScroll() {
  if (dragTimer) dragClock.stop(dragTimer);
  dragTimer = 0;
}

function dropTickCapture(d) {
  const list = $('#results');
  try {
    if (list.hasPointerCapture(d.pointerId)) list.releasePointerCapture(d.pointerId);
  } catch {
    // gone already
  }
}

// The release (or the pointer lost: the window left, its capture taken): the drag ends as it is, in
// the ticking state when anything is ticked, the cursor on the row it ended on. Unticking two or more
// is a drop: the footer's Undo and Ctrl+Z bring back the picks as they were before the press.
// `stale`: the list or the picks changed under it (also when no move came since: a release right after
// a refresh): the same list listed again keeps the drop, with only the rows still in it, and its own
// cursor; a new list (a folder, a search) has nothing to undo. A press that never dragged stays the
// press.
function endTickDrag(stale = false) {
  const d = tickDrag;
  if (!d) return;
  tickDrag = null;
  stopDragScroll();
  clearTimeout(d.footer);
  dropTickCapture(d);
  if (!d.going) return;
  if (state.picks === d.picks) {
    const changed = stale || state.hits !== d.hits || state.picks.keys !== d.work;
    if (!changed) state.cursor = d.at;
    const there = changed ? new Set(listRows().map(rowKey)) : null;
    const now = state.picks.keys;
    const b = d.before;
    const lost = [];
    for (const k of b.keys) if (!now.has(k) && (!there || there.has(k))) lost.push(k);
    if (lost.length >= 2) {
      const keys = there ? new Set([...b.keys].filter((k) => there.has(k))) : b.keys;
      state.picks.dropped = { keys, anchor: b.anchor, base: b.base, cursorKey: d.cursorKey, ticking: b.ticking, why: 'drag' };
      sayDrop();
    }
    sayPicksSoon(); // one message for the whole drag
  }
  renderRows();
}

// Esc while dragging: every row as before the press, its own tick too, and the cursor; nothing said.
// The same list listed again meanwhile: the rows still in it, the cursor by its key; a new list: nothing.
function cancelTickDrag() {
  const d = tickDrag;
  tickDrag = null;
  stopDragScroll();
  clearTimeout(d.footer);
  dropTickCapture(d);
  if (state.picks === d.picks) {
    if (state.hits === d.hits && state.picks.keys === d.work) {
      pickRestore(d.before);
      state.cursor = d.cursor;
    } else {
      const there = new Set(listRows().map(rowKey));
      const keys = new Set([...d.before.keys].filter((k) => there.has(k)));
      pickRestore({ ...d.before, keys, ticking: d.before.ticking && keys.size > 0 });
      const c = state.hits.findIndex((h) => rowKey(h) === d.cursorKey);
      if (c >= 0) state.cursor = c;
    }
  }
  renderRows();
}

// A press while a press or drag is held: another button does nothing (true); a left press, or any
// press with the left button up, means its release went unseen: it ends there and the press goes on.
function tickDragPress(ev) {
  if (!tickDrag) return false;
  if (ev.button !== 0 && (ev.buttons & 1)) return true;
  endTickDrag();
  return false;
}

window.addEventListener('pointermove', (ev) => {
  const d = tickDrag;
  if (!d || ev.pointerId !== d.pointerId) return;
  if (!(ev.buttons & 1)) {
    endTickDrag(); // released where the page didn't see it
    return;
  }
  d.y = ev.clientY;
  if (!d.going) {
    // A click that slid stays a click. The row line unclamped, so a press on the edge row drags outward.
    if (Math.abs(d.y - d.y0) < DRAG_SLOP || dragLineAt(d.y) === d.i0) return;
    if (state.hits !== d.hits || state.picks.keys !== d.base) {
      endTickDrag(); // the list or the picks changed while the press was held: it stays a press
      return;
    }
    startTickDrag();
  }
  tickDragTo();
  if (tickDrag === d && !dragTimer && dragScrollStep(d.y)) dragTimer = dragClock.start(dragScrollTick);
}, true);
// The release: the mouse's (the press was read as its mousedown, so its mouseup always follows the
// pointer's, at the list while it holds the pointer).
window.addEventListener('mouseup', (ev) => { if (tickDrag && ev.button === 0) endTickDrag(); }, true);
window.addEventListener('pointercancel', () => { if (tickDrag) endTickDrag(); }, true);
window.addEventListener('blur', () => { if (tickDrag) endTickDrag(); });
$('#results').addEventListener('lostpointercapture', () => { if (tickDrag) endTickDrag(); });
// The wheel while dragging: the rows under the pointer change with the scroll.
$('#results').addEventListener('scroll', () => { if (tickDrag && tickDrag.going) tickDragTo(); }, { passive: true });
// Keys while dragging (first of all, the window's capture): Esc puts the rows back and does nothing
// else (not the list's Esc, which unselects, nor the window's, which stops a search); any other key
// waits for the release. A key while a press is only held ends it as a press.
window.addEventListener('keydown', (ev) => {
  const d = tickDrag;
  if (!d || ['Shift', 'Control', 'Alt', 'Meta', 'CapsLock'].includes(ev.key)) return;
  if (!d.going) {
    endTickDrag();
    return;
  }
  ev.preventDefault();
  ev.stopImmediatePropagation();
  if (ev.key === 'Escape') cancelTickDrag();
}, true);

// Select all by its box (Tab to it, Space): every row but server rows, ticked (the ticking state);
// unticked, nothing picked, as a click on the list's blank part.
$('#select-all').addEventListener('change', (ev) => {
  if (ev.target.checked) pickAll();
  else pickClear('all');
  renderRows();
});
// Its strip, the header's left part (SELECTION.md 3.5): a press there ticks or unticks all. It takes
// no focus, so the keys go on in the list (3.15 item 2).
$('#select-all-strip').addEventListener('mousedown', (ev) => {
  if (ev.button !== 0) return;
  ev.preventDefault();
  $('#results').focus();
  if ($('#select-all').disabled) return; // All servers' top: servers can't be selected (3.10)
  if ($('#select-all').checked) pickClear('all');
  else pickAll();
  renderRows();
});
// The footer's Clear (3.7): unselects all, as Esc does, the footer's Undo bringing two or more back.
// Its press takes no focus, so the keys go on in the list; pressed by keys, it hands the focus to the
// list as it goes.
$('#sel-clear').addEventListener('mousedown', (ev) => {
  ev.preventDefault();
  focusListFromFooter();
});
$('#sel-clear').addEventListener('click', (ev) => {
  // A double-click's second click would land on what shows in its place (the Undo line, or Clear
  // again): only a single click, or keys (detail 0).
  if (ev.detail > 1) return;
  if (document.activeElement === ev.currentTarget) $('#results').focus();
  pickClear('clear');
  renderRows();
});

// A text the footer cuts short with an ellipsis reads as garbage once cut to a letter or two (the
// "l…" of "listed from the server 2 min ago" at 744 px): under CUT_MIN px it steps aside whole
// (`cut-away`, app.css), its room going to the others. The least needed goes first, as they give way:
// what Cut or Copy holds, the rows' or results' source, the list's note, " · 2 more hidden", then the
// selection's Undo line's words (its Undo stays). A text already cut to nothing stays as it is, so a
// footer with no fragment doesn't move (but for the Undo line's words, whose dot would show alone).
// Worked out again whenever the footer's contents, classes or width change; CSS alone can't tell how
// much room a flex item was left.
const CUT_MIN = 40;
const footerBar = $('footer.action');
const footerCuts = ['#clip', '#browse-status', '#list-status', '#summary-note', '#sel-hidden', '#ops-text'].map((s) => $(s));
let footerCutWatch = null;
// Before that, Save to gives way in a footer short of room (`tight`, app.css): below 900 px a media
// query does it while the Undo line or hidden picks show or an activity runs (SELECTION.md 3.6, 3.9),
// but a window just wider (half a 1920 px screen is 960 px) or a long count leaves the footer as
// short. So Save to's label steps aside and its field narrows at any width and in any state whenever
// the footer's contents don't fit without it: Download pushed past the footer's edge, or the Undo
// line's words cut, an activity squeezed below its bar (which would be drawn over the Undo line), or
// " · 2 more hidden" cut to nothing or a fragment while the Undo line shows. Measured each time from
// the footer with neither `tight` nor `cut-away` on, then set, so it never feeds on itself and
// nothing moves where everything fitted.
const cutShort = (el) => el.getClientRects().length > 0 && el.scrollWidth > el.clientWidth;
function footerShort() {
  const right = footerBar.getBoundingClientRect().right - parseFloat(getComputedStyle(footerBar).paddingRight);
  if ($('#download').getBoundingClientRect().right > right + 0.5) return true;
  if ($('#ops').classList.contains('picks') && cutShort($('#ops-text'))) return true;
  if (cutShort($('#activity'))) return true;
  const hid = $('#sel-hidden');
  return footerBar.classList.contains('hiding') && cutShort(hid) && hid.getBoundingClientRect().width < CUT_MIN;
}
function fitFooterCuts() {
  // The pass lays Save to's field out wide and narrow again, which would scroll a long path typed
  // there back to its start: its scroll is kept.
  const dest = $('#dest');
  const at = dest.scrollLeft;
  footerBar.classList.remove('tight');
  for (const el of footerCuts) el.classList.remove('cut-away');
  if (footerShort()) footerBar.classList.add('tight');
  const short = (el) => {
    if (el.id === 'ops-text' && !el.parentElement.classList.contains('picks')) return false; // only the selection's line
    if (!el.getClientRects().length || el.scrollWidth <= el.clientWidth) return false; // not shown, or whole
    // One already cut to nothing stays (nothing moves), but for the Undo line's words: their dot
    // would show alone (" · Undo").
    const w = el.getBoundingClientRect().width;
    return (w >= 0.5 || el.id === 'ops-text') && w < CUT_MIN;
  };
  // One at a time from the least needed: the room one leaves can make another whole, or another
  // fragment (the source takes back the room first).
  for (let el = footerCuts.find(short); el; el = footerCuts.find((e) => !e.classList.contains('cut-away') && short(e))) {
    el.classList.add('cut-away');
  }
  if (dest.scrollLeft !== at) dest.scrollLeft = at;
  if (footerCutWatch) footerCutWatch.takeRecords(); // its own changes
}
footerCutWatch = new MutationObserver(fitFooterCuts);
footerCutWatch.observe(footerBar, { subtree: true, childList: true, characterData: true, attributes: true, attributeFilter: ['class', 'hidden'] });
new ResizeObserver(fitFooterCuts).observe(footerBar);

// ---- type-ahead: typing a name's first letters picks it, as in Explorer ------------------

const TYPE_PAUSE = 1000; // ms: after a longer pause the next letter starts over
const typeAhead = { text: '', at: 0, timer: 0 };

// A character typed in the list: the row whose name starts with what has been typed gets picked
// (cursor and selection, as a click; while ticking the cursor only moves there, 3.4), searching on
// from the cursor and around. A new first letter
// looks past the cursor row; more letters keep it while it still matches; the same letter again
// and again steps through the rows starting with it. Space belongs to a prefix being typed
// ("the m"), and otherwise ticks the checkbox as before. Returns whether the key was taken.
function typeAheadKey(ev) {
  if (ev.ctrlKey || ev.altKey || ev.metaKey || [...ev.key].length !== 1 || ev.key === '/') return false;
  const t = typeAhead;
  const now = performance.now();
  const fresh = !t.text || now - t.at > TYPE_PAUSE;
  if (ev.key === ' ' && fresh) return false;
  t.text = fresh ? ev.key : t.text + ev.key;
  t.at = now;
  const typed = t.text.toLowerCase();
  const cycling = [...typed].every((c) => c === typed[0]);
  const want = cycling ? typed[0] : typed;
  const n = state.hits.length;
  let hit = -1;
  // A new list nothing was picked or moved in yet (`fresh`): its cursor row (the first) can match too,
  // as the first ↓ lands on it.
  const from = state.picks.fresh ? Math.max(0, state.cursor) : fresh || cycling ? state.cursor + 1 : Math.max(0, state.cursor);
  for (let k = 0; k < n && hit < 0; ++k) {
    const i = (from + k) % n;
    if (state.hits[i].name.toLowerCase().startsWith(want)) hit = i;
  }
  if (hit >= 0) setCursor(hit, { keep: state.picks.ticking });
  showTypeHint(hit >= 0 || !n);
  return true;
}

// The hint at the bottom of the list: what was typed, red when no name starts with it. It goes
// with the pause that ends the prefix.
function showTypeHint(found) {
  const hint = $('#type-hint');
  hint.textContent = typeAhead.text;
  hint.classList.toggle('miss', !found);
  hint.hidden = false;
  clearTimeout(typeAhead.timer);
  typeAhead.timer = setTimeout(endTypeAhead, TYPE_PAUSE);
}

function endTypeAhead() {
  clearTimeout(typeAhead.timer);
  typeAhead.text = '';
  $('#type-hint').hidden = true;
}

$('#results').addEventListener('keydown', (ev) => {
  if (typeAheadKey(ev)) {
    ev.preventDefault();
    return;
  }
  // Any other key (but Shift and the like, which come before capitals) ends the prefix.
  if (!['Shift', 'Control', 'Alt', 'Meta', 'CapsLock'].includes(ev.key)) endTypeAhead();
  if (ev.key === 'Backspace' || (ev.key === 'ArrowUp' && ev.altKey)) {
    ev.preventDefault();
    browseUp();
    return;
  }
  // Esc does one thing per press (SELECTION.md section 2): a cut or copy held goes (outside search
  // results); else, while ticking or with two or more picked, they are unselected (the footer's Undo
  // brings two or more back) and nothing else happens: not the window's Esc, which stops a search;
  // else search results close. One row picked by a click is left alone, so a search, a click on a hit
  // and Esc still closes the results at once.
  if (ev.key === 'Escape') {
    const plain = !ev.ctrlKey && !ev.altKey && !ev.metaKey;
    if (plain && ops.clip && !state.browse.under) {
      ev.preventDefault();
      clearClip();
      return;
    }
    if (plain && escUnselects()) {
      ev.preventDefault();
      ev.stopPropagation();
      pickClear('esc');
      renderRows();
      return;
    }
    if (state.browse.under) {
      ev.preventDefault();
      closeBelow();
      return;
    }
  }
  // Changes on the server: F2, Del, Ctrl+X/C/V, Ctrl+Shift+N, Alt+Enter.
  if (opsKey(ev)) {
    ev.preventDefault();
    return;
  }
  const ticking = state.picks.ticking;
  const c = state.cursor;
  const page = Math.max(1, Math.floor($('#results').clientHeight / ROW) - 1);
  const move = { ArrowDown: 1, ArrowUp: -1, PageDown: page, PageUp: -page }[ev.key];
  // The moves (3.4): while ticking they only move the cursor (decision 1), as Ctrl's do in both
  // states (Ctrl+Home and Ctrl+End too: 3.15 item 5); with Shift the range from the anchor to the
  // cursor's new row, over the picks as they were when the anchor was set (Ctrl+Shift adds it in
  // Explorer's state); else, in Explorer's state, the new row alone.
  const how = { extend: ev.shiftKey, add: ev.shiftKey && ev.ctrlKey, keep: ev.ctrlKey || ticking };
  if (move !== undefined) {
    ev.preventDefault();
    // In a new list nothing was picked or moved in yet, the first ↓ or ↑ lands on the cursor row (its
    // first row, or where a place come back to had it) instead of moving past it, as in Explorer: a
    // plain one picks it, with Shift the range from the anchor (the same row), with Ctrl it only shows
    // the keyboard's place there. PageDown and PageUp move from it as usual.
    const land = state.picks.fresh && (ev.key === 'ArrowDown' || ev.key === 'ArrowUp') && c >= 0;
    setCursor(Math.max(0, c) + (land ? 0 : move), how);
  } else if (ev.key === 'Home' || ev.key === 'End') {
    ev.preventDefault();
    setCursor(ev.key === 'Home' ? 0 : state.hits.length - 1, how);
  } else if (ev.key === ' ') {
    ev.preventDefault();
    const h = state.hits[c];
    if (!h) return;
    if (ev.shiftKey) {
      // Shift+Space: what Shift+click on the cursor row's name does, the range from the anchor.
      if (!pickRange(c, { add: ev.ctrlKey })) {
        if (ticking) pickToggle(c);
        else pickOnly(c);
      }
      renderRows();
    } else if (ev.ctrlKey) {
      // Ctrl+Space ticks or unticks the cursor row: a tick, which starts the ticking state
      // (decision 2). A server row has nothing to tick.
      if (!h.server) pickTick(c);
      renderRows();
    } else if (ticking) {
      // While ticking Space never replaces the picks: an unticked row is ticked, a ticked file plays
      // or previews, and a ticked row that can't is unticked.
      if (!isPicked(c) || !openFile(h)) {
        pickToggle(c);
        renderRows();
      }
    } else if (!pickIndexes().includes(c)) {
      // Explorer's state, as before: a cursor row that isn't the pick (nothing picked, or the row
      // ticked off while others stay) is picked alone first, the next Space plays or previews it; a
      // picked file plays or previews; anything else is ticked or unticked. Plain Space never
      // starts ticking.
      setCursor(c);
    } else if (!openFile(h)) {
      setCursor(c, { toggle: true });
    }
  } else if (ev.key === 'Insert' && !ev.ctrlKey && !ev.shiftKey && !ev.altKey && !ev.metaKey) {
    // Insert ticks or unticks the cursor row as Ctrl+Space does, then moves down (Total Commander,
    // Far, WinSCP).
    ev.preventDefault();
    const h = state.hits[c];
    if (!h) return;
    if (!h.server) pickTick(c);
    state.picks.fresh = false; // a server row isn't ticked, but the cursor moves on
    state.cursor = Math.min(state.hits.length - 1, c + 1);
    keepInView(state.cursor);
    renderRows();
  } else if (ctrlLetter(ev, 'a') && ev.ctrlKey && !ev.shiftKey && !ev.altKey && !ev.metaKey) {
    // Select all (decision 2), with Caps Lock on too (3.15 item 6): every row but server rows,
    // ticked; at All servers' top nothing (item 3).
    ev.preventDefault();
    pickAll();
    renderRows();
  } else if (ctrlLetter(ev, 'z') && ev.ctrlKey && !ev.shiftKey && !ev.altKey && !ev.metaKey) {
    // Undo (decision 3): the picks before the last drop, until another list opens; again, back.
    ev.preventDefault();
    if (!ev.repeat && pickUndo()) renderRows(); // a held key doesn't swap back and forth
  } else if ((ev.key === 'F10' && ev.shiftKey) || ev.key === 'ContextMenu') {
    ev.preventDefault();
    // Nothing picked (an empty folder, or after a press on the list's blank part): the open
    // folder's own menu, as on the list's empty part.
    if (!pickIndexes().length || !state.hits[state.cursor]) {
      const r = $('#results').getBoundingClientRect();
      showMenu(r.left + 40, r.top + 8, folderMenu(), true);
      return;
    }
    // The menu opens under the cursor row, scrolled into view first (it is drawn even out of view).
    keepInView(state.cursor);
    drawRows();
    const row = document.querySelector(`#rows .row[data-i="${state.cursor}"]`);
    if (!row) return;
    const r = row.getBoundingClientRect();
    showMenu(r.left + 40, r.bottom, resultMenu(), true);
  } else if (ev.key === 'Enter') {
    ev.preventDefault();
    // Enter acts on the picks, as in Explorer, not on a cursor row left out of them: one folder
    // picked opens; otherwise the files and folders picked download; nothing picked, nothing happens.
    const picks = pickIndexes();
    const h = picks.length === 1 ? state.hits[picks[0]] : undefined;
    if (h && (h.dir || h.server)) openRow(h);
    else download(selectedHits());
  }
});

$('#download').addEventListener('click', () => download(selectedHits()));
// The Save to field (SAVETO.md 3.6): outside the rules Choose… and typing change this server's Save
// to; while the field shows where rules send the picks, they make "This time" instead.
$('#choose-dest').addEventListener('click', () => {
  if (destField.shown && destField.shown.kind !== 'save') {
    destField.choosing = destPlace();
    send({ type: 'pickFolder', current: $('#dest').value.trim() || saveToNow(), purpose: 'thisTime' });
  } else {
    send({ type: 'pickFolder', current: $('#dest').value.trim() });
  }
});
$('#dest').addEventListener('input', (ev) => {
  if (destField.shown && destField.shown.kind !== 'save') {
    destField.once = { folder: ev.target.value, at: destPlace() };
    renderDest();
  } else {
    state.destinations[state.remote] = ev.target.value.trim();
  }
});
$('#dest').addEventListener('change', (ev) => {
  if (!destField.shown || destField.shown.kind === 'save') state.destinations[state.remote] = ev.target.value.trim();
});
$('#dest').addEventListener('keydown', (ev) => {
  if (ev.key !== 'Escape' || !destField.shown || destField.shown.kind !== 'once') return;
  ev.preventDefault();
  ev.stopPropagation(); // not a search's Esc too
  clearThisTime();
});
$('#dest-once-clear').addEventListener('click', () => clearThisTime());
$('#dest-rule').addEventListener('click', () => {
  const rules = destField.shown ? destField.shown.rules : [];
  if (rules.length === 1) {
    showSaveToRule(rules[0].server, rules[0].rule.folder);
  } else if (rules.length) {
    // Several rules: the list, outlined.
    openSettings(false, 'transfers');
    revealSetting('saveto-panel');
  }
});
$('#clear-finished').addEventListener('click', () => send({ type: 'clearFinished' }));
$('#dl-show').addEventListener('change', (ev) => setDlShow(ev.target.value));
$('#dl-go').addEventListener('click', goToRunning);
$('#pause-all').addEventListener('click', (ev) => send({ type: ev.currentTarget.dataset.act || 'pauseAll' }));
$('#cancel-all').addEventListener('click', cancelAll);
for (const c of Object.values(limitCtl)) {
  c.sw.addEventListener('change', (ev) => {
    state.limits[c.dir].on = ev.target.checked;
    renderLimit();
    sendLimit(c);
    // The box focused with its text selected, so a speed typed replaces the one shown (with the
    // caret at its start, 6 typed over 8 made 68).
    if (state.limits[c.dir].on) {
      c.box.focus();
      c.box.select();
    }
  });
  c.box.addEventListener('input', () => onLimitTyped(c));
  // The window losing focus (Alt+Tab, minimized) blurs the box too but leaves it the active
  // element: the user didn't leave it, so nothing is set; the typed value and its pending look wait.
  c.box.addEventListener('blur', (ev) => {
    if (document.activeElement !== ev.target) commitLimitValue(c, false);
  });
  c.box.addEventListener('keydown', (ev) => {
    if (ev.key === 'Enter') { ev.preventDefault(); commitLimitValue(c, true); ev.target.blur(); }
    else if (ev.key === 'Escape') { cancelLimitEdit(c); ev.target.blur(); }
  });
}
$('#parallel-down').addEventListener('click', () => setParallel(state.parallel - 1));
$('#parallel-up').addEventListener('click', () => setParallel(state.parallel + 1));
$('#set-parallel-down').addEventListener('click', () => setParallel(state.parallel - 1, true));
$('#set-parallel-up').addEventListener('click', () => setParallel(state.parallel + 1, true));

$('#empty').addEventListener('click', (ev) => {
  if (ev.target.closest('[data-act="add-server"]')) openSettings(true);
});

// settings
$('#settings-btn').addEventListener('click', () => (settings.open ? closeSettings() : openSettings()));
$('#settings-back').addEventListener('click', settingsBack);
// The categories: a vertical tab list whose page follows the focus; ↑ ↓ around the ends, Home, End.
$('#settings-tabs').addEventListener('click', (ev) => {
  const tab = ev.target.closest('[role=tab]');
  if (tab) showSettingsPage(tab.dataset.page, true);
});
// Only the chosen category is shaded; the pointer shades nothing here (app.css).
$('#settings-tabs').addEventListener('keydown', (ev) => {
  if (ev.altKey || ev.ctrlKey || ev.metaKey || ev.shiftKey) return;
  const n = SETTINGS_PAGES.length;
  const at = SETTINGS_PAGES.findIndex((p) => p.id === settings.page);
  const to = { ArrowUp: at - 1, ArrowDown: at + 1, Home: 0, End: n - 1 }[ev.key];
  if (to === undefined) return;
  ev.preventDefault();
  showSettingsPage(SETTINGS_PAGES[(to + n) % n].id, true);
});
// Find a setting: the matches follow the typing; ↑ ↓ highlight one (around the ends), Enter opens
// it (none highlighted: the first), as a click does. Esc is the window's (it empties the box).
$('#find-setting').addEventListener('input', () => {
  settings.found = findSettings($('#find-setting').value);
  settings.foundSel = -1;
  renderFind();
});
$('#find-setting').addEventListener('focus', renderFind);
$('#find-setting').addEventListener('blur', renderFind);
$('#find-setting').addEventListener('keydown', (ev) => {
  const n = settings.found.length;
  if ((ev.key === 'ArrowDown' || ev.key === 'ArrowUp') && !ev.altKey && !ev.ctrlKey) {
    if (!n || $('#find-pop').hidden) return;
    ev.preventDefault();
    const at = settings.foundSel;
    setFoundSel(ev.key === 'ArrowDown' ? (at + 1) % n : at <= 0 ? n - 1 : at - 1, true);
  } else if (ev.key === 'Enter') {
    ev.preventDefault();
    if (n) chooseFound(Math.max(0, settings.foundSel));
  }
});
$('#find-pop').addEventListener('mousedown', (ev) => ev.preventDefault()); // the box keeps the focus
$('#find-list').addEventListener('click', (ev) => {
  const opt = ev.target.closest('.opt[data-i]');
  if (opt) chooseFound(Number(opt.dataset.i));
});
// The highlight follows the pointer (none outside the matches), so one match is shaded at most.
$('#find-list').addEventListener('pointermove', (ev) => {
  const opt = ev.target instanceof Element ? ev.target.closest('.opt[data-i]') : null;
  const i = opt ? Number(opt.dataset.i) : -1;
  if (i !== settings.foundSel) setFoundSel(i);
});
$('#find-list').addEventListener('pointerleave', () => {
  if (settings.foundSel >= 0) setFoundSel(-1);
});
$('#add-server').addEventListener('click', () => openForm(null));
$('#open-config').addEventListener('click', () => send({ type: 'openConfig' }));
$('#server-list').addEventListener('click', (ev) => {
  const btn = ev.target.closest('button[data-act]');
  if (btn && !btn.disabled) onSettingsAction(btn.dataset.act, btn.dataset.name);
});
// The form's Forget, in the Connections hint.
$('#conns-hint').addEventListener('click', (ev) => {
  const btn = ev.target instanceof Element ? ev.target.closest('button[data-act="forget-limit"]') : null;
  if (btn && !btn.disabled) onSettingsAction('forget-limit', btn.dataset.name);
});
// Save's click is Enter's too, in any field of the form: what the key went down for tells them apart
// (`enterDown`). A held Enter counts once, and of a double click the first.
let enterDown = false;
document.addEventListener('keydown', (ev) => { enterDown = ev.key === 'Enter'; }, true);
document.addEventListener('keyup', () => { enterDown = false; }, true);
document.addEventListener('pointerdown', () => { enterDown = false; }, true);
$('#server-form').addEventListener('keydown', (ev) => {
  if (ev.key === 'Enter' && ev.repeat && ev.target.tagName !== 'TEXTAREA') ev.preventDefault();
});
$('#form-save').addEventListener('click', (ev) => {
  ev.preventDefault();
  if (ev.detail < 2) submitForm(!enterDown);
});
$('#server-form').addEventListener('submit', (ev) => { ev.preventDefault(); submitForm(); });
$('#server-form').addEventListener('input', renderFormActions);
$('#server-form').addEventListener('change', renderFormActions);
$('#form-anyway').addEventListener('click', saveAnyway);
$('#form-cancel').addEventListener('click', leaveForm);
$('#settings-cancel').addEventListener('click', cancelServer);
$('#f-auth').addEventListener('click', (ev) => {
  const b = ev.target.closest('button[data-auth]');
  if (!b || b.dataset.auth === settings.auth) return;
  setAuth(b.dataset.auth);
  // Password and passphrase share a box: what was wrong with the one isn't said of the other. Back again, the login
  // that failed is.
  const failed = failedNow();
  if (failed) showFormError(failed, false); else clearFieldErrors(['auth', 'keyFile', 'secret']);
});
$('#f-host').addEventListener('input', setSecretPlaceholder);
$('#f-user').addEventListener('input', setSecretPlaceholder);
$('#f-port').addEventListener('input', setSecretPlaceholder);
$('#f-key').addEventListener('input', setSecretPlaceholder);
$('#f-proxy').addEventListener('click', (ev) => {
  const b = ev.target.closest('button[data-proxy]');
  if (b && !b.disabled) setProxyKind(b.dataset.proxy);
});
$('#f-jump').addEventListener('change', renderJumpHint);
$('#f-name').addEventListener('input', renderJumpHint);
for (const id of ['#f-proxy-host', '#f-proxy-port', '#f-proxy-user']) $(id).addEventListener('input', setProxySecretPlaceholder);
$('#f-key-browse').addEventListener('click', () => send({ type: 'pickFile', current: $('#f-key').value.trim() }));
$('#modal-ok').addEventListener('click', () => {
  if (modal && modal.stay) modal.onOk(); // it closes once its answer came
  else closeModal(true);
});
$('#modal-cancel').addEventListener('click', () => closeModal(false));
// The upload question's choices and its Change (clashHtml), whichever dialog shows it.
$('#modal-body').addEventListener('change', onClashChange);
$('#modal-body').addEventListener('click', onClashClick);
$('#up-existing-set').addEventListener('change', (ev) => setUploadExisting(ev.target.value));
// grab.conf may have been edited in another program ("Open grab.conf").
window.addEventListener('focus', () => {
  if (settings.open && !settings.form && !modal) refreshServers();
});

document.addEventListener('keydown', (ev) => {
  if (modal) {
    if (ev.key === 'Escape') { ev.preventDefault(); closeModal(false); }
    return;
  }
  if (ev.key === ',' && ev.ctrlKey) {
    ev.preventDefault();
    if (settings.open) closeSettings(); else openSettings();
  } else if (settings.open) {
    // SETTINGS.md 3.1: Esc empties Find a setting, else goes back as ← Back does (Alt+← too);
    // Ctrl+F to Find; Ctrl+Tab and Ctrl+PgDn the next category, Ctrl+Shift+Tab and Ctrl+PgUp the
    // one before.
    const plainCtrl = ev.ctrlKey && !ev.altKey && !ev.metaKey;
    if (ev.key === 'Escape') {
      ev.preventDefault();
      if ($('#find-setting').value) clearFind(); else settingsBack();
    } else if ((ev.altKey && !ev.ctrlKey && !ev.shiftKey && !ev.metaKey && ev.key === 'ArrowLeft') || ev.key === 'BrowserBack') {
      ev.preventDefault();
      settingsBack();
    } else if (plainCtrl && !ev.shiftKey && (ev.key === 'f' || ev.key === 'F')) {
      ev.preventDefault();
      $('#find-setting').focus();
      $('#find-setting').select();
    } else if (plainCtrl && (ev.key === 'Tab' || ev.key === 'PageDown' || ev.key === 'PageUp')) {
      ev.preventDefault();
      stepSettingsPage(ev.key === 'PageUp' || (ev.key === 'Tab' && ev.shiftKey) ? -1 : 1);
    }
  } else if ((ev.ctrlKey && !ev.altKey && (ev.key === 'l' || ev.key === 'L')) ||
    (ev.altKey && !ev.ctrlKey && (ev.key === 'd' || ev.key === 'D')) || (ev.key === 'F4' && !ev.altKey && !ev.ctrlKey)) {
    // To the address bar, as in Explorer.
    ev.preventDefault();
    startEdit();
  } else if (ev.ctrlKey && !ev.altKey && !ev.shiftKey && !ev.metaKey && (ev.key === 'd' || ev.key === 'D')) {
    // Quick access (PINS.md 3.6): pins the open folder, never unpins (as a browser's bookmark key).
    ev.preventDefault();
    if (!viewer.open) pinHere();
  } else if (ev.altKey && !ev.ctrlKey && !ev.shiftKey && !ev.metaKey && pinDigit(ev)) {
    // Alt+1 to Alt+9: the first nine pins as the list shows them. Not AltGr (Ctrl+Alt), which
    // types characters with digits on some layouts.
    ev.preventDefault();
    if (!viewer.open) openNthPin(pinDigit(ev));
  } else if ((ev.altKey && !ev.ctrlKey && !ev.shiftKey && (ev.key === 'ArrowLeft' || ev.key === 'ArrowRight')) ||
    ev.key === 'BrowserBack' || ev.key === 'BrowserForward') {
    ev.preventDefault();
    navGo(ev.key === 'ArrowLeft' || ev.key === 'BrowserBack' ? -1 : 1);
  } else if (ev.key === 'F5' && !ev.ctrlKey && !ev.altKey && !ev.shiftKey && !ev.metaKey && !textField(ev.target) &&
    !(ev.target instanceof Element && ev.target.closest('select'))) {
    // Explorer's Refresh (SETTINGS.md 3.6): the open folder listed from the server again, as ⟳
    // does while it shows; not in a field, a dialog or Settings. Never the page reloading (a debug
    // build's F5), which would lose what the window shows. Held, it counts once: each one may log in.
    ev.preventDefault();
    const refresh = $('#browse-refresh');
    if (!ev.repeat && !refresh.hidden && !refresh.disabled) refreshFolder();
  } else if ((ev.key === 'f' && ev.ctrlKey) || (ev.key === '/' && document.activeElement.tagName !== 'INPUT')) {
    ev.preventDefault();
    $('#query').focus();
    $('#query').select();
  } else if (ev.key === 'Escape' && state.searching) {
    send({ type: 'cancelSearch' });
  }
});

// ---- start -------------------------------------------------------------------------------

if (webview) {
  send({ type: 'init' });
} else {
  showBanner('This page is the grab-gui interface; open it through grab-gui.exe.');
}
renderSearchBox();
renderSortHead();
renderFilters();
renderWhenDone();
renderRows();
renderSaveToList(); // "No rules yet" until the first init
