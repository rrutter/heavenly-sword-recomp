// The game's unaligned vector memcpy, guest func_00B37824(r3 = dst, r4 = src, r5 = n),
// done by the host's memcpy.
//
// The lifted routine (about 490 call sites, mostly Havok; about 3,300 calls and 0.8 MB a
// frame in the 2-2 fight, 1.2 to 1.4% of the main thread's samples on the PC after the
// vector lifting fix) copies forward: up to 15 single bytes until dst is 16-aligned, whole
// 16-byte blocks, up to 15 single bytes. Each byte of the head and tail is a store out of
// a vector register held in memory, with its loop counter in memory too.
//
// A call takes the native route only when its three registers are plain 32-bit values and
// the two ranges are apart, with 32 bytes of margin on both sides, so that no aligned
// 16-byte block the routine loads around the source can hold a byte it also writes. Any
// other call (overlapping or adjacent ranges, high bits set) runs the lifted routine.
//
// HS_VCOPY=1  the whole call natively. The bytes go through memcpy; everything else the
//             routine leaves behind is computed the way the routine computes it, with its
//             four loops replaced by their end values: r0, r3, r4, r5, r8, r9, r10, r11,
//             CR0, CTR and vr0, vr1, vr12, vr13 (the last blocks it loaded and permuted).
//             The guest state after the call is the lifted routine's, bit for bit.
// HS_VCOPY=3  only the bulk natively, for copies of 48 bytes and more: the first
//             K = (n - 32) & ~15 bytes through memcpy, then the lifted routine on the rest
//             (dst + K, src + K, n - K: same alignment, same head and tail, same path, and
//             every pointer it leaves is the absolute end address). What the full run
//             leaves that the short run cannot know is put back: r4 (minus K), r5 (plus
//             K / 16), r10 on the unaligned-source path (minus K), r11 (minus K) and vr1
//             (the first aligned source block) on the aligned path.
// HS_VCOPY=2 / 4  check of 1 / 3: every native-route call runs both ways; the destination
//             bytes and the register state (everything in the context up to the program
//             counter) are compared, and the lifted result is the one kept.
// HS_VCOPY=0 or unset: the lifted routine, untouched (the default until flown).
// HS_VCOPY_CENSUS=1: sizes and alignments of the calls.
// With a check mode or the census, one report every 10 s:
//   [vcopy] mode M: calls, native calls, bytes, native bytes; MISMATCHES n
//
// The wrapper comes from scripts/hook_lifted.py --override 0x00B37824 (hs_override in
// hs_lua_longjmp.cpp hands the call here). XER[SO], which the routine's compares copy into
// CR0, is constant 0 in this image (ppu_recomp.h: PPU_SO_LIVE not defined).
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#include "ppu_context.h"
#include "ppu_vmx.h"

extern "C" uint8_t* vm_base;
// The memcpy below writes guest memory without asking the store tables, so the software
// write watch (ps3recomp runtime/memory/vm_swatch.h) is told after each one. One load and
// a branch while the watch is off.
extern "C" void vm_swatch_note(uint32_t ea, uint32_t len);

