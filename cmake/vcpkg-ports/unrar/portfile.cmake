# grab's copy of vcpkg's unrar port (microsoft/vcpkg ports/unrar at version 7.3.1, from the baseline
# in vcpkg-configuration.json), made static: vcpkg's builds only unrar.dll, with UnRAR's own Visual
# Studio project (UnRARDll.vcxproj). grab reads RAR archives with it (src/unpack.cpp), RAR4 and RAR5
# in one part or several, and writes every file itself. grab's changes:
# - the version (vcpkg.json) and SHA512 below: unrarsrc 7.2.7 is UnRAR 7.23, RARLAB's latest stable
#   release (vcpkg's 7.3.1 is 7.30 beta 1). To bump: download
#   https://www.rarlab.com/rar/unrarsrc-<version>.tar.gz (rarlab.com/rar_add.htm links the newest,
#   which may be a beta: its version.hpp says so in RARVER_BETA), put its SHA-512 here, and compare
#   the source list in UnRARDll.vcxproj with CMakeLists.txt beside this file.
# - built by CMakeLists.txt beside this file instead of the .vcxproj: the same sources and defines as
#   the DLL project (RARDLL, UNRAR, SILENT), as a static library for the triplet's C runtime (/MT,
#   /MTd), without whole-program optimisation, so both MSVC and clang-cl's lld-link can link it.
#   UnRAR's own .cpp and .hpp files are as released.
# - dll.hpp is installed as unrar.h, as vcpkg's port and RARLAB's binary packages name it, and
#   unofficial-unrar-config.cmake gives a static target, unofficial::unrar::unrar.
# Two facts about UnRAR's code for grab's power rules (AFTER-DOWNLOAD.md 3.16, 3.18):
# - Wait() (system.cpp) calls SetThreadExecutionState(ES_SYSTEM_REQUIRED) on every block it reads or
#   writes, so a RAR unpack keeps Windows' idle timer from running out even with grab's Keep awake
#   switched off.
# - system.cpp's Shutdown() (ExitWindowsEx, SetSuspendState: rar's -ioff) is compiled in, but
#   nothing can call it in this build: its callers (main() and the large-page code) are left out.
#   Release links drop it; debug links (grab_tests.exe, and a debug grab.exe once it unpacks) keep
#   it, so they import both functions.
vcpkg_check_linkage(ONLY_STATIC_LIBRARY)

vcpkg_download_distfile(ARCHIVE
    URLS "https://www.rarlab.com/rar/unrarsrc-${VERSION}.tar.gz"
    FILENAME "unrarsrc-${VERSION}.tar.gz"
    SHA512 d0bd26a03eb2961a792fd2c8983abcce46cea22d66b2a190f5b0defa95c457aaf460ddfe17b3f83d48de90faf3f5126ebed4088172be6ec973099dfc5461fcb7
)
vcpkg_extract_source_archive(
    SOURCE_PATH
    ARCHIVE "${ARCHIVE}"
    SOURCE_BASE ${VERSION}
)

file(COPY "${CMAKE_CURRENT_LIST_DIR}/CMakeLists.txt" DESTINATION "${SOURCE_PATH}")
vcpkg_cmake_configure(SOURCE_PATH "${SOURCE_PATH}")
vcpkg_cmake_install()
vcpkg_copy_pdbs()

file(INSTALL "${SOURCE_PATH}/dll.hpp" DESTINATION "${CURRENT_PACKAGES_DIR}/include" RENAME unrar.h)
file(INSTALL "${CMAKE_CURRENT_LIST_DIR}/unofficial-unrar-config.cmake"
     DESTINATION "${CURRENT_PACKAGES_DIR}/share/unofficial-unrar")
file(INSTALL "${CMAKE_CURRENT_LIST_DIR}/usage" DESTINATION "${CURRENT_PACKAGES_DIR}/share/${PORT}")

# license.txt is UnRAR's licence; acknow.txt holds the notice of Intel's BSD-licensed CRC32 code
# (crc.cpp), which a binary must carry too.
vcpkg_install_copyright(FILE_LIST
    "${SOURCE_PATH}/license.txt"
    "${SOURCE_PATH}/acknow.txt"
)
