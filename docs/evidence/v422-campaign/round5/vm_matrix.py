#!/usr/bin/env python3
import hashlib, json, os, pathlib, re, shutil, statistics, subprocess, sys, tempfile, time
BASE=pathlib.Path('/root/v422r5b'); TPL=BASE/'vmtpl'; BIN=str(BASE/'nift-v422-vm'); N=int(sys.argv[1]) if len(sys.argv)>1 else 50000
CONFIGS=[
 ('nhm_agent','nhm_agent_tpl','nhm_agent_assets','templates/record.html','nhm_agent_sample.json'),
 ('nhm_faithful','nhm_faithful_tpl','nhm_faithful_assets','templates/record_specimen.html','nhm_faithful_sample.json'),
 ('smith_agent','smith_agent_tpl','smith_agent_assets','templates/record.html','smith_agent_sample.json'),
 ('smith_faithful','smith_faithful_tpl','smith_faithful_assets','templates/record_edanmdm.html','smith_faithful_sample.json'),
 ('mv_agent','mv_agent_tpl','mv_agent_assets','templates/record.html','mv_agent_sample.json'),
 ('mv_faithful','mv_faithful_tpl','mv_faithful_assets','templates/record_item.html','mv_faithful_sample.json'),
]
def timed(args,cwd,env=None,timeout=7200):
    e=dict(os.environ); e.update(env or {}); tf=cwd/'.time.txt'
    t=time.perf_counter(); p=subprocess.run(['/usr/bin/time','-f','RSS_KB=%M','-o',str(tf)]+args,cwd=cwd,env=e,capture_output=True,text=True,timeout=timeout)
    ms=(time.perf_counter()-t)*1000; rss=0
    try:
        m=re.search(r'RSS_KB=(\d+)',tf.read_text()); rss=int(m.group(1)) if m else 0
    except Exception: pass
    if p.returncode: raise RuntimeError(f'{args} rc={p.returncode}\n{p.stdout[-1000:]}\n{p.stderr[-1500:]}')
    return {'wall_ms':ms,'rss_kib':rss,'stdout':p.stdout,'stderr':p.stderr}
def digest(root):
    h=hashlib.sha256(); files=0; total=0
    for p in sorted((root/'public').rglob('*')):
        if p.is_file() and 'assets' not in p.parts:
            b=p.read_bytes(); h.update(str(p.relative_to(root/'public')).encode()); h.update(b'\0'); h.update(b); files+=1; total+=len(b)
    return {'sha256':h.hexdigest(),'files':files,'bytes':total}
def make_mode(label,tplname,assetname,tplrel,samplefile):
    root=BASE/f'vm-{label}-{N}'
    if root.exists(): shutil.rmtree(root)
    for d in ('.nift','templates','public','content','generated/data/routes'): (root/d).mkdir(parents=True,exist_ok=True)
    shutil.copytree(TPL/tplname,root/'templates',dirs_exist_ok=True)
    if (TPL/assetname).exists(): shutil.copytree(TPL/assetname,root/'public/assets',dirs_exist_ok=True)
    sample=json.loads((TPL/samplefile).read_text())
    cfg={'config':{'content-dir':'content/','content-ext':'.html','output-dir':'public/','output-ext':'.html','default-template':tplrel,'build-threads':4,'incremental-mode':'modified','optional-content':True,'minify-exts':[]}}
    (root/'.nift/config.json').write_text(json.dumps(cfg))
    tracked=[]
    with (root/'.nift/tracked.json').open('w') as tf:
        tf.write('{"tracked":[')
        for i in range(N):
            if i: tf.write(',')
            name=f'item/{i:06d}'
            tf.write(json.dumps({'name':name,'title':f'Title {i}','template':tplrel},separators=(',',':')))
            ctx=dict(sample)
            ctx['t']=f'Title {i}'; ctx['title']=f'Title {i}'; ctx['id']=name; ctx['url']='/'+name; ctx['rid']=f'ID{i:06d}'; ctx['name']=name
            for k in ('heading','th','title_html'):
                if k in ctx: ctx[k]=f'Title {i}'
            p=root/'generated/data/routes'/name; p=p.with_suffix('.json'); p.parent.mkdir(parents=True,exist_ok=True)
            p.write_text(json.dumps(ctx,separators=(',',':')))
        tf.write(']}\n')
    return root
def main():
    out={'pages':N,'modes':{}}
    for label,tplname,assetname,tplrel,samplefile in CONFIGS:
        root=make_mode(label,tplname,assetname,tplrel,samplefile)
        row={}
        for kind,vmflag in (('legacy','0'),('vm','fallback')):
            stats=root/f'stats-{kind}.jsonl'
            if stats.exists(): stats.unlink()
            env={'NIFT_VM_TEMPLATES':vmflag,'NIFT_INFO_PACK_THRESHOLD':'20000','NIFT_VM':'0'}
            if kind=='vm': env['NIFT_TEMPLATE_STATS']=str(stats)
            r=timed([BIN,'build','--all'],root,env=env)
            row[kind]={'wall_ms':r['wall_ms'],'rss_kib':r['rss_kib'],'digest':digest(root)}
            if kind=='vm':
                ev=[json.loads(l) for l in stats.read_text().splitlines() if l.strip()]
                fb=[e for e in ev if e.get('fallback')]
                row['admission']={'pages':len(ev),'vm_pages':sum(1 for e in ev if e.get('vm_executions',0)>0),'fallback_pages':len(fb),'executions':sum(e.get('vm_executions',0) for e in ev),'reasons':{m:sum(1 for e in fb if e.get('message')==m) for m in sorted({e.get('message') for e in fb})}}
            print(label,kind,round(r['wall_ms']),r['rss_kib'],row[kind]['digest']['sha256'][:12],flush=True)
        row['output_equal']=row['legacy']['digest']==row['vm']['digest']
        out['modes'][label]=row
        shutil.rmtree(root)
    path=pathlib.Path(str(BASE/f'vm_matrix_{N}.json'))
    path.write_text(json.dumps(out,indent=2)+'\n')
    print('WROTE',path,flush=True)
if __name__=='__main__': main()
