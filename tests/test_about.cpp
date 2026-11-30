#include "about.hpp"
#include "update.hpp"

#include <doctest/doctest.h>

#include <string>
#include <string_view>

#ifndef GRAB_VERSION
#define GRAB_VERSION "dev"
#endif

using namespace grab;

TEST_CASE("About opens only grab's own pages, by name") {
    using about::Link;
    // The four names the page may say.
    CHECK(about::link_named("repo") == Link::repo);
    CHECK(about::link_named("releases") == Link::releases);
    CHECK(about::link_named("issues") == Link::issues);
    CHECK(about::link_named("whatsNew") == Link::whats_new);
    // Nothing else is a link: no address, no other name, no other spelling.
    for (const std::string_view name : {"", "Repo", "repo ", "whatsnew", "home", "licence", "https://example.com/",
                                        "https://github.com/Giorgi-Apriashvili/grab", "file:///C:/Windows/System32/calc.exe"}) {
        CAPTURE(name);
        CHECK_FALSE(about::link_named(name).has_value());
    }

    CHECK(about::address(Link::repo) == "https://github.com/Giorgi-Apriashvili/grab");
    CHECK(about::address(Link::releases) == "https://github.com/Giorgi-Apriashvili/grab/releases");
    CHECK(about::address(Link::issues) == "https://github.com/Giorgi-Apriashvili/grab/issues");
    // The releases and the check's address are under the repository named here.
    CHECK(std::string(update::releases_page) == std::string(update::repository_page) + "/releases");
    CHECK(update::default_api_url.find("/repos/Giorgi-Apriashvili/grab/") != std::string_view::npos);

    // What's new: the newest release's own page when the last check read one of grab's, else the
    // releases.
    CHECK(about::address(Link::whats_new) == "https://github.com/Giorgi-Apriashvili/grab/releases");
    CHECK(about::address(Link::whats_new, "https://github.com/Giorgi-Apriashvili/grab/releases/tag/v0.28.0") ==
          "https://github.com/Giorgi-Apriashvili/grab/releases/tag/v0.28.0");
    CHECK(about::address(Link::whats_new, "https://github.com/someone/else/releases/tag/v9.9.9") ==
          "https://github.com/Giorgi-Apriashvili/grab/releases");
    // The page of the last check never changes the other three.
    for (const Link link : {Link::repo, Link::releases, Link::issues}) {
        CHECK(about::address(link, "https://github.com/someone/else") == about::address(link));
        CHECK(about::address(link, "https://github.com/Giorgi-Apriashvili/grab/releases/tag/v0.28.0") == about::address(link));
    }
}

TEST_CASE("Windows is named as people know it") {
    using about::Windows;
    // Windows 11 still says "Windows 10" in ProductName: its builds start at 22000.
    CHECK(about::windows_text(Windows{.product = "Windows 10 Enterprise", .display = "24H2", .build = 26100, .revision = 2314}) ==
          "Windows 11 Enterprise 24H2 (26100.2314)");
    CHECK(about::windows_text(Windows{.product = "Windows 10 Pro", .display = "22H2", .build = 19045, .revision = 5131}) ==
          "Windows 10 Pro 22H2 (19045.5131)");
    CHECK(about::windows_text(Windows{.product = "Windows 10 Home", .display = "21H2", .build = 22000, .revision = 0}) ==
          "Windows 11 Home 21H2 (22000)");
    CHECK(about::windows_text(Windows{.product = "Windows 10 Home", .display = "", .build = 21999, .revision = 1}) ==
          "Windows 10 Home (21999.1)");
    // A server keeps its own name.
    CHECK(about::windows_text(Windows{.product = "Windows Server 2025 Datacenter", .display = "24H2", .build = 26100, .revision = 1}) ==
          "Windows Server 2025 Datacenter 24H2 (26100.1)");
    // What the registry doesn't say is left out.
    CHECK(about::windows_text(Windows{.product = "", .display = "", .build = 0, .revision = 0}) == "Windows");
    CHECK(about::windows_text(Windows{.product = "", .display = "", .build = 26100, .revision = 7}) == "Windows (26100.7)");
    CHECK(about::windows_text(Windows{.product = "Windows 10 Pro", .display = "24H2", .build = 0, .revision = 9}) ==
          "Windows 10 Pro 24H2");
}

TEST_CASE("Copy version info is one line for a bug report") {
    using about::Info;
    const Info all{.version = "0.28.0",
                   .arch = "x64",
                   .debug = false,
                   .windows = "Windows 11 Enterprise 24H2 (26100.2314)",
                   .webview2 = "131.0.2903.86",
                   .libssh2 = "1.11.2_DEV (6e7b207)",
                   .openssl = "3.5.9"};
    CHECK(about::version_info(all) == "grab 0.28.0 (x64) · Windows 11 Enterprise 24H2 (26100.2314) · WebView2 131.0.2903.86 · "
                                      "libssh2 1.11.2_DEV (6e7b207) · OpenSSL 3.5.9");
    Info debug = all;
    debug.debug = true;
    CHECK(about::version_info(debug).starts_with("grab 0.28.0 (x64, debug build) · Windows 11 "));
    // What isn't known is left out, with no empty part.
    const Info bare{.version = "0.28.0", .arch = "", .debug = false, .windows = "", .webview2 = "", .libssh2 = "", .openssl = ""};
    CHECK(about::version_info(bare) == "grab 0.28.0");
    Info no_runtime = all;
    no_runtime.webview2.clear();
    CHECK(about::version_info(no_runtime) ==
          "grab 0.28.0 (x64) · Windows 11 Enterprise 24H2 (26100.2314) · libssh2 1.11.2_DEV (6e7b207) · OpenSSL 3.5.9");
    const Info only_debug{.version = "0.28.0", .arch = "", .debug = true, .windows = "", .webview2 = "", .libssh2 = "", .openssl = ""};
    CHECK(about::version_info(only_debug) == "grab 0.28.0 (debug build)");
    CHECK(about::version_info(all).find('\n') == std::string::npos);
}

TEST_CASE("this build's version info") {
    const auto info = about::info("131.0.2903.86");
    CHECK(info.version == GRAB_VERSION);
    CHECK(info.webview2 == "131.0.2903.86");
    CHECK_FALSE(info.libssh2.empty());
    CHECK_FALSE(info.openssl.empty());
    CHECK(info.windows.starts_with("Windows"));
#ifdef NDEBUG
    CHECK_FALSE(info.debug);
#else
    CHECK(info.debug);
#endif
#ifdef _WIN32
    // This PC's registry names its Windows: a product, and a build past Windows 10's first.
    const auto w = about::windows();
    CHECK(w.product.starts_with("Windows"));
    CHECK(w.build >= 10240);
    CHECK(info.windows == about::windows_text(w));
    CHECK(info.arch == "x64");
    // The libssh2 commit CMakeLists.txt pins is named beside its version.
    CHECK(info.libssh2.find(" (") != std::string::npos);
#endif
    const auto line = about::version_info(info);
    CHECK(line.starts_with(std::string("grab ") + GRAB_VERSION + " ("));
    CHECK(line.find(" · WebView2 131.0.2903.86 · libssh2 ") != std::string::npos);
    CHECK(line.find(" · OpenSSL ") != std::string::npos);
}
