#pragma once
// Loot Compare - what to do when our code (or a host call it makes) fails.
//
// POEFixer runs every plugin call inside __try / __except and turns a faulting plugin off ("crashed"), but keeps
// no reason on disk. Guarded() writes the reason to logs\lootcompare.log first:
//   - a C++ exception: logged once per message, and the frame goes on (nothing is turned off);
//   - a fault (access violation and the like): the step it happened in (LC_STEP), the code and the module + offset
//     of the address, then the host's own handling goes on as before.

#include <functional>

namespace lc {

extern thread_local const char* g_step;   // the step running now on this thread, for the fault line

// false when body threw (it was logged; the caller puts ImGui's stack back).
bool Guarded(const char* where, const std::function<void()>& body);

}  // namespace lc

#define LC_STEP(name) (::lc::g_step = (name))
