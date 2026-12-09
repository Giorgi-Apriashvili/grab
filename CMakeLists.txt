cmake_minimum_required(VERSION 3.28)

include(cmake/vcpkg.cmake) # OpenSSL on Windows; sets the toolchain, so before project()

project(grab
    VERSION 0.30.0
    DESCRIPTION "Grab a file or folder from a Linux server by name, over grab's own SSH/SFTP client"
    LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Install per user, no admin rights needed: %USERPROFILE%\programs\grab on Windows,
# ~/.local elsewhere. The presets pass the same value; this covers a plain `cmake -S . -B`.
if(CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)
    if(WIN32)
        set(CMAKE_INSTALL_PREFIX "$ENV{USERPROFILE}/programs/grab" CACHE PATH "Install prefix" FORCE)
    else()
        set(CMAKE_INSTALL_PREFIX "$ENV{HOME}/.local" CACHE PATH "Install prefix" FORCE)
    endif()
endif()
file(TO_CMAKE_PATH "${CMAKE_INSTALL_PREFIX}" CMAKE_INSTALL_PREFIX) # forward slashes throughout

if(PROJECT_IS_TOP_LEVEL)
    option(GRAB_BUILD_TESTS "Build the grab unit tests (doctest via FetchContent)" ON)
else()
    option(GRAB_BUILD_TESTS "Build the grab unit tests (doctest via FetchContent)" OFF)
endif()

# ---------------------------------------------------------------------------
# Core library: everything except main(), so tests can link it.
# ---------------------------------------------------------------------------
add_library(grab_core STATIC
    src/util.cpp
    src/quote.cpp
    src/ini.cpp
    src/cli.cpp
    src/cli_console.cpp
    src/cli_dest.cpp
    src/cli_upload.cpp
    src/cli_then.cpp
    src/cli_unpack.cpp
    src/config.cpp
    src/remote.cpp
    src/match.cpp
    src/listing.cpp
    src/process.cpp
    src/json.cpp
    src/update.cpp
    src/about.cpp
    src/log.cpp
    src/engine.cpp
    src/existing.cpp
    src/file_type.cpp
    src/gui_state.cpp
    src/regional.cpp
    src/pins.cpp
    src/sealed_file.cpp
    src/saveto.cpp
    src/servers.cpp
    src/server_ops.cpp
    src/server_prompt.cpp
    src/server_files.cpp
    src/conn_budget.cpp
    src/learned_limit.cpp
    src/limit_mark.cpp
    src/auto_retry.cpp
    src/fetch.cpp
    src/upload.cpp
    src/upload_existing.cpp
    src/upload_folder.cpp
    src/upload_check.cpp
    src/local_walk.cpp
    src/folder_job.cpp
    src/file_list.cpp
    src/secrets.cpp
    src/secrets_reveal.cpp
    src/passwords.cpp
    src/rclone_conf.cpp
    src/rclone_import.cpp
    src/server_conf.cpp
    src/progress_line.cpp
    src/rate.cpp
    src/schedule.cpp
    src/verify.cpp
    src/browse.cpp
    src/space.cpp
    src/preview.cpp
    src/preview_jobs.cpp
    src/activity.cpp
    src/local_name.cpp
    src/rclone_encoding.cpp
    src/ui_origin.cpp
    src/window_size.cpp
    src/sftp.cpp
    src/proxy.cpp
    src/jump.cpp
    src/ssh.cpp
    src/ssh_pool.cpp
    src/ssh_find.cpp
    src/ssh_hash.cpp
    src/ssh_read.cpp
    src/play_stream.cpp
    src/ssh_target.cpp
    src/ssh_walk.cpp
    src/body_stream.cpp
    src/guard.cpp
    src/notices.cpp
    src/queue_view.cpp
    src/queue_row.cpp
    src/open_file.cpp
    src/speed.cpp
    src/unpack.cpp
    src/unpack_set.cpp
    src/unpack_write.cpp
    src/unpack_common.cpp
    src/unpack_child.cpp
    src/unpack_child_main.cpp
    src/unpack_rows.cpp
    src/after_done.cpp
    src/move_to.cpp
    src/trash.cpp
    src/part_file.cpp
    src/sfv.cpp
    src/queue_end.cpp
    src/power.cpp)

target_include_directories(grab_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
# bcrypt: SHA-256 for verifying `grab update` downloads (Windows CNG, part of the OS).
# crypt32: DPAPI, which encrypts the saved file lists for the current user.
# ws2_32: Play's local HTTP server (play_stream.cpp).
# shlwapi: a file type's "open" command and Windows' list of unsafe types (open_file.cpp).
# ole32, shell32, advapi32: the Recycle Bin for an unpacked set's archives (IFileOperation, and the
# bin's size from Explorer's settings; trash.cpp).
target_link_libraries(grab_core PUBLIC $<$<PLATFORM_ID:Windows>:bcrypt> $<$<PLATFORM_ID:Windows>:crypt32>
                                       $<$<PLATFORM_ID:Windows>:ws2_32> $<$<PLATFORM_ID:Windows>:shlwapi>
                                       $<$<PLATFORM_ID:Windows>:ole32> $<$<PLATFORM_ID:Windows>:shell32>
                                       $<$<PLATFORM_ID:Windows>:advapi32>)
target_compile_features(grab_core PUBLIC cxx_std_23)
target_compile_definitions(grab_core PUBLIC
    GRAB_VERSION="${PROJECT_VERSION}"
    $<$<PLATFORM_ID:Windows>:UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN>)

if(MSVC OR CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
    target_compile_options(grab_core PUBLIC /W4 /permissive- /utf-8 /EHsc)
else()
    target_compile_options(grab_core PUBLIC -Wall -Wextra -Wpedantic)
endif()

# ---------------------------------------------------------------------------
# SSH: libssh2 (BSD-3-Clause) on OpenSSL's libcrypto (Apache-2.0), both static; grab's own SFTP
# client runs on its channels (the rclone replacement), and libcrypto's MD5 verifies downloads.
# libssh2 has made no release since 1.11.1 (2024) while its security fixes land on master, so grab
# pins a master commit. To bump: take a
# newer commit from https://github.com/libssh2/libssh2/commits/master, download
# https://github.com/libssh2/libssh2/archive/<commit>.tar.gz and put its SHA-256 here.
# OpenSSL: Windows gets 3.5 LTS from vcpkg (cmake/vcpkg.cmake, cmake/vcpkg-ports/openssl);
# elsewhere the system's.
# ---------------------------------------------------------------------------
find_package(OpenSSL 3.0 REQUIRED COMPONENTS Crypto)
include(FetchContent)
set(GRAB_LIBSSH2_COMMIT 6e7b2076a6ced2230968b27ee7c1abb77fe5a88d)
FetchContent_Declare(libssh2
    URL https://github.com/libssh2/libssh2/archive/${GRAB_LIBSSH2_COMMIT}.tar.gz
    URL_HASH SHA256=F45F441FB476E5C5DFF3B96F770D7925203A5DB5FB407124B68914327CCD65C6)
block() # libssh2's options, without them leaking into grab's own settings
    set(CRYPTO_BACKEND OpenSSL)
    set(BUILD_SHARED_LIBS OFF)
    set(BUILD_STATIC_LIBS ON)
    set(BUILD_EXAMPLES OFF)
    set(BUILD_TESTING OFF)
    set(LIBSSH2_BUILD_DOCS OFF)
    set(ENABLE_ZLIB_COMPRESSION OFF)
    set(LIBSSH2_DISABLE_INSTALL ON)
    FetchContent_MakeAvailable(libssh2)
endblock()
target_link_libraries(grab_core PUBLIC libssh2::libssh2_static PRIVATE OpenSSL::Crypto)
# Settings → About and "Copy version info" name the libssh2 commit beside its version (about.cpp).
string(SUBSTRING "${GRAB_LIBSSH2_COMMIT}" 0 7 GRAB_LIBSSH2_SHORT)
set_property(SOURCE src/about.cpp APPEND PROPERTY COMPILE_DEFINITIONS GRAB_LIBSSH2_COMMIT="${GRAB_LIBSSH2_SHORT}")

# ---------------------------------------------------------------------------
# Unpacking: RARLAB's UnRAR (its own licence, licenses/unrar.txt) reads rar; libarchive (BSD-2-Clause)
# reads zip and 7z, with zlib (Zlib) and liblzma (0BSD) for their compressed data. All static, and
# Windows gets them from vcpkg: UnRAR 7.23 and libarchive 3.8.11 through grab's ports in
# cmake/vcpkg-ports (unrar, libarchive), zlib and liblzma at the vcpkg baseline's versions
# (vcpkg-configuration.json). Elsewhere libarchive is the system's and there is no UnRAR: such a
# build reads no rar. Private to grab_core and used by src/unpack.cpp alone, so the linker takes them
# into a program only when that program calls src/unpack.cpp: grab.exe (its unpacking child,
# AFTER-DOWNLOAD.md 3.4), never grab-gui.exe. Only unpack::run (src/unpack_write.cpp) calls it, and
# only the child's main (src/unpack_child_main.cpp) calls run; what the window needs of the unpack is
# in other files (src/unpack_common.hpp says which). The gui-without-readers test holds it.
# ---------------------------------------------------------------------------
if(WIN32)
    find_package(LibArchive 3.8 REQUIRED)
else()
    find_package(LibArchive REQUIRED)
endif()
target_link_libraries(grab_core PRIVATE LibArchive::LibArchive)
# zlib's CRC32 for the .sfv check (src/sfv.cpp): the zlib libarchive reads zip with.
find_package(ZLIB REQUIRED)
target_link_libraries(grab_core PRIVATE ZLIB::ZLIB)
if(WIN32)
    find_package(unofficial-unrar CONFIG REQUIRED)
    target_link_libraries(grab_core PRIVATE unofficial::unrar::unrar)
endif()

# ---------------------------------------------------------------------------
# Executable
# ---------------------------------------------------------------------------
# src/power_act.cpp, the calls that can put the PC to sleep or shut it down when the queue ends
# (AFTER-DOWNLOAD.md 3.18), is compiled into the two programs only: never into grab_core, so never into
# grab_tests. powrprof (the PC's power states, sleep and hibernate) and wtsapi32 (who else is signed in)
# go with it. The power-guard test (tests/CMakeLists.txt) keeps every other source from naming them.
add_executable(grab src/main.cpp src/server_cli.cpp src/cli_download.cpp src/power_act.cpp)
target_link_libraries(grab PRIVATE grab_core $<$<PLATFORM_ID:Windows>:shell32> $<$<PLATFORM_ID:Windows>:powrprof>
                                   $<$<PLATFORM_ID:Windows>:wtsapi32>)

if(WIN32)
    # Version info (Properties, Task Manager, notifications) for both programs; each .rc
    # includes the configured <build>/version.rc.
    configure_file(cmake/version.rc.in "${CMAKE_BINARY_DIR}/version.rc" @ONLY)
    target_sources(grab PRIVATE src/grab.rc)
    target_include_directories(grab PRIVATE "${CMAKE_BINARY_DIR}")
    set_source_files_properties(src/grab.rc PROPERTIES
        OBJECT_DEPENDS "${CMAKE_BINARY_DIR}/version.rc;${CMAKE_CURRENT_SOURCE_DIR}/src/gui/grab.ico;${CMAKE_CURRENT_SOURCE_DIR}/src/grab.manifest")
    # Both programs' manifest is src/grab.manifest, in their .rc files.
    target_link_options(grab PRIVATE /MANIFEST:NO)
endif()

# ---------------------------------------------------------------------------
# Third-party notices, shipped with the programs: libssh2 (BSD-3-Clause) and OpenSSL (Apache-2.0)
# are linked into grab statically, as are UnRAR (its own licence), libarchive (BSD-2-Clause), zlib
# (Zlib) and liblzma (0BSD) into grab.exe for unpacking, and grab reuses rclone's (MIT) file-name
# encoding tables and password-obscuring key (src/rclone_encoding.cpp, src/secrets_reveal.cpp). No
# rclone program ships since 0.21; the tests download their own (tests/CMakeLists.txt).
# ---------------------------------------------------------------------------
install(FILES licenses/rclone.txt licenses/libssh2.txt licenses/openssl.txt licenses/unrar.txt
              licenses/libarchive.txt licenses/zlib.txt licenses/liblzma.txt DESTINATION licenses)

# ---------------------------------------------------------------------------
# Install: <prefix>/bin/grab.exe plus the commented example config. On Windows the user
# PATH gains <prefix>/bin so `grab` works from any new terminal.
# ---------------------------------------------------------------------------
install(TARGETS grab RUNTIME DESTINATION bin)

# ---------------------------------------------------------------------------
# GUI (Windows): grab-gui.exe, a WebView2 window over the same engine.
# ---------------------------------------------------------------------------
if(WIN32)
    option(GRAB_BUILD_GUI "Build grab-gui.exe (WebView2)" ON)
endif()
if(WIN32 AND GRAB_BUILD_GUI)
    include(FetchContent)
    # The WebView2 SDK NuGet package is a zip: headers plus a static loader library, so no
    # WebView2Loader.dll has to ship next to the exe.
    set(GRAB_WEBVIEW2_VERSION 1.0.4191.47)
    FetchContent_Declare(webview2
        URL https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2/${GRAB_WEBVIEW2_VERSION}/microsoft.web.webview2.${GRAB_WEBVIEW2_VERSION}.nupkg
        URL_HASH SHA256=F492BBF547D0DA329553B6727435B677579B1E9F91CC9E4A1AD029366D5F23D0
        DOWNLOAD_NAME webview2-${GRAB_WEBVIEW2_VERSION}.zip
        SOURCE_SUBDIR no-cmake-here)
    FetchContent_MakeAvailable(webview2)
    set(GRAB_WEBVIEW2_ARCH x64)
    if(CMAKE_SIZEOF_VOID_P EQUAL 4)
        set(GRAB_WEBVIEW2_ARCH x86)
    endif()

    set(GRAB_GUI_UI_FILES
        ${CMAKE_CURRENT_SOURCE_DIR}/src/gui/ui/index.html
        ${CMAKE_CURRENT_SOURCE_DIR}/src/gui/ui/app.css
        ${CMAKE_CURRENT_SOURCE_DIR}/src/gui/ui/app.js
        ${CMAKE_CURRENT_SOURCE_DIR}/src/gui/grab.ico)
    add_executable(grab-gui WIN32
        src/gui/main_gui.cpp
        src/gui/app.cpp
        src/gui/app_upload.cpp
        src/gui/app_files.cpp
        src/gui/app_unpack.cpp
        src/gui/app_after.cpp
        src/gui/tray.cpp
        src/gui/webview.cpp
        src/gui/play_server.cpp
        src/gui/resources.cpp
        src/power_act.cpp
        src/gui/grab-gui.rc)
    # The licences Settings → About shows: grab's own and the notices that ship beside the programs.
    set(GRAB_GUI_LICENCE_FILES
        ${CMAKE_CURRENT_SOURCE_DIR}/LICENSE
        ${CMAKE_CURRENT_SOURCE_DIR}/licenses/libssh2.txt
        ${CMAKE_CURRENT_SOURCE_DIR}/licenses/openssl.txt
        ${CMAKE_CURRENT_SOURCE_DIR}/licenses/unrar.txt
        ${CMAKE_CURRENT_SOURCE_DIR}/licenses/libarchive.txt
        ${CMAKE_CURRENT_SOURCE_DIR}/licenses/zlib.txt
        ${CMAKE_CURRENT_SOURCE_DIR}/licenses/liblzma.txt
        ${CMAKE_CURRENT_SOURCE_DIR}/licenses/rclone.txt)
    # The .rc embeds the UI files, the icon and those licences; rebuild it whenever one of them changes.
    set_source_files_properties(src/gui/grab-gui.rc PROPERTIES
        OBJECT_DEPENDS "${GRAB_GUI_UI_FILES};${GRAB_GUI_LICENCE_FILES};${CMAKE_BINARY_DIR}/version.rc;${CMAKE_CURRENT_SOURCE_DIR}/src/grab.manifest")
    target_link_options(grab-gui PRIVATE /MANIFEST:NO) # src/grab.manifest, in its .rc
    target_include_directories(grab-gui PRIVATE src/gui "${CMAKE_BINARY_DIR}")
    target_include_directories(grab-gui SYSTEM PRIVATE ${webview2_SOURCE_DIR}/build/native/include)
    target_link_libraries(grab-gui PRIVATE
        grab_core
        ${webview2_SOURCE_DIR}/build/native/${GRAB_WEBVIEW2_ARCH}/WebView2LoaderStatic.lib
        shlwapi ole32 oleaut32 shell32 dwmapi version advapi32 user32 shcore powrprof wtsapi32)
    install(TARGETS grab-gui RUNTIME DESTINATION bin)
endif()
install(FILES grab.conf.example DESTINATION .)

if(WIN32)
    # The README, the full documentation and the license, laid out as in the zip, so the links
    # between them (README.md -> docs/doc.md -> ../LICENSE, ../licenses/) work in the install tree.
    install(FILES README.md LICENSE DESTINATION .)
    install(FILES docs/doc.md DESTINATION docs)
    option(GRAB_INSTALL_ADD_TO_PATH "On install, add <prefix>/bin to the user PATH" ON)
    if(GRAB_INSTALL_ADD_TO_PATH)
        # \${...} is evaluated at install time, so `cmake --install --prefix X` is honoured.
        install(CODE "
            execute_process(
                COMMAND powershell -NoProfile -ExecutionPolicy Bypass
                        -File \"${CMAKE_CURRENT_SOURCE_DIR}/cmake/add_to_user_path.ps1\"
                        -Directory \"\${CMAKE_INSTALL_PREFIX}/bin\"
                RESULT_VARIABLE grab_path_rc
                OUTPUT_VARIABLE grab_path_out
                ERROR_VARIABLE grab_path_err)
            string(STRIP \"\${grab_path_out}\${grab_path_err}\" grab_path_msg)
            if(NOT grab_path_rc EQUAL 0)
                message(WARNING \"could not update the user PATH: \${grab_path_msg}\")
            else()
                message(STATUS \"\${grab_path_msg}\")
            endif()
        ")
    endif()
endif()

# ---------------------------------------------------------------------------
# Release artifacts: `cmake --build --preset <p> --target dist` writes to <build>/dist/
#   grab-<version>-windows-x64.zip        portable: grab.exe, grab-gui.exe, example config,
#                                         README, docs/doc.md, licenses/, LICENSE; grab.exe at
#                                         the top, where every earlier `grab update` looks for it
#   grab-<version>-windows-x64-setup.exe  Inno Setup per-user installer, when ISCC is available
# ---------------------------------------------------------------------------
if(WIN32)
    set(GRAB_DIST_DIR "${CMAKE_BINARY_DIR}/dist")
    set(GRAB_STAGE_DIR "${GRAB_DIST_DIR}/stage")
    set(GRAB_ZIP "${GRAB_DIST_DIR}/grab-${PROJECT_VERSION}-windows-x64.zip")
    set(GRAB_EXTRA_FILES
        "${CMAKE_CURRENT_SOURCE_DIR}/grab.conf.example"
        "${CMAKE_CURRENT_SOURCE_DIR}/README.md"
        "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE")

    # Inno Setup wants native paths; the script is generated from installer/grab.iss.in.
    file(TO_NATIVE_PATH "${GRAB_DIST_DIR}" GRAB_DIST_DIR_NATIVE)
    file(TO_NATIVE_PATH "${GRAB_STAGE_DIR}" GRAB_STAGE_DIR_NATIVE)
    file(TO_NATIVE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/src/gui/grab.ico" GRAB_ICON_NATIVE)
    configure_file(installer/grab.iss.in "${CMAKE_BINARY_DIR}/installer/grab.iss" @ONLY)

    find_program(GRAB_ISCC NAMES iscc ISCC
        PATHS "C:/Program Files (x86)/Inno Setup 6"
              "$ENV{ProgramFiles}/Inno Setup 6"
              "$ENV{LOCALAPPDATA}/Programs/Inno Setup 6"
        DOC "Inno Setup compiler (ISCC.exe); enables the installer half of the dist target")

    # A release is always the full set, which `grab update` relies on (GRAB_RELEASE_PROGRAMS).
    if(NOT GRAB_BUILD_GUI)
        message(STATUS "dist: needs GRAB_BUILD_GUI, so the dist target is not available")
    else()
    set(GRAB_STAGED
        "${GRAB_STAGE_DIR}/grab.exe"
        "${GRAB_STAGE_DIR}/grab-gui.exe"
        "${GRAB_STAGE_DIR}/licenses/rclone.txt"
        "${GRAB_STAGE_DIR}/licenses/libssh2.txt"
        "${GRAB_STAGE_DIR}/licenses/openssl.txt"
        "${GRAB_STAGE_DIR}/licenses/unrar.txt"
        "${GRAB_STAGE_DIR}/licenses/libarchive.txt"
        "${GRAB_STAGE_DIR}/licenses/zlib.txt"
        "${GRAB_STAGE_DIR}/licenses/liblzma.txt"
        "${GRAB_STAGE_DIR}/grab.conf.example"
        "${GRAB_STAGE_DIR}/README.md"
        "${GRAB_STAGE_DIR}/docs/doc.md"
        "${GRAB_STAGE_DIR}/LICENSE")
    set(GRAB_LICENSES
        "${CMAKE_CURRENT_SOURCE_DIR}/licenses/rclone.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/licenses/libssh2.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/licenses/openssl.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/licenses/unrar.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/licenses/libarchive.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/licenses/zlib.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/licenses/liblzma.txt")
    add_custom_command(OUTPUT ${GRAB_STAGED}
        COMMAND ${CMAKE_COMMAND} -E make_directory "${GRAB_STAGE_DIR}/licenses"
        COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:grab>" "$<TARGET_FILE:grab-gui>"
                ${GRAB_EXTRA_FILES} "${GRAB_STAGE_DIR}"
        COMMAND ${CMAKE_COMMAND} -E copy ${GRAB_LICENSES} "${GRAB_STAGE_DIR}/licenses"
        # docs/doc.md keeps its folder, so the README's link to it works in the zip too.
        COMMAND ${CMAKE_COMMAND} -E make_directory "${GRAB_STAGE_DIR}/docs"
        COMMAND ${CMAKE_COMMAND} -E copy "${CMAKE_CURRENT_SOURCE_DIR}/docs/doc.md" "${GRAB_STAGE_DIR}/docs"
        DEPENDS grab grab-gui ${GRAB_LICENSES}
                "${CMAKE_CURRENT_SOURCE_DIR}/docs/doc.md" ${GRAB_EXTRA_FILES}
        COMMENT "Staging release files"
        VERBATIM)
    add_custom_command(OUTPUT "${GRAB_ZIP}"
        COMMAND ${CMAKE_COMMAND} -E tar cf "${GRAB_ZIP}" --format=zip --
                grab.exe grab-gui.exe licenses/rclone.txt licenses/libssh2.txt
                licenses/openssl.txt licenses/unrar.txt licenses/libarchive.txt licenses/zlib.txt
                licenses/liblzma.txt grab.conf.example README.md docs/doc.md LICENSE
        WORKING_DIRECTORY "${GRAB_STAGE_DIR}"
        DEPENDS ${GRAB_STAGED}
        COMMENT "Packing ${GRAB_ZIP}"
        VERBATIM)
    add_custom_target(dist DEPENDS "${GRAB_ZIP}")

    if(GRAB_ISCC)
        add_custom_command(TARGET dist POST_BUILD
            COMMAND "${GRAB_ISCC}" /Q "${CMAKE_BINARY_DIR}/installer/grab.iss"
            COMMENT "Building the Inno Setup installer into ${GRAB_DIST_DIR}"
            VERBATIM)
    else()
        add_custom_command(TARGET dist POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E echo
                    "dist: Inno Setup (ISCC.exe) not found, installer skipped; zip written to ${GRAB_DIST_DIR}"
            VERBATIM)
    endif()
    endif() # GRAB_BUILD_GUI
endif()

# The programs a release ships next to grab.exe. `grab update` completes a portable folder
# that lacks one (a v0.2.0 updater only extracted grab.exe).
set(GRAB_RELEASE_PROGRAMS grab.exe)
if(WIN32 AND GRAB_BUILD_GUI)
    list(APPEND GRAB_RELEASE_PROGRAMS grab-gui.exe)
endif()
list(JOIN GRAB_RELEASE_PROGRAMS "," GRAB_RELEASE_PROGRAMS_CSV)
set_property(SOURCE src/update.cpp APPEND PROPERTY
    COMPILE_DEFINITIONS "GRAB_RELEASE_PROGRAMS=\"${GRAB_RELEASE_PROGRAMS_CSV}\"")

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
if(GRAB_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
    # tools/dropper: a drag source driven by SendInput, for the window's drop tests (UPLOADS.md
    # chunk 4). Not shipped.
    if(WIN32 AND (MSVC OR CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC"))
        add_executable(dropper tools/dropper/dropper.cpp)
        target_compile_definitions(dropper PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
        target_compile_options(dropper PRIVATE /W4 /permissive- /utf-8 /EHsc)
        target_link_libraries(dropper PRIVATE ole32 shell32 shlwapi user32 uuid)
    endif()
endif()
