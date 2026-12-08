#include "unpack_child.hpp"

#include "existing.hpp"
#include "json.hpp"
#include "local_name.hpp"
#include "process.hpp"
#include "rclone_encoding.hpp"
#include "unpack_write.hpp"
#include "util.hpp"

#include <array>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#ifdef _WIN32
#include <windows.h> // IWYU pragma: keep (umbrella header for the Win32 API)

#include <fcntl.h>
#include <io.h> // IWYU pragma: keep (_setmode)
#endif

namespace grab::unpack {

namespace {

namespace fs = std::filesystem;
using json::Value;

// The longest request the child reads: a set of 10 000 parts with long paths is under a few MiB.
constexpr std::size_t max_request = std::size_t{16} << 20U;

Value str(const fs::path& p) {
    return Value::make_string(util::path_to_utf8(p));
}
Value num(std::uint64_t n) {
    return Value::make_number(static_cast<double>(n));
}
Value seconds(std::optional<std::int64_t> s) {
    return s ? Value::make_number(static_cast<double>(*s)) : Value{};
}
Value strings(const std::vector<std::string>& items) {
    Value a = Value::make_array();
    for (const auto& s : items) a.push(Value::make_string(s));
    return a;
}

Value sources(const std::vector<Source>& list) {
    Value a = Value::make_array();
    for (const auto& s : list) {
        Value o = Value::make_object();
        o.set("path", str(s.path));
        o.set("own", Value::make_bool(s.own));
        a.push(std::move(o));
    }
    return a;
}

// --- reading JSON fields ---

const Value* member(const Value& o, std::string_view key, Value::Kind kind) {
    const Value* v = o.find(key);
    return v != nullptr && v->kind == kind ? v : nullptr;
}
std::optional<std::string> text_of(const Value& o, std::string_view key) {
    const Value* v = member(o, key, Value::Kind::string);
    return v != nullptr ? std::optional<std::string>(v->str) : std::nullopt;
}
// A whole number of at least 0 (JSON numbers are doubles: exact to 2^53).
std::optional<std::uint64_t> count_of(const Value& o, std::string_view key) {
    const Value* v = member(o, key, Value::Kind::number);
    if (v == nullptr || v->number < 0 || v->number > 9007199254740992.0 || v->number != static_cast<double>(static_cast<std::uint64_t>(v->number))) {
        return std::nullopt;
    }
    return static_cast<std::uint64_t>(v->number);
}
std::optional<std::int64_t> time_of(const Value& o, std::string_view key) {
    const Value* v = member(o, key, Value::Kind::number);
    if (v == nullptr || v->number < -9007199254740992.0 || v->number > 9007199254740992.0) return std::nullopt;
    return static_cast<std::int64_t>(v->number);
}
bool flag_of(const Value& o, std::string_view key) {
    const Value* v = member(o, key, Value::Kind::boolean);
    return v != nullptr && v->boolean;
}
// A request's true or false: left out (or null) is false; anything but a boolean is refused, so a
// "yes" or a 1 is never read as false.
std::expected<bool, std::string> strict_flag(const Value& o, std::string_view key) {
    const Value* v = o.find(key);
    if (v == nullptr || v->kind == Value::Kind::null) return false;
    if (v->kind != Value::Kind::boolean) return util::failf(R"("{}" isn't true or false)", key);
    return v->boolean;
}
// A request's path: UTF-8 throughout, or refused (a path from bytes that aren't would throw).
std::optional<fs::path> utf8_path(std::string_view text) {
    if (!rclone_enc::valid_utf8(text)) return std::nullopt;
    return util::path_from_utf8(text);
}
std::vector<std::string> strings_of(const Value& o, std::string_view key) {
    std::vector<std::string> out;
    if (const Value* a = member(o, key, Value::Kind::array)) {
        for (const auto& item : a->items) {
            if (item.kind == Value::Kind::string) out.push_back(item.str);
        }
    }
    return out;
}

std::expected<std::vector<Source>, std::string> sources_of(const Value& o, std::string_view key) {
    std::vector<Source> out;
    const Value* a = o.find(key);
    if (a == nullptr || a->kind == Value::Kind::null) return out;
    if (a->kind != Value::Kind::array) return util::failf("\"{}\" isn't a list", key);
    for (const auto& item : a->items) {
        const auto path = item.kind == Value::Kind::object ? text_of(item, "path") : std::nullopt;
        if (!path || path->empty()) return util::failf(R"(an item of "{}" has no "path")", key);
        auto p = utf8_path(*path);
        if (!p) return util::failf(R"("{}" isn't UTF-8)", key);
        const auto own = strict_flag(item, "own");
        if (!own) return util::failf(R"(an item of "{}": {})", key, own.error());
        out.push_back(Source{.path = std::move(*p), .own = *own});
    }
    return out;
}

Unpacked failure(End end, std::string message) {
    return Unpacked{.end = end,
                    .message = std::move(message),
                    .good = false,
                    .entry = {},
                    .files = 0,
                    .bytes = 0,
                    .into = {},
                    .single = {},
                    .already = 0,
                    .skipped = 0,
                    .links = 0,
                    .other = 0,
                    .removed = 0,
                    .kept = 0,
                    .damaged = {},
                    .missing = {}};
}

std::optional<Event> event_of(const Value& o, std::string_view kind) {
    if (kind == "progress") {
        const auto stage = text_of(o, "stage");
        const auto done = count_of(o, "done");
        const auto total = count_of(o, "total");
        const auto parsed = stage ? parse_stage(*stage) : std::nullopt;
        if (!parsed || !done || !total) return std::nullopt;
        return Progress{.stage = *parsed, .done = *done, .total = *total};
    }
    if (kind == "headers") {
        const auto into = text_of(o, "into");
        if (!into) return std::nullopt;
        return Headers{.entries = count_of(o, "entries").value_or(0),
                       .files = count_of(o, "files").value_or(0),
                       .folders = count_of(o, "folders").value_or(0),
                       .links = count_of(o, "links").value_or(0),
                       .other = count_of(o, "other").value_or(0),
                       .bytes = count_of(o, "bytes").value_or(0),
                       .into = util::path_from_utf8(*into),
                       .own_folder = flag_of(o, "ownFolder")};
    }
    if (kind == "work") {
        const auto path = text_of(o, "path");
        if (!path) return std::nullopt;
        return Work{.path = util::path_from_utf8(*path)};
    }
    if (kind == "clashes") {
        const Value* files = member(o, "files", Value::Kind::array);
        if (files == nullptr) return std::nullopt;
        Clashes c{.files = {}, .more = count_of(o, "more").value_or(0)};
        for (const auto& f : files->items) {
            if (f.kind != Value::Kind::object) return std::nullopt;
            const auto entry = text_of(f, "entry");
            const auto path = text_of(f, "path");
            if (!entry || !path) return std::nullopt;
            c.files.push_back(Clash{.entry = *entry,
                                    .path = util::path_from_utf8(*path),
                                    .size = count_of(f, "size").value_or(0),
                                    .modified = time_of(f, "modified"),
                                    .folder = flag_of(f, "folder"),
                                    .there_size = count_of(f, "thereSize").value_or(0),
                                    .there_modified = time_of(f, "thereModified")});
        }
        return c;
    }
    if (kind == "placed") {
        const auto path = text_of(o, "path");
        if (!path) return std::nullopt;
        return Placed{.path = util::path_from_utf8(*path), .size = count_of(o, "size").value_or(0)};
    }
    if (kind == "archive") {
        const auto path = text_of(o, "path");
        const auto gone = text_of(o, "gone");
        if (!path || !gone) return std::nullopt;
        std::optional<Gone> g;
        for (const auto each : {Gone::recycled, Gone::deleted, Gone::kept}) {
            if (*gone == gone_name(each)) g = each;
        }
        if (!g) return std::nullopt;
        return Archive{.path = util::path_from_utf8(*path), .gone = *g, .why = text_of(o, "why").value_or("")};
    }
    return std::nullopt;
}

std::optional<Unpacked> result_of(const Value& o) {
    const auto end = text_of(o, "end");
    const auto message = text_of(o, "message");
    if (!end || !message || !parse_end(*end)) return std::nullopt;
    return Unpacked{.end = *parse_end(*end),
                    .message = *message,
                    .good = flag_of(o, "good"),
                    .entry = text_of(o, "entry").value_or(""),
                    .files = count_of(o, "files").value_or(0),
                    .bytes = count_of(o, "bytes").value_or(0),
                    .into = util::path_from_utf8(text_of(o, "into").value_or("")),
                    .single = util::path_from_utf8(text_of(o, "single").value_or("")),
                    .already = count_of(o, "already").value_or(0),
                    .skipped = count_of(o, "skipped").value_or(0),
                    .links = count_of(o, "links").value_or(0),
                    .other = count_of(o, "other").value_or(0),
                    .removed = count_of(o, "removed").value_or(0),
                    .kept = count_of(o, "kept").value_or(0),
                    .damaged = strings_of(o, "damaged"),
                    .missing = strings_of(o, "missing")};
}

// The words for the memory limit: "2 GB" for 2 GiB, as the plan's text has it.
std::string memory_words(std::uint64_t memory) {
    constexpr std::uint64_t gib = std::uint64_t{1} << 30U;
    return memory % gib == 0 ? std::format("{} GB", memory / gib) : util::format_size(memory);
}

} // namespace

int child_exit_code(End end) {
    switch (end) {
    case End::done: return child_unpacked;
    case End::clash: return child_clash;
    case End::cannot: return child_cannot;
    case End::failed:
    case End::cancelled: break;
    }
    return child_failed;
}

bool is_child_command(std::span<const std::string> args) {
    return args.size() == 2 && args[0] == "unpack" && args[1] == "--for-window";
}

std::string request_json(const Request& request) {
    Value o = Value::make_object();
    o.set("parts", sources(request.parts));
    o.set("sfv", sources(request.sfv));
    o.set("sfvPassed", Value::make_bool(request.sfv_passed));
    o.set("target", str(request.target));
    o.set("placement", Value::make_string(std::string(placement_name(request.placement))));
    o.set("mapping", Value::make_string(request.mapping.replace));
    o.set("existing", Value::make_string(std::string(existing::name(request.existing))));
    o.set("afterUnpack", Value::make_string(std::string(fate_name(request.fate))));
    return json::stringify(o);
}

std::expected<Request, std::string> parse_request(std::string_view text) {
    const auto v = json::parse(text);
    if (!v) return util::failf("it isn't JSON: {}", v.error());
    if (v->kind != Value::Kind::object) return util::fail("it isn't a JSON object");
    const auto sfv_passed = strict_flag(*v, "sfvPassed");
    if (!sfv_passed) return util::fail(sfv_passed.error());
    Request r{.parts = {},
              .sfv = {},
              .sfv_passed = *sfv_passed,
              .target = {},
              .placement = Placement::folder,
              .mapping = {},
              .existing = existing::Choice::ask,
              .fate = Fate::keep};
    auto parts = sources_of(*v, "parts");
    if (!parts) return util::fail(parts.error());
    if (parts->empty()) return util::fail("it names no parts");
    r.parts = std::move(*parts);
    auto sfv = sources_of(*v, "sfv");
    if (!sfv) return util::fail(sfv.error());
    r.sfv = std::move(*sfv);
    const auto target = text_of(*v, "target");
    if (!target || target->empty()) return util::fail("it has no \"target\"");
    auto target_path = utf8_path(*target);
    if (!target_path) return util::fail(R"("target" isn't UTF-8)");
    r.target = std::move(*target_path);
    if (const auto placement = text_of(*v, "placement")) {
        const auto p = parse_placement(*placement);
        if (!p) return util::failf(R"("placement" is "{}")", *placement);
        r.placement = *p;
    }
    if (const auto mapping = text_of(*v, "mapping")) {
        if (const auto why = local::replace_problem(*mapping); !why.empty()) return util::failf(R"("mapping": {})", why);
        r.mapping = local::Mapping{.replace = *mapping};
    }
    if (const auto answer = text_of(*v, "existing")) {
        const auto e = existing::parse(*answer);
        if (!e) return util::failf(R"("existing" is "{}")", *answer);
        r.existing = *e;
    }
    if (const auto fate = text_of(*v, "afterUnpack")) {
        const auto f = parse_fate(*fate);
        if (!f) return util::failf(R"("afterUnpack" is "{}")", *fate);
        r.fate = *f;
    }
    return r;
}

std::string event_line(const Event& event) {
    Value o = Value::make_object();
    std::visit(
        [&o](const auto& e) {
            using T = std::decay_t<decltype(e)>;
            if constexpr (std::is_same_v<T, Progress>) {
                o.set("event", Value::make_string("progress"));
                o.set("stage", Value::make_string(std::string(stage_name(e.stage))));
                o.set("done", num(e.done));
                o.set("total", num(e.total));
            } else if constexpr (std::is_same_v<T, Headers>) {
                o.set("event", Value::make_string("headers"));
                o.set("entries", num(e.entries));
                o.set("files", num(e.files));
                o.set("folders", num(e.folders));
                o.set("links", num(e.links));
                o.set("other", num(e.other));
                o.set("bytes", num(e.bytes));
                o.set("into", str(e.into));
                o.set("ownFolder", Value::make_bool(e.own_folder));
            } else if constexpr (std::is_same_v<T, Work>) {
                o.set("event", Value::make_string("work"));
                o.set("path", str(e.path));
            } else if constexpr (std::is_same_v<T, Clashes>) {
                o.set("event", Value::make_string("clashes"));
                Value files = Value::make_array();
                for (const auto& c : e.files) {
                    Value f = Value::make_object();
                    f.set("entry", Value::make_string(c.entry));
                    f.set("path", str(c.path));
                    f.set("size", num(c.size));
                    f.set("modified", seconds(c.modified));
                    f.set("folder", Value::make_bool(c.folder));
                    f.set("thereSize", num(c.there_size));
                    f.set("thereModified", seconds(c.there_modified));
                    files.push(std::move(f));
                }
                o.set("files", std::move(files));
                o.set("more", num(e.more));
            } else if constexpr (std::is_same_v<T, Placed>) {
                o.set("event", Value::make_string("placed"));
                o.set("path", str(e.path));
                o.set("size", num(e.size));
            } else {
                static_assert(std::is_same_v<T, Archive>);
                o.set("event", Value::make_string("archive"));
                o.set("path", str(e.path));
                o.set("gone", Value::make_string(std::string(gone_name(e.gone))));
                o.set("why", Value::make_string(e.why));
            }
        },
        event);
    return json::stringify(o);
}

std::string result_line(const Unpacked& result) {
    Value o = Value::make_object();
    o.set("event", Value::make_string("result"));
    o.set("end", Value::make_string(std::string(end_name(result.end))));
    o.set("message", Value::make_string(result.message));
    o.set("good", Value::make_bool(result.good));
    o.set("entry", Value::make_string(result.entry));
    o.set("files", num(result.files));
    o.set("bytes", num(result.bytes));
    o.set("into", str(result.into));
    o.set("single", str(result.single));
    o.set("already", num(result.already));
    o.set("skipped", num(result.skipped));
    o.set("links", num(result.links));
    o.set("other", num(result.other));
    o.set("removed", num(result.removed));
    o.set("kept", num(result.kept));
    o.set("damaged", strings(result.damaged));
    o.set("missing", strings(result.missing));
    return json::stringify(o);
}

std::optional<Line> parse_line(std::string_view line) {
    if (line.ends_with('\r')) line.remove_suffix(1);
    const auto v = json::parse(line);
    if (!v || v->kind != Value::Kind::object) return std::nullopt;
    const auto kind = text_of(*v, "event");
    if (!kind) return std::nullopt;
    if (*kind == "result") {
        auto r = result_of(*v);
        return r ? std::optional<Line>(std::move(*r)) : std::nullopt;
    }
    auto e = event_of(*v, *kind);
    return e ? std::optional<Line>(std::move(*e)) : std::nullopt;
}

#ifndef NDEBUG
std::function<void(const Event&)> hold_events(std::string_view spec, std::function<void(const Event&)> say,
                                              std::chrono::milliseconds every) {
    const auto first = spec.find(':');
    const auto second = first == std::string_view::npos ? first : spec.find(':', first + 1);
    if (second == std::string_view::npos) return say;
    const auto stage = parse_stage(spec.substr(0, first));
    const std::string_view number = spec.substr(first + 1, second - first - 1);
    std::uint64_t percent = 0;
    const auto [end, err] = std::from_chars(number.data(), number.data() + number.size(), percent);
    const fs::path file = util::path_from_utf8(spec.substr(second + 1));
    if (!stage || err != std::errc{} || end != number.data() + number.size() || percent > 100 || file.empty()) return say;
    struct Hold {
        Stage stage = Stage::unpack;
        std::uint64_t percent = 0;
        fs::path file;
        std::chrono::milliseconds every{};
        bool held = false; // once only
    };
    auto hold = std::make_shared<Hold>(Hold{.stage = *stage, .percent = percent, .file = file, .every = every, .held = false});
    return [say = std::move(say), hold](const Event& e) {
        const auto* p = std::get_if<Progress>(&e);
        if (p == nullptr || hold->held || p->stage != hold->stage || p->total == 0) return say(e);
        hold->held = true;
        // <percent> of the total, rounded up: the row shows a percent rounded down.
        const Progress at{.stage = hold->stage,
                          .done = p->total / 100 * hold->percent + (p->total % 100 * hold->percent + 99) / 100,
                          .total = p->total};
        std::error_code ec;
        while (!fs::exists(hold->file, ec)) {
            say(at);
            std::this_thread::sleep_for(hold->every);
        }
        say(e);
    };
}
#endif

int child_main() {
#ifdef _WIN32
    // Bytes in and out as they are (no CRLF, no ^Z as an end), and never a dialog: a crash or a drive
    // that isn't ready ends the child, which nobody would see a dialog of.
    static_cast<void>(_setmode(_fileno(stdin), _O_BINARY));
    static_cast<void>(_setmode(_fileno(stdout), _O_BINARY));
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
#endif
    const auto print = [](const std::string& line) {
        std::fwrite(line.data(), 1, line.size(), stdout);
        std::fputc('\n', stdout);
        std::fflush(stdout);
    };
#ifdef _WIN32
    // Started by hand in a console, it would wait for a request that never ends: it is grab's own
    // tool, fed by a pipe.
    if (GetFileType(GetStdHandle(STD_INPUT_HANDLE)) == FILE_TYPE_CHAR) {
        print(result_line(failure(End::failed, "Unpack failed: the request couldn't be read: grab.exe reads it from a pipe, not a console.")));
        return child_bad_request;
    }
#endif
    std::string text;
    std::array<char, 1 << 16> buffer{};
    while (text.size() <= max_request) {
        const std::size_t n = std::fread(buffer.data(), 1, buffer.size(), stdin);
        if (n == 0) break;
        text.append(buffer.data(), n);
    }
    std::expected<Request, std::string> request = util::fail("it is too long");
    try {
        if (text.size() <= max_request) request = parse_request(text);
    } catch (const std::exception& e) {
        request = util::fail(e.what());
    }
    if (!request) {
        print(result_line(failure(End::failed, std::format("Unpack failed: the request couldn't be read: {}.", request.error()))));
        return child_bad_request;
    }
    Seams seams = real_seams();
    seams.event = [&print](const Event& e) { print(event_line(e)); };
#ifndef NDEBUG
    // Live checks of the window: GRAB_TEST_UNPACK_HOLD holds the unpack at a stage (hold_events).
    if (const auto hold = util::getenv_utf8("GRAB_TEST_UNPACK_HOLD")) seams.event = hold_events(*hold, std::move(seams.event), std::chrono::seconds(1));
#endif
    try {
        const Unpacked result = run(*request, seams);
        print(result_line(result));
        return child_exit_code(result.end);
    } catch (const std::bad_alloc&) {
        // run() removed its work folder on the way out.
        print(result_line(failure(End::cannot, "Can't unpack: it needs more memory than grab could get.")));
        return child_cannot;
    } catch (const std::exception& e) {
        // Not reached by any known path: run() turns every failure into its result.
        print(result_line(failure(End::failed, std::format("Unpack failed: {}.", e.what()))));
        return child_failed;
    }
}

Unpacked child_result(const Ran& ran) {
    if (!ran.start_error.empty()) return failure(End::cannot, std::format("Can't unpack: grab.exe couldn't be started: {}.", ran.start_error));
    const auto memory = [&] {
        return failure(End::cannot, std::format("Can't unpack: it needs more memory than grab allows ({}).", memory_words(ran.memory)));
    };
    // The last result line, when there is a whole one.
    std::optional<Unpacked> result;
    std::string_view rest = ran.out;
    while (!rest.empty()) {
        const auto end = rest.find('\n');
        if (end == std::string_view::npos) break; // a line cut off: garbage
        if (auto line = parse_line(rest.substr(0, end)); line && std::holds_alternative<Unpacked>(*line)) {
            result = std::get<Unpacked>(std::move(*line));
        }
        rest.remove_prefix(end + 1);
    }
    // A child that ended by itself with its result said: that is what happened, even when a Cancel
    // came as it ended (its archives may be gone already). Only an unpack that didn't get done is put
    // down to the memory limit it hit.
    const bool own_end = ran.exit_code == child_unpacked || ran.exit_code == child_bad_request || ran.exit_code == child_clash ||
                         ran.exit_code == child_failed || ran.exit_code == child_cannot;
    if (result && own_end) {
        if (ran.memory_hit && result->end != End::done && result->end != End::clash) return memory();
        return std::move(*result);
    }
    if (ran.memory_hit) return memory();
    if (ran.silent) return failure(End::failed, "Unpack failed: it stopped answering.");
    if (ran.stopped) return failure(End::cancelled, "The unpack was stopped.");
    const auto code = static_cast<std::uint32_t>(ran.exit_code);
    return failure(End::failed, code <= 255 ? std::format("Unpack failed: grab.exe stopped (exit code {}).", code)
                                            : std::format("Unpack failed: grab.exe stopped (exit code 0x{:08X}).", code));
}

Unpacked run_child(const Request& request, const ChildRun& run) {
    std::stop_source own;
    const std::stop_callback linked(run.stop, [&own] { own.request_stop(); });
    // The silence watch: a child that says nothing for ChildRun::silence is stopped.
    std::mutex m;
    std::condition_variable_any wake;
    Silence silence(run.silence);
    silence.heard(std::chrono::steady_clock::now());
    bool silent = false;
    std::jthread watch([&](const std::stop_token& done) {
        std::unique_lock lock(m);
        while (!done.stop_requested()) {
            const auto deadline = silence.deadline();
            wake.wait_until(lock, done, deadline, [&] { return silence.deadline() != deadline; });
            if (done.stop_requested()) return;
            if (silence.over(std::chrono::steady_clock::now())) {
                silent = true;
                own.request_stop();
                return;
            }
        }
    });
    std::string partial;
    proc::RunOptions options;
    options.stop = own.get_token();
    options.detached = true;
    options.input = request_json(request);
    options.memory_limit = run.memory;
    options.on_output = [&](std::string_view chunk) {
        {
            const std::scoped_lock lock(m);
            silence.heard(std::chrono::steady_clock::now());
        }
        wake.notify_all();
        partial += chunk;
        std::size_t from = 0;
        for (auto end = partial.find('\n'); end != std::string::npos; end = partial.find('\n', from)) {
            if (auto line = parse_line(std::string_view(partial).substr(from, end - from)); line && run.event &&
                                                                                             std::holds_alternative<Event>(*line)) {
                run.event(std::get<Event>(*line));
            }
            from = end + 1;
        }
        partial.erase(0, from);
    };
    const std::vector<std::string> argv{util::path_to_utf8(run.grab_exe), "unpack", "--for-window"};
    const auto ran = proc::run_capture(argv, options);
    watch.request_stop();
    wake.notify_all();
    watch.join();
    if (!ran) {
        return child_result(Ran{.out = {},
                                .exit_code = 0,
                                .memory_hit = false,
                                .memory = run.memory,
                                .stopped = false,
                                .silent = false,
                                .start_error = ran.error()});
    }
    return child_result(Ran{.out = ran->out,
                            .exit_code = ran->exit_code,
                            .memory_hit = ran->memory_limit_hit,
                            .memory = run.memory,
                            .stopped = run.stop.stop_requested(),
                            .silent = silent,
                            .start_error = {}});
}

} // namespace grab::unpack
