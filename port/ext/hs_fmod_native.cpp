// Native versions of the hottest functions of the FMOD mixer's SPU program
// (fmodex_spu.elf, lifted as spu_33884ea3...). The lifted code does this work
// one float at a time through full 128-bit SPU registers with exact SPU float
// emulation; on the PS5 the mixer then needs ~8 ms per 5.3 ms audio block and
// the battle audio sputters (docs/perf_backlog.md). These do the same
// arithmetic, in the same order, natively.
//
// Exactness: SPU single precision rounds toward zero, flushes denormals and has
// no infinities. Inside a native function the thread's MXCSR is set to
// round-toward-zero + flush-to-zero + denormals-are-zero, and fused ops use
// FMA3, so each fm/fma/fms/fnms rounds once, toward zero, like the SPU. The
// only differences left are values near the float range limits (never audio
// samples). HS_FMOD_NATIVE=2 proves it in place: it runs the native function
// on a copy of local store, then the lifted one, and compares all 256 KB.
//
//   HS_FMOD_NATIVE=0 (default)  lifted code only
//   HS_FMOD_NATIVE=1            native
//   HS_FMOD_NATIVE=2            verify: both, compare, report every 2 s
//
// Hooks: scripts/spu_native_hooks.py (port/CMakeLists.txt, HS_SPU_NATIVE_HOOKS).
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <atomic>
#include <chrono>
#include <immintrin.h>

#include "spu_context.h"   // has its own extern "C"

