#!/usr/bin/env python3
"""End-to-end test of the Max Match local service: starts server.py on a free port with a fast synthetic pair and checks
the whole flow (upload, queue, worker, play / download with Range, errors, limits). Usage: python3 test_e2e.py <vocal.wav> <reference.wav>
(a short pair of any two vocal files; `vocalmatch_gen wav <seed> <dir>` makes synthetic ones). MM_WORKER must point to maxmatch_job."""
import json, os, shutil, socket, subprocess, sys, tempfile, time, urllib.request, urllib.error

HERE = os.path.dirname(os.path.abspath(__file__))
V, R = sys.argv[1], sys.argv[2]
OK = FAIL = 0

def ok(c, name):
    global OK, FAIL
    print(("ok   " if c else "FAIL ") + name)
    c = bool(c); OK += c; FAIL += (not c)

def free_port():
    s = socket.socket(); s.bind(("127.0.0.1", 0)); p = s.getsockname()[1]; s.close(); return p

def start(extra_env):
    port = free_port(); data = tempfile.mkdtemp()
    env = dict(os.environ, MM_PORT=str(port), MM_DATA=data, MM_QUIET="1", **extra_env)
    p = subprocess.Popen([sys.executable, os.path.join(HERE, "server.py")], env=env, stdout=subprocess.PIPE, text=True)
    p.stdout.readline()
    return p, "http://127.0.0.1:%d" % port, data

def call(method, url, body=None, headers=None):
    req = urllib.request.Request(url, data=body, method=method, headers=headers or {})
    try:
        with urllib.request.urlopen(req) as r:
            return r.status, r.read(), dict(r.headers)
    except urllib.error.HTTPError as e:
        return e.code, e.read(), dict(e.headers)

def jcall(*a, **k):
    c, b, h = call(*a, **k)
    try: return c, json.loads(b)
    except Exception: return c, {}

def run_pair(base, vpath, rpath, vname=None, rname=None):
    c, j = jcall("POST", base + "/api/job"); jid = j["id"]
    for kind, p, nm in (("vocal", vpath, vname), ("reference", rpath, rname)):
        c, j = jcall("PUT", "%s/api/job/%s/upload/%s?name=%s" % (base, jid, kind, nm or os.path.basename(p)), open(p, "rb").read())
        if c != 200: return jid, {"status": "error", "error": "upload %s: %s %s" % (kind, c, j)}
    c, j = jcall("POST", "%s/api/job/%s/start" % (base, jid))
    if c != 200: return jid, {"status": "error", "error": "start: %s %s" % (c, j)}
    for _ in range(600):
        time.sleep(1)
        c, j = jcall("GET", "%s/api/job/%s" % (base, jid))
        if j.get("status") in ("done", "error"): break
    return jid, j

