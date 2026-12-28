/* hs_cpu_check.c: a clear message on a processor without FMA3 (Windows and Linux; not in the PS5's program).
 *
 * The program is compiled with -mfma, so an FMA instruction can stand anywhere, in the constructors before main too. On
 * an older processor that is an illegal instruction: the game closes without a word. This file alone is compiled
 * without FMA and AVX (hs_spu_extra.cmake), and its check has the lowest free constructor number, so it runs before
 * every other piece of the port. FMA3 brings AVX, and AVX needs the system to keep the wide registers: asked as well.
 * SSE4.1, the program's other flag, is in every processor that has FMA3. AVX2 is asked for where it is used. */
#include <cpuid.h>
#include <stdio.h>
#include <stdlib.h>
#ifdef _WIN32
#include <windows.h>
#endif

static int hs_cpu_ok(void)
{
#ifdef HS_CPU_CHECK_PRETEND            /* tests only: nothing in the builder sets it */
    return 0;
#else
    unsigned a, b, c, d, lo, hi;
    if (!__get_cpuid(1, &a, &b, &c, &d)) return 0;
    if (!(c & (1u << 12)) || !(c & (1u << 27)) || !(c & (1u << 28))) return 0;   /* FMA3, OSXSAVE, AVX */
    __asm__ volatile ("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
    return (lo & 6) == 6;
#endif
}

__attribute__((constructor(101))) static void hs_cpu_check(void)
{
    static const char msg[] = "This processor cannot run Heavenly Sword: it lacks FMA3.\n\n"
        "The game needs an Intel Core of the 4th generation (Haswell, 2013) or newer, or any AMD Ryzen.\n";
    if (hs_cpu_ok()) return;
    fputs(msg, stderr); fflush(stderr);
#ifdef _WIN32
    MessageBoxA(NULL, msg, "Heavenly Sword", MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
#else
    { FILE* t = fopen("/dev/tty", "w"); if (t) { fputs(msg, t); fclose(t); } }   /* play.sh sends stderr to the log */
#endif
    _Exit(3);
}
