#!/usr/bin/env python3
import json, pathlib, shutil, sys
MODE=sys.argv[1]; N=int(sys.argv[2]); ROOT=pathlib.Path(sys.argv[3]); REPO=pathlib.Path('/home/nick/Repositories/nift')/('museumsvic-agent' if MODE=='agent' else 'museumsvic')
if ROOT.exists(): shutil.rmtree(ROOT)
for d in ('.nift','templates','public','content','generated/data/routes'): (ROOT/d).mkdir(parents=True,exist_ok=True)
shutil.copytree(REPO/'templates',ROOT/'templates',dirs_exist_ok=True)
if (REPO/'public/assets').exists(): shutil.copytree(REPO/'public/assets',ROOT/'public/assets',dirs_exist_ok=True)
tpl='templates/record.html' if MODE=='agent' else 'templates/record_item.html'
(ROOT/'.nift/config.json').write_text(json.dumps({'config':{'content-dir':'content/','content-ext':'.html','output-dir':'public/','output-ext':'.html','default-template':tpl,'build-threads':4,'incremental-mode':'modified','optional-content':True,'minify-exts':[]}}))
base=ROOT/'generated/data/routes'; tracked=[]
for i in range(N):
    name=f'r/{i%100:02d}/{i:06d}'; tracked.append({'name':name,'title':f'Title {i}','template':tpl})
    p=base/name; p=p.with_suffix('.json'); p.parent.mkdir(parents=True,exist_ok=True)
    ctx={'t':f'Title {i}','th':f'<em>Title</em> {i}','title_html':f'<em>Title</em> {i}','m':f'Meta description {i}','url':f'/{name}','num':f'MV{i:06d}','f':'items','fl':'Item','rid':f'RID{i}','x':f'Facts {i} '*40,'facts':f'Facts {i} '*40,'bh':f'<p>Body {i}</p>','content_html':f'<p>Body {i}</p>','hb':True,'hm':True,'hr':True,'hln':True,'hlu':True,'mc':2,'media':[['Media '+str(i),'https://example.org/media/'+str(i)]],'mr':[['Registration',f'X{i}'],['Collection','History & Technology']],'rel':[['Related item '+str(i),f'/{name}']],'related':[['Related item '+str(i),f'/{name}']],'ln':'CC0','lu':'https://creativecommons.org/publicdomain/zero/1.0/','licence':{'name':'CC0','uri':'https://creativecommons.org/publicdomain/zero/1.0/','code':'CC0'},'mod':'2026-01-01','disc':'Discipline','reg':f'REG{i}','cat':f'CAT{i}','summary':'Summary text','physical':'Physical description','inscription':'Inscription text','significance':'Significance text','isd_content':'Description of content','fast_fact':'Fast fact','general_description':'General description','biology':'Biology','habitat':'Habitat','distribution':'Distribution','hazards':'Hazards','species':'Species name','scientific_name':'Scientific name','scientific_group':'Group','animal_type':'Animal','animal_sub_type':'Sub','endemicity':'Endemic','year_written':'2026','types':['Article','Report'],'content_summary':'Content summary'}
    p.write_text(json.dumps(ctx,separators=(',',':')))
(ROOT/'.nift/tracked.json').write_text(json.dumps({'tracked':tracked},separators=(',',':')))
print('generated',MODE,N)
