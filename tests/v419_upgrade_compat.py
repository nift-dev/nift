#!/usr/bin/env python3
"""v4.18 <-> v4.19 project metadata upgrade/downgrade compatibility.

Requires an official v4.18 binary (--baseline). Proves that downgrade never
silently keeps an outdated site: v4.18 rebuilds missing authoritative metadata,
and v4.19 reopens the resulting mixed/certified state correctly.
"""
import argparse, json, os, pathlib, shutil, subprocess, tempfile, time

ap = argparse.ArgumentParser()
ap.add_argument("--nift", required=True)
ap.add_argument("--baseline", required=True)
ap.add_argument("--threshold", default="8")
a = ap.parse_args()
NIFT = str(pathlib.Path(a.nift).resolve())
BASE = str(pathlib.Path(a.baseline).resolve())
ENV = dict(os.environ, NIFT_INFO_PACK_THRESHOLD=a.threshold)

def run(exe, root, *args, ok=True):
    p = subprocess.run([exe, *args], cwd=root, env=ENV, capture_output=True, text=True, timeout=90)
    if ok and p.returncode != 0:
        raise AssertionError(f"{pathlib.Path(exe).name} {' '.join(args)} failed rc={p.returncode}\n{p.stdout}\n{p.stderr}")
    if not ok and p.returncode == 0:
        raise AssertionError(f"{pathlib.Path(exe).name} {' '.join(args)} unexpectedly succeeded")
    return p

def write(root, rel, text):
    p = root / rel; p.parent.mkdir(parents=True, exist_ok=True); p.write_text(text)

def setup(root):
    (root/'.nift').mkdir(parents=True); (root/'content').mkdir(); (root/'templates').mkdir(); (root/'public').mkdir()
    write(root, '.nift/config.json', json.dumps({'config':{'content-dir':'content/','content-ext':'.html','output-dir':'public/','output-ext':'.html','default-template':'templates/template.html','build-threads':2,'incremental-mode':'modified'}}))
    write(root, 'templates/template.html', 'V:$[page.title]|@content')
    tr=[]
    for i in range(10):
        name=f'p/{i}'; tr.append({'name':name,'title':f'T{i}','template':'templates/template.html'}); write(root, f'content/{name}.html', f'body{i}\n')
    write(root, '.nift/tracked.json', json.dumps({'tracked':tr}))

def info_files(root):
    return sorted(str(p.relative_to(root)) for p in (root/'.nift').rglob('*.info.json'))

def marker(root): return root/'.nift/public/authoritative-metadata'
def cache(root): return root/'.nift/public/page-cache.bin'

def tree(root):
    return {p.relative_to(root/'public').as_posix(): p.read_bytes() for p in (root/'public').rglob('*') if p.is_file()}

with tempfile.TemporaryDirectory(prefix='nift-v419-upgrade-') as td:
    scratch = pathlib.Path(td)
    # Case 1: v4.18 project -> v4.19 normal use -> full conversion.
    root = scratch/'old-new'; root.mkdir(); setup(root)
    run(BASE, root, 'build', '--all')
    assert len(info_files(root)) == 10, info_files(root)
    before = tree(root)
    run(NIFT, root, 'build')
    assert tree(root) == before
    write(root, 'content/p/2.html', 'v419-edit\n'); time.sleep(0.02)
    out = run(NIFT, root, 'build').stdout
    assert 'built p/2' in out and 'v419-edit' in (root/'public/p/2.html').read_text(), out
    assert len(info_files(root)) == 10, info_files(root)
    run(NIFT, root, 'build', '--all')
    assert marker(root).exists() and cache(root).exists() and info_files(root) == [], (marker(root).exists(), info_files(root))
    assert 'v419-edit' in (root/'public/p/2.html').read_text()
    assert 'up to date' in run(NIFT, root, 'build').stdout
    print('PASS upgrade v4.18 -> v4.19 conversion')

    # Case 2: v4.19 authoritative project opened by v4.18. Missing .info.json
    # forces a rebuild (never a false up-to-date); outputs stay correct.
    root = scratch/'new-old'; root.mkdir(); setup(root)
    run(NIFT, root, 'build', '--all')
    assert marker(root).exists() and info_files(root) == []
    write(root, 'content/p/4.html', 'before-downgrade\n'); time.sleep(0.02)
    run(NIFT, root, 'build')
    run(BASE, root, 'build')
    assert len(info_files(root)) == 10, info_files(root)
    assert 'before-downgrade' in (root/'public/p/4.html').read_text()
    write(root, 'content/p/4.html', 'during-downgrade\n'); time.sleep(0.02)
    out = run(BASE, root, 'build').stdout
    assert 'during-downgrade' in (root/'public/p/4.html').read_text(), out
    # Reopen with v4.19; it must not report stale metadata after v4.18 edits.
    write(root, 'content/p/5.html', 'after-upgrade\n'); time.sleep(0.02)
    out = run(NIFT, root, 'build').stdout
    assert 'after-upgrade' in (root/'public/p/5.html').read_text(), out
    assert 'up to date' in run(NIFT, root, 'build').stdout
    print('PASS downgrade v4.19 -> v4.18 and reopen')

    # Case 3: mixed v4.18/v4.19 metadata after downgrade; clean oracle parity.
    run(NIFT, root, 'build', '--all')
    assert marker(root).exists() and info_files(root) == []
    run(BASE, root, 'build', '--all')
    assert len(info_files(root)) == 10, info_files(root)
    write(root, 'content/p/6.html', 'mixed-edit\n'); time.sleep(0.02)
    out = run(NIFT, root, 'build').stdout
    assert 'mixed-edit' in (root/'public/p/6.html').read_text(), out
    assert 'up to date' in run(NIFT, root, 'build').stdout
    fresh = scratch/'oracle'; shutil.copytree(root, fresh)
    for p in [fresh/'public', fresh/'.nift']:
        if p.exists(): shutil.rmtree(p)
    (fresh/'public').mkdir(); (fresh/'.nift').mkdir()
    for n in ('config.json','tracked.json'):
        shutil.copy2(root/'.nift'/n, fresh/'.nift'/n)
    run(NIFT, fresh, 'build', '--all')
    assert tree(root) == tree(fresh), 'mixed downgrade/upgrade oracle mismatch'
    print('PASS mixed downgrade/upgrade metadata parity')
print('PASS v4.19 upgrade/downgrade compatibility')
