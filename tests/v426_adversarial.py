#!/usr/bin/env python3
"""Focused adversarial correctness guards for coordinator, worker and watch mode."""
from __future__ import annotations
import hashlib, http.server, json, os, pathlib, shutil, signal, socket, subprocess, sys, tempfile, threading, time, urllib.error, urllib.request
NIFT = os.environ.get("NIFT_BIN", "./nift")
ROOT = pathlib.Path(__file__).resolve().parents[1]
PY=sys.executable

def free_port():
    s=socket.socket(); s.bind(("127.0.0.1",0)); p=s.getsockname()[1]; s.close(); return p

def check(cond, msg):
    if not cond: raise AssertionError(msg)

def http_json(url, method="GET", body=None, token=None, timeout=10):
    data = json.dumps(body).encode() if body is not None else None
    headers = {"Content-Type":"application/json"}
    if token: headers["Authorization"] = "Bearer " + token
    req = urllib.request.Request(url, data=data, method=method, headers=headers)
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            raw=r.read(); return r.status, json.loads(raw.decode() or "{}")
    except urllib.error.HTTPError as e:
        raw=e.read()
        try: parsed=json.loads(raw.decode() or "{}")
        except Exception: parsed={"raw":raw.decode(errors="replace")}
        return e.code, parsed

class CoordinatorProc:
    def __init__(self, root, port=None):
        self.root=pathlib.Path(root); self.root.mkdir(parents=True,exist_ok=True)
        self.port=port or free_port(); self.proc=None
    @property
    def url(self): return f"http://127.0.0.1:{self.port}"
    def start(self, expect_ok=True):
        script=ROOT/"tools"/"distributed_coordinator.py"
        self.proc=subprocess.Popen([PY,str(script),"--host","127.0.0.1","--port",str(self.port),
                                    "--root",str(self.root),"--token","secret","--lease-seconds","5"],
                                   stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True)
        deadline=time.time()+8
        while time.time()<deadline:
            if self.proc.poll() is not None: break
            try: socket.create_connection(("127.0.0.1",self.port),timeout=.2).close(); return True
            except OSError: time.sleep(.05)
        if expect_ok:
            err=self.proc.stderr.read() if self.proc and self.proc.poll() is not None else ""
            raise AssertionError(f"coordinator failed to start: {err[:500]}")
        return False
    def stop(self):
        if self.proc and self.proc.poll() is None:
            self.proc.terminate()
            try: self.proc.wait(timeout=5)
            except subprocess.TimeoutExpired: self.proc.kill(); self.proc.wait()

def test_coordinator_persistence_and_corruption():
    root=pathlib.Path(tempfile.mkdtemp(prefix="coord-persist-"))
    try:
        c=CoordinatorProc(root); c.start()
        try:
            # Make journal creation fail deterministically (directory at path works for root too).
            (root/"coordinator-journal.jsonl").mkdir()
            st,body=http_json(c.url+"/v1/projects/p/jobs","POST",
                {"key":"k1","task":"t","command":"true","project":"p","task":"t"},token="secret")
            check(st>=500, f"persistence failure was acknowledged as {st}: {body}")
        finally: c.stop()
        (root/"coordinator-journal.jsonl").rmdir()
        c2=CoordinatorProc(root,c.port); c2.start()
        try:
            st,body=http_json(c2.url+"/v1/projects/p/jobs","POST",
                {"key":"k1","task":"t","command":"true","project":"p","task":"t"},token="secret")
            check(st==201, f"unacknowledged job reappeared or recovery failed: {st} {body}")
        finally: c2.stop()
    finally: shutil.rmtree(root,ignore_errors=True)
    # Corrupt snapshot must fail closed, not start empty.
    root=pathlib.Path(tempfile.mkdtemp(prefix="coord-corrupt-"))
    try:
        (root/"coordinator-state.json").write_text("{broken")
        c=CoordinatorProc(root); ok=c.start(expect_ok=False); c.stop()
        check(not ok, "coordinator started with corrupt state instead of failing closed")
    finally: shutil.rmtree(root,ignore_errors=True)

def test_coordinator_platform_and_capacity_matching():
    root=pathlib.Path(tempfile.mkdtemp(prefix="coord-platform-"))
    c=CoordinatorProc(root); c.start()
    try:
        st,_=http_json(c.url+"/v1/workers/register","POST",{"id":"w-linux","platform":"linux-x86_64",
            "cpus":4,"memoryMb":4096,"named":{"slot":1},"capabilities":["cc"]},token="secret")
        check(st==200, f"worker register failed: {st}")
        def submit(key,**extra):
            body={"key":key,"task":"t","command":"true",**extra}
            st,j=http_json(c.url+"/v1/projects/p/jobs","POST",body,token="secret")
            check(st==201, f"submit failed {st} {j}"); return j
        win=submit("win",platform="windows-x86_64",priority=100)
        lin=submit("lin",platform="linux-x86_64",priority=10)
        generic=submit("any",priority=1)
        # Conflicting poll declaration rejected.
        st,_=http_json(c.url+"/v1/workers/w-linux/poll","POST",{"platform":"windows-x86_64"},token="secret")
        check(st==400, f"conflicting poll platform accepted: {st}")
        leased=[]
        for _ in range(3):
            st,resp=http_json(c.url+"/v1/workers/w-linux/poll","POST",{},token="secret")
            check(st==200, f"poll failed: {st} {resp}")
            job=resp.get("job")
            if job: leased.append(job["key"])
        check(leased==["lin","any"], f"platform/generic selection wrong: {leased}")
        st,j=http_json(c.url+"/v1/projects/p/jobs/"+win["id"],"GET",token="secret")
        check(st==200 and j["status"]=="pending", f"windows job was not left pending: {j}")
        # Unknown memory capacity must not satisfy a positive memory requirement.
        st,_=http_json(c.url+"/v1/workers/register","POST",{"id":"w-unknown","platform":"linux-x86_64",
            "cpus":4,"memoryMb":0,"named":{},"capabilities":[]},token="secret")
        check(st==200, "unknown-capacity worker register failed")
        mem=submit("mem",platform="linux-x86_64",minMemoryMb=100,priority=200)
        st,resp=http_json(c.url+"/v1/workers/w-unknown/poll","POST",{},token="secret")
        check(resp.get("job") is None, f"unknown worker memory capacity accepted memory job: {resp}")
    finally:
        c.stop(); shutil.rmtree(root,ignore_errors=True)

