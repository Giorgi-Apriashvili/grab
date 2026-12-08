# gui-without-readers (AFTER-DOWNLOAD.md 3.4): fails when grab-gui.exe holds code of the unpacking
# readers. libarchive, UnRAR, liblzma and zlib's inflate are for the unpacking child in grab.exe
# alone; the window only starts it and reads its lines. They come into a program with
# src/unpack.cpp, and a static library's file comes in whole for any one of its functions: chunk 4b
# found about 150 KB of them in grab-gui.exe, brought by the names and the work folder's functions
# the window needs, which were in src/unpack_write.cpp beside run() (src/unpack_common.hpp says how
# it is kept apart now). It builds nothing:
#   cmake -DEXE=<grab-gui.exe> -P cmake/gui_without_readers.cmake
# It looks for strings only the readers' code holds (not their licences' texts, which Settings →
# About shows): libarchive's own error words, and zlib's inflate's version line. UnRAR comes in
# only with them (src/unpack.cpp calls both).

if(NOT EXE OR NOT EXISTS "${EXE}")
    message(FATAL_ERROR "gui-without-readers: no program to read: -DEXE=<grab-gui.exe> (got '${EXE}')")
endif()

set(marks
    "Fatal Internal Error in libarchive" # libarchive's archive_util.c, with any of its readers
    "invoked with archive structure in state" # libarchive's archive_check_magic.c
    " inflate 1\\.[0-9]" # zlib's inflate.c (inflate_copyright), which libarchive's zip reader needs
)
set(found "")
foreach(mark IN LISTS marks)
    file(STRINGS "${EXE}" hits REGEX "${mark}")
    if(hits)
        list(APPEND found "${mark}")
    endif()
endforeach()
if(found)
    list(JOIN found "; " said)
    message(FATAL_ERROR "gui-without-readers: ${EXE} holds code of the unpacking readers (${said}): "
                        "something the window links reaches src/unpack.cpp")
endif()
message(STATUS "gui-without-readers: ${EXE} holds none of the readers' code")
