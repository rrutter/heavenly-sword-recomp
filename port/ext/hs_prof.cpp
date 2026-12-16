// Windows sampling profiler for the whole process.
//
//   HS_PROF=<seconds>        start sampling this long after guest entry (required)
//   HS_PROF=file:<path>      ... or when <path> appears (start it on demand)
//   HS_PROF_SECS=<seconds>   how long to sample (default 10)
//   HS_PROF_FILE=<path>      report path (default hs_prof.txt in the cwd)
//   HS_PROF_KICK_MS=<ms>     with SPU_EVTIME=1: also report the FMOD mixer's
//                            samples split by audio block ("kick"): the blocks
//                            that took <ms> or longer against the rest
//
// Every ~1 ms the sampler suspends each other thread, reads its instruction
// pointer, and resumes it. Nothing is allocated while a thread is suspended
// (it may hold the heap lock). The report groups samples per thread (with its
// name), by module, and -- inside the executable -- by lifted guest function
// (via function_table) or by RVA, which MyGameRecomp.map (linked with /MAP)
// resolves to a runtime symbol.
#include "port_extension.h"
#include "ppu_context.h"
#ifdef _WIN32
#include <windows.h>
#include <tlhelp32.h>
#include <timeapi.h>
#pragma comment(lib, "winmm.lib")
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

extern "C" {
struct hs_prof_func_entry { uint64_t addr; void (*func)(void*); const char* name; };
extern const hs_prof_func_entry function_table[];
/* the game main thread's PPU context and host tid (hs_hooks.cpp, set at the physics step hook) */
extern "C" void* volatile g_hs_main_ctx;
extern "C" volatile unsigned long g_hs_main_tid;
extern "C" unsigned char* vm_base;
extern const uint64_t function_table_count;
/* ps3recomp spu_channels.c (SPU_EVTIME): the thread inside an audio kick, the
 * kick's number while it runs, and the finished kicks' lengths. */
extern volatile unsigned long g_spu_kick_tid;
extern volatile unsigned long long g_spu_kick_seq;
extern unsigned int g_spu_kick_us[65536];
}

namespace {
struct ThreadAgg {
    std::string name;
    uint64_t total = 0;
    std::unordered_map<uintptr_t, uint32_t> pcs;   // absolute instruction pointers
    std::map<std::pair<uintptr_t, uintptr_t>, uint32_t> waits;   // (module, first exe caller) for samples outside the exe
};

double g_start = -1.0, g_secs = 10.0;
std::string g_file = "hs_prof.txt";
std::string g_trigger;   // HS_PROF=file:<path>: start when this file appears
std::vector<std::string> g_only;   // HS_PROF_THREADS name prefixes (empty: all)
std::chrono::steady_clock::time_point g_t0;

std::string thread_name(HANDLE h, DWORD tid) {
    using GetDesc = HRESULT(WINAPI*)(HANDLE, PWSTR*);
    static GetDesc fn = (GetDesc)GetProcAddress(GetModuleHandleA("kernel32.dll"), "GetThreadDescription");
    std::string out;
    PWSTR w = nullptr;
    if (fn && SUCCEEDED(fn(h, &w)) && w) {
        for (const wchar_t* p = w; *p; ++p) out.push_back(*p < 128 ? (char)*p : '?');
        LocalFree(w);
    }
    if (out.empty()) out = "tid" + std::to_string(tid);
    return out;
}

std::string module_of(uintptr_t pc) {
    HMODULE m = nullptr;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (LPCSTR)pc, &m) || !m) return "?";
    char path[MAX_PATH] = {};
    GetModuleFileNameA(m, path, MAX_PATH);
    const char* b = strrchr(path, '\\');
    return b ? b + 1 : path;
}

// MSVC ABI: a fault in a stack walk loses one sample. MinGW has no __try in C++, so there a
// fault in a walk ends the run (the profiler is an opt-in diagnostic, HS_PROF).
#if defined(_MSC_VER)
#  define HS_SEH_TRY __try
#  define HS_SEH_EXCEPT __except (EXCEPTION_EXECUTE_HANDLER)
#else
#  define HS_SEH_TRY if (1)
#  define HS_SEH_EXCEPT else
#endif
uintptr_t g_exe_lo = 0, g_exe_hi = 0;

