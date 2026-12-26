#!/usr/bin/env python3
"""Interleaved ABBA regression certification on the round-4 Linode."""
import json, os, pathlib, re, shutil, statistics, subprocess, sys, time
import global_bench as gb

BASE = pathlib.Path('/root/v422r4')
BASE_BIN = str(BASE / 'nift-v421')
CAND_BIN = str(BASE / 'nift-v422')
RESULTS = {}
RECORD_DIR_REL = 'generated/data/routes/dataset/collection-specimens/resource/05ff2255-c38a-40c9-b657-4ccb55ab2feb/record'
PAGE_REL = 'dataset/collection-specimens/resource/05ff2255-c38a-40c9-b657-4ccb55ab2feb/record/777'

def built_count(stdout):
    m = re.search(r'(\d+) of (\d+) files built successfully', stdout)
    if m: return int(m.group(1))
    if 'up to date' in stdout: return 0
    m = re.search(r'(\d+) files? rebuilt successfully', stdout)
    if m: return int(m.group(1))
    m = re.search(r'(\d+) files? built successfully', stdout)
    if m: return int(m.group(1))
    return None

def atomic_write(path, text):
    tmp = path.with_suffix(path.suffix + '.tmpedit')
    tmp.write_text(text)
    os.replace(tmp, path)

def timed(args, cwd, env=None, timeout=14400):
    r = gb.timed(args, cwd, env=env, timeout=timeout)
    r['built'] = built_count(r['stdout'])
    return r

def main():
    scale = int(sys.argv[1]) if len(sys.argv) > 1 else 1000000
    pristine = gb.gen_pristine(scale)
    roots = {}
    bins = {'base': BASE_BIN, 'cand': CAND_BIN}
    for label in ('base', 'cand'):
        root = BASE / f'reg-{scale}-{label}'
        gb.hardlink_project(pristine, root)
        roots[label] = root
    res = {'pages': scale, 'full_builds': {'base': [], 'cand': []},
           'noop': {'base': [], 'cand': []}, 'single_edit': {'base': [], 'cand': []},
           'status': {'base': [], 'cand': []}, 'sizes': {}}
    # Full build ABBA (2 each = 4 dirty full builds).
    for rep in range(2):
        order = ('base', 'cand') if rep % 2 == 0 else ('cand', 'base')
        for label in order:
            print('full', scale, rep, label, flush=True)
            r = gb.require(timed([bins[label], 'build', '--all'], roots[label]), f'full {label}')
            res['full_builds'][label].append({k: r[k] for k in ('wall_ms', 'rss_kib')})
            print('  ->', round(r['wall_ms']), r['rss_kib'], flush=True)
    for label in ('base', 'cand'):
        res['sizes'][label] = gb.sizes(roots[label])
    time.sleep(2.5)
    # Warm validation/witness once.
    for label in ('base', 'cand'):
        gb.require(timed([bins[label], 'build'], roots[label]), f'warm {label}')
    # No-op ABBA, 5 each interleaved.
    for rep in range(5):
        order = ('base', 'cand') if rep % 2 == 0 else ('cand', 'base')
        for label in order:
            r = gb.require(timed([bins[label], 'build'], roots[label]), f'noop {label}')
            res['noop'][label].append({k: r[k] for k in ('wall_ms', 'rss_kib', 'built')})
    print('noop', {l: round(statistics.median(x['wall_ms'] for x in res['noop'][l]), 1) for l in ('base','cand')}, flush=True)
    # Single-page global incremental edit ABBA, 5 each.
    edit_text = {'base': None, 'cand': None}
    for label in ('base', 'cand'):
        p = roots[label] / RECORD_DIR_REL / '777.json'
        edit_text[label] = p.read_text()
    for rep in range(5):
        order = ('base', 'cand') if rep % 2 == 0 else ('cand', 'base')
        for label in order:
            p = roots[label] / RECORD_DIR_REL / '777.json'
            original = edit_text[label]
            text = original if rep % 2 == 0 else original.replace('"heading":"Genus species777 Author, 1900"', '"heading":"Edited 777"')
            atomic_write(p, text)
            r = gb.require(timed([bins[label], 'build'], roots[label]), f'edit {label}')
            res['single_edit'][label].append({k: r[k] for k in ('wall_ms', 'rss_kib', 'built')})
    print('edit', {l: round(statistics.median(x['wall_ms'] for x in res['single_edit'][l]), 1) for l in ('base','cand')}, flush=True)
    # Status ABBA 3 each.
    for rep in range(3):
        order = ('base', 'cand') if rep % 2 == 0 else ('cand', 'base')
        for label in order:
            r = gb.require(timed([bins[label], 'status'], roots[label]), f'status {label}')
            res['status'][label].append({k: r[k] for k in ('wall_ms', 'rss_kib')})
    # Tracking mutation integration on built 1M project: add/status/target/untrack.
    res['mutation'] = {}
    for label in ('base', 'cand'):
        binp, root = bins[label], roots[label]
        name = 'post/add/0'
        ctx = root / 'generated/data/routes' / (name + '.json')
        ctx.parent.mkdir(parents=True, exist_ok=True)
        if not ctx.exists():
            ctx.write_bytes((root / RECORD_DIR_REL / '777.json').read_bytes())
        tr = gb.require(timed([binp, 'track', name, 'Added', 'templates/record.html'], root), f'track {label}')
        st = gb.require(timed([binp, 'status'], root), f'status-after-track {label}')
        bt = gb.require(timed([binp, 'build', name], root), f'target-add {label}')
        ut = gb.require(timed([binp, 'untrack', name], root), f'untrack {label}')
        res['mutation'][label] = {
            'track': {k: tr[k] for k in ('wall_ms', 'rss_kib')},
            'status_after_track': {k: st[k] for k in ('wall_ms', 'rss_kib')},
            'targeted_build_added': {k: bt[k] for k in ('wall_ms', 'rss_kib', 'built')},
            'untrack': {k: ut[k] for k in ('wall_ms', 'rss_kib')},
        }
        print('mutation', label, {k: round(v['wall_ms'], 1) for k, v in res['mutation'][label].items()}, flush=True)
    out = BASE / 'regress_results.json'
    existing = {}
    if out.exists():
        try: existing = json.loads(out.read_text())
        except Exception: existing = {}
    existing[str(scale)] = res
    out.write_text(json.dumps(existing, indent=2) + '\n')
    print('WROTE', out, flush=True)
    for root in roots.values():
        subprocess.run(['rm', '-rf', str(root)])
    shutil.rmtree(pristine)

if __name__ == '__main__':
    main()
