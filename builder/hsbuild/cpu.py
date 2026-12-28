"""Does this PC's processor have FMA3? The game's Windows and Linux program needs it (port/ext/hs_cpu_check.c asks again at its start)."""
import os, subprocess, tempfile

NEEDS = ("The game needs a processor with FMA3: Intel Core 4th generation (Haswell, 2013) or newer, or any AMD Ryzen. "
         "Intel's 3rd generation and older cannot run it, nor can many Pentium and Celeron models, even newer ones.")

_ASK = """#include <cpuid.h>
int main(void) { unsigned a, b, c, d; return __get_cpuid(1, &a, &b, &c, &d) ? (c >> 12 & 1 ? 10 : 11) : 11; }
"""


def has_fma3():
    """True, False, or None when it cannot be told (then nothing is stopped: the game itself says it at its start)."""
    try:
        if os.name != "nt":
            with open("/proc/cpuinfo", encoding="utf-8", errors="replace") as f:
                flags = next((ln.split(":", 1)[1].split() for ln in f if ln.startswith("flags")), None)
            return None if flags is None else "fma" in flags
        import ctypes
        if ctypes.windll.kernel32.IsProcessorFeaturePresent(40):        # AVX2: every such processor has FMA3
            return True
        from .compile import _tool                                      # Windows has no question for FMA3 itself: ask the processor
        cc = os.path.join(_tool("llvm-mingw-*") or "", "bin", "x86_64-w64-mingw32-clang.exe")
        if not os.path.isfile(cc):
            return None
        with tempfile.TemporaryDirectory() as d:
            c, exe = os.path.join(d, "ask.c"), os.path.join(d, "ask.exe")
            with open(c, "w", encoding="utf-8") as f:
                f.write(_ASK)
            subprocess.run([cc, "-O1", "-o", exe, c], check=True, capture_output=True, timeout=60)
            return {10: True, 11: False}.get(subprocess.run([exe], timeout=20).returncode)
    except Exception:
        return None
