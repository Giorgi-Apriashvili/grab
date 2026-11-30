#pragma once

// grab's log (SETTINGS.md 3.9, decision 8 as the user took it): one line per event, written by
// both programs (grab-gui and the grab command) to one file, off by default. Settings → Logging
// and grab.conf [grab]'s `log`, `log_file` and `log_keep` turn it on, pick the file (blank:
// %LOCALAPPDATA%\grab\logs\grab.log) and say how many older files stay when it is rotated at
// file_cap (grab.1.log, grab.2.log, ...: 1 by default, 0 none, -1 all of them).
//
// A line: "2026-11-29 14:05:12.345 +04:00<tab>gui 4812<tab>login<tab>Main<tab>..." (the local time
// with the UTC offset, whatever Interface's date format; the program and its process id; the event;
// its fields). Every field goes through escape(): backslashes, tabs, line breaks and control
// characters escaped and bidi controls shown, so a server's name holding a line break can't forge
// a line. The lines name servers, folders and files, never a password, a passphrase, a proxy's
// password, a key or anything from the passwords store: the callers hand this module plain strings
// and numbers built for it (ssh::Target and proxy::Proxy are never formatted whole).
//
// Two writers (the window and a command, or several commands) share the file: each line is
// appended in one write under the named mutex of the file's path (Local\grab-log-<hash>), and the
// rotation past the cap happens under the same mutex, so no line is lost or split (an abandoned
// mutex, a crashed writer's, is taken over). Events are rare, so opening the file for each line
// costs little. A log that can't be written (its folder can't be made, the disk is full) never
// breaks what grab was doing: write() throws nothing, the failure is said once (on_failure), the
// lines of the next half minute are dropped without another try (so a file on a share that is
// away doesn't slow a queue down line by line), and the first line that works again says how many
// weren't written.
//
// grab's own files are the log and the older ones rotation made beside it: <stem>.1<ext>,
// <stem>.2<ext>, ... in a row from 1, as far as the row goes. Rotation and Clear touch these and
// nothing else: not grab.20261130.log (somebody's dated copy), not a grab.7.log past a gap.

#include "config.hpp"

#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

namespace grab::log {

// The file's size at which it becomes <name>.1.<ext> and a new one starts.
inline constexpr std::uint64_t file_cap = std::uint64_t{10} * 1024 * 1024;
// log_keep: older files kept after a rotation. -1 keeps every one; 0 keeps none.
inline constexpr int default_keep = 1;
inline constexpr int unlimited_keep = -1;
inline constexpr int max_keep = 99;

// The settings as [grab] holds them (GrabDefaults::log, log_file and log_keep).
struct Settings {
    bool on = false;
    std::filesystem::path file; // empty: default_file
    int keep = default_keep;    // unlimited_keep to max_keep
    bool operator==(const Settings&) const = default;
};
[[nodiscard]] Settings settings_of(const GrabDefaults& defaults);

// Where the log of the configuration at `grab_conf` goes when log_file is blank:
// %LOCALAPPDATA%\grab\logs\grab.log, or logs\<the configuration's folder name, as state_dir names
// it>\grab.log for another configuration (GRAB_CONFIG, --config), so two never share a log.
[[nodiscard]] std::filesystem::path default_file(const std::filesystem::path& grab_conf);
// The file `settings` name: their own, else default_file.
[[nodiscard]] std::filesystem::path file_for(const Settings& settings, const std::filesystem::path& grab_conf);
// The k-th older file beside `file`: grab.log's grab.1.log, notes.txt's notes.1.txt.
[[nodiscard]] std::filesystem::path rotated(const std::filesystem::path& file, int k);
// grab's own files beside `file` that exist now: the file itself and its rotated ones (.1, .2, ...
// in a row from 1 until the first number that isn't there), nothing else in that folder: not a
// folder of such a name, not a number past a gap. What clear() deletes.
[[nodiscard]] std::vector<std::filesystem::path> own_files(const std::filesystem::path& file);

// One field as a line holds it: \ as \\, a tab, a line break as \t \n \r, another control character
// as \xNN, and each bidi control shown as ⟨U+202E⟩; so are the C1 controls and the line and
// paragraph separators (⟨U+0085⟩, ⟨U+2028⟩), which many readers break a line at, and a byte that
// isn't UTF-8 is written \xNN, so the file is UTF-8 whatever a name holds (local::log_visible).
[[nodiscard]] std::string escape(std::string_view field);
// The time a line starts with, for `now` in milliseconds since 1970 UTC: "2026-11-29 14:05:12.345
// +04:00" in local time.
[[nodiscard]] std::string time_text(std::int64_t unix_ms);

// The program's tag at the start of each line: "gui" or "cli". Once, at the program's start.
void set_program(std::string_view tag);

// What this process writes with from now on: `settings` for the configuration at `grab_conf`
// (the window applies a change at once; the command reads them when it starts). Makes nothing.
void configure(const Settings& settings, const std::filesystem::path& grab_conf);
// configure from grab.conf at `grab_conf` as it is now, quietly: a file that can't be read or
// parsed leaves logging off (the load's own error is said where grab.conf is loaded for real).
void apply(const std::filesystem::path& grab_conf);
[[nodiscard]] Settings settings();
[[nodiscard]] bool on();
// The file lines go to now (file_for of the settings).
[[nodiscard]] std::filesystem::path file();

// How the log stands, for Settings' status line: the file, its size now (0: none yet), and why the
// last write failed ("" when it worked; the size isn't looked up while it fails).
struct Status {
    std::filesystem::path path;
    std::uint64_t bytes = 0;
    std::string error;
};
[[nodiscard]] Status status() noexcept;

// Told once each time writing starts failing (not for every line), with why: the window's banner,
// the command's stderr; and once when a line is written again after that, with an empty why (the
// window's status line). Any thread, the writer's, after the file's mutex is released.
void on_failure(std::function<void(const std::string& why)> handler);

// One event: `event` a word (login, download, upload, server, setting, update, ...) and its fields,
// each escaped. Nothing when the log is off. Never throws, whatever the file or its folder does:
// a failure goes to on_failure's handler.
void write(std::string_view event, std::initializer_list<std::string_view> fields) noexcept;
void write(std::string_view event, const std::vector<std::string>& fields) noexcept;

// Whether `file` can be written (opened for appending, its folder made): for Settings' Choose...,
// before the path is saved. The error says why not. A file this makes and leaves empty is removed
// again.
[[nodiscard]] std::expected<void, std::string> probe(const std::filesystem::path& file) noexcept;

// Deletes grab's own log files beside the current file (own_files: the file and its rotated ones,
// nothing else), under the file's mutex: how many went, or the first error.
[[nodiscard]] std::expected<int, std::string> clear() noexcept;
[[nodiscard]] std::expected<int, std::string> clear(const std::filesystem::path& file) noexcept;

// The cap in this process: file_cap, or GRAB_TEST_LOG_CAP (bytes) for the tests and the live
// checks, which force a rotation with a small one.
[[nodiscard]] std::uint64_t cap();
void set_cap(std::uint64_t bytes); // tests
// How long writing waits after a failure before it tries again (30 s; the tests shorten it).
void set_retry_pause(std::chrono::milliseconds pause);

} // namespace grab::log
