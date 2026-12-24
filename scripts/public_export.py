#!/usr/bin/env python3
"""public_export.py -- copy the public parts of this repo into three fresh folders.

    python -I scripts/public_export.py <out dir>

Makes <out>/hs-recomp (the port, scripts, PS5 title, builder), <out>/hs-native (the
hand-written fast versions of hot game functions) and <out>/hs-decrypt (the removable
decryption module). Only files named here go out: git-tracked files plus a short list of
untracked ones, minus the private ones (notes, logs, ledger, generated game code). The
folders are plain copies; run scripts/leakscan.py --tree on each before committing them
to the public repos (the script prints the commands).

The out folders must not exist yet (no deleting here).
"""
import fnmatch, os, shutil, subprocess, sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# untracked files that go out too (folders end with /)
EXTRA = ['builder/', 'decryption/', 'scripts/jm_tree_patch.py', 'scripts/public_export.py',
         'scripts/leakscan_allow_native.txt', 'scripts/leakscan_allow_decrypt.txt',
         'scripts/sdk_public_squash.sh', 'scripts/leakscan_allow_sdk.txt']

# never out (private notes, history, measurements, generated game code)
PRIVATE = ['.gitignore', 'CLAUDE.md', 'FIXES.md', 'diary.md', 'README.md', 'kimik3*', 'docs/*', 'run/*', 'swarm/*',
           'wt-*', 'port/ext/*.inc', '*/__pycache__/*', '*.pyc', 'disc-path.txt', 'game/*', 'play/*']
PRIVATE_OK = ['port/ext/hs_army2_skip_call.inc']   # a hand-written call line, no game code

# a file with this word in it is private: the export stops before it writes anything
MARKER = b'PRIVATE-' + b'NEVER-EXPORT'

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
