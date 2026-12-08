#include "unpack.hpp"

#include "part_file.hpp"
#include "util.hpp"

#include <archive.h>
#include <archive_entry.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <windows.h> // IWYU pragma: keep (umbrella header for the Win32 API, whose types unrar.h uses)

#include <unrar.h> // RARLAB's UnRAR library: its dll.hpp (cmake/vcpkg-ports/unrar)

#include <exception>
#include <mutex>
#endif

namespace grab::unpack {

namespace {

namespace fs = std::filesystem;
using namespace std::string_view_literals;

// How much libarchive reads from a part at a time, and how much data one read hands on.
constexpr std::size_t part_block = std::size_t{1} << 20U;
constexpr std::size_t data_block = std::size_t{1} << 16U;

constexpr std::string_view password_message = "it's protected by a password";
constexpr std::string_view memory_message = "it needs more memory than grab could get";
constexpr std::string_view cancelled_message = "the read was cancelled";

// A RAR4 archive's first bytes, and a RAR5 one's.
constexpr std::string_view rar4_marker{"Rar!\x1a\x07\x00", 7};
constexpr std::string_view rar5_marker{"Rar!\x1a\x07\x01\x00", 8};

Result failure(Outcome outcome, std::string message, std::string entry, std::size_t entries) {
    return Result{.outcome = outcome,
                  .message = std::move(message),
                  .entry = std::move(entry),
                  .entries = entries,
                  .opened = {},
                  .no_end = {}};
}

std::string leaf(const fs::path& path) {
    return util::path_to_utf8(path.filename());
}

bool stop_asked(const std::atomic<bool>* cancel) {
    return cancel != nullptr && cancel->load(std::memory_order_relaxed);
}

// A read's progress as the sink hears it: never back, never past the total.
struct Progress {
    const Sink* sink = nullptr;
    std::uint64_t total = 0;
    std::uint64_t reported = 0;

