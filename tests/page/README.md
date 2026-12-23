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
narrow head, the countdown over an open dialog with its keys, init's countdown, Keep the PC awake,
Settings → Transfers' Countdown before grab acts: a number saved on Enter or leaving its box, 10 to
300 s, refusals, Esc, the host's answer, init's value, the countdown's words at 10 s and 5 minutes, Find),
When done per download (the rows' When done submenu for one row and several: its checks for all,
some or none, one setAfter per change, Move to… through the folder picker, Don't move, its keys and
pointer; the row's tooltip line; a Move's words, bar, buttons and message rows on a finished download;
the head's counts, the filter and sort; the move's question in the existing-file dialog; afterSet),
a server that can't be reached (the hint and the Details line under its words, in the banners, under a
field and on its card), one being reached (the head's Connecting to… and Still waiting for… with its seconds
and the address being tried, Cancel, the keys that cross it on the way, Save again after it),
a changed host key (its line on every card at the address and behind it, Host key… and what it says, the
dialog's words, keys one under the other, Cancel first, Copy fingerprints; the same key on Add asking nothing),
the login before a server is saved (each failure under its field, or beside Save, in the middle of the view, with the
block warning and what a screen reader is told; only the form's own area scrolling, long words wrapping; both passwords kept through failures and Cancel, emptied when the form is left, saved or the window
hidden; Save anyway and Try again going and coming back with the login's fields; the question's Yes sending the form
again; late answers of a closed form; again with real typing, Enter, Enter held, clicks and double-clicks),
the message strips' × (the banners over Browse and Settings, the update banner, the import notice:
the button, keys and pointer (a press keeps the keys where they were), where the keys go on, shown again by the next message, the update banner's buttons kept across queue changes),
Browse's selection (SELECTION.md 3.16: the behaviour table's rows in `selection-cases.json`, presses,
keys and the list's changes (words typed, a filter, a sort, the folder or results again, a search,
Back and Forward, the viewer, New folder, Rename), each set up, pressed at its named point or keyed
with synthetic events, in a folder and again in search results, and read back: the picks, the
ticking state, the rows and boxes drawn picked and their aria-selected, the list's ticking class and the footer's tag, the footer's
count and its " · 2 more hidden", Download's word, what a drop keeps for Undo and the footer's
"3 unselected · Undo" line, the messages that open, download or stop a search, the viewer, the open
menu and the right-click target's outline, a cut held, the results closed, Select all's box (greyed
at All servers' top), and that every press was on the list, its header or the button it names and
every key in the list or a menu, dialog or viewer it opened;
then the tick strip's size and place, the ticking state's look (the footer's tag, no outline on any box), the footer's tag and Clear kept whole when the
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
from the words typed, and timings on 10,000 rows), the Downloads table's selection (SELECTION.md 3.11,
the same table's D rows: a table of ten downloads and a folder's five files, each row set up, pressed
at its named point (a row's name, the blank part under the rows, the scroll bar, the head's Undo) or
keyed, and read back: the rows selected, drawn so and aria-selected, what Ctrl+Z would bring back, the
head's "3 unselected · Undo" in the summary's place, the messages that open a file or stop a search,
the cursor, Settings, a menu, the focus; a press on the blank part and Esc unselecting with the note,
Ctrl+Z after a click, an arrow, a right-click, Ctrl+A or a pick at another level replacing the
selection (no note), Ctrl+Shift+click adding a range, a double-click opening a finished file keeping
the selection, Esc going on to the window with one row or none, the scroll bar, the middle button and
Ctrl or Shift on the blank part changing nothing, Ctrl+Esc and Ctrl+Shift+Z doing nothing there, a
blank press taking the focus from Browse, a second press alone or after a key opening nothing, a
Ctrl+click after the anchor's row went, the Show filter's rows and rows gone from the queue not coming
back (a folder's files too); then the note's words, title and 8 s and the summary back after them,
where Esc goes, the Undo pressed by keys, from a button or a field and by a double-click, a held
Ctrl+Z, a later note, a click's drop taking an older note away, a folder listed anew, the menu after
an Undo, the note in a narrow head and its dot's spacing, and Ctrl+Z and Ctrl+A by the key's place
with a non-Latin layout in both lists), drag to tick (SELECTION.md 3.12, the same table's G rows: a
press held on a row's tick strip (or on a name, a server row, the header or a Downloads row, which
don't drag), moved with the button held in 4 px steps to a row, a few px, or past the list's top or
bottom edge, the list's own auto-scroll stepped by hand or waited for, Esc or another key while it is
held, then released, and read back as the other rows are, also that no drag is left going; then the
auto-scroll's timer recorded and stepped by hand and its step by the distance into the edge, the live
region's one message after a drag and the footer catching up while it pauses, the wheel and a new
list while dragging (the same folder listed again keeps an unticking drag's drop and Esc; a new folder
has nothing to undo), a release the page never saw, the pointer taken (pointercancel, the capture
lost, the window left), keys and a right press while dragging or while a press is only held, a pen's
press (never a drag), and a drag over 10,000 rows within half a frame a step), the keyboard's place
(the cursor row's bar and frame) in both lists shown only while the keys are in use (an arrow, a Tab
into the list or a key in the search box shows it; a press on a row, the blank part, the header or
the search box hides it; Ctrl or Shift held for a click, Esc, a volume key and a Win+ key don't show
it), a new list with nothing picked (the same table's N rows: a folder opened by a double-click,
Enter, a crumb, an address, Back, a search or All servers' top has nothing picked and Download
greyed; Up and a result's folder still pick the row they name; the first ↓ or ↑ picks the cursor row
itself, after a blank click the row past it; Enter does nothing; no mark on the first row until a
key, a Tab into the list frames it; type-ahead's first letter can match the first row; a sort puts
the cursor on the new first row), and
timing budgets for 10,000 and 177,191 files. It stubs what the host would send and records what the
page sends back.

`run_page_test.ps1` copies the page into a scratch folder with `test.js` loaded after `app.js`
(and the Content-Security-Policy meta removed: its `script-src 'self'` does not cover a `file://`
page), with the save-to rules' case table `tests/saveto-cases.json` before `test.js` as
`saveto-cases.js`, a script that sets `window.SAVETO_CASES` (a `file://` page can't fetch a file;
`test_saveto.cpp` reads the same table), and Browse's selection table `selection-cases.json` the
same way (`selection-cases.js`, `window.SELECTION_CASES`), opens it in a headless Microsoft Edge
with a profile of its own on a free DevTools port, and waits for the results. Then it replays every
row of the selection table (Browse's and the Downloads table's) that has a press or a key with real
input (`Input.dispatchMouseEvent`: Chromium's own hit testing, focus and click counts;
`Input.dispatchKeyEvent` for the keys, to the
focused element; a drag's moves with the left button held in 4 px steps, sent at once, as Chromium
hands a quick hand's moves to the page a frame at a time, and its auto-scroll waited for; a change
of the list is the page's own call) through test.js's `selTest` (set a
row up, work out each step when its turn comes, read the result), checks the hover ring (on the strip's box in Explorer's state, none on any box while ticking), a key
after Select all's strip and the keyboard's place in both lists (real presses and keys, a real Tab
moving the focus, Ctrl or Shift held around a click) the same way, that a real drag holds the
pointer on the list while it goes on above the window and ends with the release there (no browser drag, no text selected, no drop
overlay in the whole pass), reads Browse's list from the accessibility tree Edge builds
(`Accessibility.getPartialAXTree`, `Accessibility.queryAXTree`: the grid, its selected rows, the
live region's words, an empty folder's description), checks the footer at 744 px with picks hidden
(`Emulation.setDeviceMetricsOverride`: Download and its count inside), then Settings → Transfers'
countdown box (test.js's `cdTest`: a real click in it, Ctrl+A and the digits as keys, Enter, a real
click beside it, Esc, Find a setting typed and Enter), and counts those lines with test.js's. It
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
