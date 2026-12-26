#!/usr/bin/env python3
"""Clean global incremental scaling certification (round 5)."""
import json, os, pathlib, re, shutil, statistics, subprocess, sys, tempfile, time
BASE=pathlib.Path('/root/v422r5b')
BASE_BIN=str(BASE/'nift-v421')
CAND_BIN=str(BASE/'nift-v422')
TPL=BASE/'nhm-templates'
ASSETS=BASE/'nhm-assets'
ENV_BASE={**os.environ,'NIFT_INFO_PACK_THRESHOLD':'20000','NIFT_VM':'0'}
RECORD_DIR='generated/data/routes/dataset/collection-specimens/resource/05ff2255-c38a-40c9-b657-4ccb55ab2feb/record'
def timed(args,cwd,env=None,timeout=14400):
    e=dict(ENV_BASE); e.update(env or {})
    out=tempfile.TemporaryFile(); err=tempfile.TemporaryFile()
    t0=time.perf_counter()
    p=subprocess.Popen(args,cwd=cwd,env=e,stdout=out,stderr=err)
    pid,status,ru=os.wait4(p.pid,0)
    wall=(time.perf_counter()-t0)*1000.0
    p.returncode=os.waitstatus_to_exitcode(status)
    out.seek(0); o=out.read().decode('utf-8','replace'); out.close()
    err.seek(0); er=err.read().decode('utf-8','replace'); err.close()
    if p.returncode:
        raise RuntimeError(f'command failed rc={p.returncode}: {args}\n{er[-1500:]}\n{o[-500:]}')
    return {'wall_ms':wall,'user_ms':ru.ru_utime*1000.0,'sys_ms':ru.ru_stime*1000.0,
            'rss_kib':ru.ru_maxrss,'stdout':o,'stderr':er}
def built_count(r):
    o=r['stdout']
    m=re.search(r'(\d+) of (\d+) files built successfully',o)
    if m: return int(m.group(1))
    if 'up to date' in o: return 0
    m=re.search(r'(\d+) files? built successfully',o)
    if m: return int(m.group(1))
    m=re.search(r'(\d+) files? rebuilt successfully',o)
    if m: return int(m.group(1))
    return None
def ctx_range(args):
    root_s,a,b=args; root=pathlib.Path(root_s)
    base=root/RECORD_DIR; base.mkdir(parents=True,exist_ok=True)
    lic={'name':'CC0 1.0 Universal','uri':'https://creativecommons.org/publicdomain/zero/1.0/','code':'CC0-1.0'}
    media=[{'t':'Specimen image | Creator: Test | Category: Specimen | Licence: CC BY 4.0 | Rights holder: Trustees','l':'https://data.nhm.ac.uk/media/asset'}]
    for i in range(a,b):
        rid=str(i); name=f'dataset/collection-specimens/resource/05ff2255-c38a-40c9-b657-4ccb55ab2feb/record/{rid}'
        sci=f'Genus species{i} Author, 1900'; cat=f'NHMUK{i:010d}'; occ=f'{i:08x}-1111-4222-8333-{i:012x}'
        x='\n\n'.join([
            'Classification\nScientific name: '+sci+'\nAuthor: Author, 1900\nKingdom: Plantae\nPhylum: Tracheophyta\nClass: Liliopsida\nOrder: Poales\nFamily: Poaceae\nGenus: Genus\nSpecies: '+f'species{i}',
            'Location\nLabel locality: Some locality, field station\nLocality: Some locality\nState province: Rift Valley\nCountry: Kenya\nContinent: Africa\nDecimal latitude: -1.2345\nDecimal longitude: 36.7890\nCoordinate uncertainty: 100m',
            'Collection event\nRecorded by: Collector Name\nRecord number: '+str(i)+'\nYear: 1900\nMonth: 5\nDay: 12\nHabitat: Grassland\nSampling protocol: Hand collected',
            'Identification\nIdentified by: Determiner Name\nDate identified: 1901-01-01\nType status: Type',
            'Specimen\nCatalogue number: '+cat+'\nCollection code: BOT\nSub department: Botany\nOther catalog numbers: NHMUK:ecatalogue:'+rid+'\nKind of object: sheet\nPreparations: Pressed\nPreservative: Dry\nCollection kind: Herbarium',
            'Record\nRecord ID: '+rid+'\nOccurrence ID: '+occ+'\nModified: 2026-12-23T00:00:00+00:00\nCreated: 2014-01-01T00:00:00+00:00\nInstitution code: NHMUK\nBasis of record: PreservedSpecimen\nOccurrence status: present\nAssociated media count: 1',
            'Other fields\nCatalogue description: A synthetic specimen record used for controlled Nift metadata profiling with realistic field volume and labels\nPlant description: Detailed botanical description text repeated for realistic context size\nDonor name: Test Donor\nDistrict: Test District'])
        obj={'f':'specimens','fl':'Specimen','id':name,'rid':rid,'url':'/'+name,'t':cat,
            'm':f'Specimen record · Botany · Natural History Museum, London: {sci} · Catalogue {cat}',
            'sci':sci,'cat':cat,'occ':occ,'loc':'Some locality, field station','country':'Kenya','coll':'BOT','dept':'Botany','ts':'Type','tf':'Poaceae','gen':'Genus','mat':'',
            'licence':lic,'src':f'https://data.nhm.ac.uk/dataset/collection-specimens/resource/05ff2255-c38a-40c9-b657-4ccb55ab2feb/record/{rid}','mod':'2026-12-23T00:00:00+00:00','created':'2014-01-01T00:00:00+00:00',
            'media':media,'mc':1,'summary':'','heading':sci,'x':x}
        (base/f'{rid}.json').write_text(json.dumps(obj,separators=(',',':'),ensure_ascii=False))
    return b-a
