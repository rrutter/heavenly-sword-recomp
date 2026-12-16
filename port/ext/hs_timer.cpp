// 1 ms Windows timer resolution for the whole run.
//
// The SPURS coordinator (cellSpurs.c spurs_kernel_thread) waits on a 1 ms
// condition-variable timeout between admission passes, and many guest waits
// are short sleeps. At the default ~15.6 ms system timer granularity each of
// those becomes ~15.6 ms: Heavenly Sword's gameplay frame pushes one SPURS job
// at a time and waits for it, ~1,150 times per frame, so the first gameplay
// frame took minutes. Upstream's own runner (runtime/ppu/tests/boot_main.cpp)
// sets this; the template's main.cpp does not.
#include "port_extension.h"
#ifdef _WIN32
#include <windows.h>
#include <timeapi.h>
#pragma comment(lib, "winmm.lib")

namespace {
void on_prepare(const char*) { timeBeginPeriod(1); }
void on_stop() { timeEndPeriod(1); }
const int g_registered = [] {
    PortExtensionCallbacks c{};
    c.prepare = on_prepare;
    c.stop = on_stop;
    return port_extension_register(&c);
}();
}  // namespace
#endif