    void report(std::uint64_t done) {
        done = std::min(done, total);
        if (done <= reported || !sink->progress) return;
        reported = done;
        sink->progress(done, total);
    }
};

// Which reader a set goes to, by its first part's first bytes.
enum class Format {
    rar,
    zip,
    seven_zip,
    unknown,
};

Format format_of(std::string_view head) {
    // RAR4 and RAR5 (RARLAB's technotes), a zip's first local header or an empty zip's end of
    // directory, a 7z's signature header.
    if (head.starts_with(rar4_marker) || head.starts_with(rar5_marker)) return Format::rar;
    if (head.starts_with("PK\x03\x04"sv) || head.starts_with("PK\x05\x06"sv)) return Format::zip;
    if (head.starts_with("7z\xbc\xaf\x27\x1c"sv)) return Format::seven_zip;
    return Format::unknown;
}

// The first bytes of `part` (at most 8), fewer when it is shorter; nullopt when it can't be read.
std::optional<std::string> head_of(const fs::path& part) {
    std::ifstream in(part, std::ios::binary);
    if (!in) return std::nullopt;
    std::string head(8, '\0');
    in.read(head.data(), static_cast<std::streamsize>(head.size()));
    if (in.bad()) return std::nullopt;
    head.resize(static_cast<std::size_t>(in.gcount()));
    return head;
}

// --- zip and 7z: libarchive, through grab's own callbacks ---

// libarchive's words for the last failure. The 7z reader says only "Seek error" when what it seeks
// (its header, a packed stream) lies past the parts' end: a part is missing, or one is cut short.
std::string error_text(archive* a) {
    const char* text = archive_error_string(a);
    if (text == nullptr) return "libarchive gave no reason";
    if (std::string_view(text) == "Seek error") return "it ends early: a part is missing or cut short";
    return text;
}

// Whether libarchive's words say the entry is packed with a method this build can't read (no
// bzip2, zstd or Deflate64 here): it gives no code of its own for that.
bool unknown_method(std::string_view text) {
    return text.starts_with("Unsupported ZIP compression method") || text.starts_with("Unknown codec ID") ||
           text.ends_with("codec is unsupported");
}

// Whether a header's warning is only about a name libarchive couldn't convert to the locale's code
// page (the entry's wide name may still be there). The zip reader also warns when a local header
// disagrees with the central directory, and keeps the local header's values: that fails the set.
bool name_warning(std::string_view text) {
    return text.starts_with("Pathname cannot be converted") || text.starts_with("Symlink cannot be converted");
}

// Fails `result` with libarchive's words: unsupported when the archive holds encrypted entries or
// the entry needs a packing method this build lacks, damaged otherwise. Only for an open archive:
// when the open fails, libarchive may have picked no reader, and asking it about encryption then
// reads past its list of readers (3.8.11's choose_format).
Result& fail(Result& result, archive* a, std::string entry) {
    std::string text = error_text(a);
    const bool encrypted = archive_read_has_encrypted_entries(a) > 0;
    // Memory a decompressor couldn't get (liblzma's dictionary past the child's job limit) isn't
    // damage: libarchive says so with ENOMEM.
    const bool memory = archive_errno(a) == ENOMEM;
    result.outcome = encrypted || memory || unknown_method(text) ? Outcome::unsupported : Outcome::damaged;
    result.message = encrypted ? std::string(password_message) : memory ? std::string(memory_message) : std::move(text);
    result.entry = std::move(entry);
    return result;
}

std::optional<std::string> name_of(archive_entry* e) {
    if (const wchar_t* wide = archive_entry_pathname_w(e)) return util::to_utf8(wide);
    if (const char* utf8 = archive_entry_pathname_utf8(e)) return std::string(utf8);
    return std::nullopt;
}

// The entry's modified time in nanoseconds since 1970, when its header gives one that 64 bits of
// nanoseconds hold (the years 1678 to 2261).
std::optional<std::int64_t> la_modified(archive_entry* e) {
    if (archive_entry_mtime_is_set(e) == 0) return std::nullopt;
    constexpr std::int64_t most = std::numeric_limits<std::int64_t>::max() / 1'000'000'000 - 1;
    const auto seconds = static_cast<std::int64_t>(archive_entry_mtime(e));
    if (seconds > most || seconds < -most) return std::nullopt;
    return seconds * 1'000'000'000 + archive_entry_mtime_nsec(e) % 1'000'000'000;
}

Kind kind_of(archive_entry* e) {
    // A hard link is a file entry that names another.
    if (archive_entry_hardlink(e) != nullptr || archive_entry_hardlink_w(e) != nullptr) return Kind::link;
    switch (archive_entry_filetype(e)) {
    case AE_IFREG: return Kind::file;
    case AE_IFDIR: return Kind::folder;
    case AE_IFLNK: return Kind::link;
    default: return Kind::other;
    }
}

struct LaRead;

// One part as libarchive's client data: libarchive goes from one to the next (switch), and seeks
// in the one it is at.
struct LaPart {
    LaRead* read = nullptr;
    std::size_t index = 0;
    PartFile file; // open while libarchive is at this part
};

// grab's side of a libarchive read.
struct LaRead {
    std::span<const fs::path> parts;
    std::vector<LaPart> nodes;
    std::vector<bool> reached;   // libarchive went to the part: to read it, or to seek in it
    std::vector<bool> read_from; // the part gave libarchive bytes after the archive was open
    bool open = false;           // archive_read_open1 has returned (its format bids read first bytes)
    std::vector<std::byte> buffer;       // what the read callback hands libarchive
    std::uint64_t consumed = 0;          // bytes read and skipped: the read's progress
    const std::atomic<bool>* cancel = nullptr;
    bool cancelled = false;
};

// The callbacks below run inside libarchive's C code, so nothing may leave them as an exception;
// only a std::bad_alloc can come.
int out_of_memory(archive* a) {
    archive_set_error(a, ENOMEM, "out of memory");
    return ARCHIVE_FATAL;
}

void say(archive* a, const std::string& why) {
    constexpr int misc = -1; // libarchive's own ARCHIVE_ERRNO_MISC (archive_platform.h), for no errno
    archive_set_error(a, misc, "%s", why.c_str());
}

// The part a callback's client data is.
LaPart& part_of(void* data) {
    return *static_cast<LaPart*>(data);
}

// Opens the part when it isn't open: false, with libarchive told why, when it can't be.
bool ready(archive* a, LaPart& p) {
    if (p.file.is_open()) return true;
    const fs::path& path = p.read->parts[p.index];
    auto file = PartFile::open(path);
    if (!file) {
        say(a, file.error().missing ? "a part is missing: " + leaf(path)
                                    : std::format("a part couldn't be opened: {}: {}", leaf(path), file.error().message));
        return false;
    }
    p.file = std::move(*file);
    p.read->reached[p.index] = true;
    return true;
}

int la_open(archive* a, void* data) {
    try {
        return ready(a, part_of(data)) ? ARCHIVE_OK : ARCHIVE_FATAL;
    } catch (...) {
        return out_of_memory(a);
    }
}

la_ssize_t la_read(archive* a, void* data, const void** buffer) {
    try {
        LaPart& p = part_of(data);
        LaRead& r = *p.read;
        // Cancel between blocks: libarchive fails the read, and read_set says "cancelled".
        if (stop_asked(r.cancel)) {
            r.cancelled = true;
            say(a, std::string(cancelled_message));
            return ARCHIVE_FATAL;
        }
        if (!ready(a, p)) return ARCHIVE_FATAL;
        const auto got = p.file.read(r.buffer);
        if (!got) {
            say(a, std::format("a part couldn't be read: {}: {}", leaf(r.parts[p.index]), got.error()));
            return ARCHIVE_FATAL;
        }
        *buffer = r.buffer.data();
        if (*got > 0 && r.open) r.read_from[p.index] = true;
        r.consumed += *got;
        return static_cast<la_ssize_t>(*got);
    } catch (...) {
        return out_of_memory(a);
    }
}

// Skips forward in this part only; libarchive reads on into the next part for the rest.
la_int64_t la_skip(archive* a, void* data, la_int64_t request) {
    try {
        LaPart& p = part_of(data);
        if (!ready(a, p)) return ARCHIVE_FATAL;
        if (request <= 0) return 0;
        const std::uint64_t n = std::min(p.file.size() - p.file.position(), static_cast<std::uint64_t>(request));
        p.file.seek(p.file.position() + n);
        p.read->consumed += n;
        return static_cast<la_int64_t>(n);
    } catch (...) {
        return out_of_memory(a);
    }
}

la_int64_t la_seek(archive* a, void* data, la_int64_t offset, int whence) {
    try {
        LaPart& p = part_of(data);
        if (!ready(a, p)) return ARCHIVE_FATAL;
        const auto size = static_cast<la_int64_t>(p.file.size());
        la_int64_t from = 0;
        if (whence == SEEK_CUR) from = static_cast<la_int64_t>(p.file.position());
        else if (whence == SEEK_END) from = size;
        else if (whence != SEEK_SET) return ARCHIVE_FATAL;
        // Within the part: libarchive itself finds the part an offset of the whole set is in.
        if (offset < 0 ? from + offset < 0 : offset > size - from) {
            say(a, "a seek past a part's end: " + leaf(p.read->parts[p.index]));
            return ARCHIVE_FATAL;
        }
        p.file.seek(static_cast<std::uint64_t>(from + offset));
        return from + offset;
    } catch (...) {
        return out_of_memory(a);
    }
}

int la_switch(archive* a, void* from, void* to) {
    try {
        if (from != nullptr) part_of(from).file.close();
        return ready(a, part_of(to)) ? ARCHIVE_OK : ARCHIVE_FATAL;
    } catch (...) {
        return out_of_memory(a);
    }
}

int la_close(archive* /*a*/, void* data) {
    part_of(data).file.close();
    return ARCHIVE_OK;
}

Result la_entries(LaRead& read, const Sink& sink, const Options& options, Format format, Progress& progress) {
    Result result{.outcome = Outcome::clean, .message = {}, .entry = {}, .entries = 0, .opened = {}, .no_end = {}};
    const std::unique_ptr<archive, decltype(&archive_read_free)> owner(archive_read_new(), &archive_read_free);
    archive* a = owner.get();
    if (a == nullptr) return failure(Outcome::damaged, "out of memory", {}, 0);
    // The one reader the set's signature names, never _all (AFTER-DOWNLOAD.md 3.4). The zip reader
    // is the one that goes by the central directory, so every entry's size is known before its data
    // is read.
    if (format == Format::zip) archive_read_support_format_zip_seekable(a);
    else archive_read_support_format_7zip(a);
#ifdef _WIN32
    // A zip entry without the UTF-8 flag (and without Info-ZIP's Unicode path field, which libarchive
    // takes first) names itself in the OEM code page of the PC that packed it, as 7-Zip and Explorer
    // read it: CP437's 0x81 is 'ü'. libarchive's own default does the same, except in the "C" locale
    // grab runs in, where it would take each byte as one character (U+0081, which the name rules
    // drop). 7z names are always UTF-16.
    if (format == Format::zip) {
        const std::string oem = std::format("CP{}", GetOEMCP());
        archive_read_set_format_option(a, "zip", "hdrcharset", oem.c_str());
    }
#endif

    // A node per part, in order: libarchive reads on from one into the next, and its seeks find the
    // part an offset is in (7z's headers are at its end, the zip reader starts from its directory).
    archive_read_set_open_callback(a, &la_open);
    archive_read_set_read_callback(a, &la_read);
    archive_read_set_skip_callback(a, &la_skip);
    archive_read_set_seek_callback(a, &la_seek);
    archive_read_set_switch_callback(a, &la_switch);
    archive_read_set_close_callback(a, &la_close);
    for (auto& node : read.nodes) archive_read_append_callback_data(a, &node);
    const int opened = archive_read_open1(a);
    read.open = true;
    const auto stopped = [&](std::string entry) -> Result {
        if (read.cancelled || stop_asked(options.cancel)) {
            return failure(Outcome::cancelled, std::string(cancelled_message), std::move(entry), result.entries);
        }
        return fail(result, a, std::move(entry));
    };
    // A zip cut short has no directory for its reader to find, so no reader takes it.
    if (opened != ARCHIVE_OK) {
        if (read.cancelled) return failure(Outcome::cancelled, std::string(cancelled_message), {}, 0);
        return failure(Outcome::damaged, error_text(a), {}, 0);
    }

    std::array<std::byte, data_block> buffer{};
    while (true) {
        if (stop_asked(options.cancel)) return failure(Outcome::cancelled, std::string(cancelled_message), {}, result.entries);
        archive_entry* e = nullptr;
        const int header = archive_read_next_header(a, &e);
        progress.report(read.consumed);
        if (header == ARCHIVE_EOF) break;
        // A warning about a name alone lets the entry go on when its wide name is there; any other
        // warning fails the set, as an error does.
        if (header != ARCHIVE_OK && (header != ARCHIVE_WARN || !name_warning(error_text(a)))) return stopped({});
        ++result.entries;
        auto name = name_of(e);
        if (!name) return failure(Outcome::damaged, "an entry's name couldn't be read", {}, result.entries);
        if (archive_entry_is_encrypted(e) != 0) {
            return failure(Outcome::unsupported, std::string(password_message), std::move(*name), result.entries);
        }
        const Entry entry{.name = std::move(*name),
                          .kind = kind_of(e),
                          .size = archive_entry_size_is_set(e) != 0 && archive_entry_size(e) >= 0
                                      ? std::optional<std::uint64_t>(static_cast<std::uint64_t>(archive_entry_size(e)))
                                      : std::nullopt,
                          .modified = la_modified(e)};
        if (sink.entry) sink.entry(entry);
        // The headers pass leaves the data to archive_read_next_header, which passes over it: 7z's
        // without unpacking it, the seekable zip reader by its directory's offsets.
        if (options.pass == Pass::headers || entry.kind != Kind::file) continue;

        std::uint64_t got_bytes = 0;
        while (true) {
            if (stop_asked(options.cancel)) {
                return failure(Outcome::cancelled, std::string(cancelled_message), entry.name, result.entries);
            }
            const la_ssize_t got = archive_read_data(a, buffer.data(), buffer.size());
            if (got == 0) break;
            // Below zero: an error or a warning, and both fail the set.
            if (got < 0) return stopped(entry.name);
            got_bytes += static_cast<std::uint64_t>(got);
            if (sink.data) sink.data(std::span<const std::byte>(buffer.data(), static_cast<std::size_t>(got)));
            progress.report(read.consumed);
        }
        if (entry.size && got_bytes != *entry.size) {
            return failure(Outcome::damaged,
                           got_bytes < *entry.size ? "its data ended before the size its header gives"
                                                   : "it held more data than its header gives",
                           entry.name, result.entries);
        }
    }
    // Every part must have been read: a whole 7z followed by a file that isn't a part reads clean
    // from the first alone. The data pass reads every byte of a set's data, so each part gives some;
    // the headers pass seeks past the data, so each part must at least be reached.
    if (read.parts.size() > 1) {
        const auto& seen = options.pass == Pass::data ? read.read_from : read.reached;
        for (std::size_t i = 0; i < read.parts.size(); ++i) {
            if (!seen[i]) return failure(Outcome::damaged, "a part was never read: " + leaf(read.parts[i]), {}, result.entries);
        }
    }
    return result;
}

Result read_libarchive(std::span<const fs::path> parts, const Sink& sink, const Options& options, Format format,
                       Progress& progress, std::vector<bool>& opened) {
    LaRead read{.parts = parts,
                .nodes = {},
                .reached = std::vector<bool>(parts.size(), false),
                .read_from = std::vector<bool>(parts.size(), false),
                .open = false,
                .buffer = std::vector<std::byte>(part_block),
                .consumed = 0,
                .cancel = options.cancel,
                .cancelled = false};
    read.nodes.reserve(parts.size());
    for (std::size_t i = 0; i < parts.size(); ++i) read.nodes.push_back(LaPart{.read = &read, .index = i, .file = {}});
    Result result = la_entries(read, sink, options, format, progress); // the archive is freed when it returns
    opened = read.reached;
    return result;
}

// --- rar: UnRAR ---

// What a RAR read stopped with.
struct Stop {
    Outcome outcome = Outcome::damaged;
    std::string message;
};

#ifdef _WIN32

// RAR reads take turns: UnRAR keeps its error state in one global (ErrHandler), which opening an
// archive clears.
std::mutex rar_turn;

// grab's side of a RAR read: the user data of UnRAR's callback.
struct RarRead {
    std::span<const fs::path> parts;
    std::vector<std::wstring> names; // the parts, as same_path compares them
    std::vector<bool> opened;        // whether UnRAR opened each part
    const Sink* sink = nullptr;
    const Options* options = nullptr;
    std::uint64_t data = 0;            // the current entry's bytes handed on
    std::optional<std::uint64_t> left; // how many more it may hand on; nullopt when its header gives no size
    std::optional<Stop> stop;          // why the callback stopped UnRAR
    std::exception_ptr thrown;         // what grab's side threw in the callback, for read_set to throw
    // The progress: UnRAR says which part it opens, and how much it unpacked, not where it reads.
    Progress* progress = nullptr;
    std::span<const std::uint64_t> sizes; // each part's
    std::size_t current = 0;              // the part UnRAR reads now
    std::uint64_t behind = 0;             // the sizes of the parts it left
    std::uint64_t within = 0;             // how far into the current part it is, as near as grab can tell
    std::uint64_t mark = 0;               // `within` where the current entry's piece starts
    double ratio = 1;                     // its packed size over its size, for its bytes unpacked
    std::uint64_t since = 0;              // its bytes unpacked since its header or the last part change
    bool moved = false;                   // it went on into another part
};

void report(RarRead& read) {
    read.progress->report(read.behind + std::min(read.within, read.sizes[read.current]));
}

// `path` as a full path without a \\?\ start (\\?\UNC\ is \\), for same_path. UnRAR names the next
// part from the first one's path, and may add \\?\ to a long one.
std::wstring comparable(const fs::path& path) {
    std::error_code ec;
    const fs::path full = fs::absolute(path, ec);
    const std::wstring_view p = ec ? path.native() : full.native();
    if (p.starts_with(LR"(\\?\UNC\)")) return L"\\" + std::wstring(p.substr(7));
    if (p.starts_with(LR"(\\?\)")) return std::wstring(p.substr(4));
    return std::wstring(p);
}

// As Windows compares file names: ordinally, ignoring case by its own table.
bool same_path(std::wstring_view a, std::wstring_view b) {
    return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) ==
           CSTR_EQUAL;
}

// One of UnRAR's callback messages (dll.hpp's UCM_*) and its two values.
struct RarMessage {
    UINT id = 0;
    LPARAM p1 = 0;
    LPARAM p2 = 0;
};

// What grab answers a message: -1 stops UnRAR, anything else lets it go on.
int rar_answer(RarRead& read, const RarMessage& message) {
    const bool reading = message.id == UCM_PROCESSDATA || message.id == UCM_CHANGEVOLUMEW || message.id == UCM_CHANGEVOLUME;
    if (reading && stop_asked(read.options->cancel)) {
        read.stop = Stop{.outcome = Outcome::cancelled, .message = std::string(cancelled_message)};
        return -1;
    }
    switch (message.id) {
    case UCM_CHANGEVOLUMEW: {
        const fs::path volume(reinterpret_cast<const wchar_t*>(message.p1));
        if (message.p2 != RAR_VOL_NOTIFY) {
            // RAR_VOL_ASK: the next part isn't there. Never another name: the set is what grab gave.
            read.stop = Stop{.outcome = Outcome::damaged, .message = "a part is missing: " + leaf(volume)};
            return -1;
        }
        // RAR_VOL_NOTIFY: UnRAR opened the next part, which must be one of the set's.
        const std::wstring opened = comparable(volume);
        for (std::size_t i = 0; i < read.names.size(); ++i) {
            if (!same_path(read.names[i], opened)) continue;
            read.opened[i] = true;
            read.behind += read.sizes[read.current];
            read.current = i;
            read.within = 0;
            read.mark = 0;
            read.since = 0;
            read.moved = true;
            report(read);
            return 1;
        }
        read.stop = Stop{.outcome = Outcome::damaged,
                         .message = "it goes on into a file that isn't one of its parts: " + leaf(volume)};
        return -1;
    }
    case UCM_CHANGEVOLUME: // the same in the ANSI code page, after the wide one: nothing more to note
        return message.p2 == RAR_VOL_NOTIFY ? 1 : -1;
    case UCM_PROCESSDATA: {
        // A block of the current file, unpacked; UnRAR checks its checksum when the file ends. In
        // test mode UnRAR goes on to the file's service records and hands their data here too (an
        // NTFS stream that WinRAR's "Save file streams" kept), so only the size the file's header
        // gives is the file's: UnRAR never unpacks a file past it (UnstoreFile, UnpWriteData).
        const auto unpacked = static_cast<std::size_t>(message.p2);
        std::size_t size = unpacked;
        if (read.left) {
            size = static_cast<std::size_t>(std::min<std::uint64_t>(size, *read.left));
            *read.left -= size;
        }
        if (size != 0 && read.sink->data) {
            read.sink->data(std::span<const std::byte>(reinterpret_cast<const std::byte*>(message.p1), size));
        }
        read.data += size;
        read.since += unpacked;
        read.within = read.mark + static_cast<std::uint64_t>(static_cast<double>(read.since) * read.ratio);
        report(read);
        return 1;
    }
    case UCM_NEEDPASSWORDW:
    case UCM_NEEDPASSWORD:
        // No passwords in v1 (AFTER-DOWNLOAD.md 3.7).
        read.stop = Stop{.outcome = Outcome::unsupported, .message = std::string(password_message)};
        return -1;
    default: // UCM_LARGEDICT (a dictionary past UnRAR's default limit) and anything newer: no
        return 0;
    }
}

// UnRAR's callback (dll.hpp's UNRARCALLBACK); `user` is the RarRead.
int CALLBACK rar_callback(UINT id, LPARAM user, LPARAM p1, LPARAM p2) {
    try {
        return rar_answer(*reinterpret_cast<RarRead*>(user), RarMessage{.id = id, .p1 = p1, .p2 = p2});
    } catch (...) {
        // UnRAR's C interface mustn't see an exception: keep it, stop UnRAR, and throw it after.
        reinterpret_cast<RarRead*>(user)->thrown = std::current_exception();
        return -1;
    }
}

// What an UnRAR result code (dll.hpp's ERAR_*) means for the set.
Stop rar_error(int code) {
    switch (code) {
    // UnRAR gives this for a header's checksum as well as a file's.
    case ERAR_BAD_DATA: return {.outcome = Outcome::damaged, .message = "a checksum doesn't match"};
    case ERAR_BAD_ARCHIVE:
        return {.outcome = Outcome::damaged, .message = "it isn't a whole RAR archive: a header is damaged"};
    case ERAR_EOPEN: return {.outcome = Outcome::damaged, .message = "a part couldn't be opened"};
    case ERAR_EREAD: return {.outcome = Outcome::damaged, .message = "a part couldn't be read"};
    case ERAR_EREFERENCE: return {.outcome = Outcome::damaged, .message = "a file it copies from isn't in it"};
    case ERAR_END_ARCHIVE: return {.outcome = Outcome::damaged, .message = "it ended before a file's data"};
    case ERAR_UNKNOWN:
        // UnRAR's warning state, which a part cut short or an odd header sets.
        return {.outcome = Outcome::damaged, .message = "UnRAR warned about it: it ends early or a header is damaged"};
    case ERAR_UNKNOWN_FORMAT:
        return {.outcome = Outcome::unsupported, .message = "it's packed with a method this UnRAR doesn't know"};
    case ERAR_MISSING_PASSWORD:
    case ERAR_BAD_PASSWORD: return {.outcome = Outcome::unsupported, .message = std::string(password_message)};
    case ERAR_NO_MEMORY:
        return {.outcome = Outcome::unsupported, .message = "it needs more memory than UnRAR could get"};
    case ERAR_LARGE_DICT:
        return {.outcome = Outcome::unsupported, .message = "its dictionary is larger than UnRAR allows by default"};
    default:
        // A buffer too small (ERAR_SMALL_BUF), a write or close (UnRAR writes nothing here), and any
        // code newer than this list.
        return {.outcome = Outcome::damaged, .message = std::format("UnRAR stopped with error {}", code)};
    }
}

// The set's result when UnRAR returned `code` (or when the callback stopped it, which says more).
Result rar_failed(const RarRead& read, int code, std::string entry, std::size_t entries) {
    Stop stop = read.stop ? *read.stop : rar_error(code);
    return failure(stop.outcome, std::move(stop.message), std::move(entry), entries);
}

Kind rar_kind(const RARHeaderDataEx& header) {
    // RedirType first: a symbolic or hard link, a junction, or a copy of another entry. A link to a
    // folder, and a junction, carry the folder flag too.
    if (header.RedirType != 0) return Kind::link;
    if ((header.Flags & RHDF_DIRECTORY) != 0U) return Kind::folder;
    // A Unix file mode's type (UnRAR gives HostOS 3, its HOST_UNIX, for every host but Windows): a
    // pipe, a character or block device, a socket.
    constexpr unsigned host_unix = 3;
    if (header.HostOS == host_unix) {
        const unsigned type = header.FileAttr & 0xF000U;
        if (type == 0x1000U || type == 0x2000U || type == 0x6000U || type == 0xC000U) return Kind::other;
    }
    return Kind::file;
}

std::optional<std::uint64_t> rar_size(const RARHeaderDataEx& header) {
    const std::uint64_t size = (std::uint64_t{header.UnpSizeHigh} << 32U) | header.UnpSize;
    constexpr std::uint64_t not_given = 0x7fffffff7fffffffULL; // UnRAR's INT64NDF (rartypes.hpp)
    return size == not_given ? std::nullopt : std::optional<std::uint64_t>(size);
}

// The header's modified time (a FILETIME: 100 ns steps since 1601, UTC) in nanoseconds since 1970;
// nullopt when it gives none (0).
std::optional<std::int64_t> rar_modified(const RARHeaderDataEx& header) {
    const std::uint64_t filetime = (std::uint64_t{header.MtimeHigh} << 32U) | header.MtimeLow;
    if (filetime == 0) return std::nullopt;
    constexpr std::int64_t from_1601 = 116'444'736'000'000'000; // 1601 to 1970, in 100 ns steps
    constexpr std::int64_t most = std::numeric_limits<std::int64_t>::max() / 100;
    const auto steps = static_cast<std::int64_t>(std::min<std::uint64_t>(filetime, std::numeric_limits<std::int64_t>::max())) - from_1601;
    if (steps > most || steps < -most) return std::nullopt;
    return steps * 100;
}

// Before a header's file (or the piece of one in this part) is read: where it starts, and how its
// unpacked bytes stand to packed ones. Stored data is as long packed as unpacked, and a split
// file's header gives only its first piece's packed size.
void piece_starts(RarRead& read, const RARHeaderDataEx& header) {
    const std::uint64_t packed = (std::uint64_t{header.PackSizeHigh} << 32U) | header.PackSize;
    const std::uint64_t size = (std::uint64_t{header.UnpSizeHigh} << 32U) | header.UnpSize;
    constexpr unsigned stored = 0x30; // dll.cpp gives the method plus 0x30
    const bool one_to_one = header.Method == stored || (header.Flags & RHDF_SPLITAFTER) != 0U || size == 0;
    read.mark = read.within;
    read.since = 0;
    read.moved = false;
    read.ratio = one_to_one ? 1.0 : std::min(1.0, static_cast<double>(packed) / static_cast<double>(size));
}

// After it: unless it went on into another part, its packed size is exactly how far it reached.
void piece_ends(RarRead& read, const RARHeaderDataEx& header) {
    if (!read.moved) read.within = read.mark + ((std::uint64_t{header.PackSizeHigh} << 32U) | header.PackSize);
    report(read);
}

// Closes an archive RAROpenArchiveEx opened.
struct RarClose {
    void operator()(HANDLE archive) const { RARCloseArchive(archive); }
};

// The longest name UnRAR gives (its MAXPATHSIZE), with its end.
constexpr std::size_t rar_name_room = 0x10000;

Result read_rar_entries(RarRead& read) {
    Result result{.outcome = Outcome::clean, .message = {}, .entry = {}, .entries = 0, .opened = {}, .no_end = {}};
    const bool headers = read.options->pass == Pass::headers;
    // The data pass, RAR_OM_EXTRACT and RAR_TEST: UnRAR unpacks every file to memory, hands it to
    // the callback and checks its checksum, and writes nothing (RAR_EXTRACT and a destination are
    // never used). The headers pass, RAR_OM_LIST_INCSPLIT and RAR_SKIP: UnRAR reads the headers and
    // seeks past the data, a solid archive's too, going on into each part as its files do; with
    // INCSPLIT it gives each part's piece of a split file as a header of its own, so a set given
    // without its first part shows as it does in the data pass.
    std::wstring first = read.parts.front().native();
    RAROpenArchiveDataEx open{.ArcName = nullptr,
                              .ArcNameW = first.data(),
                              .OpenMode = static_cast<unsigned>(headers ? RAR_OM_LIST_INCSPLIT : RAR_OM_EXTRACT),
                              .OpenResult = 0,
                              .CmtBuf = nullptr,
                              .CmtBufSize = 0,
                              .CmtSize = 0,
                              .CmtState = 0,
                              .Flags = 0,
                              .Callback = &rar_callback,
                              .UserData = reinterpret_cast<LPARAM>(&read),
                              .OpFlags = 0,
                              .CmtBufW = nullptr,
                              .MarkOfTheWeb = nullptr,
                              .Reserved = {}};
    const std::unique_ptr<void, RarClose> archive(RAROpenArchiveEx(&open));
    if (!archive) return rar_failed(read, static_cast<int>(open.OpenResult), {}, 0);
    read.opened.front() = true;

    const auto header = std::make_unique<RARHeaderDataEx>();
    std::vector<wchar_t> name(rar_name_room);
    while (true) {
        if (stop_asked(read.options->cancel)) return failure(Outcome::cancelled, std::string(cancelled_message), {}, result.entries);
        *header = RARHeaderDataEx{};
        header->FileNameEx = name.data();
        header->FileNameExSize = static_cast<unsigned int>(name.size());
        const int got = RARReadHeaderEx(archive.get(), header.get());
        if (read.thrown) return result;
        if (got == ERAR_END_ARCHIVE && !read.stop) break;
        if (got != ERAR_SUCCESS || read.stop) return rar_failed(read, got, {}, result.entries);
        // A set whose first file goes on from an earlier part was given without its first part:
        // UnRAR would call that a checksum error. (A set whose second part starts with a whole file
        // reads clean from there: unpack_set never gives a set without its first part.)
        const bool continued = (header->Flags & RHDF_SPLITBEFORE) != 0U;
        if (result.entries == 0 && continued) return failure(Outcome::damaged, "the set's first part is missing", {}, 0);
        piece_starts(read, *header);
        if (headers && continued) {
            // The rest of the file before it, in the part UnRAR just went on to.
            const int skipped = RARProcessFileW(archive.get(), RAR_SKIP, nullptr, nullptr);
            if (read.thrown) return result;
            if (skipped != ERAR_SUCCESS || read.stop) return rar_failed(read, skipped, {}, result.entries);
            piece_ends(read, *header);
            continue;
        }
        ++result.entries;
        std::string utf8 = util::to_utf8(std::wstring_view(name.data()));
        std::ranges::replace(utf8, '\\', '/');
        const Entry entry{.name = std::move(utf8), .kind = rar_kind(*header), .size = rar_size(*header), .modified = rar_modified(*header)};
        if ((header->Flags & RHDF_ENCRYPTED) != 0U) {
            return failure(Outcome::unsupported, std::string(password_message), entry.name, result.entries);
        }
        if (read.sink->entry) read.sink->entry(entry);

        read.data = 0;
        read.left = entry.kind == Kind::file ? entry.size : std::optional<std::uint64_t>(0);
        const int done = RARProcessFileW(archive.get(), headers ? RAR_SKIP : RAR_TEST, nullptr, nullptr);
        if (read.thrown) return result;
        if (done != ERAR_SUCCESS || read.stop) return rar_failed(read, done, entry.name, result.entries);
        // UnRAR says nothing of a file it didn't unpack at all (one whose first piece isn't where
        // the set starts) or of stored data shorter than its header's size whose checksum matches.
        if (!headers && entry.kind == Kind::file && entry.size && read.data < *entry.size) {
            return failure(Outcome::damaged, "its data ended before the size its header gives", entry.name, result.entries);
        }
        piece_ends(read, *header);
    }
    // UnRAR opens an archive whose main header is broken or missing and then lists nothing in it,
    // and WinRAR makes no empty archive. One that holds no file at all (only a recovery record, say)
    // has nothing to unpack either.
    if (result.entries == 0) return failure(Outcome::damaged, "nothing inside: UnRAR found no file in it", {}, 0);
    // A part UnRAR never opened isn't part of this set: two archives named like one set, or a set
    // whose end came early.
    for (std::size_t i = 0; i < read.parts.size(); ++i) {
        if (!read.opened[i]) {
            return failure(Outcome::damaged, "a part was never read: " + leaf(read.parts[i]), {}, result.entries);
        }
    }
    return result;
}

Result read_rar(std::span<const fs::path> parts, const Sink& sink, const Options& options, Progress& progress,
                std::span<const std::uint64_t> sizes, std::vector<bool>& opened) {
    const std::scoped_lock turn(rar_turn);
    RarRead read{.parts = parts,
                 .names = {},
                 .opened = std::vector<bool>(parts.size(), false),
                 .sink = &sink,
                 .options = &options,
                 .data = 0,
                 .left = std::nullopt,
                 .stop = std::nullopt,
                 .thrown = nullptr,
                 .progress = &progress,
                 .sizes = sizes,
                 .current = 0,
                 .behind = 0,
                 .within = 0,
                 .mark = 0,
                 .ratio = 1,
                 .since = 0,
                 .moved = false};
    read.names.reserve(parts.size());
    for (const auto& part : parts) read.names.push_back(comparable(part));
    Result result = read_rar_entries(read); // the archive is closed when it returns
    opened = read.opened;
    if (read.thrown) std::rethrow_exception(read.thrown);
    return result;
}

#else

Result read_rar(std::span<const fs::path> /*parts*/, const Sink& /*sink*/, const Options& /*options*/,
                Progress& /*progress*/, std::span<const std::uint64_t> /*sizes*/, std::vector<bool>& /*opened*/) {
    return failure(Outcome::unsupported, "this grab has no RAR reader: UnRAR is built in on Windows only", {}, 0);
}

#endif

// --- the end-block rule (unpack.hpp) ---

// How a RAR part's chain of blocks ends.
enum class PartEnd {
    more,       // its end of archive block says another part follows
    last,       // its end of archive block says none does
    cut,        // no end of archive block: it ends where a block would start, or inside one
    broken,     // a block's header is too small for its fields
    unreadable, // a read failed
    unknown,    // its headers are encrypted, or it doesn't start as its set's first part does: the rule can't tell
};

// How a RAR4 part ends, walked as UnRAR's Archive::ReadHeader15 walks it (and RARLAB's technote for
// RAR 2.9 to 4.x describes it): every block starts with HEAD_CRC (2 bytes), HEAD_TYPE (1),
// HEAD_FLAGS (2) and HEAD_SIZE (2); a file or service block's packed data follows its header
// (PACK_SIZE at 7, and HIGH_PACK_SIZE at 32 with LHD_LARGE), as does the data of an old service or
// recovery block and of any block with LONG_BLOCK (ADD_SIZE at 7). The end of archive block (0x7B)
// says another part follows with EARC_NEXT_VOLUME (0x0001). Sizes are only ever compared with what
// is left of the file, never used to allocate.
PartEnd rar4_end(PartFile& file) {
    std::array<std::byte, 8> bytes{};
    const auto at = [&](std::uint64_t pos, std::size_t n) {
        if (!file.seek(pos)) return false;
        const auto got = file.read(std::span(bytes.data(), n));
        return got && *got == n;
    };
    const auto u8 = [&](std::size_t i) { return std::to_integer<std::uint32_t>(bytes[i]); };
    const auto u16 = [&](std::size_t i) { return u8(i) | (u8(i + 1) << 8U); };
    const auto u32 = [&](std::size_t i) { return u16(i) | (u16(i + 2) << 16U); };

    const std::uint64_t size = file.size();
    if (size < rar4_marker.size()) return PartEnd::unknown;
    if (!at(0, rar4_marker.size())) return PartEnd::unreadable;
    if (std::string_view(reinterpret_cast<const char*>(bytes.data()), rar4_marker.size()) != rar4_marker) return PartEnd::unknown;
    std::uint64_t pos = rar4_marker.size();
    while (true) {
        if (size - pos < 7) return PartEnd::cut; // where a block would start, or inside a block's start
        if (!at(pos, 7)) return PartEnd::unreadable;
        const std::uint32_t type = u8(2);
        const std::uint32_t flags = u16(3);
        const std::uint32_t head = u16(5);
        if (head < 7) return PartEnd::broken;
        if (head > size - pos) return PartEnd::cut;
        if (type == 0x7B) return (flags & 0x0001U) != 0U ? PartEnd::more : PartEnd::last; // ENDARC_HEAD
        if (type == 0x73 && (flags & 0x0080U) != 0U) return PartEnd::unknown;            // MHD_PASSWORD
        // FILE_HEAD and NEWSUB_HEAD carry their packed data's size; the old SUB_HEAD and PROTECT_HEAD
        // their data's; any other block with LONG_BLOCK its ADD_SIZE.
        const bool packed = type == 0x74 || type == 0x7A;
        std::uint64_t data = 0;
        if (packed || type == 0x77 || type == 0x78 || (flags & 0x8000U) != 0U) {
            if (head < 11) return PartEnd::broken;
            if (!at(pos + 7, 4)) return PartEnd::unreadable;
            data = u32(0);
            if (packed && (flags & 0x0100U) != 0U) { // LHD_LARGE
                if (head < 36) return PartEnd::broken;
                if (!at(pos + 32, 4)) return PartEnd::unreadable;
                data |= std::uint64_t{u32(0)} << 32U;
            }
        }
        if (data > size - pos - head) return PartEnd::cut;
        pos += head + data;
    }
}

// A RAR5 vint (RARLAB's RAR 5.0 technote): 7 bits a byte, the lowest first, the high bit set on
// every byte but the last. Read from bytes[i] on, never at or past bytes[end] nor past `most`
// bytes: nullopt then, and `i` is left past what was read.
std::optional<std::uint64_t> vint(std::span<const std::byte> bytes, std::size_t& i, std::size_t end, std::size_t most) {
    std::uint64_t value = 0;
    for (std::size_t n = 0; n < most && i < end; ++n) {
        const auto b = std::to_integer<std::uint64_t>(bytes[i++]);
        if (n < 10) value |= (b & 0x7FU) << (7U * n);
        if ((b & 0x80U) == 0) return value;
    }
    return std::nullopt;
}

// How a RAR5 part ends, walked as UnRAR's Archive::ReadHeader50 walks it: after the 8-byte
// signature every block is HEAD_CRC32 (4 bytes), HEAD_SIZE (a vint of at most 3 bytes) and that
// many bytes of header: HEAD_TYPE, HEAD_FLAGS, then EXTRA_SIZE with HFL_EXTRA (0x0001) and
// DATA_SIZE with HFL_DATA (0x0002), all vints; the block's data follows its header. The end of
// archive block (type 5) goes on with its own flags, EHFL_NEXTVOLUME (0x0001) when another part
// follows. Encrypted headers (type 4, -hp) can't be walked.
PartEnd rar5_end(PartFile& file) {
    constexpr std::size_t start = 4 + 3;              // HEAD_CRC32 and the longest HEAD_SIZE
    constexpr std::size_t fields = std::size_t{5} * 10; // five vints of at most 10 bytes: all the walk reads of a header
    std::array<std::byte, start + fields> bytes{};
    const std::uint64_t size = file.size();
    if (size < rar5_marker.size()) return PartEnd::unknown;
    if (!file.seek(0)) return PartEnd::unreadable;
    const auto marker = file.read(std::span(bytes.data(), rar5_marker.size()));
    if (!marker || *marker != rar5_marker.size()) return PartEnd::unreadable;
    if (std::string_view(reinterpret_cast<const char*>(bytes.data()), rar5_marker.size()) != rar5_marker) return PartEnd::unknown;
    std::uint64_t pos = rar5_marker.size();
    while (true) {
        const std::uint64_t left = size - pos;
        if (left < 4 + 1 + 2) return PartEnd::cut; // where a block would start, or inside a block's start
        const auto want = static_cast<std::size_t>(std::min<std::uint64_t>(left, bytes.size()));
        if (!file.seek(pos)) return PartEnd::unreadable;
        const auto got = file.read(std::span(bytes.data(), want));
        if (!got || *got != want) return PartEnd::unreadable;
        std::size_t i = 4;
        const auto head_size = vint(bytes, i, want, 3);
        if (!head_size) return want == i ? PartEnd::cut : PartEnd::broken;
        const std::size_t header = i; // where the header's fields start
        if (*head_size > left - header) return PartEnd::cut;
        // The fields are read within the header and within what was read: a header longer than
        // that holds more than the walk needs.
        const std::size_t end = header + static_cast<std::size_t>(std::min<std::uint64_t>(*head_size, want - header));
        const auto type = vint(bytes, i, end, 10);
        const auto flags = vint(bytes, i, end, 10);
        if (!type || !flags) return PartEnd::broken;
        if (*type == 4) return PartEnd::unknown; // HEAD_CRYPT
        if ((*flags & 0x0001U) != 0U && !vint(bytes, i, end, 10)) return PartEnd::broken;
        std::uint64_t data = 0;
        if ((*flags & 0x0002U) != 0U) {
            const auto data_size = vint(bytes, i, end, 10);
            if (!data_size) return PartEnd::broken;
            data = *data_size;
        }
        if (*type == 5) { // HEAD_ENDARC
            const auto end_flags = vint(bytes, i, end, 10);
            if (!end_flags) return PartEnd::broken;
            return (*end_flags & 0x0001U) != 0U ? PartEnd::more : PartEnd::last;
        }
        const std::uint64_t block = header + *head_size;
        if (data > left - block) return PartEnd::cut;
        pos += block + data;
    }
}

// What the rule found in a RAR set read clean: why it fails, or the first part with no end marker.
struct EndRule {
    std::optional<Stop> stop;
    std::string no_end;
};

// The rule for a RAR set read clean (unpack.hpp). `walk` is rar4_end or rar5_end, by the first
// part's signature. Every part is walked, so a part further on that fails the rule fails the set
// even after one with no end marker.
EndRule end_rule(std::span<const fs::path> parts, const std::atomic<bool>* cancel, PartEnd (*walk)(PartFile&)) {
    EndRule rule{.stop = std::nullopt, .no_end = {}};
    const auto fails = [](std::string message) {
        return EndRule{.stop = Stop{.outcome = Outcome::damaged, .message = std::move(message)}, .no_end = {}};
    };
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (stop_asked(cancel)) {
            return EndRule{.stop = Stop{.outcome = Outcome::cancelled, .message = std::string(cancelled_message)}, .no_end = {}};
        }
        const std::string name = leaf(parts[i]);
        const bool last = i + 1 == parts.size();
        auto file = PartFile::open(parts[i]);
        if (!file) return fails(std::format("a part couldn't be opened: {}: {}", name, file.error().message));
        switch (walk(*file)) {
        case PartEnd::more:
            if (last) return fails(std::format("a part is missing after {}: it says another part follows", name));
            break;
        case PartEnd::last:
            if (!last) return fails(std::format("{} is its archive's last part, yet more parts follow it", name));
            break;
        case PartEnd::cut:
            if (rule.no_end.empty()) rule.no_end = name;
            break;
        case PartEnd::broken: return fails(std::format("{} has a damaged header", name));
        case PartEnd::unreadable: return fails("a part couldn't be read: " + name);
        case PartEnd::unknown: return rule;
        }
    }
    return rule;
}

} // namespace