tmp = tempfile.mkdtemp()
p, base, data = start({})
try:
    c, j = jcall("GET", base + "/api/info"); ok(c == 200 and j.get("worker") is True, "worker found")
    c, b, h = call("GET", base + "/"); ok(c == 200 and b"Max Match" in b, "page served")
    # flow with WAV
    jid, j = run_pair(base, V, R)
    ok(j.get("status") == "done", "wav pair -> done (%s)" % j.get("error"))
    rep = j.get("report") or {}
    ok(rep.get("ok") and rep["notes"]["total"] > 0, "report has notes: %s" % rep.get("notes"))
    c, b, h = call("GET", "%s/api/job/%s/file/tuned.wav" % (base, jid)); ok(c == 200 and b[:4] == b"RIFF" and len(b) > 10000, "tuned.wav downloads")
    size = len(b)
    c, b2, h = call("GET", "%s/api/job/%s/file/tuned.wav" % (base, jid), headers={"Range": "bytes=100-199"})
    ok(c == 206 and b2 == b[100:200] and h.get("Content-Range") == "bytes 100-199/%d" % size, "Range request (audio seek)")
    c, b2, h = call("GET", "%s/api/job/%s/file/tuned.wav" % (base, jid), headers={"Range": "bytes=-50"}); ok(c == 206 and b2 == b[-50:], "suffix Range")
    c, b2, h = call("GET", "%s/api/job/%s/file/vocal.wav" % (base, jid)); ok(c == 200, "before file (vocal.wav) downloads")
    c, _ = jcall("GET", "%s/api/job/%s/file/..%%2F..%%2Fetc%%2Fpasswd" % (base, jid)); ok(c == 404, "path traversal refused")
    c, _ = jcall("GET", "%s/api/job/%s/file/in_vocal.wav" % (base, jid)); ok(c == 404, "only the listed files are served")
    c, _ = jcall("GET", base + "/api/job/../../etc"); ok(c == 404, "bad job id refused")
    # errors
    c, j2 = jcall("POST", base + "/api/job"); j2id = j2["id"]
    c, _ = jcall("POST", "%s/api/job/%s/start" % (base, j2id)); ok(c == 400, "start without files refused")
    # no reference: the vocal alone is cleaned by its own key; timing + refkey options pass through
    c, j6 = jcall("POST", base + "/api/job"); jcall("PUT", "%s/api/job/%s/upload/vocal?name=v.wav" % (base, j6["id"]), open(V, "rb").read())
    c, _ = jcall("POST", "%s/api/job/%s/start" % (base, j6["id"]))
    for _ in range(300):
        time.sleep(1); c, st = jcall("GET", "%s/api/job/%s" % (base, j6["id"]))
        if st.get("status") in ("done", "error"): break
    ok(st.get("status") == "done" and (st.get("report") or {}).get("no_reference") is True, "vocal alone (no reference) -> done (%s)" % st.get("error"))
    c, j7 = jcall("POST", base + "/api/job")
    for kind, pth in (("vocal", V), ("reference", R)): jcall("PUT", "%s/api/job/%s/upload/%s?name=a.wav" % (base, j7["id"], kind), open(pth, "rb").read())
    c, _ = jcall("POST", "%s/api/job/%s/start?strength=natural&timing=1&refkey=1" % (base, j7["id"]))
    for _ in range(300):
        time.sleep(1); c, st = jcall("GET", "%s/api/job/%s" % (base, j7["id"]))
        if st.get("status") in ("done", "error"): break
    rp = st.get("report") or {}
    ok(st.get("status") == "done" and rp.get("timing") is True and rp.get("strength") == "natural" and rp.get("to_reference_key") is True, "options natural + timing + refkey reach the worker (%s)" % st.get("error"))
    c, _ = jcall("PUT", "%s/api/job/%s/upload/vocal?name=a.txt" % (base, j2id), b"hello"); ok(c == 415, "unsupported type refused")
    c, _ = jcall("PUT", "%s/api/job/%s/upload/vocal?name=a.wav" % (base, j2id), b""); ok(c in (400, 411), "empty upload refused (400: the file is empty)")
    # not audio with a .wav name
    open(tmp + "/bad.wav", "wb").write(b"this is not audio" * 100)
    jid3, j3 = run_pair(base, tmp + "/bad.wav", R); ok(j3.get("status") == "error" and j3.get("error"), "garbage file -> clear error: %s" % j3.get("error"))
    # a 1 s file (written with the wave module: no ffmpeg needed)
    import wave
    with wave.open(V) as w0, wave.open(tmp + "/short.wav", "wb") as w1:
        w1.setparams(w0.getparams()); w1.writeframes(w0.readframes(w0.getframerate()))
    jid4, j4 = run_pair(base, tmp + "/short.wav", R); ok(j4.get("status") == "error" and "shorter" in (j4.get("error") or ""), "1 s file -> error: %s" % j4.get("error"))
    # other formats and rates: mp3 at 44.1 kHz for the vocal, m4a for the reference (only where ffmpeg exists)
    if shutil.which("ffmpeg") or os.path.isfile(os.path.join(HERE, "bin", "ffmpeg")) or os.path.isfile(os.path.join(HERE, "bin", "ffmpeg.exe")):
        ff = shutil.which("ffmpeg") or os.path.join(HERE, "bin", "ffmpeg")
        subprocess.run([ff, "-v", "error", "-y", "-i", V, "-ar", "44100", "-b:a", "192k", tmp + "/v.mp3"], check=True)
        subprocess.run([ff, "-v", "error", "-y", "-i", R, "-ar", "32000", tmp + "/r.m4a"], check=True)
        jid5, j5 = run_pair(base, tmp + "/v.mp3", tmp + "/r.m4a"); ok(j5.get("status") == "done", "mp3 (44.1 kHz) + m4a (32 kHz) -> done (%s)" % j5.get("error"))
    else:
        print("skip mp3/m4a test: no ffmpeg here")
    # delete
    c, _ = jcall("DELETE", "%s/api/job/%s" % (base, jid)); ok(c == 200 and not os.path.isdir(os.path.join(data, jid)), "job deleted with its files")
    c, _ = jcall("GET", "%s/api/job/%s" % (base, jid)); ok(c == 404, "deleted job gone")
    # two jobs at once: second waits, both finish
    ids = []
    for _ in range(2):
        c, j = jcall("POST", base + "/api/job"); ids.append(j["id"])
        for kind, pth in (("vocal", V), ("reference", R)): jcall("PUT", "%s/api/job/%s/upload/%s?name=%s" % (base, ids[-1], kind, os.path.basename(pth)), open(pth, "rb").read())
        jcall("POST", "%s/api/job/%s/start" % (base, ids[-1]))
    c, j = jcall("GET", "%s/api/job/%s" % (base, ids[1])); ok(j.get("queue_position", 0) >= 0 and j.get("status") in ("queued", "converting", "running", "done"), "second job queued: %s pos %s" % (j.get("status"), j.get("queue_position")))
    for i in ids:
        for _ in range(300):
            c, j = jcall("GET", "%s/api/job/%s" % (base, i))
            if j.get("status") in ("done", "error"): break
            time.sleep(1)
        ok(j.get("status") == "done", "queued job %s finished" % i[:6])
finally:
    p.terminate(); shutil.rmtree(data, ignore_errors=True)

# a server with a tiny size limit
p, base, data = start({"MM_MAX_MB": "1"})
try:
    c, j = jcall("POST", base + "/api/job")
    try:
        c2, _ = jcall("PUT", "%s/api/job/%s/upload/vocal?name=a.wav" % (base, j["id"]), b"\0" * (2 * 1024 * 1024))
        ok(c2 == 413, "file over the size limit refused (413)")
    except Exception as e:
        ok(any(w in str(e) for w in ("Broken pipe", "reset", "Connection", "closed")), "file over the size limit refused (connection closed)")
finally:
    p.terminate(); shutil.rmtree(data, ignore_errors=True)
shutil.rmtree(tmp, ignore_errors=True)
print("\n%d ok, %d failed" % (OK, FAIL))
sys.exit(1 if FAIL else 0)
