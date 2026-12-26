#!/usr/bin/env python3
import json, os, pathlib, shutil, statistics, subprocess, sys, time
BASE=pathlib.Path('/home/nick/Repositories/nift/v422-work/tmp/targeted-100k')
SRC=pathlib.Path('/home/nick/Repositories/nift/v422-work/tmp/nhm100k')
BINS=[('v4.20','/home/nick/Repositories/nift/nhm-work/nift-v4.20.0'),('v4.21','/home/nick/Repositories/nift/v421-work/nift-v4.21.0-release'),('v4.22','/home/nick/Repositories/nift/v422-work/nift/nift')]
NAME='dataset/collection-specimens/resource/05ff2255-c38a-40c9-b657-4ccb55ab2feb/record/'
def timed(args,cwd):
    t=time.perf_counter(); p=subprocess.run(args,cwd=cwd,capture_output=True,text=True)
    ms=(time.perf_counter()-t)*1000
    if p.returncode: raise RuntimeError((args,p.returncode,p.stdout[-500:],p.stderr[-1000:]))
    return ms,p
def main():
    BASE.mkdir(parents=True,exist_ok=True); out={}
    for label,b in BINS:
        root=BASE/label
        if root.exists(): shutil.rmtree(root)
        subprocess.run(['cp','-a','--reflink=auto',str(SRC),str(root)],check=True)
        shutil.rmtree(root/'.nift/public',ignore_errors=True); (root/'.nift/public').mkdir()
        for p in (root/'public').iterdir():
            if p.name!='assets':
                if p.is_dir(): shutil.rmtree(p)
                else: p.unlink()
        env=dict(os.environ,NIFT_INFO_PACK_THRESHOLD='20000')
        t=time.perf_counter(); p=subprocess.run([b,'build','--all'],cwd=root,env=env,capture_output=True,text=True); full=(time.perf_counter()-t)*1000
        if p.returncode: print(label,'FULL FAIL',p.stderr[-1000:]); continue
        vals=[]
        for i in range(5):
            ms,p=timed([b,'build',NAME+str(i)],root); vals.append(round(ms,2))
        st=[]; 
        for i in range(2):
            ms,p=timed([b,'status'],root); st.append(round(ms,2))
        out[label]={'full_ms':round(full,1),'targeted_ms':vals,'targeted_median_ms':round(statistics.median(vals),2),'targeted_min_ms':min(vals),'status_ms':st,'status_median_ms':round(statistics.median(st),2)}
        print(label,out[label],flush=True)
        shutil.rmtree(root)
    (BASE/'targeted_compare_100k.json').write_text(json.dumps(out,indent=2)+'\n')
if __name__=='__main__': main()
