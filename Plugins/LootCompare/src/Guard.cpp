// Loot Compare - Guard: see Guard.h.

#include "Guard.h"
#include "Common.h"

#include <cstdio>
#include <cstring>
#include <mutex>
#include <set>
#include <string>

namespace lc {

thread_local const char* g_step = "";

namespace {

constexpr DWORD kCppException = 0xE06D7363;   // MSVC's code for a C++ throw: handled by the catch below

LONG FaultFilter(EXCEPTION_POINTERS* ep, const char* where) {
    const EXCEPTION_RECORD* r = ep ? ep->ExceptionRecord : nullptr;
    if (!r || r->ExceptionCode == kCppException) return EXCEPTION_CONTINUE_SEARCH;
    const auto addr = reinterpret_cast<uintptr_t>(r->ExceptionAddress);
    HMODULE mod = nullptr;
    char path[MAX_PATH] = "?";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(r->ExceptionAddress), &mod) && mod)
        GetModuleFileNameA(mod, path, MAX_PATH);
    const char* name = std::strrchr(path, '\\');
    name = name ? name + 1 : path;
    char access[64] = "";
    if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2)
        std::snprintf(access, sizeof(access), ", %s 0x%llX", r->ExceptionInformation[0] == 1 ? "writing" : "reading",
                      static_cast<unsigned long long>(r->ExceptionInformation[1]));
    char line[512];
    std::snprintf(line, sizeof(line), "FAULT in %s, step %s: code 0x%08lX at %s+0x%llX%s (POEFixer turns the plugin off)",
                  where, g_step ? g_step : "?", r->ExceptionCode, name,
                  static_cast<unsigned long long>(mod ? addr - reinterpret_cast<uintptr_t>(mod) : addr), access);
    Log().Write(line);
    return EXCEPTION_CONTINUE_SEARCH;   // the host's handler, as without us
}

// No C++ objects with destructors in this frame: __try needs that.
void CallWithFaultLog(const char* where, const std::function<void()>* body) {
    __try {
        (*body)();
    } __except (FaultFilter(GetExceptionInformation(), where)) {
    }
}

}  // namespace

bool Guarded(const char* where, const std::function<void()>& body) {
    try {
        CallWithFaultLog(where, &body);
        return true;
    } catch (const std::exception& e) {
        static std::mutex mx;
        static std::set<std::string> seen;
        const std::string line = std::string("error in ") + where + ", step " + (g_step ? g_step : "?") + ": " + e.what();
        std::lock_guard<std::mutex> lk(mx);
        if (seen.size() < 50 && seen.insert(line).second) Log().Write(line + " (logged once; the plugin goes on)");
    } catch (...) {
        static bool logged = false;
        if (!logged) Log().Write(std::string("unknown error in ") + where + ", step " + (g_step ? g_step : "?"));
        logged = true;
    }
    return false;
}

}  // namespace lc