std::string_view outcome_name(Outcome outcome) {
    switch (outcome) {
    case Outcome::clean: return "clean";
    case Outcome::damaged: return "damaged";
    case Outcome::unsupported: return "unsupported";
    case Outcome::cancelled: return "cancelled";
    }
    return "damaged"; // not reached: every Outcome is above
}

std::string_view kind_name(Kind kind) {
    switch (kind) {
    case Kind::file: return "file";
    case Kind::folder: return "folder";
    case Kind::link: return "link";
    case Kind::other: return "other";
    }
    return "other"; // not reached: every Kind is above
}

Result read_set(std::span<const std::filesystem::path> parts, const Sink& sink, const Options& options) {
    if (parts.empty()) return failure(Outcome::damaged, "no parts to read", {}, 0);
    std::error_code ec;
    if (!fs::is_regular_file(parts.front(), ec)) {
        return failure(Outcome::damaged, "a part is missing: " + leaf(parts.front()), {}, 0);
    }
    const auto head = head_of(parts.front());
    if (!head) return failure(Outcome::damaged, "a part couldn't be read: " + leaf(parts.front()), {}, 0);
    std::vector<std::uint64_t> sizes;
    std::uint64_t total = 0;
    for (const auto& part : parts) {
        const auto size = fs::file_size(part, ec);
        sizes.push_back(ec ? 0 : size);
        total += sizes.back();
    }
    Progress progress{.sink = &sink, .total = total, .reported = 0};
    std::vector<bool> opened(parts.size(), false);
    Result result;
    const Format format = format_of(*head);
    switch (format) {
    case Format::rar: result = read_rar(parts, sink, options, progress, sizes, opened); break;
    case Format::zip:
    case Format::seven_zip: result = read_libarchive(parts, sink, options, format, progress, opened); break;
    case Format::unknown: result = failure(Outcome::unsupported, "it isn't a rar, zip or 7z archive", {}, 0); break;
    }
    if (result.outcome == Outcome::clean && format == Format::rar && !options.sfv_passed) {
        auto rule = end_rule(parts, options.cancel, head->starts_with(rar4_marker) ? &rar4_end : &rar5_end);
        if (rule.stop) result = failure(rule.stop->outcome, std::move(rule.stop->message), {}, result.entries);
        else result.no_end = std::move(rule.no_end);
    }
    // A read that stopped once a cancel was asked is cancelled, whatever the reader said of it.
    if (result.outcome != Outcome::clean && stop_asked(options.cancel)) {
        result.outcome = Outcome::cancelled;
        result.message = std::string(cancelled_message);
    }
    if (result.outcome == Outcome::clean) progress.report(total);
    result.opened = std::move(opened);
    return result;
}

Result read_set(std::span<const std::filesystem::path> parts, const Sink& sink) {
    return read_set(parts, sink, Options{.pass = Pass::data, .sfv_passed = false, .cancel = nullptr});
}

} // namespace grab::unpack
