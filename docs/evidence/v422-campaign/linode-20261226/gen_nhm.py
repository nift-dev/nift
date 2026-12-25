#!/usr/bin/env python3
"""Generate synthetic faithful/agent-shaped Nift projects for controlled scaling experiments."""
from __future__ import annotations
import json, os, shutil, sys, time
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

REPOS = Path('/root/v422')

def write_contexts(root, mode, start, end, prefix_pkg, rid_res, path_style="long"):
    base = root / 'generated/data/routes'
    if path_style == 'long':
        d = base / 'dataset/collection-specimens/resource' / rid_res / 'record'
    else:
        d = base / 'specimens'
    d.mkdir(parents=True, exist_ok=True)
    lic = {'name':'CC0 1.0 Universal','uri':'https://creativecommons.org/publicdomain/zero/1.0/','code':'CC0-1.0'}
    media = [{'t':'Specimen image | Creator: Test | Category: Specimen | Licence: CC BY 4.0 | Rights holder: Trustees','l':'https://data.nhm.ac.uk/media/asset'}]
    for i in range(start, end):
        rid = str(i)
        name = (f'dataset/collection-specimens/resource/{rid_res}/record/{rid}' if path_style == 'long' else f'specimens/{rid}')
        sci = f'Genus species{i} Author, 1900'
        cat = f'NHMUK{i:010d}'
        occ = f'{i:08x}-1111-4222-8333-{i:012x}'
        base_ctx = {
            'f':'specimens','fl':'Specimen','id':name,'rid':rid,'url':'/'+name,'t':cat,
            'm':f'Specimen record · Botany · Natural History Museum, London: {sci} · Catalogue {cat}',
            'sci':sci,'cat':cat,'occ':occ,'loc':'Some locality, field station','country':'Kenya','coll':'BOT','dept':'Botany','ts':'Type','tf':'Poaceae','gen':'Genus','mat':'',
            'licence':lic,'src':f'https://data.nhm.ac.uk/dataset/collection-specimens/resource/{rid_res}/record/{rid}','mod':'2026-12-23T00:00:00+00:00','created':'2014-01-01T00:00:00+00:00',
            'media':media,'mc':1,'summary':'','heading':sci,
        }
        if mode == 'faithful':
            groups=[]
            groups.append(['Classification',[['Scientific name',sci],['Author','Author, 1900'],['Kingdom','Plantae'],['Phylum','Tracheophyta'],['Class','Liliopsida'],['Order','Poales'],['Family','Poaceae'],['Genus','Genus'],['Species',f'species{i}']]])
            groups.append(['Location',[['Label locality','Some locality, field station'],['Locality','Some locality'],['State province','Rift Valley'],['Country','Kenya'],['Continent','Africa'],['Decimal latitude','-1.2345'],['Decimal longitude','36.7890'],['Coordinate uncertainty','100m']]])
            groups.append(['Collection event',[['Recorded by','Collector Name'],['Record number',str(i)],['Year','1900'],['Month','5'],['Day','12'],['Habitat','Grassland'],['Sampling protocol','Hand collected']]])
            groups.append(['Identification',[['Identified by','Determiner Name'],['Date identified','1901-01-01'],['Type status','Type']]])
            groups.append(['Specimen',[['Catalogue number',cat],['Collection code','BOT'],['Sub department','Botany'],['Other catalog numbers',f'NHMUK:ecatalogue:{rid}'],['Kind of object','sheet'],['Preparations','Pressed'],['Preservative','Dry'],['Collection kind','Herbarium']]])
            groups.append(['Record',[['Record ID',rid],['Occurrence ID',occ],['Modified','2026-12-23T00:00:00+00:00'],['Created','2014-01-01T00:00:00+00:00'],['Institution code','NHMUK'],['Basis of record','PreservedSpecimen'],['Occurrence status','present'],['Associated media count','1']]])
            groups.append(['Other fields',[['Catalogue description','A synthetic specimen record used for controlled Nift metadata profiling with realistic field volume and labels'],['Plant description','Detailed botanical description text repeated for realistic context size'],['Donor name','Test Donor'],['District','Test District']]])
            base_ctx['sections']=[[g[0], '\n'.join(f'{r[0]}: {r[1]}' for r in g[1])] for g in groups]
        else:
            x='\n\n'.join([
                'Classification\nScientific name: '+sci+'\nAuthor: Author, 1900\nKingdom: Plantae\nPhylum: Tracheophyta\nClass: Liliopsida\nOrder: Poales\nFamily: Poaceae\nGenus: Genus\nSpecies: '+f'species{i}',
                'Location\nLabel locality: Some locality, field station\nLocality: Some locality\nState province: Rift Valley\nCountry: Kenya\nContinent: Africa\nDecimal latitude: -1.2345\nDecimal longitude: 36.7890\nCoordinate uncertainty: 100m',
                'Collection event\nRecorded by: Collector Name\nRecord number: '+str(i)+'\nYear: 1900\nMonth: 5\nDay: 12\nHabitat: Grassland\nSampling protocol: Hand collected',
                'Identification\nIdentified by: Determiner Name\nDate identified: 1901-01-01\nType status: Type',
                'Specimen\nCatalogue number: '+cat+'\nCollection code: BOT\nSub department: Botany\nOther catalog numbers: NHMUK:ecatalogue:'+rid+'\nKind of object: sheet\nPreparations: Pressed\nPreservative: Dry\nCollection kind: Herbarium',
                'Record\nRecord ID: '+rid+'\nOccurrence ID: '+occ+'\nModified: 2026-12-23T00:00:00+00:00\nCreated: 2014-01-01T00:00:00+00:00\nInstitution code: NHMUK\nBasis of record: PreservedSpecimen\nOccurrence status: present\nAssociated media count: 1',
                'Other fields\nCatalogue description: A synthetic specimen record used for controlled Nift metadata profiling with realistic field volume and labels\nPlant description: Detailed botanical description text repeated for realistic context size\nDonor name: Test Donor\nDistrict: Test District',
            ])
            base_ctx['x']=x
        (d / f'{rid}.json').write_text(json.dumps(base_ctx, separators=(',',':'), ensure_ascii=False))

