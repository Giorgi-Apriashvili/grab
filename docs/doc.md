# grab documentation

This is grab's full documentation; [README.md](../README.md) is the short introduction.

## Contents

- [How it works](#how-it-works)
- [Requirements](#requirements)
- [Build](#build)
- [Install](#install)
  - [From a release (Windows)](#from-a-release-windows)
  - [Updating](#updating)
  - [From source](#from-source)
- [GUI](#gui)
  - [Selecting rows](#selecting-rows)
  - [Quick access](#quick-access)
  - [Save-to rules](#save-to-rules)
  - [Changing files on the server](#changing-files-on-the-server)
  - [When done](#when-done)
  - [When the queue ends](#when-the-queue-ends)
  - [Settings](#settings)
- [Configure](#configure)
  - [Servers](#servers)
    - [Through a proxy](#through-a-proxy)
    - [Through a jump host](#through-a-jump-host)
    - [Coming from an earlier grab](#coming-from-an-earlier-grab)
    - [Going back to 0.20](#going-back-to-020)
    - [Going back to 0.19](#going-back-to-019)
  - [grab.conf](#grabconf)
    - [Servers grab won't connect to](#servers-grab-wont-connect-to)
    - [Notes about settings](#notes-about-settings)
    - [Environment](#environment)
- [Usage](#usage)
- [Uploading](#uploading)
  - [In the window](#in-the-window)
  - [The command](#the-command)
- [Lookup methods](#lookup-methods)
- [File lists](#file-lists)
- [Connections](#connections)
- [Logging](#logging)
- [Layout](#layout)
- [Releasing](#releasing)
- [Third-party software](#third-party-software)
- [License](#license)

## How it works

```
grab -f releases E:\Backup
  ├─ 1. parse args      mode=folder, target="releases", dest="E:\Backup"
  ├─ 2. load config     grab.conf  ->  the server (host, port, user, login), where to search;
  │                     its password or key passphrase from grab's encrypted store
  ├─ 3. resolve remote  the server's saved file list, or over one SSH connection:
  │                     find -L ROOTS -maxdepth N -iname '*releases*' ... where the server has
  │                     GNU find, else its folders listed over SFTP (see Lookup methods)
  │                     0 hits -> exit 3   1 hit -> go   N hits -> numbered pick, several allowed
  ├─ 4. download        file:   byte ranges over up to 14 connections, each asking for exactly
  │                             its bytes (255 KiB reads, up to 64 in flight per connection),
  │                             into movie.mkv.grabpart (progress in movie.mkv.grabpart.json);
  │                             renamed when complete
  │                     folder: listed once over SFTP; files of 2 MiB and more as above, as many
  │                             at a time as At once; smaller ones beside them on every free
  │                             connection, many at a time
  └─ 5. progress        one live line; Ctrl+C stops and keeps the partial files for next time
```

All of it goes through grab's own SSH client (libssh2 and OpenSSL, built in), which logs in once
per connection and keeps the connections open between files, searches and downloads. Logging in
never prompts: grab uses the keys in ssh-agent, or the password or key passphrase from its
encrypted store (see [Servers](#servers)). It connects to each server directly, through the
SOCKS5 or HTTP proxy set for that server, or through another of your servers as its jump host,
and never around them (see [Through a proxy](#through-a-proxy) and
[Through a jump host](#through-a-jump-host)). ProxyCommand and ssh commands aren't supported; a
server whose settings send it through an ssh command, or set a proxy where grab doesn't take one
(an rclone flag or variable), isn't connected to at all (see
[Servers grab won't connect to](#servers-grab-wont-connect-to)).

grab 0.19 and before ran [rclone](https://rclone.org) and ssh.exe for all of this; 0.20 kept
rclone as a fallback, and 0.21 has neither. Measured on a Storage Box sub-account: a 3.6 MiB file
4.9 s through grab's client against 10.9 s through rclone, a 3-file folder 7.3 s against 10.5 s,
its file list 3.5 s against 9.6 s.

## Requirements

- Windows 10/11. Nothing else to install: grab's SSH client is built in, and servers are set up
  with `grab server add` (or Settings in the window). Neither rclone nor ssh.exe is needed, and
  you never run `rclone config`.
- The window needs the Microsoft Edge WebView2 Runtime, which ships with Windows 11 and current
  Windows 10. The `grab` command works without it.

## Build

Toolchain: CMake ≥ 3.28, Ninja, and either LLVM clang-cl (default presets) or MSVC, plus
vcpkg for OpenSSL on Windows: the "vcpkg package manager" component of Visual Studio (found on
its own), or any vcpkg checkout named by `VCPKG_ROOT`. The first configure builds OpenSSL
(a few minutes); vcpkg keeps it in its cache for every later build. A build folder configured
before vcpkg was needed must be configured once with `--fresh`.

```powershell
cmake --preset clang-cl-debug
cmake --build --preset clang-cl-debug
ctest --preset clang-cl-debug --output-on-failure
# binary: build\clang-cl-debug\grab.exe   (release: clang-cl-release)
```

The tests compare grab with rclone 1.75.1, which the configure downloads (checksum-verified)
into `build\<preset>\test-tools` for them alone; it is never installed or packed. Configured
with `-DGRAB_TEST_TOOLS=OFF`, the build leaves it out and those tests are skipped.

The window's page logic (the Downloads table) has tests of its own in `tests/page`: they open the
page in a headless Microsoft Edge with PowerShell 7 and build nothing
(`pwsh -File tests/page/run_page_test.ps1`, or `ctest --preset clang-cl-debug -L page`; `-LE page`
leaves them out). CTest skips them when Edge or pwsh is missing; see
[tests/page/README.md](../tests/page/README.md).

For a quicker local run, `pwsh -File tests/run_shards.ps1` runs `build\clang-cl-debug`'s
`grab_tests.exe` as 16 processes at once (about 35 s instead of 8 minutes; `-Exe` names another
build's, `-Shards` another count, and doctest filters such as `'-tc=*proxy*'` are passed on), each
with an APPDATA, LOCALAPPDATA and TEMP of its own, and the cases in the same order as a serial run.
It fails when a case fails, a process crashes or hangs (`-Timeout`, in minutes: 5 with 4 processes
or more, else 15), or the cases run don't add up to the suite, and it keeps each case's time next
to the exe to balance the next run. A case that can't share the machine goes in the doctest
suite `serial` (`* doctest::test_suite("serial")`, saying why), which runs alone afterwards. It won't
run with `GRAB_TEST_*` set: the live cases log in to real servers. CI still runs the suite whole.

In VS Code the CMake Tools extension picks up `CMakePresets.json`; clangd reads
`build/clang-cl-debug/compile_commands.json`; `launch.json` has a CodeLLDB dry-run config.

## Install

### From a release (Windows)

Download from the [Releases page](https://github.com/Giorgi-Apriashvili/grab/releases):

- `grab-x.y.z-windows-x64-setup.exe`: per-user installer, no admin rights.
  - Installs `grab.exe` and the `grab-gui.exe` window in `%USERPROFILE%\programs\grab\bin`, and
    adds that folder to your user PATH.
  - Adds a **grab** Start-menu entry (and optionally a desktop shortcut) for the window.
  - Writes a starter config to `%APPDATA%\grab\grab.conf` if you don't have one.
  - Registers an uninstaller (Settings → Apps) that removes the files, shortcuts, PATH entry
    and the window's browser cache, but keeps your config and servers.
  - If the Microsoft Edge WebView2 Runtime is missing, which is rare, the last page says so
    and gives the download link. The `grab` command works without it.
- `grab-x.y.z-windows-x64.zip`: the same programs without an installer. Unpack it anywhere,
  keeping the two `.exe` files together. Then start `grab-gui.exe` and add a server in
  Settings, or run `grab server add`.

The installer is not code-signed, so SmartScreen shows "Windows protected your PC" the first
time; choose "More info → Run anyway". The exe links the C runtime statically and has no other
dependencies.

### Updating

```powershell
grab update --check   # is a newer release out?
grab update           # download, verify and install it over this copy
```

`grab update` reads the latest GitHub release and, when it is newer, downloads the matching
asset and checks it against the release's `SHA256SUMS.txt`. It refuses anything that doesn't
match. Nothing is changed before that check passes. When GitHub fails a request (a 5xx answer, a
timeout, a dropped connection), `grab update` says so and tries again a few times, seconds apart,
each time at a fresh URL that GitHub's cache hasn't seen, and then downloads the file through
GitHub's API instead; when nothing gets through, the error says what GitHub answered and where to
download the release by hand. A copy installed with the setup exe is
upgraded by running the new installer silently, so Add/Remove Programs shows the new version.
An open grab window of that copy is closed by `grab update` itself before the installer runs:
the window saves its downloads first, and running ones stop with their partial files kept and go
on by themselves in the new version. Afterwards `grab update` opens the window again, also when
the installer failed (then it is the version you had). It opens it as the window was: run from an
administrator console while the window wasn't, `grab update` opens it without administrator
rights, or, when it can't, asks you to open grab from the Start menu. A portable or `cmake --install` copy has
its programs (`grab.exe`, `grab-gui.exe`) swapped in place. The replaced files are left as
`grab.exe.old` and `grab-gui.exe.old` and removed the next time grab or its window starts. It
uses the `curl.exe` and `tar.exe` that ship with Windows 10 and later. Versions before 0.2.0 have
no `update` command; install 0.2.0 once from the Releases page.

One `grab update` runs at a time for a copy of grab; a second one says so and stops. What the last
update did is kept in `%LOCALAPPDATA%\grab\last-update.json`, with what it printed in
`last-update.log` beside it. When it failed, the window says "Update failed: …" the next time it
opens, until you close that banner, and `grab update` repeats it before it tries again (only the
copy whose update failed shows it, and a `grab update` that then finds nothing newer forgets it,
the release having been withdrawn). When the
installer itself failed, its log is `%TEMP%\grab-setup-<version>.log`, named in the message.

The window offers the same update: see [GUI](#gui) → Updates.

From 0.20 to 0.21: 0.20's own `grab update` runs the 0.21 installer, and only that installer's
side of the update could change. 0.20 left closing the window to the installer, which gave up and
cancelled the update when the window took long to close (a server login that hung, for instance):
the window closed and nothing was installed. The 0.21 installer ends such a window instead after
about 30 seconds, and opens it again if the install fails anyway. From 0.21 on, `grab update`
closes and reopens the window itself, and the window ends within seconds when asked.

grab 0.20 and before shipped `rclone.exe` beside `grab.exe`. 0.21 removes that copy once, right
after the update to it: at the first start after the update has finished in that folder (and the
installer while it installs, when nothing of the old version still runs). A copy that is running
then is renamed to `rclone.exe.grab-old` and deleted at a later start. It goes by the file's exact
size and SHA-256: only rclone 1.75.1 exactly as grab shipped it is removed; any other
`rclone.exe` stays. Once it is done in a folder, grab remembers that (in
`%LOCALAPPDATA%\grab\old-rclone`) and never looks again: an `rclone.exe` you put there later,
even that same 1.75.1 build, is never touched. The first start of 0.21 in a folder also removes
an `rclone.exe` of exactly that build that was already there before grab, so keep your own rclone
in another folder. Going back to 0.20.1 and updating again: the
installer removes the rclone.exe 0.20.1 brought back once more; in a portable copy it stays, so
delete it yourself. Since the installer put grab's folder on your PATH, `rclone` in a terminal ran
grab's copy: if you used it, install rclone yourself, preferably in another folder on your PATH.
A folder download 0.20 ran through rclone and that was cut short may have left `*.partial` files
in its folder; they can be deleted.

Portable copies of 0.2.0: that version's updater replaces only `grab.exe`. Afterwards grab
notices that `grab-gui.exe` is missing and says so. Running `grab update` once more adds it,
even when the version is already current.

### From source

```powershell
cmake --install build\clang-cl-release
```

This puts `grab.exe` and `grab-gui.exe` in `%USERPROFILE%\programs\grab\bin` (no admin rights
needed) and adds that directory to your user PATH, so `grab` works from any terminal opened afterwards.
The PATH step is idempotent and keeps existing `%VAR%` entries intact; skip it with
`-DGRAB_INSTALL_ADD_TO_PATH=OFF` at configure time, or install elsewhere with
`cmake --install build\clang-cl-release --prefix D:\tools\grab`. In VS Code, the task
"Install grab (Release)" (Terminal → Run Task) builds Release and installs it in one go,
whatever preset is active; "CMake: Install" from the Command Palette installs the active
preset's build instead. The Windows presets link the C runtime statically, so the
installed exe has no VC redistributable dependency.

## GUI

`grab-gui.exe` (the **grab** Start-menu entry) is a window over the same engine, laid out like
Explorer: pick a server, click through its folders or search them, select rows (click,
Shift/Ctrl-click, their boxes, arrows, Ctrl+A), choose where to save, and follow the download
queue with live progress. It reads the same grab.conf and remembers the last server, the Save-to
folder per server (and All servers' own), the rows' sort, the window's place and size, the height Downloads
takes and the Downloads table's sort and column widths in `%APPDATA%\grab\gui.json`. Should that file ever be damaged, the window starts with the
defaults, keeps the old file as `gui.json.bad-<date>-<time>` and says so; the command line,
which follows Verify downloads and the speed schedule from it, says so too and goes on without
them.

- **The window** first opens at 1280×860 (at 100% scale) in the middle of the main screen, at
  most 92% of its free area each way, and afterwards where you left it; it can't be made
  smaller than 760×600 (or the screen's work area, if smaller). A window an earlier grab saved
  smaller (its default was 1100×720) grows once to the new size: width and height each on their
  own, never shrinking, staying on the screen, maximized kept. gui.json then notes `"layout": 2`, and it never grows again.
- **Resizing Browse and Downloads:** the list above (Browse, or Settings) and Downloads share
  the window's height. Drag the grip in the middle of the Downloads panel's top edge up or down,
  or the free space of the panel's title bar (around the title "Downloads", not its buttons or
  texts), as you'd drag a window by its title bar; a click there does nothing, and a
  double-click on either goes back to the default, Downloads taking 45%. With the keyboard, Tab
  to the grip (it comes just before the Downloads controls and the table), then ↑ / ↓ move it 16
  pixels, Page Up / Page Down a tenth of the height and Home / End to the ends; Enter goes back
  to the default.
  - It is kept in gui.json as Downloads' share of the height (`"split"`, 0.15 to 0.85), so it
    holds when the window is resized or maximized, and in Browse and Settings alike.
  - The list above keeps at least 4 rows, and Downloads its bar and room for 3 rows. In a small
    window with a banner showing, Downloads gives way first, down to room for 1 row.
  - Downloads takes its height from that share, not from its rows, so rows coming and going
    never move it. While the queue is empty, Downloads is hidden; it comes back where it was.
- **Folders:** the address bar shows where you are (`Box.Guest › movies › georgian.movies`),
  with ↑ (Backspace) to go up and ⟳ (or F5) to list the folder from the server again.
  - Folders open instantly from the server's saved file list (see [File lists](#file-lists)),
    with their date and item count. Folders deeper than the list (past `max_depth`) are listed
    from the server (one SFTP listing) and remembered while the window is open. To have every
    folder listed from the server as it opens, turn on "List each folder from the server when I
    open it" in Settings → Interface (see [Settings](#settings)).
  - **A folder the list shows empty is listed from the server** when it opens (one SFTP listing,
    about 0.3 s), since a folder your account can't read looks empty in the list too. The listing
    is remembered while the window is open, as deeper folders' are, so it reopens at once until a
    newer file list arrives. One that
    can't be listed then says "Main doesn't let you list downloads/private", and one that has
    gone says "Not found on Main: downloads/old", in place of the rows, with the address bar
    naming it. A typed path or a pin says the same words (see below), and the folder on screen
    stays. A folder that is really empty shows empty, "listed from the server".
    - While the server seems out of reach (its file list's last refresh failed, or such a listing
      couldn't reach it in the last minute), empty folders open from the list at once, as before,
      rather than wait on a connection.
  - Each start opens the server at its top; while the window is open, each server reopens
    where you left it. To keep a folder across starts, pin it (see [Quick access](#quick-access)).
  - **Type-ahead**, as in Explorer: with the list focused, typing a name's first letters selects
    it ("mob" finds `MobLand…`; while you select several by their boxes, it only goes there); the
    same letter again steps through the names starting with it, and a pause of a second starts
    over. What you typed shows at the bottom of the list, red when no name starts with it.
  - **A click on the list's blank part** (below the rows) unselects everything, as in Explorer,
    while the keyboard keeps its place; two or more come back with Undo (see
    [Selecting rows](#selecting-rows)).
  - **Back and Forward**, as in Explorer: the mouse's side buttons, Alt+← and Alt+→, or the ←
    and → buttons (hovering names where they go). Back returns to the folder before, with the
    rows selected as you left them (or nothing selected, if you left it so), the same cursor and
    the same scroll; with search results showing, it closes them first.
    One history covers every server while the window is open: going back to another server's
    folder switches the server picker too. It keeps up to 50 folders.
  - **The address bar takes a typed path.** Click its empty part or the current folder, or
    press Ctrl+L, Alt+D or F4, then type or paste a path and press Enter; Esc cancels.
    - You can type `downloads/tv`, `/etc/ssh`, `~` or `~/movies`. `Box.Guest:movies` opens
      another server, and in All servers the address always starts with the server.
    - The path can be anywhere the server lets you list, not only inside the searched folders.
      Such folders are listed live, and the address bar shows them from `/`.
    - A file's path (from Copy path, say) opens its folder with the file picked.
    - A path that doesn't open says why under the field, which stays open with what you typed
      to correct it: "Not found on Main: downloads/tvv", "Main doesn't let you list /root", or
      the server's own error. The folder on screen stays as it was. Once the field closes (Esc,
      or a click elsewhere), the message moves to the status bar, where it stays until Browse
      goes somewhere; typing in the field, or opening it again, clears it.
    - When the field opens, Quick access's pins come first in its list, under "Quick access"
      (see [Quick access](#quick-access)); with pins listed, the first Esc closes the list and the
      second the field.
    - While you type, a list suggests the folders that start with what you typed, below up to 5
      pins whose name or path holds it. ↑/↓ pick one, and the field shows it; Enter opens it (a
      pin as it was pinned). Tab completes the one picked, or else the first folder, and adds `/`
      to go on into it. The suggestions come from the file list and from folders already opened,
      so they never wait on the server.
- **Selecting rows:** a folder opens with nothing selected (Download greyed) until you click a row
  or press ↓; a click selects a row, Ctrl+click adds one and Shift+click a range, as in Explorer. To
  pick several, click their boxes (anywhere in a row's left part counts, or drag along them): from
  then on a click anywhere on a row adds it or takes it out, so a click that misses a box never
  drops the others. Two or more rows unselected at once, by a click, a key or Esc, come back with
  the footer's Undo or Ctrl+Z. All of it is in [Selecting rows](#selecting-rows).
- **Quick access** (pinned folders): the folders you go back to, kept for each server across
  restarts. The button between ↑ and the address bar lists the server's pins; Ctrl+D pins the
  open folder, Alt+1 to Alt+9 open the first nine, and the right-click menus of folders and
  crumbs pin and unpin. All of it is in [Quick access](#quick-access).
- **Save-to rules:** a server folder whose downloads always go to one folder on this PC
  (downloads/tv on Main → E:\Series), the server's folders below it following under it. Right-click
  the folder for **Always save tv to…**, or list them in Settings → Transfers; the Save to field
  then shows where the selection goes, with a "Rule" tag. All of it is in
  [Save-to rules](#save-to-rules).
- **Search** (the box beside the address bar):
  - Typing filters the folder at once. Enter searches the folder and every folder below it,
    folders and files together; at a server's top that is the whole server. The address bar
    then ends with "Search results for …", and Esc or ✕ goes back to the folder as it was, its
    selection too (or stops a search still running). With several results selected, Esc in the
    list unselects them first.
  - **Exact** (in the box) matches the whole name, case-sensitive. It stays on until you turn
    it off, and results on screen are searched again when you switch it.
  - Results come from the saved file lists, so they appear at once, with "from the file list,
    3 min old" at the bottom. A list older than 15 minutes is refreshed in the background, and
    the results update when the new list arrives; the selection is kept. "Refresh" fetches it
    at once. A server without a list yet is searched live the first time while its list is
    built, and so is a folder deeper than the list.
  - A click on a result's Folder column opens its folder with the result selected. While you
    select several by their boxes, or with Ctrl or Shift held, it is part of the row instead, and
    Open folder location in the right-click menu opens it (see [Selecting rows](#selecting-rows)).
  - **Filters** (in the box) show only some file types and sizes, in search results and in the
    open folder, at once:
    - Types, several at a time: Folders, Video, Audio, Images, Text, Documents, Archives,
      Programs, Disc images, Other (the kinds the icons show).
    - Size: at least and at most (`700M`, `1.5G`, `20 GiB`; a bare number is MiB), or one of
      the presets (under 100 MiB, 100 MiB – 1 GiB, 1 – 10 GiB, over 10 GiB). A file whose size
      isn't known is hidden while a size is set.
    - Folders show with Folders, or when no type is picked; in an open folder its folders always
      show, so you can keep going.
    - A strip above the list says what's on: "Showing 12 of 340 · video · at least 1.0 GiB ·
      Clear filters". Select all and Download take what's shown; selected rows a filter hides
      stay selected ("· 2 more hidden" in the footer) and show again, still selected, once it is
      cleared (see [Selecting rows](#selecting-rows)). Filters last while the window is open.
  - **Recent searches:** click into the empty search box, or press ↓ there, for the last 20
    searches with where they ran and their filters. Click or Enter runs one again there (that
    server and folder, Exact and the filters); × removes one, "Clear history" all of them. They
    are kept in `%APPDATA%\grab\recent`, encrypted for your Windows account (DPAPI) like the
    file lists. A file that can't be read is kept as `recent.bad-<date>-<time>`, and the list
    starts empty.
- **All servers** (at the top of the server picker) starts with one folder per server, and a
  search there covers every server's list at once. Results show their server, and Download
  sends each pick to its own server, into All servers' own Save-to folder, or by its server's
  save-to rules into a folder of their own. Two picks with the same name aren't downloaded into
  one folder. A server used only as a jump host isn't in the picker or
  All servers (see [Through a jump host](#through-a-jump-host)).
- **File icons:** each file shows its type by icon and colour: video, audio, image, text
  (`.nfo`, subtitles, logs), PDF and other documents (e-books, Office), archives (including split
  parts like `.r00` and `.001`), programs (`.exe`, `.msi`, scripts) and disc images (`.iso`,
  `.vhdx`); anything else gets a plain file icon. The Downloads list shows them too.
- **Modified and sorting:** every row shows when the file or folder was last modified
  (`2026-10-16 14:32`, your local time, or in Windows' own format when Settings → Interface says
  so; hovering adds the seconds and the age). A folder's date
  is its own, as file managers show it: it changes when something directly inside it is added,
  removed or renamed.
  - Click Name, Size or Modified to sort: the first click gives A→Z, largest first or newest
    first, the second reverses it, the third goes back to the default order (folders first A→Z
    in a folder, best match for search results). An arrow marks the sorted column; Tab to a
    header and press Enter or Space from the keyboard.
  - Folders stay above files when sorting by name or date, and rows without a size or date go
    last. The selection stays on the same items.
  - Folders have no size (a folder's total isn't known without listing everything inside it).
    Size sorts the files, and the folders follow them in the order you had before: sort by
    Modified, then Size, and the files go largest first with the folders after them, newest
    first.
  - The sort stays, across searches, folders and restarts, until you change it.
- **The status bar shows what grab is doing** whenever something takes a while, with a loading
  bar: "Listing movies on Box.Guest… 12 items so far", "Searching Main with find… 37 found so
  far", "Preparing S04E07.mkv: 18 of 38 MiB", "Loading cover.jpg: 3.2 of 8.0 MiB",
  "Refreshing Box.Guest's file list: 3,100 of ~4,925 entries".
  - The bar shows real progress where grab can count (bytes, entries against the last list,
    servers searched); otherwise it fills over how long the same step took last time on that
    server (remembered in gui.json), creeping on near the end until it's done. A shimmer runs
    along it and the seconds count up, so it never looks stuck.
  - Background work (list refreshes, the update check) shows greyed, only while nothing you're
    waiting on runs. With several at once, "+2" lists the others; hovering also shows the exact
    command running.
  - Instant things (folders from the file list, list searches) show nothing.
- **Previews: double-click or Space opens a file, as in Explorer.**
  - **Videos and audio** play in the program Windows uses for them (VLC, MPC-HC, mpv...),
    streamed from the server, with seeking and the subtitles inside the file.
    - **Warm start:** what a player reads while it opens a file (its start up to the first
      video plus 8 MiB, and its last 4 MiB) is fetched first, and the player starts once it is
      in: it then opens at once (MPC-HC gives up after ~10 s on a file that comes slowly). The
      status bar shows "Preparing <name>: 18 of 38 MiB". An anime release with 28 MB of
      subtitle fonts before its first frame shows it about 3 s after the double-click from a
      fast server (9–15 s when rclone served it, up to grab 0.19).
    - Every byte comes over grab's own SSH connections to the server. The player gets grab's own
      address (a small
      server on this PC only: 127.0.0.1, a random port and secret path); grab reads ahead of
      what the player reads (32 MiB on a Storage Box, 16 MiB elsewhere) and keeps up to 192 MiB
      of a file in memory, two files at most once nothing plays them, freed five minutes after
      their last read.
    - **Connections:** Play takes up to 8 of a Storage Box's connections (2 elsewhere) for the
      whole video, paused too, ahead of downloads: downloads from that server step aside for
      it (it gets fewer beside several of them) and get them back 10 s after the player stops
      reading. When downloads or uploads hold every connection to the server, Play's start, or
      a seek after Play gave its connections back, doesn't wait for them: one of them steps
      aside at its next reply, even one on a single connection, and gets its connection back
      first. While nothing else uses that server, Play keeps them until it frees the file
      (five minutes), so a seek after a pause needs no new login. Two of them stay idle for a
      seek on a Storage Box (one elsewhere; fewer when Play has only a few). While Play fetches the start or a seek, the downloads from that server
      keep as few requests on their way as Play does, so they don't hold its bytes back; a
      download that steps aside with little on its way hands its connection to Play, no login
      needed. On a Storage Box its logins go 8 at once.
    - A seek outside what's in memory gets its first 4 MiB in small pieces over every idle
      connection at once: 0.4–0.7 s on a fast server, longer on a Storage Box, whose
      connections give 1–2.5 MB/s each.
    - When grab can't log in (a key not in ssh-agent, a host key not trusted yet) Play says why
      ("Can't play <name>: ..."); a file that gets no bytes for 30 s stops with the reason.
      grab.log's `play` lines say what went wrong (see [Logging](#logging)).
    - A Store app as the default player (Films & TV) can't open a stream; grab says so.
  - **Images, text files and PDFs** open in a viewer over the list: ←/→ go through the list's
    others (fetched ahead), Esc or Space closes, and Download saves the one shown.
    - Images fit the window; a click shows full size, zoomed on the spot clicked. Zoomed in, drag with any mouse button to move around; a click goes back. jpg, png, gif, webp, avif, bmp, ico, svg.
    - Text (.nfo, .txt, .srt, .log, .md, .json and more) shows its first MiB; .nfo files use
      the DOS code page, so their ASCII art lines up.
    - PDFs use the browser engine's built-in viewer (up to 128 MiB). A link inside one opens
      in your browser only after grab asks, showing the site it really goes to; nothing from a
      preview can replace grab's window.
    - Nothing is written to disk: previews go from the stream to the window in memory.
    - They come over grab's own SSH connections: one connection of the server's budget, kept a minute after the last preview, plus free ones
      for a big image or PDF. Moving on cancels the one still loading. A login that fails is
      tried again only after Test, Trust or a save in Settings, a Retry in Downloads or ⟳ in Browse
      (or 30 s, when it may pass by itself), so flipping through images never hammers a server that refuses you.
  - Previews and Play open the file by its path: no folder on the way needs to be listable (a
    Storage Box's `/` isn't).
  - Double-click on any other file still downloads it; Enter and the Download button always
    download. Right-click has Play or Preview first; Ctrl+Space selects or unselects a row by its
    box (see [Selecting rows](#selecting-rows)).
- **Download** takes any mix of folders and files. Each pick goes to its server's Save-to folder,
  the field in Browse's footer ("Choose…" picks it), or by a save-to rule to a folder of its own
  (see [Save-to rules](#save-to-rules)); the field shows where the selection goes.
  - **Free space is checked first,** on each drive the picks go to. What the selection still
    needs there (files less what's already there, folders as the file list holds them), plus what
    the downloads already queued for that drive still need, is compared with its free space. If it
    won't fit, a dialog says so before anything is queued: "Not enough space on E:", with the
    numbers, and Download anyway or Cancel. Picks going to several drives get a line for each one
    short of space ("Not enough space on C: and E:"), and Download anyway goes past them all.
  - **A folder that can't be used refuses the Download:** when a folder it goes to (a rule's,
    Save to or Download to…) is on a drive that isn't there (an unplugged E:, a letter no longer
    mapped), on a share that doesn't answer, or is a file, nothing is queued, and the banner says
    why: "E: isn't there, so nothing was queued: Save to is E:\Downloads. Plug the drive in, or
    choose another folder." A missing folder on a drive that is there is made when the download
    starts.
  - A folder deeper than the file list is checked once it's listed, before anything is fetched:
    if it can't fit, it waits paused with the reason. Resume goes ahead (after freeing space,
    or anyway).
  - **Server names become safe Windows names,** the way rclone writes them, so nothing lands
    outside the folder it goes to, whatever a file is called on the server (`..\x`, `C:\x`,
    `\\host\share\x`). `\ : * ? " < > |` become look-alikes (`＼ ： ＊ ？ ＂ ＜ ＞ ｜`), control
    characters `␀`–`␟`, a trailing space or dot `␠` or `．`; a server name that already holds
    rclone's look-alikes keeps them as rclone does (`AC／DC`). Windows device names get an
    underscore (`CON_`, `nul_.txt`), and so do names shaped like 8.3 short names (`REPORT~1_.DOC`:
    on a drive that makes short names, `REPORT~1.DOC` could be your "Report for the board.docx").
    Bidi controls, which make a name read backwards (`invoice` + U+202E + `fdp.exe` shows as
    `invoiceexe.pdf`), are left out of the saved name (`invoicefdp.exe`) and show as `⟨U+202E⟩` in
    the window and its notifications. A folder like `Mission: Impossible (1996)` lands in one
    `Mission： Impossible (1996)`, also when the folder it goes to has such characters in its own
    name.
    Settings → Transfers can put one character of your choice (such as `_`) in place of the
    reserved and control characters instead, at a cost (see [Settings](#settings)).
  - **Names that are one on Windows** in a server folder (`README` and `readme`, folders `Docs`
    and `docs`) all arrive: the later file gets a number (`readme (2)`), which the download's
    file list and the command say. The same goes for a name spelled two ways in Unicode (`café`),
    which Windows keeps apart. Names with a line break arrive too (`report␊notes.txt`), and so do
    server names that aren't UTF-8 (an old Latin-1 name).
  - **Paths past 260 characters** (deep folders with long release names) work where Windows'
    long paths are on (the "Enable Win32 long paths" policy, or `LongPathsEnabled` in the
    registry; many PCs have it). Where they're off, a file whose path would be too long fails
    at once, saying so, instead of failing midway or being missed on the next run.
  - **A different file already there is never replaced without asking.** When a file of the
    download is already where it goes with another size, or older than the server's, grab asks
    first, listing yours and the server's (with "in <folder>" dimmed under each name when the
    picks go to several folders): **Replace**, **Keep both** (the new one is
    saved as "name (2).ext", as Explorer does) or **Skip** (yours stays; that file isn't
    downloaded). Files, and folders the file list holds, are asked about before anything is
    queued, and the answer covers the files the question listed. A folder the file list holds
    only partly asks for itself once it's listed, and waits paused; Resume shows the question.
    A copy that matches the server's is no question: it isn't fetched again.
  - **The same file or folder sent again to the same place is the same download,** however the
    folder is spelled (`D:/Media/` and `d:\media` are one): one already queued, running or paused
    stays as it is, and a failed one starts again from its partial file.
  - **A downloaded program never runs in place of a tool.** The programs grab starts by name
    (curl, tar, the editor, Explorer) come from System32, the Windows folder or PATH's full
    folders, never from the current folder or grab's own, so a `curl.exe` that lands in the
    folder you run `grab` from is never started. A full path in grab.conf is used as given.

- **Upload** (a side feature: grab is still for downloading): files and folders from this PC go
  into a folder of a server. Right-click a folder in Browse for **Upload files here…** or
  **Upload folder here…**, or drag files and folders from Explorer onto Browse; a dialog checks
  and asks first, and the upload runs as a row of the Downloads table, marked ↑. All of it,
  and the `grab upload` command, is in [Uploading](#uploading).
- **Changing files on the server:** Cut, Copy and Paste within a server, Rename, Delete, New
  folder and Properties, from the right-click menu or with Explorer's keys (F2, Del,
  Ctrl+X / C / V, Ctrl+Shift+N, Alt+Enter). All of it is in
  [Changing files on the server](#changing-files-on-the-server).
- **When the queue ends:** **Then:** in the Downloads head (or the tray icon's menu) closes grab, or
  puts the PC to sleep, hibernates it or shuts it down once nothing is left to do, after a
  countdown you can cancel (60 seconds, or as long as Settings → Transfers says); once, then back
  to Do nothing. All of it is in
  [When the queue ends](#when-the-queue-ends).
- **Right-click menus:**
  - **On a row:** Open (folders), Pin to Quick access or Unpin from Quick access (one folder),
    Download, Download to… (pick a folder for this download only; Save to and the save-to rules
    stay), Always save *folder* to…, or Change where *folder* saves… and Stop saving *folder*
    to *its folder on this PC* (one folder, see [Save-to rules](#save-to-rules)), Open folder location (search
    results), Cut, Copy, Paste (into a folder row; on a file row Paste into
    *the open folder*), Rename… and Delete…, Upload files here… and Upload folder here… (one
    folder; on other rows Upload files to *folder*… and Upload folder to *folder*…, into the
    folder that is open), Copy path (the server path), Copy name and Properties. With several
    rows selected, they act on all of them (Rename and Properties on one at a time); while you
    select several by their boxes, a right-click on a row that isn't selected opens that row's
    own menu, the row outlined while it shows, and the others stay selected. The list's
    empty part has Pin to Quick access (or Unpin) and Always save … to… (or Change and Stop) for
    the open folder, then Paste, New folder…, the upload entries and Properties for it.
  - **On a crumb** of the address bar (a folder's): Pin to Quick access or Unpin from Quick
    access, Always save … to… (or Change and Stop), Copy path and Edit address (Ctrl+L); the
    server's crumb, All servers and "Search results for …" have Edit address only.
  - **On a pin** in Quick access: Open, Rename…, Move up, Move down, Copy path, Unpin from Quick
    access and Unpin all on *server*… (see [Quick access](#quick-access)).
  - **On a download:** Open (a finished file download: the file in its app) or Open folder (a
    finished folder download: its folder in Explorer), Pause, Resume or Retry, Cancel, When done ▸
    (Open, Move to…, Show in Explorer; downloads still to finish, see [When done](#when-done)), Priority,
    Set all files to High / Normal / Low (a listed folder: its unfinished files' own priority),
    Move up, Move down, Move to top and Move to bottom (waiting downloads, in the queue order),
    Show in folder, Copy path (where it lands on this PC) and Copy error (failed ones); on a
    finished download whose move waits, runs or is paused: Pause move, Resume move, Cancel move. A file
    inside a folder download has Open (once it is done), Pause, Resume, Retry (failed ones), Skip,
    Priority (unfinished ones), Show in folder, Copy path (where it lands, under the name grab
    saved it as) and Copy error. With several selected, each entry acts on those it applies to,
    all at once (Show in folder shows the first); Open and Open folder are there for one row only.
  - **On an upload** (↑): Pause, Resume or Retry, Cancel, Priority, the moves, Show on server
    (Browse at the folder it goes into, the upload picked; also its Show button, Enter once it is
    done, and a double-click), Show in Explorer (the file or folder it sends), Copy server path
    and Copy error. Nothing opens or deletes a local file. A file of a folder upload has the same,
    for that file.
  - Shift+F10 or the menu key opens the menu for the selected rows, under the cursor's row
    (scrolled into view first; the open folder's menu when nothing is selected), or in Downloads for
    the selected rows (the cursor's row when none is selected); on a crumb that has the focus,
    its menu, and in Quick access the highlighted pin's.
- **The Downloads table** has a row per download, and one per upload: "↑ holiday → Main:/srv/tv",
  Uploading while it runs, its speed what the server acknowledged; the head adds "· 1 uploading"
  while uploads run. Fixed columns: Name (with where it goes; its tooltip has the server's path
  and where it lands on this PC, and the save-to rule that chose that folder: ", by the rule for
  downloads/tv"),
  Status, Progress, Size, Speed, ETA, Priority (on unfinished downloads and on the unfinished
  files of a folder) and two buttons. Numbers keep one format ("85.7
  MiB / 8.0 GiB", "12.3 MiB/s", "5:12", a whole percent) and every column keeps its width, so
  nothing on a row moves while it downloads.
  - **Status** says what a row does: Queued #2 (its place among the waiting downloads), Listing (a
    folder being walked), Checking (the files already there, the question about different ones
    and the free space), Downloading, Verifying, Paused, Done, Failed, Cancelled or Skipped. A
    folder adds its files done of all ("84/5965"). A ✓ marks a download verified against the
    server's checksums, a ⚠ one that couldn't be. Hovering the status says the rest in words:
    files done, skipped and failed, the speed, the time left, the connections, notes such as
    "already there, nothing fetched" and the verify summary.
  - A file of a folder has its own status, or its folder's, greyed: Paused while the folder is
    paused, Stopped when the folder failed, Cancelled with the folder. A big file that has its At
    once place but waits for the folder's small files, which use the folder's connections while
    they last, says Waiting, greyed ("waits for the folder's small files: they use its
    connections; big files follow"), and the folder's status tooltip says so while it lasts. One
    waiting for an At once place, for connections other downloads hold, or not reached yet, says
    Queued.
  - **Speed** is what actually arrived over about the last 5 seconds, counted as the bytes come
    in, small files and big ones alike, so a folder of small files has a speed too; older bytes
    fade out of it rather than drop out at once, so it doesn't jump, and it follows a real change
    within a few seconds. It starts at the first bytes, so the time spent connecting doesn't
    lower it. A running file of a folder that is 2 MiB or more shows its own; smaller
    files land too fast for one, and finished rows show none.
  - **ETA** is learned from the download's own progress over the last 20 seconds, in files as
    well as bytes: time left ≈ files left × what each file costs besides its bytes (its round
    trips) + bytes left ÷ the bandwidth. So a folder of thousands of small files, paced by round
    trips more than by bandwidth, gets a time that holds; that pace is then scaled by the speed
    now against the 20 seconds' average, so a change in the link's speed shows within seconds. It
    shows after 5 seconds of bytes coming and is smoothed: it counts down and moves part of the
    way towards each new estimate, so it doesn't jump, and it stays within half to twice the
    estimate. A single file goes by its bytes left and its speed. While a folder's big files wait
    behind its small ones, their bytes are reckoned at no more than the fastest second's, so the
    time errs long, never short, and comes down once they run. A new speed limit (set, raised,
    off, or the schedule's) starts the 20 seconds again. A limit below the speed a download had
    while it fetches alone is its new speed: its time left goes at once to the bytes left at the
    limit. Otherwise the time left counts down until the new speed shows (about a second), then
    goes straight to the bytes left at the new speed. From 5 seconds after the change it goes by
    the pace learned since. Seconds at the old speed and the new
    one in one window made it fall far too fast for 20 seconds after a lowering (275 s to 92 s in
    13 s at 2 MiB/s).
  - **The two buttons** stay in the same places on every row: Pause or Resume (Retry, or Resume
    from what came, after a failure; Show in folder once done) and Cancel; on a file of a folder,
    Pause or Resume and Skip, Retry and Skip after a failure, and Show in folder once done. A
    failed row that waits to be tried again by itself (see "Try failed transfers again by
    themselves" under [Settings](#settings)) shows **Retry now** and **Stop** instead; Cancel
    stays in its menu and on Delete. One that doesn't apply leaves its place empty.
  - **What needs you** gets a line of its own under the download: a failure's error, the question
    about files already there, the free-space pause, folders the server wouldn't list. Its tooltip
    holds the whole text, and Copy error is in the download's menu.
  - **When done** in the menu of a download still to finish opens it, moves it to a folder or shows
    it in Explorer once it is done; see [When done](#when-done).
  - Click a row to select it, Ctrl+click to add one, Shift+click for a range and Ctrl+Shift+click
    to add a range: downloads, or files of one folder. A left click on the table's blank part,
    below the rows, unselects, as in Browse (with Ctrl or Shift, or on the scroll bar, it changes
    nothing). The right-click menu and Delete act on the selection: Delete cancels downloads
    or skips files. The rows are one Tab stop: a row's buttons and priority don't keep the
    keyboard, so after a click the keys below go on acting on the table.
  - **A selection that goes by a slip comes back.** Esc with two or more rows selected, or a click
    on the blank part, unselects them and says "3 unselected · Undo" in the head for 8 seconds, in
    the summary's place; Undo, or Ctrl+Z in the table, brings back the rows still in it. Ctrl+Z
    also brings back two or more rows that a click, an arrow key, a right-click or Ctrl+A replaced
    (with no note), and a second Ctrl+Z goes back. Rows cleared, removed or hidden by Show since
    don't come back. With one row selected or none, Esc goes on to the window as before: it leaves
    Settings, or stops a search.
  - **Double-click a finished file to open it** in the app Windows uses for it, as in Explorer: a
    file download, or a file of a folder download once it is done. Open in its menu and Ctrl+Enter
    do the same. With two or more rows selected, a double-click that opens a file (or an upload's
    row, which shows it in Browse) leaves them selected. Nothing else opens: a double-click on a
    row still downloading, queued, paused, failed, cancelled or skipped (a file Skip kept too), or
    on a folder download's own row, only selects it (a finished folder's menu has Open folder).
    grab opens the file it wrote, where it wrote it (under a Keep both name too); one moved,
    deleted or changed since isn't opened, and the Downloads head says so.
    - **A program asks first.** A file Windows would run rather than show (a program, a script or
      an installer: .exe, .bat, .cmd, .msi, .ps1, .vbs, .js, .jar, .reg, shortcuts such as .lnk
      and .url, and anything PATHEXT lists or Windows itself calls unsafe, or whose "open" runs
      it through a script host such as Python) opens only after "Run <name>? It came from
      <server>." with Run and Cancel; Cancel has the focus and Esc cancels. grab marks no
      download as coming from the internet, so Windows' own warning wouldn't come. Documents,
      pictures, media and archives open at once.
  - **Keys** (Tab to the table, or click a row): ↑ / ↓, Page Up / Page Down and Home / End move
    the cursor (a bar on its row while you use the keys; a click hides it, as in Browse) and select
    that row; with Shift they select from the last row picked to the cursor, keeping to downloads
    or to one folder's files; with Ctrl they move the cursor alone, and Ctrl+Space adds or drops
    the cursor's row. Ctrl+A selects every download, or every file of the cursor's folder. Esc unselects two or more, and Ctrl+Z brings back what a
    step unselected (above); Ctrl+A and Ctrl+Z also work with a non-Latin keyboard layout, such as
    Georgian or Russian. → opens a folder, or on an open one goes to its first
    file; ← folds it, or from a file goes up to its folder. Enter shows a finished download or file in
    its folder; Ctrl+Enter opens it (a file in its app, a folder download's folder in Explorer);
    Delete cancels or skips the selection; Alt+↑ / Alt+↓ move a waiting download;
    Shift+F10 or the menu key opens the menu. Space does nothing here (in Browse it plays). Screen
    readers get the table as a tree grid, the cursor's row as the active one.
  - **Cancel or Skip that would delete partly downloaded files asks first** when it acts on
    several rows from the menu, and always from Delete. A row's own button acts at once.
  - **Sorting:** click a column title to sort the downloads by it: Name A→Z, Status with what
    runs first (then queued, paused, failed, cancelled, skipped, done), Progress most done first,
    Size largest first, Speed fastest first, ETA least time left first, Priority High first. The
    second click reverses it; the third goes back to the queue order. Ties keep the queue order,
    and rows with nothing in that column (no size yet, no speed while not downloading) go last
    both ways. A folder's files are sorted the same way under it, ties in their folder order;
    unsorted, they are in the order they start (High first, then Normal, then Low, each in folder
    order; see Bandwidth priority). Tab reaches the titles too, and
    Enter or Space clicks them.
    - Rows never move under the mouse: when changing numbers (status, progress, speed, time
      left, a priority) call for a new order, it comes at most once a second, and waits while
      the pointer is over the table, a menu is open, a drag runs or a key was pressed in the
      table in the last 2 seconds. A dot by the title's arrow
      says one is waiting; it comes as soon as the pointer leaves. A download added or removed
      takes its place at once, without moving the others.
    - While sorted, the ≡ handles are dimmed and the moves wait: they follow the queue order.
    - When a narrow window hides the sorted column, Name's title shows the sort ("Name · by
      Speed ▾"); a click on it goes back to the queue order. Right-click the titles for Queue
      order and Reset column widths (which also works in compact columns).
    - A folder of more than 5,000 files is sorted by Status, Progress, Speed or ETA only when the
      title is clicked: its arrow is hollow (▵ ▿), and its rows keep that order as the numbers
      change. Click the title again for a new one.
  - **Column widths:** drag the line at a column title's right edge: that column follows the
    mouse and the next one gives or takes the room, so nothing else moves (Name's line trades
    with Status; Name takes whatever width the others leave). Each column keeps a least width
    that still holds its longest value (Name 160 pixels). A double-click on the line gives both
    columns their default widths.
  - The sort and the widths are kept in gui.json (`"downloads": {"sort": ..., "widths": ...}`).
  - **Show** (All, Unfinished, Failed, Downloads, Uploads) in the Downloads bar picks what the
    table lists, for this window: Unfinished leaves out what is done, skipped or cancelled, Failed
    shows failed downloads and failed files with their folders, Downloads and Uploads one
    direction. A finished download whose move is still to come counts as unfinished, and one that
    wasn't moved shows under Failed (see [When done](#when-done)). A row that no longer belongs dims and goes
    within a second, never while the pointer is over the table. **Go to running** scrolls to the
    next file downloading now (again: the one after it), opening a folded folder that runs.
  - In a narrow window ETA hides first, then Speed, then Priority (still in the menu and the
    status's tooltip), then the rest goes compact: icon buttons, and sizes without "of" (it's in
    the tooltip). Compact columns keep their own widths; widened columns make the steps come
    sooner.
- **Downloads** run several at a time: "At once" in the Downloads bar (or Files at once in
  Settings → Transfers, the same value), 1–8, default 4, is how many files download at the same
  time, all downloads together. Each file of a folder counts (each
  one of 2 MiB and more; smaller ones go beside them, see Folders): at 1
  a folder goes file by file; at 4 it runs up to 4 of its files, fewer while other downloads run.
  A file then gets more of the server's connections, so fewer at once costs no speed. The
  grab command downloads a folder's files as many at a time as the window's At once. Each
  download can be paused, resumed or cancelled, or all together with Pause all / Resume all and
  Cancel all.
- **Resumable file downloads:** grab fetches a file in byte ranges over several connections at
  once, each asking the server for exactly its range's bytes, into `<name>.grabpart`. It records
  each range's progress in `<name>.grabpart.json` and renames the file when it is complete. A
  partial file grab 0.20's rclone fallback started resumes too.
  - Pausing keeps both; resuming continues from the last saved bytes.
  - grab reuses or deletes only partial files it made: their `.json` record names the server
    and its file (the same path on another server is another file). When something else
    already has those names (your own files, or files of the folder
    being downloaded), it uses `<name>.2.grabpart` and so on, and leaves them alone. Cancelling
    deletes only grab's partial files.
  - This survives closing grab: unfinished downloads come back paused (the list is kept in
    `%APPDATA%\grab\queue.json`, saved at most every 2 seconds while things change, soon after
    a download ends, at once when grab closes; a very big list is saved less often). Should the list be damaged, the queue starts empty, the old
    file is kept as `queue.json.bad-<date>-<time>` and the window says so.
  - If the file changed on the server in the meantime, it starts over.
  - A file already in the destination, with the same size and not older than the server's
    copy, is not fetched again ("already there, nothing fetched").
  - When a stream runs out of work, it splits the busiest remaining range, so the end of a
    file doesn't trickle in over one connection.
- **Queue order:** the list order is the order in which waiting downloads start ("Queued #1" is
  next). Drag a download by its ≡ handle (dropped among a folder's files, it goes after that
  folder), or right-click a waiting one for Move up, Move down, Move to top and Move to bottom;
  Alt+↑ / Alt+↓ move the selected one. These work while the table shows the queue order (no
  column sorted). The order is kept across restarts. (The ↑ ↓ ⤒ buttons on the rows, up to
  0.21, gave way to these.)
- **Bandwidth priority** (High / Normal / Low on each download) decides how running downloads
  share, weighted 4 : 2 : 1. Low always keeps moving, and unused share is lent to the others.
  - Downloads from the same server split its connections by weight. On a Storage Box, where
    each connection is capped, that is the bandwidth split: High vs Low measured 7 vs 1
    connections, about 12 vs 1.4 MiB/s.
  - Under a speed limit, the limit is split by weight exactly, across servers too (measured
    3.0 vs 0.8 of 4 MiB/s).
  - With no limit, downloads from *different* servers compete on your line directly.
    Priority then acts only through their connection counts.
  - **Each file of a folder has a priority of its own** (Normal unless set): the Priority column
    on its row, Priority in the menu for the selected files, or Set all files to High / Normal /
    Low in the folder's menu. Finished files keep theirs.
    - A folder's files have no queue order of their own, so here priority also decides which
      start first: High, then Normal, then Low, each in folder order. It applies at once: a
      queued file moves in that order, a running one is never restarted.
    - It orders the small files (under 2 MiB) and the big ones separately: a Normal small file
      still starts while a High big file waits for an At once place. The small files use the
      folder's connections while they last, so big files that have their places meanwhile say
      Waiting. At once still counts the big files; priority only decides which take its places.
    - Running big files split the folder's connections (those its small files leave)
      4 : 2 : 1, at least one each, and under a speed limit the folder's part of it too. With
      fewer connections than running big files, the higher priorities get them and the others
      wait (shown Queued), so a Low file doesn't download while a High one waits. Small files
      come too quickly for a speed of their own: for them priority is the order only.
    - The folder's own priority still sets its share against other downloads; its files split
      that share among themselves, so a folder with High files inside gets no more than before.
    - Kept in queue.json (`"priority"` on a file, only when not Normal); grab 0.21 doesn't know
      it and reads every file as Normal. The `grab` command downloads every file at Normal, in
      folder order, as before.
- **Speed limits:** the bar below the downloads shows the total speed: everything grab receives,
  all downloads together, measured the same way as a row's Speed ("↓ 12.3 MiB/s total · 2
  running"), and while the download limit is on, the limit after it ("· 12 MiB/s limit"),
  running or not. While uploads run, or the upload limit is on, it shows both directions in one
  unit, each with its limit beside it while that is on: "↓ 11.9 of 12 · ↑ 3.9 of 4 MiB/s · 2
  running · 1 uploading" (uploads count what the server acknowledged; the tooltip says it in
  words). At the window's narrowest the text gives way (…) before the controls on its right.
  Left of it, a small graph shows the totals over the last minute, one point a second, scaled
  to the minute's peak: downloads over a shaded area, uploads as a line of their own colour
  (hover for the peaks); it keeps its place, blank when nothing came. Once nothing is fetching
  (or sending) the total of that direction reads 0 at once. On the bar's right, two limits:
  "↓ [switch] [12] MiB/s" caps all downloads together, "↑ [switch] [4] MiB/s" all uploads
  together (off at 5 MiB/s at first). Each switch keeps its value, and all of it is remembered;
  the two are apart, so changing one never touches the other's transfers or speeds.
  - Typing in a MiB/s box sets nothing: press Enter, or leave the box (click elsewhere, Tab),
    to set the value; Escape puts back the limit that applies and sets nothing. While the box
    holds a value you typed that isn't set yet, it has a dashed amber border and says "Enter to
    set" above it. One that isn't a speed from 0.1 to 10000 MiB/s sets nothing: the box turns
    red and says why, and leaving it puts back the limit that applies.
  - Once grab has applied a limit, the box flashes green with a check mark and a badge above it
    says so ("✓ Download limit · 12 MiB/s", "✓ Upload limit · 4 MiB/s"), fading after about two
    seconds; screen readers hear "Download speed limit set to 12 MiB/s". Enter on the value that
    already applies sets it again and says so too; leaving the box unchanged says nothing. The
    switch confirms the same way ("Download limit off" when switched off). Changes made by the
    speed schedule show its own note instead ("Scheduled until 24:00"; "↑ Scheduled until 24:00"
    for the upload limit, both marked when they differ). With reduced motion on in Windows, the
    badge shows without moving.
  - Uploads follow their limit the same way as downloads below: every WRITE takes its tokens
    before it is sent, small and big files alike, and switching the limit on or lowering it
    drops a connection that has more on its way (the upload goes on from what the server
    acknowledged).
  - In gui.json the download limit keeps its keys (`limitOn`, `limitMiBps`, `limitChange`), so
    an older grab still reads it; the upload limit's are `uploadLimitOn`, `uploadLimitMiBps` and
    `uploadLimitChange`. An older grab saving gui.json drops them, and the schedule's upload
    speeds: the upload limit is then off again.
  - A change applies within about a second, whether it comes from the switch, the MiB/s box or
    the speed schedule (applied right as its minute begins): the downloads' real speed is at the new limit by then, and the speeds
    shown follow it a moment later.
  - Downloads are paced by a shared token bucket: while limited, every read is asked for only
    after taking its tokens, so the network really follows the limit. The connections keep up to a
    quarter second of the limit's reads on their way between them (each at least two reads, an
    eighth of a second of its part), and read its replies while the next read waits for its tokens, so the limit is reached
    up to your line's speed, also by a single file on few connections.
  - Reads already asked for can't be called back, and unlimited a connection has 16 MiB of them
    on their way. So switching the limit on, or lowering it below what a connection has on its
    way, drops that connection: the download goes on from its bytes over a new login, about a
    second later (at most four logins at once, as always), and a folder's small files that were
    on it are fetched again (they stay running meanwhile). What a connection keeps on its way
    counts against the new limit.
  - The speeds shown (the total, each row's, the graph) are an average over about 5 s; a new
    limit starts them again, so they show the new speed within about a second and a half (after
    a dropped connection's new login, a moment longer), an average over the last second for the
    next few seconds.
    Switching the limit off brings full speed back within a second, the first second a little
    above it while the connections fill up again.
- **Verify downloads** (Settings → Transfers, Checksums; off by default): after each download, the server
  computes an MD5 checksum of its copy (`md5sum`, run through grab's own SSH connection) while
  grab computes yours, and the two are compared. The row reads Verifying (a folder counts the
  files checked: "12/40"), then Done with a ✓, its status's tooltip saying "checksum verified
  (MD5)".
  - Both sides read the file once more, at the same time: about 2 seconds per GB in tests (an
    858 MiB file from a VPS took 1.8 s, a 15-file, 352 MiB folder 1.1 s; `rclone check` took 3.0
    and 4.1 s).
  - Each file is compared by its own path, whatever its name here: a Keep-both copy, a device
    name such as `CON.txt`, names that differ only in case or in how é is spelled, a name that
    isn't UTF-8.
  - A copy that differs is deleted and the download fails; Retry downloads it again. In a
    folder, only the files that differ are deleted and fetched again. grab deletes a copy only
    after one more look shows that neither side changed since the download: a file changed on
    the server since, or your copy changed since (a player writing its tags, say), is kept and
    marked ⚠, "not verified: the server's copy changed since the download" (or "your copy").
  - grab logs in with its own client for it (the server's host key pinned; Trust… once for a
    server set up outside grab). A server it can't log in
    to, one without `md5sum` (Windows, an SFTP-only account), a name the server's shell can't be
    given, or a server that takes too long leaves the download done and the copy kept, marked ⚠
    "not verified" and why. The server's Test says "checksums: md5sum", or why not.
  - Files that were already there are not checked, since nothing was downloaded.
  - It covers uploads too, where nothing local is ever deleted (see [Uploading](#uploading)).
  - The `grab` command and `grab upload` follow the same setting (see [Usage](#usage)).
- **When a file is already on the server** (Settings → Transfers, Uploads; Ask by default): what an upload
  does with a file of the same name there. Ask lists them in the upload dialog, starting on
  Skip; Replace, Replace if different, Replace if newer, Skip or Keep both go without asking (the
  dialog says which, and its Change picks another for that upload). Kept in gui.json as
  `"uploadExisting"` (absent: Ask); `grab upload` follows it too, unless given `--existing` (see
  [Uploading](#uploading)).
- **Speed schedule** (Settings → Transfers) caps the speeds at set times, for example
  downloads at 5 MiB/s and uploads at 1 MiB/s on weekdays from 18:00 to 24:00.
  - Each time has its days, a from–to time and two speeds, ↓ for downloads and ↑ for uploads;
    a blank one leaves that direction alone at those times (a time needs at least one, and
    says so when both would be blank). A time that ends at or before its start runs into the
    next day ("22:00–06:00", marked "next day"), and equal times are a whole day. Where times
    overlap, the lower speed of each direction wins.
  - When a time starts, the limit of each direction it has a speed for switches on at that
    speed, and the status bar says "Scheduled until 24:00". When it ends, your own setting of
    that limit applies again.
  - Changing a limit during a scheduled time for it lasts until the schedule's next change
    there ("Schedule resumes at 24:00"), also across a restart; the other limit follows the
    schedule as before. Editing the schedule ends both.
  - The `grab` command follows the schedule's download speeds (see [Usage](#usage)), and
    `grab upload` its upload speeds (see [Uploading](#uploading)). Each program caps its own
    transfers.
  - At each change, transfers keep their connections and just follow the new speed.
  - An older grab reads the download speeds only (a time with only an upload speed isn't one
    of its times), and saving its settings drops the upload speeds.
- **Folders** are listed once and every one of their files shown as a row under the folder's row,
  folded or opened with ▸/▾ (open while the folder runs, folded once it is done; your ▸/▾ is kept,
  also across restarts).
  - A file stays in its place when it is done (Done, with ✓ once verified), skipped or failed
    (Failed, why in its tooltip and in Copy error); only its cells change. Show and Go to running
    help in a big folder (see the Downloads table).
  - The window keeps up with folders of 177,000 files: their rows are made only as they show, the
    list comes once in pieces, then only the files that changed, four times a second.
  - Each file can be paused, resumed, retried after a failure or skipped, and has a priority of
    its own (which files start first; see Bandwidth priority). The folder's own buttons act on
    all of its files.
  - Files of 2 MiB and more take the resumable path above, as many at a time as At once allows,
    their pieces spread over the server's connections.
  - Smaller files go beside them on every free connection, many at a time (up to 32 files and 8
    MiB of reads in flight per connection; under a speed limit, a quarter second of the limit's
    reads), over connections already logged in, since a new SSH
    login per small file would dominate. Pausing drops the progress of small files that were in
    flight.
  - The tree and each file's state survive closing grab, the failed files with their error:
    they show Failed until the folder runs again, which tries them again (grab 0.21 and earlier
    read such a list with those files queued). Each file's priority survives too. Files already
    complete on disk are not fetched again.
- **Connections per server:** every download from a server shares that server's connection
  budget.
  - The budget is 14 for Hetzner Storage Boxes and 12 elsewhere (automatic). Set it per server
    in Settings, or as `max_connections` in grab.conf. Once the server has shown that it takes
    fewer, grab goes by that lower number, never above yours (the limit grab learns, below).
  - A lone download uses the whole budget; several split it fairly. A small file that can
    only use one connection lends the rest to the others.
  - The budget is a hard limit: with more downloads queued for a server than it has
    connections, the window starts only that many, and the rest wait their turn. Each file's
    first look at the server (its size and date) takes one of them too, and so do Browse,
    searches, Verify, changes on the server, the account check and the server's Test in
    Settings. When downloads hold all of them, the Test waits for one as Browse does (a download
    above its share steps aside for it), and it leaves the one it logged in on for Browse and the
    account check after it. The login before a save (Add, or an Edit that changes how grab logs in)
    is a connection of its own, closed before Browse opens the server; an Edit's waits for one of
    the server's connections as the Test does.
  - Play takes up to 8 connections of a Storage Box's budget (2 elsewhere), ahead of
    downloads, while a video plays (see Previews). Previews take one connection of the budget,
    ahead of downloads, and only free ones beyond it.
  - **The limit grab learns.** A server that takes fewer connections than the budget turns the
    others away. grab takes that for the server's limit only when a login is turned away while
    some of grab's connections to the server are open and no other login of grab's is
    connecting, and the next one is turned away the same way with no more open: grab then uses
    as many as were open and says so once ("grab: Box turned away a connection with 4 open,
    twice: using 4 from now on"; the window in its log). Whatever was turned away teaches:
    a download or upload, Browse, a search or list, a preview, Play, Verify or the window's Test.
    The limit is kept in `limits.json` beside gui.json, which the window and the `grab` command
    share, and the next run starts from it, with no refusal. It never goes above your
    `max_connections`.
  - **What teaches nothing,** and only slows grab's logins to that server down:
    - a login turned away while other logins of grab's were connecting;
    - the server's login gate: the words "Not allowed at this time" or "Exceeded MaxStartups"
      before it closes, or a connection closed before the server's hello by a server whose
      earlier logins said it is OpenSSH (most Linux servers). Before the login, OpenSSH turns
      connections away only to hold back logins in progress or an address it is penalising,
      never for the sessions that are open, so a busy login gate never lowers the limit;
    - a refusal with none of grab's connections to the server open (the server is busy with
      others', below), also a proxy or jump host that turns grab away then (see
      [Through a proxy](#through-a-proxy)).
    After either of the first two, grab logs in one at a time until 4 logins have worked, and
    for 10 minutes after a second such refusal. A refused login, a changed host key or a server
    that can't be reached is no refusal of this kind: it teaches nothing and holds nothing back
    (it fails, or is tried again, as before). While connections are open, a refusal that taught
    nothing (the first two above, and the first of the two refusals that teach a limit) holds
    grab's next logins to that server back 1, 2, 4, 8, 15, 30, then 60 seconds as refusals
    follow each other; the open connections go on meanwhile, and a login that works ends it.
    After 5 minutes of that grab says once, for example "grab: Main still drops new
    connections; 4 are open and working. If Main limits connections, write max_connections = 4
    for it" (the window in its log).
  - **Going back up.** When grab has had every connection of a learned limit open, wanted more,
    and nothing was turned away, it tries one more: the command at the start of its next run,
    the window after 10 minutes of such use. The first try is due an hour after the limit was
    learned. A try that works is the new limit, and the next try comes with the next such use
    (in the window a minute of it); a try turned away (one refused login, two at most) goes
    back to the number that worked at once, and the next one waits an hour, then 2, 4 ...
    hours, at most a week.
    Back at your number (or automatic), nothing learned is left.
  - **Forget**, beside a learned limit on the server's card in Settings (and in Edit's hint), or
    `grab server forget-limit NAME`, drops it: the next use starts from your number (or
    automatic) again. Writing another `max_connections`, another user, host or port, or another
    proxy or jump host drops it too, also when grab.conf is edited by hand; saving the server
    unchanged, Test and Trust keep it.
  - **Where it shows:** the server's card ("up to 4 download connections (Box took no more on
    2026-11-28; automatic 14 · Forget)", "yours is 6" under your own number, "trying one more
    than the 4 learned on 2026-11-28" while the window tries), Edit's hint under Connections
    ("blank = automatic (14; grab uses 4, learned on 2026-11-28 · Forget)"), `grab server list`
    (", up to 4 connections (learned 2026-11-28)"), `grab server test` ("Connections: up to 4,
    learned 2026-11-28 from refusals (automatic 14). grab server forget-limit Box tries 14
    again."), `-v` ("grab: up to 4 connections to Box (learned 2026-11-28; automatic 14)") and
    the log. A number an older grab learned says "learned earlier".
  - A server that refuses everything is full with something else's connections: grab asks
    again one connection at a time, 1, 2, 4, 8, then 15 seconds apart, and after 5 minutes
    without any data the download fails ("the server keeps refusing connections"); Retry or
    Resume picks it up again. A refused login or a changed host key stops the download at
    once with the server's message, instead of trying again, and the rest of the queue for that
    server isn't tried; a transfer already running goes on over the connections it has.
  - **The window and a `grab` command at the same time** each have their own connections, each
    up to the budget. While one of them is connected to a server, what the other is turned away
    there isn't remembered, and neither tries one more: what is left beside the first one's
    connections isn't the server's limit. The other goes by the lower number only for now (-v:
    "grab: Box turned away a connection with 2 open while another grab is connected to it: using
    2 for now, not remembered"; the card: "for now (Box took no more while another grab was
    connected to it: not remembered ...)"), the window until the other one is gone. Two of your
    servers at one address count the same way, a Storage Box account and its sub-accounts too
    (Box and Box.Guest used at once). What one of them learns alone, the other reads at its
    next use of the server.
  - Measured on a Storage Box, where each connection is capped at about 2.5 MB/s: 1
    connection gives 2.5 MB/s, 8 give about 14 MB/s, and 14 about 19 MB/s. rclone's `copyto`
    (grab 0.19) reached about 5 MB/s.
  - Hetzner documents 10 connections per Storage Box account, but boxes accepted 16 on one
    account, and 28 across a main account and its sub-account at once. Searches, file lists
    and folder listings that walk the server's folders take their connections from the same
    budget (see [File lists](#file-lists)).
  - Which connections, how long grab waits for a server, and the local address to connect from
    are set per server (Settings → Servers, Edit), how long it waits and how often it tries again
    also for every server at once (Settings → Connection): see [Connections](#connections).

- **Updates:** once a day grab asks GitHub for the latest release: when the window opens, and
  again a day after the last check while it stays open or works in the tray. It goes by the
  clock, so a PC that slept for days checks once, two minutes after it wakes. When GitHub fails,
  it asks a second time a few seconds later; a check that still fails shows no banner, is said in
  red on Settings → Updates ("The check on <date> failed: …") until a later one gets an answer,
  and is tried again an hour later. A newer release shows a banner:
  `grab 0.7.0 is available · What's new · Update · Later · ×`.
  - Update runs `grab update` (the same SHA-256 check) and the banner follows it:
    downloading, verifying, installing. While GitHub fails a request, the banner says what it
    answered and which try comes next.
  - An installed copy: `grab update` closes the window, the installer runs, and the window opens
    again, the new version or, when the update failed, the old one with `Update failed: <why> ·
    Try again · ×`. That banner comes back each time the window opens until you close it. A
    portable copy: the programs are swapped, then "Restart grab" opens the new version.
  - Downloads running at that moment continue by themselves in the new version; paused ones
    stay paused.
  - Closing grab (the window with nothing running, Quit in the tray, signing out, an update)
    saves the queue first and takes a few seconds at most, even while a server doesn't answer;
    a copy on a server still going (but for an update or signing out) gets the time to end the
    piece it is in and clean up, with the window already gone, and what it can't clean up then is
    removed the next time grab starts (see [Changing files on the server](#changing-files-on-the-server)).
    Starting grab again meanwhile waits for that and then opens the window.
  - Later hides the banner for that release until grab starts again; a newer one the daily check
    finds meanwhile shows, and so does one Check now finds. Its × hides it until grab says
    something new about the update (or the window opens again); while an update runs it has
    none. Settings → Updates has the daily check's switch, Check now, when grab last checked and
    what it found, and What's new (see [Settings](#settings)).
- **Messages:** an error or notice in the red banner over Browse or Settings, and the notice
  after an import of servers, end with a × (Tab reaches it after the message; Enter or Space
  press it). It hides the banner until the next message, the same one said again too.
- **Settings** (the gear, or Ctrl+,): the servers and the window's settings, in categories:
  Servers, Connection, Transfers, Interface, Language, Updates, Logging and About, with a Find
  box. All of it is in [Settings](#settings).
- **The window's page** is grab's own and nothing else: it only shows https://grab.ui/index.html,
  only that page's messages reach grab, and nothing dragged in from outside opens in it (files and
  folders dropped on Browse are uploads, see [Uploading](#uploading)).
- **Tray:** closing the window while downloads or uploads run, a failed transfer waits to be tried
  again by itself, a change on a server goes on (a copy, move or delete from Browse), or a finished
  download is being moved to its folder, keeps them going in the notification area, and grab exits
  by itself when they finish (with a queue-end choice set, after its countdown; see [When the queue
  ends](#when-the-queue-ends)). When the window is idle, closing it quits. A notification reports
  each finished or failed download while the window isn't in front (one for all that a server's
  refused login ends). Clicking it, or the tray icon, brings the window back. The tray icon's menu
  has Show grab, When the queue ends and Quit; Quit asks first while something still runs.
- It needs the Microsoft Edge WebView2 Runtime, which ships with Windows 11 and current
  Windows 10. Without it, grab-gui offers the download link.
- It never prompts for a passphrase, since it has no console: grab's client takes a key file's
  passphrase from grab's store (Settings → Edit), or the key from ssh-agent.
- Start-up is about half a second. Memory use is ~20 MB for grab-gui plus the WebView2
  browser processes, typically 150–300 MB.
- UI development: set `GRAB_UI_DIR` to `src\gui\ui` and grab-gui serves the page from there,
  so edits need only a reload (Debug builds have DevTools, and Ctrl+F5 or Shift+F5 reload the
  page, as F5 does in Settings and dialogs, and in Browse while the cursor is in a text box or a
  list or the image viewer is open; elsewhere in Browse F5 lists the folder again, as in a
  release build).

The GUI is built with the rest (`GRAB_BUILD_GUI=ON` by default); in a source build run
`build\<preset>\grab-gui.exe`, or `cmake --install` it with grab.

### Selecting rows

Browse's list, whether it shows a folder, search results or All servers, selects rows as Explorer
does, and also by the box at each row's left, for picking several without a slip dropping them.
Download, the Save to field, the right-click menu and the keys act on what is selected, and the
footer counts it ("3 selected (4.1 GiB)"). The keyboard's place is the cursor, a bar on its row (and
a thin frame while the list has the focus) that shows while you use the keys, as Windows shows focus
only to keyboard users: a click hides it, and the next key (Tab into the list, an arrow) shows it
again, the arrows going on from where it was; Ctrl or Shift held for a click, Esc, and the volume
and media keys don't show it. A folder, search or server opens with nothing selected, as in
Explorer: Download is greyed, Enter does nothing and the footer shows no count until you click a row
or select one with the keys. The cursor waits on the first row, unmarked until you use the keys, and
the first ↓ or ↑ selects that row itself instead of moving past it (Home, End, Page Up and Page Down
move from it as usual, and typing a name can find the first row too). Some ways in select the row
they name: going up (the address bar's ↑, Backspace, Alt+↑) selects the folder you came from, a
search result's folder or Open folder location the result, and a typed file's path that file; Back
and Forward bring back what you had selected.

- **As in Explorer:** a click on a row selects it alone, Ctrl+click adds or removes it, Shift+click
  selects the rows from the last one clicked to it (in a list just opened, from the first row), and
  Ctrl+Shift+click adds those rows to what is selected.
- **By the boxes:** a click on a row's box, or anywhere in the row's left part up to its icon,
  selects or unselects that row; the box gets a ring while the pointer is on that part, except while
  you select several. Shift+click on a box selects the rows from the last one clicked and keeps the
  others. From the keyboard, Ctrl+Space selects or unselects the cursor's row, and Insert does the
  same and moves down; a row you clicked is where they start, so a click and then Insert three
  times selects three rows. Select all and Ctrl+A select every row shown. Each of these starts
  **selecting several**:
  - a click anywhere on a row adds it or takes it out, so a click that misses a box by a little, or
    lands on the name, never drops the others;
  - the arrows, Page Up / Page Down, Home / End and typing a name only move the cursor;
  - Shift+click, on the name too, and Shift with those keys give every row from the last one
    clicked to the new one that row's state, selected or not, and leave the rest as they are;
  - the footer's count is a coloured tag, its tooltip "Selecting: a click on a row adds or removes
    it. Esc unselects all."; the rows' boxes get no ring then, since a click anywhere on a row
    counts;
  - it lasts until nothing is selected (the last row unselected, Clear, Esc, a click on the blank
    part, Select all unchecked) or another folder, search or server opens. Download leaves the
    selection as it is.
- **Select all**, the box in the column titles (its whole left part counts too), selects every row
  shown, or unselects them all once all are selected; its tooltip says "Select all (Ctrl+A)", then
  "Unselect all (Esc)". With some rows selected it shows a dash. Its box gets a ring while the
  pointer is on its left part. A click on it leaves the keys in the list, so ↓ goes on there.
- **Clear**, after the count in the footer ("3 selected (4.1 GiB) · Clear"), unselects everything;
  it shows while anything is selected.
- **Undo:** a step that unselects two or more rows at once (a click, a key, a right-click, Clear,
  Esc, a click on the blank part, Select all unchecked, a drag) shows "3 unselected · Undo" in the
  footer for 8 seconds, and Select all over two or more rows you had selected shows "All 40
  selected · Undo". Undo, or Ctrl+Z in the list, brings back the selection as it was, with its
  cursor and whether you were selecting several, for the rows still in the list. Ctrl+Z works
  until another folder, search or server opens, also once the line has gone, and a second Ctrl+Z
  goes back to what the first replaced, when that was two or more rows. A press on Clear or Undo
  leaves the keys in the list.
- **Right-click** on a selected row: the menu acts on everything selected. On another row,
  Explorer's way, that row alone becomes the selection (Undo brings back two or more). While you
  select several, the selection stays instead: the menu acts on that row alone, and the row is
  outlined while the menu shows. Shift+F10 or the menu key opens the menu for what is selected.
- **A double-click** opens the row: a folder or server opens, a file plays or previews, anything
  else downloads alone. While you select several, or with two or more selected, the selection
  stays as it was before the double-click; otherwise the row double-clicked becomes the
  selection, as in Explorer. Two quick clicks on a box are two clicks. A middle-button press on a
  row changes nothing.
- **Esc** in the list does one thing per press: it lets go of what Cut or Copy holds (outside
  search results); else, while you select several or with two or more selected, it unselects
  everything and does nothing more (a search still running goes on); else it closes search
  results. One row selected by a click stays, so a search, a click on a result and Esc still close
  the results at once.
- **Space** plays or previews a selected file. On a row that isn't selected (in a list just opened
  none is), Space selects it first (alone, or added while you select several), and the next Space
  plays or previews it. On a selected row that can't be played or previewed, such as a folder,
  Space unselects it. Plain Space never starts selecting several. Enter goes by what is selected
  too, not by the cursor's row: one folder selected opens, anything else selected downloads, and
  with nothing selected it does nothing.
- **Keys** in the list:

  | Key | What it does |
  |-----|--------------|
  | ↑ ↓, Page Up, Page Down, Home, End | move the cursor and select that row alone; while you select several, only move. In a list just opened the first ↑ or ↓ stays on the cursor's row (the first; after Back, the row it was on) instead of moving: plain or with Shift it selects that row, with Ctrl it only shows the cursor there |
  | Ctrl with those | move the cursor only (Ctrl+Home and Ctrl+End too) |
  | Shift with those | select from the last row clicked to the cursor; while you select several, those rows take that row's state and the rest stay |
  | Ctrl+Shift with those | as Shift, adding to what is selected |
  | a name's first letters | type-ahead: selects that row; while you select several, only goes there |
  | Space | play or preview a selected file (above) |
  | Ctrl+Space | select or unselect the cursor's row by its box |
  | Insert | the same, then the cursor moves down |
  | Shift+Space | what Shift+click does on the cursor's row |
  | Ctrl+A | Select all |
  | Ctrl+Z | Undo |
  | Esc | let go of Cut or Copy, else unselect, else close search results |
  | Enter | open the one folder selected, else download what is selected; nothing when nothing is |
  | Shift+F10, the menu key | the menu for what is selected |

  Ctrl+A and Ctrl+Z take Ctrl alone (no Shift or Alt); they work with Caps Lock on, and with a
  non-Latin keyboard layout, such as Georgian or Russian, by the key's place.
- **A click on the list's blank part** (below the rows) unselects everything, as in Explorer, also
  while you select several (Undo brings back two or more): Download is greyed and Enter does
  nothing, while the cursor stays where it was (unmarked until you press a key), so ↓ selects the
  row after it and Space selects that row; in a list just opened, with nothing selected yet, the
  click changes nothing and the first ↓ still selects the cursor's row. A click in the first 8 pixels under the last row counts as a click on that row,
  so a slight miss below its box still lands on it. Ctrl+click or Shift+click there, or the middle
  button, changes nothing. A right-click there opens the open folder's menu and unselects too,
  except while you select several: then the selection stays.
- **The search box's words and the filters hide selected rows; they don't unselect them.** The
  footer adds "· 2 more hidden" ("1 selected (1.2 GiB) · 2 more hidden"), its tooltip "Selected
  rows that the search words or the filters hide. Download takes only the rows shown." Download
  and its count, the menus and the keys act on the rows shown (with all of them hidden the footer
  says "0 selected · 3 more hidden" and Download is greyed), and Select all and Ctrl+A select the
  rows shown. Clearing the words or the filters shows the others selected again. Clear, Esc, a
  click on the blank part, unchecking Select all and a click that selects one row alone unselect
  the hidden ones too, and Undo brings them back. A selected row that has gone from the server
  (after ⟳) goes from the selection with it.
- **Back and Forward** bring back each folder's selection as you left it, also while selecting
  several, with its cursor and scroll. So do Esc, ✕ and Back out of search results, for the folder
  the search started in. The results' own selection goes when they close. A list of more than
  1,000 rows left with every row selected comes back with every row selected, rows added on the
  server meanwhile too.
- **Other changes keep the selection too:** sorting; ⟳ and a search's results updating (but for
  rows that have gone); Download; closing the viewer, which moves the cursor to the
  last one viewed and selects it alone only when one row or none was selected and you weren't
  selecting several; New folder and Rename, which select the new or renamed row alone only then
  (see [Changing files on the server](#changing-files-on-the-server)).
- **In search results** a click on a result's Folder column opens its folder, unless you select
  several or hold Ctrl or Shift: then it is part of the row. While you select several it loses its
  underline and hand on hover, and its tooltip says "Selecting: use Open folder location in the
  right-click menu".
- **Drag along the boxes:** press on a row's box, or its left part, and move up or down into
  another row: every row from that one to the pointer takes the state the first one got, selected
  or not, and rows you move back over go back to how they were. Near the list's top or bottom
  edge, or past it, the list scrolls by itself and goes on, faster the farther you go; the wheel
  scrolls it too. Let go to end the drag; Esc while dragging puts every row back as it was before
  the press. A drag that unselects two or more rows can be undone as a click can. It takes the
  mouse and 10 pixels of movement into another row, so a click that slides a little stays a click;
  a press on a name, a server row or the column titles, a Shift+click, a pen and a finger don't
  drag, and other keys do nothing until you let go. The Downloads table has no drag.
- **All servers' top** selects one server at a time: server rows have no box, Ctrl+click and
  Shift+click (and Shift with the arrows) act as a plain click, Select all is greyed ("Servers
  can’t be selected") and Ctrl+A does nothing. Below a server it is ordinary browsing.
- **Screen readers** get the list as a grid whose rows say whether they are selected, the cursor's
  row as the active one. A status line says the count once changes settle ("3 selected, 2 more
  hidden.") and, as you start selecting several, "Selecting several: a click or Ctrl+Space adds or
  removes a row. Esc unselects all."

The Downloads table keeps Explorer's clicks and has no boxes, with the same Esc, blank click and
Undo (see the Downloads table, under [GUI](#gui)).

### Quick access

Quick access keeps the folders you go back to, for each server, across restarts: pin a folder
once, and it is a click or a key away from then on. Pins are kept on this PC only. Showing,
pinning, unpinning, renaming and reordering them never ask the server anything; only opening a
pin lists its folder, from the file list when the list holds it.

- **The Quick access button** (a pin with ▾) sits between ↑ and the address bar. It opens the
  list of the server on screen, and its pin is filled while the open folder is pinned. From the
  keyboard, Tab to it: Enter, Space or ↓ open the list on its first pin, ↑ on its last.
- **Pinning:** right-click a folder and choose **Pin to Quick access**: a folder row in Browse, a
  search folder's row at the top of a server with several, a folder in search results (pinned on
  its own server, in All servers too), the list's empty part (the open folder) or a folder's crumb
  in the address bar. **Ctrl+D** pins the open folder, and so does "Pin this folder" at the bottom
  of the list. The status bar says "Pinned tv to Quick access", and the new pin goes last.
  - On a pinned folder the entry reads **Unpin from Quick access**. Ctrl+D never unpins: on a
    pinned folder it says "tv is already in Quick access". (Ctrl+D deletes in Explorer; in grab
    Del deletes, see [Changing files on the server](#changing-files-on-the-server).)
  - Ctrl+D works anywhere in the window but in dialogs, Settings and previews.
  - Folders only: files, a server's top, the login folder (`~`) and All servers' top can't be
    pinned, nor search results as a whole; Ctrl+D there says "Open a folder of a server first."
    Folders of a read-only server (Box.Guest) can, since pinning changes nothing on the server.
  - A folder is pinned at most once per server, however its path is spelled: `downloads/tv` and
    `/home/you/downloads/tv` are one.
- **The list** ("Quick access on Main") shows each pin's name, its path dimmed (hover for the
  server and the whole path) and Alt+1 to Alt+9 beside the first nine. A click opens a pin, and
  the × at its end (on hover) unpins it. "Pin this folder" or "Unpin this folder" at the bottom
  acts on the open folder (greyed, saying why, where no folder is open). Past about 12 pins the
  list scrolls; a click outside, Esc or Tab closes it. With no pins it says "Nothing pinned on
  Main yet. Right-click a folder and choose Pin to Quick access."
- **Keys in the list:** ↑/↓, Home/End and Page Up/Page Down move; **Enter** opens the pin; a letter
  goes to the next pin whose name starts with it; **Del** unpins; **F2** renames; **Alt+↑** /
  **Alt+↓** move the pin up or down; Shift+F10 or the menu key opens its menu; Esc or Tab close the
  list, back to the button.
- **Alt+1 to Alt+9** open the first nine pins, in the order the list shows them, from anywhere in
  the window but dialogs, Settings and previews. With fewer pins the status bar says so ("Quick
  access has 3 pins on Main."). Only Alt with the digits above the letters counts: AltGr
  (Ctrl+Alt), which types characters with digits on some keyboards, and the number pad's digits
  (Alt codes) are left alone.
- **In the address field:** when it opens (a click on the address bar, Ctrl+L, Alt+D or F4), its
  list starts with the pins, under "Quick access" (up to 12), before you type anything. Typing
  filters them by name or path, anywhere in them and ignoring case, and up to 5 stay above the
  folder suggestions. ↑/↓ highlight one (the field shows its path), and Enter opens it as pinned.
  Tab puts a highlighted pin's path in the field with `/`, to go on below it. Otherwise Tab works
  as before: it completes the highlighted folder, or with nothing highlighted the first folder
  (pins are skipped); with only pins listed and none highlighted, Tab leaves the field. In All
  servers a pin shows as `Main:downloads/tv`.
- **Unpin never asks.** The status bar says "Unpinned tv · Undo" for 8 seconds, and Undo puts the
  pin back with its name and place. While a copy, move or delete on the server runs, the message
  shows over its progress for those 8 seconds (Cancel stays), then the progress comes back; a
  change that ends meanwhile says its result once the Undo has had its time, or at once after
  Undo.
- **Unpin all…** unpins every pin of one server, after asking. It is at the bottom of the list,
  under "Pin this folder", while the server picked has pins; under All servers each server's
  heading has its own (the one at the bottom is greyed: "Use Unpin all beside a server's name.");
  and a pin's menu ends with **Unpin all on Main…**. The question names how many ("Unpin all from
  Quick access on Main?": "The pins of all 7 folders go from Quick access. The folders on Main
  stay as they are."), with Cancel picked. **Unpin all** says "Unpinned 7 folders from Quick
  access on Main"; there is no Undo, and only the pins go. From the keyboard, ↓ past the last pin
  reaches "Pin this folder" and "Unpin all…" (Enter presses one, ↑ goes back to the pins), and
  Shift+F10 on a pin opens its menu.
- **Rename…** (in the pin's menu, or F2 in the list) changes only the pin's name: "Only the pin's
  name changes: the folder on Main keeps its name." A pin without a name of its own shows its
  folder's name, which follows the folder's renames; an empty name, or the folder's own, makes it
  so again. A name has 1 to 255 characters, none of them control characters.
- **The order is yours.** A new pin goes last. Drag a pin up or down the list (a line shows where
  it goes), press Alt+↑ / Alt+↓, or choose Move up or Move down in its menu; Alt+1 to Alt+9 follow
  the order. A pin moves among its own server's pins.
- **Per server, and All servers.** With a server picked, the list holds that server's pins. Under
  All servers it holds every server's, each under its name: the server on screen first, then the
  others in the picker's order, leaving out servers without pins. Opening one there stays in All
  servers. At All servers' own top every server's pins are listed, and "Pin this folder" is
  greyed ("Open a folder of a server first.").
- **Opening a pin** works as typing its path in the address bar does, with the path exactly as it
  was pinned (spaces at its ends too): the folder on screen stays until the pin's folder has
  opened. A folder the file list holds opens from it at once (one the list shows empty is listed
  from the server, see Folders above); one it doesn't hold (deeper, or outside the search folders)
  is listed from the server.
  - **A folder that's gone** says "Not found on Main: downloads/tv" in red, with **Unpin** beside
    it, and the window stays where it was. The message shows in the status bar, or, when the pin
    was opened while the address field was open (from its list, or Alt+1 to Alt+9 there), under
    the field, moving to the status bar once the field closes. The pin shows dimmed in the list,
    marked "not found", until it opens again. One your account can't read says "Main doesn't let
    you list downloads/tv", marked "can't be listed". The mark is never saved, and grab never
    unpins by itself.
  - Any other failure (the server out of reach, a timeout, the proxy) shows as a typed address's
    does: red text in the status bar (or under the open field), without Unpin. The pin isn't
    marked.
  - A folder deleted outside grab since its file list was fetched may still open from the list, as
    any folder can, until the list's refresh arrives (a list older than 15 minutes is refreshed as
    it's used); ⟳ or F5 lists it from the server.
- **grab's own changes carry pins** (see
  [Changing files on the server](#changing-files-on-the-server)): renaming a pinned folder in
  Browse, or moving it with Cut and Paste (to Keep both's "tv (2)" too), takes its pin, and the
  pins of folders inside it, to the new place. A pin with a name of its own keeps that name; one
  without shows the folder's new name. A copy leaves pins alone.
  - Deleting a pinned folder in grab, or a folder that holds pinned ones, unpins them. The Delete
    confirmation says so first ("tv is in Quick access: its pin goes too.", or "2 of these
    folders are in Quick access: their pins go too."), and the result ends with "; unpinned tv".
    A delete that ended early (cancelled, refused, the connection lost) keeps every pin, since
    which of them went isn't known.
  - Pins go by their paths as written, not through links: a change made through a link's target
    doesn't move a pin spelled through the link, or the other way round.
- **Folders that go outside grab** (another program, a job on the server) keep their pins:
  opening one says Not found, with Unpin beside it.
- **Servers:** Remove (in Settings, or `grab server remove`) drops the server's pins, and the
  Remove dialog says so ("…its file list, its pinned folders and what grab learned about it are
  deleted…"). Edit keeps them, also when the host, port or user changes, as it keeps the Save-to
  folder. A server added under an old name starts with no pins, also when an older grab's Remove
  left some under it. A section renamed in grab.conf by hand hides its pins; they come back if
  the name does.
- **At most 100 pins per server.** One more says "Quick access holds 100 folders per server:
  unpin one first." A pin's path can be up to 4 KiB.
- **Where they're kept:** `%APPDATA%\grab\pins` (a configuration elsewhere keeps its own, see
  [grab.conf](#grabconf)), encrypted for your Windows account (DPAPI) as recent searches and file
  lists are. It can't be read or edited by hand, and another Windows account can't read it, nor
  your own on another PC (a profile restored elsewhere). The file goes when the last pin does.
  - A pins file that can't be read (damaged, or another account's) is kept as
    `pins.bad-<date>-<time>`, Quick access starts empty, and the window says so once: "Quick
    access couldn't be read (it can't be decrypted: another Windows account's, or damaged), so
    it starts empty; the old file is kept as …". One that can't be opened at all (another
    program holding it) is left as it is, and no pin can be changed until it can be read.
  - A pins file of a newer grab is shown, and never written over: each change says "These pins
    were saved by a newer grab: update grab to change them."
  - grab 0.26 and older don't read it: after going back to one, the window shows no pins, and
    they come back with the next update. An older `grab server remove` leaves that server's pins
    in the file, hidden, until a server of that name is added again, which drops them.
- **In the window only.** `grab` has no pin commands; a pin's Copy path gives its path for one.

### Save-to rules

A save-to rule sends the downloads from one folder of a server to one folder on this PC, every
time: "downloads/tv on Main → E:\Series". Downloads outside every rule go to Save to, the server's
folder in Browse's footer, as before. Rules are per server and kept on this PC only; making,
changing and matching them never asks the server anything. The window and the `grab` command
both go by them (the command when it is given no `DEST`, see [Usage](#usage)).

- **Making one in Browse:** right-click a folder and choose **Always save tv to…**: a folder row
  (after Download to…), a folder in search results (a rule of its own server, under All servers
  too), the list's empty part (the open folder) or a folder's crumb in the address bar (both
  beside Pin to Quick access). The Windows folder picker opens, titled "Always save downloads from
  tv to", where tv's downloads go now (by a rule over it, else Save to); OK makes the rule, and
  Cancel nothing. The footer says "Downloads from tv now go to E:\Series · Undo" for 8 seconds.
  - On a folder with a rule of its own the menu has **Change where tv saves…** (the picker again,
    at the rule's folder) and **Stop saving tv to E:\Series**, which never asks: "Downloads from
    tv go to Save to again · Undo".
  - A long name is cut in the middle in the menu ("Always save Lioness.S0…4-WEB-GRP to…"); the
    picker's title and the footer have it whole.
  - Folders only: files, a server's top, the login folder (`~`), `/`, All servers' top and search
    results' empty part have none, since Save to is the whole server's folder. Folders of a
    read-only server (Box.Guest) can have one: a rule changes nothing on the server.
- **In Settings → Transfers,** **Save-to rules** lists every rule under its server, the servers
  in grab.conf's order and their rules by folder: "downloads/tv → E:\Series" (hover for the whole
  paths), with **Change…** (the folder picker) and **✕**, which stops it, with Undo in the line
  under the list. With none it says "No rules yet. Right-click a folder in Browse and choose Always
  save … to…, or add one here." Find a setting finds it ("destination", "folder", "always"...).
  - **Add a rule** asks for the **Server** (those Browse lists, read-only ones too; not one used
    only as a jump host, which nothing downloads from), the **Folder on the server** as Browse's
    address bar takes it (`downloads/tv` below the login folder, `/srv/media/tv` from the server's
    top, `~/downloads/tv`, or `Main:downloads/tv` as the address bar shows it under All servers)
    and **Save to on this PC**, typed or picked with **Choose…**. Enter adds and Esc cancels; a
    refusal shows beside the box it is about.
- **Where a pick lands:** in the rule's folder on this PC, below it in the server's folders
  between the rule's folder and the pick, so one episode now and its whole season later end up in
  one place, and the season then skips the episode already there. With the rule downloads/tv →
  E:\Series:
  - `downloads/tv/Show.S01E01.mkv` lands as `E:\Series\Show.S01E01.mkv`;
  - `downloads/tv/Lioness S03/ep08.mkv` as `E:\Series\Lioness S03\ep08.mkv`;
  - the folder `downloads/tv/Lioness S03` as `E:\Series\Lioness S03\…`;
  - the folder `downloads/tv` itself puts what it holds into `E:\Series` (not `E:\Series\tv`).
  - The server's folder names become Windows names as a folder download's do (look-alikes, or the
    character Settings → Transfers sets), so nothing lands outside the rule's folder. Following
    them makes paths longer: where Windows' long paths are off, a file whose path would pass 260
    characters fails at once, saying so (see Download, under [GUI](#gui)). The folders on this PC
    are made when the download starts.
- **The deepest rule wins:** with rules for downloads/tv and downloads/tv/anime, a pick in
  downloads/tv/anime goes by the second. A rule covers its folder and everything below it, by
  whole names (downloads/tv doesn't cover downloads/tvshows), with case mattering, and by the path
  as written: links aren't followed. `downloads/tv` and `/home/you/downloads/tv` are one folder
  once grab knows the login folder: Browse learns it when it opens the server, and grab keeps it
  with the server's rules, so search results and the `grab` command match by it too. A folder has
  one rule however it is spelled ("tv already saves to E:\Series."); two made in two spellings
  before grab knew the login folder turn out to be one, and the one made first decides.
  - **The order:** Download to… (or This time, below), then the deepest rule, then Save to.
- **A rule decides for a pick, not for what is inside a folder you pick:** a folder downloads
  whole, to one place. `downloads` downloaded whole goes to Save to with tv inside it, and
  downloads/tv downloaded whole puts its anime folder in E:\Series\anime, even when
  downloads/tv/anime has a rule of its own.
- **The Save to field shows where the selection goes,** as it changes:
  - Under a rule it holds the rule's folder with the server's folders below it, and a **Rule** tag
    in front of it: "Save to [Rule] E:\Series\Lioness S03". The tag's tooltip names the rule
    ("Save-to rule for downloads/tv on Main: E:\Series. Click to see your rules."), and a click on
    it opens Settings → Transfers with that rule outlined (with several rules, the list).
  - With nothing picked it shows where a file of the open folder would go; in search results, and
    at the top of a server with several search folders, Save to.
  - Picks going to several folders (a search across folders, All servers, some picks under no
    rule) leave it empty, saying "2 folders (by rule)", with the Rule tag when one rule sends them
    all. Its tooltip names each folder and why, up to 10 ("E:\Series\Lioness S03, by the rule for
    downloads/tv", "C:\Users\you\Downloads, Save to").
  - It shows the followed folders by the server's names. One Windows can't take (with a `:` or a
    `?`, say) is saved under its look-alike, which the Downloads row shows.
  - **This time:** typing in the field, or Choose…, while it shows a rule's folder or several
    folders, turns the tag into **This time ×**: the next Download goes there, all of it, once,
    and neither the rules nor Save to change. × or Esc in the field takes it back, and so does
    going to another folder or search; a Download uses it up. Choose… is then titled "Choose a
    folder for this download only", and its picker "Download to".
  - Outside every rule the field is the server's Save to, as before: Choose… and typing change it,
    and a Download remembers it. A Download that goes only by rules, Download to… or This time
    never changes Save to.
- **All servers and search results:** each pick goes by its own server's rules, and the rest to
  Save to (All servers' own under All servers, where the field's tooltip names each rule's server:
  "by the rule for downloads/tv on Main").
- **Downloads already in the list keep their folder** when a rule is made, changed or stopped:
  queued, paused and failed ones go on from their partial files where they are. A file downloaded
  again after the change goes to the new folder and starts over there; a partial file of it left
  in the old folder stays.
- **Nothing is downloaded twice into one place.** With rules, a file and the folder that holds it
  can land in the same place (ep08.mkv picked alone, and Lioness S03 picked whole):
  - A pick isn't queued again when a folder picked in the same Download, or a folder download
    already in the list (queued, running or paused), puts it in the same place; the banner says
    "Not queued twice: ep08.mkv is part of Lioness S03." A file that folder download skipped, or
    that failed in it, is queued as a download of its own, since that download won't fetch it.
  - Two downloads that write in one place never run at once: one waits Queued while the other
    runs, then finds what the other wrote ("already there, nothing fetched"). Cancelling one of
    them, or skipping a file in it, keeps the partial file the other goes on from.
- **A drive that isn't there refuses the Download** (see Download, under [GUI](#gui)): "E: isn't
  there, so nothing was queued: the rule for downloads/tv saves to E:\Series. Plug the drive in,
  or use Download to…". grab never falls back to Save to by itself. A rule can be made for a drive
  that isn't there now; only a Download asks for it. **Free space** is checked on each drive the
  picks go to.
- **grab's own changes carry rules:** renaming a folder that has a rule in Browse, or moving it
  with Cut and Paste (to Keep both's "tv (2)" too), takes its rule, and the rules of folders
  inside it, to the new place; a copy leaves them. **A delete keeps the rule** (unlike a pin):
  when the folder is made again (by a torrent client, say), its downloads go by the rule again,
  and meanwhile the rule does nothing. Changes made outside grab aren't followed.
- **Servers:** Remove (in Settings, or `grab server remove`) drops the server's rules, and the
  Remove dialog says so ("…its save-to rules and what grab learned about it are deleted…"). Edit
  keeps them, also when the host, port or user changes (only the login folder kept with them goes,
  until Browse opens the server again). A server added under an old name starts with no rules,
  also when an older grab's Remove left some under it. A section renamed in grab.conf by hand
  hides its rules; they come back if the name does.
- **Limits:** at most 100 rules per server ("A server holds 100 save-to rules: remove one
  first."). A server folder can be up to 4 KiB, UTF-8 without control characters, and never the
  whole server ("That's the whole server: Save to in Browse decides for it."). The folder on this
  PC is a full path, `X:\…` or `\\server\share\…`, up to 4 KiB: no `\\?\` or `\\.\` form, none of
  `< > " | ? *` or a control character, no `:` but the drive's, no part that is a device name
  (CON, NUL) or ends in a period or a space, and not a file. It doesn't have to be there yet. The
  folder picker gives only good ones; a typed one is refused when the rule is made: `"E:\Series?"
  can't be a folder on this PC: a name can't hold ?`.
- **Where they're kept:** `%APPDATA%\grab\saveto`, beside the pins (a configuration elsewhere keeps
  its own, see [grab.conf](#grabconf)), encrypted for your Windows account (DPAPI) as the pins are,
  with each server's login folder as grab last learned it. It can't be read or edited by hand, and
  another Windows account can't read it, nor your own on another PC. The file goes when the last
  rule does.
  - A rules file that can't be read (damaged, or another account's) is kept as
    `saveto.bad-<date>-<time>`, the rules start empty, and the window says so once: "The save-to
    rules couldn't be read (…), so they start empty; the old file is kept as …". One that can't be
    opened at all (another program holding it) is left as it is, and no rule can be changed until
    it can be read.
  - A rules file of a newer grab is shown and never written over: each change says "These rules
    were saved by a newer grab: update grab to change them."
  - A download with the `grab` command (and `grab server list`) only reads the file: one it can't
    read is a note ("grab: note: the save-to rules couldn't be read (…); going on without them"),
    and it downloads as if there were no rules. `grab server remove`, `add` and an `edit` to another
    login change it as said under Servers, and set a file they can't read aside as the window does.
- **Older grabs** (0.29 and before) don't read the file: after going back to one, downloads go to
  Save to again, and the rules come back with the next update. An older `grab server remove`
  leaves that server's rules in the file, hidden, until a server of that name is added again,
  which drops them. A download of a rule's own server folder (downloads/tv, into E:\Series) is
  marked `"dirIsDest"` in queue.json: an older grab that resumes it puts it in E:\Series\tv
  instead, and drops the mark when it saves queue.json, so the download stays there after
  updating again. Other downloads keep their folders either way.
- **On the command line,** `grab NAME` without `DEST` sends the picks under a rule to their rule's
  folders and asks only about the rest; a `DEST` always wins, and `grab NAME .` saves into the
  current folder (see [Usage](#usage)). `grab server list` shows each server's rules. Rules are
  made only in the window: there are no rule commands, and no switch to ignore them (a `DEST` does
  that).
- Uploads aren't affected, and Play and previews save nothing.

### Changing files on the server

Browse can change a server's own files too: rename them, make folders, move and copy them within
the server, and delete them, from the right-click menu or with Explorer's keys. grab does only
what you ask: nothing is deleted without a confirmation, and nothing is replaced unless you
choose so.

- **Right-click menus:**
  - **On a row** (a file or folder of the open folder, or a search result): Cut, Copy, Paste,
    Rename… and Delete…, and Properties at the end. On a folder row Paste goes into that folder;
    on a file row it is **Paste into** *the open folder*. With several rows selected, Cut, Copy
    and Delete take them all; Rename and Properties take one at a time.
  - **On the list's empty part:** Paste and New folder… into the open folder, and its
    Properties.
  - **On search results** (All servers' too) Cut, Copy, Rename, Delete and Properties work, each
    result on its own server and path; the rows picked must be of one server. Paste and New
    folder need a folder you have open, and say so in search results.
  - An entry that can't be used now is greyed, and hovering it says why ("Nothing to paste: Cut
    or Copy files or folders first").
- **Keys**, as in Explorer: **F2** renames, **Del** deletes, **Ctrl+X** cuts, **Ctrl+C** copies,
  **Ctrl+V** pastes into the open folder, **Ctrl+Shift+N** makes a new folder and **Alt+Enter**
  shows Properties (the open folder's when no row is picked); **Esc** lets go of what Cut or
  Copy holds, before it unselects anything (in search results it unselects, then closes them;
  see [Selecting rows](#selecting-rows)). They work only in the file list
  (Browse's rows and search results), never while you type in a box. Del keeps its own meaning
  in the Downloads table (cancel or skip), in the recent searches (remove one) and in Quick
  access (unpin), and F2 in Quick access renames the pin, not its folder.
- **Cut, Copy and Paste** move or copy files and folders within one server.
  - Cut or Copy holds the rows in grab, not on Windows' clipboard: the status bar says "2 items
    ready to paste · Esc clears" (hover it for their names), and cut rows show faded until they
    are pasted. Paste in a folder of the same server moves them there (Cut) or copies them
    (Copy). A move that ran to its end lets go of them; a copy keeps them for more pastes.
    Files copied in Explorer don't paste here: to send files from this PC, see
    [Uploading](#uploading).
  - **A move is a rename on the server:** instant whatever the size, nothing copied, and a
    folder moves whole. A folder can't go into itself or a folder below it. A folder on another
    file system of the server (another disk; `/tmp` on many servers) refuses a move, saying so:
    grab moves only within one file system, so copy there and delete the original instead.
  - **A copy is made by the server itself** (SFTP's copy-data, where the server offers it:
    OpenSSH 9.0 and later): no byte comes through your PC, so it goes at the server's disk speed,
    not your line's. Folders are copied with everything in them, hidden files too, and merged
    into a folder of the same name there. Each file is copied to a temporary name of grab's
    beside its place (`.name.0a1b2c.grabpart`) and takes its name only when complete; it keeps
    its modified time and permissions (rwx). Links are made again as links pointing where they
    pointed, never followed; a server that won't make them skips them, saying so. On a server
    without copy-data (an older OpenSSH, such as Ubuntu 22.04's 8.9 or RHEL 9's 8.7) Paste of
    what you copied is greyed, saying "Main doesn't copy files itself (its SSH server is older
    than OpenSSH 9.0)", and Ctrl+V says the same; nothing is looked at or asked. grab learns it
    when Browse opens the server. A cut still pastes there: a move is a rename, which any server
    does.
  - A copy cancelled, or ended by a failure, keeps the files it finished and removes its
    temporary files and the folders it made that are still empty.
  - A file copied and pasted in its own folder is a name taken like any other (Keep both makes
    "report (2).txt"); a folder can't be copied onto itself.
  - **Copies between servers aren't supported yet:** Paste on another server is greyed, "Not
    yet: copies between servers". Download, then upload, does it meanwhile.
- **Names already taken:** Paste first looks at the folder it goes into ("Looking at holiday and
  tv…" in the status bar, with Cancel). When none of the names is there, it goes at once.
  Otherwise the uploads' question opens (see [In the window](#in-the-window) under Uploading),
  worded for the server: "5 already there: 3 the same, 2 newer", the first 200 listed with the
  one copied or moved beside the one already there, sizes and times. **Replace**, **Replace if
  different**, **Replace if newer**, **Skip** or **Keep both** (put beside it as "name (2)"),
  for all of them or file by file, starting on Skip; the dialog says what happens ("2 replaced,
  3 skipped"). Cancel changes nothing ("Paste cancelled: nothing changed"). A paste asks each
  time: there is no "Always do this".
  - A folder is never replaced, and a move never merges two folders: a folder moved onto one of
    its name is skipped ("a folder of that name is there, and folders are never replaced"), or
    put beside it with Keep both. A copy merges into it instead, and asks about the files in it
    that are there already.
  - A folder pasted onto a file of its name goes only with Keep both, beside it.
  - A name that turns up after the look follows the choice for all (skipped when nothing was
    asked).
- **Rename and New folder** open a small dialog with the name. Rename picks a file's name
  without its extension, as Explorer does; New folder starts with "New folder" ("New folder
  (2)" when that is taken), and its button is Create. A name that can't be one (empty, "." or
  "..", or holding a /) is said as you type. A name already taken says so ("notes.txt is
  already taken in /srv") and keeps the dialog open: Rename never replaces anything. A folder
  renames at once, whatever it holds. Afterwards Browse selects the renamed item or the new folder,
  unless two or more rows are selected or you select several by their boxes: then the selection
  stays and only the cursor goes there, and a selected row keeps its selection under its new name.
- **Pinned folders and save-to rules follow:** a folder in [Quick access](#quick-access) or with a
  [save-to rule](#save-to-rules) that you rename or move (with Keep both's new name too), or that
  holds such folders, takes its pins and rules along to the new place; a copy leaves them. A
  delete unpins what it deletes (below), and keeps the save-to rules.
- **Delete** asks first: "Delete holiday?", the first names, what goes ("1,204 files, 3 links and
  25 folders · 3.2 GiB"; folders are counted first, with their progress) and "From Main, for
  good: a server has no Recycle Bin to bring it back from." Delete is red, and Cancel has the
  focus.
  - **Pins go too:** when what goes is pinned in [Quick access](#quick-access), or holds pinned
    folders, the dialog says so ("tv is in Quick access: its pin goes too."), and a delete that
    runs to its end unpins them ("Deleted …; unpinned tv"). One that ends early, cancelled or
    refused, keeps every pin.
  - **Deleting is permanent:** a server has no Recycle Bin, and grab keeps no copy.
  - Everything inside a folder goes, hidden files too. A link is removed itself, never what it
    points to, and a folder is never entered through a link.
  - Every folder is listed before anything is removed: when one below can't be read, the dialog
    says so and nothing is deleted. A refusal midway ends the delete, saying what went and what
    is left; Cancel stops it between files ("Delete cancelled: 1,204 files deleted, 821 still
    there").
- **Read-only servers:** a server that reports its storage read-only for your account (a
  read-only Storage Box sub-account, say) has Cut, Paste, Rename, Delete and New folder greyed,
  with the reason as a heading above them: "Box.Guest is read-only for this account". grab
  asks when Browse opens the server, and ⟳ asks again. Elsewhere grab tries, and a refusal
  comes in plain words: "Main doesn't let this account write in /srv", "Main:/srv/x is no
  longer there".
- **One change at a time**, in the status bar: "Copying holiday to Main:/srv · 1.2 of 3.4 GiB",
  "Deleting 1,204 of 2,000 files", with **Cancel**, which stops it where it is (between files,
  or between pieces of a big file). Then the result shows for a few seconds: "Copied 500 files
  and 6 folders (912 KiB) to Main:/srv/tv", with what was skipped or failed and the first
  reason (hover for each one); a failure stays longer, in red.
  - Another change asked for meanwhile (a rename, new folder, paste or delete) is refused,
    saying which one runs ("Copying holiday is still going: wait until it ends, or cancel it
    first"), over the progress for a few seconds. Properties, Folder size and the checksums
    aren't changes and run beside it.
  - **Closing the window** while a change runs keeps grab in the tray, as for downloads ("grab
    is still working: Copying holiday continues in the background…"), and the change goes on;
    grab quits by itself once it and any downloads have ended, as after the last download. The
    tray icon names it ("grab: copying holiday"), its notification says how it ended, and the
    tray's Quit asks first ("Copying holiday is still going. Stop it and quit?").
  - **Quitting** stops a change, which isn't kept over a restart, with the window already gone:
    a copy ends the piece of a big file it is in (each piece is sized to take well under the
    connection's timeout, 30 s unless set), then removes its temporary files and the empty
    folders it made, and grab waits for that (at most that timeout, two minutes at most, and
    five seconds more); a rename, move or delete stops between its requests (five seconds at
    most), and so does a copy when an update closes grab. What a copy cut off couldn't remove
    (grab ended meanwhile, or was ended, the server out of reach) is remembered with the
    uploads' leftovers and removed the next time grab starts: its temporary
    `.name.0a1b2c.grabpart` files, known by their names, and the folders it made, only those
    still empty (a folder holding a file it finished stays, with the file).
- **Paths in use are left alone:** a file or folder that a download or upload of that server
  uses (running, queued or paused), or that Play streams, can't be changed or copied, nor a
  folder holding one, nor anything inside a folder being downloaded or uploaded (so a file an
  upload is still writing is never copied half-done): "Main:/srv/tv is
  being downloaded: wait until it ends, or cancel it first". Play holds a file until grab frees
  it, five minutes after the player's last read ("… is playing: stop playing it first"). A path
  reached through a link counts as the place it leads to.
- **Properties** (one item at a time, or the open folder) shows the name and where it is, its
  type (file, folder, a link to a file or folder, or to nothing when its target is gone), a
  link's target as stored, a file's size, the modified and accessed times, the permissions
  (`rwxr-xr-x` and `755`), the owner and group (by name where the server gives them, else by
  number) and the free space this account has there. It changes nothing, and works on
  read-only servers too. On buttons, each with Cancel:
  - **Folder size** counts everything inside, hidden files too, never through links: "3.2 GiB
    (3,435,973,837 bytes) · 1,204 files, 3 links, 25 folders"; folders that can't be read are
    said and not counted.
  - **MD5** and **SHA-256** of a file (or of a link's file), computed by the server (`md5sum`,
    `sha256sum`) over grab's SSH connection; a server or account without them says why.
- **Browse and search show a change at once:** the folders it changed are listed from the
  server again, search results drop what was moved, and what was deleted when the whole delete
  ran to its end (after a cancelled or refused delete they keep its rows: search again to see
  what is left), and show renamed items by their new names, and the server's file list is fetched again, so later searches find the new names.
  A preview of a changed file is fetched anew.
- **The login folder and `/` are kept:** the server's top folder (`/`), the login folder and a
  folder holding the login folder (`/home` for `/home/you`) can't be cut, renamed, moved or
  deleted, however the path is written or reached (`/home/you` from `/home`, `.`, `/home/./you`,
  or through a linked folder, as `/home/you` with `/home` a link to `/usr/home`): their
  entries are greyed, saying why ("the login folder can't be renamed, moved or deleted"), and
  F2, Del and Ctrl+X say the same; grab refuses them on the server's side too, before sending
  anything. The login folder and `/` can't be copied either (Paste says so), and
  nothing is copied or moved into itself under another spelling. A folder inside the login
  folder is like any other.
- **Not supported:** copies and moves between servers (not yet), moves onto another file system
  of the server, undoing a change (there is no Ctrl+Z), changing permissions or owners, making
  links, and changes from the command line (no `grab rm` or `grab mv`).

### When done

Each download can do something of its own once it is done: open, move to a folder, or show itself in
Explorer. It is chosen in the download's right-click menu while it is still to finish; each
download keeps its own choice (there is no default for new downloads, and the grab command has no
When done).

- **Choosing:** right-click a download that is queued, running, paused or failed and point at **When
  done ▸**: **Open**, **Move to…** and **Show in Explorer**, each checked while it is on. Uploads and
  finished downloads don't have it (a finished one has Open and Show in folder already). From the
  keyboard: Shift+F10 or the menu key, ↓ to When done, → or Enter to open it, ↓ and ↑ to an item,
  Enter or Space to choose it, ← or Esc to go back.
- **Several at once:** with several rows selected, When done acts on those that can take it, and
  says how many when some are left out ("When done (4 of 6)"). An item is checked when it is on for
  all of them and shows a dash when it is on for some; choosing a checked one turns it off for all of
  them, a dash or an empty one turns it on for all.
- **Move to…** opens the folder picker ("When done, move to") and sets that folder for all of them.
  Once set, the item reads "Move to E:\Series" ("Move to (2 folders)" when they differ); choosing it
  again picks another folder, and **Don't move** clears it. grab doesn't create the folder: one that
  isn't there when the download is done leaves it where it is ("Not moved: E:\Series isn't there.").
- **The row's tooltip** (over its Status) says what it will do: "When done: move to E:\Series, open,
  show in Explorer".
- **The order, once the download is done:** Verify (while it is on, see [Settings](#settings)), then
  Move, then Open and Show, on where the download ended up. A download that fails or is cancelled
  does none of them. A folder that fails because of some of its files opens and shows what it has
  (once no retry by itself waits for it), but moves only once Retry brings the rest in; after Don't
  move it no longer says it will.
- **What moves:** the download itself: the file, or a folder download's folder. A save-to rule's own
  folder, which other downloads share, never moves, and one that another download still writes into
  stays ("Not moved: another download still goes into it.").
  - On the same drive the move is a rename, at once.
  - To another drive it is a copy: the row says "Moving 45%", and the original is removed only once
    the copy is complete and its size checked. The copy needs its size plus 64 MiB free there;
    without it, "Not moved: …", and everything stays where it was. One move runs at a time; the
    others say "Waiting to move".
  - Afterwards the row says "Moved to E:\Series", the folder under its name is the new one, and its
    Open, Show in folder and Copy path go to the new place.
- **A file or folder of that name already there:** the move waits, "Move paused", with the words under
  the row ("film.mkv is already in E:\Series. Resume to choose: replace it, keep both, or skip.").
  Resume asks: **Replace** puts it in place of the one there (a folder's files go into that folder,
  replacing files of the same name and leaving everything else in it); **Keep both** moves it in as
  "name (2)"; **Skip** leaves it where it is. A file never replaces a folder, nor a folder a file:
  Replace is greyed then. The question doesn't hold the queue's end, as a download's doesn't.
- **Not moved:** a folder that isn't there, a full drive, Skip, or a copy that failed leave the
  download where it was: the row says "Not moved", with why under it, and Open and Show still run
  there. The Failed filter shows it.
- **Pause, Resume and Cancel** act on a move as on a download: the row's buttons, its menu (Pause
  move, Resume move, Cancel move), and Pause all, Resume all and Cancel all (its question says moves
  stop too). Pause stops a copy and removes what it had copied, so the bar shows the whole
  download again; Resume moves it from the start. Cancel stops it for good: the download stays
  where it was, "Done · not moved", and nothing more runs. Clear finished leaves a row whose move
  waits, runs or is paused.
- **grab closing:** a move still waiting or running comes back "Move paused" at the next start, and
  Resume moves it; after an update's restart it goes on by itself.
- **Programs never run by themselves:** Open on a program, a script or an installer (as under "A
  program asks first" above) doesn't happen: "Not opened: it's a program. Open it from the row.",
  under the row. A folder opens in Explorer.
- The "Downloaded" notification says where it went ("Downloaded and moved", "Moved to E:\Series"),
  or why it wasn't moved. While a download is being moved, the queue isn't over (see [When the queue
  ends](#when-the-queue-ends)) and the PC is kept awake.
- grab.log has `when done` lines: the move (from, to, done or why not), open and show (see
  [Logging](#logging)).

### When the queue ends

grab can close itself, or put the PC to sleep, hibernate it or shut it down, once the queue has
nothing left to do: a choice for one evening, made in the Downloads head or the tray icon's menu.
The `grab` command has the same as `--then` (see [Usage](#usage)).

- **Choosing:** **Then: Do nothing ▾** in the Downloads head, just before Pause all, opens **Do
  nothing**, **Close grab**, **Sleep**, **Hibernate** and **Shut down** (Enter, Space, ↓ or ↑ open
  it from the keyboard). While one is set, the control is green with the action in bold ("Then:
  Sleep"), and its tooltip says "When the queue ends (once): Sleep. Paused rows and failures don't
  hold it."; below 900 pixels it is a power icon, green while set. The Downloads panel hides while
  the list is empty: the tray icon's menu has the same choices under **When the queue ends**, the
  one set checked, and the tray tip ends in "then sleep" while one is set ("grab: 2 downloading,
  43%; then sleep").
- **Only what this PC can do:** Sleep needs a sleep state, Hibernate a hibernate state with
  hibernation on, and all three the account's right to shut the PC down. The window's menu shows the
  others greyed, with the reason as their tooltip ("This PC uses Modern Standby; grab can't put it
  to sleep.", "Hibernation is off on this PC.", "Windows doesn't let this account shut down or sleep
  the PC."); the tray menu leaves them out. **Shut down** is greyed while someone else is signed in
  to this PC ("Someone else is signed in to this PC, so grab won't shut it down."), since it would
  end their session; Sleep and Hibernate stay, as their session comes back on waking. Who is signed
  in is looked at again as either menu opens and as the countdown would start. A choice the PC
  can't take is refused beside the Downloads head's summary for 8 seconds (or in the banner).
- **Once:** after grab acts, after Cancel, and at every start, the choice is back to Do nothing.
  Nothing about it is saved.
- **What ends the queue:** nothing left for grab to do by itself: no download or upload queued or
  running, no failed transfer waiting to be tried again by itself (see "Try failed transfers again
  by themselves" under [Settings](#settings)), no change on a server going on, no finished download
  being moved to its folder, no update being installed.
  - Paused rows, rows waiting for your answer (a file already there) and failures don't hold it: a
    question at 3 am doesn't keep the PC on, and you find that row paused in the morning.
  - Play doesn't hold it either (a stream can sit paused for hours); the countdown says "Play is
    still streaming." while a player is reading a Play (a paused player that keeps its connection
    counts) or one is starting, so whoever is there can Cancel. 15 seconds after a player's last
    request ended it no longer counts.
  - Another grab holds it: while a `grab` command or `grab upload` on this PC transfers, the window
    waits for it, and the command's `--then` waits for the window the same way.
- **Only an end by itself:** the countdown starts only when at least one row ended by itself since
  the choice was made (done, failed), and the last row to stop wasn't stopped by you. Pause all,
  Cancel all, Clear finished, Pause or Cancel on the last row, Stop (trying again), and a folder's
  files paused or skipped never start it: someone is at the PC then. The choice stays set for the
  next end. A choice made while nothing runs waits for a real end. A run with failures still acts:
  the countdown says how many failed.
- **The countdown,** 60 seconds unless **Countdown before grab acts** in Settings → Transfers says
  otherwise (10 seconds to 5 minutes; see [Settings](#settings)), shows over everything in the
  window, an open dialog too, and brings the window out of the tray or up from the taskbar without
  taking the focus (its taskbar button flashes):
  - "The queue is done", what it came to ("12 downloaded, 2 uploaded, 1 failed."), the notes ("1
    download waits for your answer.", "Play is still streaming.") and "The PC goes to sleep in
    0:47." ("grab closes in", "The PC hibernates in", "The PC shuts down in"; 5 minutes is "5:00");
  - **Sleep now** (Close now, Hibernate now, Shut down now) and **Cancel**, which has the focus; Esc
    is Cancel. Nobody answering, it goes ahead at 0;
  - the tray tip says "grab: going to sleep in 0:45", and the tray menu has Cancel sleep and Sleep
    now first; when the window isn't in front, a notification says "grab: the PC goes to sleep in
    1:00".
- **What stops or drops it:**
  - the queue busy again (a download added, a Resume, a Retry, another grab busy) stops the
    countdown and keeps the choice: the next end counts down again;
  - the PC sleeping meanwhile (someone put it to sleep, or it slept by itself), or grab's once-a-
    second step coming more than 10 seconds after the one before (the clock set forward or back),
    drops the choice, with or without a countdown, back to Do nothing: it never acts late, when the
    PC wakes. With Keep the PC awake on (below), Windows' own sleep for being idle is held off
    while a countdown runs; with it off, a countdown longer than Windows' idle time can end that
    way;
  - Windows ending the session (someone signing out, a restart someone started, an installer)
    drops it too, and grab saves and quits as always.
- **The actions:**
  - **Close grab** quits grab, a real quit, not a hide in the tray.
  - **Sleep** and **Hibernate** put the PC to sleep or hibernate it, with wake timers left working;
    grab is there when it wakes, with Do nothing.
  - **Shut down** asks Windows for a planned power-off, as `shutdown /s` does without `/f`, and never
    force-closes an app. Programs with nothing to keep close as in any shutdown; one with unsaved
    work holds it at Windows' "closing apps" screen until someone answers it. With unsaved text in
    an editor, the PC stays on at that screen until you come; if you choose Cancel there, the
    programs that had already closed stay closed (Windows 11's Notepad closes, and keeps its unsaved
    tabs for next time).
  - Before acting grab saves its downloads and settings. Closed to the tray when the countdown
    started, it acts and then leaves as it would have (after Sleep or Hibernate, once the PC wakes).
  - If Windows refuses, the window says why ("Windows didn't let grab put the PC to sleep: …"),
    and so does a notification when the window isn't in front.
  - There is no Log off or Restart, and no power action after a single download: pause the others
    and choose one.
- **`GRAB_NO_POWER=1`** in grab's environment: neither the window nor the command ever sleeps,
  hibernates or shuts down the PC, whatever was chosen; the countdown still runs, and grab.log's
  `power` line says `not done: GRAB_NO_POWER is set`. Close grab still closes. Debug builds never
  act either.
- grab.log has `queue` lines (the choice, the countdown, a stop or a drop and why, the act) and
  `power` lines (the act, waking up, a refusal) (see [Logging](#logging)).
- **Keep the PC awake while grab downloads or uploads** (Settings → Transfers → Sleep; on by
  default, gui.json `"keepAwake": false` when off): while grab has something to do by itself (a
  download or upload queued or running, a failed transfer waiting to be tried again, a finished
  download it moves to its folder, a change on a server, an update), and while the countdown runs
  when the queue ends, Windows doesn't put the PC to sleep for being idle, so a download isn't cut
  in the middle and the countdown runs to its end.
  - The countdown's hold goes when it is cancelled, stopped (the queue busy again: the transfers'
    own hold takes over) or dropped, and just before grab acts: nothing of grab's is held while it
    puts the PC to sleep, hibernates it or shuts it down.
  - The screen can still turn off, and the lid, the power button and Start → Sleep work as always.
  - `powercfg /requests`, in an administrator prompt, lists grab's program under SYSTEM with "grab
    is downloading" (also while it uploads), or during a countdown "grab is counting down to sleep"
    ("... to close", "... to hibernate", "... to shut down"); grab.log has `power` lines, `keep
    awake` with `on` or `off` and that reason.
  - The `grab` command follows the same switch while its picks transfer (but not while it waits for
    your answer) and during `--then`'s countdown.

### Settings

Settings (the gear, or Ctrl+,) takes Browse's place above Downloads, which stays as it is (the
grip between them works as in Browse). Its categories are listed on the left and their pages
shown one at a time on the right, each scrolling on its own: **Servers**, **Connection**,
**Transfers**, **Interface**, **Language**, **Updates**, **Logging** and, set apart, **About**.
**Open grab.conf**, at the foot of the list, opens the settings file itself in your editor, as
`grab config` does, for what has no place on the pages: how searches go (`find`, `skip_hidden`)
and the other keys in [grab.conf](#grabconf). Settings opens on the category shown last while
the window is open (Servers at first).

- **Changes count at once.** A switch, a choice or a list is saved as soon as you change it. A
  number (and Transfers' replacement character) is saved when you press Enter or leave its box,
  as the speed limits' boxes are: while it holds what you typed it looks pending, a value grab
  can't take says why under it, and Esc puts back the saved one. "✓ Saved" shows at the top for a
  moment once grab has written the change; a change it couldn't write says "Not saved:" and why,
  in red. For a grab.conf key (Connection's times and tries, the replacement character, Logging)
  the old value comes back; the window's own settings (Appearance, Checksums, Files at once,
  Sleep, the countdown when the queue ends, Uploads, the speed schedule, the update check, folders
  listed from the server, the date and size formats, trying again by itself) keep the new value
  until grab closes. **Default**, beside a number you set, goes back to grab's own (for a grab.conf
  key, its line is removed). Only the server form has a Save and Cancel.
- **Find a setting**, the box above the list (Ctrl+F in Settings), lists up to 10 settings as you
  type: those whose name or category match first, then those whose hint or other words for them
  do (timeout, SSL, cipher, retry, reconnect, KiB, proxy, jump host, destination, theme, log,
  version...),
  each as "Connection › Give up if nothing comes for". ↑/↓ and Enter, or a click, open the
  setting's page with the setting outlined for 2 seconds, and the box empties. Nothing found says "No
  setting matches “xyz”". Open grab.conf is found as "Advanced › Open grab.conf".
- **Keys:** opening Settings puts the cursor in Find. In the list, ↑/↓ (round at the ends), Home
  and End pick a category, and its page shows at once. Anywhere in Settings, Ctrl+Tab or Ctrl+PgDn
  goes to the next category, Ctrl+Shift+Tab or Ctrl+PgUp to the one before, and Ctrl+F to Find.
  Esc empties Find when it holds text, else cancels an open server form, else closes Settings;
  ← Back, Alt+← and the keyboard's Browser Back key do the same, and Ctrl+, closes Settings too.
- **Links into Settings:** Add server in an empty Browse opens Servers with the form, the notice
  after an import of servers opens Servers, the status bar's speed schedule hint opens
  Transfers at the schedule, and the Save to field's Rule tag opens Transfers at the save-to rule.

**Servers**

- **The servers**, managed as `grab server` does: Add server (at the page's top right), and on
  each server's card Test, Trust… (Host key… once its key is pinned: it reads the key again and
  says whether it is the trusted one), Edit, Make default and Remove (Remove drops the server's pins
  in Quick access and its save-to rules too, as its dialog says, and its Save-to folder; Edit
  keeps them all). Adding a server, or changing how grab logs in to one, logs in once with what you
  typed and writes nothing until that works. A new address shows its host key fingerprints first,
  unless the key there is one grab trusts already; a changed key gets a warning instead. When the
  login fails, the form says why under the field at fault and stays as you typed it: change it and
  Save, or choose **Try again** for the same details (Enter doesn't log in with them again, as
  servers count failed logins). **Save anyway** saves the server all the same, also one that is
  down right now. A saved
  password stays with the user, host and port it was typed for: changing any of them asks for it
  again. A server without connection details (one grab couldn't import, see
  [Servers](#servers)) opens with Edit to fill them in. A server grab won't connect to says "Not
  usable" and why on its card (see [Servers grab won't connect to](#servers-grab-wont-connect-to)),
  a server with a proxy says which ("· through the SOCKS5 proxy 127.0.0.1:9050"), one with a jump
  host names it ("· through Main") and a jump host the servers that go through it ("· jump host for
  Box, Lab"), a server's own connection keys show on its card ("bind 10.0.0.2"), so do the
  connections grab goes by ("up to 12 download connections (automatic)"), with **Forget** beside
  a limit grab learned from the server's refusals (see Connections per server, under
  [GUI](#gui)), and the settings' one-time notes (see
  [Notes about settings](#notes-about-settings)) show once in the notice above the search.
- **The form** (Add or Edit) is a page of its own, "Servers › Add a server" or "Servers › Edit
  Main", with Save and Cancel. It stays as you typed it while you look at another category (its
  passwords go when the window is hidden to the tray); Esc
  or ← Back cancels it, from any category. It holds the login, the route (the Connect row:
  Directly, SOCKS5 proxy, HTTP proxy or Another server, see [Through a proxy](#through-a-proxy)
  and [Through a jump host](#through-a-jump-host)), the search folders, the depth and the
  connections, and last a **Connection** group with the server's own values, where blank means
  Settings → Connection's:
  - **Connect from** (`bind`): the address on this PC its connections leave from, such as a VPN's;
    blank: any. Through a jump host it is greyed: the jump host's own is used.
  - **Connecting: give up after [ ] seconds** (`connect_timeout`): 0 (no limit) to 86400.
  - **No data: give up if nothing comes for [ ] seconds** (`io_timeout`): 1 to 86400.
  - The times take whole seconds or seconds to the millisecond (`1.5`), and go into the server's
    section as `45s` (`1500ms` for 1.5, `off` for 0); a blank one removes its line.
    A time grab.conf holds in another form (`1m30s`) shows as 90 and stays as written unless you
    change it. A value grab can't take says why under its field before anything is saved.
    `grab server add` and `edit` don't ask for these three: there they are grab.conf lines (see
    [Connections](#connections)).
  - **Jump host: Use only as a jump host** (`jump_only`): keeps a server that other servers go
    through out of Browse, All servers and searches (see
    [Through a jump host](#through-a-jump-host)).
- **Test** logs in as downloads do and says what it found, ending with what the server agreed to:
  "✓ Connection OK · home folder listed · searches with find (GNU find) · checksums: md5sum ·
  agreed: curve25519-sha256@libssh.org · ssh-ed25519 · chacha20-poly1305@openssh.com", the key
  exchange, the host key and the cipher (and the integrity method, beside a cipher without its
  own). `grab server test` ends with the same, separated by spaces (", agreed:
  curve25519-sha256@libssh.org ssh-ed25519 chacha20-poly1305@openssh.com").

**Connection**

The defaults for every server, kept in grab.conf's `[grab]`, so the `grab` command follows them
too (see [Connections](#connections)). A run's `--contimeout` or `--timeout` wins, then the
server's own value (Servers, Edit), then these, then grab's own.

- **Give up connecting after [30] seconds** (`connect_timeout`, 0 to 86400): the time to reach a
  server and finish the SSH handshake; 0 means no limit, as long as Windows keeps trying. Through
  a proxy, a server without a time of its own takes at least 2 minutes, since Tor and other
  proxies are slow to connect: the larger of this one and 2 minutes (0 stays no limit).
- **Give up if nothing comes for [30] seconds** (`io_timeout`, 1 to 86400): when a server sends
  nothing for this long, grab closes that connection, and a download or upload tries again and
  goes on from where it was. A short time can cut a slow server off (a Storage Box under load); a
  long one holds a dead connection that long. A search, or verifying a file, keeps its link alive
  with keepalives while the server works instead.
- **Tries again before failing [6] times** (`retries`, 0 to 30): how many times in a row a
  download or upload tries again after its connection fails, before it fails. It waits 2, 4, 8,
  16, 30 and 30 seconds between tries (about 1.5 minutes in all), then 30 seconds each (30 tries
  take about 13.5 minutes); the page shows the waits for the number in the box. Any progress
  starts the count again, and 0 fails at the first error. A transfer takes the number when it
  starts (which first connections the tries cover: [Connections](#connections)). A refused
  login (a wrong password, a changed host key) is never tried again, since servers may ban an
  address after a few failed logins; a busy server, which refuses connections, is asked again for
  up to 5 minutes, and that isn't counted here.
- **Try failed transfers again by themselves** (off by default; 3 times, 5 minutes apart when
  on; 1 to 10 times, 1 to 60 minutes): a download or upload that failed by its connection (the
  network, a timeout, a proxy) waits and tries again, its row saying "Failed · trying again in 4
  min (2 of 3)" with **Retry now** and **Stop**. Never one that failed for a refused login, a host
  key, a refused permission, a full disk or a file that is gone.
  - **One try at a time on each server**, so a server that is down isn't asked again and again:
    the others that failed there wait for its outcome. When it gets through, they all go, as At
    once and the server's connections allow; when the server is still out of reach, they wait
    another round, which isn't counted; when it answers otherwise (a refused login), none of them
    is tried again by itself.
  - A folder tries again only its files that failed by their connection. A folder upload that
    failed before its files started (looking at the server, making its folders) isn't tried again
    by itself.
  - **This window only, and not over a restart:** a failed row the window brings back after a
    restart waits for Retry, and the `grab` command ends with its failures (a scheduled run is
    run again by its schedule). Kept in gui.json as `"autoRetry"`.
- **Security (SSH)**, read only: grab connects over SSH (not SSL/TLS) and offers only current
  methods, best first: key exchange (ML-KEM-768 with X25519, Curve25519, ECDH, Diffie-Hellman with
  SHA-256 or SHA-512), ciphers (ChaCha20-Poly1305, AES-GCM, AES-CTR), integrity (HMAC-SHA2-256 and
  -512) and host keys of the types you trusted (Ed25519, ECDSA, RSA with SHA-2). Never offered:
  SHA-1, DSA, CBC ciphers, old Diffie-Hellman groups; compression isn't built in. Nothing here can
  be changed, so nothing can be weakened. Test in Servers says what each server agreed to.

**Transfers**

- **Files at once** (1–8, default 4): how many files download or upload at the same time, each
  file of a folder counting. It is At once in Downloads (changing one changes the other), which
  the `grab` command follows too; gui.json keeps it as `"parallel"`.
- **Checksums:** Verify downloads and uploads against the server's checksum (see Verify downloads,
  under [GUI](#gui)).
- **Sleep:** **Keep the PC awake while grab downloads or uploads** (on by default; it also keeps
  the PC awake through the countdown when the queue ends; see
  [When the queue ends](#when-the-queue-ends)); Find a setting finds it as "Keep the PC awake"
  ("sleep", "awake", "standby"...). Which action grab takes
  when the queue ends isn't a setting: it is chosen each time (only the countdown's length is,
  below).
- **When the queue ends:** **Countdown before grab acts [ 60 ] seconds**: how long the countdown
  before Close grab, Sleep, Hibernate or Shut down lasts, the same for all four, from 10 to 300
  seconds (5 minutes). It is saved when you press Enter or leave the box; a number outside that
  range (or not a whole number) says "Type a whole number of seconds from 10 to 300 (5 minutes)."
  under the box and the old one stays, and Esc puts the old one back. The next countdown takes it at
  once; one already going keeps its length. The `grab` command's `--then` waits as long. With Keep
  the PC awake on (above), Windows doesn't put the PC to sleep for being idle during a countdown;
  with it off, it may before the countdown ends, and then grab does nothing when the PC wakes. Find
  a setting finds it as "Countdown before grab acts" ("countdown", "wait", "delay", "timer", "shut
  down"...).
  gui.json keeps it as `"queueEndCountdown"` (seconds) when it isn't 60; an older grab ignores it.
- **Uploads:** When a file is already on the server: Ask, Replace, Replace if different, Replace if
  newer, Skip or Keep both (see [Uploading](#uploading)).
- **Names Windows can't use** says what grab does with them: look-alikes (a:b is saved as a：b and
  what? as what？, a control character as a symbol such as ␉, a name that ends in a period or a
  space ends in ． or ␠, and CON becomes CON_; see Download, under [GUI](#gui)).
  - **Replace them with [ ]** (blank by default: the look-alikes) puts one character of your
    choice, such as `_`, in place of `\ / : * ? " < > |` and the control characters, in downloads
    added from then on, in the window and the `grab` command; beside it, "a:b → a_b" shows what
    it does. The rest keeps its rules: a period or space at a name's end becomes ． or ␠ (a
    replacement space too), device names and names shaped like 8.3 short names get their `_`
    (`CON:` becomes `CON_`), and bidi controls are left out. Uploads aren't affected, and previews
    and Play save nothing to name.
  - It takes one character, which can't be one of those nine, a period (a:exe would become a.exe,
    a program) or one that can't be seen (a control character, an invisible one such as a
    zero-width space, a bidi control, or an accent on its own). A space can: in grab.conf it is
    written in quotes, `name_replace = " "`.
  - **What it costs:** files already saved under the other names aren't recognised, since grab
    doesn't look for a file under them: they download again. And two names can become one: a:b
    and a?b are both a_b, so the second is saved as `a_b (2)`, in a folder, among the `grab`
    command's picks, and among the downloads in the window's list that haven't finished (against
    a finished or cleared one, the second is a file already there, asked about as any).
  - **Softened where grab can:** a download keeps the names it was added with (queue.json keeps
    them), so Resume, Retry and a restart go on from its partial file whatever the setting says
    now, and the same file added again into the same place while its row is in the list is that
    download. Only a partial file the `grab` command began under the other names starts over (the
    command has no list that keeps names).
  - Kept in grab.conf's `[grab]` as `name_replace`. `grab -n` lists, under a folder's line, each
    file saved under another name than the server's (see [Usage](#usage)).
- **Disk space** has nothing to set: before a download starts, grab makes sure the drive has room
  for it and for what the downloads already queued there still need, and asks when it hasn't (the
  `grab` command stops and says so). The file being downloaded gets its full size at the start,
  as a sparse file that fills as the data arrives, so nothing waits for Windows to write zeros and
  there's nothing to preallocate.
- **Save-to rules:** each server folder whose downloads always go to one folder on this PC, under
  its server, with Change…, ✕ and Add a rule (see [Save-to rules](#save-to-rules)).
- **Speed schedule:** the times that cap the speeds (see Speed schedule, under [GUI](#gui)).

**Interface**

- **Appearance:** Auto (follow Windows), Light or Dark; Auto by default. A choice applies at
  once, the title bar, scrollbars and fields too, with no restart, and the window opens in it
  from then on. Auto follows Windows' app mode (Personalization → Colors), also when it changes
  while grab runs. Windows' own dialogs (choosing a folder or a file, questions such as "Open a
  link?"), the tray icon's menu and notifications keep Windows' look whatever is chosen here,
  and the image viewer is dark in both. Kept in gui.json as `"theme"` (`"light"` or
  `"dark"`; absent: Auto); an older grab ignores it and follows Windows.
- **Folders: List each folder from the server when I open it** (off by default). Off, a folder
  opens at once from the server's file list (fetched again every 15 minutes), and ⟳ or F5 lists
  it from the server. On, every folder you open (a click, Up, Back and Forward, a crumb, a typed
  path, a pin, a search result's folder) is listed from the server: about 0.3 s each on a fast
  server, longer when grab has to log in first, and it takes one of the server's connections. The
  Contents column then has no item counts. A folder listed less than 5 seconds before opens from
  that listing (a double-click, Back then Forward), and All servers' top never asks a server.
  Kept in gui.json as `"browseLive"`.
  - **When the server can't be reached,** the folder opens from the newest rows grab has for it
    (the file list, or this window's last listing of it), and the bottom line says so: "from the
    file list, 5 min old: Main can’t be reached". For the next minute that server's folders open
    from the list straight away, rather than wait for it, until ⟳ or F5 lists one from it again
    (any listing that works ends the minute, the file list's refresh too). So only the first click
    waits for the connect timeout. A folder grab has no rows for (not in the file list, not listed
    before) still waits for the server, then shows the error.
- **F5**, whatever that setting, lists the open folder from the server, as ⟳ does (its tooltip
  says so): in Browse, when you aren't typing in a field, and not in Settings, a dialog or the
  viewer. Where ⟳ can't (All servers' top, search results, a folder still opening) it does
  nothing. Ctrl+F5 and Shift+F5 are left alone.
- **Dates and times:** **ISO** (`2026-11-30 14:05`, the default), which reads the same everywhere
  and sorts as text, or **Like Windows**: your own short date and time from Windows' Region
  settings, followed when you change them there. Each choice shows the time now in its format,
  and the hint names your patterns. Where seconds show (a row's tooltip, Properties), Like Windows
  uses your long time; month and day names come from Windows, in the forms your pattern uses.
  - Columns sort by the time itself either way. Browse's Modified column widens to fit the
    format's longest date (up to 220 pixels; past that a date ends in … and its tooltip has it
    whole).
  - grab's own messages in the window follow it too, such as the find check's "checked on
    <date>". Not followed: a calendar other than the Gregorian one. The speed schedule's times
    stay 24-hour `HH:MM`, as the schedule takes them, and the log's times are always ISO.
  - Kept in gui.json as `"dateFormat"` (`"windows"`; absent: ISO).
- **Sizes and speeds:** **KiB** (KiB, MiB and GiB, steps of 1024, as grab has always written them;
  the default), **KB like Explorer** (KB, MB and GB for the same steps of 1024) or **kB decimal**
  (kB, MB and GB, steps of 1000, as drive makers and many Linux tools count). The same size reads
  1.5 MiB, 1.5 MB or 1.6 MB.
  - Every size and speed the window shows follows it: Browse, the viewer, the Downloads table, the
    status bar and its graph, Properties, the dialogs and grab's messages (a download's free-space
    error, say). A message written before a change keeps its units until it is written again.
  - **What you type stays in MiB:** the speed limits and their texts, the speed schedule and the
    size filter take and say MiB/s and MiB in every choice, and while a limit shows beside the
    status bar's totals, the totals are in MiB/s too. Fixed limits of grab's own stay in its units
    (a pin's path of at most 4 KiB).
  - **Rounding:** a size just under a step, which one decimal would show as `1024.0 KiB`, is
    written in the next unit, `1.0 MiB` (and `1.0 MB`, not `1000.0 kB`), in every choice and in
    the `grab` command too.
  - Kept in gui.json as `"sizeFormat"` (`"explorer"` or `"si"`; absent: KiB).
- Dates and sizes are the window's only: the `grab` command keeps ISO dates and KiB, which scripts
  read. An older grab ignores `browseLive`, `dateFormat` and `sizeFormat`, and one that saves
  gui.json drops them.

**Language:** English, greyed: grab is in English only for now. Nothing is chosen or saved.

**Updates**

- **Check for updates once a day** (on by default; see Updates, under [GUI](#gui), for when it
  runs) and **Check now**, with its result beside it. Check now pressed while the daily check
  runs gets that check's answer. Kept in gui.json as `"updateCheck"`.
- Under them, when grab last got an answer and what it found, in the window's date format: "Last
  checked 2026-11-30 14:05 · grab 0.28.0 is the newest release." (or "… is available."), and
  "Never checked." before the first. A check since that got no answer is said in red ("The check
  on <date> failed: …") until one gets an answer.
- **What's new:** **Release notes** opens grab's releases on GitHub in your browser, or, once a
  check found the newest release, its own page ("Release notes for grab 0.28.0").
- **Privacy:** the check is one request to GitHub (api.github.com) for grab's latest release,
  made with Windows' curl.exe; an update downloads that release's files from GitHub the same way.
  GitHub sees your IP address, as any site you open does; grab sends nothing about you, your
  servers or your files. The `grab` command checks only when you run `grab update --check`.

**Logging:** **Write a log file** (off by default); the **Log file** with **Choose…**, **Open
folder** and **Default**; a status line ("Writing to C:\…\grab.log (2.3 MiB).", or in red why it
can't); **Older log files kept** (1 by default; 0 none, -1 all of them); and **Clear logs…**. The
window and the `grab` command both write the log; what it holds, and never holds, is in
[Logging](#logging).

**About**

- **grab**: its version ("grab 0.28.0", with "(debug build)" for one) and who made it, with links
  to grab's page on GitHub, its releases and its issues (where a problem is reported). They open
  in your browser, and grab opens only those three addresses from here.
- **Version info:** grab (x64), Windows ("Windows 11 Enterprise 24H2 (26100.2314)"), the WebView2
  Runtime, and the libssh2 and OpenSSL grab is built with. **Copy version info** puts them on the
  clipboard as one line, for a bug report, with nothing about your servers or files.
- **Licences:** grab's MIT License, and libssh2's, OpenSSL's and rclone's notices, each shown with
  **Show**. They also ship beside the programs: LICENSE and the licenses folder.
- **Folders:** the settings folder (**Open folder** shows grab.conf in Explorer) and the log folder
  (where Logging writes, or would).

## Configure

### Servers

```powershell
grab server add              # step by step: host, port, user, login, folders to search
grab server list             # each server's login, saved password, search, host key
grab server edit NAME        # the same questions, with the current answers as defaults
grab server test NAME        # log in as downloads, searches and verification do
grab server trust NAME       # pin a server's host key (one imported without it, or a changed one)
grab server remove NAME
grab server forget-limit NAME  # forget the connection limit grab learned from its refusals
```

Each server is a section of grab.conf with its connection details:

```ini
[box]
host = u123456.your-storagebox.de
port = 23
user = u123456
auth = password
```

- `auth = agent`: the keys loaded in the Windows ssh-agent (`ssh-add`); with `key_file`, only
  that key, told by the `.pub` file beside it, or all of them when the agent doesn't hold it or
  there is no `.pub` (grab.log then says so). With `agent_key = SHA256:...`, a key's fingerprint
  as `ssh-add -l` shows it, that key and never another: while the agent doesn't hold it, grab
  says so and doesn't connect. Edit keeps the line for as long as the server uses ssh-agent.
- `auth = key`: `key_file`, with its passphrase, if it has one, in grab's password store.
- `auth = password`: the password in grab's password store.
- `auth = stored_key`: a key an rclone.conf held inline (`key_pem`), imported into grab's store
  with its passphrase; grab's client logs in with it from memory, as it reads key files. Edit can
  switch it to a key file or ssh-agent.

How every connection to it is made (`bind`, `connect_timeout`, `io_timeout`, `max_connections`)
is in [Connections](#connections); a proxy it goes through (`proxy`) in
[Through a proxy](#through-a-proxy); a jump host it goes through (`jump`, and `jump_only` for a
server used only as one) in [Through a jump host](#through-a-jump-host); which servers grab
doesn't connect to, and why, in [Servers grab won't connect to](#servers-grab-wont-connect-to).

`grab server add` asks for:
- the server's host, port and user
- how to log in: a password, a key file (with an optional passphrase), or ssh-agent
- how to connect: directly, through a SOCKS5 or HTTP proxy, with its host and port, a user
  name if it wants one, and that user's password through the same hidden prompt (see
  [Through a proxy](#through-a-proxy)), or through another saved server, its jump host (see
  [Through a jump host](#through-a-jump-host))
- which folders to search

Then it:
- **pins the host key:** shows the server's fingerprints (ED25519, ECDSA and RSA, whichever
  it has; grab reads them itself, without logging in) and saves them to
  `%APPDATA%\grab\known_hosts` once you confirm, in place of any it held for that address. The key
  already trusted for another server there isn't asked about; one that has changed is taken only by
  the full word `yes` typed on a console, never from a pipe. From
  then on grab refuses a server that presents a different key, and a server without a pinned key
  isn't contacted at all until you trust it. Changing a server's host or port, or removing it,
  takes its keys out again unless another server uses the same host and port. A server that
  offers only old key types (SHA-1 `ssh-rsa`, DSA) or old key exchanges can't be added.
- **saves the server:** its section goes into grab.conf, its password or passphrase into grab's
  password store.
- **tests the connection:** grab's own client logs in, lists the home folder and says whether
  searches will use find or list folders, and whether Verify can run. The server's shell and
  checksum commands, which Verify goes by, are noted in the section as `shell_type`,
  `md5sum_command` and `sha1sum_command`.

`grab server edit NAME` asks the same questions with the current answers in brackets; Enter
keeps one. The name stays, since partial downloads, file lists, limits, the saved password and
the window's pins and save-to rules (see [Quick access](#quick-access) and
[Save-to rules](#save-to-rules)) go by it. Enter keeps the saved password
only while user, host and port stay the same: for another login it asks again, so a password
never goes to a machine or account it wasn't typed for. A new host or port shows the host key to
trust first (not one trusted there already); a new user, host or port also drops what grab learned about the old one (its
connection limit, the window's timings, the shell and checksum commands, the login folder kept
with its save-to rules; the rules stay). Another proxy or jump
host drops the learned connection limit too; `max_connections` stays as it is (see Connections
per server, under [GUI](#gui)). A section without connection details is filled in the same way.

`grab server remove NAME`, like Remove in Settings, takes the server's section out of grab.conf
and deletes its saved password, its file list, what grab learned about it, its pins in the
window's Quick access, its save-to rules and its Save-to folder, and its host keys unless another
server uses that address. Files you downloaded stay where they are. A server added again under
that name starts with no pins, rules or Save-to folder. For a server others go through, it first
names them (see [Through a jump host](#through-a-jump-host)).

`grab server list` shows each server's login (`password saved` or `no password saved`, a key
file's `passphrase saved`), how it is searched (`search with find or by listing folders`),
`host key pinned` or `host key not trusted (grab server trust NAME)`, the connection keys
that are set (`bind 10.0.0.2`), a proxy it goes through (`through the SOCKS5 proxy
127.0.0.1:9050 (in grab.conf)`), a jump host it goes through (`through the jump host Main`), and
for a jump host the servers that go through it (`jump host for Box`, with `(jump host only)` for
one used only as a jump host), and a connection limit grab learned from the server's refusals,
while it applies (`up to 4 connections (learned 2026-11-28)`). A server grab won't connect to
gets a second line saying why (see [Servers grab won't connect to](#servers-grab-wont-connect-to)),
and a server with [save-to rules](#save-to-rules) a line with them, in the order they were made
(`save-to rules: downloads/tv -> E:\Series; downloads/film -> E:\Movies`); a rules file that
can't be read is a note on stderr instead.
`grab server test NAME` prints what Test in Settings shows, and repeats the server's
[notes about settings](#notes-about-settings). It logs in on a connection of its own, as
`grab server add` does, and a learned limit gets a line of its own ("Connections: up to 4,
learned 2026-11-28 from refusals (automatic 14). grab server forget-limit box tries 14
again."):

```
Testing box (u123456@u123456.your-storagebox.de:23) ...
  grab: OK, home folder listed, searches by listing folders (a Storage Box has no find, so grab doesn't ask), checksums: md5sum, agreed: curve25519-sha256@libssh.org ssh-ed25519 chacha20-poly1305@openssh.com
```

The last part is what the server agreed to: the key exchange, the host key and the cipher (and the
integrity method, beside a cipher without its own); see Security (SSH) under
[Connections](#connections).

A server with a proxy says so on the first line (`Testing box (u123456@u123456.your-storagebox.de:23)
through the SOCKS5 proxy 127.0.0.1:9050 ...`), and so does one with a jump host (`Testing Lab
(bob@10.0.0.5:22) through the jump host Main (alice@files.example.com:22) ...`). A server
grab won't connect to shows `not usable: ...` with the reason instead, and nothing is tried.

`grab server forget-limit NAME`, like Forget on the server's card in Settings, drops the
connection limit grab learned from the server's refusals, so the next run starts from its
`max_connections` (or automatic) again: "Forgot what grab learned about box's connections: up to
14 again". Nothing to forget says so ("grab had learned nothing about box's connections: up to
14 already"). It connects to nothing.

Passwords and passphrases are never shown and never put on a command line.
- grab keeps them in its own store, `passwords` in `%APPDATA%\grab` (a configuration elsewhere
  keeps its own, see [grab.conf](#grabconf)), encrypted for your Windows account (DPAPI). Other
  accounts, backups and copies of the file can't read them; programs running as you can, as
  grab does, without asking you for anything. grab.conf never holds one: it is plain text that
  editors and sync tools open.
- Each one is kept with the user@host:port it was typed for, and grab sends it nowhere else: a
  hand edit of `host` in grab.conf, or a grab.conf copied from somewhere else, gets "the saved
  password is for ...: enter it again with Edit" instead.
- grab's own client gets them in memory: never on disk outside the store, on a command line, or
  in an environment another program sees.
- If the store can't be read (another Windows account, a damaged file, or a Windows password an
  admin reset), downloads, searches, lists, previews, Play and Verify stop for every server of
  that configuration and say why: the store may also hold a server's proxy (a proxy's password,
  the copy kept for older grabs, see [Through a proxy](#through-a-proxy)) or its rclone settings
  (an ssh command, see [Coming from an earlier grab](#coming-from-an-earlier-grab)), which a
  connection must not go past. Save a server in Settings → Edit (or `grab server edit NAME`):
  for a password server, enter its password again; one that logs in with ssh-agent or a key
  file needs no change. Saving sets the whole store aside, with any proxy or ssh command a
  server kept there: that server then connects directly, through the proxy its grab.conf
  `proxy` line gives it, whose password (if it has a user) is typed again with Edit, or through
  the jump host its `jump` line names.
  - That first change keeps the old store as `passwords.unreadable-<date>-<time>` (it may become
    readable again, e.g. once a domain controller is reachable after a reset), starts a new one
    and names the other servers whose passwords need entering again.
- Elsewhere than Windows the store is a plain file only you can read (mode 0600), not
  encrypted.

The commands also take answers from piped input, one per line, so they can be scripted. When
the input runs out, the command stops without changing anything.

Every server is searched with find where it has GNU find (grab checks once a week and remembers
the answer in `limits.json`; Test checks again), else by listing its folders, whatever its login
(see [Lookup methods](#lookup-methods)).

#### Through a proxy

A server can be reached through a SOCKS5 or an HTTP proxy: Tor, an `ssh -D` tunnel, or a company
proxy. Each server has its own; a new server connects directly until you choose one. In Settings →
Add and Edit it is the **Connect** row's SOCKS5 proxy or HTTP proxy (beside Directly and Another
server, see [Through a jump host](#through-a-jump-host)), then the proxy's host and port, a user if the proxy wants a login, and that user's password. `grab server add` and
`grab server edit` ask the same after the login:

```
Connect  1) directly  2) through a SOCKS5 proxy  3) through an HTTP proxy  4) through another server (jump host) [1]: 2
Proxy host:port: 127.0.0.1:1080
Proxy user name (Enter if none): alice
Proxy password (not shown; Enter if none):
```

grab.conf keeps it as one line in the server's section, without the password:

```ini
[box]
host = u123456.your-storagebox.de
port = 23
user = u123456
auth = password
proxy = socks5://alice@127.0.0.1:1080
```

- **Two kinds:** SOCKS5, with no login or with a user name and password, and HTTP CONNECT, with
  no login or a Basic one. A password goes only with a user name.
- **The forms `proxy =` takes:** `socks5://host:port` or `http://host:port`, with `user@` before
  the host when the proxy wants a login (`http://alice@proxy.example.com:3128`). The port is
  always written. An IPv6 proxy goes in brackets (`socks5://[::1]:1080`), and a user name with
  characters other than letters, digits and `-._~` is percent-encoded (`al%40ice` for al@ice).
  `socks5h://` is taken too and means the same as `socks5://` (in curl `socks5://` looks the name
  up itself; in grab it never does). A blank or missing line is directly, unless grab's store
  keeps a proxy for the server (one from rclone, or the copy for older grabs that Add and Edit
  write, see below): then it goes through that one, with a note. To stop using a proxy, choose
  Directly in Edit (or at `grab server edit`'s question). A line grab can't read
  refuses the server with the reason (`[Box] proxy: give the proxy's port (socks5://host:1080)`;
  `socks4://` and `https://` say grab can't use those yet); it never connects directly instead.
- **The proxy looks up the server's name.** grab hands the proxy the name as written
  (`u123456.your-storagebox.de`, an `.onion` name too) and never looks it up itself: no DNS lookup
  of the server leaves the PC. A server written as an IP address goes as that address. A proxy
  that can't take names says so, and grab asks for the server's IP address instead. A host with a
  zone (`fe80::1%eth0`) can't go through a proxy.
- **grab never goes around the proxy.** Every connection to the server goes through it:
  downloads, uploads, searches, lists, Browse, previews, Play, Verify, changes on the server, Test,
  Trust and the host-key check of Add and Edit. If the proxy is down, turns grab away or can't
  reach the server, the connection fails with the reason ("can't reach the proxy 127.0.0.1:9050:
  connection refused (is it running?)", "the proxy turned down the user name and password"); grab
  never tries directly instead. A proxy that turns the login down, or isn't a proxy of that kind,
  fails the connection at once, with no retries within that download, search, list or Browse; the
  next one asks the proxy again. Previews and Play wait for Test, Trust or a save in Settings,
  a Retry in Downloads or ⟳ in Browse before they try that server again, as for a wrong server
  password.
- **A proxy that turns a connection away** while grab has others open to the server through it
  may only be full: that counts as the server turning it away, which can teach the server's
  limit (see Connections per server, under [GUI](#gui)). With none of grab's open there, nor one
  of its logins beside it getting through, it fails the connection at once, as above ("the
  proxy doesn't allow connections to 10.0.0.5:22 (company proxies often allow only port 443)").
  While another grab is connected to that server, it says so instead ("the proxy turned the
  connection away while another grab is connected to this server and holds its connections (the
  proxy may let no more through): try again once that grab is done"), and the next preview or
  Play asks the proxy again, with no Test needed.
- **The proxy's password** lives in grab's password store, never in grab.conf: a `proxy` line with
  a password in it refuses the server ("keep the proxy's password in grab's store, not grab.conf:
  take it out of the line, then Edit Box and type it there"). It is kept with the proxy's
  user@host:port, so a hand edit of the proxy's address or user doesn't send it to another proxy.
  Edit keeps it (a blank field, Enter at the prompt) while the kind, host, port and user stay the
  same; any change asks for it again, and Directly drops it.
- **User names and passwords reach the proxy unencrypted:** SOCKS5 and Basic logins send them as
  they are. Use a proxy login only with a proxy on this PC or on a network you trust. What goes
  through the proxy is SSH, encrypted end to end as always: the proxy sees which server you
  connect to, never your server password or your files.
- **Time:** `connect_timeout` covers the whole way: reaching the proxy, its answer, and its own
  connection to the server. Through a proxy a server without its own `connect_timeout` gets 2 min
  instead of 30 s (a first Tor connection can take a minute), or `[grab]`'s `connect_timeout`
  (Settings → Connection) when that is longer; the server's own, or `--contimeout`, wins as
  written. With `off` (the server's, `[grab]`'s or `--contimeout off`), reaching the proxy takes
  as long as TCP tries, but the proxy's answer (its connection to the server included) still gets
  `io_timeout`, 30 s by default, so that a silent proxy can't hang grab: shorter than the 2 min,
  so for Tor leave `connect_timeout` out or write a time. `bind` is the address grab connects to
  the proxy from.
- **Host keys stay the server's.** known_hosts holds the server's keys under its own name and
  port, never the proxy's, and a proxy that answers with a key of its own is refused like any
  changed key. When Trust, Add or Edit read a key through a proxy that isn't pinned yet, they add:
  "Read through the SOCKS5 proxy 127.0.0.1:9050. A proxy can show its own key here; if you can,
  compare these fingerprints with the server's owner." A key pinned before keeps being checked
  when only the proxy changes.
- **Where the route shows:** the server's card in Settings and `grab server list` ("through the
  SOCKS5 proxy alice@127.0.0.1:1080"), Test and `grab server test` ("✓ Connection OK through the
  SOCKS5 proxy ...", "Testing box (...) through the SOCKS5 proxy ..."), `-v` ("grab: box
  through grab's own SSH client, through the SOCKS5 proxy alice@127.0.0.1:1080 (2 min to
  connect): 2 min to connect, 30 s for each answer, 6 tries again") and the log's login lines.
  Never a password.
- **Only grab's own setting counts.** grab doesn't follow Windows' proxy setting (nor its
  auto-detect or PAC scripts) or the `ALL_PROXY`, `HTTPS_PROXY` and `HTTP_PROXY` variables for
  servers: a server goes through a proxy only where you set one, so nothing reroutes it, or takes
  its proxy away, behind your back. `RCLONE_SFTP_SOCKS_PROXY` and `RCLONE_SFTP_HTTP_PROXY` stop
  every server instead (see [Servers grab won't connect to](#servers-grab-wont-connect-to)). There
  is no `--proxy` on the command line: a server's route is in its settings, for every run.
- **The update check isn't a server connection:** `grab update` and the window's check run
  Windows' curl.exe, which follows curl's own variables (`HTTPS_PROXY`, `ALL_PROXY`, `NO_PROXY`)
  and none of the servers' proxies.

Common proxies:
- **Tor:** the Tor service listens on `127.0.0.1:9050`, Tor Browser on `127.0.0.1:9150` while it
  is open: `proxy = socks5://127.0.0.1:9050`. A first connection can take a minute, which the
  2 min to connect allows for.
- **`ssh -D`:** `ssh -N -D 127.0.0.1:1080 you@gateway` makes a SOCKS5 proxy, with no login, through
  a machine you can log in to: `proxy = socks5://127.0.0.1:1080`, while that ssh runs. When the
  server behind it is down or its port closed, ssh just closes the connection, and grab says "the
  proxy 127.0.0.1:1080 closed the connection before it answered grab's request for ...".
- **A company proxy:** usually HTTP (`proxy = http://proxy.example.com:3128`, or 8080), with
  `alice@` when it wants a login. Many let connections through only to port 443: grab then says
  "the proxy doesn't allow connections to box.example.com:23 (company proxies often allow only port
  443)". One that wants Windows sign-in (NTLM, Negotiate, Kerberos) needs a helper on this PC that
  signs in for grab, such as [Px](https://github.com/genotrance/px): point grab at it
  (`proxy = http://127.0.0.1:3128`, Px's default). grab says so when a proxy offers only that.

**Servers refused since 0.21.** grab 0.21 to 0.25 couldn't use proxies, so they refused a server
whose rclone settings, kept in grab's store by the import, sent it through one (`rclone.socks_proxy`,
`rclone.http_proxy`). Such a server works again, through that same proxy, with a note once:
"[Box] connects through the SOCKS5 proxy grab's store keeps for it (from rclone, or a proxy line
since removed; shown in Settings; Edit changes it)." Its card and `grab server list` say "kept in
grab's store"; Edit starts from it, and saving (Enter at `grab server edit`'s question) writes it
into grab.conf as the `proxy` line. A proxy kept for another login (grab.conf's host, user or port
changed by hand) keeps the server refused until it is saved with Edit, which offers that proxy; a
SOCKS and an HTTP one kept together, until Edit is told which one, or Directly (see
[Servers grab won't connect to](#servers-grab-wont-connect-to)).

**Older grabs.** grab 0.21 to 0.25 don't know the `proxy` line: they ignore it with a note
("[Box] proxy isn't a grab.conf setting (ignored)"). So that a copy of one of them, installed by
hand, doesn't connect directly, Add and Edit also keep each server's proxy in grab's store the way
the rclone import did (its password included, encrypted): 0.21 to 0.25 refuse that server, and
0.20.1 goes through the same proxy with rclone (a proxy password holding `@` or `:` may not work
there; it still never connects directly). Directly and Remove take the copy away again. A `proxy`
line written by hand, or a server whose host, user or port was changed by hand since, has no copy
for them until it is saved with Edit (no change needed): until then an older grab connects to it
directly. `grab update` never goes back a version, so only a hand install meets this.

#### Through a jump host

A server that can be reached only from another SSH server (a machine on a private network behind a
bastion, say) can go through that server, its **jump host**: grab logs in to the jump host
first and connects to the server from there. The jump host is one of your saved servers, so it
logs in as its own card says, with its own host key, login and proxy; add it (and trust it)
first. A new server connects directly until you choose one. In Settings → Add and Edit it is the
**Connect** row's **Another server**, then **Through** and the server to go through. `grab server
add` and `grab server edit` ask the same after the login:

```
Connect  1) directly  2) through a SOCKS5 proxy  3) through an HTTP proxy  4) through another server (jump host) [1]: 4
Jump host (a saved server: Main): Main
```

grab.conf keeps it as one line in the server's section:

```ini
[Lab]
host = 10.0.0.5
port = 22
user = bob
auth = agent
jump = Main
```

- **Another saved server, one step.** `jump =` names a saved server; the name may differ in
  case, and a save writes the server's own spelling. Blank or missing is no jump host. The jump
  host connects directly or through its own proxy, never through a jump host of its own: a server
  can't be its own jump host, and one whose jump host goes through another is refused ("[Lab] jump
  = Box: Box goes through Main itself, and grab takes one jump host: choose Main for Lab, or
  connect Box directly"). The Through list greys such servers ("Box (goes through Main)"), and a
  server others go through can't choose Another server itself.
- **Write Host and Port as the jump host sees them,** often a private address. grab hands the
  jump host the server's name as written, and the jump host looks it up: grab never looks it up
  on this PC. A host with a zone (`fe80::1%eth0`) can't go through a jump host.
- **grab never goes around the jump host.** Every connection to the server goes through it:
  downloads, uploads, searches, lists, Browse, previews, Play, Verify, changes on the server, Test,
  Trust and the host-key check of Add and Edit. If the jump host fails, so does the connection;
  grab never tries the server directly. A `jump` line grab can't follow (no such server, the
  server itself, a jump host that goes through another or that grab doesn't connect to) refuses
  the server with the reason; it is never ignored.
- **A proxy or a jump host, never both.** A proxy carries a server's connections through a jump
  host only as the jump host's own setting: with `proxy = socks5://127.0.0.1:9050` in Main's
  section and `jump = Main` in Lab's, Lab is reached through Tor, then Main. A server with both
  a `proxy` and a `jump` line is refused ("[Lab] has both a proxy and a jump host: choose one in
  Edit (a jump host's own proxy carries the first step)"), and the Connect row takes one of them.
- **`bind` is the jump host's too.** Through a jump host, connections leave this PC as the jump
  host's do, so a `bind` goes in the jump host's section; one in the server's section refuses it
  ("[Lab] bind: Lab's connections leave this PC through Main: set bind on Main instead"). In the
  form, Connect from is greyed ("set on Main"), and saving leaves the server's own out. A run's
  `--bind` sets the address grab reaches the jump host from.
- **Trust the jump host first.** Both host keys are checked: the jump host's as Trust pinned it
  for that saved server, the server's under its own host and port as written (`10.0.0.5`).
  Nothing goes through a jump host whose key isn't trusted yet, and nothing is dialled: "[Lab]
  goes through Main, whose host key isn't trusted yet: trust Main first (Trust on Main's card, or
  grab server trust Main)" (the card of such a server says so too). Trust, Add and Edit then read
  the server's key through the jump host, and for a key not pinned yet they add: "Read through
  the jump host Main. Main could connect grab to another machine and show its key here; if you
  can, compare these fingerprints with the server's owner." A jump host that connects grab to
  another machine is stopped by the server's pinned key, refused as any changed key.
- **One pin per address.** Two servers at the same host and port by different routes (10.0.0.5
  behind two jump hosts, or `localhost` behind a jump host and on this PC) share one pin: trusting
  one makes the other's key "changed" until it is trusted again.
- **End to end.** The server's own SSH session runs inside the jump host's connection, so the
  jump host passes on encrypted bytes only: it never sees the server's login, password, files or
  commands. It sees which server and port you reach, when and how much, and its logs may record
  that. Each step logs in from this PC with its own saved login; grab never asks the jump host to
  forward ssh-agent. The server sees the jump host's address, not this PC's, so a server that bans
  addresses after failed logins (fail2ban) bans the jump host's.
- **One login on the jump host per server.** In each program (the window, a `grab` command), one
  login on the jump host carries all of a server's connections, each one a forwarded connection
  inside it; another server through the same jump host gets a login of its own, so a server that
  doesn't answer holds up only its own connections. These logins come on top of the jump host's
  own connections and its `max_connections`: count them on a jump host that takes few logins at
  once. Servers that start together wait for the first login, and a login the jump host refused
  (a wrong password, a changed key) isn't tried again for any server behind it until a Test, Trust
  or save of the jump host or of a server through it, or a Retry or ⟳ on one of those. After a
  server's last connection the login stays 30 seconds; a `grab` command ends it when it ends. The
  server's own connection count (`max_connections`) is as before. A limit grab learns for the
  server is kept with its route: through another jump host, or none, it starts from the server's
  own number again. The jump host turning its own login away never teaches it; its "no room for
  another forwarded connection" counts as any refusal does (see Connections per server, under
  [GUI](#gui)), as the server's limit on that route.
- **When that login drops,** every connection of that server drops with it ("the connection to the
  jump host Main was lost"), and downloads and uploads try again and go on, as after any dropped
  connection.
- **Messages say which step failed.** At the jump host itself they start with "the jump host
  Main": "the jump host Main: files.example.com refused the connection on port 22", "the jump host
  Main refused the login (alice): ...", "the jump host Main: files.example.com:22 closed the
  connection before saying anything" (tried again a few times, seconds apart). On the way on they
  name both: "Main couldn't reach 10.0.0.5:22 (is the server up, and is that its address as Main
  sees it?)", "Main didn't reach 10.0.0.5:22 within 30 s", "Main connected onward, then the
  connection closed before 10.0.0.5 said anything: is the server up on port 22?", "Main has no room
  for another forwarded connection right now". A jump host that doesn't forward says so, and that
  fails at once, without the tries again, as a refused login does: "Main doesn't let grab connect
  onward to 10.0.0.5:22 (forwarding is off for this login there: AllowTcpForwarding, PermitOpen or the key's restrictions; SFTP-only servers can't be jump
  hosts)", or "Main can't be a jump host: it doesn't forward connections (SFTP-only servers
  can't)". A Hetzner Storage Box is such a server: it logs grab in, then refuses to connect onward
  (the first message), so it can be a server behind a jump host but never a jump host itself. The
  Test line names the jump host ("✓ Connection OK through Main", "✗ Connection
  through Main failed: ..."). After that, the server's own login and files say what they say for
  any server.
- **Time:** each step keeps its own. The jump host logs in with its own `connect_timeout` and
  `io_timeout` (through its proxy, at least 2 minutes to connect). The server's `connect_timeout`
  covers the step from the jump host's login being ready until the jump host has reached the
  server (30 s unless set; never raised to the proxy's 2 minutes), and its `io_timeout` what
  follows, as always. `--contimeout` and `--timeout` apply to both.
- **Speed:** a connection through a jump host can have up to 8 MiB of a download on its way
  (grab's own window, about 80 MiB/s at a round trip of 100 ms to the jump host), but an OpenSSH
  jump host takes at most 2 MiB of an upload at a time (its window, which grab can't change):
  about 20 MiB/s per connection at 100 ms.
- **Servers used only as a jump host.** A jump host is a saved server like any other, listed and
  searched. A bastion that allows forwarding and nothing else would then fail there, so a server
  can be **used only as a jump host**: the switch in the form's Connection group, `jump_only =
  true` in its section, or `grab server edit`'s question, asked of a server others go through or
  one that is jump-only already ("Only a jump host for other servers (kept out of searches and
  downloads)? [y/N]"). Such a server is left out of the window's server picker, Browse, All
  servers and their searches, list refreshes, Quick access and Settings' Save-to rules (its pins
  and rules stay in their files and come back when the switch is off). It is never the default server: Make default isn't offered,
  making the default server jump-only moves `default_remote` to the next server that isn't, and a
  `default_remote` written by hand that names one is an error. With no `default_remote`, a run
  without `-r` uses the only server that isn't jump-only. `-r` refuses it, for downloads,
  searches and uploads alike ("[Main] is used only as a jump host (jump_only in [Main]), so grab
  doesn't search, list or download there"). Its card says "jump host only", and Test only logs
  in ("✓ Connection OK · logged in (used only as a jump host)"). A server that goes through a
  jump host can't be one itself.
- **Where the route shows:** the cards in Settings ("· through Main"; Main's "· jump host for Lab,
  Box"), `grab server list` ("through the jump host Main"; Main's "jump host for Lab, Box"), Test
  ("Testing the connection through Main…") and `grab server test` ("Testing Lab (bob@10.0.0.5:22)
  through the jump host Main (alice@files.example.com:22) ..."), `-v` ("grab: Lab through grab's
  own SSH client, through the jump host Main (alice@files.example.com:22): 30 s to connect, 30 s
  for each answer, 6 tries again") and the log's login lines, where the jump host's own login is
  "jump host Main for Lab". Never a password.
- **Removing a jump host** asks first, naming the servers that go through it: "Lab and Box go
  through Main. After removing Main they won't connect until you choose another way for them in
  Edit." They keep their `jump` line and are refused ("[Lab] jump = Main: there's no server called
  Main any more: Edit Lab and choose another way"), never connected to directly. A section renamed
  by hand in grab.conf gets the same.
- **Only grab's own settings count.** grab doesn't read `~/.ssh/config` (its ProxyJump and Host
  aliases), doesn't run a ProxyCommand (a program of its own), and has no `--jump` on the command
  line: a server's route is in its settings, for every run.

**A kept 0.20 `-J`.** A server whose `ssh_options` from grab 0.20 holds `-J` or `-o ProxyJump`
still connects directly, as it has since 0.21, and its one-time note now says how to choose a
jump host (it shows once more): "[Lab] ssh_options is ignored: grab no longer runs ssh.exe. Lab's
searches went through its -o ProxyJump; grab connects to Lab directly. To go through a jump host,
add it as a server and choose it in Lab's Edit (Connect: Another server). Deleting the
ssh_options line silences this note." Nothing changes until you choose. With a `jump` line too,
the note says grab ignores the old one, and the `jump` line is the route.

**Older grabs.** grab 0.21 to 0.28 don't know the `jump` line: they ignore it with a note ("[Lab]
jump isn't a grab.conf setting (ignored)") and would connect to the server directly, from this
PC's address, looking its name up here. So that a copy of one of them, installed by hand, doesn't,
Add and Edit also keep the route in grab's store as an ssh command (`ssh -J
alice@files.example.com:22 -p 22 bob@10.0.0.5`), the way the rclone import kept one:
- 0.21 to 0.28 refuse that server ("[Lab] connects through an ssh command (rclone.ssh in grab's
  store), which grab can't, so it doesn't connect to Lab rather than go around it: ..."). Their
  advice there, to remove the server and add it again, would drop the jump host: come back to
  this grab instead.
- 0.20.1 hands the server to rclone (or refuses it, when `engine = grab` or `GRAB_ENGINE=grab`
  says to use its own client), and rclone runs that command: Windows' ssh.exe goes through the
  jump host with its own keys and known_hosts (not grab's store), or fails. When the jump host has
  a proxy or a bind, the command fails before connecting.
- None of them knows `jump_only` either: each names it once in the same way and treats such a
  server as any other.

This grab knows its own copy and goes by the `jump` line. Saving a jump host rewrites the copies of
the servers that go through it; Directly, a proxy and Remove take a server's copy away. A `jump`
line deleted by hand while the copy stays refuses the server ("[Lab] has a jump host kept in
grab's store but no jump line in grab.conf, so grab doesn't connect to Lab rather than go around
it: Edit Lab and choose its jump host, or Directly"). A `jump` line written by hand, or a server
whose host, user or port was changed by hand since, has no copy until it is saved with Edit (no
change needed): until then an older grab connects to it directly. `grab update` never goes back a
version, so only a hand install meets this.

#### Coming from an earlier grab

**From 0.19 and before.** A grab.conf section then named a remote in an rclone.conf (grab's own
`%APPDATA%\grab\rclone.conf`, or the one `rclone_config =` names) that held the server's
address and login, and grab kept the passwords in `%APPDATA%\grab\secrets`. The first run of
grab, the command or the window, moves each such server into grab.conf, once:
- Its section gets `host`, `port`, `user`, `auth` and `key_file` from its rclone remote (as
  rclone reads it: a dotted name like `box.eu` takes what it lacks from `[box]`), and
  `shell_type`, `md5sum_command` and `sha1sum_command` as rclone saved them. `rclone_remote`,
  your comments and every other setting stay.
- Its password or passphrase goes from the old store (or the rclone.conf) into the new
  `passwords` store, taken out of rclone's obscured form and encrypted for your account.
- When its remote named its own known_hosts file, the host keys there for that host and port are
  copied into grab's known_hosts (unless grab's has some already), so it stays as trusted as it
  was. Keys it can't copy (a network path, a file over 1 MiB, wildcard or `@cert-authority`
  lines) are left out with a note to use Trust.
- Other rclone settings stay with the server: harmless ones as `rclone.<key>` lines in
  grab.conf, any that could hold a secret in the password store. grab reads them only for a
  note on what they did (see [Notes about settings](#notes-about-settings)), to go through a
  SOCKS or HTTP proxy they set (see [Through a proxy](#through-a-proxy)), and to stay off a server
  they send through an ssh command (see
  [Servers grab won't connect to](#servers-grab-wont-connect-to)).
- `imported.json` beside the store records what was moved, so each server is moved once: one
  you remove later doesn't come back from the old files.
- The command prints one line naming the servers moved, and a note for each one that needs
  something (Trust, its password, its details); the window says the same once, in a notice
  above the search.
- Downloads, searches and lists of the servers moved now go through grab's own client, and one
  note says so: "Downloads, searches and lists now use grab's own SSH client, no longer rclone
  (Main, Box); their saved file lists are fetched again once." (a list remembers how it was made).

A section it can't move (no such remote, not sftp, an encrypted rclone.conf, an old store it
can't read for a password server) keeps no details: Settings and `grab server list` say why,
Edit fills it in, and the next run tries again once that rclone.conf changes.

**The old files.** `%APPDATA%\rclone\rclone.conf`, and an rclone.conf `rclone_config =` names,
are only read, never changed. grab's own old files, `%APPDATA%\grab\rclone.conf` and the
`secrets` store beside it, are deleted once nothing in them would be lost: every remote there is
a server grab moved (or one you removed since, when no server in grab.conf has its name now),
and grab's store holds each password, passphrase or key it took from them. A note says so once
("grab deleted its old rclone.conf and 'secrets' in ..."), in the next program that runs if the
run that deleted them stopped on an error; there is no undo, and going back to 0.19 then means
adding the servers and their passwords there again. Until then a note says once what keeps them:
a remote that isn't moved, one of another kind, `rclone_config =` set, `RCLONE_CONFIG` naming
that file, a file that can't be read, or a password grab's store doesn't hold. A server you
removed with its password keeps them for good (only going back to 0.19 needs them then: delete
them by hand if you don't). Only the default configuration
(`%APPDATA%\grab\grab.conf`) deletes them; another configuration that hasn't moved its servers
by then can't any more.

**From 0.20.** rclone and the fallback are gone. What only rclone or ssh.exe read is ignored now,
each with a note once (see [Notes about settings](#notes-about-settings)): `engine = rclone`,
`GRAB_ENGINE=rclone`, `common_flags`, `folder_flags`, `file_flags`, `ssh_options`, `[grab]`'s
`rclone =` and `ssh =`, and the rclone settings that changed what rclone did. grab.conf isn't
rewritten for any of this, so 0.20.1 still runs on it. Some old settings stop a server instead,
saying why wherever it is used: a bind left in `common_flags`, `folder_flags` or `ssh_options`
with no `bind` line, a proxy in `common_flags` or `folder_flags` (`--sftp-socks-proxy`, written
as `proxy =` instead), and the settings grab's client can't follow (an ssh command and the others
in [Servers grab won't connect to](#servers-grab-wont-connect-to)). A proxy the import kept in
grab's store refused its server from 0.21 to 0.25; this grab goes through it again (see
[Through a proxy](#through-a-proxy)). On the command
line, `-- --bind X` is now `--bind X` (see [Usage](#usage)), and `--first` with `--all` is
refused.

#### Going back to 0.20

0.20.1 reads the same grab.conf, store and known_hosts, and has the rclone fallback. `grab
update` never goes back a version: install 0.20.1 by hand from the
[Releases page](https://github.com/Giorgi-Apriashvili/grab/releases), the whole zip (`rclone.exe`
included, the three `.exe` files together) or its installer, and while you stay on it don't run
`grab update` or take the window's update offer, which bring 0.21 back. A 0.20.1 copied without
its `rclone.exe` says that it is missing. Its notes show once more in 0.20.1, and 0.21's again
afterwards (each keeps its own in `notices.json`); going forward, 0.21 removes 0.20.1's
`rclone.exe` again. grab's old rclone.conf and `secrets` don't come back, and 0.20.1 doesn't
need them for servers already in grab.conf. A server with a proxy goes through the same proxy
there, with rclone, from the copy grab keeps for older grabs; 0.21 to 0.25 refuse it. That copy
exists once the server is saved with Add or Edit: a `proxy` line written by hand, or a server
whose host, user or port was changed by hand since, has none until it is saved with Edit (no
change needed), and until then 0.20.1 ignores the line and connects directly, as 0.21 to 0.25 do
(see [Through a proxy](#through-a-proxy)). A server with a jump host goes through it there,
from grab's copy, with rclone and Windows' ssh.exe, which uses its own keys and known_hosts (when
the jump host has a proxy or a bind, it fails before connecting); 0.21 to 0.28 refuse it (see
[Through a jump host](#through-a-jump-host)).

#### Going back to 0.19

0.19.0 reads the same grab.conf: it ignores the new keys and finds each moved server through
`rclone_remote` in grab's old rclone.conf and `secrets`. Once grab deleted those (see
[Coming from an earlier grab](#coming-from-an-earlier-grab)), 0.19 has none of your servers and
passwords, and they have to be added there again. While they are still there, it sees the
servers as they were when you upgraded:
- a password changed since isn't seen: 0.19 keeps logging in with the old one, which can lock
  a Storage Box account or set off a server's fail2ban (change it in 0.19 too);
- servers added since 0.20 show as not usable (0.19 looks for them in rclone.conf). With a blank
  `rclone_config =`, if `%APPDATA%\rclone\rclone.conf` has a remote of the same name, 0.19
  copies it into its rclone.conf and logs in with it, which may be another address or account;
- a server removed and added again since 0.20 under the same name is the old remote to 0.19 (old
  address, old password);
- on the way forward again, addresses and passwords changed in 0.19 aren't seen: grab.conf's
  details win;
- 0.19's rclone still notes in that rclone.conf what it finds out about a server (its shell,
  for one), as it always did;
- 0.19 has only rclone: every server downloads, searches and lists through rclone and ssh.exe
  again;
- 0.19 ignores `bind`, `connect_timeout` and `io_timeout`, so a bind written only as `bind =` is
  lost there. To keep one for 0.19, keep `--bind` in `common_flags` too (grab notes once that
  common_flags is ignored; nothing breaks while `bind =` is there);
- 0.19 refuses the whole grab.conf on `find = walk`: write `find = rclone`, which grab reads as
  walk.

If `rclone_config =` points at an rclone.conf you also use with rclone on its own, servers you
add or change in grab no longer show up there.

### grab.conf

```powershell
grab --init          # writes %APPDATA%\grab\grab.conf, if absent
grab config          # opens it in your editor, creating it first if needed
```

`--init` writes the `[grab]` block, with its defaults for every server, `name_replace` and the
log as commented-out lines (see below). If you already have sftp remotes in the standard
rclone.conf (`$RCLONE_CONFIG`, else `%APPDATA%\rclone\rclone.conf`), it adds one grab.conf section
for each, with its connection details and its password moved as described in
[Coming from an earlier grab](#coming-from-an-earlier-grab) (rclone.conf is only read):
- `search_roots` is blank, meaning the login home.
- `default_remote` is the first one.
- `find = auto`, with commented-out `bind`, `connect_timeout` and `io_timeout` lines (see
  [Connections](#connections)).

Run `--init` again later: it never rewrites an existing file, but prints ready-to-paste
sections for sftp remotes added to the standard rclone.conf since; the next grab run moves
their details in as above.

`grab config` uses the `editor` key in `[grab]` (for example `editor = code --wait`),
otherwise `$VISUAL`, then `$EDITOR`, and finally Notepad. It reads only that key, so a
config with a syntax error can still be opened and fixed.

Minimal `grab.conf`:

```ini
[grab]
default_remote = hetzner

[hetzner]
host          = files.example.com
user          = alice
auth          = agent
search_roots  = /home/alice
max_depth     = 4
```

`grab server add` writes sections like this for you.

The `[grab]` section holds grab's own settings and the defaults for every server. Settings in the
window writes the ones it shows (Connection, Transfers' replacement character, Logging), and its
Default removes a line:

| key               | default | what |
|-------------------|---------|------|
| `default_remote`  | blank = the only server, when there is one (servers used only as a jump host aside) | the server for a run without `-r` |
| `editor`          | blank = `$VISUAL`, then `$EDITOR`, then Notepad | the editor `grab config` and Open grab.conf start |
| `rclone_config`   | blank = grab's own, then rclone's standard one | the rclone.conf grab 0.19's servers came from (see [Coming from an earlier grab](#coming-from-an-earlier-grab)) |
| `connect_timeout` | `30s`; `off` = as long as TCP tries | the time to reach a server, for every server without its own; through a proxy at least `2m` (see [Connections](#connections)) |
| `io_timeout`      | `30s`; `1s` to `24h` | the longest wait for a server after that, for every server without its own |
| `retries`         | `6`; `0` to `30` | how many times in a row a download or upload tries again after its connection fails, before it fails |
| `name_replace`    | blank = grab's look-alikes | one character that takes the place of `\ / : * ? " < > \|` and control characters in downloads' names; a space in quotes (`" "`); see Settings → Transfers under [Settings](#settings) |
| `log`             | blank = off | `on` writes the log (`off`, `true`, `false`, `yes`, `no`, `1` and `0` are taken too; see [Logging](#logging)) |
| `log_file`        | blank = `%LOCALAPPDATA%\grab\logs\grab.log` | the log's full path |
| `log_keep`        | `1`; `-1` to `99` | how many older log files stay: `0` none, `-1` all of them |

A value grab can't take in one of them stops grab before it does anything, as a server's key does
(`[grab] retries: not a number of tries grab can take (0 to 30), got 'x'`), so every server waits
until the line is fixed; the window never writes such a value. A misspelt key name isn't one of
them: it is named once ("[grab] retires isn't a grab.conf setting (ignored)") and the key's
default applies. grab 0.20 to 0.27 don't know `connect_timeout`, `io_timeout`, `retries`,
`name_replace`, `log`, `log_file` and `log_keep` in `[grab]`: they name each once ("isn't a
grab.conf setting") and work without them (30 s, 6 tries, the look-alikes, no log). grab 0.19
and before ignore them without a word, and don't read a server's `bind`, `connect_timeout` or
`io_timeout` either.

All keys and their defaults are documented in [grab.conf.example](../grab.conf.example).
The config path can be overridden with `--config PATH` or the `GRAB_CONFIG` env var.
grab-gui then runs one window per configuration folder, and each configuration other than the
default keeps its own window settings, queue, recent searches, pins and save-to rules in
`%APPDATA%\grab\configs\<folder>-<id>` and its file lists in
`%LOCALAPPDATA%\grab\lists\<folder>-<id>` (the command reads the same), and its saved passwords
there too, since two configurations can have servers of the same name; its log goes, by default,
to `%LOCALAPPDATA%\grab\logs\<folder>-<id>`. Moving such a
configuration's folder leaves its passwords behind (`grab server list` then says "no password
saved"), as it leaves its lists. grab's known_hosts is shared by all of them.
Add one `[section]` per server and choose with `-r NAME`.

#### Servers grab won't connect to

grab connects to each server with its own SSH client, directly, through the proxy set for it or
through its jump host (see [Through a proxy](#through-a-proxy) and
[Through a jump host](#through-a-jump-host)). Some settings ask for what it can't do, or set a
route where grab doesn't take one, and connecting anyway would go around what you set up (a proxy
or a jump host can be the only way a server should see you), so grab doesn't connect to such a
server at all: downloads, searches, lists, Browse, previews, Play, Verify, Test, Trust and the
host-key check of Add and Edit are all refused, with the reason (except Edit's check where Edit
is the way out, below).
- A `jump` line grab can't follow: no saved server of that name (or none any more), the server
  itself, a jump host that goes through another or that grab doesn't connect to, a `proxy` line
  or a proxy kept in grab's store beside it, a `bind` line in the server's section, or a host
  with a zone. Also grab's copy of a jump host kept in its store with no `jump` line (the line
  deleted by hand). Edit the server and choose its jump host there, or another way (see
  [Through a jump host](#through-a-jump-host)).
- An ssh command in place of the SSH client; another SFTP subsystem or server command; a
  certificate login; insecure ciphers, or cipher, key exchange, MAC or host key lists that share
  nothing with grab's; one read at a time (`disable_concurrent_reads`) or fstat in place of stat
  (`use_fstat`). grab looks for them in `rclone.<key>` lines, the rclone settings the import kept
  in its store, `--sftp-*` flags in `common_flags` and `folder_flags` (0.19's folder downloads ran
  rclone with them), and `RCLONE_SFTP_*` variables in its environment (`RCLONE_SFTP_SUBSYSTEM`,
  `RCLONE_SFTP_USE_INSECURE_CIPHER`...), which count for every server. Values decide, not names:
  `subsystem = sftp` or `use_fstat = false` is fine.
- A SOCKS or HTTP proxy where grab doesn't take one: `--sftp-socks-proxy` or `--sftp-http-proxy`
  in `common_flags` or `folder_flags`, or the `RCLONE_SFTP_SOCKS_PROXY` and
  `RCLONE_SFTP_HTTP_PROXY` variables (every server). grab takes a proxy only from the server's own
  setting: write it there (`proxy = socks5://HOST:PORT` or `proxy = http://HOST:PORT`, or the
  Connect row in Settings) and take
  the old one out.
- A proxy grab's store keeps for the server that it won't use: one kept for another login
  (grab.conf's host, user or port changed by hand), a SOCKS and an HTTP one together, or one grab
  can't use (an `https://` one). Edit the server: one kept for another login is offered there and
  Save takes it in; otherwise choose its proxy there, or Directly.
- A `proxy` line grab can't read (no port, a password in it, `socks4://`, `https://`), or a
  server host with a zone (`fe80::1%eth0`) together with a proxy.

For a kept proxy grab won't use, or a `proxy` line it can't read, Edit is the way out, so its
host-key check isn't refused when the Edit chooses the server's route (a proxy, or Directly): it
goes the way the save will leave the server. Connections and Trust stay refused until that save.
- A bind left in `common_flags` or `folder_flags` (`--bind`) or `ssh_options` (`-o
  BindAddress=`, `-b`) with no `bind` line: connecting from another address could go around a
  VPN or a firewall rule. Write it as `bind =` in the server's section and take it out of the old
  key.
- A password store that can't be read, for every server of that configuration (see
  [Servers](#servers)).

`grab server list`, the server's card in Settings, Test and `-v` say why every time, and a note
says it once: "[Main] has a SOCKS proxy where grab doesn't read one (common_flags'
--sftp-socks-proxy), so grab doesn't connect to Main rather than go around it: write `proxy =
socks5://HOST:PORT` in [Main] and take --sftp-socks-proxy out of common_flags (grab config)".
Each reason names the setting, never its value, and how to clear it: delete the grab.conf line,
take the flag out of `common_flags` or `folder_flags`, write `bind =` or `proxy =`, clear the
variable (for grab alone: `set RCLONE_SFTP_SOCKS_PROXY=` in that terminal before starting grab),
set the server's proxy again with Edit (for a proxy kept in grab's store), or, for another
setting the import kept in grab's store, remove the server and add it again.

A `jump` line grab can't follow gets no note; the server's card, `grab server list`, Test and
every use of the server say why.

`ssh_options`' ProxyCommand, ProxyJump and `-J` only ever routed ssh.exe's searches, never the
downloads: grab now connects to such a server directly for searches too, as its downloads always
did, and a note says so once (deleting the `ssh_options` line silences it). For a `-J` or
ProxyJump the note also says how to choose a jump host instead (see
[Through a jump host](#through-a-jump-host)); a ProxyCommand, which runs a program, has no
counterpart in grab.

#### Notes about settings

Settings of grab 0.20 and before that this grab reads differently, or not at all, get a note,
once per configuration, in whichever program meets them first: the command prints `grab: note:
...`, the window shows it in the notice above the search. `grab server test NAME` and `-v`
repeat a server's notes every time. A note comes again when what it says changes.
- The switch to grab's own client, after the import (see
  [Coming from an earlier grab](#coming-from-an-earlier-grab)).
- `engine = rclone`: "[Box] engine = rclone is ignored: this grab has no rclone any more, so Box
  downloads, searches and lists with grab's own client. If that fails where rclone worked, grab
  0.20.1 (GitHub releases) still has the fallback; please report it." `GRAB_ENGINE=rclone` the
  same, for every server.
- `common_flags`: "[Main] common_flags is ignored: its flags were for rclone, which this grab no
  longer has (--timeout 2m: write io_timeout = 2m; --contimeout 10s: connect_timeout = 10s;
  --sftp-connections 4: max_connections = 4)." It suggests only lines grab.conf takes, and none
  whose key is set already.
- `folder_flags` and `file_flags`: ignored, they were rclone flags (files at once: At once in
  grab's window; speed: `--limit`).
- `ssh_options`: ignored, with what to write instead (`-o ConnectTimeout=10`: `connect_timeout =
  10s`; ServerAliveInterval: grab sends its own keepalives), and a jump route it held, which grab
  doesn't take: the server connects directly unless its `jump` line names a jump host (see
  above, and [Through a jump host](#through-a-jump-host)).
- `[grab]`'s `rclone =` and `ssh =`, when they named another program than grab 0.20 ran by
  default: ignored.
- `rclone.<key>` settings that changed what rclone did (`skip_links`: grab's client follows
  links; `connections`: `max_connections`; `chunk_size`, `concurrency`, `idle_timeout`,
  `set_env`, `set_modtime`): ignored, with what grab does. A cipher, key exchange, MAC or host
  key list that shares something with grab's is ignored too: grab offers its own list.
- A server grab won't connect to, with the reason.
- A server that goes through a proxy grab's store keeps for it (refused from 0.21 to 0.25):
  "[Box] connects through the SOCKS5 proxy grab's store keeps for it (from rclone, or a proxy line
  since removed; shown in Settings; Edit changes it)." Saving it with Edit writes the proxy into
  grab.conf, which ends the note (see [Through a proxy](#through-a-proxy)).
- grab's own old rclone.conf and `secrets` while they stay, with what keeps them (see
  [Coming from an earlier grab](#coming-from-an-earlier-grab)).
- A key grab.conf doesn't know: "[Main] connect_timout isn't a grab.conf setting (ignored)."

A bind left in an old key with no `bind` line isn't a note: the server is refused, every time
(see [Servers grab won't connect to](#servers-grab-wont-connect-to)).

Only flags that differ from the old defaults are noted, flag by flag, so a grab.conf with the
defaults gets none. Notes name settings and quote binds, times and counts, never a proxy or an
ssh command (they can hold a password). `notices.json` beside grab's other state
(`%APPDATA%\grab`, or the configuration's own folder) remembers which were shown, by a SHA-256 of
the note, never the setting's value. 0.20's notes were kept there under other names, so none of
them hides one of these.

#### Environment

- `GRAB_CONFIG`: grab.conf's path, as `--config`.
- `GRAB_NO_POWER=1` (any value but empty or `0`): grab then never sleeps, hibernates or shuts down
  the PC, whatever was chosen, in the window (Then:, the tray) or with `--then`; the countdown
  still runs, the command says `grab: sleep not done: GRAB_NO_POWER is set`, and grab.log's `power`
  line `not done: GRAB_NO_POWER is set`. Close grab still closes. For scripts and tests; see [When the queue ends](#when-the-queue-ends).
- `RCLONE_CONFIG`: the standard rclone.conf that `--init` and the import read, nothing else.
- `RCLONE_SFTP_*` variables that ask for a proxy (`RCLONE_SFTP_SOCKS_PROXY`,
  `RCLONE_SFTP_HTTP_PROXY`) or another setting grab can't follow (see
  [Servers grab won't connect to](#servers-grab-wont-connect-to)) stop every server: grab takes a
  proxy only from a server's own `proxy` setting. `RCLONE_SFTP_SSH`, `_PUBKEY` and `_PUBKEY_FILE`
  never reached grab 0.20's rclone and don't count.
- `ALL_PROXY`, `HTTPS_PROXY`, `HTTP_PROXY` and `NO_PROXY`, like Windows' proxy setting, are never
  followed for servers (see [Through a proxy](#through-a-proxy)); the curl.exe that `grab update`
  runs follows curl's own (`HTTPS_PROXY`, `ALL_PROXY`, `NO_PROXY`).
- grab-gui drops any `RCLONE_CONFIG_*` variable it inherited when it starts (a 0.19 window kept
  every server's secrets there); the media player Play starts gets no `RCLONE_*` variable at all.

## Usage

```
grab [-s|--file | -f|--folder] TARGET [DEST] [options]
grab upload LOCAL... [-r SERVER] REMOTE_DIR [options]
grab config [-c PATH]

  -r, --remote NAME    grab.conf section to use
  -c, --config PATH    grab.conf path
      --depth N        override max_depth for this run
      --limit RATE     cap the download speed (grab upload: the upload speed): 5M, 800K, 2.5
                       (a bare number is MiB/s), or off. Without --limit, the speed schedule
                       set in grab's window applies
      --first          take the best match instead of asking
      --all            take every match instead of asking
      --exact          match TARGET as a whole name or glob, case-sensitive
      --type KINDS     only files of these kinds, comma-separated: video, audio, image, text,
                       document, archive, program, disc, other (e.g. --type video,audio)
      --min-size SIZE  only files at least this big: 700M, 1.5G, 20GiB (a bare number is MiB)
      --max-size SIZE  only files at most this big
      --fresh          fetch the server's file list now instead of using a saved one
      --verify         check each download (or upload) against the server's checksum (MD5)
      --no-verify      afterwards, or don't. Without either, the setting in grab's window
                       applies (off at first)
      --existing WHAT  a different file already where a download goes (another size, or
                       older than the server's): replace it, both (keep yours and save the
                       new one as "name (2).ext") or skip it. Without it grab asks first, or
                       stops when there is no console to ask on. grab upload: a file already
                       on the server: ask, replace, different, newer, skip or both (see
                       Uploading); without it the window's setting (Ask at first)
      --bind ADDRESS   connect from this local address, over the server's bind; a blank one
                       (--bind=) connects from any address this time
      --contimeout TIME
                       the time to reach the server (30s, 1m30s, or off), over its
                       connect_timeout
      --timeout TIME   the longest wait for the server once connected (1s to 24h), over its
                       io_timeout
      --then WHAT      sleep, hibernate or shutdown: what the PC does once the downloads (or
                       uploads) are over, after a countdown that Ctrl+C cancels (the length
                       set in grab's window, 60 s at first). It waits while grab's window is
                       busy, and goes ahead after a failure too; never after -n, Ctrl+C or a
                       quit at a question
  -n, --dry-run        resolve the target and show what would be fetched; transfers nothing
                       and creates no folders (grab upload: what would go where, and what is
                       there already; nothing is written on the server or here)
  -v, --verbose        say how grab connects and searches, and the settings' notes again
      --init           write grab.conf to the config path if absent, with the sftp remotes of
                       the standard rclone.conf as servers (rclone.conf is only read)
  --                   end of the options: what follows is TARGET and DEST, even when it
                       starts with - (grab -- -notes.txt E:\Docs)
```

- Searches use the server's saved [file list](#file-lists) when it is under 15 minutes old,
  which makes them instant. Otherwise grab fetches a new list first ("fetching the file list
  of Box…") and saves it. `--fresh` always fetches.
- `TARGET` is a search: every word must appear in the name, ignoring case, in any order.
  `grab -s lioness E:\TV` lists every file with "lioness" in its name.
  `grab -s "lioness s03e08" E:\TV` narrows that to one episode, and so does
  `grab -s "the unravelling" E:\TV`. When a live search uses find, the filtering happens on the
  server (`find -iname`), so only hits travel back.
- A `TARGET` containing `*`, `?` or `[` is a glob instead, also case-insensitive:
  `grab -f 'Season.0[1-3]*' E:\Backup`. `--exact` matches the whole name, case-sensitive.
- Matches show their size and date in the list, folders their date:
  `[3] movies/x.avi  (897.9 MiB, 2023-10-15)`. find gets sizes and dates from GNU find's
  `-printf`, which any mainstream Linux server has; the find check sends a server without it to
  the folder walk, which reads them over SFTP.
- With several matches you get a numbered list, best first. Exact names rank first, then
  names starting with your first word, then the shallowest, then alphabetical, so a
  season lists in episode order. Answer `3`, `1-5,8`, `a` for all, Enter for `[1]`, or `q`.
  Each pick is downloaded in turn and a summary follows; a refused login ends the run with the
  first pick, the others not tried. `--first` and `--all` answer without asking, for scripts;
  they don't go together (exit code `1`).
- A `TARGET` containing `/` is a path, absolute or relative to the login home, and is
  checked as-is instead of searched for.
- Without `-s` or `-f`, grab looks for files: `grab lioness` is `grab -s lioness`.
- `DEST` is the local parent directory and is created if missing. Both modes write
  `DEST\<name>`: folder mode recreates the folder there and copies its contents into it,
  file mode writes the single file. `grab -f releases E:\Backup` yields `E:\Backup\releases\...`.
- `DEST` is optional. Without it, the picks inside a server folder that has a
  [save-to rule](#save-to-rules) go to the rule's folder, below it in the server's folders, as
  the window's downloads do: with the rule `downloads/tv` → `E:\Series`,
  `downloads/tv/Show/ep1.mkv` lands as `E:\Series\Show\ep1.mkv`, and `downloads/tv` itself
  (with `-f`) puts what it holds into `E:\Series`. grab says where, once per folder: `Saving to
  E:\Series\Show (save-to rule for downloads/tv)`. It asks where the other picks go after you
  have picked: `Save to folder (Enter = <the current directory>):`, or `Save the other 2 to
  folder (…):` when some went by rules. Enter means the current directory, and a pasted path in
  quotes is fine. The rules' folders are made after that question (never with `-n`), as `DEST`
  is.
  - A `DEST` always wins, and the rules aren't read then: `grab NAME .` saves into the current
    directory.
  - With no terminal to ask on (piped or redirected input, scheduled tasks), a missing `DEST` is
    an error before any search runs for a server without rules (exit code `1`). For a server with
    rules grab searches first and goes on when every pick has a rule, so a script can download by
    them; when one hasn't, it stops before fetching anything (exit code `1`): `no DEST given, 1
    pick has no save-to rule, and there is no terminal to ask; pass DEST, e.g. grab NAME
    E:\Downloads`. The rules file is encrypted for your Windows account, so a task that runs as
    another account (or SYSTEM) gets the note below and the missing-DEST error (exit code `1`).
  - A rule's folder on a drive that isn't there, or one that is a file, stops the run before
    anything is fetched (exit code `2`): `grab: error: E: isn't there, so nothing was downloaded:
    the rule for downloads/tv saves to E:\Series. Plug the drive in, or pass DEST to save
    elsewhere.`
  - The rules are the window's (Browse's menus, Settings → Transfers), read and never written. A
    rules file that can't be read is a note, `grab: note: the save-to rules couldn't be read (…);
    going on without them`, and the run goes on as for a server without rules. A path `TARGET`
    spelled from `/` goes by a rule made below the login folder through the login folder kept with
    the rules.
  - Picks run one after another, so two that land in one place (a folder picked with a folder
    that holds it, under one rule) never write at once: the later one finds the earlier one's files
    there and doesn't fetch them again.
- `grab config`, `grab update`, `grab server` and `grab upload` are commands, as the first word
  only. To search for a file or folder literally named so, add `-s` or `-f` first:
  `grab -f upload E:\Backup`.
- `--` ends the options: what follows is `TARGET` and `DEST`, even a `TARGET` that starts with
  `-` (`grab -s -- -notes.txt E:\Docs`). grab 0.20 passed the flags after `--` on to rclone, so
  a `DEST` there that starts with `-` is refused (`grab movie -- --dry-run` would otherwise
  download into a folder called `--dry-run`): write `.\-name` for a folder of that name. One of
  the flags 0.20 took there is refused too, with its new spelling: `-- --bind 10.0.0.2` is now
  `--bind 10.0.0.2` before `--`, and rclone's own flags (`--sftp-*`, `--bwlimit`,
  `--transfers`...) have nothing to replace them.
- Dot-directories are skipped during the search unless `skip_hidden = false` or the
  target itself starts with a dot.
- Downloads use the same engine as the window: a file in byte ranges over the server's
  connection budget (`max_connections`; 14 on Storage Boxes, 12 elsewhere; or the lower limit
  grab learned from the server's refusals, which `-v` names), a folder listed
  once with files of 2 MiB and more fetched the same way and smaller ones on every free
  connection. Picks run one after another, each with the whole budget.
  - Progress is one line, redrawn in place:
    `412.0 MiB / 898.0 MiB  45%  18.0 MiB/s  14 conns  ETA 0:26` (folders add `4/13 files`).
    A folder's speed and ETA are measured as the window's are: the bytes that came over about
    the last 5 seconds, its small files' as well as its big ones', and the time left from its
    pace in files and bytes, so a folder of small files has both too. A new limit shows in the
    speed within about a second, and in the ETA as in the window (at once for a limit below the
    folder's speed).
    When stderr is not a console (a log file, a script), only the start and end lines appear.
  - Free space is checked before fetching: the files picked together, on each drive they go to,
    and each folder right after it's listed. If it won't fit, grab stops with `grab: error: not
    enough free space on E: (48.2 GiB needed, 31.0 GiB free)`, a line for each drive short of
    space (exit code `6`), keeping any partial files.
  - Ctrl+C stops cleanly and keeps the partial files: `stopped at 35%; run the same command
    again to continue`. A second Ctrl+C ends grab at once.
  - A file already where it goes (in DEST, or a rule's folder) with the same size, and not older
    than the server's copy, is not fetched again (`already there, nothing fetched`); in a folder,
    the same goes per file.
  - Server names become safe Windows names, as in the window (see [GUI](#gui)): nothing lands
    outside the folder it goes to. With `name_replace` set in `[grab]` (Settings → Transfers), its
    character takes the place of the reserved and control characters, as in the window's
    downloads.
  - A different file already where it goes (another size, or older than the server's) is never
    replaced without asking. grab lists them, yours and the server's (with `in <folder>` under
    each when the picks go to several folders), and asks:
    `[r]eplace, [k]eep both, [s]kip, [q]uit` (Keep both saves `name (2).ext`). Picked files are
    asked about together before fetching any, each folder once it's listed; an answer goes for
    what that question listed. With several picks, `R`, `K` or `S` (capital) answers every later
    question of the run too, and `q` stops the run: the picks after it don't start.
    `--existing replace`, `both` or `skip` answers everything in advance; without a console to
    ask on, grab stops with exit code `6` and replaces nothing unless `--existing` is given.
  - Keep both doesn't download again what an earlier Keep both kept: a numbered copy that is
    already the server's file counts as there (`already there as movie (2).mkv`).
  - Picks with the same name going into one folder (`sample.txt` in two server folders, three
    `Season 1` folders) land under numbered names in pick order: `sample (2).txt`,
    `Season 1 (2)`.
  - `--limit` caps all connections together, exactly.
  - `--verify` (or the window's Verify downloads setting) checks each download against the
    server's MD5 afterwards: `checksum verified (MD5) in 0:02`. A copy that differs is deleted
    and grab exits with 6; the same command again downloads it again. One that can't be checked
    is kept: `not verified: <why>`. `--no-verify` skips the check for one run. With `-v`, each
    check shows as `+ exec md5sum -z <folder> (N files)`.
  - Without `--limit`, grab follows the window's [speed schedule](#gui), also mid-download:
    `grab: speed limited to 5 MiB/s until 24:00 by the speed schedule`, and a line at each
    change. `--limit RATE` replaces the schedule, and `--limit off` downloads without a limit.
    A limit that starts or drops mid-download applies within about a second, as in the window:
    connections with more on their way than it allows log in again.
  - Measured on a Storage Box: one 898 MiB file took 1:09 in byte ranges (`rclone cat`
    streams, before grab had its own client) and 1:50 with a plain `rclone copyto` (grab 0.19),
    minutes apart.
- While its picks transfer, a run keeps the PC from sleeping for being idle when the window's Keep
  the PC awake is on (the default), and lets grab's window know it is busy, so the window's queue
  end waits for it; neither while it waits for your answer.
- `--then sleep`, `hibernate` or `shutdown` puts the PC to sleep, hibernates it or shuts it down
  once the run's downloads (or `grab upload`'s uploads) are over, after a countdown as long as the
  window's **Countdown before grab acts** (Settings → Transfers; 60 seconds at first), read from
  gui.json as each countdown starts, after any wait for grab's window: `grab: going to sleep in
  1:00; Ctrl+C cancels` (`going to hibernate`, `shutting down`; 5 minutes is `5:00`), the time
  left counting down in place, then `going to sleep now`. Ctrl+C cancels it (`cancelled: the PC
  stays on`); nobody answering, it goes ahead. The run's exit code stays the command's.
  - It acts only after a run that got to its transfers, failures included: never after `-n`,
    Ctrl+C or a quit at a question, a usage or configuration error, nothing found, a pick list
    left with `q`, or a run stopped before fetching (not enough space, files already there with no
    console to ask on). Someone is probably at the PC then.
  - While grab's window, or another `grab`, is busy, it waits (`grab: waiting for grab's window to
    finish`) and counts down once that one is done; busy again during the countdown: `stopped:
    another grab is busy again`, and the whole countdown again later.
  - The PC sleeping during the run or the countdown, or the clock moving by more than 10 seconds,
    drops it: `grab: the PC slept during the run, or its clock moved: grab won't put it to sleep
    now` (during the countdown: `the PC slept meanwhile, or its clock moved: ...`).
  - A choice this PC can't do is refused before anything connects (exit code `1`), such as
    `grab: error: --then hibernate: this PC can't hibernate (hibernation is off)`; `--then
    shutdown` while someone else is signed in to this PC is refused the same way, and dropped if
    someone signs in before it acts. Shut down never force-closes an app: one with unsaved work
    holds it at Windows' "closing apps" screen (see [When the queue ends](#when-the-queue-ends)).
  - Nothing of the run is held during the countdown: it no longer holds back grab's window, and
    its jump host logins have ended. With the window's Keep the PC awake on (read from gui.json as
    each countdown starts), the countdown itself keeps the PC from sleeping for being idle ("grab
    is counting down to sleep"), and lets go when Ctrl+C cancels it, another grab is busy again
    (that one's own hold takes over) or it is dropped, and just before it acts. While it waits for
    grab's window it holds nothing (the window does, while it is busy).
  - With `GRAB_NO_POWER=1` it never acts: `grab: sleep not done: GRAB_NO_POWER is set`. When
    Windows refuses: `grab: error: Windows didn't let grab put the PC to sleep: <why>.`
  - `-n` says what would follow: `grab: then: sleep`. `--then` is for downloads and `grab upload`:
    `grab server`, `config`, `update` and `--init` refuse it, and it takes no `close` or `none`
    (`--then takes sleep, hibernate or shutdown; got 'close'`): Close grab is the window's.
- `--type`, `--min-size` and `--max-size` narrow the matching files before the pick list (and
  `--first` / `--all`): `grab "limits" --type video --min-size 50M`. The kinds are the window's
  (by extension: `.mkv` is video, `.r00` an archive). A file whose size isn't known doesn't
  pass a size bound. They pick files, so they don't go with `-f`; when nothing is left, grab
  says so: `grab: error: 12 files found, but none is video, at least 1.0 GiB` (exit code `3`).
- `--bind ADDRESS`, `--contimeout TIME` (`off` for none) and `--timeout TIME` (1 s to 24 h) set
  how every connection of the run is made, over the server's `bind`, `connect_timeout` and
  `io_timeout` and `[grab]`'s defaults (see [Connections](#connections)); `--bind=` (blank)
  connects from any address. Through a jump host, `--bind` is the address grab reaches the jump
  host from, and the two times apply to both steps (see
  [Through a jump host](#through-a-jump-host)). How many times a download tries again is
  `[grab]`'s `retries` (Settings → Connection), read when the run starts.
  A value grab can't use stops the run before anything connects (exit code `1`). `grab server`,
  `config`, `update` and `--init` refuse them: a server's own are set in its section.
- A server with a bind left in an old key (`common_flags`, `folder_flags`, `ssh_options`) and no
  `bind` line is refused before anything connects or any folder is made (exit code `2`), saying
  to write it as `bind =` (see [Servers grab won't connect to](#servers-grab-wont-connect-to)).
- `--rclone`, the plain rclone copy of grab 0.19, is gone: it stops before anything runs (exit
  code `1`) with "--rclone is gone: this grab has no rclone; it downloads with its own SSH
  client".
- `-v` says how grab connects and searches ("Main through grab's own SSH client: 30 s to connect,
  30 s for each answer, 6 tries again", "the file list of Main comes with find (GNU find, checked
  on 2026-11-03)"), each SFTP read and command it sends (`+ sftp read ... --offset 0 --count
  1048576`, `+ exec md5sum -z ...`), and the server's
  [notes about settings](#notes-about-settings) again.
- `-n` shows where each pick would go and makes no folder. In a run that goes by save-to rules
  each line says why: `grab: would fetch file Main:downloads/tv/Show/ep1.mkv (350.0 MiB)  ->
  E:\Series\Show\ep1.mkv  (save-to rule for downloads/tv; up to 12 connections)`, or `(no save-to
  rule; up to 12 connections)` for a pick that goes to the folder asked for.
- `-n` lists, under a folder's line, each of its files that is saved under another name than the
  server's: `grab:   a?b.txt is saved as "a？b.txt"`, ending with ": another file of the
  folder has its name on Windows" when it is numbered.
- The command writes sizes in KiB, MiB and GiB and dates as ISO, whatever the window's Settings →
  Interface says, since scripts read them. A size just under a step, which one decimal would show
  as `1024.0 KiB`, is written `1.0 MiB`, as in the window (grab 0.27 and before wrote
  `1024.0 KiB`).
- With `log = on` in `[grab]` (Settings → Logging) the command writes the log too, its lines
  marked `cli` (see [Logging](#logging)).

Exit codes: `0` ok, `1` usage (also an option value grab can't use, `--` followed by a flag of
grab 0.20's, `--rclone`, and a `--then` this PC can't do), `2` config (also a bind left in an old
key), `3` target not found or pick aborted, `4` remote lookup failed (search or file list), `5`
`grab update` failed, `6` a download failed, `130` stopped by Ctrl+C; `130` comes before an
earlier download's own code. `grab upload`'s are under [Uploading](#uploading).

## Uploading

grab is for downloading; uploading is a side feature: files and folders from this PC into a
folder of a server, from the window or with `grab upload`. Both use the same engine and follow
the same rules.

- **Nothing on the server is replaced unless you chose it.** A file of the same name there is
  "the same" (one size, times within 2 seconds), "newer here", "older here" or of another size,
  and gets one of five choices: **Replace**, **Replace if different** (all but the same),
  **Replace if newer** (only those newer here; a server that gives no time isn't older),
  **Skip** or **Keep both** (yours goes in as "name (2).ext", the first number free). A folder
  of that name is never replaced: Replace skips it ("a folder of that name is there"). Server
  folders are never removed, but the empty ones an upload made when it is cancelled.
- **Each file goes to a temp name of grab's** (".name.0a1b2c.grabpart") beside its target and
  takes its name only when complete, so no half-sent file ever has the real name; a new name is
  taken with a rename that never replaces anything, and Replace swaps in one step where the
  server offers it (OpenSSH's posix-rename). Folders are made first; an existing one is merged
  into. A file of 2 MiB or more is sent in pieces over several connections and resumes after a
  pause, a failure, a restart or Ctrl+C from what the server acknowledged (its record is in
  `%APPDATA%\grab\uploads`); smaller ones start over. The server's copy gets your file's time;
  its permissions are the server's default for new files.
- **Your files are only read**, never changed, moved or deleted (they may be open in other
  programs meanwhile; one that changes while it is sent is sent again once, then fails).
  Links and junctions inside a folder are left out and counted, never followed; names over 255
  bytes, which no Linux server takes, are said before anything goes.
- **Whether you can write there** is checked first, with a file of grab's own made and removed
  again (".grab-probe-0a1b2c"). A server that won't take files says so plainly: "Box.Guest is
  read-only for this account: nothing can be uploaded to software", "Main doesn't let this
  account write in /srv", or, when it runs out of room, "Main:/srv is full: 1.2 GiB free, 3.2
  GiB needed". A write the server refuses with its bare "Failure" though it has the room (another
  upload or program held it for a moment) is tried once more, at once. Refused again with the
  disk full, the file fails with the full disk's words; with room again, a small file in a folder
  fails with the server's own words (and the folder's later files get no such retry: a used-up
  quota looks like this, room on the disk but none for the account), and a bigger one, or a file
  on its own, is tried again as after any failed write ("Tries again before failing"), then fails
  with them. A server without
  OpenSSH's statvfs, which tells grab what is free, gets no such retry.
- **Verify** (Settings → Transfers, Checksums, or `--verify`) covers uploads: the server's MD5 of its copy
  against yours. A copy that differs fails the upload, "the server's copy differs (MD5)", and is
  sent again over that copy with Retry in the window. The command lists such files with the
  command that sends each one alone (`grab upload "E:\Photos\a.jpg" -r Main "/srv/photos"
  --existing replace`: the run's own command with `--existing replace` would send every file of
  it again); a second copy (Keep both) is named, as no rerun can replace it by its name. Nothing
  local is ever deleted.
- **Connections and speed:** uploads and downloads share each server's connection budget (one
  budget for both; At once counts both), and the server's limit learned from refusals
  (`limits.json`). Uploads have their own speed limit, ↑ in the status bar, and the speed
  schedule's ↑ speeds; `grab upload --limit` sets it for one run. Measured to a VPS 96 ms away:
  one connection 4-6 MiB/s (as `sftp.exe` and `scp.exe`), a big file over 8 connections about 13
  MiB/s, more than four `sftp.exe` uploads at once (9.8); to a Storage Box 4.8 MiB/s on one
  connection, 8.4 on four.

### In the window

- **Right-click a folder** in Browse for **Upload files here…** or **Upload folder here…**
  (Windows' file dialog; pick one or several). Into the folder that is open: right-click the
  list's empty part, or a file row (**Upload files to** *folder*…), or press Shift+F10 in an
  empty folder. Uploads go into one folder of one server: on search results, on All servers'
  list of servers and on the list of a server's search roots the entries say why not (open the
  folder first).
- **Or drag files and folders from Explorer** onto Browse, mixed as you like: dropped on a
  folder row they go into that folder, anywhere else on the list into the folder that is open;
  while you drag, "Drop to upload to Main:/srv/tv" says where, and the same dialog asks first.
  Search results, All servers, the list of a server's search roots and a folder still opening
  say why not, and the Downloads table and the status bar say to drop on Browse. Nothing
  dragged in ever opens in the window; should WebView2 ever end grab's page, grab opens it again
  at once, at the folders Browse had open, and says so (a search and the selection are gone).
  Windows doesn't let Explorer drop into a program run as administrator, so drops need grab-gui
  started normally.
- **A dialog asks first** and checks before anything is sent: what goes ("holiday — 1,204
  files, 3.2 GiB"; links left out and long names said), where ("To Main:/srv/tv", merged into a
  folder of the same name there or a new folder), and whether you can write there: "✓ You can
  write here · 120 GiB free", or the server's refusal in plain words with Upload disabled. Too
  little free space says so, and the button becomes Upload anyway.
- **Files already on the server** are asked about in the same dialog: "37 already there: 30
  the same, 5 newer here, 2 older here", the first 200 listed with yours and the server's size
  and time beside them. One choice for all of them (each saying how many it would replace)
  starts on **Skip**; each listed file can have its own instead, and the dialog says what
  happens ("5 replaced, 32 skipped", or "nothing on Main is replaced"). **Always do this** saves
  the choice for all as the setting (Settings → Transfers, "When a file is already on the
  server": Ask, or one of the five); with a setting the dialog says "Files already there:
  Replace if newer (your setting)", and **Change** opens the question for that upload.
- A file that turns up at its name after the dialog follows the upload's choice. Under Ask,
  for a picked file or folder the dialog listed nothing of, the upload sends the rest, then
  waits paused: "A file of that name is already on Main. Resume to choose…"; Resume asks the
  same question for those files. A big file asked about as it was put in place keeps what it
  sent, so its answer sends nothing again. A file skipped for a reason says it in its row's
  tooltip ("Skipped: a folder of that name is there"). The choices for single files are kept
  with the upload, so Retry and a restart follow them; picking the same folder again for a
  failed upload of it gives that upload the new dialog's answer.
- **Rows:** an upload is a row of the Downloads table, "↑ holiday → Main:/srv/tv", Uploading
  while it runs, its speed what the server acknowledged; a folder's files are rows under it, as
  a download's. The head adds "· 1 uploading", and Show has Downloads and Uploads (see the
  Downloads table under [GUI](#gui)). Its menu: Pause, Resume or Retry, Cancel, Priority, the
  moves, Show on server (Browse at the folder it goes into; also a double-click), Show in
  Explorer, Copy server path and Copy error; nothing opens or deletes a local file. Pause all
  and Cancel all cover uploads too. Once an upload ends, the folder it went into is listed again
  from the server (Browse shows it at once when it is open).
- **Cancel** removes the temps and the partial uploads it left, and the folders it made once
  they are empty; files already sent stay. What can't be reached then (the server offline) is
  remembered and removed at the next start.
- **Limits and schedule:** the status bar's "↑ [switch] [4] MiB/s" caps all uploads together,
  apart from the ↓ download limit, and the total shows both ("↓ 11.9 · ↑ 3.9 MiB/s"); each
  time of the speed schedule has a ↓ and an ↑ speed (see Speed limits and Speed schedule under
  [GUI](#gui)). Should a full upload link slow downloads or Play down, the ↑ limit is the remedy.
- **Not supported:** files inside a .zip (or a mail's attachments), which aren't on this PC as
  files until extracted: "Extract files from a .zip first"; links dragged from a browser ("grab
  uploads files, not links"); dragged text (it does nothing). Nor are sync or delta transfer
  (rsync: Replace if different or if newer sends only what changed, and a big file goes on from
  where it stopped), uploading from search results or into several folders at once,
  server-to-server copies, and uploads from Play or the viewer. Deleting, moving and renaming
  files on the server are in Browse: see
  [Changing files on the server](#changing-files-on-the-server).
- **An older grab** (0.23 and before) knows nothing of uploads. Unfinished uploads are kept in
  `%APPDATA%\grab\uploads.json`, beside queue.json, which it never reads or rewrites (queue.json
  holds downloads only, as before). In gui.json it ignores the upload limit (`uploadLimitOn`,
  `uploadLimitMiBps`, `uploadLimitChange`), the setting for files already there
  (`uploadExisting`) and the schedule's ↑ speeds, and saving its settings drops them: the
  upload limit is then off again, the setting Ask again, and a time with only an ↑ speed gone.

### The command

```
grab upload LOCAL... [-r SERVER] REMOTE_DIR [options]
```

- `REMOTE_DIR` is a folder on the server, absolute (`/srv/photos`) or relative to the login home
  (`uploads`; `.` or `~` is the home itself), and must be there: "grab: error: there is no folder
  /srv/photos on Main" (exit code `3`). It comes last; a folder of this PC there is refused.
- `LOCAL` is one or more files and folders. A folder goes in as a folder of its name, merged into
  one that is there already. `*` and `?` in a `LOCAL`'s last part pick the names in that folder
  that match, ignoring case (grab expands them: neither PowerShell nor cmd does):
  `grab upload E:\Photos\*.jpg -r Main /srv/photos`. A pattern leaves out what an upload of its
  folder would: links and junctions, and grab's own partial downloads ("grab: E:\Downloads\*: 1
  link and 2 partial downloads left out (name them to send them)", a partial download being its
  .grabpart and record); a name typed in full goes as
  it is. One that isn't there stops the run before anything connects (exit code `3`).
- `upload` is a command only as the first word: `grab -f upload` searches for a folder named
  upload.
- First it looks at what goes and at the server: whether this account may write in `REMOTE_DIR`
  (exit code `6` and the server's refusal in plain words when not), its free space (a note when
  it's short), and the files already there.
- **Files already there:** `--existing ask|replace|different|newer|skip|both` decides, else the
  window's setting (Settings → Transfers; Ask at first), and grab says what it does: "3 files
  already on Main:/srv: 3 newer here; --existing newer: 3 replaced". A file that is the same
  (size and time) is skipped under every choice but Replace (sent before, or by a run that was
  stopped; under Keep both too, where the window would make a second copy). Under Ask the others
  are listed, yours and the server's, and asked about:
  `[r]eplace, replace if [d]ifferent, replace if [n]ewer, [s]kip, [k]eep both, [o]ne by one, [q]uit`.
  One by one asks for each file; a capital letter (`R`, `D`, `N`, `S`, `K`) answers it and the
  rest. `q` stops before anything is sent (exit code `3`). Without a console to ask on (input
  redirected, a scheduled task) grab stops, replaces nothing and says to add `--existing` (exit
  code `6`). A file that turns up there while the upload runs is asked about then.
- **`-n`** shows what would go where, with sizes and file counts, whether each folder is merged
  into one there or new, the server folder's free space, the files already there and what the
  choice does with each, and writes nothing, on the server or here: whether this account may
  write there shows when it uploads (a read-only account, which the server says, is refused
  already).
- **Progress** is one line, redrawn in place, as a download's with ↑ before it:
  `↑ 412.0 MiB / 898.0 MiB  45%  12.7 MiB/s  12 conns  ETA 0:38` (folders add `4/13 files`),
  counting what the server acknowledged. Each item ends with
  `Uploaded 1,204 files (3.2 GiB) to Main:/srv/holiday-photos in 4 min 12 s, 12.7 MiB/s`
  ("…, 412.0 MiB of it now" when it went on from an earlier run; "; 37 already there, skipped").
  Several `LOCAL`s go one after another, each with the server's whole connection budget, and a
  summary follows ("grab: 2 of 3 done; failed: ..."); files picked from one folder that follow
  each other (a pattern's) go together, many at once as a folder's do: "grab: 2,000 files from
  E:\notes  ->  Main:/srv/notes".
- **Ctrl+C** stops cleanly: "stopped with 12 of 40 files done; run the same command again to
  continue" (exit code `130`). A big file's partial upload stays on the server with its record,
  and the same command again goes on from what the server acknowledged, skipping the files that
  got there; smaller ones start over, so their temps are removed at once. Under Replace the same
  command would send the files that got there again, so grab says "run it again with --existing
  different to continue". A second Ctrl+C ends grab at once.
- `--limit RATE` caps the run's upload speed (`--limit off`: none); without it grab follows the
  speed schedule's ↑ speeds, also mid-upload. `--verify` / `--no-verify`, `-v`, `-c`, `-r`,
  `--bind`, `--contimeout` and `--timeout` work as for downloads, and so do the server's
  connection budget and `limits.json`. A run and the window never upload a big file to the same
  place at once: the second says "Main:/srv/x is being uploaded already, by another grab".
- `--then sleep|hibernate|shutdown` works as for downloads (see [Usage](#usage)): after the last
  item, a countdown as long as the window's (60 seconds at first) that Ctrl+C cancels; never after
  `-n`, Ctrl+C or `q` at the question. While it uploads, the run keeps the PC from sleeping for
  being idle (the window's Keep the PC awake) and lets grab's window know it is busy, but not while
  it waits for your answer.

```powershell
grab upload E:\Photos\holiday -r Main /srv/photos     # a folder: Main:/srv/photos/holiday
grab upload -n E:\Photos\holiday -r Main /srv/photos  # what would go where; nothing written
grab upload E:\notes.txt E:\todo.txt -r Box .         # two files into the login home
grab upload E:\Photos\*.jpg -r Main /srv/photos --existing newer --limit 4
```

Exit codes: `0` done, or nothing to send (all there already), `1` usage, `2` config (also a
server whose login can't be made from its settings: a host key not trusted), `3` a `LOCAL` or
`REMOTE_DIR` not found, or `q` at the question, `6` an upload failed (also a server that refuses
writing, read-only or full, a copy that `--verify` found different, and files already there
with no console to ask on), `130` stopped by Ctrl+C.

## Lookup methods

Per server, `find =` in grab.conf picks how `TARGET` is located, and how its
[file list](#file-lists) is made:

| `find`               | how                                                                  |
|----------------------|----------------------------------------------------------------------|
| `auto` (the default) | find where the find check says the server has GNU find, else the walk; a Storage Box always the walk |
| `ssh`                | find only                                                            |
| `walk` (or `rclone`, as grab 0.19 knows it) | the walk                                      |

- **find:** one command over an SSH connection grab already holds:
  `env LC_ALL=C find -L ROOTS -mindepth 1 -maxdepth N -iname '*WORD*' ... -printf ...`. A single
  round trip, filtered on the server; it needs a shell and GNU find there.
- **The walk:** grab lists the folders over SFTP itself, several folders in flight per
  connection and up to 8 connections, and filters on this PC. It needs no shell, which makes it
  the way for a Hetzner Storage Box, which doesn't run arbitrary commands. Links are followed (a
  link to a folder only when it leads outside the tree, and once). A folder the server won't
  list is reported, and the rest is searched.
- **The find check** (`auto`): a short command whose exact answer shows that the server's find
  works and that nothing (text a shell's start-up files print) gets into its output. The answer
  is kept a week per login in `limits.json`, beside gui.json, for the window and the command;
  Test asks again. A find that fails because of find itself sends the server to the walk too.
  Storage Boxes (`*.your-storagebox.de`) aren't asked: they have no find.

On a Storage Box use `search_roots = /home` or leave it blank for the home directory; `/`
itself is not listable there. `search_roots` entries may be absolute (`/srv`) or relative to
the login home (`learning`); blank or `.` means the home directory.

## File lists

A Storage Box has no shell, so every search there walks its folders over SFTP: 8–18 s on the
test boxes. Instead, grab keeps a list of each server's files and folders and searches that
on your PC in milliseconds, with the same matching and ranking as a live search.

| Server (depth 4) | live search | list size | fetching the list |
|------------------|-------------|-----------|-------------------|
| Storage Box      | 18.2 s      | 6,329 entries, 0.6 MB | 18 s |
| Storage Box sub-account | 8.4 s | 4,681 entries, 0.4 MB | 8 s |
| Server with ssh  | 1.2 s       | 17,387 entries, 1.9 MB | 2–4 s |

(Measured with grab 0.19's rclone listing and ssh + find. grab's own walk fetched the
sub-account's list in 3.5 s where rclone took 9.6 s.)

- A list covers what a search looks at: the search roots down to `max_depth`, dot-names left
  out as searches leave them out. It is fetched in one go, with find or the walk (see
  [Lookup methods](#lookup-methods)). A list grab 0.20's rclone fallback made is fetched again
  once.
- It is fresh for 15 minutes. The `grab` command then fetches a new one before searching;
  the window answers from the old one at once and refreshes it in the background.
- When fetching a list fails, the window doesn't try again by itself for a minute, then 2, 4,
  8 and at most 15 minutes after each further failure; the Refresh button tries at once.
- Walking a server opens up to 8 connections at once. In the window they come out
  of the server's connection budget, as downloads' do: all 8 when nothing else runs, a share
  while downloads run (they hand theirs back within moments). A search for files and folders
  walks once.
- Changing a server's address, login, search roots or depth makes its list stale; removing a
  server deletes its list.
- A path target, a search for a dot-name, and `--depth` other than the configured one search
  the server live, as before.
- Lists carry each entry's date. Lists saved by grab 0.10.0 or earlier have none and are
  fetched again once: the window answers from them at once and fills in the dates after its
  background refresh, the command fetches first. An older grab fetches its own list again
  rather than misread a newer one.
- The lists are in `%LOCALAPPDATA%\grab\lists`, one `<server>.list` each, kept on this PC only.
  They are encrypted for your Windows account (DPAPI), so other accounts, backups and anyone
  with only a copy of the files can't read the file names. Programs running as you can, as
  grab does, without a password. Saving or loading a 2 MB list takes 15–21 ms.
  - A list that can't be decrypted (another account's, damaged, or after an admin reset your
    Windows password) is fetched again.
  - Delete the folder to remove them.

## Connections

Per server in Settings → Servers, Edit (Connections, and the Connection group: Connect from,
Connecting, No data), or in its grab.conf section (Open grab.conf in Settings, or `grab config`);
its server card and `grab server list` show the keys that are set. A proxy or a jump host has
its own row in Settings → Edit, Connect.

| key               | default | what |
|-------------------|---------|------|
| `max_connections` | blank = automatic: 14 on Storage Boxes, 12 elsewhere | how many connections downloads (and walks) may hold to the server at once, all downloads together; 1–64. Also in Settings → Edit. grab goes by a lower limit it learned from the server's refusals, never a higher one; writing another number drops what was learned (see Connections per server, under [GUI](#gui)) |
| `proxy`           | blank = directly, unless grab's store keeps a proxy for the server (Directly in Edit drops it) | `socks5://[user@]host:port` or `http://[user@]host:port`: every connection to the server goes through that proxy, never around it (see [Through a proxy](#through-a-proxy)) |
| `jump`            | blank = no jump host | the name of another saved server: every connection to this one goes through a login there, never around it; never beside `proxy` or this section's `bind` (see [Through a jump host](#through-a-jump-host)) |
| `jump_only`       | `false` | `true`: the server is used only as other servers' jump host, kept out of searches, downloads, Browse and All servers, and never the default server; its Test only logs in |
| `bind`            | blank = any | the local address to connect from (one of this PC's addresses, to pick a network); with a proxy, the address grab reaches the proxy from; refused beside `jump` (set it on the jump host) |
| `connect_timeout` | blank = `[grab]`'s, else `30s`; through a proxy at least `2m` (below); `off` = as long as TCP tries (a proxy's answer still gets `io_timeout`) | how long a new connection may take to reach the server (through a proxy: the proxy, its answer and its connection to the server together; through a jump host: from the jump host's login being ready until it has reached the server) |
| `io_timeout`      | blank = `[grab]`'s, else `30s`; `1s` to `24h` | the longest single wait after that: the handshake, the login, each read or listing. A download's piece that waits longer fails and is tried again |

For every server, in `[grab]` (Settings → Connection):

| key               | default | what |
|-------------------|---------|------|
| `connect_timeout` | `30s`; `off` = as long as TCP tries | the time to reach a server that has no `connect_timeout` of its own. Through a proxy such a server takes the larger of this and `2m`; `off` stays off |
| `io_timeout`      | `30s`; `1s` to `24h` | the longest single wait, for a server that has no `io_timeout` of its own |
| `retries`         | `6`; `0` to `30` | how many times in a row a download or upload tries again after its connection fails, before it fails (below) |

The order: a run's `--bind`, `--contimeout` and `--timeout` (see [Usage](#usage)), then the
server's key, then `[grab]`'s, then grab's own (any address, 30 s, 30 s; 2 min to connect through
a proxy). `-v` says what a run takes: "grab: Main through grab's own SSH client: 30 s to connect,
30 s for each answer, 6 tries again". Settings → Connection takes whole seconds (0 to 86400 to
connect, 0 for no limit; 1 to 86400 for the rest) and writes them as `45s` (`off` for 0). The
server form takes the same, or seconds to the millisecond (`1.5`), which it writes as
milliseconds (`1500ms`).

Times are written as `30s`, `1m30s`, `500ms` or `2h`. A bad value stops grab before it does
anything: `[Main] io_timeout: not a time grab can read (such as 30s or 1m30s; 1s to 24h)`.
`io_timeout` has no `off`: a read that waits for ever couldn't be cancelled.

The keys reach every connection to the server: grab's own client, and the host key fetch of
Trust, Add and Edit, which waits as long as a login does.

**Tries and waits** (`retries`, Settings → Connection's "Tries again before failing"): a download
or upload whose connection fails (it breaks, goes silent for `io_timeout`, or can't be made) tries
again up to `retries` times in a row, 6 by default, over a new login, and goes on from where it
was. The waits between tries grow: 2, 4, 8, 16, 30 and 30 seconds (about 1.5 minutes in all),
then 30 seconds each. Any progress starts the count again; `0` fails at the first error. A
transfer takes the number when it starts. The tries also cover a server that can't be reached
when a single file's download or upload starts (before 0.28 that failed it at once), and a
folder's files once the folder is listed. A first look that finds what to transfer still fails
at once when the server can't be reached: a folder download's listing, a folder upload's first
look at the server, the `grab` command's lookup (exit code 4, unless a fresh saved file list
answers) and `grab upload`'s look at the folder ("Couldn't reach Main: …").
- How long a server that is down takes to fail: the waits add up to about 1.5 minutes, and each
  of the 7 tries also takes its own time to fail to connect. A server that refuses at once (no
  route, connection refused) fails after about 1.5 minutes; one that doesn't answer at all costs
  up to `connect_timeout` per try too (30 s, 2 minutes through a proxy), about 5 minutes in all
  with the defaults.
- Never tried again: a refused login (a wrong password, a changed host key: servers may ban an
  address after a few failed logins), a file that isn't there, a server without SFTP.
- A server that refuses connections because it is full is asked again 1, 2, 4, 8, then 15
  seconds apart, for up to 5 minutes, and that isn't counted against `retries`; beside grab's
  own open connections there its refusals hold the next logins back instead, and may teach its
  limit (see Connections per server, under [GUI](#gui)).
- The window can also try a failed download or upload again by itself, minutes later: see
  "Try failed transfers again by themselves" in Settings → Connection, under [Settings](#settings).

**Security (SSH).** grab offers only current methods, best first, and nothing can be added:
- key exchange: `mlkem768x25519-sha256` (post-quantum, with X25519), `curve25519-sha256`,
  ECDH on NIST P-256, P-384 and P-521, then Diffie-Hellman group exchange with SHA-256 and the
  fixed groups 16 and 18 with SHA-512 and 14 with SHA-256;
- ciphers: `chacha20-poly1305@openssh.com`, AES-GCM (128 and 256), AES-CTR (128, 192 and 256);
- integrity: HMAC-SHA2-256 and -512, encrypt-then-MAC first;
- host keys: the types known_hosts holds for the server (Ed25519, ECDSA, RSA with SHA-2).

SHA-1, DSA, CBC ciphers and older Diffie-Hellman groups are never offered, and compression isn't
built in. Settings → Connection lists these, read only. Test says what a server agreed to
("agreed: curve25519-sha256@libssh.org · ssh-ed25519 · chacha20-poly1305@openssh.com"), `grab
server test` the same separated by spaces, and the log's login lines hold it as a field after
"ok in 0.6 s" ("curve25519-sha256@libssh.org · ssh-ed25519 · chacha20-poly1305@openssh.com").

grab 0.20 and before also read `common_flags`, `folder_flags` and `file_flags` (rclone's flags)
and `ssh_options` (ssh.exe's). This grab ignores them, each with a note that says what to write
instead (see [Notes about settings](#notes-about-settings)), except a bind left there with no
`bind` line, which keeps grab off the server until it is written as `bind =` (see
[Servers grab won't connect to](#servers-grab-wont-connect-to)).

The rest is grab's, with nothing to set:
- **Reads:** 255 KiB at a time (the largest SFTP packet OpenSSH accepts), up to 64 in flight per
  connection, each for exactly the bytes a range still needs. Under a speed limit an eighth of a
  second of the connection's part of the limit each, each after its tokens, so the limit holds,
  with up to a quarter second's worth in flight across a download's connections (at least two
  reads each); a limit switched on or lowered below what a connection has in flight (at least
  two full reads) drops that connection, which logs in again.
- **Files at once:** "At once" in the window's Downloads bar, or Files at once in Settings →
  Transfers (1–8, default 4), which the command follows too; a big file's pieces spread over the
  server's connections, small files of a folder go beside them (see [GUI](#gui)).
- **Speed:** the ↓ (downloads) and ↑ (uploads) limits in the window's status bar and the speed schedule in Settings; `--limit` for a command (which, without it, follows the schedule's ↓ speeds).
- **Staying connected:** connections stay open between files, searches and downloads, and close
  by themselves after 15 to 60 seconds without use (Play keeps its own up to five minutes, see
  Previews). A command the server works on quietly (find, md5sum over a big folder) gets a
  keepalive every 15 s, and the link counts as lost only after 45 s without an answer.
- **Fewer connections:** a server that turns connections away twice beside some of grab's that
  are open gets that many from then on, and one more is tried now and then; a busy login gate
  teaches nothing (see Connections per server, under [GUI](#gui)).
- **Checking:** SSH protects the bytes in flight. To compare downloads with the server's copy
  end to end, turn on Verify downloads (or `--verify`).

## Logging

grab can keep a log of what it does, for finding out what happened: Settings → Logging, or
`log = on` in grab.conf's `[grab]`. It is off by default. The window and the `grab` command both
write it, into the same file.

- **Where:** `%LOCALAPPDATA%\grab\logs\grab.log`, on this PC only (another configuration's is in
  `logs\<folder>-<id>`, so two never share a log). **Choose…** in Settings picks another file, in
  a Save As dialog that asks nothing about a file already there, since grab appends to it; grab
  first checks it can write there, and when it can't, "grab can't write there: …" shows under the
  file and nothing changes. **Default** goes back to the usual file, and **Open folder** shows the
  log in Explorer (making its folder first when needed). In grab.conf it is `log_file`, a full
  path.
- **The status line** under the file says "Off: nothing is written.", "Writing to
  C:\…\grab.log (2.3 MiB).", or, in red, why grab can't.
- **A line** holds the time (ISO with milliseconds and the UTC offset, whatever Settings →
  Interface says), the program (`gui` for the window, `cli` for the command) and its process id,
  then the event and its fields, separated by tabs:
  ```
  2026-11-30 06:47:12.193 +04:00	cli 9488	download	done	Main	/tmp/x/cli.bin	1.7 s	checksum verified (MD5)
  ```
- **What is logged** by both programs: each one's start and stop (its version and grab.conf; for
  the command what it was asked to do, with `-r`, an upload's local files, `-> DEST` and `-n`, but
  never the search words; then, when save-to rules chose some picks' folders, a `download` line
  with `-> by rules`, the server and `2 of 3 picks`; and at the end its exit code); logins (the
  server, user@host:port, directly or through which proxy or jump host, and "ok in 0.6 s" with
  what was agreed and the server's hello ("SSH-2.0-OpenSSH_10.6"), or "failed" with the kind of
  failure and grab's words, then its hint and the system's own text where there are some; a jump
  host's own login as "jump host Main for Lab", and "lost" when it drops); each login a server
  turned away, as `connections` lines (what it taught, "turned away: learned", in the words
  `-v` uses, what grab knew then, "4 open · alone · the server · before its hello", and the
  error), with what grab didn't remember ("not remembered", another grab being connected there)
  and its tries at one more ("trying", "try worked", "try failed"); downloads and uploads (their
  start with the server, the path
  and where it goes, with `rule=downloads/tv` when a save-to rule chose the folder, and how they
  ended, with the error, Verify's result and "to be tried again
  by itself" where there is one: in the window done, failed, paused, cancelled or skipped; from
  the command done, failed, stopped, skipped or quit (an upload: done, skipped, stopped or
  failed), with the seconds; and "tried again" for an uploaded file whose write the server
  refused with room free, with its words); the queue's end (`queue` lines: the choice, the countdown and how
  long, a stop, Cancel, a drop and why, the act and when it was chosen; for the command the run's
  exit code with its `--then`) and what grab asked of Windows (`power` lines: keep awake on and off,
  an act, waking up, why one wasn't done); servers added (with how they log in: password, ssh-agent,
  key file, key in grab's store), edited, removed, trusted and tested, and a host key that
  couldn't be read or has changed (its fingerprints); and update checks with what they found. The window adds servers made default,
  its changes to files on servers (rename, move, copy, delete, new folder) and their results,
  a download's When done (`when done` lines: its move, from where to where and how it ended, and its open and show), file list refreshes, the
  changes to grab.conf's `[grab]` made in Settings, and what went wrong in Play (`play` lines,
  never one for a request that went well, never the player's address: a request that ended early
  and why, such as "no bytes for 30 s", with how Play's connections stood ("Play's connections: 2
  waiting their turn · Main: 2 of 2 in use, none Play's"); a first byte later than 5 s, or a wait
  that long later in a request; a Play that waited over 5 s for a connection to start, or failed
  to start; a connection lost or not logged in; reads that stopped; a file shorter than its size
  said; a request past the file's end (a file still growing on the server); a request for a Play
  let go; requests turned away when 16 were open).
- **Never written:** passwords, passphrases, proxy passwords and keys, or anything from grab's
  password store; nothing can turn that on. Searches aren't logged at all, nor are the window's own
  settings (Appearance, Checksums, Files at once, Sleep, the update check, folders and formats,
  trying again by itself). The log does name your servers, user names, addresses, folders and files,
  which is why it is off until you turn it on.
- **A name can't fake a line:** a server's names can hold line breaks, so a backslash is written
  `\\`, a tab, line feed and carriage return `\t`, `\n` and `\r`, other control characters and
  bytes that aren't UTF-8 `\xNN`, and bidi controls, C1 controls, U+2028 and U+2029 as
  `⟨U+202E⟩`. The file is always UTF-8.
- **Size:** when a line would take the log past 10 MiB, it becomes `grab.1.log` and a new one
  starts; the older ones move up a number (`grab.2.log`, …), and those past "Older log files kept"
  (`log_keep`: 1 by default, up to 99; 0 keeps none, -1 every one) are deleted. A file you named
  keeps its pattern (`notes.txt`, `notes.1.txt`). While another program holds the log open
  without letting it be renamed, nothing rotates, and the log grows past 10 MiB until that program
  lets go.
- **grab touches only its own files:** the log and its row `.1`, `.2`, …, counted up to the first
  number that isn't there. Another file in the folder, such as a dated copy (`grab.20261130.log`),
  is never renamed or deleted.
- **Clear logs…** deletes the log and its older files after asking ("Clear grab's logs?", naming
  the file and its folder); nothing else in the folder is touched. While logging is on, a new file
  starts with a line saying so.
- **Two programs at once:** each line goes into the file whole, one writer at a time across the
  window and every `grab` command (a lock named after the file), rotation included, so no line is
  lost or split.
- **When it can't be written** (its folder gone, a full disk, a share away), nothing stops: the
  window says so once in its banner ("grab couldn't write its log (…); it goes on without it."),
  the command once on stderr, and the status line turns red. For 30 seconds after a failure no
  line is tried, so a log on a share that is away slows nothing down; the first line written again
  says how many weren't ("6 lines not written: the log couldn't be written"), and the status line
  reads "Writing to …" again.
- **When a change counts:** the window applies it at once; the command reads `log`, `log_file` and
  `log_keep` when it starts. A hand edit of grab.conf reaches the window when Settings opens, or at
  its next start.
- grab 0.27 and before write no log, and name the three keys once as not grab.conf settings.

## Layout

```
src/cli.*       argument parsing            src/remote.*   remote paths, match ranking and picking
src/ini.*       INI reader (grab.conf)      src/listing.*  remote path joining, hit filters
src/config.*    grab.conf, old binds        src/match.*    word and glob matching
src/quote.*     Windows + sh quoting        src/process.*  CreateProcess / posix_spawn wrappers
src/util.*      strings, paths, environment src/main.cpp   the five steps
src/servers.*   host keys, conf edits
src/engine.*    a server's context, its connection settings, searches
src/server_ops.* add/edit/trust/remove/test src/update.*   `grab update`, the window's check
src/server_cli.cpp `grab server ...`: the questions, list and test lines
src/server_prompt.* the route questions of `grab server add` and `edit`: a proxy or a jump host
src/server_conf.* a server's grab.conf keys (host, port, user, auth...) and the checks they pass
src/passwords.* grab's password store: DPAPI, each value bound to its user@host:port
src/rclone_conf.* rclone.conf read as rclone reads it (for the import only)
src/rclone_import.* the one-time move of 0.19's servers from rclone.conf into grab.conf; deleting grab's old files
src/guard.*     settings grab's own client can't serve (an ssh command, a proxy where grab doesn't take one...): refused, and why; which proxy a server goes through; the copy of a jump host for older grabs
src/proxy.*     proxies: the `proxy` line's forms, rclone's, and the SOCKS5 and HTTP CONNECT handshakes
src/jump.*      jump hosts: one login per server behind one, its forwarded connections and the pump that carries them
src/notices.*   the one-time notes about settings (notices.json)
src/fetch.*     resumable ranged downloads  src/conn_budget.* per-server connection sharing
src/folder.*    a folder's listed files, their states, which files the tree shows
src/folder_job.*    a folder download, shared by the window and the command
src/cli_download.*  the command's downloads
src/cli_upload.*    `grab upload`: LOCAL's names, the question about files there, each item in turn
src/cli_console.*   the command's console: live progress line, Ctrl+C, the schedule followed
src/progress_line.* that line's text
src/upload.*    one file's resumable upload: temps, records, placing, the write check
src/upload_folder.* a folder upload (scheduled as folder downloads, folder_sched.hpp); src/local_walk.* its files
src/upload_check.*  the check before an upload: what goes, the server's side; src/upload_existing.* the five choices
src/auto_retry.* the window's failed transfers tried again by themselves: one try per server, the waits
src/log.*       the log file: lines, escaping, rotation, two writers under one lock
src/regional.*  Windows' date and time patterns, for the window's "Like Windows" dates
src/about.*     Settings → About: grab's links, Windows' name, the version info line
src/rate.*      speed limit: token bucket, --limit / --bwlimit rates
src/schedule.*  speed schedule: rules, the limit at a time of the week, its next change
src/verify.*    checking downloads: the server's md5sum and grab's MD5, by path; what proves a mismatch
src/play_stream.* Play: the player's local stream over grab's connections (warm start, cache, seeks)
src/gui/play_server.* the player, started without rclone's variables
src/ssh_read.*  one file read over pooled connections (previews); src/preview_jobs.* the viewer's fetches and cache
src/local_name.* server names as safe Windows names (rclone's encoding, device names)
src/rclone_encoding.* rclone's own name encoding, which grab's paths and local names keep
src/existing.*  a different file already there: replace, keep both ("name (2).ext") or skip
src/file_type.* file kinds by extension (as the window's icons and filters), --type/--min-size
src/browse.*    browse mode: a server's folders from its file list, deeper ones live
src/pins.*      Quick access: the window's pinned folders, sealed; grab's own changes carry them
src/saveto.*    save-to rules: matching, where a pick lands, the sealed file, refusals' words
src/sealed_file.* the sealed-file code pins and save-to rules share: load, update, set aside
src/cli_dest.*  where the command's downloads go: DEST, the save-to rules, the question
src/file_list.* saved file lists: fetch, search, freshness, the .list files
src/secrets.*   0.19's 'secrets' store, read by the import; rclone's obscured form
src/ui_origin.* what the window may show and whose messages count (exact addresses)
src/window_size.* the window's default size, and the one-time growth of one an older grab saved
src/ssh.*       grab's own SSH connections (libssh2): host keys, login, SFTP channels, commands
src/sftp.*      grab's own SFTP client: pipelined reads with exact bounds, listings, stat
src/ssh_pool.*  a server's connections kept open and lent to downloads, searches and Browse
src/ssh_target.* a server's grab.conf section and saved password as an SSH login
src/ssh_walk.*  a server's folder tree over SFTP: several folders in flight per connection
src/ssh_find.*  searches and lists with the server's GNU find over a command; the find check
src/ssh_hash.*  the server's MD5 for verification: md5sum over a command, batched; the hash check
src/queue_end.* when the queue ends: the choice, once, the natural end, the countdown, the gap rule, their words
src/power.*     what this PC can do, the choices offered, how an act goes (GRAB_NO_POWER), Local\grab-busy, keep-awake
src/power_act.cpp the act and the two questions to Windows, in grab.exe and grab-gui.exe only
src/cli_then.*  the command's --then: busy and keep-awake, the countdown, Ctrl+C
src/after_done.* When done per download: what runs once a row is done (Verify, Move, Open, Show)
src/move_to.*   When done's Move to: a rename on one drive, else a checked copy; the name question
cmake/power_guard.cmake the power-guard tests: no other source names a call that could act on the PC
cmake/vcpkg*    OpenSSL from vcpkg; cmake/vcpkg-ports/openssl pins 3.5 LTS
src/gui/        grab-gui: WebView2 host, tray, settings backend, ui/ (HTML, CSS, JS)
installer/      Inno Setup script           tools/         make_icon.py (src/gui/grab.ico)
tests/          doctest unit tests (doctest and the tests' rclone fetched by CMake)
tests/page/     the window's page logic in a headless Edge (run_page_test.ps1, test.js)
```

## Releasing

GitHub Actions ([build.yml](../.github/workflows/build.yml)) builds and tests every push and pull
request with MSVC and clang-cl; the clang-cl job also runs the page-logic tests (`tests/page`) in
the runner's Edge. Pushing a version tag additionally runs the `dist` target, which
packs the portable zip and compiles the Inno Setup installer from
[installer/grab.iss.in](../installer/grab.iss.in), writes `SHA256SUMS.txt` for both, and attaches
all three to a GitHub Release. `grab update` depends on that checksum file.

1. Bump `project(grab VERSION x.y.z)` in `CMakeLists.txt` and commit.
2. `git tag vx.y.z` and `git push origin master --tags`.

The workflow refuses a tag that doesn't match the project version. Locally,
`cmake --build --preset clang-cl-release --target dist` always produces the zip and also the
installer when Inno Setup 6 is installed (`winget install JRSoftware.InnoSetup`).

## Third-party software

- **[rclone](https://rclone.org)**, © Nick Craig-Wood, MIT license
  ([licenses/rclone.txt](../licenses/rclone.txt)): grab reuses rclone's file-name encoding
  tables (its `lib/encoder`), so names land as grab 0.19 and before saved them, and its
  password-obscuring key, to read the passwords 0.19 kept. No rclone program ships with grab or
  runs from it.
  - The tests compare grab with rclone 1.75.1, which the build downloads for them alone and
    checks against rclone's published SHA-256 (`tests/CMakeLists.txt`; see [Build](#build)).
- **[libssh2](https://libssh2.org)**, BSD-3-Clause ([licenses/libssh2.txt](../licenses/libssh2.txt)),
  and **[OpenSSL](https://openssl-library.org)** 3.5 LTS, Apache-2.0
  ([licenses/openssl.txt](../licenses/openssl.txt)): built into grab, statically: grab's own SSH
  client, which downloads, searches, lists, browses, verifies, previews and plays.
  - **Pins:** libssh2 is a master commit (it has made no release since 1.11.1 in 2024 and its
    security fixes land on master), checked by SHA-256 in `CMakeLists.txt`. OpenSSL comes from
    vcpkg through grab's copy of its port, `cmake/vcpkg-ports/openssl` (vcpkg itself has moved
    on to 3.6), checked by SHA-512 and built without automatic loading of `openssl.cnf`.
  - **To bump:** see the comments by the pins (`CMakeLists.txt`,
    `cmake/vcpkg-ports/openssl/portfile.cmake`). Both are checked at every grab release.

## License

MIT, see [LICENSE](../LICENSE).
