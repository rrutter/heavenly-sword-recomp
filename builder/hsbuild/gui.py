"""The builder's window: a small page served on this machine only (127.0.0.1), opened in the
player's browser. Six screens (welcome, where is your game, checking, where to play, building,
ready); the build itself is the command line (python -m hsbuild build ...) run as a child process,
so a closed window or a crash resumes from the last finished step on the next Build.

    python -I builder/hsbuild_cli.py gui [--port N] [--no-browser]
"""
import json, os, re, shutil, subprocess, sys, threading, time, webbrowser
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

from . import __version__
from . import scan as scanmod
from .pipeline import REPO
from .steps import scrub

HERE = os.path.dirname(os.path.abspath(__file__))
CLI = os.path.join(REPO, "builder", "hsbuild_cli.py")
START_DIR = os.getcwd()              # the start file goes to its own folder first


def old_memory():
    """A file old-memory.txt beside "Heavenly Sword Builder.cmd" (its content does not matter): build with --old-memory.
    Not on the page: for a player whose game does not start or misbehaves, named in the release notes."""
    return any(os.path.isfile(os.path.join(d, "old-memory.txt")) for d in {START_DIR, os.path.dirname(REPO)})


# step name in the log -> (what the player reads, share of the whole bar)
STEPS = [("decrypt", "Reading the game", 2), ("lift_ppu", "Translating the game for your PC", 30),
         ("lift_spu", "Translating the game's helper programs", 4), ("compile", "Building for Windows", 58),
         ("install_files", "Copying the game's files", 6)]
if os.name != "nt":
    STEPS[3] = ("compile", "Building for Linux", 58)
STEPS_PS5 = [("decrypt", "Reading the game", 2), ("lift_ppu", "Translating the game for the PS5", 26),
             ("lift_spu", "Translating the game's helper programs", 4), ("ps5_port", "Building for the PS5", 52),
             ("ps5_title", "Building the PS5 title", 4), ("ps5_link", "Making the PS5 program", 2),
             ("ps5_install", "Copying the game's files", 10)]


def default_install():
    if os.name == "nt":
        return os.path.join(os.environ.get("LOCALAPPDATA") or os.path.expanduser("~"), "Heavenly Sword")
    return os.path.join(os.path.expanduser("~"), "Games", "Heavenly Sword")


def default_install_ps5():
    return default_install() + " (PS5)"


def ps5_missing():
    from .ps5 import available
    try:
        return available()
    except Exception as e:
        return str(e)


def default_toolchain():
    if os.name != "nt":
        return "clang"
    from .compile import tools_dir
    return "llvm-mingw" if tools_dir() else "msvc"


def system_checks(install):
    """(ok, sentence) pairs for the welcome screen."""
    out = []
    d = install
    while d and not os.path.isdir(d):
        d = os.path.dirname(d)
    try:
        free = shutil.disk_usage(d or os.path.expanduser("~")).free / 2 ** 30
        out.append({"ok": free >= 30, "what": "Free space: %.0f GB" % free,
                    "fix": "" if free >= 30 else "Free up space so at least 30 GB are free on that drive."})
    except OSError:
        pass
    vk = False
    if os.name == "nt":
        vk = os.path.isfile(os.path.join(os.environ.get("SystemRoot", r"C:\Windows"), "System32", "vulkan-1.dll"))
    else:
        vk = any(os.path.exists(p) for p in ("/usr/lib/x86_64-linux-gnu/libvulkan.so.1", "/usr/lib/libvulkan.so.1",
                                             "/usr/lib64/libvulkan.so.1"))
    out.append({"ok": vk, "what": "Vulkan graphics driver" + (" found" if vk else " not found"),
                "fix": "" if vk else "Install the latest driver for your graphics card, then open the builder again."})
    from . import cpu
    fma = cpu.has_fma3()
    if fma is not None:
        out.append({"ok": fma, "what": "Processor" + (" with FMA3" if fma else " without FMA3"),
                    "fix": "" if fma else cpu.NEEDS + " The PS5 version can still be built here."})
    from .compile import free_memory_gb
    mem = free_memory_gb()
    if mem is not None:
        out.append({"ok": mem >= 6, "what": "Free memory: %.0f GB" % mem,
                    "fix": "" if mem >= 6 else "Close other programs. The build still works, just slower."})
    return out


