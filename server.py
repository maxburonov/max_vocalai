#!/usr/bin/env python3
"""Max Match - local web service for Match to Reference (first stage: runs on one computer, no accounts, no payment).

The customer uploads two separated vocals (their own voice + the reference vocal, taken e.g. from a vocal remover), the
worker (maxmatch_job, our engine engine/) tunes the voice toward the reference, the page plays before / after and
offers the tuned file + the places to listen to.   Standard library only.   Run:  python3 server.py   (then open the address it prints)

Settings by environment:  MM_PORT (8790)  MM_HOST (127.0.0.1)  MM_DATA (./data)  MM_WORKER (path of maxmatch_job)
                          MM_MAX_MB (300 per file)  MM_MAX_SECONDS (600 per file)  MM_KEEP_HOURS (24: jobs and files are deleted after that)
"""
from urllib.parse import quote
import http.server, json, os, queue, re, shutil, socketserver, subprocess, sys, threading, time, uuid, wave

ROOT = os.path.dirname(os.path.abspath(__file__))
DATA = os.path.abspath(os.environ.get("MM_DATA", os.path.join(ROOT, "data")))
HOST = os.environ.get("MM_HOST", "127.0.0.1")
PORT = int(os.environ.get("MM_PORT", "8790"))   # (8765 is Max Release's, 2026-12-14)
MAX_MB = int(os.environ.get("MM_MAX_MB", "300"))
MAX_SECONDS = int(os.environ.get("MM_MAX_SECONDS", "600"))
KEEP_HOURS = float(os.environ.get("MM_KEEP_HOURS", "24"))
ALLOWED_EXT = {".wav", ".mp3", ".m4a", ".aac", ".flac", ".aif", ".aiff", ".ogg"}
SERVED = {"tuned.wav", "tuned_timing.wav", "vocal.wav", "reference.wav", "report.json", "curves.json", "peaks.json",
          "dynamic.wav", "dyn.json", "double.wav", "double_only.wav"}
KINDS = ("tune", "dyn", "double")      # the tools: Tozalash (tune), Dinamika (dyn), Double (double); a result of one can feed the next
FROM_FILES = {"tuned": "tuned.wav", "dynamic": "dynamic.wav", "double": "double.wav", "vocal": "vocal.wav"}
ID_RE = re.compile(r"^[0-9a-f]{32}$")


WORKER_ENV = {"maxmatch_job": "MM_WORKER", "maxmatch_edit": "MM_EDIT_WORKER", "maxmatch_dyn": "MM_DYN_WORKER", "maxmatch_double": "MM_DOUBLE_WORKER"}


def find_worker(name="maxmatch_job"):
    w = os.environ.get(WORKER_ENV.get(name, ""))
    if w:
        return w
    for base in (os.path.join(ROOT, "bin", name), os.path.join(ROOT, "engine", "build", name),
                 os.path.join(ROOT, "engine", "build", "Release", name),
                 os.path.join(ROOT, "engine", "build-win", "Release", name), "/tmp/mdb/" + name, "/tmp/mm_eng/" + name):
        for p in (base, base + ".exe"):
            if os.path.isfile(p) and os.access(p, os.X_OK):
                return os.path.abspath(p)
    return None


def find_tool(name):
    """a helper program (ffmpeg): next to us in bin/ first (Windows zip), then PATH."""
    for p in (os.path.join(ROOT, "bin", name), os.path.join(ROOT, "bin", name + ".exe")):
        if os.path.isfile(p):
            return p
    return shutil.which(name)


NOWIN = {"creationflags": 0x08000000} if os.name == "nt" else {}     # no console window flashing up on Windows


WORKER = find_worker()
EDIT_WORKER = find_worker("maxmatch_edit")
DYN_WORKER = find_worker("maxmatch_dyn")
DOUBLE_WORKER = find_worker("maxmatch_double")
EDITORS = {}                  # id -> {proc, lock (one command at a time), used, ready}
EDITORS_LOCK = threading.Lock()
os.makedirs(DATA, exist_ok=True)

JOBS = {}                 # id -> dict (also written to <id>/job.json)
LOCK = threading.Lock()
QUEUE = queue.Queue()
AGAIN_LOCK = threading.Lock()
WAITING = []              # ids in the queue order (for "you are number N")


def job_dir(jid):
    return os.path.join(DATA, jid)


def save(job):
    with LOCK:
        with open(os.path.join(job_dir(job["id"]), "job.json"), "w", encoding="utf-8") as f:
            json.dump(job, f)


def public(job):
    out = {k: job.get(k) for k in ("id", "status", "progress", "message", "error", "created", "uploaded", "report", "seconds", "kind", "parent", "name", "settings")}
    with LOCK:
        out["queue_position"] = WAITING.index(job["id"]) + 1 if job["id"] in WAITING else 0
    return out


def set_state(job, **kw):
    job.update(kw)
    save(job)


