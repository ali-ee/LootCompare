// Guard test: a C++ throw is logged and swallowed; a fault is logged, then left to an outer handler (the host's).
#include "../Plugins/LootCompare/src/Guard.h"
#include "../Plugins/LootCompare/src/Common.h"
#include <cstdio>
#include <stdexcept>
namespace lc { LogFile& Log() { static LogFile f; return f; } }
static int Outer(void (*fn)()) { __try { fn(); return 0; } __except (EXCEPTION_EXECUTE_HANDLER) { return 1; } }
static void Fault() {
    lc::Guarded("test", [] { LC_STEP("null write"); *static_cast<volatile int*>(nullptr) = 1; });
}
int main() {
    lc::Log().Open("out\\guard_test.log");
    const bool ok = lc::Guarded("test", [] { LC_STEP("throw"); throw std::runtime_error("boom"); });
    std::printf("throw swallowed: %s\n", ok ? "no" : "yes");
    std::printf("fault reached the outer handler: %s\n", Outer(&Fault) ? "yes" : "no");
    lc::Log().Close();
    return 0;
}
