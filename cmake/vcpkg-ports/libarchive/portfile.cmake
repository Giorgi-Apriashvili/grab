# grab's copy of vcpkg's libarchive port (microsoft/vcpkg ports/libarchive at version 3.8.9, git tree
# 26be61e7e1562bf0800d96b5652abf088cf9a671), at 3.8.11, libarchive's latest release. grab reads zip
# and 7z with it (src/unpack.cpp; RAR goes to UnRAR, cmake/vcpkg-ports/unrar) and writes every file
# itself. libarchive's own code is as released: no patch of grab's touches it. grab's changes:
# - the version (vcpkg.json) and SHA512 below. To bump: change the version, download
#   https://github.com/libarchive/libarchive/archive/v<version>.tar.gz and put its SHA-512 here; check
#   that the build patches still apply and that grab's flip tests (tests/test_unpack.cpp) still fail.
# - features: liblzma only (7z's LZMA and LZMA2), with zlib always (zip's and 7z's deflate). No
#   OpenSSL, bzip2, lz4, zstd, lzo or xar, and nothing else found by itself: each is turned off below.
# - fix-deps.patch: vcpkg's, its hunks moved to where 3.8.11's CMakeLists.txt has the same lines.
vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO libarchive/libarchive
    REF "v${VERSION}"
    SHA512 6dba1d8899865304dc848b1ed43cfd2ee0d546084e6bb9ab1d6f693b048e54886e7323e92f19e164ef183afc785f7696c4010b81e63fe951ea9f07a267079d2f
    HEAD_REF master
    PATCHES
        fix-buildsystem.patch
        fix-deps.patch
)

vcpkg_check_features(OUT_FEATURE_OPTIONS FEATURE_OPTIONS
    FEATURES
        lzma    ENABLE_LZMA
        lzma    CMAKE_REQUIRE_FIND_PACKAGE_LibLZMA
)
# No crypto library: no OpenSSL, mbed TLS, Nettle or libmd. Windows' CNG (bcrypt) does what
# libarchive needs, and archive_random.c and archive_util.c always call it on Windows (vcpkg's port:
# https://github.com/libarchive/libarchive/issues/3375).
set(WRAPPER_ENABLE_OPENSSL OFF)
list(APPEND FEATURE_OPTIONS
    -DLIBMD_FOUND=FALSE
    -DENABLE_OPENSSL=OFF
)
if(VCPKG_TARGET_IS_WINDOWS)
    set(ENABLE_CNG ON)
else()
    set(ENABLE_CNG OFF)
endif()

vcpkg_cmake_configure(
    SOURCE_PATH "${SOURCE_PATH}"
    OPTIONS
        ${FEATURE_OPTIONS}
        -DENABLE_ZLIB=ON
        -DZLIB_WINAPI=OFF
        -DENABLE_BZip2=OFF
        -DENABLE_LZ4=OFF
        -DENABLE_LZO=OFF
        -DENABLE_ZSTD=OFF
        -DENABLE_LIBXML2=OFF
        -DENABLE_BSDXML=OFF
        -DENABLE_WIN32_XMLLITE=OFF
        -DENABLE_PCREPOSIX=OFF
        -DENABLE_PCRE2POSIX=OFF
        -DPOSIX_REGEX_LIB=NONE
        -DENABLE_MBEDTLS=OFF
        -DENABLE_NETTLE=OFF
        -DENABLE_EXPAT=OFF
        -DENABLE_LIBGCC=OFF
        -DENABLE_CNG=${ENABLE_CNG}
        -DENABLE_UNZIP=OFF
        -DENABLE_TAR=OFF
        -DENABLE_CPIO=OFF
        -DENABLE_CAT=OFF
        -DENABLE_XATTR=OFF
        -DENABLE_ACL=OFF
        -DENABLE_ICONV=OFF
        -DENABLE_LIBB2=OFF
        -DENABLE_TEST=OFF
        -DENABLE_WERROR=OFF
    MAYBE_UNUSED_VARIABLES
        CMAKE_REQUIRE_FIND_PACKAGE_LibLZMA
        ZLIB_WINAPI
)

vcpkg_cmake_install()

vcpkg_fixup_pkgconfig()

vcpkg_copy_pdbs()

configure_file("${CMAKE_CURRENT_LIST_DIR}/vcpkg-cmake-wrapper.cmake.in" "${CURRENT_PACKAGES_DIR}/share/${PORT}/vcpkg-cmake-wrapper.cmake" @ONLY)

file(REMOVE_RECURSE
      "${CURRENT_PACKAGES_DIR}/debug/include"
      "${CURRENT_PACKAGES_DIR}/debug/share"
      "${CURRENT_PACKAGES_DIR}/share/man"
)

foreach(header "include/archive.h" "include/archive_entry.h")
    vcpkg_replace_string("${CURRENT_PACKAGES_DIR}/${header}" "(!defined LIBARCHIVE_STATIC)" "0")
endforeach()

file(INSTALL "${CURRENT_PORT_DIR}/usage" DESTINATION "${CURRENT_PACKAGES_DIR}/share/${PORT}")
vcpkg_install_copyright(FILE_LIST
    "${SOURCE_PATH}/COPYING"
    "${SOURCE_PATH}/libarchive/archive_blake2.h"
)
