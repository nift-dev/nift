#!/usr/bin/env python3
import copy, hashlib, json, os, pathlib, shutil, sqlite3, subprocess, sys, time
BASE=pathlib.Path('/home/nick/Repositories/nift/v422-work/tmp/nhm-work-base')
WORKROOT=pathlib.Path('/home/nick/Repositories/nift/v422-work/tmp/nhm-workloads')
RAW=pathlib.Path('/home/nick/Repositories/nift/nhm-work/r2-fixture/raw')
NIFT='/home/nick/Repositories/nift/v422-work/nift/nift'
sys.path.insert(0,str(BASE/'scripts'))
from rawreader import iter_records
rec=next(iter_records(RAW,'specimens'))
def reset_state(work):
    cfg=work/'.nift'/'config.json'; h=hashlib.sha256()
    for p in sorted((work/'templates').rglob('*')):
        if p.is_file():
            h.update(str(p.relative_to(work)).encode()); h.update(b'\0'); h.update(p.read_bytes()); h.update(b'\0')
    if cfg.exists(): h.update(b'.nift/config.json\0'); h.update(cfg.read_bytes())
    now=time.time(); st={'shared_fingerprint':h.hexdigest(),'targeted_since_full':0,'last_full_epoch':now,'last_success_epoch':now,'last_targeted_epoch':now}
    (work/'generated'/'incremental-state.json').write_text(json.dumps(st))
def run(work,events,label):
    evdir=work/'.build'/'workload-events'; evdir.mkdir(parents=True,exist_ok=True)
    evp=evdir/(label+'.json'); evp.write_text(json.dumps(events,separators=(',',':')))
    env=dict(os.environ,NIFT_BIN=NIFT); env.setdefault('GOGC','400')
    t=time.perf_counter(); p=subprocess.run([sys.executable,str(work/'scripts'/'incremental.py'),'--event',str(evp)],cwd=work,env=env,capture_output=True,text=True)
    wall=time.perf_counter()-t
    if p.returncode: raise RuntimeError(f'{label} rc={p.returncode}\n{p.stdout[-1000:]}\n{p.stderr[-2000:]}')
    rep=json.loads((work/'generated'/'incremental-run-report.json').read_text())
    return wall,rep
def synth(rid,marker,seq):
    r=copy.deepcopy(rec); r['_id']=rid; r['scientificName']=f'Workload {marker}'; r['catalogNumber']=f'WL-{seq:05d}'; r['locality']=f'Workload locality {marker}'; r['modified']=f'2026-12-26T02:{seq%60:02d}:00+00:00'
    return r
def main():
    WORKROOT.mkdir(parents=True,exist_ok=True)
    out={}
    for n in [int(x) for x in sys.argv[1:]] or [1,10,100,1000]:
        work=WORKROOT/f'w{n}'
        if work.exists(): shutil.rmtree(work)
        shutil.copytree(BASE,work)
        reset_state(work)
        db=work/'generated'/'search.sqlite'
        def dbcounts():
            c=sqlite3.connect(db); nrows=c.execute('SELECT COUNT(*) FROM records').fetchone()[0]; c.close(); return nrows
        base_db=dbcounts(); meta0=json.loads((work/'generated'/'prepare-meta.json').read_text())
        adds=[{'op':'add','family':'specimens','id':f'WL{n}_{i:05d}','record':synth(f'WL{n}_{i:05d}',f'ADD{n}_{i:05d}',i)} for i in range(n)]
        wall,rep=run(work,adds,f'add{n}')
        route_base='specimens/'
        name_ids=[f'WL{n}_{i:05d}' for i in range(n)]
        missing=[sid for sid in name_ids if not ((work/'public'/f'{route_base}{sid}.html').exists() and f'ADD{n}_' in (work/'public'/f'{route_base}{sid}.html').read_text(errors='replace'))]
        meta1=json.loads((work/'generated'/'prepare-meta.json').read_text()); sm1=json.loads((work/'generated'/'sitemap-report.json').read_text()) if (work/'generated'/'sitemap-report.json').exists() else {}
        adds_res={'wall_s':round(wall,4),'strategy':rep.get('strategy_used'),'reasons':rep.get('fallback_reasons'),'stages':{k:(v.get('seconds') if isinstance(v,dict) else v) for k,v in rep.get('stages',{}).items()},'missing_outputs':len(missing),'records':meta1.get('records'),'expected_records':meta0.get('records')+n,'db_records':dbcounts(),'sitemap_match':(sm1.get('urls')==meta1.get('routes') if sm1 else None)}
        # edits
        edits=[{'op':'update','family':'specimens','id':rid,'record':synth(rid,f'EDIT{n}_{i:05d}',10000+i)} for i,rid in enumerate(name_ids)]
        wall,rep=run(work,edits,f'edit{n}')
        bad=[rid for i,rid in enumerate(name_ids) if f'EDIT{n}_{i:05d}' not in (work/'public'/f'{route_base}{rid}.html').read_text(errors='replace')]
        edits_res={'wall_s':round(wall,4),'strategy':rep.get('strategy_used'),'reasons':rep.get('fallback_reasons'),'stages':{k:(v.get('seconds') if isinstance(v,dict) else v) for k,v in rep.get('stages',{}).items()},'stale_outputs':len(bad)}
        # deletes
        dels=[{'op':'delete','family':'specimens','id':rid} for rid in name_ids]
        wall,rep=run(work,dels,f'del{n}')
        leftover=[rid for rid in name_ids if (work/'public'/f'{route_base}{rid}.html').exists()]
        meta2=json.loads((work/'generated'/'prepare-meta.json').read_text()); sm2=json.loads((work/'generated'/'sitemap-report.json').read_text()) if (work/'generated'/'sitemap-report.json').exists() else {}
        dels_res={'wall_s':round(wall,4),'strategy':rep.get('strategy_used'),'reasons':rep.get('fallback_reasons'),'stages':{k:(v.get('seconds') if isinstance(v,dict) else v) for k,v in rep.get('stages',{}).items()},'leftover_outputs':len(leftover),'records':meta2.get('records'),'expected_records':meta0.get('records'),'db_records':dbcounts(),'sitemap_match':(sm2.get('urls')==meta2.get('routes') if sm2 else None)}
        st=subprocess.run([NIFT,'status'],cwd=work,capture_output=True,text=True)
        final={'status_rc':st.returncode,'status_tail':st.stdout[-200:]}
        out[str(n)]={'pages_initial':meta0.get('records'),'add':adds_res,'edit':edits_res,'delete':dels_res,'final':final,'workdir':str(work)}
        print(n,json.dumps(out[str(n)],indent=2),flush=True)
        shutil.rmtree(work)
    pathlib.Path('/home/nick/Repositories/nift/v422-work/tmp/nhm_workloads.json').write_text(json.dumps(out,indent=2)+'\n')
if __name__=='__main__': main()