# ------------------------------------------------------------------ conversion
def convert(src, dst):
    """to 48 kHz 24-bit WAV (the worker wants both files at the same rate). ffmpeg, or afconvert on a Mac."""
    ff = find_tool("ffmpeg")
    if ff:
        r = subprocess.run([ff, "-v", "error", "-y", "-i", src, "-vn", "-ar", "48000", "-c:a", "pcm_s24le", dst], capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=300, **NOWIN)
        if r.returncode == 0 and os.path.isfile(dst):
            return None
        return "could not read the audio file: " + (r.stderr.strip().splitlines() or ["unknown format"])[-1]
    if shutil.which("afconvert"):
        r = subprocess.run(["afconvert", "-f", "WAVE", "-d", "LEI24@48000", src, dst], capture_output=True, text=True, timeout=300)
        if r.returncode == 0 and os.path.isfile(dst):
            return None
        return "could not read the audio file (afconvert): " + r.stderr.strip()[:200]
    if src.lower().endswith(".wav"):
        shutil.copyfile(src, dst)       # no converter: a WAV goes as it is (the worker refuses different sample rates)
        return None
    return "this computer has no audio converter (ffmpeg / afconvert): please upload WAV files"


def wav_seconds(path):
    try:
        with wave.open(path) as w:
            return w.getnframes() / float(w.getframerate())
    except Exception:
        return None     # 24-bit float etc.: the worker checks it anyway


# ------------------------------------------------------------------ worker thread
# the settings of the two new tools: name -> (default, min, max); the query values are clamped here (the tools clamp again)
SETTINGS = {
    "dyn": {"amount": (0.6, 0.0, 1.0), "max": (4.0, 0.0, 12.0), "keep": (0.4, 0.0, 1.0)},
    "double": {"copies": (2, 1, 3), "timing": (16.0, 0.0, 40.0), "pitch": (8.0, 0.0, 30.0), "formant": (12.0, 0.0, 40.0), "level": (1.0, 0.0, 4.0),
               "width": (0.8, 0.0, 1.0), "copylevel": (-4.0, -20.0, 3.0), "seed": (1, 0, 99999)},
}


def parse_settings(kind, q):
    out = {}
    for k, (dflt, lo, hi) in SETTINGS.get(kind, {}).items():
        try:
            v = float((q.get(k) or [dflt])[0])
        except ValueError:
            v = float(dflt)
        v = max(lo, min(hi, v))
        out[k] = int(round(v)) if isinstance(dflt, int) else round(v, 3)
    return out


def tool_args(kind, st):
    args = []
    for k, v in st.items():
        args += ["--" + k, str(v)]
    return args


# Learning from the user's hand corrections (user 2026-12-12 08:01): every correction in the editor is kept as a case -
# the note's features (curves.json "notes_x", written by the job) and what was done with it. Before a new job the cases
# go into its folder as learned.txt; the job and the editor apply them (engine tools/learned.h). data/learn/cases.json.
LEARN_LOCK = threading.Lock()


def learn_path():
    return os.path.join(DATA, "learn", "cases.json")


def learn_load():
    try:
        with open(learn_path(), encoding="utf-8") as f:
            return json.load(f)
    except Exception:
        return {}


def learn_save(cases):
    os.makedirs(os.path.dirname(learn_path()), exist_ok=True)
    tmp = learn_path() + ".part"
    with open(tmp, "w", encoding="utf-8") as f:
        json.dump(cases, f)
    os.replace(tmp, learn_path())


def learn_record(job, body):
    """keeps the correction just made in the editor (only on a tune job whose curves carry notes_x)"""
    try:
        with open(os.path.join(job_dir(job["id"]), "curves.json"), encoding="utf-8") as f:
            cv = json.load(f)
        notes, xs = cv.get("notes") or [], cv.get("notes_x") or []
    except Exception:
        return
    if not xs:
        return
    cmd = body.get("cmd")
    items = []
    if cmd == "multi":
        items = [(x[0], int(x[1]), float(x[2])) for x in (body.get("items") or []) if x[0] in ("note", "own", "clear")]
    elif cmd == "note":
        items = [("note", int(body["index"]), float(body["cents"]))]
    elif cmd in ("toggle", "clear"):
        items = [(cmd, int(body["index"]), 0.0)]
    elif cmd != "reset":
        return
    jid = job["id"]
    with LEARN_LOCK:
        cases = learn_load()
        if cmd == "reset":
            for k in [k for k in cases if k.startswith(jid + ":")]:
                del cases[k]
        for op, i, val in items:
            if not 0 <= i < min(len(notes), len(xs)):
                continue
            key = "%s:%d" % (jid, i)
            x = xs[i]
            sung = float(notes[i][3]); target = sung + 100.0 * x[0]; ref = sung + 100.0 * x[1]
            off = target - 100.0 * round(target / 100.0)
            grid = lambda v: off + 100.0 * round((v - off) / 100.0)
            rule, k = None, 0
            if op == "clear":
                cases.pop(key, None)
                continue
            if op == "own":
                rule = "own"
            elif op == "toggle":
                rule = "own" if notes[i][2] != "kept" else "ref"
                if key in cases:                    # toggled back: the correction is undone
                    cases.pop(key)
                    continue
            elif op == "note":
                if abs(val - grid(ref)) < 35 and abs(grid(ref) - target) >= 40:
                    rule = "ref"
                elif abs(val - grid(sung)) < 35 and abs(grid(sung) - target) >= 40:
                    rule = "sung"
                else:
                    k = int(round((val - target) / 100.0))
                    rule = "rel" if k != 0 else None
            if rule is None:
                cases.pop(key, None)
                continue
            cases[key] = {"x": x, "rule": rule, "k": k, "t": int(time.time())}
        learn_save(cases)
        return len(cases)


