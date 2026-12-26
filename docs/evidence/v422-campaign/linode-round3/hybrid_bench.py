#!/usr/bin/env python3
"""Linode hybrid reconciliation comparison: modified/hash/hybrid/hybrid-exp."""
import json, os, pathlib, re, shutil, statistics, subprocess, sys, time

BASE = pathlib.Path('/root/v422r3')
BASE_BIN = str(BASE / 'nift-v421')
CAND_BIN = str(BASE / 'nift-v422')
ENV = {'NIFT_INFO_PACK_THRESHOLD': '20000', 'NIFT_VM': '0'}
RESULTS = {}

def timed(args, cwd, env=None, timeout=7200):
    e = dict(os.environ); e.update(ENV); e.update(env or {})
    tf = cwd / '.time.txt'
    cmd = ['/usr/bin/time', '-f', 'NIFT_RSS_KB=%M', '-o', str(tf)] + list(args)
    t0 = time.perf_counter()
    p = subprocess.run(cmd, cwd=cwd, env=e, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=timeout)
    wall = (time.perf_counter() - t0) * 1000.0
    rss = 0
    try:
        for line in tf.read_text().splitlines():
            if line.startswith('NIFT_RSS_KB='): rss = int(line.split('=')[1])
        tf.unlink()
    except Exception: pass
    return {'wall_ms': wall, 'rss_kib': rss, 'rc': p.returncode,
            'stdout': p.stdout.decode(errors='replace'), 'stderr': p.stderr.decode(errors='replace')}

def require(r, label):
    if r['rc'] != 0:
        raise RuntimeError(f'{label} rc={r["rc"]} stderr={r["stderr"][-1000:]}')
    return r

def hybrid_stats(stderr):
    m = re.search(r'NIFT_HYBRID_STATS hashes=(\d+) bytes=(\d+) metadata-refreshes=(\d+) metadata-bytes=(\d+)', stderr)
    if not m: return None
    return {'hashes': int(m.group(1)), 'hash_bytes': int(m.group(2)),
            'metadata_refreshes': int(m.group(3)), 'metadata_bytes': int(m.group(4))}

def built_count(stdout):
    m = re.search(r'(\d+) of (\d+) files built successfully', stdout)
    if m: return int(m.group(1))
    m = re.search(r'(\d+) files rebuilt successfully', stdout)
    if m: return int(m.group(1))
    m = re.search(r'(\d+) files built successfully', stdout)
    if m: return int(m.group(1))
    if 'up to date' in stdout: return 0
    return None

def gen_project(root, n):
    if root.exists(): shutil.rmtree(root)
    for d in ('.nift/public', 'templates', 'public', 'content/p'): (root / d).mkdir(parents=True, exist_ok=True)
    (root / '.nift/config.json').write_text(json.dumps({'config': {
        'content-dir': 'content/', 'content-ext': '.html', 'output-dir': 'public/',
        'output-ext': '.html', 'default-template': 'templates/template.html',
        'build-threads': 4, 'incremental-mode': 'hybrid-exp'}}))
    (root / 'templates/template.html').write_text('T:$[page.title]|@content\n')
    tr = []
    for i in range(n):
        tr.append({'name': f'p/{i}', 'title': f'T{i}', 'template': 'templates/template.html'})
        (root / f'content/p/{i}.html').write_text(f'body{i}\n')
    (root / '.nift/tracked.json').write_text(json.dumps({'tracked': tr}, separators=(',', ':')))

def set_mode(root, mode):
    p = root / '.nift/config.json'
    cfg = json.loads(p.read_text()); cfg['config']['incremental-mode'] = mode
    p.write_text(json.dumps(cfg))

def info_times(root):
    result = {}
    base = root / '.nift/public'
    for p in base.rglob('*.info.json'):
        result[str(p.relative_to(base))] = p.stat().st_mtime_ns
    return result

def sizes(root):
    out = {}
    pub = root / '.nift/public'
    infos = list(pub.rglob('*.info.json'))
    out['info_files'] = len(infos)
    out['info_bytes'] = sum(p.stat().st_size for p in infos) if infos else 0
    for name in ('hybrid-refresh.bin', 'tracked-cache.bin', 'page-cache.bin'):
        p = pub / name
        out[name] = p.stat().st_size if p.exists() else 0
    return out

