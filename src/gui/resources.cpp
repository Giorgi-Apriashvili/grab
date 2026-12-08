#include "resources.hpp"

#include <windows.h> // IWYU pragma: keep (umbrella header for the Win32 API)

#include <array>
#include <optional>
#include <string_view>

namespace grab::gui {

namespace {

struct Entry {
    std::wstring_view path;
    const wchar_t* resource; // RCDATA name in grab-gui.rc
    const wchar_t* content_type;
};

constexpr Entry entries[] = {
    {L"/", L"UI_INDEX_HTML", L"text/html; charset=utf-8"},
    {L"/index.html", L"UI_INDEX_HTML", L"text/html; charset=utf-8"},
    {L"/app.css", L"UI_APP_CSS", L"text/css; charset=utf-8"},
    {L"/app.js", L"UI_APP_JS", L"text/javascript; charset=utf-8"},
};

struct Licence {
    std::string_view which;
    const wchar_t* resource; // RCDATA name in grab-gui.rc
};

constexpr std::array licences{
    Licence{.which = "grab", .resource = L"LICENCE_GRAB"},
    Licence{.which = "libssh2", .resource = L"LICENCE_LIBSSH2"},
    Licence{.which = "openssl", .resource = L"LICENCE_OPENSSL"},
    Licence{.which = "unrar", .resource = L"LICENCE_UNRAR"},
    Licence{.which = "libarchive", .resource = L"LICENCE_LIBARCHIVE"},
    Licence{.which = "zlib", .resource = L"LICENCE_ZLIB"},
    Licence{.which = "liblzma", .resource = L"LICENCE_LIBLZMA"},
    Licence{.which = "rclone", .resource = L"LICENCE_RCLONE"},
};

// The bytes of RCDATA `name` in this program; nullopt when it has none.
std::optional<std::string_view> resource_data(const wchar_t* name) {
    HRSRC res = FindResourceW(nullptr, name, RT_RCDATA);
    if (res == nullptr) return std::nullopt;
    HGLOBAL loaded = LoadResource(nullptr, res);
    const void* data = loaded != nullptr ? LockResource(loaded) : nullptr;
    if (data == nullptr) return std::nullopt;
    return std::string_view(static_cast<const char*>(data), SizeofResource(nullptr, res));
}

} // namespace

std::optional<EmbeddedFile> find_embedded(std::wstring_view path) {
    for (const auto& e : entries) {
        if (e.path != path) continue;
        const auto data = resource_data(e.resource);
        if (!data) return std::nullopt;
        return EmbeddedFile{.data = *data, .content_type = e.content_type};
    }
    return std::nullopt;
}

std::optional<std::string_view> find_licence(std::string_view which) {
    for (const auto& l : licences) {
        if (l.which == which) return resource_data(l.resource);
    }
    return std::nullopt;
}

} // namespace grab::gui