class MockCoordinator:
    def __init__(self, responses):
        self.calls=[]; self.lock=threading.Lock(); self.responses=responses
        outer=self
        class Handler(http.server.BaseHTTPRequestHandler):
            protocol_version="HTTP/1.1"
            def log_message(self,*a): pass
            def _handle(self, method):
                length=int(self.headers.get("Content-Length","0") or 0)
                raw=self.rfile.read(length) if length else b""
                key=(method, self.path)
                with outer.lock:
                    outer.calls.append((method,self.path,raw))
                    action=outer.responses.get(key, outer.responses.get((method,"*")))
                if action is None: status,body,ctype=404,{"error":"not mocked"},None
                elif callable(action): status,body,ctype=action(raw)
                else: status,body,ctype=action
                if isinstance(body,(dict,list)): body=json.dumps(body).encode(); ctype=ctype or "application/json"
                elif isinstance(body,str): body=body.encode()
                self.send_response(status)
                self.send_header("Content-Type",ctype or "application/json")
                self.send_header("Content-Length",str(len(body)))
                self.end_headers(); self.wfile.write(body)
            def do_GET(self): self._handle("GET")
            def do_POST(self): self._handle("POST")
            def do_PUT(self): self._handle("PUT")
        self.server=http.server.ThreadingHTTPServer(("127.0.0.1",0),Handler)
        self.port=self.server.server_address[1]
        self.thread=threading.Thread(target=self.server.serve_forever,daemon=True); self.thread.start()
    @property
    def url(self): return f"http://127.0.0.1:{self.port}"
    def stop(self): self.server.shutdown(); self.server.server_close()

def run_worker(url, workdir, max_jobs=1, timeout=15, env=None):
    e=os.environ.copy()
    e["NIFT_COORDINATOR_TOKEN"]="secret"
    if env: e.update(env)
    return subprocess.run([NIFT,"worker","--coordinator",url,"--workdir",str(workdir),
                           "--token-env","NIFT_COORDINATOR_TOKEN","--poll-ms","20",
                           "--id","w","--max-jobs",str(max_jobs)],env=e,text=True,
                          capture_output=True,timeout=timeout)

def test_worker_http_timeout_env_and_lease_loss():
    root=pathlib.Path(tempfile.mkdtemp(prefix="worker-adv-"))
    try:
        # Error HTTP responses on registration must fail, not be treated as success.
        for code in (401, 403, 404, 429, 500, 503):
            mock=MockCoordinator({("POST","/v1/workers/register"):(code,{"error":"boom"},None),
                                  ("POST","*"):(code,{"error":"boom"},None)})
            try:
                work=root/f"w1-{code}"; work.mkdir()
                t0=time.time(); proc=run_worker(mock.url,work,timeout=12)
                check(proc.returncode!=0 and time.time()-t0<10,
                      f"registration HTTP {code} was treated as success or hung: rc={proc.returncode} err={proc.stderr[:200]}")
            finally: mock.stop()
        # 409 on heartbeat must suppress completion/reporting and stop lease work.
        job={"id":"job-lease","project":"p","lease":"lease1","command":"sleep 0.5; mkdir -p out && echo done > out/result",
             "cwd":"","platform":"linux-x86_64","env":{},"envMode":"strict","timeoutSeconds":4,
             "outputs":["out/result"],"env":{}}
        calls=[]
        def artifact(raw):
            calls.append(raw); return 201,{"ok":True},None
        responses={
            ("POST","/v1/workers/register"):(200,{"worker":{"id":"w"}},None),
            ("POST","/v1/workers/w/poll"):(200,{"job":job,"leaseSeconds":0.3},None),
            ("POST","/v1/workers/w/heartbeat"):(409,{"error":"stale lease"},None),
            ("PUT","*"):artifact,
            ("POST","/v1/projects/p/jobs/job-lease/complete"):(200,{"ok":True},None),
        }
        mock=MockCoordinator(responses)
        try:
            work=root/"w2"; work.mkdir()
            proc=run_worker(mock.url,work,timeout=12)
            check(proc.returncode==0, f"worker failed after lease-loss test: {proc.stderr[:300]}")
            completes=[c for c in mock.calls if c[0]=="POST" and c[1].endswith("/complete")]
            check(not completes, f"worker reported completion after HTTP 409 lease loss: {completes}")
        finally: mock.stop()
        # Strict environment isolation and timeout enforcement in a leased job.
        def artifact_capture(store):
            def f(raw): store.append(raw); return 201,{"ok":True},None
            return f
        store=[]
        job_env={"id":"job-env","project":"p","lease":"lease2",
                 "command":"mkdir -p out && printf '%s:%s' \"$WANTED\" \"${LEAK-unset}\" > out/result",
                 "cwd":"","platform":"linux-x86_64","env":{"WANTED":"yes"},"envMode":"strict",
                 "timeoutSeconds":4,"outputs":["out/result"]}
        calls_env=[]
        responses={
            ("POST","/v1/workers/register"):(200,{"worker":{"id":"w"}},None),
            ("POST","/v1/workers/w/poll"):(200,{"job":job_env,"leaseSeconds":30},None),
            ("POST","/v1/workers/w/heartbeat"):(200,{"ok":True},None),
            ("PUT","*"):lambda raw:(calls_env.append(raw) or (201,{"ok":True},None)),
            ("POST","/v1/projects/p/jobs/job-env/complete"):lambda raw:(calls_env.append(raw) or (200,{"ok":True},None)),
        }
        mock=MockCoordinator(responses)
        try:
            work=root/"w3"; work.mkdir()
            proc=run_worker(mock.url,work,timeout=12,env={"LEAK":"worker-secret"})
            check(proc.returncode==0, f"env worker failed: {proc.stderr[:300]}")
            check(calls_env and calls_env[0]==b"yes:unset",
                  f"strict worker environment contract violated: {calls_env[:1]}")
            check(len(calls_env)>=2 and b'"exitCode":0' in calls_env[1].replace(b" ",b""),
                  f"env job completion wrong: {calls_env[1:2]}")
        finally: mock.stop()
        # Timeout must terminate a long-running worker command and report failure.
        job_timeout={"id":"job-to","project":"p","lease":"lease3","command":"sleep 10; mkdir -p out && echo done > out/result",
                     "cwd":"","platform":"linux-x86_64","env":{},"envMode":"strict",
                     "timeoutSeconds":1,"outputs":["out/result"]}
        comp=[]
        responses={
            ("POST","/v1/workers/register"):(200,{"worker":{"id":"w"}},None),
            ("POST","/v1/workers/w/poll"):(200,{"job":job_timeout,"leaseSeconds":30},None),
            ("POST","/v1/workers/w/heartbeat"):(200,{"ok":True},None),
            ("PUT","*"):(201,{"ok":True},None),
            ("POST","/v1/projects/p/jobs/job-to/complete"):lambda raw:(comp.append(raw) or (200,{"ok":True},None)),
        }
        mock=MockCoordinator(responses)
        try:
            work=root/"w4"; work.mkdir()
            t0=time.time(); proc=run_worker(mock.url,work,timeout=12)
            elapsed=time.time()-t0
            check(proc.returncode==0 and elapsed<5,
                  f"worker timeout did not terminate command promptly: rc={proc.returncode} elapsed={elapsed}")
            check(comp and json.loads(comp[0])["exitCode"]!=0,
                  f"timed-out job was not reported as failure: {comp[:1]}")
        finally: mock.stop()
    finally: shutil.rmtree(root,ignore_errors=True)


