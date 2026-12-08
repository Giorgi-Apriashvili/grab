#include "unpack.hpp"

#include "util.hpp"

#include <archive.h>
#include <archive_entry.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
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
#include <format>
#include <mutex>
#endif

namespace grab::unpack {

namespace {

namespace fs = std::filesystem;
using namespace std::string_view_literals;

// How much libarchive reads from a part at a time, and how much data one read hands on.
constexpr std::size_t part_block = std::size_t{1} << 20;
constexpr std::size_t data_block = std::size_t{1} << 16;

constexpr std::string_view password_message = "it's protected by a password";

Result failure(Outcome outcome, std::string message, std::string entry, std::size_t entries) {
    return Result{.outcome = outcome, .message = std::move(message), .entry = std::move(entry), .entries = entries};
}

std::string leaf(const fs::path& path) {
    return util::path_to_utf8(path.filename());
}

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
    if (head.starts_with("Rar!\x1a\x07\x00"sv) || head.starts_with("Rar!\x1a\x07\x01\x00"sv)) return Format::rar;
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

// --- zip and 7z: libarchive ---

std::string error_text(archive* a) {
    const char* text = archive_error_string(a);
    return text != nullptr ? text : "libarchive gave no reason";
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
    result.outcome = encrypted || unknown_method(text) ? Outcome::unsupported : Outcome::damaged;
    result.message = encrypted ? std::string(password_message) : std::move(text);
    result.entry = std::move(entry);
    return result;
}

std::optional<std::string> name_of(archive_entry* e) {
    if (const wchar_t* wide = archive_entry_pathname_w(e)) return util::to_utf8(wide);
    if (const char* utf8 = archive_entry_pathname_utf8(e)) return std::string(utf8);
    return std::nullopt;
}

Kind kind_of(archive_entry* e) {
    switch (archive_entry_filetype(e)) {
    case AE_IFREG: return Kind::file;
    case AE_IFDIR: return Kind::folder;
    default: return Kind::other;
    }
}

Result read_libarchive(std::span<const fs::path> parts, const Sink& sink, Format format) {
    Result result{.outcome = Outcome::clean, .message = {}, .entry = {}, .entries = 0};
    const std::unique_ptr<archive, decltype(&archive_read_free)> owner(archive_read_new(), &archive_read_free);
    archive* a = owner.get();
    if (a == nullptr) return failure(Outcome::damaged, "out of memory", {}, 0);
    // The one reader the set's signature names, never _all (AFTER-DOWNLOAD.md 3.4). The zip reader
    // is the one that goes by the central directory, so every entry's size is known before its data
    // is read.
    if (format == Format::zip) archive_read_support_format_zip_seekable(a);
    else archive_read_support_format_7zip(a);

    // libarchive's own file reader opens the parts in this order, moves on from one to the next,
    // and seeks in them (7z's headers are at its end, and the zip reader starts from its directory).
    // Until grab's own callbacks (chunk 1b) nothing notes which parts it opened.
    std::vector<const fs::path::value_type*> names;
    names.reserve(parts.size() + 1);
    for (const auto& part : parts) names.push_back(part.c_str());
    names.push_back(nullptr);
#ifdef _WIN32
    const int opened = archive_read_open_filenames_w(a, names.data(), part_block);
#else
    const int opened = archive_read_open_filenames(a, names.data(), part_block);
#endif
    // A zip cut short has no directory for its reader to find, so no reader takes it.
    if (opened != ARCHIVE_OK) return failure(Outcome::damaged, error_text(a), {}, 0);

    std::array<std::byte, data_block> buffer{};
    while (true) {
        archive_entry* e = nullptr;
        const int header = archive_read_next_header(a, &e);
        if (header == ARCHIVE_EOF) break;
        // A warning about a name alone lets the entry go on when its wide name is there; any other
        // warning fails the set, as an error does.
        if (header != ARCHIVE_OK && (header != ARCHIVE_WARN || !name_warning(error_text(a)))) return fail(result, a, {});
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
                                      : std::nullopt};
        if (sink.entry) sink.entry(entry);
        if (entry.kind != Kind::file) continue;

        std::uint64_t read = 0;
        while (true) {
            const la_ssize_t got = archive_read_data(a, buffer.data(), buffer.size());
            if (got == 0) break;
            // Below zero: an error or a warning, and both fail the set.
            if (got < 0) return fail(result, a, entry.name);
            read += static_cast<std::uint64_t>(got);
            if (sink.data) sink.data(std::span<const std::byte>(buffer.data(), static_cast<std::size_t>(got)));
        }
        if (entry.size && read != *entry.size) {
            return failure(Outcome::damaged,
                           read < *entry.size ? "its data ended before the size its header gives"
                                              : "it held more data than its header gives",
                           entry.name, result.entries);
        }
    }
    return result;
}

// --- rar: UnRAR ---

#ifdef _WIN32

// RAR reads take turns: UnRAR keeps its error state in one global (ErrHandler), which opening an
// archive clears.
std::mutex rar_turn;

// What a RAR read stopped with.
struct Stop {
    Outcome outcome = Outcome::damaged;
    std::string message;
};

// grab's side of a RAR read: the user data of UnRAR's callback.
struct RarRead {
    std::span<const fs::path> parts;
    std::vector<std::wstring> names; // the parts, as same_path compares them
    std::vector<bool> opened;        // whether UnRAR opened each part
    const Sink* sink = nullptr;
    std::uint64_t data = 0;            // the current entry's bytes handed on
    std::optional<std::uint64_t> left; // how many more it may hand on; nullopt when its header gives no size
    std::optional<Stop> stop;          // why the callback stopped UnRAR
    std::exception_ptr thrown;       // what grab's side threw in the callback, for read_set to throw
};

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
        auto size = static_cast<std::size_t>(message.p2);
        if (read.left) {
            size = static_cast<std::size_t>(std::min<std::uint64_t>(size, *read.left));
            *read.left -= size;
        }
        if (size != 0 && read.sink->data) {
            read.sink->data(std::span<const std::byte>(reinterpret_cast<const std::byte*>(message.p1), size));
        }
        read.data += size;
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
    case ERAR_BAD_DATA:
        return {.outcome = Outcome::damaged, .message = "a checksum doesn't match: its data is damaged"};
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
    if ((header.Flags & RHDF_DIRECTORY) != 0U) return Kind::folder;
    // RedirType: a symbolic or hard link, a junction, or a copy of another entry.
    return header.RedirType != 0 ? Kind::other : Kind::file;
}