// For a sample outside the executable (a wait in ntdll, a driver call), the
// first return address back inside it: which runtime or guest function is
// waiting. Runs after the thread was resumed, so its stack may have moved on;
// a fault during the walk only loses this one attribution.
uintptr_t first_exe_frame(CONTEXT c) {
    HS_SEH_TRY {
        for (int d = 0; d < 24; d++) {
            if (c.Rip >= g_exe_lo && c.Rip < g_exe_hi) return (uintptr_t)c.Rip;
            DWORD64 base = 0;
            PRUNTIME_FUNCTION fe = RtlLookupFunctionEntry(c.Rip, &base, nullptr);
            if (!fe) { c.Rip = *(DWORD64*)c.Rsp; c.Rsp += 8; }
            else {
                PVOID hd = nullptr; DWORD64 ef = 0;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, fe, &c, &hd, &ef, nullptr);
            }
            if (!c.Rip) break;
        }
    } HS_SEH_EXCEPT {}
    return 0;
}

// The guest PPC call stack of a suspended thread: its LR, then the saved LR of
// each frame up the back chain. A fault ends the walk.
int walk_gstack(const void* vctx, uint32_t* out) {
    const ppu_context* pc = (const ppu_context*)vctx; int n = 0;
    HS_SEH_TRY {
        out[n++] = (uint32_t)pc->lr;
        uint32_t sp = (uint32_t)pc->gpr[1];
        for (int d = 0; d < 46 && sp && sp < 0xF0000000u; d++) {
            uint64_t v; memcpy(&v, vm_base + sp, 8); const uint32_t up = (uint32_t)_byteswap_uint64(v);
            if (up <= sp || up - sp > 0x100000u) break;
            memcpy(&v, vm_base + up + 0x10, 8); out[n++] = (uint32_t)_byteswap_uint64(v);
            sp = up;
        }
    } HS_SEH_EXCEPT {}
    return n;
}

