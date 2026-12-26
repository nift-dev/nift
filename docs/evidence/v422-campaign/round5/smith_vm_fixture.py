#!/usr/bin/env python3
import json, os, pathlib, shutil, sys, subprocess, time, hashlib
MODE=sys.argv[1]; N=int(sys.argv[2]); ROOT=pathlib.Path(sys.argv[3]); REPO=pathlib.Path('/home/nick/Repositories/nift/nift-experiments')/('smithsonian-agent' if MODE=='agent' else 'smithsonian')
NIFT='/home/nick/Repositories/nift/v422-work/nift/nift'
if ROOT.exists(): shutil.rmtree(ROOT)
for d in ('.nift','templates','public','content','generated/data/routes'): (ROOT/d).mkdir(parents=True,exist_ok=True)
shutil.copytree(REPO/'templates',ROOT/'templates',dirs_exist_ok=True)
if (REPO/'public/assets').exists(): shutil.copytree(REPO/'public/assets',ROOT/'public/assets',dirs_exist_ok=True)
tpl='templates/record.html' if MODE=='agent' else 'templates/record_edanmdm.html'
(ROOT/'.nift/config.json').write_text(json.dumps({'config':{'content-dir':'content/','content-ext':'.html','output-dir':'public/','output-ext':'.html','default-template':tpl,'build-threads':4,'incremental-mode':'modified','optional-content':True,'minify-exts':[]}}))
base=ROOT/'generated/data/routes'
tracked=[]; events=[]
for i in range(N):
    name=f'r/{i%100:02d}/{i:06d}'
    tracked.append({'name':name,'title':f'Title {i}','template':tpl})
    p=base/name; p=p.with_suffix('.json'); p.parent.mkdir(parents=True,exist_ok=True)
    media=[{'t':f'Media {i} item with metadata','a':'CC0','x':f'Media facts {i} '*20},{'t':'Second media item','a':'CC0','x':'Facts'}]
    ctx={'t':f'Title {i}','rid':f'ID{i:06d}','u':'UNIT','un':'Unit Name','tyl':'Specimen','ds':'Source data','acc':'CC0','mod':'2026-01-01','guid':f'guid-{i}','src':'https://example.org/record','edan':f'https://edan.example/{i}','url':f'/{name}','name':name,'unit_url':'/unit','heading':f'Heading {i}','m':f'Meta line {i}','x':f'Fact text {i} '*100,'ty':'edanmdm','mc':2,'media':media,'sets':['Set A','Set B'],'lic':{'name':'CC0','uri':'https://creativecommons.org/publicdomain/zero/1.0/'},'collections':['Set A'],'object_types':['Specimen'],'types':['Specimen'],'sources':['Source'],'top_units':['Unit'],'units':['Unit'],'unit_count':1,'total':1,'count':1,'code':'BOT','places':['Kenya'],'topics':['Taxonomy'],'unit':{'name':'Unit','slug':'unit'},'unit_name':'Unit Name','unit_slug':'unit','sections':[[f'Section {j}',f'Value {j} '*30] for j in range(4)],'objtype_count':1}
    p.write_text(json.dumps(ctx,separators=(',',':')))
(ROOT/'.nift/tracked.json').write_text(json.dumps({'tracked':tracked},separators=(',',':')))
print('generated',MODE,N)
