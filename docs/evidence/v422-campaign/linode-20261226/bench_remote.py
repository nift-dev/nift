#!/usr/bin/env python3
import json, os, pathlib, random, shutil, statistics, subprocess, sys, time
BASE=pathlib.Path('/root/v422')
BASE_BIN=str(BASE/'nift-v421')
CAND_BIN=str(BASE/'nift-v422')
RESULTS={}
def child_run(args, cwd, env=None, timeout=7200):
    e=dict(os.environ); e.update(env or {})
    t0=time.perf_counter()
    p=subprocess.Popen(args,cwd=cwd,env=e,stdout=subprocess.PIPE,stderr=subprocess.PIPE)
    out,err=p.communicate(timeout=timeout)
    dt=time.perf_counter()-t0
    # Linux wait4 already reaped by communicate; use resource children delta? use /proc fallback unavailable.
    # Use /usr/bin/time -v style via resource.getrusage for max across children is cumulative; instead wrap in /usr/bin/time.
    return {'wall_s':dt,'rc':p.returncode,'stdout':out.decode(errors='replace'),'stderr':err.decode(errors='replace')}
def timed(args, cwd, env=None, timeout=7200):
    e=dict(os.environ); e.update(env or {})
    cmd=['/usr/bin/time','-f','NIFT_RSS_KB=%M','-o','/tmp/nift_time.txt']+list(args)
    t0=time.perf_counter()
    p=subprocess.run(cmd,cwd=cwd,env=e,stdout=subprocess.PIPE,stderr=subprocess.PIPE,timeout=timeout)
    dt=time.perf_counter()-t0
    try: rss=int(open('/tmp/nift_time.txt').read().strip().split('=')[-1])
    except Exception: rss=0
    return {'wall_ms':dt*1000.0,'rss_kib':rss,'rc':p.returncode,
            'stdout':p.stdout.decode(errors='replace'),'stderr':p.stderr.decode(errors='replace')}
def median_runs(fn, runs=5):
    vals=[]; rss=[]; last=None; walls=[]
    for _ in range(runs):
        r=fn(); vals.append(r['wall_ms']); rss.append(r['rss_kib']); last=r; walls.append(r['wall_ms'])
        if r['rc']!=0: raise RuntimeError(f"command failed rc={r['rc']} stderr={r['stderr'][-1000:]}")
    return {'median_ms':statistics.median(vals),'min_ms':min(vals),'max_ms':max(vals),
            'max_rss_kib':max(rss),'samples_ms':walls}
def gen_project(root, n, pad=0, template=None, mode='modified'):
    if root.exists(): shutil.rmtree(root)
    for d in ('.nift','templates','public','.nift/public'): (root/d).mkdir(parents=True,exist_ok=True)
    (root/'.nift/config.json').write_text(json.dumps({'config':{
        'content-dir':'content/','content-ext':'.html','output-dir':'public/','output-ext':'.html',
        'default-template':'templates/template.html','build-threads':4,'incremental-mode':mode,
        'optional-content':True}}))
    (root/'templates/template.html').write_text(template or '<div class="p">$[page.title]|@content</div>\n')
    tpl='templates/template.html'
    with (root/'.nift/tracked.json').open('w') as f:
        f.write('{"tracked":[')
        if pad: f.write(' '*pad)
        for i in range(n):
            if i: f.write(',')
            f.write(json.dumps({'name':f'p/{i}','title':f'T{i}','template':tpl},separators=(',',':')))
        f.write(']}\n')
def sizes(root):
    out={}
    for rel in ('.nift/tracked.json','.nift/public/tracked-cache.bin','.nift/public/page-cache.bin','.nift/public/page-cache-delta.bin'):
        p=root/rel
        out[rel]=p.stat().st_size if p.exists() else 0
    infos=list((root/'.nift/public').rglob('*.info.json'))
    out['info_files']=len(infos)
    if infos:
        out['info_size_sample']=infos[0].stat().st_size
    return out
