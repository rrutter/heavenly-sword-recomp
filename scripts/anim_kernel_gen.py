"""Generate the soldier animation job's per-track keyframe kernel with the key cache
(2026-12-10): hs_anim_k10ee8() for root 0x10EE8 of module
jobmod_b2bca4270516_e0040.  The output is game code -- never commit it.

0x10EE8 samples one cubic Hermite curve per animation track.  The lifted loop is
software-pipelined: iteration i stores track i, decodes track i+1 and loads the
indices of track i+2.  This script unrolls the plain native tree of the root
(prologue + loop body) into SSA, takes the backward slice of one track's output
store, and splits it:

  pre    address arithmetic + the loads the decode needs (always run)
  decode everything that depends only on loaded key data  (skipped on a cache hit)
  call   the per-soldier part: time, segment, curve, store  (always run)

The cache key is every value the decode reads from outside itself (the loaded
quads, two alignment/shift values); the cached value is every decode value the
per-call part reads.  Each statement is the lifted statement with the same helper,
so the bits are the same.  The kernel runs tracks 0..n-4, then shifts the root's
arguments so the lifted code runs the last three tracks itself: the registers it
leaves are the lifted code's own.

Loads see stores exactly as in the pipelined order (a two-entry undo log: the
index loads of track t run before the stores of t-1 and t-2 in the original,
the decode loads before the store of t-1).

Usage: anim_kernel_gen.py <tree .c of root 10EE8, one root only> <out .c>
"""
import os, re, sys
from collections import Counter

SC, U = 4, 6          # slice the store of body copy 4 of a 6-copy unroll
TAIL = int(os.environ.get("AK_TAIL", "3"))   # tracks left to the lifted code (3 = the depth of its pipeline; fewer only as far as check mode proves the registers it leaves)
PAIR = os.environ.get("AK_PAIR", "1") == "1"   # two tracks per iteration

def load_root(path):
    s = open(path, encoding="utf-8").read().split("\n")
    a = next(i for i, l in enumerate(s) if l.startswith("int nt_b2bca427_10EE8(spu_context* ctx)"))
    b = next(i for i in range(a, len(s)) if s[i] == "}")
    return s[a:b + 1]

