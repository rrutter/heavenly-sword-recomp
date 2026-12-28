/* HS_SHOTLOG=1 (measures only, off by default; US edition's addresses): one line for every cannon shot in 5-1, whenever in the run it comes (flight
 * 266, 2026-12-27: cannon balls felt too fast, sideways and forward; no log could say how fast a ball was). Called once a pass by pace_pass's caller.
 * The follow camera (place 0x103CADE4) rides the ball: it jumps after it at the shot and jumps back when it is over; its way is the ball's way.
 * Main's pad record (hs_main_pad_obj): +4 buttons, tilt histories of 128 readings: +0x2BC x (left/right), +0x4BC z (up/down), +0x5BC g, newest at +0x6BC.
 *   held      seconds fire was down      follow   from the shot, real seconds until the camera jumped; length real / game seconds
 *   speed     units a GAME second over the last 0.1 game s, at 0.1 0.3 0.5 1 1.5 2 2.5 game s of the follow
 *   turned    all left/right and up/down turning of the way flown, degrees; most in any quarter game second, as degrees a game second
 *   tilt      x z g as main holds them: lowest / mean / highest over the follow      normal  passes in the follow at normal speed (slow motion lost) */
#pragma once
extern "C" { extern volatile uint32_t hs_main_pad_obj; volatile uint32_t hs_main_pad_obj = 0; extern volatile unsigned g_stats_turn; unsigned long long ps3_qpc_us(void); }
static void shot_pass()
{
    static const bool on = [] { const char* e = std::getenv("HS_SHOTLOG"); return e && *e == '1'; }();
    if (!on || !hs_main_pad_obj) return;
    auto rd = [](uint32_t a) { uint32_t v; std::memcpy(&v, vm_base + a, 4); return __builtin_bswap32(v); };
    auto rf = [&](uint32_t a) { const uint32_t v = rd(a); float x; std::memcpy(&x, &v, 4); return x; };
    auto rh = [](uint32_t a) { return (int)(vm_base[a] << 8 | vm_base[a + 1]); };
    constexpr uint32_t at = HS_PT(0x00F0B654u); if (at & 3) return;      // not placed in this edition
    const uint32_t slot = rd(at), clk = slot >= 0x10000u && slot < 0x40000000u ? rd(slot) : 0, pad = hs_main_pad_obj;
    if (clk < 0x10000u || clk >= 0x40000000u) return;
    struct P { double g, r; float c[3]; };
    static P way[1024]; static int n, no, open_; static bool was; static double down, up, rest_r; static float rest[3], last[3]; static int tl[3], th[3], normal, passes; static double ts[3]; static float fac_lo; static unsigned turn0;
    const unsigned long long gi = (unsigned long long)rd(clk + 0x30) << 32 | rd(clk + 0x34); double g; std::memcpy(&g, &gi, 8);
    const double r = ps3_qpc_us() * 1e-6; const float fac = rf(clk + 0x2C); const float c[3] = { rf(0x103CADE4u), rf(0x103CADE8u), rf(0x103CADECu) };
    const bool fire = (rd(pad + 4) & 0x8000) != 0;
    auto dist = [](const float* a, const float* b) { const float x = a[0] - b[0], y = a[1] - b[1], z = a[2] - b[2]; return sqrtf(x * x + y * y + z * z); };
    const float jump = dist(c, last); std::memcpy(last, c, sizeof c);
    auto close_ = [&](const char* why) {
        if (open_ == 0) return;
        const double held = (up > down ? up : r) - down; char l[1400]; int k = std::snprintf(l, sizeof l, "[shot] %d at %.2f s, turn %u: held %.2f s", no, down, turn0, held);
        if (n < 4) k += std::snprintf(l + k, sizeof l - (size_t)k, ", not followed (%s)", why);
        else {
            const double G = way[n - 1].g - way[0].g, R = way[n - 1].r - way[0].r; static const double at[7] = { .1, .3, .5, 1, 1.5, 2, 2.5 }; double d = 0, yaw = 0, pit = 0, my = 0, mp = 0;
            k += std::snprintf(l + k, sizeof l - (size_t)k, ", followed after %.2f s for %.2f s real, %.2f s game, %d passes, %d at normal speed; ended: %s%s | speed", way[0].r - down, R, G, passes, normal, why, up > down ? "" : ", fire still down");
            for (double a : at) { int i = 1; while (i < n && way[i].g - way[0].g < a) i++; if (i >= n) { k += std::snprintf(l + k, sizeof l - (size_t)k, " -"); continue; }
                int j = i - 1; while (j > 0 && way[i].g - way[j].g < .1) j--; double s = 0; for (int q = j; q < i; q++) s += dist(way[q].c, way[q + 1].c); const double dt = way[i].g - way[j].g; k += std::snprintf(l + k, sizeof l - (size_t)k, " %.0f", dt > 0 ? s / dt : 0.0); }
            double wy = 0, wp = 0, wt = 0; float a0 = 0, p0 = 0; bool have = false;      /* headings, from 0.2 game s on */
            for (int i = 1; i < n; i++) { const float x = way[i].c[0] - way[i - 1].c[0], y = way[i].c[1] - way[i - 1].c[1], z = way[i].c[2] - way[i - 1].c[2], h = sqrtf(x * x + z * z); d += sqrtf(h * h + y * y);
                if (way[i].g - way[0].g < .2 || h + fabsf(y) < .05f) continue; const float a = atan2f(x, -z) * 57.29578f, p = atan2f(y, h) * 57.29578f;
                if (have) { float da = a - a0; if (da > 180) da -= 360; if (da < -180) da += 360; const float dp = p - p0; yaw += fabsf(da); pit += fabsf(dp); wy += da; wp += dp; wt += way[i].g - way[i - 1].g;
                    if (wt >= .25) { if (fabs(wy / wt) > my) my = fabs(wy / wt); if (fabs(wp / wt) > mp) mp = fabs(wp / wt); wy = wp = wt = 0; } }
                a0 = a; p0 = p; have = true; }
            k += std::snprintf(l + k, sizeof l - (size_t)k, " | way %.0f, landed %+.0f side %+.0f up %.0f ahead | turned %.0f left/right (most %.0f a second), %.0f up/down (most %.0f)", d,
                way[n - 1].c[0] - way[0].c[0], way[n - 1].c[1] - way[0].c[1], way[0].c[2] - way[n - 1].c[2], yaw, my, pit, mp);
            k += std::snprintf(l + k, sizeof l - (size_t)k, " | tilt x %d/%.0f/%d z %d/%.0f/%d g %d/%.0f/%d | slowest factor %.3f", tl[0], ts[0] / passes, th[0], tl[1], ts[1] / passes, th[1], tl[2], ts[2] / passes, th[2], fac_lo);
        }
        std::fprintf(stderr, "%s\n", l); open_ = 0;
    };
    if (fire && !was) { close_("next shot"); if (no < 5000) { no++; open_ = 1; n = 0; down = r; up = 0; passes = normal = 0; fac_lo = 9; std::memcpy(rest, c, sizeof c); turn0 = g_stats_turn; for (int i = 0; i < 3; i++) { tl[i] = 1 << 30; th[i] = -1; ts[i] = 0; } } }
    if (!fire && was) up = r;
    was = fire;
    if (open_ == 0) return;
    if (open_ == 1) {                    /* waiting for the camera to jump after the ball */
        if (dist(c, rest) > 8.f && r - down < 1.9) open_ = 2;     /* away from its resting place, not one long step: on quick passes no step is 8 units (12-27: 47 followed balls missed) */
        else if (r - down > 2.0) { close_("the camera stayed"); return; }
        else return;
    } else if (jump > 25.f || (n > 3 && dist(c, rest) < 4.f)) { close_("the camera jumped back"); return; }
    if (n < 1024) { way[n].g = g; way[n].r = r; std::memcpy(way[n].c, c, sizeof c); n++; }
    passes++; if (fac > .9f) normal++; if (fac < fac_lo) fac_lo = fac;
    const uint32_t ix = (rd(pad + 0x6BC) & 127) * 2, axis[3] = { 0x2BC, 0x4BC, 0x5BC };
    for (int i = 0; i < 3; i++) { const int v = rh(pad + axis[i] + ix); if (v < tl[i]) tl[i] = v; if (v > th[i]) th[i] = v; ts[i] += v; }
    if (r - way[0].r > 15) close_("15 s");
}
