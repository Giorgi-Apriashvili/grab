#include "about.hpp"

#include "update.hpp"

#include <libssh2.h>
#include <openssl/opensslv.h>

#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#ifdef _WIN32
#include <windows.h> // IWYU pragma: keep (umbrella header for the Win32 API)

#include "util.hpp"

#include <array>
#include <charconv>
#include <system_error>
#endif

#ifndef GRAB_VERSION
#define GRAB_VERSION "dev"
#endif

namespace grab::about {

namespace {

#if defined(_M_ARM64) || defined(__aarch64__)
constexpr std::string_view arch = "arm64";
#elif defined(_M_X64) || defined(__x86_64__)
constexpr std::string_view arch = "x64";
#elif defined(_M_IX86) || defined(__i386__)
constexpr std::string_view arch = "x86";
#else
constexpr std::string_view arch = "";
#endif

#ifdef NDEBUG
constexpr bool debug_build = false;
#else
constexpr bool debug_build = true;
#endif

// libssh2 makes no releases (CMakeLists.txt pins a commit of its master), so its version alone
// ("1.11.2_DEV") says little: the commit is named beside it.
#ifdef GRAB_LIBSSH2_COMMIT
constexpr std::string_view libssh2_text = LIBSSH2_VERSION " (" GRAB_LIBSSH2_COMMIT ")";
#else
constexpr std::string_view libssh2_text = LIBSSH2_VERSION;
#endif

#ifdef _WIN32
constexpr const wchar_t* windows_key = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";

std::string registry_text(const wchar_t* name) {
    std::array<wchar_t, 128> text{};
    auto bytes = static_cast<DWORD>((text.size() - 1) * sizeof(wchar_t)); // the last one stays a terminator
    if (RegGetValueW(HKEY_LOCAL_MACHINE, windows_key, name, RRF_RT_REG_SZ, nullptr, text.data(), &bytes) != ERROR_SUCCESS) {
        return {};
    }
    return util::to_utf8(text.data());
}

int registry_number(const wchar_t* name) {
    DWORD value = 0;
    DWORD bytes = sizeof(value);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, windows_key, name, RRF_RT_REG_DWORD, nullptr, &value, &bytes) != ERROR_SUCCESS) {
        return 0;
    }
    return static_cast<int>(value);
}
#endif

} // namespace

std::optional<Link> link_named(std::string_view name) {
    if (name == "repo") return Link::repo;
    if (name == "releases") return Link::releases;
    if (name == "issues") return Link::issues;
    if (name == "whatsNew") return Link::whats_new;
    return std::nullopt;
}

std::string address(Link link, std::string_view latest_page) {
    switch (link) {
    case Link::repo: return std::string(update::repository_page);
    case Link::releases: return std::string(update::releases_page);
    case Link::issues: return std::string(update::repository_page) + "/issues";
    case Link::whats_new: return update::notes_page(latest_page);
    }
    return std::string(update::repository_page); // not reached: every Link is above
}

std::string windows_text(const Windows& w) {
    std::string out = w.product.empty() ? "Windows" : w.product;
    // Windows 11 kept ProductName "Windows 10 ..."; its builds start at 22000.
    constexpr std::string_view ten = "Windows 10";
    if (w.build >= 22000 && out.starts_with(ten)) out.replace(0, ten.size(), "Windows 11");
    if (!w.display.empty()) out += " " + w.display;
    if (w.build > 0) out += w.revision > 0 ? std::format(" ({}.{})", w.build, w.revision) : std::format(" ({})", w.build);
    return out;
}

Windows windows() {
    Windows w;
#ifdef _WIN32
    w.product = registry_text(L"ProductName");
    w.display = registry_text(L"DisplayVersion");
    // A string there, "26100".
    const std::string build = registry_text(L"CurrentBuildNumber");
    if (std::from_chars(build.data(), build.data() + build.size(), w.build).ec != std::errc{}) w.build = 0;
    w.revision = registry_number(L"UBR");
#endif
    return w;
}

Info info(std::string webview2) {
    return Info{.version = GRAB_VERSION,
                .arch = std::string(arch),
                .debug = debug_build,
                .windows = windows_text(windows()),
                .webview2 = std::move(webview2),
                .libssh2 = std::string(libssh2_text),
                .openssl = OPENSSL_VERSION_STR};
}

std::string version_info(const Info& i) {
    std::string out = "grab " + i.version;
    if (!i.arch.empty() || i.debug) {
        out += std::format(" ({}{}{})", i.arch, !i.arch.empty() && i.debug ? ", " : "", i.debug ? "debug build" : "");
    }
    const auto add = [&out](std::string_view name, const std::string& value) {
        if (!value.empty()) out += std::format(" · {}{}", name, value);
    };
    add("", i.windows);
    add("WebView2 ", i.webview2);
    add("libssh2 ", i.libssh2);
    add("OpenSSL ", i.openssl);
    return out;
}

} // namespace grab::about
