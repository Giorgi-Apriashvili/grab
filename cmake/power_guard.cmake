# power-guard (AFTER-DOWNLOAD.md 3.18): fails when any file under src/, tests/ or tools/ other than
# src/power_act.cpp names a call that could put this PC to sleep, hibernate it, shut it down, sign
# someone out or lock it, and when any file under tests/ names the act's file itself (grab_tests must
# never compile it). src/power_act.cpp is compiled into grab.exe and grab-gui.exe only, never into
# grab_core or grab_tests; this test makes sure no other file reaches the same calls (user32's
# ExitWindowsEx links into every program, so keeping the act in one file is a habit unless something
# checks it). It builds nothing:
#   cmake -DROOT=<source folder> -P cmake/power_guard.cmake
# Names are matched as text, in any case, in every file (text or binary), comments included; the
# shorter names cover their forms (ExitWindows the Ex call and the macro, SetSystemPowerState the
# kernel32 and Nt/Zw calls, ShutdownSystem Nt/Zw and WTS). This file lives outside src/ and tests/
# because it names them itself.
#
# Its own test (power-guard-catches, also in CI): -DSELF_TEST=ON -DWORK=<a build folder> writes a tree
# under WORK whose src/x.cpp names every entry of the list below and whose src/power_act.cpp does too,
# runs the same scan on it, and fails unless each name was caught once and power_act.cpp was skipped.

set(names SetSuspendState ExitWindows InitiateShutdown InitiateSystemShutdown ShutdownSystem
          SetSystemPowerState InitiatePowerAction WTSLogoffSession WTSDisconnectSession LockWorkStation
          shutdown.exe powrprof)
# The act's file: named by no file under tests/.
set(act_file power_act)

# One regular expression for a name, each letter matching either case ("[sS][eE]...").
function(any_case name out)
    set(pattern "")
    string(LENGTH "${name}" n)
    math(EXPR last "${n} - 1")
    foreach(i RANGE ${last})
        string(SUBSTRING "${name}" ${i} 1 c)
        string(TOLOWER "${c}" lower)
        string(TOUPPER "${c}" upper)
        if(c STREQUAL ".")
            string(APPEND pattern "\\.")
        elseif(NOT lower STREQUAL upper)
            string(APPEND pattern "[${lower}${upper}]")
        else()
            string(APPEND pattern "${c}")
        endif()
    endforeach()
    set(${out} "${pattern}" PARENT_SCOPE)
endfunction()

set(alternatives "")
foreach(name IN LISTS names)
    any_case("${name}" pattern)
    list(APPEND alternatives "${pattern}")
endforeach()
list(JOIN alternatives "|" regex)
any_case("${act_file}" act_regex)

# The lines under `root` that break the rules, into `out_found` (a count), each said as it is found;
# `out_count` the files read; `out_skipped` whether src/power_act.cpp was there and left out.
function(scan root out_found out_count out_skipped)
    set(allowed "${root}/src/power_act.cpp")
    file(GLOB_RECURSE files LIST_DIRECTORIES false "${root}/src/*" "${root}/tests/*" "${root}/tools/*")
    list(LENGTH files count)
    set(found 0)
    set(skipped OFF)
    foreach(f IN LISTS files)
        if(f STREQUAL allowed)
            set(skipped ON)
            continue()
        endif()
        file(RELATIVE_PATH rel "${root}" "${f}")
        # file(STRINGS) reads text and binary files alike (a binary one as its runs of printable bytes).
        file(STRINGS "${f}" hits REGEX "(${regex})")
        if(rel MATCHES "^tests/")
            file(STRINGS "${f}" act_hits REGEX "${act_regex}")
            list(APPEND hits ${act_hits})
        endif()
        foreach(line IN LISTS hits)
            string(STRIP "${line}" line)
            message(STATUS "power-guard: ${rel}: ${line}")
            math(EXPR found "${found} + 1")
        endforeach()
    endforeach()
    set(${out_found} ${found} PARENT_SCOPE)
    set(${out_count} ${count} PARENT_SCOPE)
    set(${out_skipped} ${skipped} PARENT_SCOPE)
endfunction()

if(SELF_TEST)
    if(NOT DEFINED WORK)
        message(FATAL_ERROR "power-guard: give -DWORK=<a build folder> with -DSELF_TEST=ON")
    endif()
    get_filename_component(tree "${WORK}/power_guard_self_test" ABSOLUTE)
    file(REMOVE_RECURSE "${tree}")
    # One line per name (a planted call), and tests/ naming the act's file once: every one must be caught.
    list(JOIN names ";\n" planted)
    file(WRITE "${tree}/src/x.cpp" "${planted};\n")
    file(WRITE "${tree}/src/power_act.cpp" "${planted};\n")
    file(WRITE "${tree}/tests/y.cmake" "add_executable(t ../src/${act_file}.cpp)\n")
    file(WRITE "${tree}/tools/z.cpp" "// nothing to find\n")
    scan("${tree}" found count skipped)
    file(REMOVE_RECURSE "${tree}")
    list(LENGTH names want)
    math(EXPR want "${want} + 1")
    if(NOT found EQUAL want OR NOT skipped OR NOT count EQUAL 4)
        message(FATAL_ERROR "power-guard: its own test caught ${found} of ${want} planted lines in ${count} files "
                            "(power_act.cpp skipped: ${skipped})")
    endif()
    message(STATUS "power-guard: its own test caught all ${want} planted lines and skipped power_act.cpp")
    return()
endif()

if(NOT DEFINED ROOT)
    message(FATAL_ERROR "power-guard: give -DROOT=<the source folder>")
endif()
get_filename_component(root "${ROOT}" ABSOLUTE)
scan("${root}" found count skipped)
if(count EQUAL 0)
    message(FATAL_ERROR "power-guard: no files under ${root}/src, ${root}/tests or ${root}/tools")
endif()
if(found GREATER 0)
    message(FATAL_ERROR "power-guard: ${found} line(s) outside src/power_act.cpp name a call that could put the PC to "
                        "sleep or shut it down, or tests/ names the act's file (AFTER-DOWNLOAD.md 3.18). Keep such "
                        "calls in src/power_act.cpp, and that file out of grab_tests.")
endif()
if(NOT skipped)
    message(FATAL_ERROR "power-guard: ${root}/src/power_act.cpp is missing")
endif()
message(STATUS "power-guard: ${count} files under src/, tests/ and tools/ read; only src/power_act.cpp names the power calls")
