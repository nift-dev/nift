#!/usr/bin/env python3
import json, os, pathlib, shutil, statistics, subprocess, sys, time
import global_scale as gs
BASE=gs.BASE; N=100000; NAME='dataset/collection-specimens/resource/05ff2255-c38a-40c9-b657-4ccb55ab2feb/record/'
BINS=[('v4.20',str(BASE/'nift-v420')),('v4.21',gs.BASE_BIN),('v4.22',str(BASE/'nift-v422-vm'))]
def timed(args,cwd):
 r=gs.timed(args,cwd)
 return r
pr=gs.gen_pristine(N); out={}
for label,b in BINS:
 root=BASE/f'tc-{label}'; gs.hardlink_project(pr,root)
 env={'NIFT_INFO_PACK_THRESHOLD':'20000','NIFT_VM':'0'}
 r=gs.timed([b,'build','--all'],root,env=env)
 vals=[]; sts=[]
 for i in range(5):
  rr=gs.timed([b,'build',NAME+str(i)],root,env=env); vals.append(round(rr['wall_ms'],2))
 for i in range(2):
  rr=gs.timed([b,'status'],root,env=env); sts.append(round(rr['wall_ms'],2))
 out[label]={'full_ms':round(r['wall_ms'],2),'full_rss_kib':r['rss_kib'],'targeted_ms':vals,'targeted_median_ms':round(statistics.median(vals),2),'targeted_min_ms':min(vals),'status_ms':sts,'status_median_ms':round(statistics.median(sts),2)}
 print(label,out[label],flush=True); shutil.rmtree(root)
(BASE/'targeted_compare_results.json').write_text(json.dumps(out,indent=2)+'\n')
shutil.rmtree(pr)
