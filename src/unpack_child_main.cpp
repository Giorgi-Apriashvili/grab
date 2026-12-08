// The unpacking child's own side (unpack_child.hpp): `grab.exe unpack --for-window` reads the request,
// unpacks with run() and writes its lines. A file of its own: run() brings the readers (libarchive,
// UnRAR, liblzma, zlib's inflate), which a program that only starts the child and reads its lines
// (grab-gui.exe, with the rest of unpack_child.cpp) never links (unpack_common.hpp).

#include "unpack_child.hpp"

#include "unpack_write.hpp"
#include "util.hpp"

#include <array>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <exception>
#include <expected>
#include <filesystem>
#include <format>
#include <functional>
#include <memory>
#include <new>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <variant>

#ifdef _WIN32
#include <windows.h> // IWYU pragma: keep (umbrella header for the Win32 API)

#include <fcntl.h>
#include <io.h> // IWYU pragma: keep (_setmode)
#endif

namespace grab::unpack {

namespace {

namespace fs = std::filesystem;

// The longest request the child reads: a set of 10 000 parts with long paths is under a few MiB.
constexpr std::size_t max_request = std::size_t{16} << 20U;

} // namespace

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

} // namespace grab::unpack
