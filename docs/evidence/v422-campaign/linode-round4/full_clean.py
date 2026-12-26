#!/usr/bin/env python3
import json, pathlib, time, subprocess, os, re
import global_bench as gb
BASE=pathlib.Path('/root/v422r4')
pr=BASE/'nhm-1000000-pristine'
roots={'cand':BASE/'fc-cand','base':BASE/'fc-base'}
bins={'cand':str(BASE/'nift-v422-final'),'base':gb.BASE_BIN}
for label in ('cand','base'):
    gb.hardlink_project(pr, roots[label])
res={}
for label in ('cand','base'):
    subprocess.run(['sync'],check=False); time.sleep(30)
    r=gb.require(gb.timed([bins[label],'build','--all'],roots[label]),f'full {label}')
    res[label]={'wall_ms':r['wall_ms'],'rss_kib':r['rss_kib']}
    print(label,round(r['wall_ms']),r['rss_kib'],flush=True)
(BASE/'full_clean_results.json').write_text(json.dumps(res,indent=2)+'\n')
for root in roots.values(): subprocess.run(['rm','-rf',str(root)])
