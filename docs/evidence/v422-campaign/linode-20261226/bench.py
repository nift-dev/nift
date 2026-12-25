import os, pathlib, random, resource, subprocess, sys, time, statistics
NIFT=sys.argv[1]; ROOT=sys.argv[2]
ENV=dict(os.environ, NIFT_TRACKED_STATS="1")
def run(args, env=None):
    e=dict(ENV); e.update(env or {})
    before=resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss
    t0=time.perf_counter()
    p=subprocess.run([NIFT]+args,cwd=ROOT,env=e,capture_output=True,text=True)
    dt=time.perf_counter()-t0
    after=resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss
    return dt, p.returncode, p.stdout, p.stderr, after
def med(fn,runs=5):
    ts=[]; rss=0; last=None
    for _ in range(runs):
        dt,rc,out,err,m=fn(); ts.append(dt); last=(rc,out,err)
    return statistics.median(ts), last
# warm single
run(["build","p/1"])
for label,args in [
    ("single",["build","p/1"]),
    ("single10",["build"]+[f"p/{i}" for i in range(10)]),
    ("single100",["build"]+[f"p/{i}" for i in range(100)]),
]:
    t,last=med(lambda: run(args),3)
    print(f"{label}: median {t*1000:.1f} ms rc={last[0]} stats={last[2].count('NIFT_TRACKED_STATS')} {last[2].strip().splitlines()[-1] if last[2].strip() else ''}")
rng=random.Random(42); names=rng.sample(range(200000),1000)
for label,k in [("rand100",100),("rand1000",1000)]:
    chosen=[f"p/{names[i]}" for i in range(k)]
    dt,rc,out,err,m=run(["build"]+chosen)
    print(f"{label}: {dt*1000:.1f} ms rc={rc} maxrss_cum={m} kB")
# global noop & status
for label,args in [("status",["status"]),("noop",["build"]),("noop_all",["build","--all"] if False else ["build"])]:
    t,last=med(lambda: run(args),3)
    print(f"{label}: median {t*1000:.1f} ms rc={last[0]}")
dt,rc,out,err,m=run(["build","--all"])
print(f"full-rebuild: {dt*1000:.1f} ms rc={rc}")
