#!/usr/bin/env python3
"""prof_resolve.py <log> <nm listing> [top]

Turns the POSIX sampler's output (PS3_SAMPLE, ps3recomp
runtime/platform/thread_place.c) into per-thread function profiles.

  <log>         a log with "[prof] anchor/thread/pc" lines (PS5: hs-log-<n>.txt)
  <nm listing>  `nm -n --defined-only <linked binary>` saved to a file
                (PS5: build/ps5/link/llvm-pie.elf; Linux: build/MyGameRecomp)

The anchor (ps3_thread_place's run-time address) against its link address
gives the load slide; every sampled pc minus the slide is found in the symbol
table. Prints each thread's top functions with their share of its samples.
"""
import bisect, collections, re, sys

def main():
    log, nmfile = sys.argv[1], sys.argv[2]
    top = int(sys.argv[3]) if len(sys.argv) > 3 else 25
    syms = []
    for line in open(nmfile, errors='replace'):
        p = line.split()
        if len(p) >= 3 and p[1] in 'tTwW':
            try:
                syms.append((int(p[0], 16), p[2]))
            except ValueError:
                pass
    syms.sort()
    # the end of the binary's code: past it a pc is in another module (libc,
    # the kernel's libraries) -- a thread blocked in a sleep or a wait
    text_end = None
    for line in open(nmfile, errors='replace'):
        p = line.split()
        if len(p) >= 3 and p[2] in ('etext', '_etext', '__etext', 'data_start', '__data_start'):
            try:
                v = int(p[0], 16)
                text_end = v if text_end is None else min(text_end, v)
            except ValueError:
                pass
    if text_end is None and syms:
        # no end-of-text marker (the PS5's link): past the last code symbol
        # by more than any one function's size is another module
        text_end = syms[-1][0] + 0x40000
    if text_end is not None:
        syms = [(a, n) for a, n in syms if a < text_end] + [(text_end, '[outside the binary: libc / kernel wait]')]
    first_code = syms[0][0] if syms else 0
    # data symbols, to name the object a waiting thread holds a pointer to
    dsyms = []
    for line in open(nmfile, errors='replace'):
        p = line.split()
        if len(p) >= 3 and p[1] in 'bBdDsSvV':
            try: dsyms.append((int(p[0], 16), p[2]))
            except ValueError: pass
    dsyms.sort()
    daddrs = [a for a, _ in dsyms]
    def data_name(a):
        i = bisect.bisect_right(daddrs, a) - 1
        if i < 0: return None
        base, nm_ = dsyms[i]
        return nm_ if a - base < 0x100000 else None
    addrs = [a for a, _ in syms]
    link_anchor = next((a for a, n in syms if n == 'ps3_thread_place'), None)
    anchor = None
    threads = {}
    pcs = collections.defaultdict(list)
    for line in open(log, errors='replace'):
        m = re.match(r'\[prof\] anchor ([0-9a-f]+)', line)
        if m: anchor = int(m.group(1), 16); continue
        m = re.match(r"\[prof\] thread (\d+) '(.*)' samples (\d+)", line)
        if m: threads[int(m.group(1))] = (m.group(2), int(m.group(3))); continue
        m = re.match(r'\[prof\] pc (\d+) ([0-9a-f]+) (\d+)((?: [0-9a-f]+)*)', line)
        if m: pcs[int(m.group(1))].append((int(m.group(2), 16), int(m.group(3)),
                                           [int(x, 16) for x in m.group(4).split()]))
    if anchor is None or link_anchor is None:
        sys.exit('no anchor (log %s, symbol %s)' % (anchor, link_anchor))
    slide = anchor - link_anchor
    print('slide 0x%x, %d symbols' % (slide, len(syms)))
    for k in sorted(threads, key=lambda k: -threads[k][1]):
        name, n = threads[k]
        if not n: continue
        agg = collections.Counter()
        outside_by = collections.Counter()
        def name_of(a):
            i = bisect.bisect_right(addrs, a) - 1
            return syms[i][1] if i >= 0 and a >= first_code else None
        for pc, c, cands in pcs[k]:
            n_ = name_of(pc - slide)
            if n_ is None or n_.startswith('[outside'):
                agg['[outside the binary: libc / kernel wait]'] += c
                code = obj = None
                for x in cands:
                    if not x: continue
                    cn = name_of(x - slide)
                    if cn and not cn.startswith('[outside') and code is None: code = cn
                    elif obj is None:
                        on = data_name(x - slide)
                        if on: obj = on
                outside_by['%s%s' % (code or '?', ('  on ' + obj) if obj else '')] += c
            else:
                agg[n_] += c
        seen = sum(c for _, c, _x in pcs[k])
        print('== %s (slot %d): %d samples (%d in the listed pcs)' % (name, k, n, seen))
        for f, c in agg.most_common(top):
            print('  %5.1f%%  %s' % (100.0 * c / n, f[:90]))
        if outside_by:
            print('    outside the binary, by our calling function:')
            for f, c in outside_by.most_common(8):
                print('      %5.1f%%  %s' % (100.0 * c / n, f[:110]))

main()
