// HS_CLOTH_TRACE=<n> (diagnostic, Windows only, off by default): who touches a cloth job's memory after the drain.
// Every n-th drain (func_00CAE13C from func_0066AE00) the cloth jobs of the list are read from their descriptors and the pages of
// their buffers are made inaccessible once the drain has returned. An access faults; the handler notes kind of buffer, read or
// write, host call chain and the time since the drain, opens the page, single-steps the instruction and closes the page again.
// Closed until the next drain begins (so the next cloth jobs show up too). Another thread can slip through while a page is open: a sample, not a proof.
// HS_CLOTH_TRACE_VERTS=1 also watches the vertex buffers (the render thread reads those anyway: slow).
#ifdef _WIN32
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <atomic>
extern "C" uint8_t* vm_base;
namespace {
uint32_t be32(uint32_t ea) { const uint8_t* p = vm_base + ea; return ((uint32_t)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3]; }
uint32_t be16(uint32_t ea) { const uint8_t* p = vm_base + ea; return (p[0] << 8) | p[1]; }
int every() { static const int v = [] { const char* e = std::getenv("HS_CLOTH_TRACE"); return e ? std::atoi(e) : 0; }(); return v; }
struct Range { uint32_t ea, n; int kind; };                     // kind = the job's buffer set number
Range g_r[4096]; int g_nr = 0;
uint32_t g_pg[16384]; int g_npg = 0;
std::atomic<int> g_live{0};
SRWLOCK g_lk = SRWLOCK_INIT;
LARGE_INTEGER g_t0, g_f;
uint8_t g_mark[1u << 20];                                         // one byte a 4 KB guest page: watched now
struct Hit { uint64_t key; int kind, wr; void* st[10]; uint32_t ea; LONG n; double min, sum; };
Hit g_h[2048]; int g_nh = 0; long g_frames = 0, g_drains = 0;
thread_local uint32_t t_step[4]; thread_local int t_nstep = 0;
void prot(uint32_t page, DWORD p) { DWORD o; VirtualProtect(vm_base + ((uint64_t)page << 12), 4096, p, &o); }
int kind_of(uint32_t ea) { for (int i = 0; i < g_nr; i++) if (ea - g_r[i].ea < g_r[i].n) return g_r[i].kind; return -1; }
LONG CALLBACK veh(EXCEPTION_POINTERS* x) {
    if (x->ExceptionRecord->ExceptionCode == EXCEPTION_SINGLE_STEP && t_nstep) {
        AcquireSRWLockExclusive(&g_lk);
        if (g_live.load()) for (int i = 0; i < t_nstep; i++) if (g_mark[t_step[i]]) prot(t_step[i], PAGE_NOACCESS);
        ReleaseSRWLockExclusive(&g_lk);
        t_nstep = 0; x->ContextRecord->EFlags &= ~0x100u;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (x->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION) return EXCEPTION_CONTINUE_SEARCH;
    const uint64_t a = x->ExceptionRecord->ExceptionInformation[1] - (uint64_t)vm_base;
    if (a >> 32) return EXCEPTION_CONTINUE_SEARCH;
    const uint32_t ea = (uint32_t)a, pg = ea >> 12;
    if (!g_mark[pg]) {                                            // opened again since the fault, or never ours
        MEMORY_BASIC_INFORMATION mi;
        if (VirtualQuery(vm_base + ea, &mi, sizeof mi) && mi.State == MEM_COMMIT && mi.Protect == PAGE_READWRITE && g_frames) return EXCEPTION_CONTINUE_EXECUTION;
        return EXCEPTION_CONTINUE_SEARCH;
    }
    LARGE_INTEGER now; QueryPerformanceCounter(&now);
    const int wr = x->ExceptionRecord->ExceptionInformation[0] == 1;
    void* st[24]; const USHORT ns = RtlCaptureStackBackTrace(0, 24, st, nullptr);
    AcquireSRWLockExclusive(&g_lk);
    if (g_live.load()) {
        const int k = kind_of(ea);
        if (k >= 0) {
            void* c[10] = {}; c[0] = (void*)x->ContextRecord->Rip; int nc = 1, i = 0;
            while (i < ns && st[i] != c[0]) i++;                  // the frames below the exception's own
            for (i++; i < ns && nc < 10; i++) c[nc++] = st[i];
            uint64_t key = 1469598103934665603ull ^ (k * 2 + wr);
            for (void* p : c) key = (key ^ (uint64_t)p) * 1099511628211ull;
            const double us = 1e6 * (double)(now.QuadPart - g_t0.QuadPart) / (double)g_f.QuadPart;
            int j = 0; while (j < g_nh && g_h[j].key != key) j++;
            if (j == g_nh && g_nh < 2048) { Hit& h = g_h[g_nh++]; h = Hit{}; h.key = key; h.kind = k; h.wr = wr; h.ea = ea; h.min = us; memcpy(h.st, c, sizeof c); }
            if (j < 2048) { g_h[j].n++; g_h[j].sum += us; if (us < g_h[j].min) g_h[j].min = us; }
        }
    }
    prot(pg, PAGE_READWRITE);
    ReleaseSRWLockExclusive(&g_lk);
    if (t_nstep < 4) t_step[t_nstep++] = pg;
    x->ContextRecord->EFlags |= 0x100u;
    return EXCEPTION_CONTINUE_EXECUTION;
}
void close_all() {
    AcquireSRWLockExclusive(&g_lk);
    if (g_live.exchange(0)) for (int i = 0; i < g_npg; i++) { prot(g_pg[i], PAGE_READWRITE); g_mark[g_pg[i]] = 0; }
    ReleaseSRWLockExclusive(&g_lk);
}
void report() {
    const uint64_t b = (uint64_t)GetModuleHandleA(nullptr);
    std::fprintf(stderr, "[cloth-trace] %ld frames watched, %d places\n", g_frames, g_nh);
    for (int i = 0; i < g_nh; i++) {
        const Hit& h = g_h[i];
        std::fprintf(stderr, "[cloth-trace] set %d %s n %ld first %.0f us mean %.0f us ea %08X rva", h.kind, h.wr ? "WRITE" : "read", h.n, h.min, h.sum / h.n, h.ea);
        for (void* p : h.st) if (p) std::fprintf(stderr, " %llX", (unsigned long long)((uint64_t)p - b));
        std::fprintf(stderr, "\n");
    }
    std::fflush(stderr);
}
}
extern "C" int hs_cloth_trace_on(void) { return every() > 0; }
extern "C" void hs_cloth_trace_close(void) { if (g_live.load()) close_all(); }   // before a drain
extern "C" void hs_cloth_trace_drained(uint32_t list) {
    static const int verts = std::getenv("HS_CLOTH_TRACE_VERTS") ? 1 : 0;
    if (++g_drains % every()) return;
    static const bool once = [] { QueryPerformanceFrequency(&g_f); AddVectoredExceptionHandler(1, veh); return true; }(); (void)once;
    AcquireSRWLockExclusive(&g_lk);
    g_nr = g_npg = 0;
    for (uint32_t k = 0; k < 2048 && be16(list + 0x20 + 8 * k + 2); k++) {
        if (be16(list + 0x20 + 8 * k + 2) != 1) continue;
        const uint32_t d = be32(list + 0x24 + 8 * k), n = be16(list + 0x20 + 8 * k);
        int cloth = 0;
        for (uint32_t o = 0; o + 8 <= n && o < 0x400; o += 8) {
            const uint32_t w0 = be32(d + o), w1 = be32(d + o + 4), t = (w0 >> 9) & 7, s = (w0 >> 5) & 15;
            if (t == 5 || (!w0 && !w1)) break;
            if (t != 2) continue;
            if (s == 0) { cloth = be32(w1 & ~15u) == 0x43E2EA02u; if (!cloth) break; continue; }
            if (cloth && s >= 1 && s <= 6 && (s != 6 || verts) && w1 && g_nr < 4096) g_r[g_nr++] = Range{ w1, (w0 >> 16) * 4, (int)s };
        }
    }
    for (int i = 0; i < g_nr; i++) for (uint32_t p = g_r[i].ea >> 12; p <= (g_r[i].ea + g_r[i].n - 1) >> 12; p++)
        if (!g_mark[p] && g_npg < 16384) { g_mark[p] = 1; g_pg[g_npg++] = p; }
    if (g_nr) { g_frames++; g_live = 1; QueryPerformanceCounter(&g_t0); for (int i = 0; i < g_npg; i++) prot(g_pg[i], PAGE_NOACCESS); }
    ReleaseSRWLockExclusive(&g_lk);
    if (g_frames && g_frames % 20 == 0) report();
}
#else
#include <cstdint>
extern "C" int hs_cloth_trace_on(void) { return 0; }
extern "C" void hs_cloth_trace_close(void) {}
extern "C" void hs_cloth_trace_drained(uint32_t) {}
#endif