def gen_pristine(n):
    root=BASE/f'nhm-{n}-pristine'
    if root.exists(): shutil.rmtree(root)
    (root/'.nift').mkdir(parents=True); (root/'generated/data/routes').mkdir(parents=True)
    shutil.copytree(TPL,root/'templates'); shutil.copytree(ASSETS,root/'public/assets')
    cfg={'config':{'content-dir':'content/','content-ext':'.html','output-dir':'public/','output-ext':'.html','default-template':'templates/record.html','build-threads':4,'incremental-mode':'modified','optional-content':True,'minify-exts':[]}}
    (root/'.nift/config.json').write_text(json.dumps(cfg,indent=2)+'\n')
    import multiprocessing as mp
    workers=max(1,min(8,os.cpu_count() or 1)); step=max(1,n//(workers*4))
    ranges=[(str(root),i,min(n,i+step)) for i in range(0,n,step)]
    with mp.get_context('fork').Pool(workers) as pool: list(pool.imap_unordered(ctx_range,ranges,chunksize=1))
    with (root/'.nift/tracked.json').open('w') as f:
        f.write('{"tracked":[\n')
        for i in range(n):
            if i: f.write(',\n')
            f.write(json.dumps({'name':f'dataset/collection-specimens/resource/05ff2255-c38a-40c9-b657-4ccb55ab2feb/record/{i}','title':'','template':'templates/record.html'},separators=(',',':')))
        f.write('\n]}\n')
    print('generated',n,flush=True)
    return root
def hardlink_project(pristine,dst):
    if dst.exists(): shutil.rmtree(dst)
    (dst/'.nift/public').mkdir(parents=True)
    for rel in ('generated','templates','public'):
        subprocess.run(['cp','-al',str(pristine/rel),str(dst/rel)],check=True)
    for rel in ('.nift/config.json','.nift/tracked.json'):
        shutil.copy2(pristine/rel,dst/rel)
def record_name(i): return f'dataset/collection-specimens/resource/05ff2255-c38a-40c9-b657-4ccb55ab2feb/record/{i}'
def edit_records(root, ids, tag):
    for i in ids:
        p=root/RECORD_DIR/f'{i}.json'
        txt=p.read_text()
        old=f'"heading":"Genus species{i} Author, 1900"'
        new=f'"heading":"{tag} {i}"'
        assert old in txt, (p,txt[:200])
        tmp=p.with_suffix('.tmpedit'); tmp.write_text(txt.replace(old,new,1)); os.replace(tmp,p)
def sizes(root):
    out={}
    for rel in ('.nift/tracked.json','.nift/public/tracked-cache.bin','.nift/public/page-cache.bin','.nift/public/page-cache-delta.bin','.nift/public/dir-snapshot.bin','.nift/public/sidecar-cache.bin','.nift/public/page-cache-validation.bin','.nift/public/tracking-index.bin'):
        p=root/rel; out[rel]=p.stat().st_size if p.exists() else 0
    return out
def normalized(r, built=None):
    return {'wall_ms':round(r['wall_ms'],3),'user_ms':round(r['user_ms'],3),'sys_ms':round(r['sys_ms'],3),'cpu_ms':round(r['user_ms']+r['sys_ms'],3),'rss_kib':r['rss_kib'],'built':built_count(r) if built is None else built}
def measure(scale,label,binp):
    pr=BASE/f'nhm-{scale}-pristine'; root=BASE/f'nhm-{scale}-{label}'
    hardlink_project(pr,root)
    res={'pages':scale,'label':label,'steps':{}}
    r=timed([binp,'build','--all'],root)
    res['steps']['full']=normalized(r)
    print(scale,label,'full',round(r['wall_ms']),res['steps']['full']['built'],flush=True)
    # immediate first incremental build after publication (no manual warmup)
    r=timed([binp,'build'],root)
    res['steps']['first_incremental']=normalized(r)
    print(scale,label,'first_inc',round(r['wall_ms']),res['steps']['first_incremental']['built'],flush=True)
    time.sleep(2.5)
    res['steps']['settled_noop']=[]
    for _ in range(3):
        r=timed([binp,'build'],root)
        res['steps']['settled_noop'].append(normalized(r))
        print(scale,label,'noop',round(r['wall_ms']),res['steps']['settled_noop'][-1]['built'],flush=True)
        time.sleep(0.5)
    r=timed([binp,'status'],root)
    res['steps']['status']=normalized(r)
    print(scale,label,'status',round(r['wall_ms']),flush=True)
    # single dirty injected JSON page
    edit_records(root,[777],'Edited')
    r=timed([binp,'build'],root)
    res['steps']['dirty_one']=normalized(r)
    print(scale,label,'dirty1',round(r['wall_ms']),res['steps']['dirty_one']['built'],flush=True)
    # multiple dirty injected JSON pages (10)
    ids=list(range(1000,1010))
    edit_records(root,ids,'BatchEdited')
    r=timed([binp,'build'],root)
    res['steps']['dirty_ten']=normalized(r)
    print(scale,label,'dirty10',round(r['wall_ms']),res['steps']['dirty_ten']['built'],flush=True)
    # targeted rebuild of one clean page
    name=record_name(777)
    r=timed([binp,'build',name],root)
    res['steps']['targeted_rebuild']=normalized(r)
    print(scale,label,'targeted',round(r['wall_ms']),res['steps']['targeted_rebuild']['built'],flush=True)
    res['sizes_after']=sizes(root)
    shutil.rmtree(root)
    return res
def main():
    scales=[int(x) for x in sys.argv[1:] if x.isdigit()] or [10000,100000,1000000,2000000]
    out=BASE/'global_scale_results.json'
    allres={}
    if out.exists():
        try: allres=json.loads(out.read_text())
        except Exception: allres={}
    for scale in scales:
        pr=BASE/f'nhm-{scale}-pristine'
        if not pr.exists(): gen_pristine(scale)
        key=str(scale); allres.setdefault(key,{})
        for label,binp in (('base',BASE_BIN),('cand',CAND_BIN)):
            if label in allres[key]: continue
            allres[key][label]=measure(scale,label,binp)
            out.write_text(json.dumps(allres,indent=2)+'\n')
        print('WROTE',key,flush=True)
        shutil.rmtree(pr)
if __name__=='__main__': main()
