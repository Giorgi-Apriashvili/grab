# UnRAR's library as a static library, for grab's unrar port (portfile.cmake): the sources and the
# defines of RARLAB's own DLL project, UnRARDll.vcxproj (Release|x64), without its .def file and
# its version resource. RARDLL gives the unrar.dll API (dll.hpp), SILENT a build that never prints
# or asks, UNRAR the extracting side only. Files the list doesn't name (unpack15.cpp, crypt1.cpp,
# uisilent.cpp, ...) are #included by the ones it does. rarpch.cpp, which only makes the project's
# precompiled header, is left out. The C runtime (/MT, /MTd) and the rest of the flags come from
# vcpkg's triplet.
cmake_minimum_required(VERSION 3.28)
project(unrar LANGUAGES CXX)

add_library(unrar STATIC
    archive.cpp arcread.cpp blake2s.cpp cmddata.cpp consio.cpp crc.cpp crypt.cpp dll.cpp encname.cpp
    errhnd.cpp extinfo.cpp extract.cpp filcreat.cpp file.cpp filefn.cpp filestr.cpp find.cpp getbits.cpp
    global.cpp hash.cpp headers.cpp isnt.cpp largepage.cpp match.cpp motw.cpp options.cpp pathfn.cpp
    qopen.cpp rar.cpp rarvm.cpp rawread.cpp rdwrfn.cpp rijndael.cpp rs.cpp rs16.cpp scantree.cpp
    secpassword.cpp sha1.cpp sha256.cpp smallfn.cpp strfn.cpp strlist.cpp system.cpp threadpool.cpp
    timefn.cpp ui.cpp unicode.cpp unpack.cpp volume.cpp)
target_compile_definitions(unrar PRIVATE RARDLL UNRAR SILENT)
# As the DLL project: its two warnings off (4007: main's calling convention; 4996: the CRT's
# "unsafe" functions).
target_compile_options(unrar PRIVATE /wd4007 /wd4996)

install(TARGETS unrar ARCHIVE DESTINATION lib)
