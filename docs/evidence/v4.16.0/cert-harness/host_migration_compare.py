#!/usr/bin/env python3
import hashlib, json, os, pathlib, re, shutil, statistics, subprocess, sys, time
CERT = pathlib.Path('/root/cert'); OUT = CERT/'results'/'migration-compare.json'
BIN_CAND = '/root/cert/bin/nift-v4.16.0'; BIN_415 = '/root/cert/bin/nift-v4.15.0'
REPOS = ['artic','artic-agent']; WORK = pathlib.Path('/root/work/migrations')

def timed(cmd, cwd, timeout=600):
    tf='/tmp/cmp-time.txt'
    if os.path.exists(tf): os.unlink(tf)
    t0=time.perf_counter(); p=subprocess.run(['/usr/bin/time','-v','-o',tf,*cmd],cwd=cwd,capture_output=True,text=True,timeout=timeout)
    wall=round(time.perf_counter()-t0,6); text=open(tf,errors='replace').read() if os.path.exists(tf) else ''
    def f(pat,cast=float):
        m=re.search(pat,text); return cast(m.group(1)) if m else None
    return {'seconds':wall,'exit_code':p.returncode,'user_seconds':f(r'User time \(seconds\):\s*([\d.]+)'),
            'system_seconds':f(r'System time \(seconds\):\s*([\d.]+)'),'peak_rss_kib':f(r'Maximum resident set size \(kbytes\):\s*(\d+)',int),
            'stderr_tail':p.stderr[-500:]}

def clean_nift(d):
    for rel in ['.nift/public','.nift/identity-stage1']:
        p=d/rel
        if p.exists(): shutil.rmtree(p,ignore_errors=True)
    for p in (d/'.nift').glob('*.json'):
        if p.name not in ('config.json','tracked.json','routes.json'): p.unlink(missing_ok=True)
    for p in (d/'.nift').glob('*.lock'): p.unlink(missing_ok=True)
    pub=d/'public'
    if pub.exists():
        for p in list(pub.iterdir()):
            if p.name=='assets': continue
            if p.is_dir(): shutil.rmtree(p,ignore_errors=True)
            else: p.unlink(missing_ok=True)

def manifest(base, parent, exclude_assets=False):
    files=[]; total=0
    if base.exists():
        for p in base.rglob('*'):
            if not p.is_file(): continue
            rel=p.relative_to(base)
            if exclude_assets and rel.parts and rel.parts[0]=='assets': continue
            if exclude_assets and p.name=='sidecar-cache.bin': continue
            files.append(str(p.relative_to(parent))); total+=p.stat().st_size
    files.sort()
    if not files: return {'files':0,'bytes':0,'sha256':hashlib.sha256().hexdigest()}
    inp=''.join(x+'\n' for x in files).encode()
    p=subprocess.run(['xargs','-d','\n','-P','4','-r','sha256sum'],input=inp,cwd=parent,capture_output=True)
    if p.returncode: raise RuntimeError(p.stderr.decode(errors='replace'))
    h=hashlib.sha256()
    for line in sorted(p.stdout.splitlines()): h.update(line); h.update(b'\n')
    return {'files':len(files),'bytes':total,'sha256':h.hexdigest()}

def main():
    res={'host':{'kernel':os.uname().release,'cpus':os.cpu_count(),
                 'cpu':subprocess.check_output(['bash','-lc','lscpu | grep "Model name" | sed "s/.*: *//"'],text=True).strip(),
                 'loadavg':os.getloadavg()},'binaries':{},'results':{}}
    for k,b in [('v416',BIN_CAND),('v415',BIN_415)]:
        h=hashlib.sha256(open(b,'rb').read()).hexdigest(); res['binaries'][k]={'path':b,'sha256':h}
    for repo in REPOS:
        d=WORK/repo; rows=[]
        for sample in range(2):
            order=[('v416',BIN_CAND),('v415',BIN_415)] if sample%2==0 else [('v415',BIN_415),('v416',BIN_CAND)]
            for label,binp in order:
                clean_nift(d)
                r=timed([binp,'build','--all'],d,timeout=1200)
                om=manifest(d/'public',d,exclude_assets=True); mm=manifest(d/'.nift/public',d/'.nift',exclude_assets=True)
                rows.append({'binary':label,'sample':sample+1,**r,'output':om,'metadata':mm})
                print(repo,label,sample+1,r['seconds'],r['exit_code'],flush=True)
        # equivalence between latest candidate/v415 full outputs on identical fresh content
        latest={x['binary']:x for x in rows if x['sample']==2}
        eq_out=latest['v416']['output']==latest['v415']['output']
        eq_meta=latest['v416']['metadata']==latest['v415']['metadata']
        med={b:statistics.median([x['seconds'] for x in rows if x['binary']==b and x['exit_code']==0]) for b in ['v416','v415']}
        res['results'][repo]={'rows':rows,'medians':med,'output_equal':eq_out,'metadata_equal':eq_meta}
        OUT.write_text(json.dumps(res,indent=2)+'\n')
        print('DONE',repo,med,eq_out,eq_meta,flush=True)
    print('COMPARE_DONE',flush=True)
if __name__=='__main__': main()
