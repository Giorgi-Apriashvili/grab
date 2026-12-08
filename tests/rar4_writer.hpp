#pragma once

// A writer of stored RAR4 archives (RAR 2.9's format) for the tests: the scene's format, which
// WinRAR 7 can't make. One archive, or a set of volumes named name.rar, name.r00, ... or
// name.part01.rar, ..., each file stored as it is and split across volumes where a volume is full.
// The headers are the ones RARLAB's technote describes: the marker, the main header, a file header
// per piece (the split flags, and the CRC32 of the piece, or of the whole file in its last piece)
// and the end of archive. UnRAR 7.20 and 7-Zip 26.06 test its sets "All OK" (test_unpack.cpp pins
// its bytes to those).

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace grab::test::rar4 {

struct File {
    std::string name; // ASCII, '\' between folders
    std::string data;
};

// How a set's parts are named.
enum class Naming {
    old,  // name.rar, name.r00, name.r01, ... (the scene's)
    part, // name.part01.rar, name.part02.rar, ...
};

// Which end of archive block the writer ends each part with.
enum class End {
    plain, // 7 bytes: EARC_NEXT_VOLUME alone, on every part but the last
    rar3,  // RAR 3.x and 4.x's 20 bytes: EARC_DATACRC, EARC_VOLNUMBER and EARC_REVSPACE too, so the
           // flags are 0x400F, or 0x400E on the last part (libarchive's test_read_format_rar_multivolume
           // parts, made by WinRAR, end so)
};

// CRC32 (zlib's), bit by bit.
inline std::uint32_t crc32(std::string_view data) {
    std::uint32_t crc = 0xFFFFFFFFU;
    for (const char c : data) {
        crc ^= static_cast<unsigned char>(c);
        for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1U) ^ (0xEDB88320U & (0U - (crc & 1U)));
    }
    return ~crc;
}

namespace detail {

inline void put16(std::string& out, std::uint32_t v) {
    out += static_cast<char>(v & 0xFFU);
    out += static_cast<char>((v >> 8U) & 0xFFU);
}
inline void put32(std::string& out, std::uint32_t v) {
    put16(out, v & 0xFFFFU);
    put16(out, v >> 16U);
}

// The blocks the writer writes.
enum class Block : std::uint8_t { main = 0x73, file = 0x74, end = 0x7B };

// A block: the low 16 bits of the CRC32 of what follows them, then type, flags, size and body. A
// file header's size doesn't count its data (it carries LONG_BLOCK and the data's size).
inline std::string block(Block type, std::uint32_t flags, std::string_view body) {
    std::string rest;
    rest += static_cast<char>(type);
    put16(rest, flags);
    put16(rest, static_cast<std::uint32_t>(7 + body.size()));
    rest += body;
    std::string out;
    put16(out, crc32(rest) & 0xFFFFU);
    return out + rest;
}

inline constexpr std::string_view marker{"Rar!\x1a\x07\x00", 7};
inline constexpr std::uint32_t dos_time = (46U << 25U) | (1U << 21U) | (2U << 16U) | (4U << 5U) | 3U; // 2026-01-02 00:04:06

inline std::string main_header(bool volume, bool first, Naming naming) {
    std::uint32_t flags = 0;
    if (volume) flags |= 0x0001U | (naming == Naming::part ? 0x0010U : 0U) | (first ? 0x0100U : 0U);
    return block(Block::main, flags, std::string(6, '\0'));
}

inline std::string file_header(const File& file, std::string_view piece, std::uint32_t crc, bool before, bool after) {
    std::string body;
    put32(body, static_cast<std::uint32_t>(piece.size())); // PACK_SIZE
    put32(body, static_cast<std::uint32_t>(file.data.size())); // UNP_SIZE
    body += '\x02'; // HOST_OS: Windows
    put32(body, crc);
    put32(body, dos_time);
    body += '\x14'; // UNP_VER: 2.0
    body += '\x30'; // METHOD: stored
    put16(body, static_cast<std::uint32_t>(file.name.size()));
    put32(body, 0x20); // ATTR: archive
    body += file.name;
    return block(Block::file, 0x8000U | (before ? 0x01U : 0U) | (after ? 0x02U : 0U), body) + std::string(piece);
}

inline std::string end_header(bool more) {
    return block(Block::end, 0x4000U | (more ? 0x0001U : 0U), {});
}

// End::rar3's block for a part whose bytes before it are `part`: the CRC32 of those bytes, the
// part's number (0 for the first) and 7 reserved bytes.
inline std::string end_header_rar3(bool more, std::string_view part, std::uint32_t volume) {
    std::string body;
    put32(body, crc32(part));
    put16(body, volume);
    body += std::string(7, '\0');
    return block(Block::end, 0x400EU | (more ? 0x0001U : 0U), body);
}

} // namespace detail

// The parts' bytes, in order: every volume holds at most `volume_data` bytes of file data; one
// archive, not a volume, when `volume_data` is 0. Each part ends with an end block of kind `end`.
inline std::vector<std::string> write(std::span<const File> files, std::size_t volume_data, Naming naming = Naming::old,
                                      End end = End::plain) {
    const bool volumes = volume_data != 0;
    std::vector<std::string> parts;
    std::string current = std::string(detail::marker) + detail::main_header(volumes, true, naming);
    std::size_t room = volumes ? volume_data : SIZE_MAX;
    const auto end_block = [&](bool more) {
        return end == End::rar3 ? detail::end_header_rar3(more, current, static_cast<std::uint32_t>(parts.size()))
                                : detail::end_header(more);
    };
    const auto next_volume = [&] {
        current += end_block(true);
        parts.push_back(std::move(current));
        current = std::string(detail::marker) + detail::main_header(volumes, false, naming);
        room = volume_data;
    };
    for (std::size_t i = 0; i < files.size(); ++i) {
        const File& file = files[i];
        const std::uint32_t whole = crc32(file.data);
        std::size_t at = 0;
        bool before = false;
        while (true) {
            const std::size_t take = std::min(room, file.data.size() - at);
            const bool after = at + take < file.data.size();
            const std::string_view piece = std::string_view(file.data).substr(at, take);
            current += detail::file_header(file, piece, after ? crc32(piece) : whole, before, after);
            room -= take;
            at += take;
            if (!after) break;
            next_volume();
            before = true;
        }
        if (room == 0 && i + 1 < files.size()) next_volume();
    }
    current += end_block(false);
    parts.push_back(std::move(current));
    return parts;
}

// The names of a set of `count` parts called `base`.
inline std::vector<std::string> part_names(std::string_view base, std::size_t count, Naming naming) {
    std::vector<std::string> names;
    for (std::size_t i = 0; i < count; ++i) {
        if (naming == Naming::part) names.push_back(std::format("{}.part{:02}.rar", base, i + 1));
        else names.push_back(i == 0 ? std::format("{}.rar", base) : std::format("{}.r{:02}", base, i - 1));
    }
    return names;
}

} // namespace grab::test::rar4
