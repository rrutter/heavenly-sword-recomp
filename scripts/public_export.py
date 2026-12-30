#!/usr/bin/env python3
"""public_export.py -- copy the public parts of this repo into three fresh folders.

    python -I scripts/public_export.py <out dir>
    python -I scripts/public_export.py --words <folder>     (only the private words, over a finished folder: the SDK's public form)

Makes <out>/hs-recomp (the port, scripts, PS5 title, builder), <out>/hs-native (the
hand-written fast versions of hot game functions) and <out>/hs-decrypt (the removable
decryption module). Only files named here go out: git-tracked files plus a short list of
untracked ones, minus the private ones (notes, logs, ledger, generated game code). The
folders are plain copies; run scripts/leakscan.py --tree on each before committing them
to the public repos (the script prints the commands).

The out folders must not exist yet (no deleting here).
"""
import fnmatch, os, re, shutil, subprocess, sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# untracked files that go out too (folders end with /)
EXTRA = ['builder/', 'decryption/', 'scripts/jm_tree_patch.py', 'scripts/public_export.py',
         'scripts/leakscan_allow_native.txt', 'scripts/leakscan_allow_decrypt.txt',
         'scripts/sdk_public_squash.sh', 'scripts/leakscan_allow_sdk.txt']

# never out (private notes, history, measurements, generated game code)
PRIVATE = ['.gitignore', 'CLAUDE.md', 'FIXES.md', 'diary.md', 'README.md', 'kimik3*', 'docs/*', 'run/*', 'swarm/*',
           # native main: the lab's tools and censuses; the builder needs only the six files of PRIVATE_OK below
           'scripts/native/*', 'port/ext/hs_trap*', 'port/ext/hs_longwait.cpp', 'port/ext/hs_pn_junk*', 'port/ext/hs_fight.cpp',
           'wt-*', 'port/ext/*.inc', '*/__pycache__/*', '*.pyc', 'disc-path.txt', 'game/*', 'play/*']
PRIVATE_OK = ['port/ext/hs_army2_skip_call.inc',   # a hand-written call line, no game code
              'scripts/native/ppu_ir.py', 'scripts/native/ppu_flow.py', 'scripts/native/ppu_solve.py', 'scripts/native/ppu_native.py',
              'scripts/native/late_points_pn.py', 'scripts/native/edition_native.py']

# the lab's own tools and log readers: nothing in the builder or the build files asks for them
PRIVATE += ['Play 5-1 check.cmd', 'ps5title/geo_probe/*', 'scripts/ps5/geo_probe*', 'scripts/fight_points.py', 'scripts/infn.py', 'scripts/ps5_pull.py',
            'scripts/test_hold/*', 'scripts/anim_late.py', 'scripts/anim_late_turns.py', 'scripts/cullwhen.py', 'scripts/geo_probe_input.py',
            'scripts/lwarx_shapes.py', 'scripts/maintable.py', 'scripts/physstep.py', 'scripts/sysguest.py', 'scripts/turns.py', 'scripts/turns_jobs.py']

# a file with this word in it is private: the export stops before it writes anything
MARKER = b'PRIVATE-' + b'NEVER-EXPORT'

# Private words (names, addresses, machines, quoted talk) stop the export too. The list itself is private and never exported:
#   text <regex>            looked for in every text file, upper and lower case alike
#   all <regex>             looked for in every file, pictures and programs included
#   allow <file glob> <regex>   what may stand there all the same
#   line <file> <text>      one whole line that may stand in that one file, once
#   warn <file glob> <regex>    a matter of style in our own prose: printed as a warning, stops nothing
WORDS = os.path.join(REPO, 'docs', 'private_words.txt')


def private_words(pairs):
    """pairs: (name to print, path). Lines 'file:line: word' for every private word that is not allowed there."""
    if not os.path.isfile(WORDS):
        sys.exit('the list of private words is missing, nothing is exported without it')
    text, every, allow, lines, warn = [], [], [], [], []
    for l in open(WORDS, encoding='utf-8'):
        k, _, v = l.strip().partition(' ')
        if k == 'text': text.append(re.compile(v, re.I))
        elif k == 'all': every.append(re.compile(v, re.I))
        elif k == 'allow': g, _, r = v.partition(' '); allow.append((g, re.compile(r, re.I)))
        elif k == 'warn': g, _, r = v.partition(' '); warn.append((g, re.compile(r, re.I)))
        elif k == 'line': lines.append(tuple(v.split(' ', 1)))
        elif k and not k.startswith('#'): sys.exit('private words: a line that is not understood')
    if not text or not every: sys.exit('the list of private words is empty')
    found = []; style = []
    for name, path in pairs:
        d = open(path, 'rb').read(); binary = b'\0' in d
        ok = [r for g, r in allow if fnmatch.fnmatch(name, g)]
        once = [t for g, t in lines if name in (g, PUBLIC_DIR + g)]
        for n, l in enumerate(d.replace(b'\0', b'').decode('utf-8', 'replace').split('\n'), 1):
            if l.rstrip('\r') in once: once.remove(l.rstrip('\r')); continue
            for r in ok: l = r.sub('', l)
            style += ['%s:%d: %s' % (name, n, l.strip()[:90]) for g, r in warn if not binary and fnmatch.fnmatch(name, g) and r.search(l)]
            for r in every + ([] if binary else text):
                m = r.search(l)
                if m: found.append('%s:%d: %s' % (name, n, m[0][:40])); break
    if style: print('STYLE WARNING, nothing is stopped: %d lines to read again' % len(style)); print('\n'.join('  ' + q for q in style))
    return found


