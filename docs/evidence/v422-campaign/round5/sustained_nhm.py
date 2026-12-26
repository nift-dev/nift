#!/usr/bin/env python3
import argparse, copy, hashlib, json, os, pathlib, re, shutil, sqlite3, subprocess, sys, time
FIX=pathlib.Path('/tmp/opencode/nhm-fixture-test4')
RAW=pathlib.Path('/home/nick/Repositories/nift/nhm-work/r2-fixture/raw')
NIFT=os.environ.get('NIFT_BIN','/home/nick/Repositories/nift/v422-work/nift/nift')

def tree_files(root):
    return {str(p.relative_to(root/'public')):p.read_bytes() for p in sorted((root/'public').rglob('*')) if p.is_file()}
def digest_tree(root, files=None):
    files=files if files is not None else tree_files(root)
    h=hashlib.sha256(); n=0; total=0
    for rel,b in files.items():
        rb=rel.encode(); h.update(rb); h.update(b'\0'); h.update(b); h.update(b'\0'); n+=1; total+=len(b)
    return {'sha256':h.hexdigest(),'files':n,'bytes':total}

def reset_incremental_state(work):
    cfg=work/'.nift'/'config.json'
    hp=__import__('hashlib').sha256()
    for p in sorted((work/'templates').rglob('*')):
        if p.is_file():
            hp.update(str(p.relative_to(work)).encode()); hp.update(b'\0'); hp.update(p.read_bytes()); hp.update(b'\0')
    if cfg.exists(): hp.update(b'.nift/config.json\0'); hp.update(cfg.read_bytes())
    now=time.time()
    st={'shared_fingerprint':hp.hexdigest(),'targeted_since_full':0,'last_full_epoch':now,'last_success_epoch':now,'last_targeted_epoch':now}
    (work/'generated'/'incremental-state.json').write_text(json.dumps(st,indent=2)+'\n')
    return st