def parse_overlay_v2(root):
    p = root / '.nift/public/hybrid-refresh.bin'
    if not p.exists(): return None
    b = p.read_bytes()
    if not b.startswith(b'NIFTHYOV2'): return {'version': 1 if b.startswith(b'NIFTHYOV1') else 0, 'size': len(b)}
    import struct
    pos = 24; records = 0; deps = 0; tokens = 0; uniques = set(); names = set(); v1_est = 0
    while pos < len(b):
        kind = b[pos]
        if kind == 1:
            ln = struct.unpack_from('<H', b, pos + 1)[0]
            token = b[pos+3:pos+3+ln].decode('ascii', 'replace')
            uniques.add(token); tokens += 1; pos += 3 + ln
        elif kind == 2:
            nl, dc = struct.unpack_from('<II', b, pos + 1)
            name = b[pos+25:pos+25+nl].decode('utf-8', 'replace')
            names.add(name); records += 1; deps += dc
            v1_est += 56 + nl + (16 * dc + (dc - 1 if dc > 0 else 0)) + 8
            pos += 25 + nl + dc * 4 + 8
        else:
            return {'version': 2, 'corrupt_at': pos}
    return {'version': 2, 'size': len(b), 'records': records, 'dep_refs': deps,
            'unique_tokens': len(uniques), 'stamp_entries': tokens,
            'bytes_per_page': len(b) / max(1, records),
            'v1_equivalent_size': v1_est,
            'reduction_pct': (100.0 * (v1_est - len(b)) / v1_est) if v1_est else 0.0}

def copy_project(src, dst):
    if dst.exists(): shutil.rmtree(dst)
    subprocess.run(['cp', '-a', str(src), str(dst)], check=True)

def touch_tree(root):
    # Touch source and metadata with new timestamps (cross-machine relocation shape).
    for p in [root / 'templates/template.html', root / '.nift/tracked.json'] + list((root / 'content').rglob('*.html')):
        os.utime(p, None)