std::optional<std::uint64_t> rar_size(const RARHeaderDataEx& header) {
    const std::uint64_t size = (std::uint64_t{header.UnpSizeHigh} << 32U) | header.UnpSize;
    constexpr std::uint64_t not_given = 0x7fffffff7fffffffULL; // UnRAR's INT64NDF (rartypes.hpp)
    return size == not_given ? std::nullopt : std::optional<std::uint64_t>(size);
}

// Closes an archive RAROpenArchiveEx opened.
struct RarClose {
    void operator()(HANDLE archive) const { RARCloseArchive(archive); }
};

// The longest name UnRAR gives (its MAXPATHSIZE), with its end.
constexpr std::size_t rar_name_room = 0x10000;

Result read_rar_entries(RarRead& read) {
    Result result{.outcome = Outcome::clean, .message = {}, .entry = {}, .entries = 0};
    // RAR_OM_EXTRACT and RAR_TEST: UnRAR unpacks every file to memory, hands it to the callback and
    // checks its checksum, and writes nothing (RAR_EXTRACT and a destination are never used).
    std::wstring first = read.parts.front().native();
    RAROpenArchiveDataEx open{.ArcName = nullptr,
                              .ArcNameW = first.data(),
                              .OpenMode = RAR_OM_EXTRACT,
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
        *header = RARHeaderDataEx{};
        header->FileNameEx = name.data();
        header->FileNameExSize = static_cast<unsigned int>(name.size());
        const int got = RARReadHeaderEx(archive.get(), header.get());
        if (read.thrown) return result;
        if (got == ERAR_END_ARCHIVE && !read.stop) break;
        if (got != ERAR_SUCCESS || read.stop) return rar_failed(read, got, {}, result.entries);
        // A set whose first file goes on from an earlier part was given without its first part:
        // UnRAR would call that a checksum error. (A set whose second part starts with a whole file
        // reads clean from there: chunk 1b's set finder never gives a part2 without its part1.)
        if (result.entries == 0 && (header->Flags & RHDF_SPLITBEFORE) != 0U) {
            return failure(Outcome::damaged, "the set's first part is missing", {}, 0);
        }
        ++result.entries;
        std::string utf8 = util::to_utf8(std::wstring_view(name.data()));
        std::ranges::replace(utf8, '\\', '/');
        const Entry entry{.name = std::move(utf8), .kind = rar_kind(*header), .size = rar_size(*header)};
        if ((header->Flags & RHDF_ENCRYPTED) != 0U) {
            return failure(Outcome::unsupported, std::string(password_message), entry.name, result.entries);
        }
        if (read.sink->entry) read.sink->entry(entry);

        read.data = 0;
        read.left = entry.kind == Kind::file ? entry.size : std::optional<std::uint64_t>(0);
        const int done = RARProcessFileW(archive.get(), RAR_TEST, nullptr, nullptr);
        if (read.thrown) return result;
        if (done != ERAR_SUCCESS || read.stop) return rar_failed(read, done, entry.name, result.entries);
        // UnRAR says nothing of a file it didn't unpack at all (one whose first piece isn't where
        // the set starts) or of stored data shorter than its header's size whose checksum matches.
        if (entry.kind == Kind::file && entry.size && read.data < *entry.size) {
            return failure(Outcome::damaged, "its data ended before the size its header gives", entry.name, result.entries);
        }
    }
    // UnRAR opens an archive whose main header is broken or missing and then lists nothing in it,
    // and WinRAR makes no empty archive.
    if (result.entries == 0) {
        return failure(Outcome::damaged, "UnRAR found nothing in it: its headers are damaged", {}, 0);
    }
    // A part UnRAR never opened isn't part of this set: two archives named like one set, or a set
    // whose end came early.
    for (std::size_t i = 0; i < read.parts.size(); ++i) {
        if (!read.opened[i]) {
            return failure(Outcome::damaged, "a part was never read: " + leaf(read.parts[i]), {}, result.entries);
        }
    }
    return result;
}