def learn_write(job):
    """the cases of the other jobs into this job's folder (learned.txt); none: no file"""
    with LEARN_LOCK:
        cases = learn_load()
    lines = ["%s %s %d" % (" ".join("%.3f" % v for v in c["x"]), c["rule"], c.get("k", 0))
             for key, c in cases.items() if not key.startswith(job["id"] + ":") and len(c.get("x") or []) == 6]
    if lines:
        with open(os.path.join(job_dir(job["id"]), "learned.txt"), "w", encoding="utf-8") as f:
            f.write("\n".join(lines) + "\n")


RMVPE_SCRIPT = os.path.join(ROOT, "rmvpe_hz.py")
RMVPE_PY = os.environ.get("MM_RMVPE_PY") or sys.executable     # the launcher's own environment (Run Max Match.command)
_RMVPE_OK = None


def rmvpe_ready():
    """RMVPE hears the voices when its model and the Python package are there (user 2026-12-12 07:35: "RMVPE tabiiy
    ancha"); otherwise the worker's own tracker, as before. Checked once."""
    global _RMVPE_OK
    if _RMVPE_OK is None:
        model = os.environ.get("MM_RMVPE_MODEL") or os.path.join(ROOT, "rmvpe.onnx")
        ok = os.path.isfile(RMVPE_SCRIPT) and os.path.isfile(model) and not os.environ.get("MM_NO_RMVPE")
        why = "" if ok else ("no rmvpe.onnx" if not os.path.isfile(model) else "switched off")
        if ok:
            r = subprocess.run([RMVPE_PY, "-c", "import rmvpe_onnx"], capture_output=True, **NOWIN)
            ok = r.returncode == 0
            if not ok: why = "the rmvpe-onnx package is not installed for " + RMVPE_PY
        _RMVPE_OK = ok
        # (2026-12-14: on the user's Mac RMVPE was off and nobody saw it - "the voice does not feel cleaned")
        print("== RMVPE: " + ("ON" if ok else "OFF (" + why + ")"), flush=True)
    return _RMVPE_OK


def rmvpe_hz(d, kind):
    """<kind>_hz.f32 next to <kind>.wav in the job folder; False when it could not be made"""
    out = os.path.join(d, kind + "_hz.f32")
    try:
        r = subprocess.run([RMVPE_PY, RMVPE_SCRIPT, os.path.join(d, kind + ".wav"), out], capture_output=True, timeout=900, **NOWIN)
        if r.returncode != 0: print("RMVPE failed on %s: %s" % (kind, (r.stderr or b"")[-400:].decode("utf-8", "replace")), flush=True)
        return r.returncode == 0 and os.path.isfile(out)
    except Exception:
        return False


