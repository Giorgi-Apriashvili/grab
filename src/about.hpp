#pragma once

// Settings → About (SETTINGS.md 3.10): who made grab, the pages its links open, and the line "Copy
// version info" puts on the clipboard for a bug report. grab-gui's page only names a link ("repo");
// the addresses are here, so nothing a page says is ever opened.

#include <optional>
#include <string>
#include <string_view>

namespace grab::about {

inline constexpr std::string_view author = "Giorgi Apriashvili"; // as in LICENSE and version.rc.in

// The pages grab opens in the browser: its own on GitHub, and Settings → Updates' What's new.
enum class Link { repo, releases, issues, whats_new };
// The link the page names: "repo", "releases", "issues" or "whatsNew"; nullopt for anything else.
[[nodiscard]] std::optional<Link> link_named(std::string_view name);
// Its address. What's new's is update::notes_page of `latest_page`, the newest release's page as
// the last check read it; the others never depend on it.
[[nodiscard]] std::string address(Link link, std::string_view latest_page = {});

// This Windows as its registry names it (HKLM\SOFTWARE\Microsoft\Windows NT\CurrentVersion).
struct Windows {
    std::string product; // ProductName: "Windows 10 Enterprise", which Windows 11 says too
    std::string display; // DisplayVersion: "24H2"
    int build = 0;       // CurrentBuildNumber: 26100
    int revision = 0;    // UBR: 2314
};
// "Windows 11 Enterprise 24H2 (26100.2314)": the product, with 11 for its 10 from build 22000 on,
// then what is known of the rest; "Windows" alone when nothing is.
[[nodiscard]] std::string windows_text(const Windows& w);
// This PC's: empty and 0 for what the registry doesn't say (all of it, elsewhere).
[[nodiscard]] Windows windows();

struct Info {
    std::string version;  // GRAB_VERSION
    std::string arch;     // "x64"
    bool debug = false;   // a debug build
    std::string windows;  // windows_text
    std::string webview2; // the WebView2 Runtime the window runs on; empty: not known
    std::string libssh2;  // "1.11.2_DEV (6e7b207)": its version, and the commit grab is built from
    std::string openssl;  // "3.5.9"
};
// This build on this PC; `webview2` as the window's host read it.
[[nodiscard]] Info info(std::string webview2);
// "grab 0.28.0 (x64) · Windows 11 Enterprise 24H2 (26100.2314) · WebView2 131.0.2903.86 · libssh2
// 1.11.2_DEV (6e7b207) · OpenSSL 3.5.9", one line; a debug build says "(x64, debug build)", and
// what isn't known is left out.
[[nodiscard]] std::string version_info(const Info& i);

} // namespace grab::about