def browse(kind):
    """A native picker; None when there is none (the page then takes a typed path)."""
    try:
        if os.name == "nt":
            if kind == "file":
                ps = ("Add-Type -AssemblyName System.Windows.Forms;$d=New-Object System.Windows.Forms.OpenFileDialog;"
                      "$d.Filter='Disc image (*.iso)|*.iso|All files (*.*)|*.*';"
                      "if($d.ShowDialog() -eq 'OK'){$d.FileName}")
            else:
                ps = ("Add-Type -AssemblyName System.Windows.Forms;$d=New-Object System.Windows.Forms.FolderBrowserDialog;"
                      "$d.Description='The folder with your Heavenly Sword game (PS3_GAME inside)';"
                      "if($d.ShowDialog() -eq 'OK'){$d.SelectedPath}")
            ps = "[Console]::OutputEncoding=[Text.Encoding]::UTF8;" + ps      # else a folder name comes in the PC's own code page
            r = subprocess.run(["powershell", "-NoProfile", "-STA", "-Command", ps], capture_output=True, text=True, encoding="utf-8", errors="replace")
            return r.stdout.strip() or None
        for tool, args in (("zenity", ["--file-selection"] + (["--directory"] if kind != "file" else [])),
                           ("kdialog", ["--getexistingdirectory" if kind != "file" else "--getopenfilename", "."])):
            if shutil.which(tool):
                r = subprocess.run([tool] + args, capture_output=True, text=True, encoding="utf-8", errors="replace")
                return r.stdout.strip() or None
    except Exception:
        pass
    return None


def optical_drives():
    """Drive letters with a disc in them (Windows)."""
    if os.name != "nt":
        return []
    import ctypes
    found = []
    mask = ctypes.windll.kernel32.GetLogicalDrives()
    for i in range(26):
        if mask & (1 << i):
            root = "%s:\\" % chr(65 + i)
            if ctypes.windll.kernel32.GetDriveTypeW(root) == 5 and os.path.isdir(os.path.join(root, "PS3_GAME")):
                found.append(root)
    return found


class Builder:
    """The one build this window runs."""
    def __init__(self):
        self.lock = threading.Lock()
        self.proc = None
        self.state = {"running": False, "step": "", "label": "", "percent": 0.0, "done": False, "error": "",
                      "started": 0.0, "lines": []}
        self.args = None

    def start(self, source, install, toolchain, target="pc"):
        with self.lock:
            if self.proc and self.proc.poll() is None:
                return
            work = os.path.join(install, "work")
            cmd = [sys.executable, "-I", CLI, "build", source, "--work", work, "--install", install,
                   "--toolchain", toolchain, "--target", target]
            if old_memory():
                cmd.append("--old-memory")
            self.args = {"source": source, "install": install, "toolchain": toolchain, "target": target}
            self.state.update(running=True, done=False, error="", percent=0.0, step="", label="Starting",
                              started=time.time(), lines=[])
            flags = 0x08000000 if os.name == "nt" else 0           # CREATE_NO_WINDOW
            self.proc = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, cwd=REPO,
                                         creationflags=flags)
            threading.Thread(target=self._read, daemon=True).start()

    def _read(self):
        steps = STEPS_PS5 if (self.args or {}).get("target") == "ps5" else STEPS
        base = {s[0]: sum(x[2] for x in steps[:i]) for i, s in enumerate(steps)}
        share = {s[0]: s[2] for s in steps}
        total = sum(s[2] for s in steps)
        cur = None
        for raw in self.proc.stdout:
            ln = raw.decode("utf-8", "replace").rstrip()
            st = self.state
            st["lines"] = (st["lines"] + [scrub(ln)])[-200:]
            m = re.match(r"^\d\d:\d\d:\d\d (\w+): (start|done|already done)", ln)
            if m and m.group(1) in share:
                cur = m.group(1)
                frac = 0.0 if m.group(2) == "start" else 1.0
                st["step"] = cur
                st["label"] = next(s[1] for s in steps if s[0] == cur)
                st["percent"] = 100.0 * (base[cur] + share[cur] * frac) / total
            m = re.match(r"^\s+(compiling|installing)\s+([\d.]+)%", ln)
            if m and cur in share:
                st["percent"] = 100.0 * (base[cur] + share[cur] * float(m.group(2)) / 100) / total
            if "BUILD-DONE" in ln:
                st["percent"], st["done"] = 100.0, True
        rc = self.proc.wait()
        st = self.state
        st["running"] = False
        if rc and not st["done"]:
            st["error"] = explain(st["lines"])

    def cancel(self):
        with self.lock:
            if self.proc and self.proc.poll() is None:
                self.proc.terminate()
                self.state["error"] = "Stopped. Everything finished so far is kept: Build again picks up from there."


