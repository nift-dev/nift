#!/usr/bin/env python3
import json, os, pathlib, re, shutil, statistics, subprocess, sys, time
import global_bench as gb
from regress_bench import BASE, BASE_BIN, CAND_BIN, RECORD_DIR_REL, atomic_write, built_count, timed
scale=1000000
roots={'base':BASE/'reg-1000000-base','cand':BASE/'reg-1000000-cand'}
bins={'base':BASE_BIN,'cand':CAND_BIN}
for label in ('base','cand'):
    root=roots[label]; binp=bins[label]
    subprocess.run([binp,'untrack','post/add/0'],cwd=root,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
    shutil.rmtree(root/'generated/data/routes/post/add',ignore_errors=True)
    shutil.rmtree(root/'content/post/add',ignore_errors=True)
    shutil.rmtree(root/'public/post/add',ignore_errors=True)
res={'pages':scale,'full_builds':{'base':[{'wall_ms':243692,'rss_kib':1206252},{'wall_ms':304060,'rss_kib':1122944}],'cand':[{'wall_ms':294966,'rss_kib':1206344},{'wall_ms':296343,'rss_kib':1125868}]},
     'noop':{'base':[],'cand':[]},'single_edit':{'base':[],'cand':[]},'status':{'base':[],'cand':[]},'sizes':{}}
for label in ('base','cand'):
    res['sizes'][label]=gb.sizes(roots[label])
# No-op ABBA 5 each on current built trees (dirty after previous run; first build settles if needed)
for label in ('base','cand'):
    gb.require(timed([bins[label],'build'],roots[label]),f'settle {label}')
for rep in range(5):
    order=('base','cand') if rep%2==0 else ('cand','base')
    for label in order:
        r=gb.require(timed([bins[label],'build'],roots[label]),f'noop {label}')
        res['noop'][label].append({k:r[k] for k in ('wall_ms','rss_kib')}|{'built':built_count(r['stdout'])})
print('noop',{l:round(statistics.median(x['wall_ms'] for x in res['noop'][l]),1) for l in ('base','cand')},flush=True)
# Single edit ABBA 5 each
edit_text={label:(roots[label]/RECORD_DIR_REL/'777.json').read_text() for label in ('base','cand')}
for rep in range(5):
    order=('base','cand') if rep%2==0 else ('cand','base')
    for label in order:
        p=roots[label]/RECORD_DIR_REL/'777.json'; original=edit_text[label]
        text=original if rep%2==0 else original.replace('"heading":"Genus species777 Author, 1900"','"heading":"Edited 777"')
        atomic_write(p,text)
        r=gb.require(timed([bins[label],'build'],roots[label]),f'edit {label}')
        res['single_edit'][label].append({k:r[k] for k in ('wall_ms','rss_kib')}|{'built':built_count(r['stdout'])})
print('edit',{l:round(statistics.median(x['wall_ms'] for x in res['single_edit'][l]),1) for l in ('base','cand')},flush=True)
# Status ABBA 3 each
for rep in range(3):
    order=('base','cand') if rep%2==0 else ('cand','base')
    for label in order:
        r=gb.require(timed([bins[label],'status'],roots[label]),f'status {label}')
        res['status'][label].append({k:r[k] for k in ('wall_ms','rss_kib')})
print('status',{l:round(statistics.median(x['wall_ms'] for x in res['status'][l]),1) for l in ('base','cand')},flush=True)
# Mutation integration
res['mutation']={}
for label in ('base','cand'):
    binp,root=bins[label],roots[label]
    name='post/add/0'
    ctx=root/'generated/data/routes'/(name+'.json'); ctx.parent.mkdir(parents=True,exist_ok=True)
    ctx.write_bytes((root/RECORD_DIR_REL/'777.json').read_bytes())
    tr=gb.require(timed([binp,'track',name,'Added','templates/record.html'],root),f'track {label}')
    st=gb.require(timed([binp,'status'],root),f'status-after-track {label}')
    bt=gb.require(timed([binp,'build',name],root),f'target-add {label}')
    ut=gb.require(timed([binp,'untrack',name],root),f'untrack {label}')
    res['mutation'][label]={
      'track':{k:tr[k] for k in ('wall_ms','rss_kib')},
      'status_after_track':{k:st[k] for k in ('wall_ms','rss_kib')},
      'targeted_build_added':{k:bt[k] for k in ('wall_ms','rss_kib')}|{'built':built_count(bt['stdout'])},
      'untrack':{k:ut[k] for k in ('wall_ms','rss_kib')},
    }
    print('mutation',label,{k:round(v['wall_ms'],1) for k,v in res['mutation'][label].items()},flush=True)
out=BASE/'regress_results.json'
existing={}
if out.exists():
    try: existing=json.loads(out.read_text())
    except Exception: existing={}
existing[str(scale)]=res
out.write_text(json.dumps(existing,indent=2)+'\n')
print('WROTE',out,flush=True)