def test_coordinator_journal_restart_and_lease_fencing():
    root=pathlib.Path(tempfile.mkdtemp(prefix="coord-restart-"))
    c=CoordinatorProc(root); c.start()
    try:
        st,j=http_json(c.url+"/v1/projects/p/jobs","POST",{"key":"persist","task":"t","command":"true"},token="secret")
        check(st==201, f"submit failed {st}")
        st,_=http_json(c.url+"/v1/workers/register","POST",{"id":"w","platform":"linux-x86_64",
            "cpus":2,"memoryMb":1024,"named":{},"capabilities":[]},token="secret")
        check(st==200,"register failed")
        # Accepted job must survive abrupt coordinator termination.
        c.proc.kill(); c.proc.wait()
        c2=CoordinatorProc(root,c.port); c2.start()
        try:
            # Dedup survives restart.
            st,dup=http_json(c2.url+"/v1/projects/p/jobs","POST",{"key":"persist","task":"t","command":"true"},token="secret")
            check(st==200 and dup["id"]==j["id"], f"dedup lost after restart: {st} {dup}")
            st,resp=http_json(c2.url+"/v1/workers/w/poll","POST",{},token="secret")
            job=resp.get("job")
            check(st==200 and job and job["id"]==j["id"], f"accepted job lost across restart: {resp}")
            # Stale completion and expiry/retry:
            st,bad=http_json(c2.url+"/v1/projects/p/jobs/"+j["id"]+"/complete","POST",
                {"worker":"w","lease":"wrong","exitCode":0,"outputs":[]},token="secret")
            check(st==409, f"stale completion accepted: {st} {bad} {c2.url}")
        finally: c2.stop()
    finally:
        c.stop(); shutil.rmtree(root,ignore_errors=True)
    # Short lease expiry should reassign job and eventually fail after maxAttempts.
    root=pathlib.Path(tempfile.mkdtemp(prefix="coord-lease-"))
    c=CoordinatorProc(root); c.proc and None
    try:
        # Start a coordinator with short leases directly.
        port=free_port()
        script=ROOT/"tools"/"distributed_coordinator.py"
        proc=subprocess.Popen([PY,str(script),"--host","127.0.0.1","--port",str(port),
                               "--root",str(root),"--token","secret","--lease-seconds","0.2"],
                              stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
        deadline=time.time()+5
        while time.time()<deadline:
            try: socket.create_connection(("127.0.0.1",port),timeout=.2).close(); break
            except OSError: time.sleep(.05)
        base=f"http://127.0.0.1:{port}"
        try:
            http_json(base+"/v1/workers/register","POST",{"id":"w1","platform":"linux-x86_64",
                "cpus":2,"memoryMb":1024,"named":{},"capabilities":[]},token="secret")
            st,j=http_json(base+"/v1/projects/p/jobs","POST",{"key":"lease","task":"t","command":"true",
                "maxAttempts":2},token="secret")
            check(st==201,"lease submit failed")
            st,r1=http_json(base+"/v1/workers/w1/poll","POST",{},token="secret")
            check(r1.get("job") and r1["job"]["id"]==j["id"], f"first lease failed: {r1}")
            time.sleep(0.35)
            st,r2=http_json(base+"/v1/workers/w1/poll","POST",{},token="secret")
            check(r2.get("job") and r2["job"]["id"]==j["id"] and r2["job"].get("attempts",0)>=1,
                  f"expired lease was not reassigned: {r2}")
            time.sleep(0.35)
            st,r3=http_json(base+"/v1/workers/w1/poll","POST",{},token="secret")
            check(r3.get("job") is None, f"job survived maximum attempts: {r3}")
            st,job=http_json(base+"/v1/projects/p/jobs/"+j["id"],"GET",token="secret")
            check(job.get("status")=="failed", f"expired job not failed: {job}")
        finally:
            proc.terminate(); proc.wait(timeout=5)
    finally: shutil.rmtree(root,ignore_errors=True)


def test_coordinator_checkpoint_order_and_running_index():
    sys.path.insert(0, str(ROOT / "tools"))
    import distributed_coordinator as dc
    root=pathlib.Path(tempfile.mkdtemp(prefix="coord-checkpoint-"))
    try:
        tokens={"admin":[("rw",("*",))]}
        c=dc.Coordinator(root,tokens,lease_seconds=10,checkpoint_events=1)
        def rec(i):
            return {"id":i,"project":"p","key":i*64,"task":"t","command":"true","cwd":"",
                    "platform":"p","env":{},"envMode":"inherit","outputs":[],"minCpus":1,
                    "minMemoryMb":0.0,"namedResources":{},"capabilities":[],"priority":0,
                    "criticalPath":0,"maxAttempts":2,"sourceRevision":"","sourceArtifact":"",
                    "sourceSize":0,"timeoutSeconds":30,"status":"pending","worker":None,
                    "lease":None,"lease_expires":0,"attempts":0,"submitted":time.time(),
                    "finished":None,"exitCode":None,"stdout":"","stderr":"",
                    "resultOutputs":[],"error":""}
        c.commit_new_job("j1",rec("j1"))
        # checkpoint threshold 1 must include j1, not just its journal record.
        check((root/"coordinator-state.json").exists(), "checkpoint did not run")
        c.close()
        c2=dc.Coordinator(root,tokens,lease_seconds=10,checkpoint_events=1)
        check("j1" in c2.jobs and c2.jobs["j1"]["status"]=="pending",
              "checkpoint lost acknowledged job before in-memory application")
        worker={"id":"w","platform":"p","cpus":2,"memoryMb":512,"named":{},"capabilities":[],
                "heartbeat":time.time(),"token_hash":c2.token_hash("admin"),"namespaces":["*"]}
        c2.commit_worker("w",worker)
        leased=c2.lease_next(worker,"w","p","admin",time.time())
        check(leased and leased["id"]=="j1" and c2.running_jobs=={"j1"},
              "running index not updated on lease")
        updated=dict(leased); updated["lease_expires"]=time.time()+20
        c2.commit_jobs({"j1":updated})
        check(c2.running_jobs=={"j1"}, "heartbeat changed running index")
        updated=dict(updated); updated["status"]="done"; updated["exitCode"]=0
        c2.commit_jobs({"j1":updated})
        check(c2.running_jobs==set(), "completion did not clear running index")
        # Persistence failure during expiry must restore heap entries.
        c2.commit_new_job("j2",rec("j2"))
        leased=c2.lease_next(worker,"w","p","admin",time.time())
        check(leased and leased["id"]=="j2" and c2.running_jobs=={"j2"}, "second lease failed")
        original_append=c2._append_journal
        def fail(_): raise dc.CoordinatorPersistenceError("injected")
        c2._append_journal=fail
        try:
            try:
                c2.expire_leases(time.time()+30)
                check(False, "expiry persistence failure did not raise")
            except dc.CoordinatorPersistenceError:
                pass
            check(c2.jobs["j2"]["status"]=="running" and c2.running_jobs=={"j2"},
                  "failed expiry mutated authoritative state")
        finally:
            c2._append_journal=original_append
        c2.expire_leases(time.time()+30)
        check(c2.jobs["j2"]["status"]=="pending" and c2.running_jobs==set(),
              "expiry did not retry after persistence recovery")
    finally:
        shutil.rmtree(root,ignore_errors=True)


def test_coordinator_durability_fault_injection():
    sys.path.insert(0, str(ROOT / "tools"))
    import distributed_coordinator as dc
    root=pathlib.Path(tempfile.mkdtemp(prefix="coord-durability-"))
    try:
        tokens={"admin":[("rw",("*",))]}
        c=dc.Coordinator(root,tokens,lease_seconds=30,checkpoint_events=10000)
        def rec(i):
            return {"id":i,"project":"p","key":i*64,"task":"t","command":"true","cwd":"",
                    "platform":"p","env":{},"envMode":"inherit","outputs":[],"minCpus":1,
                    "minMemoryMb":0.0,"namedResources":{},"capabilities":[],"priority":0,
                    "criticalPath":0,"maxAttempts":2,"sourceRevision":"","sourceArtifact":"",
                    "sourceSize":0,"timeoutSeconds":30,"status":"pending","worker":None,
                    "lease":None,"lease_expires":0,"attempts":0,"submitted":time.time(),
                    "finished":None,"exitCode":None,"stdout":"","stderr":"",
                    "resultOutputs":[],"error":""}
        c.commit_new_job("ok1",rec("ok1"))
        seq_before=c._journal_seq
        # Partial journal write (larger than one write) followed by failure.
        orig_write=os.write; orig_sync=os.fdatasync if hasattr(os,"fdatasync") else os.fsync
        calls={"n":0}
        def flaky_write(fd,data):
            calls["n"]+=1
            if calls["n"]==1:
                take=min(17,len(data)); return orig_write(fd,bytes(data[:take]))
            raise OSError(28,"No space left on device")
        os.write=flaky_write
        try:
            try:
                c.commit_new_job("partial",rec("partial"))
                check(False,"partial write was acknowledged")
            except dc.CoordinatorPersistenceError:
                pass
        finally:
            os.write=orig_write
        check("partial" not in c.jobs and c._journal_seq==seq_before,
              "partial write mutated authoritative state or sequence")
        c.commit_new_job("ok2",rec("ok2"))
        # Rollback failure must engage explicit fail-safe state.
        calls={"n":0}
        def failing_write(fd,data):
            calls["n"]+=1
            if calls["n"]==1:
                take=min(9,len(data)); return orig_write(fd,bytes(data[:take]))
            raise OSError(28,"No space left on device")
        orig_trunc=os.ftruncate
        def failing_trunc(fd,size): raise OSError(5,"rollback denied")
        os.write=failing_write; os.ftruncate=failing_trunc
        try:
            try:
                c.commit_new_job("partial2",rec("partial2"))
                check(False,"rollback failure was acknowledged")
            except dc.CoordinatorPersistenceError:
                pass
            check(c._persistence_error is not None, "rollback failure did not engage fail-safe")
            seq_fail=c._journal_seq
            # Further mutations must be rejected without changing state.
            try:
                c.commit_new_job("blocked",rec("blocked"))
                check(False,"mutation accepted in fail-safe mode")
            except dc.CoordinatorPersistenceError:
                pass
            check("blocked" not in c.jobs and c._journal_seq==seq_fail,
                  "fail-safe mutation changed state")
        finally:
            os.write=orig_write; os.ftruncate=orig_trunc
        # Restart recovers previously acknowledged jobs despite torn tail.
        c.close()
        c2=dc.Coordinator(root,tokens,lease_seconds=30,checkpoint_events=10000)
        check("ok1" in c2.jobs and "ok2" in c2.jobs and "partial2" not in c2.jobs,
              f"durability recovery state wrong: {sorted(c2.jobs)}")
        # Directory fsync failure must fail closed and enter fail-safe.
        c2.close()
        c2._persistence_error=None
        c3=dc.Coordinator(root/"newdir",tokens,lease_seconds=30,checkpoint_events=10000)
        orig_fsync=os.fsync
        def failing_fsync(fd): raise OSError(5,"dir fsync denied")
        os.fsync=failing_fsync
        try:
            try:
                c3.commit_new_job("dirfail",rec("dirfail"))
                check(False,"directory fsync failure was ignored")
            except dc.CoordinatorPersistenceError:
                pass
            check(c3._persistence_error is not None, "directory fsync failure did not fail-safe")
        finally:
            os.fsync=orig_fsync
            c3.close()
        # Checkpoint followed by crash before journal compaction: snapshot seq
        # must prevent replayed older journal records from clobbering state.
        c4=dc.Coordinator(root/"ckpt",tokens,lease_seconds=30,checkpoint_events=10000)
        c4.commit_new_job("j1",rec("j1"))
        j1=c4.jobs["j1"]; done=dict(j1); done["status"]="done"; done["exitCode"]=0
        c4.commit_jobs({"j1":done})
        snap_seq=c4._journal_seq
        c4._write_snapshot()  # simulate crash after snapshot replace, before journal compaction
        c4.close()
        c5=dc.Coordinator(root/"ckpt",tokens,lease_seconds=30,checkpoint_events=10000)
        check(c5.jobs["j1"]["status"]=="done" and c5._journal_seq>=snap_seq,
              "checkpoint watermark did not supersede stale journal replay")
    finally:
        shutil.rmtree(root,ignore_errors=True)



def test_coordinator_sustained_heartbeat_monotonic_checkpoint_and_clock_jumps():
    import http.client
    sys.path.insert(0, str(ROOT / "tools"))
    import distributed_coordinator as dc
    root=pathlib.Path(tempfile.mkdtemp(prefix="coord-heartbeat-"))
    c=None; server=None
    try:
        tokens={"admin":[("rw",("*",))]}
        wall=[1000.0]; mono=[0.0]
        c=dc.Coordinator(root,tokens,lease_seconds=0.5,checkpoint_events=10000,
                         checkpoint_interval_seconds=0.05,
                         clock=lambda: wall[0], monotonic_clock=lambda: mono[0])
        checkpoints=[0]
        orig_checkpoint=c.checkpoint
        def counted_checkpoint():
            checkpoints[0]+=1
            orig_checkpoint()
        c.checkpoint=counted_checkpoint
        server=dc.LocalHTTPServer(("127.0.0.1",0),dc.make_handler(c))
        threading.Thread(target=server.serve_forever,daemon=True).start()
        conn=http.client.HTTPConnection("127.0.0.1",server.server_address[1],timeout=10)
        def call(method,path,body):
            raw=json.dumps(body).encode() if body is not None else None
            conn.request(method,path,raw,{"Content-Type":"application/json","Authorization":"Bearer admin"})
            r=conn.getresponse(); data=r.read()
            return r.status,json.loads(data.decode() or "{}")
        st,_=call("POST","/v1/workers/register",{"id":"w","platform":"linux-x86_64","cpus":2,"memoryMb":512,"named":{},"capabilities":[]})
        check(st==200,"heartbeat register failed")
        st,j=call("POST","/v1/projects/p/jobs",{"key":"hb","task":"t","command":"true","platform":"linux-x86_64"})
        check(st==201,"heartbeat submit failed")
        st,r=call("POST","/v1/workers/w/poll",{"platform":"linux-x86_64"})
        job=r.get("job"); check(st==200 and job,"heartbeat lease failed")
        lease=job["lease"]; job_id=job["id"]
        # Sustained heartbeat-only traffic with wall-clock jumps; checkpoints are
        # driven by monotonic time and journal stays bounded.
        for i in range(60):
            if i==15: wall[0]-=1000.0  # backwards wall adjustment
            if i==25: wall[0]+=0.05    # forward adjustment within renewed lease
            wall[0]+=0.02; mono[0]+=0.02
            st,hb=call("POST","/v1/workers/w/heartbeat",
                       {"project":"p","job":job_id,"lease":lease})
            check(st==200 and hb.get("leaseExpires",0) > wall[0],
                  f"heartbeat failed under clock/checkpoint load at {i}: {st} {hb}")
        check(checkpoints[0]>=5, f"monotonic checkpoint was not triggered by heartbeats: {checkpoints}")
        check((root/"coordinator-state.json").exists(), "heartbeat checkpoints wrote no state")
        journal_lines=len([l for l in (root/"coordinator-journal.jsonl").read_text().splitlines() if l.strip()]) if (root/"coordinator-journal.jsonl").exists() else 0
        check(journal_lines < 20, f"journal grew unbounded during sustained heartbeats: {journal_lines}")
        # Forward wall jump past lease expiry must be rejected (lease lost), not
        # silently acknowledged. Stop renewing first, then jump.
        wall[0]+=10.0; mono[0]+=0.20
        st,resp=call("POST","/v1/workers/w/heartbeat",
                     {"project":"p","job":job_id,"lease":lease})
        check(st in (404,409), f"expired lease heartbeat was acknowledged: {st} {resp}")
        # Checkpoint failure backoff avoids repeated checkpoint retries on every
        # heartbeat while still retrying after backoff elapses.
        def checkpoint_fail(): raise dc.CoordinatorPersistenceError("injected checkpoint failure")
        c.checkpoint=checkpoint_fail
        # New job/lease cycle for successful heartbeats.
        st,j2=call("POST","/v1/projects/p/jobs",{"key":"hb2","task":"t","command":"true","platform":"linux-x86_64"})
        st,r2=call("POST","/v1/workers/w/poll",{"platform":"linux-x86_64"})
        job2=r2.get("job")
        check(job2 is not None, f"no job available for checkpoint failure verification: {r2}")
        if job2:
            lease2=job2["lease"]; id2=job2["id"]
            c.checkpoint=checkpoint_fail
            mono[0]+=0.20; wall[0]+=0.02
            # heartbeat will attempt checkpoint? checkpoint_fail only when threshold due;
            # force due by advancing monotonic beyond next checkpoint but before failure backoff.
            failures_before=c._checkpoint_failures
            st,hb=call("POST","/v1/workers/w/heartbeat",{"project":"p","job":id2,"lease":lease2})
            check(st==200, f"heartbeat failed during injected checkpoint failure: {st} {hb}")
            check(c._checkpoint_failures==failures_before+1, "failed checkpoint did not set backoff state")
            # immediate next heartbeat should be served without retrying checkpoint
            mono[0]+=0.01; wall[0]+=0.01
            st,hb=call("POST","/v1/workers/w/heartbeat",{"project":"p","job":id2,"lease":lease2})
            check(st==200 and c._checkpoint_failures==failures_before+1,
                  "checkpoint failure retried without backoff")
            c.checkpoint=counted_checkpoint
            mono[0]+=10.0; wall[0]+=0.01
            st,hb=call("POST","/v1/workers/w/heartbeat",{"project":"p","job":id2,"lease":lease2})
            check(st==200 and c._checkpoint_failures==0,
                  "checkpoint did not recover after backoff")
        conn.close()
    finally:
        if server: server.shutdown(); server.server_close()
        if c: c.close()
        shutil.rmtree(root,ignore_errors=True)

def test_coordinator_torn_tail_recovery_and_worker_unsafe_cwd():
    sys.path.insert(0, str(ROOT / "tools"))
    import distributed_coordinator as dc
    root=pathlib.Path(tempfile.mkdtemp(prefix="coord-torn-"))
    try:
        tokens={"admin":[("rw",("*",))]}
        c=dc.Coordinator(root,tokens,lease_seconds=30,checkpoint_events=10000)
        def rec(i):
            return {"id":i,"project":"p","key":i*64,"task":"t","command":"true","cwd":"",
                    "platform":"p","env":{},"envMode":"inherit","outputs":[],"minCpus":1,
                    "minMemoryMb":0.0,"namedResources":{},"capabilities":[],"priority":0,
                    "criticalPath":0,"maxAttempts":2,"sourceRevision":"","sourceArtifact":"",
                    "sourceSize":0,"timeoutSeconds":30,"status":"pending","worker":None,
                    "lease":None,"lease_expires":0,"attempts":0,"submitted":time.time(),
                    "finished":None,"exitCode":None,"stdout":"","stderr":"",
                    "resultOutputs":[],"error":""}
        c.commit_new_job("j1",rec("j1"))
        with open(root/"coordinator-journal.jsonl","ab") as f:
            f.write(b'{"seq":999,"events":[{"t":"job"')  # torn unterminated tail
        c.close()
        c2=dc.Coordinator(root,tokens,lease_seconds=30,checkpoint_events=10000)
        check("j1" in c2.jobs, "torn-tail recovery lost acknowledged job")
        c2.commit_new_job("j2",rec("j2"))
        c2.close()
        c3=dc.Coordinator(root,tokens,lease_seconds=30,checkpoint_events=10000)
        check("j1" in c3.jobs and "j2" in c3.jobs,
              "append after torn tail corrupted journal")
    finally: shutil.rmtree(root,ignore_errors=True)
    # Worker unsafe cwd must reject the job without aborting/terminating.
    root=pathlib.Path(tempfile.mkdtemp(prefix="worker-cwd-"))
    try:
        job={"id":"bad-cwd","project":"p","lease":"lease-cwd",
             "command":"mkdir -p out && echo bad > out/result","cwd":"../escape",
             "platform":"linux-x86_64","env":{},"envMode":"strict","timeoutSeconds":4,
             "outputs":["out/result"]}
        mock=MockCoordinator({
            ("POST","/v1/workers/register"):(200,{"worker":{"id":"w"}},None),
            ("POST","/v1/workers/w/poll"):(200,{"job":job,"leaseSeconds":30},None),
            ("POST","/v1/workers/w/heartbeat"):(200,{"ok":True},None),
            ("POST","/v1/projects/p/jobs/bad-cwd/complete"):(200,{"ok":True},None),
        })
        try:
            work=root/"w"; work.mkdir()
            proc=run_worker(mock.url,work,timeout=12)
            check(proc.returncode>=0 and "unsafe job cwd" in proc.stderr and
                  "terminate called" not in proc.stderr,
                  f"unsafe cwd crashed worker: rc={proc.returncode} err={proc.stderr[:300]}")
        finally: mock.stop()
    finally: shutil.rmtree(root,ignore_errors=True)


def test_coordinator_exclusive_ownership_and_fresh_lease_timestamp():
    sys.path.insert(0, str(ROOT / "tools"))
    import distributed_coordinator as dc
    root=pathlib.Path(tempfile.mkdtemp(prefix="coord-owner-"))
    try:
        tokens={"admin":[("rw",("*",))]}
        c=dc.Coordinator(root,tokens,lease_seconds=0.2,checkpoint_events=10000)
        try:
            try:
                dc.Coordinator(root,tokens,lease_seconds=0.2,checkpoint_events=10000)
                check(False,"second coordinator acquired the same storage root")
            except dc.CoordinatorPersistenceError:
                pass
            def rec(i):
                return {"id":i,"project":"p","key":i*64,"task":"t","command":"true","cwd":"",
                        "platform":"p","env":{},"envMode":"inherit","outputs":[],"minCpus":1,
                        "minMemoryMb":0.0,"namedResources":{},"capabilities":[],"priority":0,
                        "criticalPath":0,"maxAttempts":2,"sourceRevision":"","sourceArtifact":"",
                        "sourceSize":0,"timeoutSeconds":30,"status":"pending","worker":None,
                        "lease":None,"lease_expires":0,"attempts":0,"submitted":time.time(),
                        "finished":None,"exitCode":None,"stdout":"","stderr":"",
                        "resultOutputs":[],"error":""}
            c.commit_new_job("j1",rec("j1"))
            worker={"id":"w","platform":"p","cpus":2,"memoryMb":512,"named":{},"capabilities":[],
                    "heartbeat":time.time(),"token_hash":c.token_hash("admin"),"namespaces":["*"]}
            c.commit_worker("w",worker)
            # Stale timestamp passed to lease_next must not produce an expired
            # lease; authoritative expiry is computed inside the operation.
            leased=c.lease_next(worker,"w","p","admin",time.time()-10.0)
            check(leased and leased["lease_expires"] > time.time() + 0.1,
                  f"issued already-expired lease: {leased}")
        finally:
            c.close()
        # Ownership is released after close and state is recoverable.
        c2=dc.Coordinator(root,tokens,lease_seconds=0.2,checkpoint_events=10000)
        try:
            check("j1" in c2.jobs, "ownership recovery lost job")
        finally:
            c2.close()
    finally:
        shutil.rmtree(root,ignore_errors=True)


def test_coordinator_slow_persistence_and_deferred_checkpoint():
    sys.path.insert(0, str(ROOT / "tools"))
    import distributed_coordinator as dc
    root=pathlib.Path(tempfile.mkdtemp(prefix="coord-slow-"))
    try:
        tokens={"admin":[("rw",("*",))]}
        clock_state={"now":1000.0}
        def clock(): return clock_state["now"]
        c=dc.Coordinator(root,tokens,lease_seconds=0.05,max_artifact_bytes=256*1024*1024,
                         checkpoint_events=10000,checkpoint_interval_seconds=0.1,clock=clock)
        try:
            def rec(i):
                return {"id":i,"project":"p","key":i*64,"task":"t","command":"true","cwd":"",
                        "platform":"p","env":{},"envMode":"inherit","outputs":[],"minCpus":1,
                        "minMemoryMb":0.0,"namedResources":{},"capabilities":[],"priority":0,
                        "criticalPath":0,"maxAttempts":3,"sourceRevision":"","sourceArtifact":"",
                        "sourceSize":0,"timeoutSeconds":30,"status":"pending","worker":None,
                        "lease":None,"lease_expires":0,"attempts":0,"submitted":clock(),
                        "finished":None,"exitCode":None,"stdout":"","stderr":"",
                        "resultOutputs":[],"error":""}
            c.commit_new_job("j1",rec("j1"))
            worker={"id":"w","platform":"p","cpus":2,"memoryMb":512,"named":{},"capabilities":[],
                    "heartbeat":clock(),"token_hash":c.token_hash("admin"),"namespaces":["*"]}
            c.commit_worker("w",worker)
            orig_append=c._append_journal
            def slow_append(events):
                time.sleep(0.08)
                clock_state["now"]+=0.08
                orig_append(events)
            c._append_journal=slow_append
            leased=c.lease_next(worker,"w","p","admin",clock())
            check(leased is None, f"slow persistence issued an expired lease: {leased}")
            check(c.jobs["j1"]["status"]=="pending", "slow lease assignment was not safely requeued")
            c._append_journal=orig_append
            # Deferred checkpoints must still happen on elapsed-time barrier even
            # for heartbeat/lease frequency commits.
            c.commit_new_job("j2",rec("j2"))
            clock_state["now"]+=0.2
            c.commit_new_job("j3",rec("j3"))
            check((root/"coordinator-state.json").exists(),
                  "time-based checkpoint did not bound journal growth")
        finally:
            c.close()
    finally:
        shutil.rmtree(root,ignore_errors=True)

def test_watch_change_during_execution():
    root=pathlib.Path(tempfile.mkdtemp(prefix="watch-change-"))
    try:
        (root/".nift").mkdir(); (root/"src").mkdir()
        (root/"src/in.txt").write_text("v1")
        started=root/"started.flag"
        cmd=("sh -c 'cp src/in.txt out.txt; echo run >> runs.log; touch started.flag; "
             "sleep 0.8; echo done >> runs.log'")
        (root/".nift/config.json").write_text(json.dumps({"config":{"tasks":{"build":{
            "command":cmd,"inputs":["src/**"],"outputs":["out.txt"],"cache":False}}}}))
        e=os.environ.copy(); e["NIFT_BIN"]=NIFT
        proc=subprocess.Popen([NIFT,"watch","--roots","build","--watch-interval-ms","50",
                               "--watch-debounce-ms","10"],cwd=root,env=e,
                              stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL,
                              start_new_session=True)
        try:
            deadline=time.time()+8
            while time.time()<deadline and not started.exists(): time.sleep(.02)
            check(started.exists(), "watch initial execution did not start")
            # Change input after task copied v1 but before it completes.
            time.sleep(.15); (root/"src/in.txt").write_text("v2")
            deadline=time.time()+8
            while time.time()<deadline:
                if (root/"out.txt").exists() and (root/"out.txt").read_text()=="v2": break
                time.sleep(.05)
            check((root/"out.txt").read_text()=="v2",
                  "change arriving during execution was lost: out="+(root/"out.txt").read_text())
            deadline=time.time()+5
            while time.time()<deadline:
                lines=(root/"runs.log").read_text().splitlines()
                if len(lines)>=4: break
                time.sleep(.05)
            check(len(lines)>=4, f"watch did not complete a second cycle: {lines}")
        finally:
            os.killpg(proc.pid, signal.SIGINT)
            try: proc.wait(timeout=5)
            except subprocess.TimeoutExpired: proc.kill(); proc.wait()
    finally: shutil.rmtree(root,ignore_errors=True)


def test_watch_polling_fallback_and_new_directory_during_run():
    # Polling fallback must sleep at the configured interval rather than
    # busy-spinning whole-tree snapshots.
    root=pathlib.Path(tempfile.mkdtemp(prefix="watch-poll-"))
    try:
        (root/".nift").mkdir(); (root/"src").mkdir()
        for i in range(500):
            d=root/"src"/f"d{i%20}"; d.mkdir(parents=True,exist_ok=True); (d/f"f{i}.txt").write_text("x")
        (root/".nift/config.json").write_text(json.dumps({"config":{"tasks":{"build":{
            "command":"true","inputs":["src/**"],"cache":False}}}}))
        e=os.environ.copy(); e["NIFT_BIN"]=NIFT; e["NIFT_WATCH_POLL"]="1"
        proc=subprocess.Popen([NIFT,"watch","--roots","build","--watch-interval-ms","500",
                               "--watch-debounce-ms","20"],cwd=root,env=e,
                              stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL,
                              start_new_session=True)
        try:
            time.sleep(1.2)
            stat=pathlib.Path(f"/proc/{proc.pid}/stat").read_text().split()
            ticks=int(stat[13])+int(stat[14]); hz=os.sysconf("SC_CLK_TCK")
            cpu_s=ticks/hz
            check(cpu_s<0.6, f"polling fallback busy-spun at {cpu_s:.2f}s CPU in 1.2s")
        finally:
            os.killpg(proc.pid, signal.SIGINT)
            try: proc.wait(timeout=5)
            except subprocess.TimeoutExpired: proc.kill(); proc.wait()
    finally: shutil.rmtree(root,ignore_errors=True)
    # New directory created/changed during execution must not lose the event.
    root=pathlib.Path(tempfile.mkdtemp(prefix="watch-newdir-"))
    try:
        (root/".nift").mkdir(); (root/"src").mkdir()
        (root/"src/in.txt").write_text("v1")
        cmd="sh -c 'echo run >> runs.log; cp src/in.txt out.txt; touch started.flag; sleep 0.8'"
        (root/".nift/config.json").write_text(json.dumps({"config":{"tasks":{"build":{
            "command":cmd,"inputs":["src/**"],"outputs":["out.txt"],"cache":False}}}}))
        e=os.environ.copy(); e["NIFT_BIN"]=NIFT
        proc=subprocess.Popen([NIFT,"watch","--roots","build","--watch-interval-ms","50",
                               "--watch-debounce-ms","10"],cwd=root,env=e,
                              stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL,
                              start_new_session=True)
        try:
            deadline=time.time()+8
            while time.time()<deadline and not (root/"started.flag").exists(): time.sleep(.02)
            (root/"src/newdir").mkdir(); (root/"src/newdir/new.txt").write_text("new")
            deadline=time.time()+8
            while time.time()<deadline:
                if len((root/"runs.log").read_text().splitlines())>=2: break
                time.sleep(.05)
            check(len((root/"runs.log").read_text().splitlines())>=2,
                  "new directory event during execution was lost")
        finally:
            os.killpg(proc.pid, signal.SIGINT)
            try: proc.wait(timeout=5)
            except subprocess.TimeoutExpired: proc.kill(); proc.wait()
    finally: shutil.rmtree(root,ignore_errors=True)


def test_watch_external_and_root_level_paths():
    root=pathlib.Path(tempfile.mkdtemp(prefix="watch-ext-"))
    try:
        ext=pathlib.Path(tempfile.mkdtemp(prefix="watch-ext-target-"))
        try:
            (ext/"sub").mkdir(); (ext/"sub"/"f.txt").write_text("e1")
            (root/".nift").mkdir(); (root/"src").mkdir()
            (root/"src/in.txt").write_text("i1"); (root/"root.txt").write_text("r1")
            cmd=("sh -c 'echo run >> runs.log; cat src/in.txt root.txt "
                 + str(ext/"sub"/"f.txt") + " > out.txt'")
            (root/".nift/config.json").write_text(json.dumps({"config":{
                "externalInputs":{"external":{"path":str(ext)}},
                "tasks":{"build":{"command":cmd,"inputs":["src/**","root.txt"],
                                  "externalInputs":["external"],"outputs":["out.txt"],"cache":False}}}}))
            e=os.environ.copy(); e["NIFT_BIN"]=NIFT
            proc=subprocess.Popen([NIFT,"watch","--roots","build","--watch-interval-ms","50",
                                   "--watch-debounce-ms","10"],cwd=root,env=e,
                                  stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL,
                                  start_new_session=True)
            try:
                def wait_runs(n, timeout=8):
                    deadline=time.time()+timeout
                    while time.time()<deadline:
                        if (root/"runs.log").exists() and len((root/"runs.log").read_text().splitlines())>=n:
                            return True
                        time.sleep(.05)
                    return False
                check(wait_runs(1), "initial external watch run did not complete")
                (ext/"sub"/"f.txt").write_text("e2")
                check(wait_runs(2), "external input change was not observed")
                deadline=time.time()+5
                while time.time()<deadline and (root/"out.txt").read_text()!="i1r1e2": time.sleep(.05)
                check((root/"out.txt").read_text()=="i1r1e2", "external change not rebuilt")
                (root/"root.txt").write_text("r2")
                check(wait_runs(3), "root-level input change was not observed")
                deadline=time.time()+5
                while time.time()<deadline and (root/"out.txt").read_text()!="i1r2e2": time.sleep(.05)
                check((root/"out.txt").read_text()=="i1r2e2", "root-level change not rebuilt")
            finally:
                os.killpg(proc.pid, signal.SIGINT)
                try: proc.wait(timeout=5)
                except subprocess.TimeoutExpired: proc.kill(); proc.wait()
        finally: shutil.rmtree(ext,ignore_errors=True)
    finally: shutil.rmtree(root,ignore_errors=True)

def test_watch_internal_state_writes_do_not_trigger_rebuild():
    root=pathlib.Path(tempfile.mkdtemp(prefix="watch-internal-state-"))
    try:
        (root/"src").mkdir(); (root/"src/in.txt").write_text("v1")
        (root/".nift").mkdir()
        cmd=("sh -c 'echo run >> runs.log; cp src/in.txt out.txt'")
        (root/".nift/config.json").write_text(json.dumps({"config":{
            "tasks":{"build":{"command":cmd,"inputs":["src/**"],"outputs":["out.txt"],
                              "cache":False}}}}))
        e=os.environ.copy(); e["NIFT_BIN"]=NIFT
        proc=subprocess.Popen([NIFT,"watch","--roots","build","--watch-interval-ms","50",
                               "--watch-debounce-ms","10"],cwd=root,env=e,
                              stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL,
                              start_new_session=True)
        try:
            def wait_runs(n, timeout=10):
                deadline=time.time()+timeout
                while time.time()<deadline:
                    p=root/"runs.log"
                    if p.exists() and len(p.read_text().splitlines())>=n:
                        return True
                    time.sleep(0.03)
                return False
            check(wait_runs(1), "initial watch-internal-state run did not complete")
            deadline=time.time()+5
            while time.time()<deadline and (root/"out.txt").read_text()!="v1": time.sleep(0.03)
            check((root/"out.txt").read_text()=="v1", "initial watch output wrong")
            # Internal task state/cache churn must not count as an input change.
            (root/".nift/tasks").mkdir(parents=True, exist_ok=True)
            (root/".nift/tasks/probe.tmp").write_text("internal")
            time.sleep(0.4)
            check(len((root/"runs.log").read_text().splitlines())==1,
                  "internal .nift task state write triggered a watch rebuild")
            (root/"src/in.txt").write_text("v2")
            check(wait_runs(2), "watch did not rebuild on real input invalidation")
            deadline=time.time()+5
            while time.time()<deadline and (root/"out.txt").read_text()!="v2": time.sleep(0.03)
            check((root/"out.txt").read_text()=="v2", "watch rebuild output stale")
        finally:
            os.killpg(proc.pid, signal.SIGINT)
            try: proc.wait(timeout=5)
            except subprocess.TimeoutExpired: proc.kill(); proc.wait()
    finally:
        shutil.rmtree(root,ignore_errors=True)

def test_watch_nested_workspace_project_metadata_change():
    root=pathlib.Path(tempfile.mkdtemp(prefix="watch-workspace-meta-"))
    try:
        (root/"apps/a/src").mkdir(parents=True)
        (root/"apps/a/src/in.txt").write_text("v1")
        (root/"apps/a/.nift").mkdir()
        project_meta=root/"apps/a/.nift/project.json"
        project_meta.write_text(json.dumps({"id":"a"}))
        (root/".nift").mkdir()
        cmd="sh -c 'cd apps/a 2>/dev/null || true; echo run >> runs.log'"
        # Workspace task commands run in the project directory; use a simple
        # marker written there so nested metadata changes are observable.
        (root/".nift/config.json").write_text(json.dumps({
            "tasks": {},
            "workspace": {
                "projects": ["apps/*"],
                "tasks": {"build": {"command": "sh -c 'echo run >> runs.log'",
                                     "inputs": ["src/**"], "cache": False}}
            }
        }))
        e=os.environ.copy(); e["NIFT_BIN"]=NIFT
        proc=subprocess.Popen([NIFT,"watch","--roots","build","--watch-interval-ms","50",
                               "--watch-debounce-ms","10"],cwd=root,env=e,
                              stdout=subprocess.DEVNULL,stderr=subprocess.PIPE,
                              start_new_session=True,text=True)
        try:
            runs_log=root/"apps/a/runs.log"
            def wait_runs(n, timeout=10):
                deadline=time.time()+timeout
                while time.time()<deadline:
                    if runs_log.exists() and len(runs_log.read_text().splitlines())>=n:
                        return True
                    time.sleep(0.03)
                return False
            check(wait_runs(1), "initial workspace watch run did not complete")
            time.sleep(0.3)
            project_meta.write_text(json.dumps({
                "id":"a",
                "tasks":{"build":{"command":"sh -c 'echo changed >> runs.log'",
                                   "inputs":["src/**"],"cache":False}}}))
            check(wait_runs(2), "nested workspace .nift/project.json change was not observed")
            deadline=time.time()+5
            while time.time()<deadline and "changed" not in runs_log.read_text(): time.sleep(0.03)
            check("changed" in runs_log.read_text(),
                  "nested workspace metadata change did not update task execution")
        finally:
            os.killpg(proc.pid, signal.SIGINT)
            try: proc.wait(timeout=5)
            except subprocess.TimeoutExpired: proc.kill(); proc.wait()
    finally:
        shutil.rmtree(root,ignore_errors=True)

def main():
    tests=[("coordinator persistence and corruption",test_coordinator_persistence_and_corruption),
           ("coordinator platform and capacity",test_coordinator_platform_and_capacity_matching),
           ("worker HTTP timeout env lease",test_worker_http_timeout_env_and_lease_loss),
           ("coordinator journal restart lease fencing",test_coordinator_journal_restart_and_lease_fencing),
           ("coordinator checkpoint order and running index",test_coordinator_checkpoint_order_and_running_index),
           ("coordinator durability fault injection",test_coordinator_durability_fault_injection),
           ("watch change during execution",test_watch_change_during_execution),
           ("coordinator torn tail and worker unsafe cwd",test_coordinator_torn_tail_recovery_and_worker_unsafe_cwd),
           ("coordinator ownership and stale lease",test_coordinator_exclusive_ownership_and_fresh_lease_timestamp),
           ("coordinator sustained heartbeat and clocks",test_coordinator_sustained_heartbeat_monotonic_checkpoint_and_clock_jumps),
           ("coordinator slow persistence and deferred checkpoint",test_coordinator_slow_persistence_and_deferred_checkpoint),
           ("watch polling fallback and new directory",test_watch_polling_fallback_and_new_directory_during_run),
           ("watch external and root-level paths",test_watch_external_and_root_level_paths),
           ("watch internal state writes ignored",test_watch_internal_state_writes_do_not_trigger_rebuild),
           ("watch nested workspace metadata change",test_watch_nested_workspace_project_metadata_change)]
    failures=[]
    for name,fn in tests:
        print("===",name,flush=True)
        try: fn()
        except Exception as exc: failures.append(f"{name}: {exc}"); print("FAIL",name,exc,flush=True)
    print(f"\nv426 adversarial guards: {len(tests)-len(failures)} passed, {len(failures)} failed")
    return 1 if failures else 0
if __name__=="__main__": raise SystemExit(main())