namespace {
int env_int(const char* name, int dflt) { const char* e = std::getenv(name); return e && *e ? std::atoi(e) : dflt; }
// read at the first call, not at load: the PS5 title sets its defaults (setenv) after static initialisation
int mode() { static const int m = env_int("HS_VCOPY", 0); return m; }
int census() { static const int c = env_int("HS_VCOPY_CENSUS", 0); return c; }

std::atomic<unsigned long long> g_calls, g_native, g_bytes, g_native_bytes, g_bad;
std::atomic<long long> g_next_ms{0};
constexpr int kBuckets = 10;          // n: 0, 1-15, 16-31, 32-47, 48-63, 64-127, 128-255, 256-1023, 1024-4095, 4096+
std::atomic<unsigned long long> g_hist[kBuckets], g_hist_bytes[kBuckets], g_dst_unal, g_src_unal, g_rel_unal, g_refused;

long long now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
int bucket(uint64_t n) {
    if (n == 0) return 0;
    if (n < 16) return 1;
    if (n < 32) return 2;
    if (n < 48) return 3;
    if (n < 64) return 4;
    if (n < 128) return 5;
    if (n < 256) return 6;
    if (n < 1024) return 7;
    if (n < 4096) return 8;
    return 9;
}
void report() {
    const long long t = now_ms();
    long long due = g_next_ms.load(std::memory_order_relaxed);
    if (t < due || !g_next_ms.compare_exchange_strong(due, t + 10000)) return;
    std::fprintf(stderr, "[vcopy] mode %d: calls %llu, native %llu, bytes %llu, native bytes %llu; MISMATCHES %llu\n", mode(),
                 g_calls.load(), g_native.load(), g_bytes.load(), g_native_bytes.load(), g_bad.load());
    if (census()) {
        static const char* const names[kBuckets] = {"0", "1-15", "16-31", "32-47", "48-63", "64-127", "128-255", "256-1023", "1024-4095", "4096+"};
        char line[640]; int n = 0;
        for (int i = 0; i < kBuckets; i++)
            n += std::snprintf(line + n, sizeof line - n, " %s: %llu (%llu B)", names[i], g_hist[i].load(), g_hist_bytes[i].load());
        std::fprintf(stderr, "[vcopy] sizes:%s\n[vcopy] dst unaligned %llu, src unaligned %llu, src unaligned after the head %llu, refused (near or high bits) %llu\n",
                     line, g_dst_unal.load(), g_src_unal.load(), g_rel_unal.load(), g_refused.load());
    }
}

// the native route: registers are plain 32-bit values and the ranges are at least 32 bytes apart
inline bool eligible(uint64_t d, uint64_t s, uint64_t n) {
    if ((d | s | n) >> 32) return false;
    if (d + n + 32 > 0x100000000ull || s + n + 32 > 0x100000000ull || s < 32 || d < 32) return false;
    return d + n + 32 <= s || s + n + 32 <= d;
}

inline void ld16(uint8_t* v, uint64_t ea) { std::memcpy(v, vm_base + (ea & ~15ull), 16); }

// HS_VCOPY=1: the routine's control flow, its loops replaced by their end values. The labels
// are the guest addresses of the lifted code (func_00B37824 in ppu_recomp_005.cpp).
inline void native_full(ppu_context* ctx, uint64_t d, uint64_t s, uint64_t n) {
    alignas(16) uint8_t v0[16], v1[16], v12[16], v13[16], prev[16];
    uint64_t r0, r3, r4 = s, r9, r10, r11, ctr = ctx->ctr;
    uint32_t cr0;
    uint64_t h = (0 - d) & 15;                 // bytes until dst is 16-aligned ...
    if (!(h < n)) h = n;                       // ... or all of a copy that ends before that
    ld16(v1, s);
    vmx_lvsr(v13, d);
    vmx_lvsl(v12, s);
    std::memcpy(v0, v1, 16);
    if (s & 15) {                              // the first 16 source bytes, from one or two aligned blocks
        r4 = s + 16;
        if ((s & 15) + h > 16) ld16(v0, r4);
        vmx_vperm(v0, v1, v0, v12);
    }
    vmx_vperm(v0, v0, v0, v13);                // 00B37874: rotated to dst's alignment for the head's byte stores
    if (h) ctr = 0;                            // 00B37984: the head loop
    const uint64_t m = n - h, t = m & 15, B = m >> 4;      // 00B37880: tail bytes, whole blocks
    r10 = s + h;
    r3 = d + h;
    if (((s + h) & 15) == 0) {                 // source 16-aligned from here on
        r11 = h + d;
        if (B) {                               // 00B378C4: B blocks
            r10 += 16 * B; r3 += 16 * B;
            ld16(v0, r10 - 16);
            r0 = r10; r9 = r3; ctr = 0;
        } else {
            r0 = m; r9 = 0x100000000ull; ctr = 0x100000000ull;    // CTR = (uint32)(B - 1) + 1
        }
        cr0 = t ? 4u : 2u;                     // 00B378E0
        if (t) { ld16(v0, r10); r0 = t; r9 = t; ctr = 0; }       // 00B37904: the tail loop
    } else {                                   // 00B37920: every block comes out of two aligned ones
        vmx_lvsl(v12, r10);
        ld16(v13, r10);
        r11 = r10 + 16;
        r0 = r10 + 16;
        r9 = r10 & 15;
        if (B) {                               // 00B379C4: B blocks; the last iteration's values
            const uint64_t last = (r11 + 16 * (B - 1)) & ~15ull;
            ld16(prev, last - 16);
            ld16(v0, last);
            vmx_vperm(v1, prev, v0, v12);
            std::memcpy(v13, v0, 16);
            r11 += 16 * B; r3 += 16 * B;
            r0 = r11; r9 = r3; ctr = 0;
        }
        cr0 = 2u;                              // 00B37938
        if (t) {
            r0 = (r11 & 15) + t;
            cr0 = r0 < 16 ? 8u : r0 > 16 ? 4u : 2u;
            std::memcpy(v0, v13, 16);
            if (r0 > 16) ld16(v0, r11);        // 00B379AC
            vmx_vperm(v0, v13, v0, v12);       // 00B37954
            r0 = t; r9 = t; ctr = 0;           // 00B37970: the tail loop
        }
    }
    std::memcpy(vm_base + d, vm_base + s, n);
    vm_swatch_note((uint32_t)d, (uint32_t)n);
    ctx->gpr[0] = r0; ctx->gpr[3] = r3; ctx->gpr[4] = r4; ctx->gpr[5] = B; ctx->gpr[8] = t;
    ctx->gpr[9] = r9; ctx->gpr[10] = r10; ctx->gpr[11] = r11;
    ctx->cr = (ctx->cr & ~0xFu) | cr0;
    ctx->ctr = ctr;
    std::memcpy(&ctx->vr[0], v0, 16); std::memcpy(&ctx->vr[1], v1, 16);
    std::memcpy(&ctx->vr[12], v12, 16); std::memcpy(&ctx->vr[13], v13, 16);
}

// HS_VCOPY=3: n >= 48
inline void native_bulk(ppu_context* ctx, void (*body)(ppu_context*), uint64_t d, uint64_t s, uint64_t n) {
    const uint64_t K = (n - 32) & ~15ull;
    uint8_t first[16];
    ld16(first, s);                                           // the routine's first load
    std::memcpy(vm_base + d, vm_base + s, K);
    vm_swatch_note((uint32_t)d, (uint32_t)K);
    ctx->gpr[3] = d + K; ctx->gpr[4] = s + K; ctx->gpr[5] = n - K;
    body(ctx);
    const uint64_t head = (0 - d) & 15;                       // n >= 48: the head is never cut short
    ctx->gpr[4] -= K;
    ctx->gpr[5] += K >> 4;
    if ((s + head) & 15) {
        ctx->gpr[10] -= K;
    } else {
        ctx->gpr[11] -= K;
        std::memcpy(&ctx->vr[1], first, 16);
    }
}

inline void run_native(int m, ppu_context* ctx, void (*body)(ppu_context*), uint64_t d, uint64_t s, uint64_t n) {
    if (m <= 2) native_full(ctx, d, s, n);
    else native_bulk(ctx, body, d, s, n);
}

void check(int m, ppu_context* ctx, void (*body)(ppu_context*), uint64_t d, uint64_t s, uint64_t n) {
    static thread_local std::vector<uint8_t> before, after;
    static thread_local ppu_context c0, cn;
    const size_t regs = offsetof(ppu_context, cia);          // the registers; the rest of the context is not the routine's
    before.assign(vm_base + d, vm_base + d + n);
    std::memcpy((void*)&c0, (const void*)ctx, regs);
    run_native(m, ctx, body, d, s, n);
    std::memcpy((void*)&cn, (const void*)ctx, regs);
    after.assign(vm_base + d, vm_base + d + n);
    if (n) { std::memcpy(vm_base + d, before.data(), n); vm_swatch_note((uint32_t)d, (uint32_t)n); }
    std::memcpy((void*)ctx, (const void*)&c0, regs);
    body(ctx);
    const bool mem_bad = n && std::memcmp(vm_base + d, after.data(), n) != 0;
    const bool reg_bad = std::memcmp((const void*)ctx, (const void*)&cn, regs) != 0;
    if (mem_bad || reg_bad) {
        const unsigned long long k = g_bad.fetch_add(1) + 1;
        if (k <= 16) {
            std::fprintf(stderr, "[vcopy] MISMATCH #%llu dst 0x%llX src 0x%llX n %llu:%s%s", k, (unsigned long long)d, (unsigned long long)s,
                         (unsigned long long)n, mem_bad ? " memory" : "", reg_bad ? " registers" : "");
            for (int i = 0; i < 32; i++)
                if (ctx->gpr[i] != cn.gpr[i])
                    std::fprintf(stderr, " r%d lifted %llX native %llX", i, (unsigned long long)ctx->gpr[i], (unsigned long long)cn.gpr[i]);
            for (int i = 0; i < 32; i++)
                if (std::memcmp(&ctx->vr[i], &cn.vr[i], 16)) std::fprintf(stderr, " vr%d", i);
            if (ctx->cr != cn.cr) std::fprintf(stderr, " cr lifted %X native %X", ctx->cr, cn.cr);
            if (ctx->ctr != cn.ctr) std::fprintf(stderr, " ctr lifted %llX native %llX", (unsigned long long)ctx->ctr, (unsigned long long)cn.ctr);
            std::fprintf(stderr, "\n");
        }
    }
}
}  // namespace

