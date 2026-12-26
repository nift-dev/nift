#!/usr/bin/env python3
import hashlib, json, os, pathlib, re, shutil, subprocess, sys, tarfile, time
BASE=pathlib.Path('/root/v422r4'); ROOT=BASE/'xhyb-100000'; N=100000
BIN=str(BASE/'nift-v422-final')
ENV={**os.environ,'NIFT_INFO_PACK_THRESHOLD':'20000','NIFT_VM':'0'}
def run(args, extra=None):
    e=dict(ENV); e.update(extra or {})
    tf=ROOT/'.time.txt'
    t=time.perf_counter()
    p=subprocess.run(['/usr/bin/time','-f','RSS_KB=%M','-o',str(tf)]+args,cwd=ROOT,env=e,capture_output=True,text=True,timeout=7200)
    ms=round((time.perf_counter()-t)*1000,1)
    rss=0
    try:
        m=re.search(r'RSS_KB=(\d+)',tf.read_text()); rss=int(m.group(1)) if m else 0; tf.unlink()
    except Exception: pass
    if p.returncode: raise SystemExit(f'{args} rc={p.returncode}\n{p.stderr[-2000:]}')
    out=p.stdout
    m=re.search(r'(\d+) of (\d+) files built successfully',out)
    built=int(m.group(1)) if m else (0 if 'up to date' in out else None)
    hm=re.search(r'NIFT_HYBRID_STATS hashes=(\d+) bytes=(\d+) metadata-refreshes=(\d+) metadata-bytes=(\d+)',p.stderr)
    stats=({'hashes':int(hm.group(1)),'hash_bytes':int(hm.group(2)),'metadata_refreshes':int(hm.group(3)),'metadata_bytes':int(hm.group(4))} if hm else None)
    return {'wall_ms':ms,'rss_kib':rss,'built':built,'stats':stats}
def digest():
    h=hashlib.sha256(); total=0; count=0
    for p in sorted((ROOT/'public').rglob('*')):
        if p.is_file():
            rel=str(p.relative_to(ROOT/'public')).encode(); b=p.read_bytes()
            h.update(rel); h.update(b'\0'); h.update(b); h.update(b'\0'); total+=len(b); count+=1
    return {'sha256':h.hexdigest(),'bytes':total,'files':count}
if ROOT.exists(): shutil.rmtree(ROOT)
for d in ('.nift/public','templates','public','content/p'): (ROOT/d).mkdir(parents=True,exist_ok=True)
(ROOT/'.nift/config.json').write_text(json.dumps({'config':{
 'content-dir':'content/','content-ext':'.html','output-dir':'public/','output-ext':'.html',
 'default-template':'templates/template.html','build-threads':4,'incremental-mode':'hybrid-exp'}}))
(ROOT/'templates/template.html').write_text('T:$[page.title]|@content\n')
tr=[]
for i in range(N):
    tr.append({'name':f'p/{i}','title':f'T{i}','template':'templates/template.html'})
    (ROOT/f'content/p/{i}.html').write_text(f'body{i}\n')
(ROOT/'.nift/tracked.json').write_text(json.dumps({'tracked':tr},separators=(',',':')))
res={'pages':N,'steps':{}}
res['steps']['full']=run([BIN,'build','--all'])
res['full_digest']=digest()
os.utime(ROOT/'templates/template.html',None); time.sleep(0.05)
res['steps']['touch']=run([BIN,'build'],{'NIFT_HYBRID_STATS':'1'})
res['touch_digest']=digest()
res['sizes']={p.name:p.stat().st_size for p in (ROOT/'.nift/public').glob('*') if p.is_file() and p.name in ('hybrid-refresh.bin','tracked-cache.bin','page-cache.bin','sidecar-cache.bin')}
print(json.dumps(res,indent=2),flush=True)
(BASE/'xhyb_r4_result.json').write_text(json.dumps(res,indent=2)+'\n')
pg=ROOT/'public/p/0.html'
assert pg.exists() and 'T:T0|' in pg.read_text()
with tarfile.open(BASE/'xhyb.tgz','w:gz') as tf:
    tf.add(ROOT, arcname='xhyb-100000')
print('TARRED', (BASE/'xhyb.tgz').stat().st_size, flush=True)
