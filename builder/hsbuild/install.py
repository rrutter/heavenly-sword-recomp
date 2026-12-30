"""Install: put the finished build where the player can play it.

<install>/
  HeavenlySword.exe          the build (made on this machine from the player's copy)
  game/EBOOT.elf             the decrypted EBOOT (the runtime reads the game's data segments from it)
  disc/PS3_DISC.SFB, disc/PS3_GAME/...   the game files (hard links when on the same drive, else copies)
  play/                      the working folder: saves (play/gamedata/dev_hdd0/...), log, settings
  Play Heavenly Sword.cmd    (Windows) / play.sh (Linux): sets the disc path and starts the game
  hs-env.txt                 optional settings, NAME=value per line (e.g. HS_SHOW_FPS=1)

Nothing here is ever uploaded; the folder holds the player's own game, so it stays on their machine.
"""
import os, shutil, stat

from . import __version__

LAUNCH_CMD = r"""@echo off
rem Heavenly Sword (native build made on this PC from your own copy)
setlocal EnableDelayedExpansion
title Heavenly Sword
set "HERE=%~dp0"
set "PS3_VFS_ROOT=%HERE%disc"
set "PS3_STDIO_UNBUFFERED=1"
rem fullscreen unless hs-env.txt (read next) says PS3RECOMP_FULLSCREEN=0
set "PS3RECOMP_FULLSCREEN=1"
if exist "%HERE%hs-env.txt" (
  for /f "usebackq eol=# tokens=1,* delims==" %%a in ("%HERE%hs-env.txt") do set "%%a=%%b"
)
rem HS_LOCK_30FPS=1 in hs-env.txt: 30 frames a second at most, one every 33.333 ms (a GCM_FLIP_PERIOD_US of the player's own wins)
set "LOCK30="
if "!HS_LOCK_30FPS:~0,1!"=="1" if not defined GCM_FLIP_PERIOD_US set "LOCK30=1"
if defined LOCK30 set "GCM_FLIP_PERIOD_US=33333"
if not exist "%HERE%play" mkdir "%HERE%play"
cd /d "%HERE%play"
rem the log's first lines say what made this game and what it runs on (for bug reports)
echo Heavenly Sword Builder @VERSION@> "%HERE%play\play.log"
echo CPU: !PROCESSOR_IDENTIFIER!, !NUMBER_OF_PROCESSORS! logical processors>> "%HERE%play\play.log"
ver >> "%HERE%play\play.log"
if defined LOCK30 echo 30 FPS lock: on, from HS_LOCK_30FPS=1 in hs-env.txt>> "%HERE%play\play.log"
"%HERE%HeavenlySword.exe" "%HERE%game\EBOOT.elf" "%HERE%disc" >> "%HERE%play\play.log" 2>&1
"""

LAUNCH_SH = """#!/bin/sh
# Heavenly Sword (native build made from your own copy)
HERE="$(cd "$(dirname "$0")" && pwd)"
export PS3_VFS_ROOT="$HERE/disc" PS3_STDIO_UNBUFFERED=1
if [ -f "$HERE/HeavenlySword.bmp" ]; then export PS3_WINDOW_ICON="$HERE/HeavenlySword.bmp"; fi
# fullscreen unless hs-env.txt (read next) says PS3RECOMP_FULLSCREEN=0
export PS3RECOMP_FULLSCREEN=1
if [ -f "$HERE/hs-env.txt" ]; then
  while IFS='=' read -r k v || [ -n "$k" ]; do case "$k" in ''|'#'*) ;; *) export "$k=$v";; esac; done < "$HERE/hs-env.txt"
fi
# HS_LOCK_30FPS=1 in hs-env.txt: 30 frames a second at most, one every 33.333 ms (a GCM_FLIP_PERIOD_US of the player's own wins)
LOCK30=
case "${HS_LOCK_30FPS:-}" in 1*) if [ -z "${GCM_FLIP_PERIOD_US:-}" ]; then LOCK30=1; export GCM_FLIP_PERIOD_US=33333; fi;; esac
mkdir -p "$HERE/play" && cd "$HERE/play"
# the log's first lines say what made this game and what it runs on (for bug reports)
{ echo "Heavenly Sword Builder @VERSION@"
  echo "CPU: $(grep -m1 'model name' /proc/cpuinfo 2>/dev/null | cut -d: -f2- | sed 's/^ //'), $(nproc 2>/dev/null) logical processors"
  echo "System: $(uname -sr)"
  if [ -n "$LOCK30" ]; then echo "30 FPS lock: on, from HS_LOCK_30FPS=1 in hs-env.txt"; fi; } > "$HERE/play/play.log"
exec "$HERE/HeavenlySword" "$HERE/game/EBOOT.elf" "$HERE/disc" >> "$HERE/play/play.log" 2>&1
"""