# the public face: public/X -> X
PUBLIC_DIR = 'public/'

# hand-written fast versions of game functions -> hs-native (port/native in the public repo)
NATIVE = ['port/ext/hs_anim_ksearch.c', 'port/ext/hs_army2_fast.h', 'port/ext/hs_army3_sort.h',
          'port/ext/hs_bs_kernel.c', 'port/ext/hs_clip_kernel.h', 'port/ext/hs_flags_kernel.c',
          'port/ext/hs_flags_x4.c', 'port/ext/hs_flags_wave.h', 'port/ext/hs_fmod_native_copy.c', 'port/ext/hs_fmod_native_dct.c',
          'port/ext/hs_fmod_native_dct36.c', 'port/ext/hs_fmod_native_dot.c', 'port/ext/hs_fmod_native_mix.c',
          'port/ext/hs_fmod_native_mixloops.c', 'port/ext/hs_fmod_native_pow.c', 'port/ext/hs_fmod_native_rs.c',
          'port/ext/hs_updateskin_native.c']


def files():
    out = subprocess.run(['git', '-C', REPO, 'ls-files', '-z'], capture_output=True, check=True).stdout
    names = set(n for n in out.decode('utf-8').split('\0') if n)
    for e in EXTRA:
        p = os.path.join(REPO, e)
        if e.endswith('/'):
            for d, _, fs in os.walk(p):
                for f in fs:
                    names.add(os.path.relpath(os.path.join(d, f), REPO).replace('\\', '/'))
        elif os.path.exists(p):
            names.add(e)
    return sorted(n for n in names if os.path.isfile(os.path.join(REPO, n)))


def route(rel):
    """(repo, path in it) or None."""
    if any(fnmatch.fnmatch(rel, g) for g in PRIVATE) and rel not in PRIVATE_OK:
        return None
    if rel.startswith(PUBLIC_DIR):
        return 'hs-recomp', rel[len(PUBLIC_DIR):]
    if rel in NATIVE:
        return 'hs-native', os.path.basename(rel)
    if rel.startswith('decryption/'):
        return 'hs-decrypt', rel[len('decryption/'):]
    return 'hs-recomp', rel


def main():
    if len(sys.argv) == 3 and sys.argv[1] == '--words':
        t = sys.argv[2]; pairs = [(os.path.relpath(os.path.join(d, f), t).replace('\\', '/'), os.path.join(d, f)) for d, _, fs in os.walk(t) for f in fs if '.git' not in d.replace('\\', '/').split('/')]
        w = private_words(sorted(pairs)); print('\n'.join(w)); print('private words: %d files, %d found' % (len(pairs), len(w))); sys.exit(1 if w or not pairs else 0)
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    out = os.path.abspath(sys.argv[1])
    repos = ['hs-recomp', 'hs-native', 'hs-decrypt']
    for r in repos:
        if os.path.exists(os.path.join(out, r)):
            sys.exit(f'{os.path.join(out, r)} exists: pick a fresh folder')
    marked = [f for f in files() if route(f) and MARKER in open(os.path.join(REPO, f), 'rb').read()]
    if marked:
        sys.exit('private files on the way out, nothing written: ' + ', '.join(marked))
    words = private_words([(f, os.path.join(REPO, f)) for f in files() if route(f)])
    if words:
        sys.exit('private words on the way out, nothing written:\n' + '\n'.join(words))
    count = dict.fromkeys(repos, 0)
    dropped = []
    for rel in files():
        r = route(rel)
        if r is None:
            dropped.append(rel)
            continue
        dst = os.path.join(out, r[0], r[1])
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        shutil.copyfile(os.path.join(REPO, rel), dst)
        count[r[0]] += 1
    for k in NATIVE:
        if not os.path.exists(os.path.join(REPO, k)):
            sys.exit(f'kernel {k} is missing')
    for r in repos:
        print(f'{r}: {count[r]} files')
    print(f'kept private: {len(dropped)} files')
    print('next, for each folder:  wsl python3 -I scripts/leakscan.py --tree <folder> '
          '--game game/EBOOT.elf --game game/pm_1009A900.bin --allow scripts/leakscan_allow.txt')


if __name__ == '__main__':
    main()