def synthetic_scale(n=1000000):
    print(f'== synthetic scale n={n}',flush=True)
    roots={}
    for label in ('base','cand'):
        root=BASE/f'syn-{n}-{label}'
        print('generate',label,flush=True); gen_project(root,n)
        roots[label]=root
    bins={'base':BASE_BIN,'cand':CAND_BIN}
    res={'pages':n}
    # full builds once (baseline then candidate; also reverse would be better but heavy)
    for label in ('base','cand'):
        print('full build',label,flush=True)
        r=timed([bins[label],'build','--all'], roots[label], env={'NIFT_INFO_PACK_THRESHOLD':'20000'})
        if r['rc']!=0: raise RuntimeError(r['stderr'][-1000:])
        res.setdefault('full_build',{})[label]={'wall_ms':r['wall_ms'],'rss_kib':r['rss_kib']}
        res.setdefault('sizes',{})[label]=sizes(roots[label])
    # warm target single, batches
    for label in ('base','cand'):
        timed([bins[label],'build','p/1'], roots[label], env={'NIFT_TRACKED_STATS':'1'})
    for name, args_fn, runs in [
        ('target_single', lambda i: ['build','p/1'], 7),
        ('target_10', lambda i: ['build']+[f'p/{j}' for j in range(10)], 5),
        ('target_100', lambda i: ['build']+[f'p/{j}' for j in range(100)], 3),
    ]:
        samples={'base':[],'cand':[]}; rss={'base':0,'cand':0}
        order=['base','cand','cand','base']
        executed=0
        while executed < runs*2:
            for label in order:
                if executed >= runs*2: break
                r=timed([bins[label]]+args_fn(0), roots[label], env={'NIFT_TRACKED_STATS':'1'})
                if r['rc']!=0: raise RuntimeError(r['stderr'][-1000:])
                samples[label].append(r['wall_ms']); rss[label]=max(rss[label],r['rss_kib']); executed+=1
        res[name]={l:{'median_ms':statistics.median(samples[l]),'samples_ms':samples[l],'max_rss_kib':rss[l]} for l in samples}
        print(name, flush=True)
    # random 1000 targets
    rng=random.Random(42); names=[f'p/{i}' for i in rng.sample(range(n), min(1000,n))]
    rand={}
    for label in ('base','cand'):
        r=timed([bins[label],'build']+names, roots[label], env={'NIFT_TRACKED_STATS':'1'})
        if r['rc']!=0: raise RuntimeError(r['stderr'][-1000:])
        rand[label]={'wall_ms':r['wall_ms'],'rss_kib':r['rss_kib']}
    res['target_random_1000']=rand
    # status and no-op build
    for name, args in (('status',['status']),('noop_build',['build'])):
        samples={'base':[],'cand':[]}; rss={'base':0,'cand':0}
        for _ in range(5):
            for label in ('base','cand'):
                r=timed([bins[label]]+args, roots[label])
                if r['rc']!=0: raise RuntimeError(r['stderr'][-1000:])
                samples[label].append(r['wall_ms']); rss[label]=max(rss[label],r['rss_kib'])
        res[name]={l:{'median_ms':statistics.median(samples[l]),'samples_ms':samples[l],'max_rss_kib':rss[l]} for l in samples}
    # genuine single-page tracked metadata edit + revert
    edit={}
    for label in ('base','cand'):
        root=roots[label]
        ts=[]
        for i in range(5):
            src=root/'.nift/tracked.json'
            text=src.read_text()
            new=text.replace('"title":"T777"','"title":"E777"') if i%2==0 else text.replace('"title":"E777"','"title":"T777"')
            src.write_text(new)
            r=timed([bins[label],'build','p/777'], root, env={'NIFT_TRACKED_STATS':'1'})
            if r['rc']!=0: raise RuntimeError(r['stderr'][-1000:])
            ts.append(r['wall_ms'])
        out=(root/'public/p/777.html').read_text()
        edit[label]={'samples_ms':ts,'median_ms':statistics.median(ts),'final_output':out}
    res['genuine_tracked_edit_target']=edit
    RESULTS[f'synthetic_{n}']=res
    print('done synthetic',n,flush=True)
    # cleanup outputs to save space? keep candidate for maybe 10m? remove base outputs after record?
    return res