DWORD sample_once() {
    {
        const uintptr_t b = (uintptr_t)GetModuleHandleA(nullptr);
        const IMAGE_NT_HEADERS* nt = (const IMAGE_NT_HEADERS*)(b + ((const IMAGE_DOS_HEADER*)b)->e_lfanew);
        g_exe_lo = b; g_exe_hi = b + nt->OptionalHeader.SizeOfImage;
    }
    const DWORD self = GetCurrentThreadId(), pid = GetCurrentProcessId();
    std::unordered_map<DWORD, ThreadAgg> agg;
    std::vector<std::pair<DWORD, HANDLE>> threads;
    struct Sample { DWORD tid; uintptr_t pc; uint64_t kick; CONTEXT ctx; uint32_t gs[48]; int ngs; };
    /* HS_PROF_GSTACK=1: for the game main thread, also the guest call stack (PPC back chain:
     * frame = be64[sp], saved LR at frame+0x10) -> inclusive time per guest function */
    static const bool s_gstack = [] { const char* e = std::getenv("HS_PROF_GSTACK"); return e && *e == '1'; }();
    std::unordered_map<uint32_t, uint64_t> g_incl; std::map<std::pair<uint32_t, uint32_t>, uint64_t> g_edge; uint64_t g_gsamples = 0;
    std::vector<uint32_t> gstk;   /* per sample: n, host pc hi, lo, n guest return addresses */
    std::vector<Sample> batch;
    /* HS_PROF_KICK_MS: the mixer's samples with the number of the kick each fell in */
    static const double s_kick_ms = [] { const char* e = std::getenv("HS_PROF_KICK_MS"); return e ? std::atof(e) : 0.0; }();
    std::vector<std::pair<uint64_t, uintptr_t>> kicklog;
    if (s_kick_ms > 0) kicklog.reserve((size_t)(g_secs * 1100) + 1024);
    uint64_t kick_first = 0, kick_last = 0;
    /* a real 1 ms Sleep: the default timer tick (~15.6 ms) gave ~20 rounds/s */
    timeBeginPeriod(1);
    fprintf(stderr, "[hs_prof] sampling %.0f s\n", g_secs);
    const auto end = std::chrono::steady_clock::now() + std::chrono::duration<double>(g_secs);
    uint64_t rounds = 0;
    while (std::chrono::steady_clock::now() < end) {
        // Refresh the thread list every round: SPURS task threads live ~20 ms
        // and a sparser refresh never saw one (Heavenly Sword's 1-1 battle).
        // Thread names are cached per tid, and Windows reuses tids, so a short
        // thread may be reported under an old name: aggregate by function.
        /* HS_PROF_REFRESH=<n>: re-list threads every nth round (default every
         * round; the snapshot costs milliseconds, so long-lived threads are
         * sampled far more often with, say, 500) */
        static const uint64_t s_refresh = [] {
            const char* r = std::getenv("HS_PROF_REFRESH");
            const long v = r ? std::atol(r) : 1;
            return (uint64_t)(v > 0 ? v : 1);
        }();
        if (rounds++ % s_refresh == 0) {
            for (auto& t : threads) CloseHandle(t.second);
            threads.clear();
            HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
            THREADENTRY32 te{}; te.dwSize = sizeof te;
            if (snap != INVALID_HANDLE_VALUE && Thread32First(snap, &te)) {
                do {
                    if (te.th32OwnerProcessID != pid || te.th32ThreadID == self) continue;
                    HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT |
                                          THREAD_QUERY_LIMITED_INFORMATION, FALSE, te.th32ThreadID);
                    if (!h) continue;
                    auto& a = agg[te.th32ThreadID];
                    if (a.name.empty()) a.name = thread_name(h, te.th32ThreadID);
                    /* HS_PROF_THREADS=<prefix>,<prefix>,...: only these threads,
                     * so the 1 ms rounds are not spread over ~47 of them */
                    if (!g_only.empty()) {
                        bool hit = false;
                        for (const auto& p : g_only) if (a.name.compare(0, p.size(), p) == 0) { hit = true; break; }
                        if (!hit) { CloseHandle(h); continue; }
                    }
                    threads.emplace_back(te.th32ThreadID, h);
                } while (Thread32Next(snap, &te));
            }
            if (snap != INVALID_HANDLE_VALUE) CloseHandle(snap);
            batch.reserve(threads.size());
        }
        batch.clear();
        for (auto& t : threads) {
            if (SuspendThread(t.second) == (DWORD)-1) continue;
            if (batch.size() == batch.capacity()) { ResumeThread(t.second); continue; }   // never allocate here
            batch.emplace_back();
            Sample& s = batch.back();
            s.tid = t.first;
            s.ctx.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
            const BOOL ok = GetThreadContext(t.second, &s.ctx);
            s.kick = (s_kick_ms > 0 && t.first == g_spu_kick_tid) ? g_spu_kick_seq : 0;   /* read while it is stopped */
            s.ngs = 0;
            if (s_gstack && t.first == g_hs_main_tid && g_hs_main_ctx && vm_base) s.ngs = walk_gstack(g_hs_main_ctx, s.gs);
            ResumeThread(t.second);
            if (!ok) { batch.pop_back(); continue; }
            s.pc = (uintptr_t)s.ctx.Rip;
        }
        for (auto& s : batch) {
            auto& a = agg[s.tid]; a.total++; a.pcs[s.pc]++;
            if (s.ngs) { gstk.push_back((uint32_t)s.ngs); gstk.push_back((uint32_t)(s.pc >> 32)); gstk.push_back((uint32_t)s.pc);
                         gstk.insert(gstk.end(), s.gs, s.gs + s.ngs); }
            if (s.kick) {
                kicklog.emplace_back(s.kick, s.pc);
                if (!kick_first) kick_first = s.kick;
                kick_last = s.kick;
            }
            if (s.pc < g_exe_lo || s.pc >= g_exe_hi) {
                HMODULE m = nullptr;
                GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                   (LPCSTR)s.pc, &m);
                a.waits[std::make_pair((uintptr_t)m, first_exe_frame(s.ctx))]++;
            }
        }
        Sleep(1);
    }
    for (auto& t : threads) CloseHandle(t.second);
    timeEndPeriod(1);

    // Resolution tables.
    const uintptr_t exe = (uintptr_t)GetModuleHandleA(nullptr);
    std::vector<std::pair<uintptr_t, uint64_t>> funcs;   // host address -> guest address
    funcs.reserve((size_t)function_table_count);
    for (uint64_t k = 0; k < function_table_count; k++)
        if (function_table[k].func) funcs.emplace_back((uintptr_t)function_table[k].func, function_table[k].addr);
    std::sort(funcs.begin(), funcs.end());

    if (!gstk.empty()) {
        /* guest function starts, to name each return address */
        std::vector<uint64_t> gstarts; gstarts.reserve((size_t)function_table_count);
        for (uint64_t k = 0; k < function_table_count; k++) gstarts.push_back(function_table[k].addr);
        std::sort(gstarts.begin(), gstarts.end());
        auto gfunc = [&](uint32_t ra) -> uint32_t { auto it = std::upper_bound(gstarts.begin(), gstarts.end(), (uint64_t)ra);
            return it == gstarts.begin() ? 0u : (uint32_t)*std::prev(it); };
        const uintptr_t exe0 = (uintptr_t)GetModuleHandleA(nullptr);
        std::vector<std::pair<uintptr_t, uint64_t>> hf; for (uint64_t k = 0; k < function_table_count; k++)
            if (function_table[k].func) hf.emplace_back((uintptr_t)function_table[k].func, function_table[k].addr);
        std::sort(hf.begin(), hf.end());
        static const uint32_t s_focus = [] { const char* e = std::getenv("HS_PROF_GSTACK_FOCUS"); return e ? (uint32_t)strtoul(e, nullptr, 16) : 0u; }();
        std::unordered_map<uint32_t, uint64_t> focus_rva; uint64_t nfocus = 0;
        std::unordered_map<uint32_t, uint64_t> incl, inclw; std::map<std::pair<uint32_t, uint32_t>, uint64_t> edge; uint64_t ns = 0, nw = 0;
        for (size_t i = 0; i < gstk.size();) {
            const uint32_t n = gstk[i]; const uintptr_t hpc = ((uintptr_t)gstk[i + 1] << 32) | gstk[i + 2];
            const bool wait = hpc < g_exe_lo || hpc >= g_exe_hi;
            std::vector<uint32_t> fs;
            if (!wait) { auto it = std::upper_bound(hf.begin(), hf.end(), std::make_pair(hpc, ~0ull));
                         if (it != hf.begin() && hpc - std::prev(it)->first < 0x40000) fs.push_back((uint32_t)std::prev(it)->second); }
            for (uint32_t k = 0; k < n; k++) fs.push_back(gfunc(gstk[i + 3 + k]));
            i += 3 + n; ns++; if (wait) nw++;
            /* HS_PROF_GSTACK_FOCUS=<hex guest func>: leaf host RVAs of the samples with it on the stack */
            if (s_focus && std::find(fs.begin(), fs.end(), s_focus) != fs.end()) { nfocus++; focus_rva[(uint32_t)((hpc - exe0) & ~0xFull)]++; }
            std::vector<uint32_t> seen;
            for (size_t k = 0; k < fs.size(); k++) {
                if (!fs[k] || std::find(seen.begin(), seen.end(), fs[k]) != seen.end()) continue;
                seen.push_back(fs[k]); incl[fs[k]]++; if (wait) inclw[fs[k]]++;
                if (k + 1 < fs.size() && fs[k + 1]) edge[std::make_pair(fs[k + 1], fs[k])]++;
            }
        }
        std::string gp = g_file + ".gstack.txt";
        if (FILE* g = fopen(gp.c_str(), "w")) {
            fprintf(g, "# main thread guest stacks: %llu samples (%llu outside the exe = waiting)\n", (unsigned long long)ns, (unsigned long long)nw);
            std::vector<std::pair<uint64_t, uint32_t>> v; for (auto& kv : incl) v.emplace_back(kv.second, kv.first);
            std::sort(v.rbegin(), v.rend());
            for (auto& x : v) if (x.first * 1000 >= ns) fprintf(g, "I %6.2f%% wait %5.2f%% func_%08X\n", 100.0 * x.first / ns, 100.0 * inclw[x.second] / ns, x.second);
            for (auto& e : edge) if (e.second * 1000 >= ns) fprintf(g, "E func_%08X func_%08X %llu\n", e.first.first, e.first.second, (unsigned long long)e.second);
            if (nfocus) { std::vector<std::pair<uint64_t, uint32_t>> fv; for (auto& kv : focus_rva) fv.emplace_back(kv.second, kv.first);
                std::sort(fv.rbegin(), fv.rend()); fprintf(g, "# focus func_%08X: %llu samples, leaf rva:\n", s_focus, (unsigned long long)nfocus);
                for (size_t q = 0; q < fv.size() && q < 3000; q++) fprintf(g, "F 0x%X %llu\n", fv[q].second, (unsigned long long)fv[q].first); }
            fclose(g); fprintf(stderr, "[hs_prof] guest stacks -> %s\n", gp.c_str());
        }
        (void)exe0;
    }
    uint64_t all = 0;
    for (auto& kv : agg) all += kv.second.total;
    FILE* f = fopen(g_file.c_str(), "w");
    if (!f) { fprintf(stderr, "[hs_prof] cannot open %s\n", g_file.c_str()); return 0; }
    fprintf(f, "# exe base 0x%llX, %llu samples over %.0f s\n", (unsigned long long)exe,
            (unsigned long long)all, g_secs);
    std::vector<std::pair<DWORD, ThreadAgg*>> order;
    for (auto& kv : agg) order.emplace_back(kv.first, &kv.second);
    std::sort(order.begin(), order.end(), [](auto& a, auto& b) { return a.second->total > b.second->total; });
    for (auto& o : order) {
        ThreadAgg& a = *o.second;
        if (!a.total) continue;
        // By module, then by location.
        std::unordered_map<std::string, uint64_t> mods;
        std::unordered_map<std::string, uint64_t> locs;
        for (auto& pc : a.pcs) {
            std::string mod = module_of(pc.first);
            mods[mod] += pc.second;
            char key[96];
            if (pc.first >= exe && _stricmp(mod.c_str(), "MyGameRecomp.exe") == 0) {
                auto it = std::upper_bound(funcs.begin(), funcs.end(), std::make_pair(pc.first, ~0ull));
                // HS_PROF_RVA=1: always the RVA (MyGameRecomp.map names lifted and
                // runtime code alike). The guest-function lookup charges code that
                // sits after a lifted function -- the runtime after the empty
                // functions the linker folds to one address -- to that function.
                static const bool rva_only = [] { const char* e = std::getenv("HS_PROF_RVA"); return e && *e == '1'; }();
                if (!rva_only && it != funcs.begin() && pc.first - std::prev(it)->first < 0x40000)
                    snprintf(key, sizeof key, "guest func_%08llX", (unsigned long long)std::prev(it)->second);
                else
                    snprintf(key, sizeof key, "exe rva 0x%llX", (unsigned long long)((pc.first - exe) & ~0xFull));
            } else {
                snprintf(key, sizeof key, "%s", mod.c_str());
            }
            locs[key] += pc.second;
        }
        fprintf(f, "\n== %s (tid %lu): %llu samples\n", a.name.c_str(), (unsigned long)o.first,
                (unsigned long long)a.total);
        std::vector<std::pair<uint64_t, std::string>> mv;
        for (auto& m : mods) mv.emplace_back(m.second, m.first);
        std::sort(mv.rbegin(), mv.rend());
        fprintf(f, "   modules:");
        for (size_t i = 0; i < mv.size() && i < 6; i++)
            fprintf(f, " %s %.0f%%", mv[i].second.c_str(), 100.0 * mv[i].first / a.total);
        fprintf(f, "\n");
        std::vector<std::pair<uint64_t, std::string>> lv;
        for (auto& l : locs) lv.emplace_back(l.second, l.first);
        std::sort(lv.rbegin(), lv.rend());
        for (size_t i = 0; i < lv.size() && i < 50000; i++)
            fprintf(f, "   %7.3f%%  %s\n", 100.0 * lv[i].first / a.total, lv[i].second.c_str());   /* 3 decimals: the long tail is a quarter of a worker's samples */
        // Samples outside the executable, by the exe frame that called out.
        if (!a.waits.empty()) {
            std::vector<std::pair<uint64_t, std::string>> wv;
            for (auto& w : a.waits) {
                char mod[MAX_PATH] = "?";
                if (w.first.first) { GetModuleFileNameA((HMODULE)w.first.first, mod, MAX_PATH);
                                     if (const char* b = strrchr(mod, '\\')) memmove(mod, b + 1, strlen(b)); }
                const uintptr_t c = w.first.second;
                char who[96];
                if (!c) snprintf(who, sizeof who, "?");
                else {
                    auto it = std::upper_bound(funcs.begin(), funcs.end(), std::make_pair(c, ~0ull));
                    if (it != funcs.begin() && c - std::prev(it)->first < 0x40000)
                        snprintf(who, sizeof who, "guest func_%08llX", (unsigned long long)std::prev(it)->second);
                    else
                        snprintf(who, sizeof who, "exe rva 0x%llX", (unsigned long long)((c - exe) & ~0xFull));
                }
                wv.emplace_back(w.second, std::string(mod) + " <- " + who);
            }
            std::sort(wv.rbegin(), wv.rend());
            fprintf(f, "   -- outside the exe, by caller:\n");
            for (size_t i = 0; i < wv.size() && i < 40; i++)
                fprintf(f, "   %5.1f%%  %s\n", 100.0 * wv[i].first / a.total, wv[i].second.c_str());
        }
    }
    // HS_PROF_KICK_MS: the mixer's samples, the heavy kicks against the rest.
    // Lengths come from a ring of 65536 kicks (about six minutes of audio).
    if (s_kick_ms > 0 && !kicklog.empty()) {
        Sleep(50);   // the last sampled kick finishes
        const unsigned thr = (unsigned)(s_kick_ms * 1000.0);
        uint64_t nk[2] = {0, 0}, us[2] = {0, 0}, ns[2] = {0, 0};
        for (uint64_t q = kick_first; q <= kick_last; q++) {
            const unsigned d = g_spu_kick_us[q & 0xFFFF];
            const int h = d >= thr; nk[h]++; us[h] += d;
        }
        std::unordered_map<std::string, uint64_t> locs[2];
        for (auto& kp : kicklog) {
            const int h = g_spu_kick_us[kp.first & 0xFFFF] >= thr;
            char key[96];
            if (kp.second >= g_exe_lo && kp.second < g_exe_hi)
                snprintf(key, sizeof key, "exe rva 0x%llX", (unsigned long long)((kp.second - exe) & ~0xFull));
            else
                snprintf(key, sizeof key, "%s", module_of(kp.second).c_str());
            locs[h][key]++; ns[h]++;
        }
        for (int h = 1; h >= 0; h--) {
            fprintf(f, "\n== kicks %s %.1f ms: %llu kicks, %.3f ms mean, %llu samples\n", h ? "of at least" : "under", s_kick_ms,
                    (unsigned long long)nk[h], nk[h] ? us[h] / 1000.0 / nk[h] : 0.0, (unsigned long long)ns[h]);
            std::vector<std::pair<uint64_t, std::string>> lv;
            for (auto& l : locs[h]) lv.emplace_back(l.second, l.first);
            std::sort(lv.rbegin(), lv.rend());
            for (auto& l : lv)
                fprintf(f, "   %7.3f%%  %s\n", 100.0 * l.first / (ns[h] ? ns[h] : 1), l.second.c_str());
        }
    }
    fclose(f);
    fprintf(stderr, "[hs_prof] wrote %s\n", g_file.c_str());
    return 0;
}

