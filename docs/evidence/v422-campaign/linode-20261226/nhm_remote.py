#!/usr/bin/env python3
import json, os, pathlib, random, shutil, statistics, subprocess, sys, time
BASE=pathlib.Path('/root/v422'); BASE_BIN=str(BASE/'nift-v421'); CAND_BIN=str(BASE/'nift-v422')
def timed(args,cwd,env=None,timeout=3600):
    e=dict(os.environ); e.update(env or {})
    t0=time.perf_counter()
    p=subprocess.run(['/usr/bin/time','-f','NIFT_RSS_KB=%M','-o','/tmp/nhm_time.txt']+list(args),cwd=cwd,env=e,stdout=subprocess.PIPE,stderr=subprocess.PIPE,timeout=timeout)
    dt=time.perf_counter()-t0
    try: rss=int(open('/tmp/nhm_time.txt').read().strip().split('=')[-1])
    except Exception: rss=0
    return {'wall_ms':dt*1000.0,'rss_kib':rss,'rc':p.returncode,'stdout':p.stdout.decode(errors='replace'),'stderr':p.stderr.decode(errors='replace')}
def med(fn,runs=5):
    s=[]; rss=0; last=None
    for _ in range(runs):
        r=fn();
        if r['rc']!=0: raise RuntimeError(r['stdout'][-500:]+r['stderr'][-1000:])
        s.append(r['wall_ms']); rss=max(rss,r['rss_kib']); last=r
    return {'median_ms':statistics.median(s),'samples_ms':s,'max_rss_kib':rss,'last_stdout':last['stdout'],'last_stderr':last['stderr']}
def main():
    n=int(sys.argv[1]) if len(sys.argv)>1 else 50000
    src=BASE/'nhm-src-fixture'
    if not src.exists():
        print('generating nhm',n,flush=True)
        subprocess.run(['python3',str(BASE/'gen_nhm.py'),'agent',str(n),str(src),'long'],check=True)
    roots={}
    for label in ('base','cand'):
        root=BASE/f'nhm-{n}-{label}'
        if root.exists(): shutil.rmtree(root)
        shutil.copytree(src,root)
        roots[label]=root
    bins={'base':BASE_BIN,'cand':CAND_BIN}
    res={'pages':n}
    for label in ('base','cand'):
        print('full build',label,flush=True)
        r=timed([bins[label],'build','--all'],roots[label])
        if r['rc']!=0: raise RuntimeError(r['stderr'][-1500:])
        res.setdefault('full_build',{})[label]={'wall_ms':r['wall_ms'],'rss_kib':r['rss_kib']}
    rt=str(n)
    rid_res='05ff2255-c38a-40c9-b657-4ccb55ab2feb'
    names=[f'dataset/collection-specimens/resource/{rid_res}/record/{i}' for i in range(n)]
    def target_args(k,start=0): return ['build']+names[start:start+k]
    rng=random.Random(123); sample=[names[i] for i in rng.sample(range(n), min(200,n))]
    # warm
    for label in ('base','cand'):
        timed([bins[label]]+target_args(1),roots[label])
    for key,args,runs in [('target_single',target_args(1),5),('target_10',target_args(10),5),('target_100',target_args(100),3)]:
        samples={'base':[],'cand':[]}; rss={'base':0,'cand':0}
        order=['base','cand','cand','base']; executed=0
        while executed < runs*2:
            for label in order:
                if executed>=runs*2: break
                r=timed([bins[label]]+args,roots[label])
                if r['rc']!=0: raise RuntimeError(r['stderr'][-1000:])
                samples[label].append(r['wall_ms']); rss[label]=max(rss[label],r['rss_kib']); executed+=1
        res[key]={l:{'median_ms':statistics.median(samples[l]),'samples_ms':samples[l],'max_rss_kib':rss[l]} for l in samples}
    rr={'base':None,'cand':None}
    for label in ('base','cand'):
        r=timed([bins[label],'build']+sample,roots[label])
        if r['rc']!=0: raise RuntimeError(r['stderr'][-1000:])
        rr[label]={'wall_ms':r['wall_ms'],'rss_kib':r['rss_kib']}
    res['target_random_200']=rr
    for key,args in (('status',['status']),('noop_build',['build'])):
        samples={'base':[],'cand':[]}; rss={'base':0,'cand':0}
        for _ in range(4):
            for label in ('base','cand'):
                r=timed([bins[label]]+args,roots[label])
                if r['rc']!=0: raise RuntimeError(r['stderr'][-1000:])
                samples[label].append(r['wall_ms']); rss[label]=max(rss[label],r['rss_kib'])
        res[key]={l:{'median_ms':statistics.median(samples[l]),'samples_ms':samples[l],'max_rss_kib':rss[l]} for l in samples}
    # genuine single JSON context edit: targeted then revert, paired
    edit={}
    ctx_name=lambda i: roots['base']/f'generated/data/routes/{names[i]}.json'
    for label in ('base','cand'):
        root=roots[label]
        ctx=root/f'generated/data/routes/{names[123]}.json'
        original=ctx.read_text()
        ts=[]
        for it in range(4):
            obj=json.loads(original); obj['t']=f'EDITED-{it}'; ctx.write_text(json.dumps(obj,separators=(',',':')))
            r=timed([bins[label],'build',names[123]],root)
            if r['rc']!=0: raise RuntimeError(r['stderr'][-1000:])
            ts.append(r['wall_ms'])
            ctx.write_text(original)
            r=timed([bins[label],'build',names[123]],root)
            if r['rc']!=0: raise RuntimeError(r['stderr'][-1000:])
        out=(root/'public'/f'{names[123]}.html').read_text()
        edit[label]={'samples_ms':ts,'median_ms':statistics.median(ts),'output_contains_original':'NHMUK' in out}
    res['genuine_json_edit_target']=edit
    # genuine single JSON edit through GLOBAL build (should only rebuild one)
    glob={}
    for label in ('base','cand'):
        root=roots[label]
        ctx=root/f'generated/data/routes/{names[234]}.json'
        original=ctx.read_text()
        ts=[]; outs=[]
        for it in range(3):
            obj=json.loads(original); obj['t']=f'GLOBAL-{it}'; ctx.write_text(json.dumps(obj,separators=(',',':')))
            r=timed([bins[label],'build'],root)
            if r['rc']!=0: raise RuntimeError(r['stderr'][-1000:])
            ts.append(r['wall_ms']); outs.append(r['stdout'].strip().splitlines()[-2] if r['stdout'].strip() else '')
            ctx.write_text(original)
            timed([bins[label],'build'],root)
        glob[label]={'samples_ms':ts,'median_ms':statistics.median(ts),'summaries':outs}
    res['genuine_json_edit_global']=glob
    # shared template metadata change (touch identical): global build timing
    shared={}
    for label in ('base','cand'):
        root=roots[label]
        ts=[]
        for it in range(3):
            p=root/'templates/partials/footer.html'
            st=p.stat(); os.utime(p,ns=(st.st_atime_ns,st.st_mtime_ns+2_000_000_000))
            r=timed([bins[label],'build'],root)
            if r['rc']!=0: raise RuntimeError(r['stderr'][-1000:])
            ts.append(r['wall_ms'])
        shared[label]={'samples_ms':ts,'median_ms':statistics.median(ts)}
    res['shared_template_touch_global']=shared
    (BASE/'nhm_results.json').write_text(json.dumps(res,indent=2))
    print('WROTE',BASE/'nhm_results.json',flush=True)
if __name__=='__main__': main()
