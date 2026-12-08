#pragma once

// The unpacking child (AFTER-DOWNLOAD.md 3.4): `grab.exe unpack --for-window`, exactly that form,
// grab's own tool and not in the help (`grab unpack` alone still searches for "unpack"). The window
// (chunk 2) and the command (chunk 5) run it once per set through run_child, so a crash in an
// archive reader, or a decompression that eats memory, ends the child and never them.
//
// The request: one JSON object on standard input, then the end of the input.
//   {"parts": [{"path": "E:\\D\\show.rar", "own": true}, {"path": "E:\\D\\show.r00", "own": true}],
//    "sfv": [{"path": "E:\\D\\show.sfv", "own": true}],
//    "sfvPassed": false,
//    "target": "E:\\D",
//    "placement": "folder",
//    "mapping": "",
//    "existing": "ask",
//    "afterUnpack": "keep"}
//   parts        the set's parts in order, the first part first, full paths in one folder; "own":
//                a download in the list brought it (only such files are ever removed). Needed.
//   sfv          the set's .sfv files, in the parts' folder; [] or left out when it has none.
//   sfvPassed    the parent checked the .sfv and every part matched: the child doesn't read it again.
//   target       the folder the files go into, or beside them a folder of their own (decision 2);
//                it must exist. Needed.
//   placement    "folder" (in a folder download's tree), "lone" or "rule-folder" (at the top of a
//                Save-to rule's own folder): where the files go, unpack_write.hpp.
//   mapping      [grab] name_replace: one character, or "" for grab's look-alikes.
//   existing     the answer to files already there that differ: "ask" (list them and end),
//                "replace", "both" (keep both, "name (2).ext"), "skip".
//   afterUnpack  after a good unpack: "keep", "recycle" (the Recycle Bin) or "delete".
// Left out, they default as above ([] , false, "folder", "", "ask", "keep"). A field of the wrong
// kind ("own": "yes"), an unknown value or a path that isn't UTF-8 refuses the request (exit 2).
//
// The lines: one JSON object per line on standard output (UTF-8, LF), each with its "event":
//   {"event":"progress","stage":"sfv"|"unpack"|"move","done":N,"total":N}
//                                    4 a second at most, the last one when done reaches total; "move"
//                                    counts files; while small files are written after the read is
//                                    through, the last line comes again at the same pace
//   {"event":"headers","entries":N,"files":N,"folders":N,"links":N,"other":N,"bytes":N,
//    "into":"E:\\D","ownFolder":false}                               the headers pass is through
//   {"event":"work","path":"E:\\D\\show.grabunpack"}                 the work folder is made
//   {"event":"clashes","files":[{"entry":"a.txt","path":"E:\\D\\a.txt","size":N,"modified":S,
//    "folder":false,"thereSize":N,"thereModified":S}],"more":N}      times in seconds since 1970
//   {"event":"placed","path":"E:\\D\\a.txt","size":N}                each file, once all are in place
//   {"event":"archive","path":"E:\\D\\show.rar","gone":"recycled"|"deleted"|"kept","why":"..."}
//   {"event":"result","end":"done"|"failed"|"cannot"|"clash"|"cancelled","message":"...",
//    "good":B,"entry":"...","files":N,"bytes":N,"into":"...","single":"...","already":N,
//    "skipped":N,"links":N,"other":N,"removed":N,"kept":N,"damaged":[...],"missing":[...]}
// The result line comes last, always. The child never waits for an answer: clashes end it, and
// the parent runs it again with "existing" set.
//
// Exit codes: 0 unpacked (good or not: the result says), 2 the request couldn't be read, 3 files
// already there need an answer, 4 the unpack failed, 5 it can't be unpacked (a password, a split zip,
// a method or memory the readers lack). A child its parent stopped exits 130 (proc::exit_stopped).
// Started with a console as its input, it says so and exits 2 at once.

#include "unpack_write.hpp"

#include <chrono>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <variant>

