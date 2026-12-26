import json, os, pathlib, subprocess, time
BASE=pathlib.Path('/home/nick/Repositories/nift/v422-work/tmp/status7m')
BINS={'base':'/home/nick/Repositories/nift/v421-work/nift-v4.21.0-release','cand':'/home/nick/Repositories/nift/v422-work/nift/nift'}
ROOTS={'base':BASE/'r5base','cand':BASE/'r5cand'}
out={}
for label in ('base','cand'):
 b=BINS[label]; r=ROOTS[label]; env=dict(os.environ,NIFT_INFO_PACK_THRESHOLD='20000')
 def run(args):
  t=time.perf_counter(); p=subprocess.run(args,cwd=r,env=env,capture_output=True,text=True); return round((time.perf_counter()-t)*1000,2),p
 tr,trp=run([b,'track','post/r5/0','R5','templates/template.html'])
 st,stp=run([b,'status'])
 ur,urp=run([b,'untrack','post/r5/0'])
 st2,stp2=run([b,'status'])
 out[label]={'track_ms':tr,'status_after_track_ms':st,'untrack_ms':ur,'status_after_untrack_ms':st2,'track_rc':trp.returncode,'status_rc':stp.returncode,'status_head':stp.stdout[:200],'sizes':{k:(r/'.nift'/k).stat().st_size if (r/'.nift'/k).exists() else 0 for k in ['tracked.json','public/tracked-cache.bin','public/tracking-index.bin','public/tracked-overlay.bin']}}
 print(label,json.dumps(out[label]),flush=True)
(BASE/'../status7m_r5_results.json').write_text(json.dumps(out,indent=2)+'\n')
