# usage: MM_WORKER=... python3 test_learn.py <vocal.wav> <reference.wav>   (learning from hand corrections, end to end)
# end to end: job 1 -> three "as sung" corrections in the editor -> job 2 on the same pair learns them
import json, os, socket, subprocess, sys, tempfile, time, urllib.request
ROOT = os.path.dirname(os.path.abspath(__file__)); V, R = sys.argv[1], sys.argv[2]
s = socket.socket(); s.bind(("127.0.0.1", 0)); port = s.getsockname()[1]; s.close()
data = tempfile.mkdtemp()
env = dict(os.environ, MM_PORT=str(port), MM_DATA=data, MM_QUIET="1", MM_NO_RMVPE="1", MM_NO_PREOPEN="1")
p = subprocess.Popen([sys.executable, ROOT + "/server.py"], env=env, stdout=subprocess.PIPE, text=True); p.stdout.readline()
base = "http://127.0.0.1:%d" % port
def call(m, u, body=None, raw=None):
    d = raw if raw is not None else (json.dumps(body).encode() if body is not None else None)
    rq = urllib.request.Request(base + u, data=d, method=m, headers={"Content-Type": "application/json"})
    with urllib.request.urlopen(rq, timeout=900) as r: return json.loads(r.read() or b"{}")
def run():
    j = call("POST", "/api/job", {})["id"]
    for kind, f in (("vocal", V), ("reference", R)):
        call("PUT", "/api/job/%s/upload/%s?name=a.wav" % (j, kind), raw=open(f, "rb").read())
    call("POST", "/api/job/%s/start" % j, {})
    while True:
        st = call("GET", "/api/job/%s" % j)
        if st["status"] in ("done", "error"): return j, st
        time.sleep(1)
try:
    j1, st1 = run(); print("job1", st1["status"], "learned_notes", st1["report"].get("learned_notes"))
    cv = json.load(open(os.path.join(data, "jobs", j1, "curves.json"))) if os.path.isdir(os.path.join(data, "jobs")) else None
    if cv is None:
        cands = [os.path.join(dp, "curves.json") for dp, dn, fn in os.walk(data) if "curves.json" in fn and j1 in dp]
        cv = json.load(open(cands[0]))
    import math
    X = cv["notes_x"]; N = cv["notes"]
    def dist(a, b): return math.sqrt(sum((2.0 if q == 5 else 1.0) * (a[q] - b[q]) ** 2 for q in range(6)))
    best = None
    for t in range(len(X)):
        if N[t][2] != "tuned": continue
        near = sorted((dist(X[t], X[o]), o) for o in range(len(X)) if o != t and N[o][2] == "tuned")
        if len(near) >= 3 and near[2][0] < 0.45 and (best is None or near[2][0] < best[0]): best = (near[2][0], t, [o for d, o in near[:3]])
    print("target note", best[1], "taught on", best[2], "spread", round(best[0], 2))
    tuned = best[2]; TARGET = best[1]
    print("correcting notes", tuned, [cv["notes_x"][i] for i in tuned])
    print("open", call("GET", "/api/job/%s/edit/open" % j1).get("ok"))
    for i in tuned:
        r = call("POST", "/api/job/%s/edit" % j1, {"cmd": "multi", "items": [["own", i, 0]]}); print("own", i, r.get("ok"))
    cases = json.load(open(os.path.join(data, "learn", "cases.json"))); print("cases kept", len(cases), set(c["rule"] for c in cases.values()))
    j2, st2 = run(); print("job2", st2["status"], "learned_notes", st2["report"].get("learned_notes"))
    cands = [os.path.join(dp, "curves.json") for dp, dn, fn in os.walk(data) if "curves.json" in fn and j2 in dp]
    cv2 = json.load(open(cands[0])); L = [i for i, n in enumerate(cv2["notes"]) if len(n) > 6 and n[6] == 1]
    print("job2 learned notes", L, "decisions", [cv2["notes"][i][2] for i in L]); print("TARGET learned:", TARGET in L)
finally:
    p.terminate()