ENV_TEMPLATE = """# Heavenly Sword settings: NAME=value, one per line. Lines starting with # are ignored.
# HS_SHOW_FPS=1
# The game starts in fullscreen. Remove the # in front of PS3RECOMP_FULLSCREEN=0 below to start in a window.
# F11 or Alt+Enter switches between the two while you play.
# PS3RECOMP_FULLSCREEN=0
# The game runs at up to 60 frames a second. Remove the # in front of HS_LOCK_30FPS=1 below for 30 at most. Game speed stays the same.
# HS_LOCK_30FPS=1
# Meme mode (a joke, PC only): remove the # in front of moarframes=true below to show blended frames between
# the real ones as fast as your PC can, counted in the corner. The game itself still runs at its own speed.
# moarframes=true
"""


def _place(src_open, src_size, dst, link_from=None):
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    if os.path.exists(dst) and os.path.getsize(dst) == src_size:
        return
    if link_from:
        try:
            if os.path.exists(dst):
                os.remove(dst)
            os.link(link_from, dst)
            return
        except OSError:
            pass
    with src_open() as fi, open(dst + ".part", "wb") as fo:
        shutil.copyfileobj(fi, fo, 8 << 20)
    os.replace(dst + ".part", dst)


def install_game_files(src, files, dest, cb=None, sub="disc"):
    """Copy (or hard-link) every listed disc file from the GameSource into dest/<sub> (dest itself when sub is empty)."""
    total = sum(src.size(p) for p in files)
    done = 0
    for p in files:
        n = src.size(p)
        link = os.path.join(src.root, p) if getattr(src, "kind", "") == "folder" else None
        _place(lambda p=p: src.open(p), n, os.path.join(dest, *([sub] if sub else []), *p.split("/")), link)
        done += n
        if cb:
            cb(done, total, p)


def install_build(exe, elf, dest, bmp=None, note=""):
    """note: a build made with a special option says so in play.log's first line (bug reports)."""
    version = __version__ + (", " + note if note else "")
    os.makedirs(os.path.join(dest, "game"), exist_ok=True)
    win = exe.lower().endswith(".exe")
    target = os.path.join(dest, "HeavenlySword.exe" if win else "HeavenlySword")
    shutil.copy2(exe, target)
    shutil.copy2(elf, os.path.join(dest, "game", "EBOOT.elf"))
    if win:
        with open(os.path.join(dest, "Play Heavenly Sword.cmd"), "w", newline="\r\n", encoding="utf-8") as f:
            f.write(LAUNCH_CMD.replace("@VERSION@", version))
    else:
        p = os.path.join(dest, "play.sh")
        with open(p, "w", newline="\n", encoding="utf-8") as f:
            f.write(LAUNCH_SH.replace("@VERSION@", version))
        os.chmod(p, os.stat(p).st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)
        if bmp and os.path.isfile(bmp):              # the window's icon, made from the player's own disc (appicon.py)
            shutil.copy2(bmp, os.path.join(dest, "HeavenlySword.bmp"))
    envp = os.path.join(dest, "hs-env.txt")
    if not os.path.exists(envp):
        with open(envp, "w", encoding="utf-8") as f:
            f.write(ENV_TEMPLATE)
    return target