namespace {

int mode()
{
    static int m = -1;
    if (m < 0) {
        const char* e = getenv("HS_FMOD_NATIVE");
        m = e ? atoi(e) : 0;
        if (m) fprintf(stderr, "[fmod-native] HS_FMOD_NATIVE=%d (%s)\n", m, m == 2 ? "verify" : "native");
    }
    return m;
}

constexpr uint32_t LS_MASK = SPU_LS_SIZE - 1;

inline float ldf(const uint8_t* ls, uint32_t a)
{
    uint32_t v;
    memcpy(&v, ls + (a & LS_MASK & ~3u), 4);
    v = __builtin_bswap32(v);
    float f;
    memcpy(&f, &v, 4);
    return f;
}
inline uint32_t ldw(const uint8_t* ls, uint32_t a)
{
    uint32_t v;
    memcpy(&v, ls + (a & LS_MASK & ~3u), 4);
    return __builtin_bswap32(v);
}
inline void sth(uint8_t* ls, uint32_t a, uint32_t v)
{
    a &= LS_MASK & ~1u;
    ls[a] = (uint8_t)(v >> 8);
    ls[a + 1] = (uint8_t)v;
}

// SPU float ops (call only with the SPU MXCSR set: RZ + FTZ + DAZ)
inline float fm(float a, float b) { return _mm_cvtss_f32(_mm_mul_ss(_mm_set_ss(a), _mm_set_ss(b))); }
inline float fma_(float a, float b, float c) { return _mm_cvtss_f32(_mm_fmadd_ss(_mm_set_ss(a), _mm_set_ss(b), _mm_set_ss(c))); }   // a*b + c
inline float fms(float a, float b, float c) { return _mm_cvtss_f32(_mm_fmsub_ss(_mm_set_ss(a), _mm_set_ss(b), _mm_set_ss(c))); }    // a*b - c
inline float fnms(float a, float b, float c) { return _mm_cvtss_f32(_mm_fnmadd_ss(_mm_set_ss(a), _mm_set_ss(b), _mm_set_ss(c))); } // c - a*b

struct SpuFloatMode {
    unsigned old;
    SpuFloatMode() : old(_mm_getcsr()) { _mm_setcsr((old & ~0x6000u) | 0x6000u | 0x8040u); }
    ~SpuFloatMode() { _mm_setcsr(old); }
};

// The mixer's 16-bit sample write: x = sum * 32767, clipped, truncated.
inline void put_sample(uint8_t* ls, uint32_t out, float sum)
{
    const float x = fm(sum, 32767.0f);
    int32_t v;
    if (x > 32767.0f) v = 32767;
    else if (-32768.0f > x) v = -32768;
    else v = _mm_cvttss_si32(_mm_set_ss(x));
    sth(ls, out, (uint32_t)v);
}

// F750: MPEG audio polyphase synthesis window (mpg123's synth_1to1 shape):
// 32 output samples from the 16-tap dot products of the window table and the
// DCT output buffer. Args: r4 = b0 (buffer), r5 = bo1, r6 = output stride in
// samples, r7 = output pointer. LS[0x241A0] = window table base. Returns r3 = 0.
__attribute__((noinline)) void synth_f750(uint8_t* ls, uint32_t b0, uint32_t bo1, uint32_t stride, uint32_t out)
{
    const uint32_t step = stride * 2;
    uint32_t W = ldw(ls, 0x241A0) - (bo1 << 2) + 64;
    uint32_t B = b0;
#define L(a) ldf(ls, (a))
    for (int j = 16; j; j--) {
        float s = fm(L(W + 4), L(B + 4));
        s = fms(L(W), L(B), s);
        s = fma_(L(W + 8), L(B + 8), s);
        s = fnms(L(W + 12), L(B + 12), s);
        s = fma_(L(W + 16), L(B + 16), s);
        s = fnms(L(W + 20), L(B + 20), s);
        s = fma_(L(W + 24), L(B + 24), s);
        s = fnms(L(W + 28), L(B + 28), s);
        s = fma_(L(W + 32), L(B + 32), s);
        s = fnms(L(W + 36), L(B + 36), s);
        s = fma_(L(W + 40), L(B + 40), s);
        s = fnms(L(W + 44), L(B + 44), s);
        s = fma_(L(W + 48), L(B + 48), s);
        s = fnms(L(W + 52), L(B + 52), s);
        s = fma_(L(W + 56), L(B + 56), s);
        s = fnms(L(W + 60), L(B + 60), s);
        put_sample(ls, out, s);
        out += step;
        if (j > 1) { W += 128; B += 64; }
    }
    {   // the middle sample: even taps only (W, B = the last iteration's)
        float s = fm(L(W + 136), L(B + 72));
        s = fma_(L(W + 128), L(B + 64), s);
        s = fma_(L(W + 144), L(B + 80), s);
        s = fma_(L(W + 152), L(B + 88), s);
        s = fma_(L(W + 160), L(B + 96), s);
        s = fma_(L(W + 168), L(B + 104), s);
        s = fma_(L(W + 176), L(B + 112), s);
        s = fma_(L(W + 184), L(B + 120), s);
        put_sample(ls, out, s);
    }
    out += step;
    uint32_t W2 = W + (bo1 << 3);
    for (int j = 15; j; j--) {
        float s = fm(L(W2 - 8), L(B + 4));
        s = fms(-L(W2 - 4), L(B), s);
        s = fnms(L(W2 - 12), L(B + 8), s);
        s = fnms(L(W2 - 16), L(B + 12), s);
        s = fnms(L(W2 - 20), L(B + 16), s);
        s = fnms(L(W2 - 24), L(B + 20), s);
        s = fnms(L(W2 - 28), L(B + 24), s);
        s = fnms(L(W2 - 32), L(B + 28), s);
        s = fnms(L(W2 - 36), L(B + 32), s);
        s = fnms(L(W2 - 40), L(B + 36), s);
        s = fnms(L(W2 - 44), L(B + 40), s);
        s = fnms(L(W2 - 48), L(B + 44), s);
        s = fnms(L(W2 - 52), L(B + 48), s);
        s = fnms(L(W2 - 56), L(B + 52), s);
        s = fnms(L(W2 - 60), L(B + 56), s);
        s = fnms(L(W2), L(B + 60), s);
        put_sample(ls, out, s);
        out += step;
        B -= 64;
        W2 -= 128;
    }
#undef L
}

// ---- verify mode -------------------------------------------------------------
struct Stats {
    std::atomic<uint64_t> calls{0}, checked{0}, bad{0};
    const char* name;
};
Stats g_synth{ {0}, {0}, {0}, "F750 synth" };

void report(Stats& s)
{
    /* By call count, not the clock: steady_clock::now() is a system call on
     * the PS5 and this ran on every hooked call (flight 76's FMOD profile). */
    static thread_local uint64_t last;
    const uint64_t n = s.calls.load(std::memory_order_relaxed) + s.checked.load(std::memory_order_relaxed);
    if (n - last < 20000) return;
    last = n;
    fprintf(stderr, "[fmod-native] %s: %llu calls, %llu verified, %llu mismatched\n", s.name,
            (unsigned long long)s.calls.load(), (unsigned long long)s.checked.load(),
            (unsigned long long)s.bad.load());
}

// Run the lifted function to completion from its entry, as the brsl site does.
void run_lifted(spu_context* ctx, void (*lifted)(spu_context*))
{
    const uint32_t ret = ctx->gpr[0]._u32[0];
    const uint32_t dr = ctx->drain_ret_pc;
    ctx->drain_ret_pc = ret;
    ctx->host_depth++;
    lifted(ctx);
    spu_drain_call(ctx, ret);
    ctx->host_depth--;
    ctx->drain_ret_pc = dr;
}

thread_local int t_inside;
thread_local uint8_t* t_copy;

template <class F>
int dispatch(spu_context* ctx, void (*lifted)(spu_context*), Stats& st, F native)
{
    const int m = mode();
    if (!m || t_inside) return 0;
    st.calls.fetch_add(1, std::memory_order_relaxed);
    if (m == 1) {
        native(ctx->ls);
        return 1;
    }
    if (!t_copy) t_copy = (uint8_t*)malloc(SPU_LS_SIZE);
    memcpy(t_copy, ctx->ls, SPU_LS_SIZE);
    native(t_copy);
    t_inside = 1;
    run_lifted(ctx, lifted);
    t_inside = 0;
    st.checked.fetch_add(1, std::memory_order_relaxed);
    if (memcmp(t_copy, ctx->ls, SPU_LS_SIZE) != 0) {
        const uint64_t n = st.bad.fetch_add(1, std::memory_order_relaxed);
        if (n < 8) {
            uint32_t i = 0;
            while (i < SPU_LS_SIZE && t_copy[i] == ctx->ls[i]) i++;
            fprintf(stderr, "[fmod-native] %s MISMATCH #%llu at LS 0x%05X: native %02X%02X lifted %02X%02X\n",
                    st.name, (unsigned long long)n + 1, i, t_copy[i & ~1u], t_copy[(i & ~1u) + 1],
                    ctx->ls[i & ~1u], ctx->ls[(i & ~1u) + 1]);
        }
    }
    report(st);
    return 1;   // the lifted code already ran
}

} // namespace

extern "C" int hs_native_fmod_synth(spu_context* ctx, void (*lifted)(spu_context*))
{
    const uint32_t b0 = ctx->gpr[4]._u32[0], bo1 = ctx->gpr[5]._u32[0];
    const uint32_t stride = ctx->gpr[6]._u32[0], out = ctx->gpr[7]._u32[0];
    const int r = dispatch(ctx, lifted, g_synth, [&](uint8_t* ls) {
        SpuFloatMode fmode;
        synth_f750(ls, b0, bo1, stride, out);
    });
    if (r && mode() == 1) {
        ctx->gpr[3]._u32[0] = ctx->gpr[3]._u32[1] = ctx->gpr[3]._u32[2] = ctx->gpr[3]._u32[3] = 0;
        report(g_synth);
    }
    return r;
}