def hybrid_matrix():
    print('== hybrid-exp matrix 10k',flush=True)
    n=10000; root=BASE/'hybrid-10k'
    if root.exists(): shutil.rmtree(root)
    gen_project(root,n)
    # Candidate only for hybrid-exp; baseline supports modified/hash/hybrid.
    out={'pages':n,'modes':{}}
    for mode in ('modified','hash','hybrid','hybrid-exp'):
        mroot=BASE/f'hybrid-10k-{mode}'
        if mroot.exists(): shutil.rmtree(mroot)
        shutil.copytree(root,mroot)
        cfg=json.loads((mroot/'.nift/config.json').read_text()); cfg['config']['incremental-mode']=mode
        (mroot/'.nift/config.json').write_text(json.dumps(cfg))
        bins=(BASE_BIN,CAND_BIN) if mode!='hybrid-exp' else (CAND_BIN,)
        entry={}
        for label,binp in ((('base',BASE_BIN),) if mode=='hybrid-exp' else (('base',BASE_BIN),('cand',CAND_BIN))):
            # Actually per mode, use a fresh copy per binary
            pass
        entry={}
        for label in (('cand',) if mode=='hybrid-exp' else ('base','cand')):
            r2=BASE/f'hybrid-10k-{mode}-{label}'
            if r2.exists(): shutil.rmtree(r2)
            shutil.copytree(root,r2)
            cfg=json.loads((r2/'.nift/config.json').read_text()); cfg['config']['incremental-mode']=mode
            (r2/'.nift/config.json').write_text(json.dumps(cfg))
            binp=BASE_BIN if label=='base' else CAND_BIN
            r=timed([binp,'build','--all'],r2,env={'NIFT_INFO_PACK_THRESHOLD':'20000'})
            if r['rc']!=0: raise RuntimeError(r['stderr'][-1000:])
            # touch one file identical, run build (reconcile) and measure; then noop
            # using tracked title same? use template touch identical
            os.utime(r2/'templates/template.html',None); time.sleep(0.01)
            rec=timed([binp,'build'],r2,env={'NIFT_HYBRID_STATS':'1'})
            noop=median_runs(lambda: timed([binp,'build'],r2,env={'NIFT_HYBRID_STATS':'1'}),5)
            entry[label]={'full_build_ms':r['wall_ms'],'full_rss_kib':r['rss_kib'],
                          'after_touch_ms':rec['wall_ms'],'after_touch_stderr_tail':rec['stderr'].strip()[-200:],
                          'noop_ms':noop['median_ms'],'noop_rss_kib':noop['max_rss_kib'],
                          'sizes':sizes(r2)}
            # metadata delta per page relative to hash baseline computed later
        out['modes'][mode]=entry
    # derive hybrid-exp overhead vs candidate hash
    try:
        h=out['modes']['hash']['cand']['sizes']; he=out['modes']['hybrid-exp']['cand']['sizes']
        out['hybrid_exp_info_size']=he.get('info_size_sample'); out['hash_info_size']=h.get('info_size_sample')
        if he.get('info_size_sample') and h.get('info_size_sample'):
            out['hybrid_exp_overhead_bytes']=he['info_size_sample']-h['info_size_sample']
    except Exception: pass
    RESULTS['hybrid_matrix']=out
    print('done hybrid',flush=True)
def template_matrix():
    print('== template plans',flush=True)
    static='<!doctype html><html><head><title>$[title]</title></head><body>@content'+('<section class="x"><span>$[page.title]</span><p>literal text here</p></section>'*40)+'</body></html>'
    paths=''.join('<li>$[title]|$[page.name]</li>' for _ in range(60))+'@content'
    loop='<ul>'+''.join('<li>$[x]</li>' for _ in range(12))+'</ul>@content'
    out={}
    for name,tpl in (('static',static),('paths',paths),('loop',loop)):
        roots={}
        for label in ('base','cand'):
            root=BASE/f'tpl-{name}-{label}'; gen_project(root,1500,template=tpl)
            binp=BASE_BIN if label=='base' else CAND_BIN
            timed([binp,'build','--all'],root)  # warm
            roots[label]=(root,binp)
        samples={'base':[],'cand':[]}
        for _ in range(5):
            for label in ('base','cand','cand','base'):
                root,binp=roots[label]
                r=timed([binp,'build','--all'],root)
                if r['rc']!=0: raise RuntimeError(r['stderr'][-1000:])
                samples[label].append(r['wall_ms'])
        out[name]={l:{'median_ms':statistics.median(samples[l]),'samples_ms':samples[l]} for l in samples}
    RESULTS['template_matrix']=out
    print('done template',flush=True)
def main():
    # Run: CLI args select subsets
    which=set(sys.argv[1:])
    if not which or 'synthetic' in which: synthetic_scale(1000000)
    if not which or 'hybrid' in which: hybrid_matrix()
    if not which or 'template' in which: template_matrix()
    (BASE/'results.json').write_text(json.dumps(RESULTS,indent=2))
    print('WROTE',BASE/'results.json',flush=True)
if __name__=='__main__': main()