def main():
    fn = load_root(sys.argv[1])
    lab = {l.strip(): i for i, l in enumerate(fn) if re.match(r'\s+L_[0-9A-F]+:;$', l)}
    i0 = lab["L_10EE8:;"] + 1; i1 = lab["L_11570:;"]
    tail = [i for i, l in enumerate(fn) if l.strip() == "if (r_6._u32[0] != 0) goto L_11570;"]
    assert len(tail) == 1; i2 = tail[0]
    rx_as = re.compile(r'^r_(\d+) = (.*);$'); rx_wr = re.compile(r'^NT_WR\((.*), r_(\d+)\);$')

    def parse(a, b):
        out = []
        for i in range(a, b):
            l = fn[i].strip()
            if not l or l.startswith(("NT_INTCHK", "NT_CNT", "L_", "uint32_t ak_f5", "if (ak_on)", "ak_on = ")) or l.startswith("if (r_13._u32[0] == 0)"):
                continue
            m = rx_as.match(l)
            if m:
                out.append(dict(n=i, dst=int(m.group(1)), expr=m.group(2),
                                uses=[int(x) for x in re.findall(r'r_(\d+)', m.group(2))],
                                kind="rd" if m.group(2).startswith("NT_RD(") else "op"))
                continue
            m = rx_wr.match(l)
            if m:
                out.append(dict(n=i, dst=None, expr=l, uses=[int(x) for x in re.findall(r'r_(\d+)', l)], kind="wr"))
                continue
            raise SystemExit("anim_kernel_gen: cannot parse: %s" % l)
        return out

    P, B = parse(i0, i1), parse(i1, i2)
    prog = [("P", 0, s) for s in P] + [("B", c, s) for c in range(U) for s in B]
    cur, inst = {}, []
    for k, (cp, c, s) in enumerate(prog):
        inst.append(dict(cp=cp, c=c, s=s, deps=[cur.get(r, ("in", r)) for r in s["uses"]]))
        if s["dst"] is not None:
            cur[s["dst"]] = k

    def is_out_store(k):
        x = inst[k]; return x["s"]["kind"] == "wr" and "r_1._u32" not in x["s"]["expr"]
    tgt = [k for k in range(len(inst)) if is_out_store(k) and inst[k]["cp"] == "B" and inst[k]["c"] == SC]
    assert len(tgt) == 1, tgt
    need, st = set(), [tgt[0]]
    while st:
        k = st.pop()
        if k in need: continue
        need.add(k)
        st += [d for d in inst[k]["deps"] if not isinstance(d, tuple)]
    S = sorted(need)

    def stage(k):        # 2: index stage (track t+2), 1: decode stage, 0: store stage
        x = inst[k]; return None if x["cp"] == "P" else SC - x["c"]
    def is_const_load(k):
        return inst[k]["s"]["kind"] == "rd" and re.match(r'NT_RD\(0x[0-9A-F]+\)$', inst[k]["s"]["expr"])
    IND = {"spu_a(r_5, r_19)", "spu_a(r_2, r_18)"}
    ind = {k for k in S if inst[k]["s"]["expr"] in IND}
    # per-call loads: time window (t0, t1) and output index -- the loads of the store stage
    T_LOADS = {k for k in S if inst[k]["s"]["kind"] == "rd" and not is_const_load(k) and stage(k) == 0}
    # key loads: every other non-constant load of the track
    K_LOADS = {k for k in S if inst[k]["s"]["kind"] == "rd" and not is_const_load(k) and stage(k) in (1, 2)}
    assert len(T_LOADS) == 3 and len(K_LOADS) == 13, (len(T_LOADS), len(K_LOADS))

    memo = {}
    def cls(k):
        if k in memo: return memo[k]
        if k in T_LOADS: r = "T"
        elif is_const_load(k): r = "C"
        elif k in K_LOADS: r = "D"
        else:
            cs = set()
            for d in inst[k]["deps"]:
                if isinstance(d, tuple): cs.add("T" if d[1] in (3, 14) else "A")
                else: cs.add(cls(d))
            r = "T" if "T" in cs else "D" if "D" in cs else "A" if "A" in cs else "C"
        memo[k] = r; return r
    sys.setrecursionlimit(100000)
    for k in S: cls(k)

    # key path: the key loads and what their addresses need; plus the two narrowing ops
    Kp, st = set(), list(K_LOADS)
    while st:
        k = st.pop()
        if k in Kp: continue
        Kp.add(k)
        st += [d for d in inst[k]["deps"] if not isinstance(d, tuple) and cls(d) == "D"]
    for k in S:
        e = inst[k]["s"]["expr"]
        if cls(k) == "D" and k not in Kp and re.match(r'spu_andi\(r_\d+, (15|127)\)$', e):
            d = inst[k]["deps"][0]
            if not isinstance(d, tuple) and d in Kp and inst[d]["s"]["kind"] != "rd":
                Kp.add(k)        # r & 15 of an address, r & 127 of a bit offset: key on the narrow value
    Dp = [k for k in S if cls(k) == "D" and k not in Kp]
    Dset = set(Dp)
    key_in = []
    for k in Dp:
        for d in inst[k]["deps"]:
            if isinstance(d, tuple): raise SystemExit("decode reads live-in r_%d directly" % d[1])
            if d not in Dset and cls(d) != "C" and d not in key_in: key_in.append(d)
    const_in = sorted({d for k in Dp for d in inst[k]["deps"] if not isinstance(d, tuple) and cls(d) == "C"})
    front = sorted({d for k in S if k not in Dset for d in inst[k]["deps"] if not isinstance(d, tuple) and d in Dset})
    for k in front: assert cls(k) == "D"
    counts = Counter(cls(k) for k in S)

    hoist = [k for k in S if (inst[k]["cp"] == "P" or cls(k) == "C") and k not in ind]
    pre = [k for k in S if k not in hoist and k not in ind and (cls(k) == "A" or k in Kp)]
    call = [k for k in S if k not in hoist and k not in ind and cls(k) == "T"]
    assert len(hoist) + len(pre) + len(Dp) + len(call) + len(ind) == len(S)
    for k in hoist:
        for d in inst[k]["deps"]:
            assert isinstance(d, tuple) or d in hoist or d in ind, ("hoisted reads per-track", inst[k]["s"])
    # induction: the r_5 / r_2 values the track reads, and their initial values
    used_ind = sorted({d for k in S if k not in ind for d in inst[k]["deps"] if not isinstance(d, tuple) and d in ind})
    assert len(used_ind) == 2, used_ind
    def chain_root(k):
        while k in ind:
            k = inst[k]["deps"][0]
        return k
    ivar = {}
    for k in used_ind:
        r = inst[k]["s"]["dst"]; ivar[k] = "p%d" % r
    inits = {ivar[k]: chain_root(k) for k in used_ind}
    strides = {}
    for k in used_ind:
        d = inst[k]["deps"][1]; assert d in hoist; strides[ivar[k]] = d
    # the number of increments the track's value has had must be the track number (SC)
    for k in used_ind:
        n, j = 0, k
        while j in ind: n += 1; j = inst[j]["deps"][0]
        assert n == SC, (inst[k]["s"]["expr"], n)

    SFX = {"": ("t", "p5", "p2")}
    cur_sfx = [""]
    spec = [False]     # look-ahead copy of the per-track pre: plain loads (used for a prefetch only)
    def name(k):
        sfx = cur_sfx[0]
        if k in ind: return SFX[sfx][1] if ivar[k] == "p5" else SFX[sfx][2]
        if k in hoist: return "h%d" % k
        return "v%d%s" % (k, sfx)
    def expr(k):
        s = inst[k]["s"]; e = s["expr"]; deps = inst[k]["deps"]; it = iter(deps)
        def sub(m):
            d = next(it)
            if isinstance(d, tuple): return "(*a%d)" % d[1]
            return name(d)
        e2 = re.sub(r'r_\d+', sub, e)
        tv = SFX[cur_sfx[0]][0]
        if s["kind"] == "rd":
            m = re.match(r'NT_RD\((.*)\)$', e2); a = m.group(1)
            if is_const_load(k) or spec[0]: return "nt_rd(ls, %s)" % a
            return "ak_ld(&akh, ls, %s, (int)(%s) - %d)" % (a, tv, stage(k))
        if s["kind"] == "wr":
            m = re.match(r'NT_WR\((.*), (\w+)\);$', e2); return "ak_st(&akh, ls, %s, %s, (int)(%s));" % (m.group(1), m.group(2), tv)
        return e2
    def rd_addr(k):        # the address operand of a load, as an expression
        e = inst[k]["s"]["expr"]; it = iter(inst[k]["deps"])
        def sub(m):
            d = next(it)
            if isinstance(d, tuple): return "(*a%d)" % d[1]
            return name(d)
        return re.match(r'NT_RD\((.*)\)$', re.sub(r'r_\d+', sub, e)).group(1)
    def line(k, decl=True):
        if inst[k]["s"]["kind"] == "wr": return "        " + expr(k)
        return "        %s%s = %s;" % ("u128 " if decl else "", name(k), expr(k))
    store_k = [k for k in call if inst[k]["s"]["kind"] == "wr"]; assert len(store_k) == 1; store_k = store_k[0]
    tload = [k for k in call if k in T_LOADS]
    trest = [k for k in call if k not in T_LOADS and k != store_k]
    def store_addr(k):     # the address operand of the output store, as an expression
        m = re.match(r'ak_st\(&akh, ls, (.*), (\w+), \(int\)\(.*\)\);$', expr(k)); return m.group(1)
    def load_addr(k):
        m = re.match(r'ak_ld\(&akh, ls, (.*), \(int\)\(.*\) - \d+\)$', expr(k)); return m.group(1)

    def part_pre(): return [line(k) for k in pre]
    def part_lookup():
        o = ["        u128 %s;" % ", ".join(name(k) for k in front), "        uint32_t key%s[AK_NK * 4];" % cur_sfx[0]]
        for i, k in enumerate(key_in): o.append("        memcpy(key%s + %d, %s._u32, 16);" % (cur_sfx[0], 4 * i, name(k)))
        o.append("        ak_ent* e%s = ak_tab ? &ak_tab[ak_hash(key%s)] : 0;" % (cur_sfx[0], cur_sfx[0]))
        o.append("        const int hit%s = e%s && e%s->gen == ak_gen && !memcmp(e%s->key, key%s, sizeof key%s);" % ((cur_sfx[0],) * 6))
        o.append("        u128 fc%s[AK_NF]; if (hit%s) memcpy(fc%s, e%s->f, sizeof fc%s);   /* copied now: the other track of the pair may refill this slot */" % ((cur_sfx[0],) * 5))
        return o
    def part_ahead(sfx_list):
        # The key cache entry of a later track, asked for early: the track's key from plain loads (it may
        # be stale if a store lands in between: it only chooses what to prefetch), hashed, six lines.
        o = []; keep = cur_sfx[0]; spec[0] = True
        for x in sfx_list:
            cur_sfx[0] = x; o.append("            {")
            for k in pre: o.append("        " + line(k))
            o.append("                uint32_t keyp[AK_NK * 4];")
            for i, k in enumerate(key_in): o.append("                memcpy(keyp + %d, %s._u32, 16);" % (4 * i, name(k)))
            o.append("                const char* pe = (const char*)&ak_tab[ak_hash(keyp)];")
            o.append("                __builtin_prefetch(pe + 256); __builtin_prefetch(pe); __builtin_prefetch(pe + 64); __builtin_prefetch(pe + 128);"
                     " __builtin_prefetch(pe + 192); __builtin_prefetch(pe + sizeof(ak_ent) - 1);")
            o.append("            }")
        spec[0] = False; cur_sfx[0] = keep
        return o
    def part_probe():      # the lookup with the key and its slot already worked out (carried look-ahead)
        x = cur_sfx[0]
        return ["            u128 %s;" % ", ".join(name(k) for k in front),
                "            ak_ent* e%s = &ak_tab[hx%s];" % (x, x),
                "            const int hit%s = e%s->gen == ak_gen && !memcmp(e%s->key, key%s, sizeof key%s);" % ((x,) * 5),
                "            u128 fc%s[AK_NF]; if (hit%s) memcpy(fc%s, e%s->f, sizeof fc%s);" % ((x,) * 5)]
    def part_decode():
        x = cur_sfx[0]; o = ["        if (hit%s && mode != 2) {" % x]
        for i, k in enumerate(front): o.append("            %s = fc%s[%d];" % (name(k), x, i))
        o.append("            hits++;")
        o.append("        } else {")
        for k in Dp: o.append("    " + line(k, decl=k not in front))
        o.append("            if (hit%s) { hits++; if (%s) bad++; }" % (x, " || ".join("memcmp(&fc%s[%d], &%s, 16)" % (x, i, name(k)) for i, k in enumerate(front))))
        o.append("            else if (e%s) { memcpy(e%s->key, key%s, sizeof key%s);%s e%s->gen = ak_gen; miss++; }"
                 % (x, x, x, x, "".join(" e%s->f[%d] = %s;" % (x, i, name(k)) for i, k in enumerate(front)), x))
        o.append("            else miss++;")
        o.append("        }")
        return o
    def part_tload(decl=True): return [line(k, decl) for k in tload]
    def part_trest(decl=True): return [line(k, decl) for k in trest]
    def part_store(): return [line(store_k)]

    nk = len(key_in); nf = len(front)
    o = []
    w = o.append
    w("/* generated by scripts/anim_kernel_gen.py from the plain native tree of root 0x10EE8 -- game code, never commit */")
    w("/* slice of track %d: hoisted %d, per-track pre %d, decode %d (skipped on a hit), per-call %d; key %d quads, cached %d quads */"
      % (SC, len(hoist), len(pre), len(Dp), len(call), nk, nf))
    w('#include "spu_context.h"\n#include "spu_helpers.h"\n#include <stdio.h>\n#include <stdlib.h>\n#include <string.h>')
    w('#if defined(_MSC_VER)\n#  define AK_TLS __declspec(thread)\n#else\n#  define AK_TLS __thread\n#endif')
    w("extern int hs_jobnt_anim_fast;")
    w("static inline u128 nt_rd(const uint8_t* ls, uint32_t a) { u128 v; a &= 0x3FFF0u; uint32_t x[4]; memcpy(x, ls + a, 16);\n"
      "    for (int i = 0; i < 4; i++) v._u32[i] = __builtin_bswap32(x[i]); return v; }")
    w("static inline void nt_wr(uint8_t* ls, uint32_t a, u128 v) { a &= 0x3FFF0u; uint32_t x[4];\n"
      "    for (int i = 0; i < 4; i++) x[i] = __builtin_bswap32(v._u32[i]); memcpy(ls + a, x, 16); }")
    w("/* stores of the last two tracks, with the quad each one replaced: a load of track t at stage s sees exactly the stores of tracks < t-s */")
    w("/* ak_hist: per kernel call, a local of hs_anim_k10ee8 (thread-locals before flight 204: on the PS5 each access was an emulated-TLS call, 2.5 M a second in 5-1) */")
    w("typedef struct { uint32_t sa[2]; int si[2]; u128 old[2]; } ak_hist; static unsigned long long ak_alias;")
    w("static inline u128 ak_ld(ak_hist* h, const uint8_t* ls, uint32_t a, int bound) {\n"
      "    a &= 0x3FFF0u;\n"
      "    if (h->si[1] >= bound && a == h->sa[1]) { __atomic_add_fetch(&ak_alias, 1, __ATOMIC_RELAXED); return h->old[1]; }\n"
      "    if (h->si[0] >= bound && a == h->sa[0]) { __atomic_add_fetch(&ak_alias, 1, __ATOMIC_RELAXED); return h->old[0]; }\n"
      "    return nt_rd(ls, a); }")
    w("static inline void ak_st(ak_hist* h, uint8_t* ls, uint32_t a, u128 v, int idx) {\n"
      "    a &= 0x3FFF0u; h->sa[1] = h->sa[0]; h->si[1] = h->si[0]; h->old[1] = h->old[0]; h->sa[0] = a; h->si[0] = idx; h->old[0] = nt_rd(ls, a);\n"
      "    nt_wr(ls, a, v); }")
    w("#define AK_NK %d\n#define AK_NF %d\n#define AK_NC %d" % (nk, nf, max(1, len(const_in))))
    w("typedef struct { uint32_t key[AK_NK * 4]; u128 f[AK_NF]; uint32_t gen; } ak_ent;")
    w("/* this thread's key cache, in one thread-local whose address the kernel takes once a call (flight 204) */")
    w("typedef struct { ak_ent* tab; uint32_t bits, gen; u128 cst[AK_NC]; } ak_thr; static AK_TLS ak_thr ak_t;")
    w("static inline uint32_t ak_hash_b(const uint32_t* key, uint32_t bits) {\n"
      "    uint64_t k8[AK_NK * 2]; memcpy(k8, key, sizeof k8);\n"
      "    uint64_t h0 = 0x9E3779B97F4A7C15ull, h1 = 0xC2B2AE3D27D4EB4Full, h2 = 0x165667B19E3779F9ull, h3 = 0x27D4EB2F165667C5ull;\n"
      "    for (int i = 0; i + 3 < AK_NK * 2; i += 4) { h0 = (h0 ^ k8[i]) * 0xBF58476D1CE4E5B9ull; h1 = (h1 ^ k8[i + 1]) * 0x94D049BB133111EBull;\n"
      "        h2 = (h2 ^ k8[i + 2]) * 0xBF58476D1CE4E5B9ull; h3 = (h3 ^ k8[i + 3]) * 0x94D049BB133111EBull; }\n"
      "    uint64_t h = h0 ^ (h1 >> 17 | h1 << 47) ^ (h2 >> 31 | h2 << 33) ^ (h3 >> 43 | h3 << 21); h ^= h >> 29; h *= 0xBF58476D1CE4E5B9ull; h ^= h >> 32;\n"
      "    return (uint32_t)h & ((1u << bits) - 1); }")
    w("static unsigned long long ak_calls, ak_tracks, ak_hits, ak_miss, ak_bad, ak_skip, ak_flush, ak_pf_n, ak_pf_redo;")
    w("static int ak_mode(void) { static int m = -1; if (m < 0) { const char* e = getenv(\"HS_ANIM_KEYCACHE\"); m = e ? atoi(e) : 1; } return m; }")
    w("static void ak_report(void) {\n"
      "    fprintf(stderr, \"[anim-native] key cache (mode %d): calls %llu, tracks %llu, hits %llu (%.1f%%), misses %llu, \"\n"
      "        \"declined %llu, flushes %llu, load-after-store fixes %llu, HIT MISMATCHES %llu; entries asked for early %llu (early keys redone %llu)\\n\", ak_mode(), ak_calls, ak_tracks, ak_hits,\n"
      "        ak_tracks ? 100.0 * ak_hits / ak_tracks : 0.0, ak_miss, ak_skip, ak_flush, ak_alias, ak_bad, ak_pf_n, ak_pf_redo); }")
    w("/* HS_ANIM_KERNEL_TAIL=1..3: tracks left to the lifted code (default %d = the depth of its pipeline). */" % TAIL)
    w("static uint32_t ak_tail(void) { static int v = -1; if (v < 0) { const char* e = getenv(\"HS_ANIM_KERNEL_TAIL\"); int x = e ? atoi(e) : %d;\n"
      "    if (x < 1 || x > 3) x = %d; if (x != %d) fprintf(stderr, \"[anim-native] sampler kernel leaves %%d track(s) to the lifted code\\n\", x); v = x; } return (uint32_t)v; }" % (TAIL, TAIL, TAIL))
    w("/* HS_ANIM_KEYCACHE_PF=1: ask for the next pair's key cache entries one pair early; _PF_AB=<s>: in turns ([akpf-ab] on|off). */")
    w("static int ak_pf_on = -1, ak_pf_ab, ak_pf_last = -1, ak_pf_force;")
    w("#include <time.h>")
    w("static int ak_pf(void) {\n"
      "    int on = ak_pf_on;\n"
      "    if (__builtin_expect(on < 0, 0)) { const char* e = getenv(\"HS_ANIM_KEYCACHE_PF\"); on = e ? atoi(e) : 0; if (on < 0 || on > 2) on = 0;\n"
      "        e = getenv(\"HS_ANIM_KEYCACHE_PF_AB\"); ak_pf_ab = e ? atoi(e) : 0; e = getenv(\"HS_ANIM_KEYCACHE_PF_REDO\"); ak_pf_force = e && atoi(e);\n"
      "        if (on) fprintf(stderr, \"[anim-native] key cache look-ahead is on%s%s\\n\", on == 2 ? \", carried\" : \"\", ak_pf_ab > 0 ? \" (in turns)\" : \"\"); ak_pf_on = on; }\n"
      "    if (!on) return 0;\n"
      "    if (ak_pf_ab > 0) {   /* the clock is a system call on the PS5: once in 256 calls a thread */\n"
      "        static AK_TLS unsigned t_n;\n"
      "        if ((t_n++ & 255u) && ak_pf_last >= 0) return !__atomic_load_n(&ak_pf_last, __ATOMIC_RELAXED);\n"
      "        struct timespec ts;\n"
      "#if defined(_WIN32)\n"
      "        timespec_get(&ts, TIME_UTC);\n"
      "#else\n"
      "        clock_gettime(CLOCK_MONOTONIC, &ts);\n"
      "#endif\n"
      "        const int w = (int)((ts.tv_sec / ak_pf_ab) & 1);\n"
      "        if (__atomic_exchange_n(&ak_pf_last, w, __ATOMIC_RELAXED) != w) fprintf(stderr, \"[akpf-ab] %s\\n\", w ? \"off\" : \"on\");\n"
      "        if (w) return 0;\n"
      "    }\n"
      "    return on; }")
    w("static unsigned long long ak_why[4];")
    w("static void ak_decline(int why) { unsigned long long c = __atomic_add_fetch(&ak_skip, 1, __ATOMIC_RELAXED); __atomic_add_fetch(&ak_why[why], 1, __ATOMIC_RELAXED);\n"
      "    if ((c & 0x3FFFFu) == 0 || c == 1000) fprintf(stderr, \"[anim-native] key cache declined %llu calls: few tracks %llu, interrupt %llu, splat %llu, stride %llu\\n\", c, ak_why[0], ak_why[1], ak_why[2], ak_why[3]); }")
    w("")
    args = ", ".join("u128* a%d" % r for r in range(3, 15))
    w("/* inside the kernel these names are the fields of this thread's ak_t, through akT */")
    w("#define ak_tab (akT->tab)\n#define ak_bits (akT->bits)\n#define ak_gen (akT->gen)\n#define ak_const (akT->cst)\n#define ak_hash(k) ak_hash_b((k), akT->bits)")
    w("int hs_anim_k10ee8(spu_context* ctx, uint8_t* ls, %s, uint32_t* fix5)\n{" % args)
    w("    ak_thr* akT = &ak_t;   /* one thread-local lookup a call; the empty asm keeps the compiler from asking again at every use */")
    w("#if defined(__GNUC__) || defined(__clang__)\n    __asm__(\"\" : \"+r\"(akT));\n#endif")
    w("    if (!__atomic_load_n(&hs_jobnt_anim_fast, __ATOMIC_RELAXED)) return 0;")
    w("    const uint32_t n = a13->_u32[0];")
    w("    const uint32_t tail = fix5 ? ak_tail() : 0;   /* no fix5: the whole function (hs_anim_full10ee8), nothing left to the tree */")
    w("    if (n <= tail + (fix5 != 0)) { ak_decline(0); return 0; }")
    w("    if (ctx->int_enable && (ctx->event_status & ctx->event_mask)) { ak_decline(1); return 0; }")
    w("    int mode = ak_mode();")
    # hoisted
    w("    /* per call: constants and the arguments as the prologue spreads them */")
    for k in hoist: w(line(k).replace("        ", "    ", 1))
    for v, k in inits.items(): w("    u128 %s = %s;" % (v, name(k)))
    # the argument splat must be "word 0 to all lanes" for the argument shift below
    shuf = [k for k in hoist if inst[k]["s"]["expr"] == "NT_RD(0x14F20)"]
    assert len(shuf) == 1
    w("    { static const uint32_t want[4] = { 0x00010203u, 0x00010203u, 0x00010203u, 0x00010203u };")
    w("      if (memcmp(%s._u32, want, 16)) { ak_decline(2); return 0; } }" % name(shuf[0]))
    s5 = name(strides["p5"]); s2 = name(strides["p2"])
    w("    if (%s._u32[0] != 0xFFFFFFFFu || %s._u32[3] != 0) { ak_decline(3); return 0; }" % (s5, s5))
    w("    if (fix5) *fix5 = (*a10)._u32[0];   /* lane 3 of the r_5 vector is r10 and never moves: the root puts it back at its exit */")
    # cache set-up and the constants the decode reads
    w("    if (mode && !ak_tab) { const char* e = getenv(\"HS_ANIM_KEYCACHE_BITS\"); ak_bits = e ? (uint32_t)atoi(e) : 12;")
    w("        if (ak_bits < 8 || ak_bits > 22) ak_bits = 12; ak_tab = (ak_ent*)calloc((size_t)1 << ak_bits, sizeof(ak_ent)); ak_gen = 1; }")
    w("    if (mode && ak_tab) {")
    for i, k in enumerate(const_in):
        w("        if (memcmp(&ak_const[%d], &%s, 16)) { ak_const[%d] = %s; ak_gen++; __atomic_add_fetch(&ak_flush, 1, __ATOMIC_RELAXED); }" % (i, name(k), i, name(k)))
    w("    }")
    w("    const uint32_t m = n - tail;")
    w("    ak_hist akh; memset(&akh, 0, sizeof akh); akh.si[0] = akh.si[1] = -100; unsigned long long hits = 0, miss = 0, bad = 0;")
    w("    if (!(mode && ak_tab)) mode = 0;")
    w("    const int pf = mode ? ak_pf() : 0; unsigned long long pfn = 0, pfredo = 0;")
    w("    uint32_t t = 0;")
    if PAIR:
        SFX["_a"] = ("t", "p5", "p2"); SFX["_b"] = ("t + 1", "p5b", "p2b")
        SFX["_c"] = ("t + 2", "p5c", "p2c"); SFX["_d"] = ("t + 3", "p5d", "p2d")
        s5n = name(strides["p5"]); s2n = name(strides["p2"])
        pre_ld = [k for k in pre if inst[k]["s"]["kind"] == "rd" and not is_const_load(k)]; NL = len(pre_ld)
        def keyhash(x, ind):
            o = []
            for i, k in enumerate(key_in): o.append("%smemcpy(key%s + %d, %s._u32, 16);" % (ind, x, 4 * i, name(k)))
            o.append("%shx%s = ak_hash(key%s);" % (ind, x, x)); return o
        # ---- HS_ANIM_KEYCACHE_PF=2: the look-ahead with the key work done once ----
        w("    /* Carried look-ahead: the key of the pair after this one is worked out with plain loads while this pair is")
        w("     * being done (its entries are asked for at once), and is this pair's key in the next round. The lifted")
        w("     * pipeline read those quads that early too, except that it saw the store of track t (for the decode loads")
        w("     * of t+2 and the index loads of t+3) and of t+1 (for the decode loads of t+3): if either of this pair's")
        w("     * two stores lands on a quad the early key read, the key is worked out again the ordinary way. */")
        w("    if (pf == 2 && t + 1 < m) {")
        w("        u128 p5b = spu_a(p5, %s), p2b = spu_a(p2, %s);" % (s5n, s2n))
        for x in ("_a", "_b"):
            cur_sfx[0] = x; [w(l) for l in part_pre()]
        w("        uint32_t key_a[AK_NK * 4], key_b[AK_NK * 4], key_c[AK_NK * 4], key_d[AK_NK * 4], hx_a, hx_b, hx_c = 0, hx_d = 0, la_c[%d], la_d[%d];" % (NL, NL))
        for x in ("_a", "_b"):
            cur_sfx[0] = x; [w(l) for l in keyhash(x, "        ")]
        for x in ("_c", "_d"):
            cur_sfx[0] = x; w("        u128 %s;" % ", ".join(name(k) for k in pre))
        w("        for (;;) {")
        for x in ("_a", "_b"):
            cur_sfx[0] = x; [w(l) for l in part_probe()]
        w("            const int more = t + 3 < m;")
        w("            if (more) {")
        w("                const u128 p5c = spu_a(p5b, %s), p2c = spu_a(p2b, %s);" % (s5n, s2n))
        w("                const u128 p5d = spu_a(p5c, %s), p2d = spu_a(p2c, %s);" % (s5n, s2n))
        spec[0] = True
        for x in ("_c", "_d"):
            cur_sfx[0] = x
            for k in pre: w("        " + line(k, decl=False))
            for i, k in enumerate(pre_ld): w("                la%s[%d] = (uint32_t)(%s) & 0x3FFF0u;" % (x, i, rd_addr(k)))
            [w(l) for l in keyhash(x, "                ")]
            w("                { const char* pe = (const char*)&ak_tab[hx%s]; __builtin_prefetch(pe + 256); __builtin_prefetch(pe); __builtin_prefetch(pe + 64);"
              " __builtin_prefetch(pe + 128); __builtin_prefetch(pe + 192); __builtin_prefetch(pe + sizeof(ak_ent) - 1); }" % x)
        spec[0] = False
        w("                pfn += 2;")
        w("            }")
        for part in (part_decode, part_tload, part_trest):
            for x in ("_a", "_b"):
                cur_sfx[0] = x; [w("    " + l) for l in part()]
        cur_sfx[0] = "_a"; [w("    " + l) for l in part_store()]; sa = store_addr(store_k)
        cur_sfx[0] = "_b"; sb = store_addr(store_k)
        w("            if (%s) {" % " || ".join("(((%s) ^ (%s)) & 0x3FFF0u) == 0" % (load_addr(k), sa) for k in tload))
        for l in part_tload(False) + part_trest(False): w("        " + l)
        w("            }")
        [w("    " + l) for l in part_store()]
        w("            const uint32_t sta = (uint32_t)(%s) & 0x3FFF0u, stb = (uint32_t)(%s) & 0x3FFF0u;" % (sa, sb))
        w("            t += 2; p5 = spu_a(p5b, %s); p2 = spu_a(p2b, %s);" % (s5n, s2n))
        w("            if (!more) break;")
        w("            p5b = spu_a(p5, %s); p2b = spu_a(p2, %s);" % (s5n, s2n))
        w("            int touched = 0;")
        w("            for (int i = 0; i < %d; i++) touched |= (la_c[i] == sta) | (la_c[i] == stb) | (la_d[i] == sta) | (la_d[i] == stb);" % NL)
        w("            if (__builtin_expect(touched | ak_pf_force, 0)) {   /* HS_ANIM_KEYCACHE_PF_REDO=1: always (to test this path) */")
        w("                pfredo++;")
        for x in ("_a", "_b"):
            cur_sfx[0] = x
            for k in pre: w("        " + line(k, decl=False))
        for x in ("_a", "_b"):
            cur_sfx[0] = x; [w(l) for l in keyhash(x, "                ")]
        w("            } else {")
        for x, y in (("_a", "_c"), ("_b", "_d")):
            vs = []
            for k in pre:
                cur_sfx[0] = x; a = name(k); cur_sfx[0] = y; b = name(k); vs.append("%s = %s;" % (a, b))
            w("                " + " ".join(vs))
            w("                memcpy(key%s, key%s, sizeof key%s); hx%s = hx%s;" % (x, y, x, x, y))
        w("            }")
        w("        }")
        w("    }")
        w("    /* two tracks at a time: their per-call math overlaps (the lifted loop overlapped them too) */")
        w("    for (; t + 1 < m; t += 2) {")
        w("        u128 p5b = spu_a(p5, %s), p2b = spu_a(p2, %s);" % (name(strides["p5"]), name(strides["p2"])))
        for x in ("_a", "_b"):
            cur_sfx[0] = x; [w(l) for l in part_pre()]
        for x in ("_a", "_b"):
            cur_sfx[0] = x; [w(l) for l in part_lookup()]
        w("        if (pf == 1 && t + 3 < m) {   /* the pair after this one: its entries arrive while this pair is worked */")
        w("            const u128 p5c = spu_a(p5b, %s), p2c = spu_a(p2b, %s);" % (name(strides["p5"]), name(strides["p2"])))
        w("            const u128 p5d = spu_a(p5c, %s), p2d = spu_a(p2c, %s);" % (name(strides["p5"]), name(strides["p2"])))
        [w(l) for l in part_ahead(("_c", "_d"))]
        w("            pfn += 2;")
        w("        }")
        for x in ("_a", "_b"):
            cur_sfx[0] = x; [w(l) for l in part_decode()]
        for x in ("_a", "_b"):
            cur_sfx[0] = x; [w(l) for l in part_tload()]
        for x in ("_a", "_b"):
            cur_sfx[0] = x; [w(l) for l in part_trest()]
        cur_sfx[0] = "_a"; [w(l) for l in part_store()]; sa = store_addr(store_k)
        cur_sfx[0] = "_b"
        w("        /* track t+1 read its time window and index before track t's store landed: redo it if that store hit them */")
        w("        if (%s) {" % " || ".join("(((%s) ^ (%s)) & 0x3FFF0u) == 0" % (load_addr(k), sa) for k in tload))
        for l in part_tload(False) + part_trest(False): w("    " + l)
        w("        }")
        [w(l) for l in part_store()]
        w("        p5 = spu_a(p5b, %s); p2 = spu_a(p2b, %s);" % (name(strides["p5"]), name(strides["p2"])))
        w("    }")
    cur_sfx[0] = ""
    w("    for (; t < m; t++) {")
    for part in (part_pre, part_lookup, part_decode, part_tload, part_trest, part_store): [w(l) for l in part()]
    for v in ("p5", "p2"): w("        %s = spu_a(%s, %s);" % (v, v, name(strides[v])))
    w("    }")
    w("    /* the lifted code runs the last tracks: advance the per-track pointers and the count by m tracks */")
    w("    a8->_u32[0] += m * %s._u32[0]; a4->_u32[0] += m * %s._u32[1]; a5->_u32[0] += m * %s._u32[2]; a6->_u32[0] += m * %s._u32[3];" % (s2, s2, s2, s2))
    w("    a13->_u32[0] += m * %s._u32[0]; a10->_u32[0] += m * %s._u32[1]; a12->_u32[0] += m * %s._u32[2];" % (s5, s5, s5))
    w("    __atomic_add_fetch(&ak_tracks, m, __ATOMIC_RELAXED); __atomic_add_fetch(&ak_hits, hits, __ATOMIC_RELAXED);")
    w("    __atomic_add_fetch(&ak_miss, miss, __ATOMIC_RELAXED); if (bad) __atomic_add_fetch(&ak_bad, bad, __ATOMIC_RELAXED);")
    w("    if (pfn) __atomic_add_fetch(&ak_pf_n, pfn, __ATOMIC_RELAXED);")
    w("    if (pfredo) __atomic_add_fetch(&ak_pf_redo, pfredo, __ATOMIC_RELAXED);")
    w("    { unsigned long long c = __atomic_add_fetch(&ak_calls, 1, __ATOMIC_RELAXED); if ((c & 0x3FFFFu) == 0 || c == 1000 || bad) ak_report(); }")
    w("    return 1;")
    w("}")
    w("/* The whole of 0x10EE8 by the kernel (HS_ANIM_FULL, port/ext/hs_jobnt_anim.c): every track, and no registers rebuilt.")
    w(" * The function saves and restores $80-$127 and returns nothing; no caller reads $2-$79 after it (run/scratch/liveafter.py).")
    w(" * 1 = done, 0 = not taken and nothing touched. */")
    w("int hs_anim_full10ee8(spu_context* ctx)\n{")
    w("    u128 a[12]; memcpy(a, &ctx->gpr[3], sizeof a);")
    w("    return hs_anim_k10ee8(ctx, ctx->ls, &a[0], &a[1], &a[2], &a[3], &a[4], &a[5], &a[6], &a[7], &a[8], &a[9], &a[10], &a[11], NULL);")
    w("}")
    w("#undef ak_tab\n#undef ak_bits\n#undef ak_gen\n#undef ak_const\n#undef ak_hash")
    open(sys.argv[2], "w", encoding="utf-8").write("\n".join(o) + "\n")
    print("anim_kernel_gen: %s -- hoisted %d, pre %d, decode %d, per-call %d, key %d quads, cached %d quads, classes %s"
          % (sys.argv[2], len(hoist), len(pre), len(Dp), len(call), nk, nf, dict(counts)))

main()
