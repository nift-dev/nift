#!/usr/bin/env python3
"""Verify automation-script batch add after lazy ScriptRenderHost opening."""
import json, os, pathlib, shutil, sys
import track_bench as tb

BASE = pathlib.Path('/root/v422r3')
CAND = str(BASE / 'nift-v422')

def main():
    scale = int(sys.argv[1]) if len(sys.argv) > 1 else 10000000
    root = BASE / f'lazyverify-{scale}'
    tb.gen_project(root, scale, deletables=0)
    init = tb.require(tb.timed([CAND, 'build', 'p/0'], root, timeout=3600), 'init')
    res = {'pages': scale, 'init': {k: init[k] for k in ('wall_ms', 'rss_kib')}, 'batches': {}}
    for k in (10, 100):
        names = [f'lazy/{k}/a{i}' for i in range(k)]
        script = root / f'add_{k}.f'
        tb.add_batch_script(script, names)
        r = tb.require(tb.timed([CAND, script.name], root, env={'NIFT_VM': '0'}, timeout=3600), f'add{k}')
        res['batches'][f'add_{k}'] = {kk: r[kk] for kk in ('wall_ms', 'rss_kib', 'inblock', 'oublock')}
        res['batches'][f'add_{k}']['overlay'] = tb.overlay_info(root)
        print('add', k, res['batches'][f'add_{k}'], flush=True)
    out = BASE / 'track_lazy_verify.json'
    existing = {}
    if out.exists():
        try: existing = json.loads(out.read_text())
        except Exception: existing = {}
    existing[str(scale)] = res
    out.write_text(json.dumps(existing, indent=2) + '\n')
    subprocess_run = __import__('subprocess').run
    subprocess_run(['rm', '-rf', str(root)])
    print('WROTE', out, flush=True)

if __name__ == '__main__':
    main()
