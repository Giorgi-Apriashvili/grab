# grab

[![build](https://github.com/Giorgi-Apriashvili/grab/actions/workflows/build.yml/badge.svg)](https://github.com/Giorgi-Apriashvili/grab/actions/workflows/build.yml)

Fetch a file or folder from a Linux server **by name**. `grab` finds it over ssh, then
downloads it over several connections at once. Downloads are resumable: Ctrl+C keeps what is
on disk, and running the same command again continues from there. It uploads too, on the side.

```
grab -f releases  E:\Backup     # folder: E:\Backup\releases\...
grab -s movie.mkv E:\Backup     # file:   E:\Backup\movie.mkv
```

`DEST` is the parent directory in both modes; the item is recreated inside it under its
remote name.

This page is the short introduction. Everything else (every option, the window, grab.conf,
connections, building and releasing) is in the full documentation,
[docs/doc.md](docs/doc.md).

## What it does

- **Finds by name.** Every word of `TARGET` must appear in the name, ignoring case, in any
  order; several matches give a numbered list, best first, to pick from. Searches use the
  server's saved file list when it is under 15 minutes old, which makes them instant; otherwise
  grab fetches a new list first. The server is searched with GNU find where it has it, else by
  listing its folders over SFTP, the way for a Hetzner Storage Box, which doesn't run arbitrary
  commands.
- **grab's own SSH client** (libssh2 and OpenSSL, built in) does all of it. It logs in once per
  connection and keeps the connections open between files, searches and downloads. Logging in
  never prompts: grab uses the keys in ssh-agent, or the password or key passphrase from its
  encrypted store. A server's host key is pinned when you add it. It connects to the server
  directly, through the SOCKS5 or HTTP proxy you set for it (Tor, `ssh -D`, a company proxy), or
  through another of your servers as its jump host (a bastion). The proxy or the jump host looks
  up the server's name, and grab never goes around it; through a jump host the server's own
  session stays encrypted end to end.
- **Several connections, resumable.** A file comes in byte ranges over the server's connection
  budget (14 on Hetzner Storage Boxes, 12 elsewhere, or fewer once the server has shown it takes
  fewer) into `<name>.grabpart`, renamed when complete. A folder is listed once; its files of 2
  MiB and more come the same way, smaller ones beside them on every free connection. A file
  already there, with the same size and not older than the server's copy, is not fetched again.
- **The window.** `grab-gui.exe` (the **grab** Start-menu entry) is a window over the same
  engine, laid out like Explorer: browse and search a server's folders, preview images, text
  files and PDFs, play videos and audio in your own player streamed from the server, and follow
  the downloads in a sortable table (status, progress, speed and time left for each download and
  every file of a folder) with pause and resume, priorities (a folder's files too: which start
  first, and how its big ones share), finished files opened with a double-click (a program asks
  first), the total speed with a graph of its last minute, download and upload speed limits and
  a speed schedule.
- **Uploads, on the side.** Files and folders go the other way too: right-click a folder in the
  window's Browse, drag them from Explorer onto it, or run `grab upload`. grab checks that you
  can write there and asks before replacing anything; each file takes its name only when
  complete, and big ones resume.
- **Changing files on the server.** Right-click in Browse, or use Explorer's keys (F2, Del,
  Ctrl+X / C / V), to rename, delete, make folders, and cut, copy and paste within a server,
  which copies the data itself; deletes are confirmed first, and Properties shows permissions,
  owners, folder sizes and checksums.
- **Quick access.** Pin the folders you go back to, per server: a button beside the window's
  address bar lists them, Ctrl+D pins the open folder and Alt+1 to Alt+9 open the first nine.
  Pins stay on your PC, encrypted, and follow grab's own renames and moves.
- **Save-to rules.** Tell grab once that a server folder always downloads to a folder of yours
  (downloads/tv on Main → E:\Series): right-click it in the window's Browse, or add it in
  Settings. The server's folders below it follow under it, the Save to field shows where each
  download goes, and the `grab` command goes by the rules when it is given no `DEST`.
- **Unpacking after download.** Switch it on in Settings, and the rar, zip and 7z archives a
  download brings unpack once every part is in, checked against the release's .sfv first: a scene
  release's RAR set lands as its .mkv beside the archives, which are kept, or moved to the Recycle
  Bin or deleted, as you choose. Only archives grab has just downloaded, all or nothing, and
  `grab --unpack` does the same.
- **Sleep or shut down when the queue ends.** Choose Then: Sleep (or Hibernate, Shut down, Close
  grab) in the Downloads head or the tray, for once: when nothing is left to do, a 60-second
  countdown you can cancel, then the PC sleeps. Paused rows and questions don't keep it on, an app
  with unsaved work is never force-closed, and while grab works Windows doesn't put the PC to sleep
  for being idle. On the command line: `--then sleep`.
- **Settings in categories.** The window's Settings lists Servers, Connection, Transfers,
  Interface, Language, Updates, Logging and About, with a Find box: timeouts and tries for every
  server, dates and sizes your way, and more. **Logging to a file** is one of them, off by
  default: the window and the `grab` command both write the log, and it never holds a password
  or key.

## Requirements

- Windows 10/11. Nothing else to install: grab's SSH client is built in, and servers are set up
  with `grab server add` (or Settings in the window). Neither rclone nor ssh.exe is needed.
- The window needs the Microsoft Edge WebView2 Runtime, which ships with Windows 11 and current
  Windows 10. The `grab` command works without it.

## Install

Download from the [Releases page](https://github.com/Giorgi-Apriashvili/grab/releases):

- `grab-x.y.z-windows-x64-setup.exe`: per-user installer, no admin rights. It installs
  `grab.exe` and the `grab-gui.exe` window in `%USERPROFILE%\programs\grab\bin` and adds that
  folder to your user PATH, adds a **grab** Start-menu entry, and writes a starter config to
  `%APPDATA%\grab\grab.conf` if you don't have one. Its uninstaller keeps your config and
  servers.
- `grab-x.y.z-windows-x64.zip`: the same programs without an installer. Unpack it anywhere,
  keeping the two `.exe` files together.

The installer is not code-signed, so SmartScreen shows "Windows protected your PC" the first
time; choose "More info → Run anyway".

```powershell
grab update --check   # is a newer release out?
grab update           # download, verify and install it over this copy
```

`grab update` checks the download against the release's `SHA256SUMS.txt` and changes nothing
before that check passes. The window offers the same update. More in
[Install](docs/doc.md#install).

## Quick start

1. **Add a server** (or use Settings, the gear, in the window):

   ```powershell
   grab server add
   ```

   It asks for the server's host, port and user, how to log in (a password, a key file with an
   optional passphrase, or ssh-agent) and which folders to search. It shows the server's host
   key fingerprints and pins them once you confirm, saves the server as a section of grab.conf
   (its password or passphrase goes to grab's encrypted store, never into grab.conf), and tests
   the connection. `grab server list` shows your servers; `grab server test NAME` tests one
   again.

2. **Fetch a file, then a folder:**

   ```powershell
   grab lioness E:\TV               # every file with "lioness" in its name: pick from the list
   grab -s "lioness s03e08" E:\TV   # narrowed to one episode
   grab -f releases E:\Backup       # the folder, as E:\Backup\releases\...
   ```

   With several matches, answer `3`, `1-5,8`, `a` for all, Enter for `[1]`, or `q`. One live
   line shows the progress; Ctrl+C stops and keeps the partial files, and the same command again
   continues. Without `DEST`, grab asks where to save after you have picked, unless a save-to
   rule made in the window already says where.

3. **Open the window:** the **grab** Start-menu entry (`grab-gui.exe`). Pick a server, click
   through its folders or search them, select rows, choose where to save, and Download.
   Double-click or Space opens a file: videos and audio play in the program Windows uses for
   them, streamed from the server; images, text files and PDFs open in a viewer.

## Basic usage

```
grab [-s|--file | -f|--folder] TARGET [DEST] [options]

  -r, --remote NAME    grab.conf section to use (default: [grab] default_remote)
  -n, --dry-run        resolve the target and show what would be fetched; transfers nothing
      --first          take the best match instead of asking
      --all            take every match instead of asking
      --exact          match TARGET as a whole name or glob, case-sensitive
      --type KINDS     only files of these kinds, comma-separated: video, audio, image, text,
                       document, archive, program, disc, other
      --min-size SIZE  only files at least this big: 700M, 1.5G, 20GiB (a bare number is MiB)
      --max-size SIZE  only files at most this big
      --limit RATE     cap the download speed: 5M, 800K, 2.5 (a bare number is MiB/s), or off
      --verify         check each download against the server's checksum (MD5) afterwards
      --existing WHAT  a different file already where a download goes: replace, both or skip
  -v, --verbose        say how grab connects and searches
```

- `TARGET` is a search: every word must appear in the name, ignoring case, in any order. A
  `TARGET` containing `*`, `?` or `[` is a glob instead, also case-insensitive; one containing
  `/` is a path, absolute or relative to the login home, checked as-is. Without `-s` or `-f`,
  grab looks for files.
- `DEST` is the local parent directory and is created if missing. Without it, picks inside a
  server folder with a save-to rule go to the rule's folder, and grab asks where the others go
  after you have picked. A `DEST` always wins: `grab NAME .` saves into the current folder.
- A different file already where a download goes (another size, or older than the server's) is
  never replaced without asking: `[r]eplace, [k]eep both, [s]kip, [q]uit`. `--existing` answers
  in advance.
- Without `--limit`, grab follows the speed schedule set in the window; `--limit off` downloads
  without a limit.
- `grab upload LOCAL... [-r SERVER] REMOTE_DIR` sends files and folders the other way, into a
  server folder that must exist. `-n` shows what would go where; files already there are asked
  about, or `--existing` answers in advance. `grab -f upload` searches for a folder named upload.

```powershell
grab -n -f "season 2" E:\TV                          # show what would be fetched; fetch nothing
grab --all -s "lioness s03" E:\TV                    # every match, without asking
grab -f 'Season.0[1-3]*' E:\Backup                   # a glob
grab "limits" --type video --min-size 50M E:\Movies  # only videos of 50 MiB and more
grab -r box -s movie.mkv E:\Movies --limit 5M --verify
grab upload E:\Photos\holiday -r box /srv/photos     # upload a folder: /srv/photos/holiday
```

Exit codes: `0` ok, `1` usage, `2` config, `3` target not found or pick aborted, `4` remote
lookup failed (search or file list), `5` `grab update` failed, `6` a download or upload failed,
`130` stopped by Ctrl+C. Every option, and what downloads do: [Usage](docs/doc.md#usage);
uploads: [Uploading](docs/doc.md#uploading).

## Build from source

Toolchain: CMake ≥ 3.28, Ninja, and either LLVM clang-cl (default presets) or MSVC, plus
vcpkg on Windows for OpenSSL, libarchive (with zlib and liblzma) and UnRAR: the "vcpkg package
manager" component of Visual Studio (found on its own), or any vcpkg checkout named by
`VCPKG_ROOT`. The first configure builds them (a few minutes; UnRAR's source comes from
rarlab.com).

```powershell
cmake --preset clang-cl-debug
cmake --build --preset clang-cl-debug
ctest --preset clang-cl-debug --output-on-failure
# binary: build\clang-cl-debug\grab.exe   (release: clang-cl-release)
```

`cmake --install build\clang-cl-release` puts `grab.exe` and `grab-gui.exe` in
`%USERPROFILE%\programs\grab\bin` (no admin rights needed) and adds that directory to your user
PATH. More in [Build](docs/doc.md#build) and [From source](docs/doc.md#from-source).

## Documentation

[docs/doc.md](docs/doc.md) is the full documentation:

- [How it works](docs/doc.md#how-it-works): the steps of a run
- [GUI](docs/doc.md#gui): the window's folders, search and filters, previews and Play,
  downloads, the queue, priorities, speed limit and schedule, Verify downloads, connections per
  server, updates, [Quick access](docs/doc.md#quick-access),
  [save-to rules](docs/doc.md#save-to-rules),
  [changing files on the server](docs/doc.md#changing-files-on-the-server),
  [Settings](docs/doc.md#settings) by category
- [Configure](docs/doc.md#configure): servers, logins, grab's password store and host keys,
  [proxies](docs/doc.md#through-a-proxy), [jump hosts](docs/doc.md#through-a-jump-host),
  [grab.conf](docs/doc.md#grabconf),
  [servers grab won't connect to](docs/doc.md#servers-grab-wont-connect-to),
  [notes about settings](docs/doc.md#notes-about-settings),
  [environment](docs/doc.md#environment)
- [Coming from an earlier grab](docs/doc.md#coming-from-an-earlier-grab) (0.20 and before),
  [Going back to 0.20](docs/doc.md#going-back-to-020) and
  [Going back to 0.19](docs/doc.md#going-back-to-019)
- [Usage](docs/doc.md#usage): every option, matching and picking, downloads, `--`, exit codes
- [Uploading](docs/doc.md#uploading): uploads from the window and with `grab upload`
- [Lookup methods](docs/doc.md#lookup-methods): find, the walk over SFTP, the find check
- [File lists](docs/doc.md#file-lists): the saved lists searches use
- [Connections](docs/doc.md#connections): `max_connections`, `bind`, the timeouts, the
  defaults for every server in `[grab]`, tries and waits, the SSH methods grab offers, and what
  grab fixes
- [Logging](docs/doc.md#logging): the log file the window and the `grab` command write
- [Install](docs/doc.md#install), [Build](docs/doc.md#build), [Layout](docs/doc.md#layout),
  [Releasing](docs/doc.md#releasing)
- [Third-party software](docs/doc.md#third-party-software): versions, pins and how to bump them

## Third-party software

- **[rclone](https://rclone.org)**, © Nick Craig-Wood, MIT license
  ([licenses/rclone.txt](licenses/rclone.txt)): grab reuses its file-name encoding tables and its
  password-obscuring key, to name files and read old settings as grab 0.19 and before (which ran
  rclone) did. No rclone program ships with grab.
- **[libssh2](https://libssh2.org)**, BSD-3-Clause
  ([licenses/libssh2.txt](licenses/libssh2.txt)): built into grab, statically.
- **[OpenSSL](https://openssl-library.org)** 3.5 LTS, Apache-2.0
  ([licenses/openssl.txt](licenses/openssl.txt)): built into grab, statically.
- **[UnRAR](https://www.rarlab.com/rar_add.htm)** 7.23, RARLAB's UnRAR licence
  ([licenses/unrar.txt](licenses/unrar.txt)): built into grab.exe, statically, to read the rar
  archives it unpacks.
- **[libarchive](https://www.libarchive.org)** 3.8.11, BSD-2-Clause
  ([licenses/libarchive.txt](licenses/libarchive.txt)), with **[zlib](https://zlib.net)** 1.3.2, Zlib
  ([licenses/zlib.txt](licenses/zlib.txt)), and **[liblzma](https://tukaani.org/xz/)** 5.8.4 of XZ
  Utils, 0BSD ([licenses/liblzma.txt](licenses/liblzma.txt)): built into grab.exe, statically, to
  read the zip and 7z archives it unpacks.

Pins and how to bump them: [Third-party software](docs/doc.md#third-party-software).

## License

MIT, see [LICENSE](LICENSE).
