// Heavenly Sword's frame-rate lock, observed and (opt-in) lifted.
//
// The game's vblank handler (OPD 0xEC3690 -> func 0x779C04) counts a frame
// countdown down once per vblank and releases a frame at zero, then reloads it
// from a pacing mode word at [*TOC(-0x2AA0)] + 0x15C:
//   mode 0 / 2 -> countdown 1: a frame every vblank (60 Hz)
//   mode 3     -> countdown 2: a frame every second vblank (30 Hz)
//   mode 1     -> the handler does not pace
// (TOC r2 = 0x00F24328, so the pointer lives at 0x00F21888.)
// +0x160 is the REQUESTED mode: the per-frame update (0x77BBC0 / 0x77BCB4)
// copies it into +0x15C, and init (0x77D9D4 / 0x77DC64) sets both to 3. The
// same update computes the frame's time step (+0x17C) from the vblanks that
// elapsed, so the simulation is time-based: 60 Hz pacing keeps game speed.
//
//   HS_FPS_LOG=1  print each change of the pacing mode.
//   HS_FPS60=1    request mode 2 instead of 3: 60 Hz pacing.
//                 Whether game speed stays right depends on how the game steps
//                 its simulation -- check before relying on it.
#include "port_extension.h"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <chrono>
#include <thread>

extern "C" uint8_t* vm_base;

namespace {
constexpr uint32_t kTocSlot = 0x00F24328u - 0x2AA0u;
constexpr uint32_t kModeOff = 0x15Cu, kReqOff = 0x160u;

uint32_t be32(uint32_t ea) { uint32_t v; std::memcpy(&v, vm_base + ea, 4); return __builtin_bswap32(v); }
void put_be32(uint32_t ea, uint32_t v) { v = __builtin_bswap32(v); std::memcpy(vm_base + ea, &v, 4); }
bool plausible(uint32_t ea) { return ea >= 0x10000u && ea < 0x40000000u; }

int g_fps60 = -1, g_log = -1, g_slow_ms = 0;
uint32_t g_last_mode = 0xFFFFFFFFu;

void poll()
{
    if (g_fps60 < 0) {
        const char* a = std::getenv("HS_FPS60"); g_fps60 = a && *a == '1';
        const char* b = std::getenv("HS_FPS_LOG"); g_log = b && *b == '1';
        // HS_SLOW_MS=<n> (test only): sleep n ms on the frame-clock thread per
        // poll, holding the whole game back as a heavy frame would. Used to show
        // that Havok's per-task work grows as FPS falls (larger time steps).
        const char* c = std::getenv("HS_SLOW_MS"); g_slow_ms = c ? std::atoi(c) : 0;
    }
    if (g_slow_ms > 0) std::this_thread::sleep_for(std::chrono::milliseconds(g_slow_ms));
    if ((!g_fps60 && !g_log) || !vm_base) return;
    const uint32_t p = be32(kTocSlot);
    if (!plausible(p)) return;
    const uint32_t st = be32(p);
    if (!plausible(st)) return;
    const uint32_t mode = be32(st + kModeOff);
    if (mode != g_last_mode) {
        if (g_log) fprintf(stderr, "[hs_fps] pacing mode %u -> %u (struct 0x%08X)\n", g_last_mode, mode, st);
        g_last_mode = mode;
    }
    if (g_fps60) {
        if (be32(st + kReqOff) == 3) put_be32(st + kReqOff, 2);
        if (mode == 3) put_be32(st + kModeOff, 2);
    }
}

const int g_registered = [] {
    PortExtensionCallbacks c{};
    c.frame_poll = poll;
    return port_extension_register(&c);
}();
}  // namespace