def run_mode(scale, mode, label, binp, relocate=False, corrupt=False, compact=False):
    root = BASE / f'hyb-{scale}-{mode}-{label}'
    if root.exists(): shutil.rmtree(root)
    shutil.copytree(BASE / f'hyb-{scale}-pristine', root)
    set_mode(root, mode)
    out = {'mode': mode, 'label': label}
    r = require(timed([binp, 'build', '--all'], root), 'full')
    out['full_build'] = {k: r[k] for k in ('wall_ms', 'rss_kib')}
    out['full_build']['built'] = built_count(r['stdout'])
    out['sizes_after_full'] = sizes(root)
    # Touch identical template then reconcile.
    times_before = info_times(root)
    os.utime(root / 'templates/template.html', None)
    time.sleep(0.02)
    r = require(timed([binp, 'build'], root, env={'NIFT_HYBRID_STATS': '1'}), 'touch')
    times_after = info_times(root)
    changed_info = sum(1 for k, v in times_after.items() if times_before.get(k) != v)
    out['touch'] = {k: r[k] for k in ('wall_ms', 'rss_kib')}
    out['touch'].update({'stats': hybrid_stats(r['stderr']), 'built': built_count(r['stdout']),
                         'info_files_rewritten': changed_info})
    out['sizes_after_touch'] = sizes(root)
    # No-op build.
    r = require(timed([binp, 'build'], root, env={'NIFT_HYBRID_STATS': '1'}), 'noop')
    out['noop'] = {k: r[k] for k in ('wall_ms', 'rss_kib')}
    out['noop'].update({'stats': hybrid_stats(r['stderr']), 'built': built_count(r['stdout'])})
    # Genuine single content edit.
    (root / 'content/p/1.html').write_text('edited1\n')
    r = require(timed([binp, 'build'], root, env={'NIFT_HYBRID_STATS': '1'}), 'edit')
    out['edit_one'] = {k: r[k] for k in ('wall_ms', 'rss_kib')}
    out['edit_one'].update({'stats': hybrid_stats(r['stderr']), 'built': built_count(r['stdout']),
                            'output': (root / 'public/p/1.html').read_text()})
    out['sizes_final'] = sizes(root)
    out['overlay'] = parse_overlay_v2(root)
    if relocate:
        dst = BASE / f'hyb-{scale}-{mode}-{label}-reloc'
        copy_project(root, dst)
        touch_tree(dst)
        before = {str(p.relative_to(dst/'public')): p.read_bytes() for p in (dst/'public').rglob('*') if p.is_file()}
        r = require(timed([binp, 'build'], dst, env={'NIFT_HYBRID_STATS': '1'}), 'relocate')
        after = {str(p.relative_to(dst/'public')): p.read_bytes() for p in (dst/'public').rglob('*') if p.is_file()}
        out['relocate'] = {k: r[k] for k in ('wall_ms', 'rss_kib')}
        out['relocate'].update({'stats': hybrid_stats(r['stderr']), 'built': built_count(r['stdout']),
                                'outputs_equal': before == after, 'overlay': parse_overlay_v2(dst)})
        r = require(timed([binp, 'build'], dst, env={'NIFT_HYBRID_STATS': '1'}), 'relocate-noop')
        out['relocate_noop'] = {k: r[k] for k in ('wall_ms', 'rss_kib')}
        out['relocate_noop'].update({'stats': hybrid_stats(r['stderr']), 'built': built_count(r['stdout'])})
        shutil.rmtree(dst)
    if corrupt and root.joinpath('.nift/public/hybrid-refresh.bin').exists():
        (root / '.nift/public/hybrid-refresh.bin').write_bytes(b'garbage')
        os.utime(root / 'templates/template.html', None); time.sleep(0.02)
        r = require(timed([binp, 'build'], root, env={'NIFT_HYBRID_STATS': '1'}), 'corrupt-refresh')
        out['corrupt_refresh'] = {k: r[k] for k in ('wall_ms', 'rss_kib')}
        out['corrupt_refresh'].update({'stats': hybrid_stats(r['stderr']), 'built': built_count(r['stdout']),
                                       'overlay_after': parse_overlay_v2(root)})
    if compact:
        os.utime(root / 'templates/template.html', None); time.sleep(0.02)
        r = require(timed([binp, 'build'], root, env={'NIFT_HYBRID_STATS': '1',
                                                       'NIFT_HYBRID_OVERLAY_MAX_BYTES': '4096'}), 'compact-refresh')
        out['compact_refresh'] = {k: r[k] for k in ('wall_ms', 'rss_kib')}
        out['compact_refresh'].update({'stats': hybrid_stats(r['stderr']), 'built': built_count(r['stdout']),
                                       'overlay_after': parse_overlay_v2(root)})
        r = require(timed([binp, 'build'], root, env={'NIFT_HYBRID_STATS': '1'}), 'compact-noop')
        out['compact_noop'] = {k: r[k] for k in ('wall_ms', 'rss_kib')}
        out['compact_noop'].update({'stats': hybrid_stats(r['stderr']), 'built': built_count(r['stdout'])})
    shutil.rmtree(root)
    return out

def main():
    global RESULTS
    if (BASE/'hybrid_results.json').exists():
        try: RESULTS = json.loads((BASE/'hybrid_results.json').read_text())
        except Exception: RESULTS = {}
    scales = [int(a) for a in sys.argv[1:] if a.isdigit()] or [10000, 100000]
    for scale in scales:
        pristine = BASE / f'hyb-{scale}-pristine'
        gen_project(pristine, scale)
        res = {'pages': scale, 'modes': {}}
        for mode in ('modified', 'hash', 'hybrid', 'hybrid-exp'):
            entry = {}
            for label, binp in (('base', BASE_BIN), ('cand', CAND_BIN)):
                if mode == 'hybrid-exp' and label == 'base': continue
                relocate = mode in ('hash', 'hybrid', 'hybrid-exp') and scale <= 100000
                corrupt = mode == 'hybrid-exp' and label == 'cand'
                compact = mode == 'hybrid-exp' and label == 'cand'
                entry[label] = run_mode(scale, mode, label, binp, relocate=relocate,
                                        corrupt=corrupt, compact=compact)
                print(f'{scale} {mode} {label} full={entry[label]["full_build"]["wall_ms"]:.0f}ms '
                      f'touch={entry[label]["touch"]["wall_ms"]:.0f}ms '
                      f'info_rewrite={entry[label]["touch"]["info_files_rewritten"]}', flush=True)
            res['modes'][mode] = entry
        shutil.rmtree(pristine)
        RESULTS[f'hybrid_{scale}'] = res
        p = BASE/'hybrid_results.json'; tmp = p.with_suffix('.tmp')
        tmp.write_text(json.dumps(RESULTS, indent=2)+'\n'); tmp.replace(p)
        print('WROTE', p, scale, flush=True)

if __name__ == '__main__':
    main()
