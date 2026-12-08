#pragma once

// The calls that can change the PC's power state, and the two questions to Windows that the choices
// need (AFTER-DOWNLOAD.md 3.13, 3.18). Defined in src/power_act.cpp, which grab.exe and grab-gui.exe
// compile and grab_core doesn't: grab_tests can't link a call to these, and the `power-guard` test
// fails when any other file under src/ or tests/ names a call that could act.

#include "power.hpp"
#include "queue_end.hpp"

#include <string>

namespace grab::power {

// What this PC can do now: its sleep and hibernate states, the account's right, and whether someone
// else is signed in. Debug builds: GRAB_TEST_POWER_CAPS's (test_caps) when it is set.
[[nodiscard]] Caps ask();
// Whether someone else is signed in now (another session with a user, active or disconnected): Shut
// down is refused then. Debug builds: GRAB_TEST_POWER_CAPS's "others" when it is set.
[[nodiscard]] bool others_signed_in();

struct Acted {
    bool done = false;   // the PC did it (after a sleep or a hibernate: it has woken up since)
    bool seam = false;   // nothing was done but a line written: a debug build, or GRAB_NO_POWER (way())
    std::string refused; // Windows refused it: why
};
// Sleep (returns once the PC wakes), Hibernate (the same) or Shut down (Windows then ends the session
// with every program's say: an app with unsaved work holds it, one that stopped answering is ended),
// with a planned reason; Close grab and Do nothing aren't acts. By way(): a debug build writes the
// test line to GRAB_TEST_POWER's file (else a grab.log line) and returns; GRAB_NO_POWER makes any build
// write a grab.log line and return. Call it off the UI thread: Windows tells every window the PC is
// going to sleep, and grab's must be free to answer.
[[nodiscard]] Acted act(queue_end::Action a);

} // namespace grab::power