def main():
    ap=argparse.ArgumentParser()
    ap.add_argument('--ops',type=int,required=True)
    ap.add_argument('--workdir',required=True)
    ap.add_argument('--max-targeted',type=int,default=1000)
    ap.add_argument('--out',required=True)
    a=ap.parse_args()
    work=pathlib.Path(a.workdir); shutil.rmtree(work,ignore_errors=True)
    shutil.copytree(FIX,work)
    subprocess.run([NIFT,'build','--all'],cwd=work,env=dict(os.environ),check=True,capture_output=True)
    sys.path.insert(0,str(work/'scripts'))
    from rawreader import iter_records
    rec=next(iter_records(RAW,'specimens'))
    rid=str(rec['_id'])
    reset_incremental_state(work)
    env=dict(os.environ,NIFT_BIN=NIFT)
    env.setdefault('NIFT_INFO_PACK_THRESHOLD','1')
    # baseline search count and sitemap counts
    db=work/'generated'/'search.sqlite'
    def db_records():
        c=sqlite3.connect(db); n=c.execute('SELECT COUNT(*) FROM records').fetchone()[0]; c.close(); return n
    def db_marker_count(marker):
        c=sqlite3.connect(db)
        try: n=c.execute("SELECT COUNT(*) FROM records_fts WHERE records_fts MATCH ?",(marker,)).fetchone()[0]
        except Exception: n=-1
        c.close(); return n
    base_db_count=db_records()
    evdir=work/'.build'/'sustained'; evdir.mkdir(parents=True,exist_ok=True)
    queue=[]
    times=[]; strategies={}; reasons_count={}; stage_sums={}; records=[]
    aux_seq=0
    def run_event(event,label):
        pth=evdir/(label+'.json'); pth.write_text(json.dumps(event,separators=(',',':')))
        t=time.perf_counter()
        p=subprocess.run([sys.executable,str(work/'scripts'/'incremental.py'),'--event',str(pth),'--max-targeted',str(a.max_targeted)],cwd=work,env=env,capture_output=True,text=True)
        wall=time.perf_counter()-t
        if p.returncode:
            raise RuntimeError(f'{label} rc={p.returncode}\n{p.stdout[-1000:]}\n{p.stderr[-2000:]}')
        rep=json.loads((work/'generated'/'incremental-run-report.json').read_text())
        return wall,rep
    for i in range(a.ops):
        mode=i%3
        if mode==0:
            aux_seq+=1; sid=f'SUST{aux_seq:05d}'; marker=f'SUSTMARK{aux_seq:05d}'
            r=copy.deepcopy(rec); r['_id']=sid; r['scientificName']=f'Sustained sample {marker}'; r['catalogNumber']=f'SUST-{aux_seq:05d}'; r['locality']=f'Sustained locality {marker}'; r['modified']=f'2026-12-26T00:{aux_seq%60:02d}:00+00:00'
            ev={'op':'add','family':'specimens','id':sid,'record':r}; label=f'op{i:04d}-add'
            queue.append((sid,marker))
        elif mode==1:
            sid=rid; marker=f'SUSTEDIT{i:05d}'
            r=copy.deepcopy(rec); r['scientificName']=f'Sustained edited {marker}'; r['catalogNumber']=f'SUSTEDIT-{i:05d}'; r['modified']=f'2026-12-26T01:{i%60:02d}:00+00:00'
            ev={'op':'update','family':'specimens','id':sid,'record':r}; label=f'op{i:04d}-edit'
        else:
            if queue:
                sid,marker=queue.pop()
            else:
                aux_seq+=1; sid=f'SUSTA{aux_seq:05d}'; marker=f'SUSTAMARK{aux_seq:05d}'
                r=copy.deepcopy(rec); r['_id']=sid; r['scientificName']=f'Sustained temp {marker}'
                # ensure exists via add then delete is two operations only on first anomaly
            ev={'op':'delete','family':'specimens','id':sid}; label=f'op{i:04d}-del'
        wall,rep=run_event(ev,label)
        times.append(wall)
        st=rep.get('strategy_used'); strategies[st]=strategies.get(st,0)+1
        for reason in rep.get('fallback_reasons',[]): reasons_count[reason]=reasons_count.get(reason,0)+1
        for k,v in rep.get('stages',{}).items():
            if isinstance(v,dict) and 'seconds' in v: stage_sums[k]=stage_sums.get(k,0.0)+float(v['seconds'])
        records.append({'i':i,'op':ev['op'],'wall_s':round(wall,4),'strategy':st,'reasons':rep.get('fallback_reasons',[]),'targets':rep.get('targets'),'stages':{k:v.get('seconds') for k,v in rep.get('stages',{}).items() if isinstance(v,dict) and 'seconds' in v}})
    # cleanup remaining adds if any (not included in measured sequence)
    cleanup=[]
    for sid,marker in queue:
        wall,rep=run_event({'op':'delete','family':'specimens','id':sid},f'cleanup-{sid}')
        cleanup.append({'id':sid,'wall_s':round(wall,4),'strategy':rep.get('strategy_used')})
    # correctness verification
    status=subprocess.run([NIFT,'status'],cwd=work,env=env,capture_output=True,text=True)
    before_files=tree_files(work)
    before=digest_tree(work,before_files)
    full=subprocess.run([NIFT,'build','--all'],cwd=work,env=env,capture_output=True,text=True)
    after_files=tree_files(work)
    after=digest_tree(work,after_files)
    changed_files=[]
    for rel in sorted(set(before_files)|set(after_files)):
        if before_files.get(rel)!=after_files.get(rel): changed_files.append(rel)
    final_db_count=db_records()
    smeta=json.loads((work/'generated'/'prepare-meta.json').read_text())
    srep=json.loads((work/'generated'/'sitemap-report.json').read_text()) if (work/'generated'/'sitemap-report.json').exists() else {}
    # crop stats
    ts=sorted(times)
    import statistics
    def pct(p):
        if not ts: return None
        idx=min(len(ts)-1,max(0,int(round((len(ts)-1)*p))))
        return mostly(ts[idx])
    def mostly(v): return round(v,4)
    out={'ops':a.ops,'max_targeted':a.max_targeted,'workdir':str(work),
         'median_s':round(statistics.median(times),4),'p95_s':pct(0.95),'worst_s':round(max(times),4),'total_s':round(sum(times),4),
         'strategies':strategies,'fallback_reasons':reasons_count,'stage_sum_s':{k:round(v,4) for k,v in stage_sums.items()},
         'cleanup':cleanup,'final_status_rc':status.returncode,'final_status_tail':status.stdout[-300:],
         'full_build_rc':full.returncode,'full_build_tail':full.stdout[-200:],
         'output_digest_equal_after_full':before==after,'before_digest':before,'after_digest':after,'changed_files_after_full':changed_files[:100],'changed_file_count':len(changed_files),
         'search_records_before':base_db_count,'search_records_after':final_db_count,
         'meta_records':smeta.get('records'),'sitemap_urls':srep.get('urls'),'sitemap_urls_match_records':(srep.get('urls')==smeta.get('routes') if srep else None),
         'diff_details':{rel:{'before':before_files.get(rel,b'').decode('utf-8','replace')[:400],'after':after_files.get(rel,b'').decode('utf-8','replace')[:400]} for rel in changed_files[:5]},
         'observations':records}
    pathlib.Path(a.out).write_text(json.dumps(out,indent=2)+'\n')
    print(json.dumps({k:v for k,v in out.items() if k!='observations'},indent=2))
if __name__=='__main__': main()
