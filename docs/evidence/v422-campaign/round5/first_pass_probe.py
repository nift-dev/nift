#!/usr/bin/env python3
import json, pathlib, subprocess, time, shutil, re
import global_scale as gs
BASE=gs.BASE; BIN=gs.CAND_BIN
def mem():
    try:
        t=pathlib.Path('/proc/meminfo').read_text()
        out={}
        for k in ('MemFree','MemAvailable','Dirty','Writeback','Cached'):
            m=re.search(r'^'+k+r':\s+(\d+)',t,re.M); out[k]=int(m.group(1)) if m else None
        return out
    except Exception: return {}
res={'pages':2000000,'steps':{}}
pr=gs.gen_pristine(2000000)
root=BASE/'fp-2m-cand'; gs.hardlink_project(pr,root)
r=gs.timed([BIN,'build','--all'],root)
res['steps']['full']={'wall_ms':r['wall_ms'],'rss_kib':r['rss_kib'],'built':gs.built_count(r),'mem_after':mem()}
print('full',round(r['wall_ms']),res['steps']['full']['built'],res['steps']['full']['mem_after'],flush=True)
subprocess.run(['sync'],check=False); time.sleep(1)
res['steps']['after_sync_mem']=mem(); print('after_sync',res['steps']['after_sync_mem'],flush=True)
r=gs.timed([BIN,'build'],root)
res['steps']['first_after_sync']={'wall_ms':r['wall_ms'],'user_ms':r['user_ms'],'sys_ms':r['sys_ms'],'rss_kib':r['rss_kib'],'built':gs.built_count(r),'mem_after':mem()}
print('first_after_sync',round(r['wall_ms']),res['steps']['first_after_sync']['built'],res['steps']['first_after_sync']['mem_after'],flush=True)
time.sleep(2.5)
r=gs.timed([BIN,'build'],root)
res['steps']['second_after_sync']={'wall_ms':r['wall_ms'],'user_ms':r['user_ms'],'sys_ms':r['sys_ms'],'rss_kib':r['rss_kib'],'built':gs.built_count(r),'mem_after':mem()}
print('second_after_sync',round(r['wall_ms']),res['steps']['second_after_sync']['built'],res['steps']['second_after_sync']['mem_after'],flush=True)
time.sleep(30)
r=gs.timed([BIN,'build'],root)
res['steps']['third_after_wait30']={'wall_ms':r['wall_ms'],'user_ms':r['user_ms'],'sys_ms':r['sys_ms'],'rss_kib':r['rss_kib'],'built':gs.built_count(r),'mem_after':mem()}
print('third_after_wait30',round(r['wall_ms']),res['steps']['third_after_wait30']['built'],res['steps']['third_after_wait30']['mem_after'],flush=True)
(BASE/'first_pass_probe_results.json').write_text(json.dumps(res,indent=2)+'\n')
shutil.rmtree(root); shutil.rmtree(pr)
