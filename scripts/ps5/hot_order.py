#!/usr/bin/env python3
"""hot_order.py <out> <log>:<nm> [<log>:<nm> ...]

A link order from PS5 sampling profiles: every sampled pc of every thread,
resolved against the nm listing of the build that ran it, summed by function
name across all the logs, written hottest first, one symbol per line -- the
input to lld --symbol-ordering-file. Packing the hot functions together keeps
the code a frame actually runs in few pages and cache lines (the PS5's Zen 2
has 512 KB L2 per core, 4 MB L3 per 4-core cluster; the binary's text is
~237 MB with its hot functions spread over all of it).
"""
import bisect, collections, re, sys

def load_syms(nmfile):
    syms = []
    for line in open(nmfile, errors='replace'):
        p = line.split()
        if len(p) >= 3 and p[1] in 'tTwW':
            try: syms.append((int(p[0], 16), p[2]))
            except ValueError: pass
    syms.sort()
    return syms

def main():
    out = sys.argv[1]
    total = collections.Counter()
    for spec in sys.argv[2:]:
        log, nmfile = spec.rsplit(':', 1) if spec.count(':') > 1 else spec.split(':')
        syms = load_syms(nmfile)
        addrs = [a for a, _ in syms]
        link_anchor = next((a for a, n in syms if n == 'ps3_thread_place'), None)
        anchor = None; n_pc = 0
        per = collections.Counter()
        for line in open(log, errors='replace'):
            m = re.match(r'\[prof\] anchor ([0-9a-f]+)', line)
            if m: anchor = int(m.group(1), 16); continue
            m = re.match(r'\[prof\] pc \d+ ([0-9a-f]+) (\d+)', line)
            if m: per[int(m.group(1), 16)] += int(m.group(2)); n_pc += 1
        if anchor is None or link_anchor is None:
            print('skip %s (no anchor)' % log); continue
        slide = anchor - link_anchor
        got = 0
        for pc, c in per.items():
            a = pc - slide
            i = bisect.bisect_right(addrs, a) - 1
            if i < 0 or i + 1 >= len(syms) or a - syms[i][0] > 0x40000: continue
            total[syms[i][1]] += c; got += c
        print('%s: %d pcs, %d in-binary samples' % (log, n_pc, got))
    with open(out, 'w', newline='\n') as f:
        for name, _ in total.most_common():
            f.write(name + '\n')
    print('%d functions -> %s' % (len(total), out))

main()
