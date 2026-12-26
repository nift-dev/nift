#!/usr/bin/env python3
import json, os, pathlib, shutil, statistics, subprocess, sys, time
BASE=pathlib.Path('/home/nick/Repositories/nift/v422-work/tmp/targeted-compare')
BINS=[('v4.20','/home/nick/Repositories/nift/nhm-work/nift-v4.20.0'),('v4.21','/home/nick/Repositories/nift/v421-work/nift-v4.21.0-release'),('v4.22','/home/nick/Repositories/nift/v422-work/nift/nift')]
def generate(root,n=1000):
    if root.exists(): shutil.rmtree(root)
    for d in ('.nift/public','templates','content/p','public'): (root/d).mkdir(parents=True,exist_ok=True)
    (root/'.nift/config.json').write_text(json.dumps({'config':{'content-dir':'content/','content-ext':'.html','output-dir':'public/','output-ext':'.html','default-template':'templates/template.html','build-threads':4,'incremental-mode':'modified'}}))
    (root/'templates/template.html').write_text('T:$[title]|$[name]|@content\n')
    tr=[]
    for i in range(n):
        tr.append({'name':f'p/{i}','title':f'T{i}','template':'templates/template.html'})
        (root/f'content/p/{i}.html').write_text(f'body{i}\n')
    (root/'.nift/tracked.json').write_text(json.dumps({'tracked':tr},separators=(',',':')))
def timed(args,cwd):
    t=time.perf_counter(); p=subprocess.run(args,cwd=cwd,capture_output=True,text=True)
    ms=(time.perf_counter()-t)*1000
    if p.returncode: raise RuntimeError((args,p.returncode,p.stdout[-500:],p.stderr[-1000:]))
    return ms,p
def main():
    n=int(sys.argv[1]) if len(sys.argv)>1 else 1000
    out={}
    for label,b in BINS:
        root=BASE/f'{n}-{label}'; generate(root,n)
        full,_=timed([b,'build','--all'],root)
        vals=[]; statuses=[]
        for i in range(7):
            ms,_=timed([b,'build',f'p/{i}'],root); vals.append(ms)
        for i in range(3):
            ms,p=timed([b,'status'],root); statuses.append(ms)
        out[label]={'full_ms':round(full,1),'targeted_ms':vals,'targeted_median_ms':round(statistics.median(vals),2),'targeted_min_ms':round(min(vals),2),'status_ms':statuses,'status_median_ms':round(statistics.median(statuses),2)}
        print(label,out[label],flush=True)
        shutil.rmtree(root)
    (BASE/f'targeted_compare_{n}.json').write_text(json.dumps(out,indent=2)+'\n')
if __name__=='__main__': main()