Result read_rar(std::span<const fs::path> parts, const Sink& sink) {
    const std::scoped_lock turn(rar_turn);
    RarRead read{.parts = parts,
                 .names = {},
                 .opened = std::vector<bool>(parts.size(), false),
                 .sink = &sink,
                 .data = 0,
                 .left = std::nullopt,
                 .stop = std::nullopt,
                 .thrown = nullptr};
    read.names.reserve(parts.size());
    for (const auto& part : parts) read.names.push_back(comparable(part));
    Result result = read_rar_entries(read); // the archive is closed when it returns
    if (read.thrown) std::rethrow_exception(read.thrown);
    return result;
}

#else

Result read_rar(std::span<const fs::path> /*parts*/, const Sink& /*sink*/) {
    return failure(Outcome::unsupported, "this grab has no RAR reader: UnRAR is built in on Windows only", {}, 0);
}

#endif

} // namespace

std::string_view outcome_name(Outcome outcome) {
    switch (outcome) {
    case Outcome::clean: return "clean";
    case Outcome::damaged: return "damaged";
    case Outcome::unsupported: return "unsupported";
    }
    return "damaged"; // not reached: every Outcome is above
}

Result read_set(std::span<const std::filesystem::path> parts, const Sink& sink) {
    if (parts.empty()) return failure(Outcome::damaged, "no parts to read", {}, 0);
    std::error_code ec;
    if (!fs::is_regular_file(parts.front(), ec)) {
        return failure(Outcome::damaged, "a part is missing: " + leaf(parts.front()), {}, 0);
    }
    const auto head = head_of(parts.front());
    if (!head) return failure(Outcome::damaged, "a part couldn't be read: " + leaf(parts.front()), {}, 0);
    switch (format_of(*head)) {
    case Format::rar: return read_rar(parts, sink);
    case Format::zip: return read_libarchive(parts, sink, Format::zip);
    case Format::seven_zip: return read_libarchive(parts, sink, Format::seven_zip);
    case Format::unknown: break;
    }
    return failure(Outcome::unsupported, "it isn't a rar, zip or 7z archive", {}, 0);
}

} // namespace grab::unpack
