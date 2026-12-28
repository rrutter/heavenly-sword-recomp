// hs_voicelog.cpp -- HS_VOICELOG=1: one line when the game starts a sound event of its spoken lines, and one when a sound event is asked for and refused (2026-12-27,
// after Shen's line in 5-1's opening was missing in some flights and no log could say which). HS_VOICELOG=2 (PC, finding things out): which methods of the sound library are called.
// The library's methods (FMOD's event system) are called through tables, so they are swapped in the runtime's list of functions: the game's own code is not touched, and with the
// setting off nothing is swapped. US program's addresses; if the table does not hold what is expected, nothing is swapped and a line says so.
#include "port_extension.h"
#include "ppu_recomp.h"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
extern "C" void ppu_register_function(uint64_t addr, void (*fn)(ppu_context*));
namespace {
typedef void (*Fn)(ppu_context*);
constexpr int MAX = 128;
Fn g_was[MAX]; uint32_t g_at[MAX]; char g_tag[MAX]; int g_i[MAX], g_n; std::atomic<unsigned> g_calls[MAX], g_bad[MAX];
double game_clock();
double now() { static const auto t0 = std::chrono::steady_clock::now(); return std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(); }
bool okp(uint32_t p) { return p >= 0x10000 && p < 0xE0000000u; }
bool text(uint32_t p, char* o, int cap)                          // a readable name of three letters and more
{
    if (!okp(p) || !(p < 0x50000000u || p >= 0xD0000000u)) return false;
    int n = 0; for (; n < cap - 1; n++) { const uint8_t c = vm_read8(p + n); if (!c) break; if (c < 32 || c > 126) return false; o[n] = (char)c; }
    o[n] = 0; return n >= 3;
}
bool name_of(uint32_t ev, char* o, int cap) { if (!okp(ev)) return false; const uint32_t i = vm_read32(ev + 0x1C); return okp(i) && text(vm_read32(i + 0x4C), o, cap); }
void probe(int k, ppu_context* ctx)
{
    const uint32_t a[4] = { (uint32_t)ctx->gpr[3], (uint32_t)ctx->gpr[4], (uint32_t)ctx->gpr[5], (uint32_t)ctx->gpr[6] }; g_was[k](ctx); const uint32_t r = (uint32_t)ctx->gpr[3];
    const unsigned n = g_calls[k].fetch_add(1), b = r ? g_bad[k].fetch_add(1) : 99;
    if (n >= 6 && b >= 12) return;
    char s[4][64] = {}, e[64] = {}; for (int i = 1; i < 4; i++) if (!text(a[i], s[i], 64)) s[i][0] = 0;
    if (g_tag[k] == 'E') name_of(a[0], e, 64);
    std::fprintf(stderr, "[voice?] %.2f s %c%d %08X (%08X %s, %08X %s, %08X %s, %08X %s) = %u\n", now(), g_tag[k], g_i[k], g_at[k], a[0], e, a[1], s[1], a[2], s[2], a[3], s[3], r);
}
Fn lifted(uint32_t a) { for (uint64_t i = 0; i < function_table_count; i++) if ((uint32_t)function_table[i].addr == a) return function_table[i].func; return nullptr; }
// HS_VOICELOG=1 and 3. Start (table entry 0) and "give me the event of this name" (group table entry 8), found with =2 on 5-1's opening: GUI_loading_music asked for, set up, started.
// 1: every spoken line ("aivo_...", also "vo_"), and the first three starts of any other name; 3: every start. Refused: the first of each name and error; the game asks again every
// frame for a sound that already plays as often as it may (error 75: 5-1's wind), so the rest is counted, a line every 10 s when a count grew.
int g_mode; std::atomic<unsigned> g_started, g_refused, g_spoken; std::mutex g_m;
struct Name { char n[72]; unsigned err, count, said; } g_names[512]; int g_nn;
unsigned count(const char* n, unsigned err)                      // how often this name came with this error (0 = started), this one included
{
    std::lock_guard<std::mutex> l(g_m);
    for (int i = 0; i < g_nn; i++) if (g_names[i].err == err && !std::strncmp(g_names[i].n, n, 71)) return ++g_names[i].count;
    if (g_nn < 512) { std::snprintf(g_names[g_nn].n, 72, "%s", n); g_names[g_nn].err = err; g_names[g_nn].count = g_names[g_nn].said = 1; g_nn++; return 1; }
    return 1000;
}
bool spoken(const char* n) { return !std::strncmp(n, "aivo_", 5) || !std::strncmp(n, "AIVO_", 5) || !std::strncmp(n, "vo_", 3) || !std::strncmp(n, "VO_", 3); }
extern const char* g_plant;                                     // HS_VOICE_PLANT=<part of a name>: such a sound is never started (PC test: what does a silent line look like in a log). Never in a flight.
void on_start(ppu_context* ctx)
{
    const uint32_t ev = (uint32_t)ctx->gpr[3]; char n[80] = "(no name)"; name_of(ev, n, sizeof n);
    if (g_plant && std::strstr(n, g_plant)) { std::fprintf(stderr, "[voice] %.2f s: PLANTED: '%s' not started on purpose\n", now(), n); ctx->gpr[3] = 75; return; }   // tests only
    g_was[0](ctx); const uint32_t r = (uint32_t)ctx->gpr[3];
    const unsigned k = g_started.fetch_add(1) + 1, c = count(n, r);
    if (r) { g_refused.fetch_add(1); if (c == 1) std::fprintf(stderr, "[voice] %.2f s: '%s' NOT STARTED, error %u\n", now(), n, r); return; }
    if (spoken(n)) { g_spoken.fetch_add(1); std::fprintf(stderr, "[voice] %.2f s: SPOKEN '%s' started (sound %u, the game's clock %.2f s)\n", now(), n, k, game_clock()); }
    else if (g_mode == 3 || c <= 3) std::fprintf(stderr, "[voice] %.2f s: '%s' started (sound %u)%s\n", now(), n, k, c == 3 && g_mode != 3 ? ", from now on only counted" : "");
}
void on_get(ppu_context* ctx)
{
    const uint32_t nm = (uint32_t)ctx->gpr[4], mode = (uint32_t)ctx->gpr[5]; g_was[1](ctx); const uint32_t r = (uint32_t)ctx->gpr[3]; if (!r) return;
    char n[80] = "(no name)"; text(nm, n, sizeof n); g_refused.fetch_add(1);
    if (count(n, r) == 1 || spoken(n)) std::fprintf(stderr, "[voice] %.2f s: %s'%s' asked for and REFUSED, error %u (mode %u)\n", now(), spoken(n) ? "SPOKEN " : "", n, r, mode);
}
void poll1()
{
    static unsigned k; static std::chrono::steady_clock::time_point last; if (k++ & 63) return;
    const auto t = std::chrono::steady_clock::now(); if (t - last < std::chrono::seconds(10)) return;
    last = t; char o[900]; int w = 0; { std::lock_guard<std::mutex> l(g_m);
        for (int i = 0; i < g_nn && w < 780; i++) if (g_names[i].err && g_names[i].count != g_names[i].said) { w += std::snprintf(o + w, sizeof o - w, "%s%s x%u (error %u)", w ? ", " : "", g_names[i].n, g_names[i].count - g_names[i].said, g_names[i].err); g_names[i].said = g_names[i].count; } }
    if (w) std::fprintf(stderr, "[voice] refused again: %s\n", o);
}
void start1(const char*)
{
    static const struct { uint32_t at, code; Fn f; } T[] = { { 0x10229F28, 0x00D681AC, on_start }, { 0x1022A200 + 4 * 8, 0x00D756FC, on_get } };
    for (const auto& x : T) if (vm_read32(vm_read32(x.at)) != x.code || !lifted(x.code)) { std::fprintf(stderr, "[voice] not this program's addresses (%08X): off\n", x.code); return; }
    for (int i = 0; i < 2; i++) { g_was[i] = lifted(T[i].code); ppu_register_function(T[i].code, T[i].f); }
    std::fprintf(stderr, "[voice] on: %s\n", g_mode == 3 ? "every sound event started" : "spoken lines, the first starts of every other sound, refusals");
}
void stop1() { std::fprintf(stderr, "[voice] in all: %u events started, %u lines of them, %u refused\n", g_started.load(), g_spoken.load(), g_refused.load()); }
template <int K> void thunk(ppu_context* ctx) { probe(K, ctx); }
template <int... I> struct seq {}; template <int N, int... I> struct mk : mk<N - 1, N - 1, I...> {}; template <int... I> struct mk<0, I...> { typedef seq<I...> t; };
template <int... I> void fill(Fn* o, seq<I...>) { Fn f[] = { thunk<I>... }; std::memcpy(o, f, sizeof f); }
void start(const char*)
{
    static Fn t[MAX]; fill(t, mk<MAX>::t());
    static const struct { uint32_t at; int n; char tag; } T[] = { { 0x10229F28, 32, 'E' }, { 0x1022A008, 50, 'S' }, { 0x1022A200, 17, 'G' }, { 0x1022A2A0, 10, 'P' } };
    for (const auto& x : T) for (int i = 0; i < x.n && g_n < MAX; i++) {
        const uint32_t code = vm_read32(vm_read32(x.at + 4 * i)); const Fn f = lifted(code); bool have = false; for (int j = 0; j < g_n; j++) have |= g_at[j] == code;
        if (!f || have) continue;
        g_was[g_n] = f; g_at[g_n] = code; g_tag[g_n] = x.tag; g_i[g_n] = i; ppu_register_function(code, t[g_n]); g_n++;
    }
    std::fprintf(stderr, "[voice?] %d methods of the sound library watched\n", g_n);
}
void stop() { for (int k = 0; k < g_n; k++) if (g_calls[k]) std::fprintf(stderr, "[voice?] in all %c%d %08X: %u calls, %u not 0\n", g_tag[k], g_i[k], g_at[k], g_calls[k].load(), g_bad[k].load()); }
// The chatter system's wait (12-27, Shen's missing line). A spoken line has a wait (+0x4C, 60 s in the game's data for all 815) and the time it was last spoken (+0x58, a double, 0.0 when
// loaded). 00B15B24 picks a take of a trigger: a take may be spoken once the game's clock (double at +0x20 of the clock object) has reached last + wait; a trigger with ONE take skips
// the check; if no take may, and all are marked ForceCool, the request is gone, nothing is queued. "Never spoken" is 0.0, so until the clock shows 60 s every line of a trigger with two
// takes or more counts as just spoken: a start that reaches 5-1's opening within that minute loses Shen's line. Here: a line every 5 s. The request itself is not logged (its
// callers are two large functions the game enters for much else; a hook in the lifted code would touch the native set). A silent start shows as: no SPOKEN line. Reads only: the game's rule stays as shipped
// (2026-12-27); a cure is an idea in docs/remaster.md, not code here.
constexpr uint32_t CHAT_MGR = 0x00F04638 + 0x7320, CLOCK = 0x1023072C;      // main's table of contents entry for the manager's pointer; the clock object's pointer
double f64(uint32_t a) { const uint64_t v = vm_read64(a); double f; std::memcpy(&f, &v, 8); return f; }
double game_clock() { const uint32_t o = vm_read32(CLOCK); return okp(o) ? f64(o + 0x20) : -1; }
void chat_poll()
{
    static double next; if (now() < next) return; next = now() + 1.0;      // about 650 takes to walk: once a second, not once a frame
    static double last; static int was; const uint32_t pp = vm_read32(CHAT_MGR), m = okp(pp) ? vm_read32(pp) : 0; const double clock = game_clock(); if (clock < 0) return;
    int triggers = 0, one = 0, takes = 0, never = 0, ready = 0; const uint32_t bl = okp(m) ? vm_read32(m + 0xC) : 0;
    uint32_t b = okp(bl) ? vm_read32(bl) : 0;
    for (int i = 0; i < 400 && okp(b) && b != bl; i++, b = vm_read32(b)) {
        const uint32_t x = vm_read32(b + 8), il = okp(x) ? vm_read32(x + 4) : 0; if (!okp(il)) continue;
        uint32_t n = vm_read32(il);
        for (int k = 0; k < 2000 && okp(n) && n != il; k++, n = vm_read32(n)) {
            const uint32_t t = vm_read32(n + 8), rl = okp(t) ? vm_read32(t + 0xC) : 0; if (!okp(rl)) continue;
            triggers++; one += vm_read32(t + 0x10) == 1; uint32_t r = vm_read32(rl);
            for (int q = 0; q < 200 && okp(r) && r != rl; q++, r = vm_read32(r)) {
                const uint32_t y = vm_read32(r + 8); if (!okp(y)) continue;
                const double l = f64(y + 0x58); uint32_t cw = vm_read32(y + 0x4C); float cool; std::memcpy(&cool, &cw, 4);
                takes++; never += l <= 0; ready += clock >= l + cool;
            }
        }
    }
    const double at = now(); if (at - last < (takes != was ? 0.0 : 5.0)) return;
    last = at; was = takes;
    std::fprintf(stderr, "[chat] %.2f s: the game's clock %.2f s; %d triggers (%d with one take), %d takes, %d never spoken, %d may be spoken now\n", at, clock, triggers, one, takes, never, ready);
}
// The setting is read when the game starts, not while the program loads: on the PS5 hs-env.txt comes in between, so flights 269 and 270 had no log at all. The first line says which it is.
const char* g_plant;
void begin(const char* x)
{
    const char* e = std::getenv("HS_VOICELOG"); g_mode = e && *e >= '1' && *e <= '3' ? *e - '0' : 0; if (!g_mode) return;
    g_plant = std::getenv("HS_VOICE_PLANT"); if (g_plant && !*g_plant) g_plant = nullptr;
    if (g_mode == 2) start(x); else start1(x);
}
void end() { if (g_mode == 2) stop(); else if (g_mode) stop1(); }
void poll() { if (g_mode == 1 || g_mode == 3) { poll1(); chat_poll(); } }
const int g_registered = [] { PortExtensionCallbacks c{}; c.start = begin; c.stop = end; c.frame_poll = poll; return port_extension_register(&c); }();
}  // namespace