def make(root, mode, n, rid_res='05ff2255-c38a-40c9-b657-4ccb55ab2feb', path_style="long"):
    import multiprocessing as mp
    if root.exists(): shutil.rmtree(root)
    (root/'.nift').mkdir(parents=True); (root/'public/assets').mkdir(parents=True)
    (root/'generated/data/routes').mkdir(parents=True)
    repo = REPOS / 'nhm-src'
    shutil.copytree(repo/'templates', root/'templates')
    shutil.copytree(repo/'public/assets', root/'public/assets', dirs_exist_ok=True)
    cfg = {"config":{"content-dir":"content/","content-ext":".html","output-dir":"public/","output-ext":".html","default-template":("templates/record_specimen.html" if mode=='faithful' else "templates/record.html"),"build-threads":4,"incremental-mode":"modified","optional-content":True,"minify-exts":[]}}
    (root/'.nift/config.json').write_text(json.dumps(cfg,indent=2)+'\n')
    t0=time.time(); workers=max(1, min(16, os.cpu_count()//2))
    step=max(1,n//workers)
    ranges=[(i,min(n,i+step)) for i in range(0,n,step)]
    with ProcessPoolExecutor(max_workers=workers) as ex:
        list(ex.map(_ctx_range, [(str(root),mode,a,b,rid_res,path_style) for a,b in ranges]))
    print('contexts',mode,n,'in',round(time.time()-t0,1),'s',flush=True)
    tp = root/'.nift/tracked.json'
    tmpl = 'templates/record_specimen.html' if mode=='faithful' else 'templates/record.html'
    with tp.open('w') as f:
        f.write('{"tracked":[\n')
        for i in range(n):
            rid=str(i)
            name = (f'dataset/collection-specimens/resource/{rid_res}/record/{rid}' if path_style=='long' else f'specimens/{rid}')
            f.write(json.dumps({'name':name,'title':'','template':tmpl}, separators=(',',':')))
            if i<n-1: f.write(',\n')
        f.write('\n]}\n')
    print('tracked written',flush=True)

def _ctx_range(args):
    root,mode,a,b,rid_res,path_style = args
    write_contexts(Path(root), mode, a, b, None, rid_res, path_style)
    return b-a

if __name__=='__main__':
    mode=sys.argv[1]; n=int(sys.argv[2]); root=Path(sys.argv[3]); style=sys.argv[4] if len(sys.argv)>4 else 'long'
    make(root, mode, n, path_style=style)
