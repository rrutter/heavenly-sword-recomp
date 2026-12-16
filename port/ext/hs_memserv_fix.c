/* hs_memserv_fix.c -- run-time side of scripts/spu_memserv_fix.py.
 *
 * Called from the Havok collide SPU task (0x1A3AC) when a waiter wakes to an
 * empty, idle memserv slot after it has already asked for a refill. Returns 1
 * to ask again (the fix), 0 for the game's original behaviour
 * (HS_MEMSERV_FIX=0). Counts the re-asks and logs the first few and then every
 * 1000th, so a flight log shows whether (and how often) the race happened. */
#include <stdio.h>
#include <stdlib.h>

static int s_mode = -1;
static volatile long s_count;

int hs_memserv_resend(void *ctx)
{
    (void)ctx;
    if (s_mode < 0) {
        const char *e = getenv("HS_MEMSERV_FIX");
        s_mode = (e && e[0] == '0') ? 0 : 1;
        fprintf(stderr, "[memserv-fix] %s (HS_MEMSERV_FIX)\n", s_mode ? "on" : "OFF");
    }
    if (!s_mode)
        return 0;
    long n = __atomic_add_fetch(&s_count, 1, __ATOMIC_RELAXED);
    if (n <= 5 || n % 1000 == 0)
        fprintf(stderr, "[memserv-fix] re-asked for a refill (#%ld)\n", n);
    return 1;
}