def run_job(job):
    jid = job["id"]
    d = job_dir(jid)
    try:
        set_state(job, status="converting", progress=2, message="converting")
        has_ref = "reference" in job["uploaded"]
        for kind in (("vocal", "reference") if has_ref else ("vocal",)):
            if job.get("preconverted") and kind == "vocal":
                continue                                    # the result of an earlier tool: already our WAV, as it is
            src = os.path.join(d, "in_" + kind + job["ext"][kind])
            err = convert(src, os.path.join(d, kind + ".wav"))
            if err:
                return set_state(job, status="error", error=err)
            sec = wav_seconds(os.path.join(d, kind + ".wav"))
            if sec is not None and sec > MAX_SECONDS:
                return set_state(job, status="error", error="%s is longer than %d minutes" % (kind, MAX_SECONDS // 60))
        kind = job.get("kind", "tune")
        worker = {"tune": WORKER, "dyn": DYN_WORKER, "double": DOUBLE_WORKER}[kind]
        if not worker:
            return set_state(job, status="error", error="the worker for this tool is not built yet")
        t0 = time.time()
        if kind == "tune" and rmvpe_ready():
            set_state(job, status="running", progress=3, message="listening")
            made = [rmvpe_hz(d, k) for k in (("vocal", "reference") if has_ref else ("vocal",))]
            if not all(made):                   # half of it is no use: both voices are heard the same way or by our own tracker
                for k in ("vocal", "reference"):
                    try:
                        os.remove(os.path.join(d, k + "_hz.f32"))
                    except OSError:
                        pass
        if kind == "tune" and not os.environ.get("MM_NO_LEARN"):
            learn_write(job)
        set_state(job, status="running", progress=5, message="analysing")
        # relative names + cwd = the job folder: the worker never sees a path with non-ASCII letters (Windows user names)
        if kind == "tune":
            args = [worker, "vocal.wav", "reference.wav" if has_ref else "-", "."] + (["--natural"] if job.get("natural") else []) \
                   + (["--timing"] if job.get("timing") else []) + (["--refkey"] if job.get("refkey") else [])
        else:
            args = [worker, "vocal.wav", "."] + tool_args(kind, job.get("settings") or {})
        out_name = {"tune": "tuned.wav", "dyn": "dynamic.wav", "double": "double.wav"}[kind]
        p = subprocess.Popen(args, cwd=d, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE,
                             text=True, encoding="utf-8", errors="replace", **NOWIN)
        timeout = max(600, 4 * 2 * MAX_SECONDS)
        timer = threading.Timer(timeout, p.kill)
        timer.start()
        last = 0
        for line in p.stderr:
            m = re.match(r"PROGRESS (\d+)", line)
            if m:
                pr = max(5, min(99, int(m.group(1))))
                if pr != last:
                    last = pr
                    set_state(job, progress=pr, message="rendering" if pr >= 90 else "analysing")
        p.wait()
        timer.cancel()
        rep = None
        try:
            with open(os.path.join(d, "report.json"), encoding="utf-8") as f:
                rep = json.load(f)
        except Exception:
            pass
        if p.returncode == 0 and rep and rep.get("ok") and os.path.isfile(os.path.join(d, out_name)):
            set_state(job, status="done", progress=100, message="done", report=rep, seconds=round(time.time() - t0, 1))
            # the hand editor starts at once, while the user listens: it is ready when they open it (it analyses ~10 s+)
            if kind == "tune" and EDIT_WORKER and not os.environ.get("MM_NO_PREOPEN"):
                threading.Thread(target=lambda j=job: editor_for(j), daemon=True).start()
        else:
            set_state(job, status="error", error=(rep or {}).get("error") or "the worker stopped (code %s)" % p.returncode)
    except Exception as e:     # never let the thread die
        set_state(job, status="error", error="internal error: %s" % e)


def editor_for(job):
    """The hand editor's long-lived worker for this job: start it if it is not running (it analyses once, ~10 s+),
    then keep it. Returns (entry, ready_payload). It is started right after the job (pre-open) and again on demand;
    whoever comes second waits on the entry's lock, which the starter holds until the ready line is read."""
    jid = job["id"]
    with EDITORS_LOCK:
        e = EDITORS.get(jid)
        if e is not None and e["proc"].poll() is None:
            e["used"] = time.time()
        else:
            e = None
            if not EDIT_WORKER:
                return None, {"error": "the editor worker (maxmatch_edit) is not built yet"}
            d = job_dir(jid)
            if not os.path.isfile(os.path.join(d, "vocal.wav")):
                return None, {"error": "this result cannot be edited (no source on the server any more)"}
            args = [EDIT_WORKER, os.path.abspath(d)] + (["--natural"] if job.get("natural") else []) + (["--refkey"] if job.get("refkey") else [])
            proc = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                                    text=True, encoding="utf-8", errors="replace", bufsize=1, **NOWIN)
            new = {"proc": proc, "lock": threading.Lock(), "used": time.time(), "ready": None}
            new["lock"].acquire()
            EDITORS[jid] = new
    if e is not None:
        if e["ready"] is None:
            with e["lock"]:
                pass
        return e, e["ready"]
    try:
        new["ready"] = json.loads(new["proc"].stdout.readline() or "{}")
    except Exception:
        new["ready"] = {"error": "the editor failed to start"}
    finally:
        new["lock"].release()
    return new, new["ready"]


def editor_command(job, line):
    """Send one command line to the job's editor and return its one-line JSON reply (a dict)."""
    e, ready = editor_for(job)
    if e is None:
        return ready or {"error": "no editor"}, 503
    if ready and ready.get("error"):
        return ready, 500
    with e["lock"]:
        if e["proc"].poll() is not None:
            with EDITORS_LOCK:
                EDITORS.pop(job["id"], None)
            return {"error": "the editor stopped; open it again"}, 500
        try:
            e["used"] = time.time()
            e["proc"].stdin.write(line.rstrip("\n") + "\n")
            e["proc"].stdin.flush()
            reply = e["proc"].stdout.readline()
            return json.loads(reply or "{}"), 200
        except Exception as ex:
            return {"error": "editor error: %s" % ex}, 500


def close_editor(jid):
    with EDITORS_LOCK:
        e = EDITORS.pop(jid, None)
    if e:
        try:
            e["proc"].stdin.write("quit\n"); e["proc"].stdin.flush()
        except Exception:
            pass
        try:
            e["proc"].wait(timeout=3)
        except Exception:
            e["proc"].kill()


def worker_loop():
    while True:
        jid = QUEUE.get()
        with LOCK:
            if jid in WAITING:
                WAITING.remove(jid)
            job = JOBS.get(jid)
        if job and job["status"] == "queued":
            run_job(job)


def cleaner_loop():
    while True:
        time.sleep(600)
        limit = time.time() - KEEP_HOURS * 3600
        with LOCK:
            old = [j for j, v in JOBS.items() if v["created"] < limit and v["status"] not in ("running", "converting")]
        for jid in old:
            drop(jid)
        # editors idle for 15 minutes: let them go (they hold a whole analysis in memory)
        with EDITORS_LOCK:
            idle = [j for j, e in EDITORS.items() if time.time() - e["used"] > 900 or e["proc"].poll() is not None]
        for jid in idle:
            close_editor(jid)


def drop(jid):
    close_editor(jid)
    with LOCK:
        JOBS.pop(jid, None)
        if jid in WAITING:
            WAITING.remove(jid)
    shutil.rmtree(job_dir(jid), ignore_errors=True)


def load_jobs():
    for jid in os.listdir(DATA):
        p = os.path.join(DATA, jid, "job.json")
        if ID_RE.match(jid) and os.path.isfile(p):
            try:
                job = json.load(open(p, encoding="utf-8"))
            except Exception:
                continue
            if job["status"] in ("queued", "converting", "running"):
                job.update(status="error", error="the service was restarted, please upload again")
            JOBS[jid] = job


# ------------------------------------------------------------------ HTTP
class Handler(http.server.BaseHTTPRequestHandler):
    server_version = "MaxMatch/0.1"

    def log_message(self, fmt, *a):
        if os.environ.get("MM_QUIET") != "1":
            sys.stderr.write("%s %s\n" % (self.address_string(), fmt % a))
        # (2026-12-14 20:26: a download kept failing in the user's Chrome with no way to see why) - every file request
        # and every error goes to data/requests.log too, with the browser / helper that asked
        try:
            line = fmt % a
            if "/file/" in line or "/raw/" in line or ('" 4' in line or '" 5' in line):
                with open(os.path.join(DATA, "requests.log"), "a", encoding="utf-8") as f:
                    f.write("%s %s %s | %s\n" % (time.strftime("%Y-%m-%d %H:%M:%S"), self.command, line, self.headers.get("User-Agent", "")[:120]))
        except Exception:
            pass

    def send_json(self, obj, code=200):
        b = json.dumps(obj).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", str(len(b)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        if self.command != "HEAD":
            self.wfile.write(b)

    def job_from_path(self, jid):
        if not ID_RE.match(jid):
            return None
        return JOBS.get(jid)

    def do_GET(self):
        path = self.path.split("?")[0]
        if path in ("/", "/index.html"):
            with open(os.path.join(ROOT, "index.html"), "rb") as f:
                b = f.read()
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(b)))
            self.end_headers()
            self.wfile.write(b)
            return
        if path == "/api/config":         # v6: the price shown on the home page and whether a before/after demo is there
            demo = all(os.path.isfile(os.path.join(ROOT, "demo", n)) for n in ("before.mp3", "after.mp3"))
            return self.send_json({"price": os.environ.get("MM_PRICE", ""), "studio": os.environ.get("MM_STUDIO_PRICE", "200 000"), "demo": demo,
                                   "song": os.environ.get("MM_SONG_PRICE", "50 000"), "plan_studio": os.environ.get("MM_PLAN_STUDIO", "750 000"),
                                   "plan_premier": os.environ.get("MM_PLAN_PREMIER", "1 500 000"), "pay": False})
        m = re.match(r"^/demo/(before|after)\.mp3$", path)
        if m:
            fp = os.path.join(ROOT, "demo", m.group(1) + ".mp3")
            return self.send_file(fp, m.group(1) + ".mp3") if os.path.isfile(fp) else self.send_json({"error": "not found"}, 404)
        m = re.match(r"^/api/job/([0-9a-f]{32})$", path)
        if m:
            job = self.job_from_path(m.group(1))
            return self.send_json(public(job)) if job else self.send_json({"error": "not found"}, 404)
        # the same audio under a neutral name and type, for the page to fetch whole and play from memory (2026-12-10: in
        # the user's Chrome a fetch of ".../tuned.wav" came back without the file - a download helper or the cache - and
        # playback from another position stalled; in the app's own browser on the same PC both worked)
        m = re.match(r"^/api/job/([0-9a-f]{32})/raw/(tuned|vocal|dynamic|double|double_only)$", path)
        if m:
            job = self.job_from_path(m.group(1))
            f = os.path.join(job_dir(job["id"]), m.group(2) + ".wav") if job else ""
            if not job or not os.path.isfile(f):
                return self.send_json({"error": "not found"}, 404)
            return self.send_file(f, m.group(2) + ".bin")
        m = re.match(r"^/api/job/([0-9a-f]{32})/file/([A-Za-z0-9_.]+)$", path)
        if m:
            job = self.job_from_path(m.group(1))
            name = m.group(2)
            if not job or name not in SERVED or not os.path.isfile(os.path.join(job_dir(job["id"]), name)):
                return self.send_json({"error": "not found"}, 404)
            dl = None
            if "dl=1" in (self.path.split("?", 1)[1] if "?" in self.path else "") and name.endswith(".wav"):
                stem = os.path.splitext(job.get("name") or "")[0].strip() or "vocal"      # (QA 2026-12-14: was always "tuned.wav")
                dl = stem + "_" + name
            return self.send_file(os.path.join(job_dir(job["id"]), name), name, dl)
        m = re.match(r"^/api/job/([0-9a-f]{32})/edit/open$", path)
        if m:
            job = self.job_from_path(m.group(1))
            if not job:
                return self.send_json({"error": "not found"}, 404)
            if job.get("status") != "done":
                return self.send_json({"error": "the result is not ready"}, 409)
            _, ready = editor_for(job)
            return self.send_json(ready or {"error": "no editor"}, 200 if ready and not ready.get("error") else 500)
        if path == "/api/jobs":          # the status of some jobs (the page keeps its own list of ids)
            from urllib.parse import parse_qs
            ids = (parse_qs(self.path.split("?", 1)[1]).get("ids") or [""])[0].split(",") if "?" in self.path else []
            out = [public(JOBS[i]) for i in ids[:60] if ID_RE.match(i) and i in JOBS]
            for o in out:
                o["report"] = None          # (the list needs no report)
            return self.send_json({"jobs": out})
        if path == "/api/info":
            return self.send_json({"worker": bool(WORKER), "dyn": bool(DYN_WORKER), "double": bool(DOUBLE_WORKER), "max_mb": MAX_MB, "max_seconds": MAX_SECONDS, "keep_hours": KEEP_HOURS})
        self.send_json({"error": "not found"}, 404)

    def send_file(self, p, name, dl=None):
        size = os.path.getsize(p)
        ctype = {"wav": "audio/wav", "json": "application/json", "mp3": "audio/mpeg"}.get(name.rsplit(".", 1)[-1], "application/octet-stream")
        start, end, code = 0, size - 1, 200
        rng = self.headers.get("Range")
        if rng:
            m = re.match(r"bytes=(\d*)-(\d*)$", rng.strip())
            if m and (m.group(1) or m.group(2)):
                if m.group(1):
                    start = int(m.group(1))
                    end = int(m.group(2)) if m.group(2) else size - 1
                else:
                    start = max(0, size - int(m.group(2)))
                end = min(end, size - 1)
                if start > end or start >= size:
                    self.send_response(416)
                    self.send_header("Content-Range", "bytes */%d" % size)
                    self.end_headers()
                    return
                code = 206
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        if not name.endswith(".wav"):                      # (the .wav itself as before: a media element seeks through ranges)
            self.send_header("Cache-Control", "no-store")
        self.send_header("Accept-Ranges", "bytes")
        if dl:
            ascii_name = re.sub(r"[^A-Za-z0-9 ._-]", "_", dl)
            self.send_header("Content-Disposition", "attachment; filename=\"%s\"; filename*=UTF-8''%s" % (ascii_name, quote(dl)))
        self.send_header("Content-Length", str(end - start + 1))
        if code == 206:
            self.send_header("Content-Range", "bytes %d-%d/%d" % (start, end, size))
        if name.endswith(".wav") and self.path.endswith("?dl=1") and not dl:
            # (2026-12-14 20:20, the user's Chrome: "Файл недоступен на сайте" - with the song's name added above this sent a
            # second Content-Disposition, and Chrome refuses a response with two different ones)
            self.send_header("Content-Disposition", 'attachment; filename="%s"' % name)
        self.end_headers()
        if self.command == "HEAD":         # (a download helper asks with HEAD first; there was no HEAD at all - 501)
            return
        with open(p, "rb") as f:
            f.seek(start)
            left = end - start + 1
            while left > 0:
                b = f.read(min(65536, left))
                if not b:
                    break
                try:
                    self.wfile.write(b)
                except OSError:            # the browser dropped the request (a seek, a new source); on Windows ConnectionAbortedError
                    return
                left -= len(b)

    def do_HEAD(self):
        self.do_GET()

    def do_POST(self):
        path = self.path.split("?")[0]
        if path == "/api/job":
            from urllib.parse import parse_qs
            q = parse_qs(self.path.split("?", 1)[1]) if "?" in self.path else {}
            kind = (q.get("kind") or ["tune"])[0]
            if kind not in KINDS:
                return self.send_json({"error": "bad kind"}, 400)
            parent = None
            frm, src = (q.get("from") or [""])[0], (q.get("src") or [""])[0]
            if frm:
                parent = self.job_from_path(frm)
                fn = FROM_FILES.get(src)
                if not parent or not fn or not os.path.isfile(os.path.join(job_dir(parent["id"]), fn)):
                    return self.send_json({"error": "the earlier result is not there any more"}, 404)
            jid = uuid.uuid4().hex
            os.makedirs(job_dir(jid))
            job = {"id": jid, "status": "new", "progress": 0, "message": "", "error": None, "created": time.time(), "uploaded": {}, "ext": {}, "report": None,
                   "seconds": None, "kind": kind, "parent": parent["id"] if parent else None, "name": "", "settings": None}
            if parent:
                shutil.copyfile(os.path.join(job_dir(parent["id"]), FROM_FILES[src]), os.path.join(job_dir(jid), "vocal.wav"))
                job.update(uploaded={"vocal": parent.get("name") or "vocal"}, ext={"vocal": ".wav"}, preconverted=True, name=parent.get("name") or "")
            with LOCK:
                JOBS[jid] = job
            save(job)
            return self.send_json({"id": jid})
        m = re.match(r"^/api/job/([0-9a-f]{32})/dyn$", path)          # Dinamika again: other settings / hand gains, no new analysis (fast)
        if m:
            job = self.job_from_path(m.group(1))
            if not job or job.get("kind") != "dyn" or job.get("status") != "done":
                return self.send_json({"error": "not found"}, 404)
            try:
                body = json.loads(self.rfile.read(int(self.headers.get("Content-Length") or 0)) or b"{}")
            except Exception:
                return self.send_json({"error": "bad request"}, 400)
            given = {k: [body[k]] for k in ("amount", "max", "keep") if k in body}
            st = {k: v for k, v in parse_settings("dyn", given).items() if k in given}
            manual = str(body.get("manual", ""))
            if not re.match(r"^[0-9]+:(-?[0-9.]+|nan)(,[0-9]+:(-?[0-9.]+|nan))*$", manual or "0:nan"):
                return self.send_json({"error": "bad manual"}, 400)
            with AGAIN_LOCK:
                args = [DYN_WORKER, "vocal.wav", ".", "--again"] + tool_args("dyn", {**(job.get("settings") or {}), **st}) + (["--manual", manual] if manual else [])
                if not DYN_WORKER:
                    return self.send_json({"error": "the worker is not built yet"}, 503)
                r = subprocess.run(args, cwd=job_dir(job["id"]), capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=300, **NOWIN)
                try:
                    rep = json.load(open(os.path.join(job_dir(job["id"]), "report.json"), encoding="utf-8"))
                except Exception:
                    rep = None
                if r.returncode != 0 or not rep or not rep.get("ok"):
                    return self.send_json({"error": (rep or {}).get("error") or "the worker stopped"}, 500)
                job["settings"] = {**(job.get("settings") or {}), **st}
                set_state(job, report=rep)
            return self.send_json({"ok": True, "report": rep, "settings": job["settings"]})
        m = re.match(r"^/api/job/([0-9a-f]{32})/edit$", path)
        if m:
            job = self.job_from_path(m.group(1))
            if not job:
                return self.send_json({"error": "not found"}, 404)
            try:
                body = json.loads(self.rfile.read(int(self.headers.get("Content-Length") or 0)) or b"{}")
            except Exception:
                return self.send_json({"error": "bad request"}, 400)
            cmd = body.get("cmd")
            if cmd == "note":
                line = "note %d %d" % (int(body["index"]), int(round(float(body["cents"]))))
            elif cmd in ("toggle", "clear"):
                line = "%s %d" % (cmd, int(body["index"]))
            elif cmd == "vibrato":
                line = "vibrato %d %.3f" % (int(body["index"]), float(body["keep"]))
            elif cmd == "drift":
                line = "drift %d %.3f" % (int(body["index"]), float(body["keep"]))
            elif cmd == "formant":
                line = "formant %d %d" % (int(body["index"]), int(round(float(body["cents"]))))
            elif cmd == "gain":
                line = "gain %d %.2f" % (int(body["index"]), float(body["db"]))
            elif cmd == "region":
                line = "region %.3f %.3f %d" % (float(body["t0"]), float(body["t1"]), int(round(float(body["cents"]))))
            elif cmd == "regionclear":
                line = "regionclear %.3f %.3f" % (float(body["t0"]), float(body["t1"]))
            elif cmd == "reset":
                line = "reset"
            elif cmd == "multi":       # several notes at once: items [[op, index, value], ...]
                items = body.get("items") or []
                ops = {"note", "clear", "own", "vibrato", "drift", "formant", "gain"}
                if not isinstance(items, list) or not 0 < len(items) <= 5000 or any(not isinstance(x, list) or len(x) != 3 or x[0] not in ops for x in items):
                    return self.send_json({"error": "bad items"}, 400)
                line = "multi %d %s" % (len(items), " ".join("%s %d %.3f" % (x[0], int(x[1]), float(x[2])) for x in items))
            else:
                return self.send_json({"error": "bad command"}, 400)
            reply, code = editor_command(job, line)
            if code == 200 and isinstance(reply, dict) and reply.get("ok"):
                try:
                    n = learn_record(job, body)
                    if n is not None:
                        reply = dict(reply, learn_cases=n)       # shown under the editor: what is kept as a lesson
                except Exception:
                    pass        # learning never breaks an edit
            return self.send_json(reply, code)
        m = re.match(r"^/api/job/([0-9a-f]{32})/edit/close$", path)
        if m:
            job = self.job_from_path(m.group(1))
            if job:
                close_editor(job["id"])
            return self.send_json({"ok": True})
        m = re.match(r"^/api/job/([0-9a-f]{32})/start$", path)
        if m:
            job = self.job_from_path(m.group(1))
            if not job:
                return self.send_json({"error": "not found"}, 404)
            # the reference is optional: without it the vocal is cleaned by its own key
            if job["status"] != "new" or "vocal" not in job["uploaded"]:
                return self.send_json({"error": "upload the vocal first"}, 400)
            kind = job.get("kind", "tune")
            if not {"tune": WORKER, "dyn": DYN_WORKER, "double": DOUBLE_WORKER}[kind]:
                return self.send_json({"error": "the worker for this tool is not built yet"}, 503)
            q = (self.path.split("?", 1) + [""])[1]
            if kind != "tune":
                from urllib.parse import parse_qs
                job["settings"] = parse_settings(kind, parse_qs(q))
            job["natural"] = "strength=natural" in q     # without Follow
            job["timing"] = "timing=1" in q              # note starts toward the reference's (gentle)
            job["refkey"] = "refkey=1" in q              # a vocal in another key moved into the reference's
            with LOCK:
                WAITING.append(job["id"])
            set_state(job, status="queued", message="waiting")
            QUEUE.put(job["id"])
            return self.send_json(public(job))
        self.send_json({"error": "not found"}, 404)

    def do_PUT(self):
        m = re.match(r"^/api/job/([0-9a-f]{32})/upload/(vocal|reference)$", self.path.split("?")[0])
        if not m:
            return self.send_json({"error": "not found"}, 404)
        job = self.job_from_path(m.group(1))
        kind = m.group(2)
        if not job or job["status"] != "new":
            return self.send_json({"error": "not found or already started"}, 404)
        name = ""
        if "?" in self.path:
            from urllib.parse import parse_qs, unquote
            name = unquote((parse_qs(self.path.split("?", 1)[1]).get("name") or [""])[0])
        ext = os.path.splitext(name)[1].lower()
        if ext not in ALLOWED_EXT:
            return self.send_json({"error": "unsupported file type (use wav, mp3, m4a, flac, aiff, ogg)"}, 415)
        try:
            n = int(self.headers.get("Content-Length", ""))
        except ValueError:
            return self.send_json({"error": "length required"}, 411)
        if n <= 0:
            return self.send_json({"error": "the file is empty"}, 400)
        if n > MAX_MB * 1024 * 1024:
            drain = min(n, 4 * 1024 * 1024)        # read a little of the body (capped) so the client can receive the 413, not a reset
            while drain > 0:
                b = self.rfile.read(min(1 << 20, drain))
                if not b:
                    break
                drain -= len(b)
            return self.send_json({"error": "file too large (max %d MB)" % MAX_MB}, 413)
        dst = os.path.join(job_dir(job["id"]), "in_" + kind + ext)
        for old in [f for f in os.listdir(job_dir(job["id"])) if f.startswith("in_" + kind)]:
            os.remove(os.path.join(job_dir(job["id"]), old))
        left = n
        with open(dst, "wb") as f:
            while left > 0:
                b = self.rfile.read(min(1 << 20, left))
                if not b:
                    break
                f.write(b)
                left -= len(b)
        if left:
            os.remove(dst)
            return self.send_json({"error": "upload interrupted"}, 400)
        job["uploaded"][kind] = os.path.basename(name)[:80]
        if kind == "vocal":
            job["name"] = os.path.basename(name)[:80]
        job["ext"][kind] = ext
        save(job)
        return self.send_json({"ok": True})

    def do_DELETE(self):
        m = re.match(r"^/api/job/([0-9a-f]{32})$", self.path.split("?")[0])
        if not m or not self.job_from_path(m.group(1)):
            return self.send_json({"error": "not found"}, 404)
        job = JOBS[m.group(1)]
        if job["status"] in ("running", "converting"):
            return self.send_json({"error": "it is working, wait for it to finish"}, 409)
        drop(m.group(1))
        return self.send_json({"ok": True})


class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    allow_reuse_address = True


def main():
    load_jobs()
    threading.Thread(target=worker_loop, daemon=True).start()
    threading.Thread(target=cleaner_loop, daemon=True).start()
    srv = Server((HOST, PORT), Handler)
    print("Max Match: http://%s:%d   (worker: %s, data: %s)" % (HOST, PORT, WORKER or "NOT BUILT", DATA), flush=True)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
