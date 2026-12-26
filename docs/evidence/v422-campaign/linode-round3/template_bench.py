#!/usr/bin/env python3
"""Linode template renderer comparison on NHM-shaped fixtures."""
import json, os, pathlib, shutil, subprocess, sys, time
import global_bench as gb

BASE = pathlib.Path('/root/v422r3')
BASE_BIN = str(BASE / 'nift-v421')
CAND_BIN = str(BASE / 'nift-v422')
SPACE = ' '

ADMITTED = '''<!doctype html><html><head><title>$[page.title]|$[page.name]</title></head><body>
$[p := "generated/data/routes/" + page.name + ".json"]$[d := inject(p)]
<h1>$[html_escape(d.heading)]</h1>
<p>$[d.cat] $[d.loc] $[d.country]</p>
@if(d.mc){<span>$[d.mc]</span>}
@for(m : d.media){<div>$[html_escape(m.t)]</div>}
@content
</body></html>
'''

def replace_template(root, text):
    p = root / 'templates/record.html'
    tmp = root / 'templates/.record.tmp'
    tmp.write_text(text)
    os.replace(tmp, p)

def tree_hash(root):
    # Deterministic aggregate of generated public files (exclude assets).
    import hashlib
    h = hashlib.sha256()
    pub = root / 'public'
    count = 0
    for p in sorted(pub.rglob('*')):
        if not p.is_file() or 'assets' in p.parts: continue
        h.update(str(p.relative_to(pub)).encode()); h.update(b'\0'); h.update(p.read_bytes())
        count += 1
    return count, h.hexdigest()

def main():
    scale = int(sys.argv[1]) if len(sys.argv) > 1 else 50000
    pristine = gb.gen_pristine(scale)
    rows = {}
    for label, binp in (('legacy', BASE_BIN), ('plans', CAND_BIN), ('vm', CAND_BIN)):
        root = BASE / f'tplbench-{scale}-{label}'
        if root.exists(): shutil.rmtree(root)
        gb.hardlink_project(pristine, root)
        replace_template(root, ADMITTED)
        args = [binp, 'build', '--all']
        env = {'NIFT_VM_TEMPLATES': '0' if label in ('legacy', 'plans') else 'fallback'}
        if label == 'vm':
            env['NIFT_TEMPLATE_STATS'] = str(BASE / f'tplstats-{scale}.jsonl')
        r = gb.require(gb.timed(args, root, env=env), f'{label} full')
        count, digest = tree_hash(root)
        rows[label] = {'wall_ms': r['wall_ms'], 'rss_kib': r['rss_kib'], 'files': count, 'digest': digest}
        print(label, rows[label], flush=True)
        shutil.rmtree(root)
    # Original NHM agent-shaped template admission/fallback coverage.
    root = BASE / f'tplbench-{scale}-agent'
    if root.exists(): shutil.rmtree(root)
    gb.hardlink_project(pristine, root)
    stats = BASE / f'tplstats-agent-{scale}.jsonl'
    if stats.exists(): stats.unlink()
    r = gb.require(gb.timed([CAND_BIN, 'build', '--all'], root,
                            env={'NIFT_VM_TEMPLATES': 'fallback', 'NIFT_TEMPLATE_STATS': str(stats)}), 'agent fallback')
    ev = [json.loads(l) for l in stats.read_text().splitlines() if l.strip()]
    fb = [e for e in ev if e.get('fallback')]
    ran = [e for e in ev if e.get('vm_executions', 0) > 0]
    from collections import Counter
    reasons = Counter(e['message'] for e in fb)
    agent = {'wall_ms': r['wall_ms'], 'rss_kib': r['rss_kib'], 'pages': len(ev),
             'vm_pages': len(ran), 'fallback_pages': len(fb),
             'reasons': dict(reasons.most_common(5))}
    shutil.rmtree(root)
    shutil.rmtree(pristine)
    out = {'scale': scale, 'admitted_template': rows, 'agent_template': agent}
    p = BASE / 'template_results.json'
    existing = {}
    if p.exists():
        try: existing = json.loads(p.read_text())
        except Exception: existing = {}
    existing[f'template_{scale}'] = out
    p.write_text(json.dumps(existing, indent=2) + '\n')
    print('WROTE', p, flush=True)

if __name__ == '__main__':
    main()