extern "C" void hs_vcopy_b37824(ppu_context* ctx, void (*body)(ppu_context*)) {
    const int m = mode();
    const uint64_t d = ctx->gpr[3], s = ctx->gpr[4], n = ctx->gpr[5];
    if (m == 1) {                                             // the flight path: no counters
        if (eligible(d, s, n)) native_full(ctx, d, s, n);
        else body(ctx);
        return;
    }
    const int cen = census();
    if (m <= 0 && !cen) { body(ctx); return; }
    const bool ok = m > 0 && eligible(d, s, n) && (m <= 2 || n >= 48);
    // counters: thread-local, folded into the totals every 1024 calls
    static thread_local unsigned t_calls, t_native;
    static thread_local unsigned long long t_bytes, t_native_bytes;
    t_calls++; t_bytes += (uint32_t)n;
    if (cen) {
        const int b = bucket((uint32_t)n);
        g_hist[b].fetch_add(1, std::memory_order_relaxed);
        g_hist_bytes[b].fetch_add((uint32_t)n, std::memory_order_relaxed);
        if (d & 15) g_dst_unal.fetch_add(1, std::memory_order_relaxed);
        if (s & 15) g_src_unal.fetch_add(1, std::memory_order_relaxed);
        if ((s + ((0 - d) & 15)) & 15) g_rel_unal.fetch_add(1, std::memory_order_relaxed);
        if (!eligible(d, s, n)) g_refused.fetch_add(1, std::memory_order_relaxed);
    }
    if (ok) {
        t_native++; t_native_bytes += m <= 2 ? n : ((n - 32) & ~15ull);
        if (m == 2 || m == 4) check(m, ctx, body, d, s, n);
        else run_native(m, ctx, body, d, s, n);
    } else {
        body(ctx);
    }
    if (t_calls >= 1024) {
        g_calls.fetch_add(t_calls, std::memory_order_relaxed); g_native.fetch_add(t_native, std::memory_order_relaxed);
        g_bytes.fetch_add(t_bytes, std::memory_order_relaxed); g_native_bytes.fetch_add(t_native_bytes, std::memory_order_relaxed);
        t_calls = t_native = 0; t_bytes = t_native_bytes = 0;
        if (m == 2 || m == 4 || cen) report();
    }
}
