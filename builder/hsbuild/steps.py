"""Logging and resumable steps: each finished step leaves a stamp with the hash of its inputs, so a
rerun (after a crash, a reboot or a closed window) skips what is already done."""
import hashlib, json, os, re, time

_HOME = re.compile(r"([A-Za-z]:[\\/]+Users[\\/]+)[^\\/\s\"']+", re.I)


def scrub(text):
    """Personal paths out of anything a player may paste into a bug report."""
    return _HOME.sub(r"\1<user>", text)


class Log:
    def __init__(self, path, echo=True):
        self.path, self.echo = path, echo
        if path:
            os.makedirs(os.path.dirname(path), exist_ok=True)

    def _w(self, s):
        if self.path:
            with open(self.path, "a", encoding="utf-8") as f:
                f.write(s if s.endswith("\n") else s + "\n")

    def info(self, s):
        line = time.strftime("%H:%M:%S ") + s
        self._w(line)
        if self.echo:
            print(line, flush=True)

    def cmd(self, argv):
        self._w("$ " + " ".join(str(a) for a in argv))

    def out(self, s):
        if s:
            self._w(s)


def fingerprint(*parts):
    h = hashlib.sha256()
    for p in parts:
        h.update(json.dumps(p, sort_keys=True, default=str).encode())
    return h.hexdigest()[:16]


class Steps:
    def __init__(self, work, log):
        self.dir = os.path.join(work, "stamps")
        os.makedirs(self.dir, exist_ok=True)
        self.log = log

    def done(self, name, fp):
        p = os.path.join(self.dir, name + ".json")
        if not os.path.isfile(p):
            return False
        with open(p, encoding="utf-8") as f:
            return json.load(f).get("fp") == fp

    def mark(self, name, fp, **extra):
        with open(os.path.join(self.dir, name + ".json"), "w", encoding="utf-8") as f:
            json.dump({"fp": fp, "at": time.strftime("%Y-%m-%d %H:%M:%S"), **extra}, f)

    def clear(self, name):
        p = os.path.join(self.dir, name + ".json")
        if os.path.isfile(p):
            os.remove(p)

    def run(self, name, fp, fn):
        if self.done(name, fp):
            self.log.info("%s: already done" % name)
            return
        self.clear(name)
        t = time.time()
        self.log.info("%s: start" % name)
        fn()
        self.mark(name, fp, seconds=round(time.time() - t, 1))
        self.log.info("%s: done in %.0f s" % (name, time.time() - t))