def explain(lines):
    text = "\n".join(lines[-60:])
    if "No space left" in text or "not enough space" in text.lower():
        return "The drive ran out of space. Free some space, then press Build again."
    if "MemoryError" in text or "out of memory" in text.lower():
        return "The PC ran out of memory. Close other programs, then press Build again."
    if "compile folder could not be removed" in text or "is a link to another folder" in text:          # compile.fresh_dir
        return ("The last version's compile folder (work, in the install folder) could not be removed. Close the programs that use it, "
                "or delete the work folder yourself, then press Build again. Your saves and settings are not in it.")
    if "lacks FMA3" in text:
        from .cpu import NEEDS
        return "This processor lacks FMA3, so the game cannot run on this PC. " + NEEDS
    if "decryption module" in text or "RPCS3" in text:
        return "This builder can't unlock your copy by itself. Decrypt it once with RPCS3, then try again."
    return "The build stopped with an error. Press Build to try again; if it happens again, use Copy details for a bug report."


BUILDER = Builder()
PAGE = os.path.join(HERE, "ui.html")


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def _send(self, code, body, ctype="application/json"):
        data = body if isinstance(body, bytes) else json.dumps(body).encode()
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(data)

    def _body(self):
        n = int(self.headers.get("Content-Length") or 0)
        return json.loads(self.rfile.read(n) or b"{}")

    def _local(self):
        # only this machine's browser, and only pages we served (no other site can drive the builder)
        host = (self.headers.get("Host") or "").split(":")[0]
        origin = self.headers.get("Origin")
        return host in ("127.0.0.1", "localhost") and (not origin or origin == "http://" + self.headers.get("Host"))

    def do_GET(self):
        if not self._local():
            return self._send(403, {"error": "local only"})
        if self.path in ("/", "/index.html"):
            with open(PAGE, "rb") as f:
                return self._send(200, f.read(), "text/html; charset=utf-8")
        if self.path == "/api/hello":
            install = default_install()
            return self._send(200, {"version": __version__, "install": install, "checks": system_checks(install),
                                    "drives": optical_drives(), "toolchain": default_toolchain(),
                                    "windows": os.name == "nt", "ps5_missing": ps5_missing(),
                                    "install_ps5": default_install_ps5()})
        if self.path == "/api/status":
            st = dict(BUILDER.state)
            el = time.time() - st["started"] if st["started"] else 0
            st["eta"] = (el * (100 - st["percent"]) / st["percent"]) if st["percent"] > 3 and st["running"] else None
            st["tail"] = st.pop("lines")[-12:]
            return self._send(200, st)
        if self.path == "/api/details":
            return self._send(200, {"text": "hsbuild %s\n" % __version__ + "\n".join(BUILDER.state["lines"])})
        return self._send(404, {"error": "not found"})

    def do_POST(self):
        if not self._local():
            return self._send(403, {"error": "local only"})
        b = self._body()
        if self.path == "/api/browse":
            return self._send(200, {"path": browse(b.get("kind", "folder"))})
        if self.path == "/api/check":
            path = (b.get("path") or "").strip().strip('"')
            if not path:
                return self._send(200, {"ok": False, "message": "Pick your game first."})
            try:
                v = scanmod.scan(path)
                d = v.as_dict()
            except Exception as e:      # an unreadable path, a broken image
                d = {"ok": False, "code": "error", "message": "That couldn't be read.", "fix": str(e)}
            return self._send(200, d)
        if self.path == "/api/build":
            target = "ps5" if b.get("target") == "ps5" else "pc"
            install = b.get("install") or (default_install_ps5() if target == "ps5" else default_install())
            BUILDER.start(b["path"], install, b.get("toolchain") or default_toolchain(), target)
            return self._send(200, {"ok": True})
        if self.path == "/api/cancel":
            BUILDER.cancel()
            return self._send(200, {"ok": True})
        if self.path == "/api/play":
            inst = (BUILDER.args or {}).get("install") or default_install()
            if os.name == "nt":
                os.startfile(os.path.join(inst, "Play Heavenly Sword.cmd"))
            else:
                subprocess.Popen(["sh", os.path.join(inst, "play.sh")], cwd=inst)
            return self._send(200, {"ok": True})
        if self.path == "/api/open":
            inst = (BUILDER.args or {}).get("install") or default_install()
            if os.name == "nt":
                os.startfile(inst)
            elif shutil.which("xdg-open"):
                subprocess.Popen(["xdg-open", inst])
            return self._send(200, {"ok": True})
        return self._send(404, {"error": "not found"})


def main(argv=None):
    import argparse
    ap = argparse.ArgumentParser(prog="hsbuild gui")
    ap.add_argument("--port", type=int, default=0)
    ap.add_argument("--no-browser", action="store_true")
    a = ap.parse_args(argv)
    srv = ThreadingHTTPServer(("127.0.0.1", a.port), Handler)
    url = "http://127.0.0.1:%d/" % srv.server_address[1]
    print("Heavenly Sword Builder is open in your browser: %s" % url, flush=True)
    print("Leave this window open while it builds. Close it when you're done.", flush=True)
    if not a.no_browser:
        webbrowser.open(url)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    return 0