// Timed mode: one report. Trigger mode (HS_PROF=file:<path>): re-armed after
// each report -- every time <path> appears it is deleted and a report written
// to HS_PROF_FILE with _1, _2, ... before the extension.
DWORD WINAPI sampler(LPVOID) {
    if (g_trigger.empty()) {
        while (std::chrono::duration<double>(std::chrono::steady_clock::now() - g_t0).count() < g_start) Sleep(50);
        return sample_once();
    }
    const std::string base = g_file;
    const size_t dot = base.find_last_of('.');
    for (int n = 1;; n++) {
        while (GetFileAttributesA(g_trigger.c_str()) == INVALID_FILE_ATTRIBUTES) Sleep(100);
        DeleteFileA(g_trigger.c_str());
        g_file = dot == std::string::npos ? base + "_" + std::to_string(n)
                                          : base.substr(0, dot) + "_" + std::to_string(n) + base.substr(dot);
        std::fprintf(stderr, "[hs_prof] trigger %d: sampling %.0f s -> %s\n", n, g_secs, g_file.c_str());
        sample_once();
    }
}

void on_start(const char*) {
    const char* s = std::getenv("HS_PROF");
    if (!s || !*s) return;
    if (std::strncmp(s, "file:", 5) == 0) g_trigger = s + 5;
    else g_start = std::atof(s);
    if (const char* d = std::getenv("HS_PROF_SECS")) g_secs = std::atof(d);
    if (const char* o = std::getenv("HS_PROF_FILE")) g_file = o;
    if (const char* t = std::getenv("HS_PROF_THREADS")) {
        std::string s(t);
        for (size_t a = 0; a <= s.size(); ) {
            const size_t c = s.find(',', a);
            const std::string p = s.substr(a, c == std::string::npos ? std::string::npos : c - a);
            if (!p.empty()) g_only.push_back(p);
            if (c == std::string::npos) break;
            a = c + 1;
        }
    }
    g_t0 = std::chrono::steady_clock::now();
    if (HANDLE h = CreateThread(nullptr, 0, sampler, nullptr, 0, nullptr)) CloseHandle(h);
}

const int g_registered = [] {
    PortExtensionCallbacks c{};
    c.start = on_start;
    return port_extension_register(&c);
}();
}  // namespace
#endif
