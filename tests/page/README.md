# Page-logic tests

`test.js` checks the window's page (`src/gui/ui`: `index.html`, `app.js`, `app.css`) on its own,
with no grab-gui and no server: the Downloads table (fixed columns, sorting, column widths, the
keys and the treegrid ARIA), every file of a folder download, the filter and Go to running, a
file's priority in its folder, the status bar's total speeds (↓ and ↑) and their graph, the two
speed limits' MiB/s boxes (each: typing sets nothing; Enter or leaving it sets, confirmed by the
backend's answer: the pending look, the badge; the two apart, and fitting the narrowest window),
the speed schedule's ↓ and ↑ speeds, Waiting files, opening finished files (double-click, Open, Ctrl+Enter,
the question before a program runs), resizing Browse and Downloads (the grip on the panel's top
edge and the head's free space: drags, clicks, keys, double-clicks, limits, nothing in the head
moving), the uploads in the window (their ↑ rows, the Show filter's Downloads and Uploads, the
head's count, every row action on an upload row, Browse's upload entries and their refusals, the
confirm dialog's states), drops from Explorer (no drag ever left to the browser; the overlay over
Browse, the folder row it targets, the refusals and where to drop instead; the overlay going with
a drop, the drag leaving or cancelled, Escape and dragovers stopping; a drop's Files posted beside
uploadDrop, never a file WebView2 couldn't get; 2,000 files at once; the page opened again by the
window), Settings → Appearance (its radio group's keys and ARIA, setTheme, the backend's word),
Settings' categories (the vertical tab list, its keys and ARIA, Ctrl+Tab, Ctrl+F, Esc's steps, Alt+←, Ctrl+,,
the category kept, the links into it, the server form as Servers' sub-page, Find a setting's
matches, keys and pointer, each moved setting's message and "Saved" only with the backend's
answer, the least window and the split), Settings → Connection ([grab]'s times and tries as numbers
saved on Enter with the backend's answer, Default, the waits between tries, auto-retry's switch and
numbers, the read-only SSH lists, Test's agreed methods, the server form's Connection group, and the
rows waiting to be tried again with Retry now and Stop), Settings → Language (the greyed list),
Updates (the Last checked line from the backend's word, What's new and the privacy line) and About
(the version info, the links sent by name only, Copy version info, the licences shown as text, the
folders),
Browse's changes on a server, Quick access's pinned folders (the button and its list per server and
under All servers, its keys and ARIA, Pin and Unpin in every menu, Ctrl+D and Alt+1-9, Undo,
Rename, Unpin all and its question, reordering by keys and by a drag kept apart from Explorer's drops, the pins in the address
field's list, a pin that didn't open with Unpin, the Delete and Remove dialogs' words, 100 pins),
the address field's error shown while it is open, the save-to rules (made in Browse's menus and
Settings → Transfers; the page's matching by the case table the backend's tests read too; the Save
to field's Rule tag, "This time" and several folders; Download by them, the space dialog for
several drives and the existing-file dialog's folders), a click on Browse's blank part picking
nothing as in Explorer (the keyboard's place kept; the keys, menus, Download and the Save to field
with nothing picked; Enter and Space by the picks; Back bringing nothing picked back; Ctrl, Shift,
the other buttons, the scroll bar and the header leaving the selection alone), the queue's end (the
Downloads head's "Then:" choice and its menu, greyed choices with the host's reason, the icon in a
narrow head, the countdown over an open dialog with its keys, init's countdown, Keep the PC awake),
When done per download (the rows' When done submenu for one row and several: its checks for all,
some or none, one setAfter per change, Move to… through the folder picker, Don't move, its keys and
pointer; the row's tooltip line; a Move's words, bar, buttons and message rows on a finished download;
the head's counts, the filter and sort; the move's question in the existing-file dialog; afterSet),
the message strips' × (the banners over Browse and Settings, the update banner, the import notice:
the button, keys and pointer (a press keeps the keys where they were), where the keys go on, shown again by the next message, the update banner's buttons kept across queue changes),
Browse's selection (SELECTION.md 3.16: the behaviour table's rows in `selection-cases.json`, presses,
keys and the list's changes (words typed, a filter, a sort, the folder or results again, a search,
Back and Forward, the viewer, New folder, Rename), each set up, pressed at its named point or keyed
with synthetic events, in a folder and again in search results, and read back: the picks, the
ticking state, the rows and boxes drawn picked and their aria-selected, the two cues, the footer's
count and its " · 2 more hidden", Download's word, what a drop keeps for Undo and the footer's
"3 unselected · Undo" line, the messages that open, download or stop a search, the viewer, the open
menu and the right-click target's outline, a cut held, the results closed, Select all's box (greyed
at All servers' top), and that every press was on the list, its header or the button it names and
every key in the list or a menu, dialog or viewer it opened;
then the tick strip's size and place, the cues' looks, the footer's tag and Clear kept whole when the
footer is narrow, Select all's strip and its tooltip, the 8 px under the last row, Clear's titles,
the Undo line's words, time and place over a server change's progress, Undo after a refresh and
after another folder opened, a second Ctrl+Z, the Folder link's look while ticking, the right-click
target's menu, where Esc goes, Clear and Undo pressed by keys, a press on Undo putting the focus
back in the list, a double-click on Clear or Undo being one press, Select all's tooltip naming Esc
only where Esc unselects, a renamed row coming back with Undo, the footer's tag, Clear and Undo line
in a narrow footer, the list as a grid (its role, name, rows, cells, the cursor row named and drawn
even far out of view, an empty folder's words as its description), the live region's words after a
tick, a drop, an Undo and a filter and the region left alone when nothing changed (an arrow, the
folder again, a word that hides no pick, Back), the footer with picks hidden, Select all greyed at
All servers' top, Back's scroll and its flag for every row of a long list picked (a shorter list's
keys), Esc out of search results giving the folder's scroll and picks back, also for a search started
from the words typed, and timings on 10,000 rows), and
timing budgets for 10,000 and 177,191 files. It stubs what the host would send and records what the
page sends back.

`run_page_test.ps1` copies the page into a scratch folder with `test.js` loaded after `app.js`
(and the Content-Security-Policy meta removed: its `script-src 'self'` does not cover a `file://`
page), with the save-to rules' case table `tests/saveto-cases.json` before `test.js` as
`saveto-cases.js`, a script that sets `window.SAVETO_CASES` (a `file://` page can't fetch a file;
`test_saveto.cpp` reads the same table), and Browse's selection table `selection-cases.json` the
same way (`selection-cases.js`, `window.SELECTION_CASES`), opens it in a headless Microsoft Edge
with a profile of its own on a free DevTools port, and waits for the results. Then it replays every
row of the selection table that has a press or a key with real input (`Input.dispatchMouseEvent`:
Chromium's own hit testing, focus and click counts; `Input.dispatchKeyEvent` for the keys, to the
focused element; a change of the list is the page's own call) through test.js's `selTest` (set a
row up, work out each step when its turn comes, read the result), checks the hover ring and a key
after Select all's strip the same way, reads Browse's list from the accessibility tree Edge builds
(`Accessibility.getPartialAXTree`, `Accessibility.queryAXTree`: the grid, its selected rows, the
live region's words, an empty folder's description), checks the footer at 744 px with picks hidden
(`Emulation.setDeviceMetricsOverride`: Download and its count inside), and counts those lines with
test.js's. It
closes that Edge and prints the failures, the `INFO` lines and one summary line. Nothing is built.

## Run

```powershell
pwsh -File tests/page/run_page_test.ps1           # from anywhere; paths are the script's own
ctest --preset clang-cl-debug -L page             # the same through CTest (a configured build)
```

- `-Work <folder>`: the scratch folder, kept afterwards. Default: a new folder in the temp folder,
  removed afterwards.
- `-Keep`: keep that default folder: the page and two screenshots of the final state,
  `shot-1250.png` and `shot-716.png` (taken whenever the folder is kept).
- `-Full`: print every check, not only the failures and the `INFO` lines.
- `-Edge <path>`: the `msedge.exe` to use.

Exit code: 0 every check passed; 1 a check failed, `test.js` threw or gave no result within
180 s; 77 skipped, Edge not found. CTest reports 77 as skipped (`ctest -L page -V` shows why), and
`ctest -LE page` runs everything else. CI runs the script directly in the clang-cl job, after the
unit tests, so a runner without Edge fails there.

## Needs

- **Microsoft Edge**: `msedge.exe` under `Microsoft\Edge\Application` in Program Files (x86) or
  Program Files, or registered under App Paths. The WebView2 Runtime alone is not enough.
- **PowerShell 7** (`pwsh`). CTest looks for it when the build is configured and skips the test
  without it.

## Adding checks

`check(name, got, want)` compares JSON forms. When `test.js` is done it writes a
`<pre id="test-out">`: the first line `ALL PASS (0)` or `FAILED (<count>)`, then a `PASS`, `FAIL`,
`INFO` or `EXCEPTION` line per entry. The page's functions are globals of `app.js`, so `test.js`
calls them directly.
