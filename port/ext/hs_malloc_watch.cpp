// Heap census (Windows): who allocates, per thread, per second.
//
//   HS_MALLOC_WATCH=1   patch the executable's import table so every CRT
//                       malloc / calloc / realloc / _aligned_malloc made by our
//                       code is counted per (thread class, two callers), and
//                       every 5 s print to stderr: calls per second by thread
//                       class ("ppu main", "rsx frame", "spu job", other) and
//                       the 20 busiest call sites of those 5 s, as
//                       "exe rva 0x..." (run/scratch/mapres.py resolves them).
//
// Why: on the PS5 the title heap is dlmalloc arenas behind blocking mutexes;
// flight 91's main thread sat blocked beside the heap's lock ~1% of the time
// and the render thread spends ~1% in mspace_malloc/free. Allocations made
// per frame on the main or render thread are the ones worth removing; the PC
// runs the same runtime code, so it can name them.
#include "port_extension.h"
#ifdef _WIN32
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace {
using MallocFn = void* (__cdecl*)(size_t);
using CallocFn = void* (__cdecl*)(size_t, size_t);
using ReallocFn = void* (__cdecl*)(void*, size_t);
using AlignedFn = void* (__cdecl*)(size_t, size_t);
MallocFn g_malloc;
CallocFn g_calloc;
ReallocFn g_realloc;
AlignedFn g_aligned;
uintptr_t g_base, g_end;

enum { CLS_MAIN = 1, CLS_RSX, CLS_SPU, CLS_OTHER, CLS_N };
const char* const kCls[CLS_N] = { "?", "main", "rsx", "spujob", "other" };
std::atomic<unsigned long long> g_cls[CLS_N];

thread_local int t_cls;
thread_local unsigned t_n;
thread_local bool t_in;

int thread_class()
{
    if (t_cls && (++t_n & 0xFFF)) return t_cls;
    using GetDesc = HRESULT (WINAPI*)(HANDLE, PWSTR*);
    static GetDesc fn = (GetDesc)GetProcAddress(GetModuleHandleA("kernel32.dll"), "GetThreadDescription");
    int c = CLS_OTHER;
    PWSTR d = nullptr;
    if (fn && SUCCEEDED(fn(GetCurrentThread(), &d)) && d) {
        if (!wcscmp(d, L"ppu main")) c = CLS_MAIN;
        else if (!wcscmp(d, L"rsx frame")) c = CLS_RSX;
        else if (!wcsncmp(d, L"spu job", 7) || !wcsncmp(d, L"spurs", 5)) c = CLS_SPU;
        LocalFree(d);
    }
    return t_cls = c;
}

struct Site { uintptr_t a, b; int cls; std::atomic<unsigned long long> n; };
constexpr int kSites = 8192;
Site g_site[kSites];
SRWLOCK g_site_lock = SRWLOCK_INIT;
unsigned long long g_last_n[kSites], g_last_d[kSites];   // reporter only: counts at the last report, and since

void note()
{
    if (t_in) return;          // GetThreadDescription / the backtrace may allocate
    t_in = true;
    const int c = thread_class();
    g_cls[c].fetch_add(1, std::memory_order_relaxed);
    void* fr[3] = {};
    // frame 0 = note, 1 = our hook, 2 = the caller (or operator new), 3 = its caller
    const USHORT got = RtlCaptureStackBackTrace(2, 2, fr, nullptr);
    const uintptr_t a = got > 0 ? (uintptr_t)fr[0] : 0, b = got > 1 ? (uintptr_t)fr[1] : 0;
    unsigned h = (unsigned)(((a >> 2) ^ (b * 31) ^ (unsigned)c) * 0x9E3779B1u) >> 19;   // 13 bits
    AcquireSRWLockExclusive(&g_site_lock);
    for (int p = 0; p < 32; p++, h = (h + 1) & (kSites - 1)) {
        Site& s = g_site[h];
        if (s.n.load(std::memory_order_relaxed) == 0) { s.a = a; s.b = b; s.cls = c; }
        if (s.a == a && s.b == b && s.cls == c) { s.n.fetch_add(1, std::memory_order_relaxed); break; }
    }
    ReleaseSRWLockExclusive(&g_site_lock);
    t_in = false;
}

void* __cdecl hk_malloc(size_t n) { note(); return g_malloc(n); }
void* __cdecl hk_calloc(size_t a, size_t b) { note(); return g_calloc(a, b); }
void* __cdecl hk_realloc(void* p, size_t n) { note(); return g_realloc(p, n); }
void* __cdecl hk_aligned(size_t n, size_t al) { note(); return g_aligned(n, al); }

void rva(char* out, size_t cap, uintptr_t a)
{
    if (a >= g_base && a < g_end) std::snprintf(out, cap, "exe rva 0x%llX", (unsigned long long)(a - g_base));
    else std::snprintf(out, cap, "0x%llX", (unsigned long long)a);
}

DWORD WINAPI reporter(void*)
{
    unsigned long long last[CLS_N] = {};
    static int idx[kSites];
    for (;;) {
        Sleep(5000);
        unsigned long long now[CLS_N];
        for (int k = 1; k < CLS_N; k++) now[k] = g_cls[k].load();
        std::fprintf(stderr, "[malloc] calls/s: main %.0f, rsx %.0f, spujob %.0f, other %.0f\n",
                     (now[1] - last[1]) / 5.0, (now[2] - last[2]) / 5.0, (now[3] - last[3]) / 5.0, (now[4] - last[4]) / 5.0);
        std::memcpy(last, now, sizeof last);
        int ns = 0;
        for (int i = 0; i < kSites; i++) {
            const unsigned long long n = g_site[i].n.load();
            if (!n) continue;
            g_last_d[i] = n - g_last_n[i]; g_last_n[i] = n;
            if (g_last_d[i]) idx[ns++] = i;
        }
        const int nt = ns < 20 ? ns : 20;
        std::partial_sort(idx, idx + nt, idx + ns, [](int x, int y) { return g_last_d[x] > g_last_d[y]; });
        for (int j = 0; j < nt; j++) {
            const Site& s = g_site[idx[j]];
            char a[64], b[64];
            rva(a, sizeof a, s.a); rva(b, sizeof b, s.b);
            std::fprintf(stderr, "[malloc]   %-6s %8.0f/s  %s\n[malloc]            from  %s\n", kCls[s.cls],
                         g_last_d[idx[j]] / 5.0, a, b);
        }
    }
    return 0;
}

void patch_iat()
{
    HMODULE exe = GetModuleHandleA(nullptr);
    auto* dos = (IMAGE_DOS_HEADER*)exe;
    auto* nt = (IMAGE_NT_HEADERS*)((uint8_t*)exe + dos->e_lfanew);
    g_base = (uintptr_t)exe;
    g_end = g_base + nt->OptionalHeader.SizeOfImage;
    const IMAGE_DATA_DIRECTORY& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    int patched = 0;
    for (auto* imp = (IMAGE_IMPORT_DESCRIPTOR*)((uint8_t*)exe + dir.VirtualAddress); imp->Name; imp++) {
        auto* names = (IMAGE_THUNK_DATA*)((uint8_t*)exe + imp->OriginalFirstThunk);
        auto* iat = (IMAGE_THUNK_DATA*)((uint8_t*)exe + imp->FirstThunk);
        for (; names->u1.AddressOfData; names++, iat++) {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
            const char* nm = ((IMAGE_IMPORT_BY_NAME*)((uint8_t*)exe + names->u1.AddressOfData))->Name;
            void* hook = nullptr; void** keep = nullptr;
            if (!std::strcmp(nm, "malloc")) { hook = (void*)hk_malloc; keep = (void**)&g_malloc; }
            else if (!std::strcmp(nm, "calloc")) { hook = (void*)hk_calloc; keep = (void**)&g_calloc; }
            else if (!std::strcmp(nm, "realloc")) { hook = (void*)hk_realloc; keep = (void**)&g_realloc; }
            else if (!std::strcmp(nm, "_aligned_malloc")) { hook = (void*)hk_aligned; keep = (void**)&g_aligned; }
            if (!hook) continue;
            DWORD old;
            if (!VirtualProtect(&iat->u1.Function, sizeof(void*), PAGE_READWRITE, &old)) continue;
            if (!*keep) *keep = (void*)iat->u1.Function;
            iat->u1.Function = (ULONG_PTR)hook;
            VirtualProtect(&iat->u1.Function, sizeof(void*), old, &old);
            patched++;
        }
    }
    std::fprintf(stderr, "[malloc] HS_MALLOC_WATCH on: %d import slots patched\n", patched);
}

void on_start(const char*)
{
    const char* e = std::getenv("HS_MALLOC_WATCH");
    if (!e || *e != '1') return;
    patch_iat();
    if (HANDLE h = CreateThread(nullptr, 0, reporter, nullptr, 0, nullptr)) CloseHandle(h);
}

const int g_registered = [] {
    PortExtensionCallbacks c{};
    c.start = on_start;
    return port_extension_register(&c);
}();
}  // namespace
#endif