namespace grab::unpack {

inline constexpr int child_unpacked = 0;
inline constexpr int child_bad_request = 2;
inline constexpr int child_clash = 3;
inline constexpr int child_failed = 4;
inline constexpr int child_cannot = 5;
// The child's exit code for an unpack that ended so (cancelled: child_failed; the child itself is
// never cancelled, only stopped).
[[nodiscard]] int child_exit_code(End end);

// Whether a command line (without the program's name) is exactly `unpack --for-window`.
[[nodiscard]] bool is_child_command(std::span<const std::string> args);

// The request as the child reads it, and back.
[[nodiscard]] std::string request_json(const Request& request);
[[nodiscard]] std::expected<Request, std::string> parse_request(std::string_view text);

// One line of the child's (no '\n'), and back: an event or the result; nullopt for anything else
// (not JSON, an unknown event, a field of the wrong kind).
[[nodiscard]] std::string event_line(const Event& event);
[[nodiscard]] std::string result_line(const Unpacked& result);
using Line = std::variant<Event, Unpacked>;
[[nodiscard]] std::optional<Line> parse_line(std::string_view line);

// An unpack that ended `end` with `message` and nothing more to tell: the child's own refusals, and
// the parent's endings for a child that didn't end by itself (child_result).
[[nodiscard]] Unpacked failure(End end, std::string message);

// The child: reads the request from standard input, unpacks with the real disk and Recycle Bin,
// writes its lines to standard output. Returns the exit code. In src/unpack_child_main.cpp with
// hold_events: run() brings the readers, which the parent's side here doesn't need (grab-gui.exe).
[[nodiscard]] int child_main();

#ifndef NDEBUG
// Debug builds only, for live checks of the window (AFTER-DOWNLOAD.md chunk 3): the child's events
// through `say`, but held at the first progress of one stage until a file appears. `spec` is
// GRAB_TEST_UNPACK_HOLD's value, "<stage>:<percent>:<file>" (stage sfv, unpack or move; percent
// 0-100; the file's full path): that progress line says <percent> of the stage's total, and goes
// again every `every` while the file isn't there (the window stops a child that says nothing), then
// the real one follows and the unpack goes on. A release build unpacks a test set in milliseconds,
// too fast to see "Checking .sfv 40%" or to click Pause on "Unpacking 45%". `say` itself when `spec`
// isn't of that form.
[[nodiscard]] std::function<void(const Event&)> hold_events(std::string_view spec, std::function<void(const Event&)> say,
                                                            std::chrono::milliseconds every);
#endif

// --- the parent's side (chunks 2 and 5) ---

// The memory the child may commit (its job's limit), and how long it may say nothing.
inline constexpr std::uint64_t child_memory = std::uint64_t{2} << 30U;
inline constexpr std::chrono::minutes child_silence{5};

// How long a child may go without a line: no limit on the time (a 50 GB set on a slow disk is honest
// work), but one that has said nothing for this long is stopped.
class Silence {
public:
    explicit Silence(std::chrono::steady_clock::duration limit) : limit_(limit) {}
    void heard(std::chrono::steady_clock::time_point at) { last_ = at; }
    [[nodiscard]] std::chrono::steady_clock::time_point deadline() const { return last_ + limit_; }
    [[nodiscard]] bool over(std::chrono::steady_clock::time_point now) const { return now >= deadline(); }

private:
    std::chrono::steady_clock::duration limit_;
    std::chrono::steady_clock::time_point last_;
};

struct ChildRun {
    std::filesystem::path grab_exe; // grab.exe by its full path: beside grab-gui.exe, never from PATH
    std::stop_token stop;           // Cancel or Pause: the child's job ends, and the run is cancelled
    std::function<void(const Event&)> event; // each event line as it comes, on the reading thread
    std::uint64_t memory = child_memory;
    std::chrono::steady_clock::duration silence = child_silence;
};

// What a child's run left: its output, its exit, and why it ended when it didn't by itself.
struct Ran {
    std::string out;                 // standard output, every line
    int exit_code = 0;
    bool memory_hit = false;         // it asked for more than ChildRun::memory
    std::uint64_t memory = child_memory;
    bool stopped = false;            // ChildRun::stop
    bool silent = false;             // stopped after ChildRun::silence without a line
    std::string start_error;         // it couldn't be started
};
// The unpack's result from what the child left. A child that ended by itself (exit 0, 2, 3, 4 or 5)
// with a whole result line: that line, even when a Cancel came as it ended, except that a failed
// unpack that hit the memory limit says so. Otherwise: the memory limit, silence, the stop, or (a
// crash, garbage, a cut line) "Unpack failed: grab.exe stopped (exit code N)".
[[nodiscard]] Unpacked child_result(const Ran& ran);

// Runs `grab.exe unpack --for-window` on `request` (proc::run_capture: no console, in a job object
// that holds it to ChildRun::memory and ends it with its parent) and gives its result. After a
// cancel the set's work folder may be left: remove_work_folder takes it (the "work" line names it).
[[nodiscard]] Unpacked run_child(const Request& request, const ChildRun& run);

} // namespace grab::unpack
