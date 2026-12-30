"""HS_LOCK_30FPS in hs-env.txt through the real start script, with a stand-in program that only says what it was given.
Windows: Play Heavenly Sword.cmd with cmd.exe as the stand-in; with a sh on the PATH (or on Linux) play.sh as well."""
import os, shutil, subprocess, sys, tempfile

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
from hsbuild import install

CASES = ((None, None), ("", None), ("HS_SHOW_FPS=1\n", None), ("HS_LOCK_30FPS=0\n", None), ("HS_LOCK_30FPS=\n", None),
         ("# HS_LOCK_30FPS=1\n", None), ("HS_LOCK_30FPS=1\n", "33333"), ("HS_LOCK_30FPS=1", "33333"), ("HS_LOCK_30FPS=1 \r\nHS_SHOW_FPS=1\r\n", "33333"),
         ("HS_LOCK_30FPS=1\nGCM_FLIP_PERIOD_US=20000\n", "20000"), ("GCM_FLIP_PERIOD_US=20000\n", "20000"))
clean = {k: v for k, v in os.environ.items() if k.upper() not in ("HS_LOCK_30FPS", "GCM_FLIP_PERIOD_US", "LOCK30")}


def run(kind, text):
    with tempfile.TemporaryDirectory(prefix="hs lock ") as d:          # a space in the path, as players have
        if text is not None:
            with open(os.path.join(d, "hs-env.txt"), "wb") as f:
                f.write(text.encode())
        if kind == "cmd":
            shutil.copy(os.environ["COMSPEC"], os.path.join(d, "HeavenlySword.exe"))
            p = os.path.join(d, "Play.cmd")
            with open(p, "wb") as f:
                f.write(install.LAUNCH_CMD.replace("\r\n", "\n").replace("\n", "\r\n").encode())
            subprocess.run([os.environ["COMSPEC"], "/d", "/c", p], env=clean, input=b"echo PERIOD=[%GCM_FLIP_PERIOD_US%]\r\nexit\r\n", check=False, timeout=60)
        else:
            with open(os.path.join(d, "HeavenlySword"), "wb") as f:
                f.write(b'#!/bin/sh\necho "PERIOD=[$GCM_FLIP_PERIOD_US]"\n')
            os.chmod(os.path.join(d, "HeavenlySword"), 0o755)
            p = os.path.join(d, "play.sh")
            with open(p, "wb") as f:
                f.write(install.LAUNCH_SH.encode())
            subprocess.run([SH, p.replace("\\", "/")], env=clean, check=False, timeout=60)
        with open(os.path.join(d, "play", "play.log"), "rb") as f:
            return f.read().decode("utf-8", "replace")


SH = shutil.which("sh")
kinds = (["cmd"] if os.name == "nt" else []) + (["sh"] if SH else [])
assert kinds, "no shell to test with"
for kind in kinds:
    for text, want in CASES:
        out = run(kind, text)
        got = [l.split("[", 1)[1].split("]")[0] for l in out.splitlines() if l.startswith("PERIOD=[")]
        assert got == [want or ("%GCM_FLIP_PERIOD_US%" if kind == "cmd" else "")], (kind, text, got, out[-300:])
        assert out.count("30 FPS lock: on") == (want == "33333"), (kind, text, out[-300:])
    print("ok %s: %d settings files; the lock only with HS_LOCK_30FPS=1, a period of the player's own wins" % (kind, len(CASES)))
