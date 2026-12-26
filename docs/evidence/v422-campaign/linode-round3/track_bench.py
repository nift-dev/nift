#!/usr/bin/env python3
"""Linode tracking-overlay certification benchmark (v4.21 vs v4.22)."""
import json, os, pathlib, resource, shutil, statistics, subprocess, sys, time

BASE = pathlib.Path('/root/v422r3')
BASE_BIN = str(BASE / 'nift-v421')
CAND_BIN = str(BASE / 'nift-v422')
DEFAULT_ENV = {'NIFT_INFO_PACK_THRESHOLD': '20000', 'NIFT_VM': '0'}
RESULTS = {}

def rusage_io():
    r = resource.getrusage(resource.RUSAGE_CHILDREN)
    return {'inblock': r.ru_inblock, 'oublock': r.ru_oublock}

def timed(args, cwd, env=None, timeout=7200):
    e = dict(os.environ); e.update(DEFAULT_ENV); e.update(env or {})
    tf = cwd / '.time.txt' if isinstance(cwd, pathlib.Path) else '/tmp/nift_time.txt'
    cmd = ['/usr/bin/time', '-f', 'NIFT_RSS_KB=%M', '-o', str(tf)] + list(args)
    io0 = rusage_io(); t0 = time.perf_counter()
    p = subprocess.run(cmd, cwd=cwd, env=e, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=timeout)
    wall = time.perf_counter() - t0
    io1 = rusage_io()
    rss = 0
    try:
        for line in pathlib.Path(tf).read_text().splitlines():
            if line.startswith('NIFT_RSS_KB='): rss = int(line.split('=')[1])
        pathlib.Path(tf).unlink()
    except Exception: pass
    return {'wall_ms': wall * 1000.0, 'rss_kib': rss,
            'inblock': io1['inblock'] - io0['inblock'],
            'oublock': io1['oublock'] - io0['oublock'],
            'rc': p.returncode, 'stdout': p.stdout.decode(errors='replace')[-1500:],
            'stderr': p.stderr.decode(errors='replace')[-1500:]}

def require(r, label):
    if r['rc'] != 0:
        raise RuntimeError(f'{label} failed rc={r["rc"]} stderr={r["stderr"][-800:]}')
    if r['stderr']:
        r['stderr_tail'] = r['stderr'][-400:]
    return r

def gen_project(root, n, deletables=1000):
    if root.exists(): shutil.rmtree(root)
    for d in ('.nift/public', 'templates', 'public'): (root / d).mkdir(parents=True, exist_ok=True)
    (root / '.nift/config.json').write_text(json.dumps({'config': {
        'content-dir': 'content/', 'content-ext': '.html', 'output-dir': 'public/',
        'output-ext': '.html', 'default-template': 'templates/template.html',
        'build-threads': 4, 'incremental-mode': 'modified', 'optional-content': True}}))
    (root / 'templates/template.html').write_text('<div class="p">$[page.title]|@content</div>\n')
    t0 = time.perf_counter()
    total = n + deletables
    with (root / '.nift/tracked.json').open('w') as f:
        f.write('{"tracked":[')
        first = True
        for base_i in range(0, total, 5000):
            parts = []
            for i in range(base_i, min(base_i + 5000, total)):
                if i < n: name, title = f'p/{i}', f'T{i}'
                else: name, title = f'd/{i-n}', f'D{i-n}'
                if not first: parts.append(',')
                first = False
                parts.append('{"name":"' + name + '","title":"' + title + '","template":"templates/template.html"}')
            f.write(''.join(parts))
        f.write(']}\n')
    print(f'generated {total} entries in {time.perf_counter()-t0:.2f}s', flush=True)

def project_copy(src, dst):
    if dst.exists(): shutil.rmtree(dst)
    subprocess.run(['cp', '-a', str(src), str(dst)], check=True)

def sizes(root):
    out = {}
    for rel in ('.nift/tracked.json', '.nift/public/tracked-cache.bin', '.nift/public/tracking-index.bin',
                '.nift/public/tracked-overlay.bin', '.nift/public/tracking-wal.bin',
                '.nift/public/sidecar-cache.bin', '.nift/public/page-cache.bin',
                '.nift/public/page-cache-delta.bin', '.nift/public/authoritative-metadata'):
        p = root / rel
        out[rel] = p.stat().st_size if p.exists() else 0
    return out

def overlay_info(root):
    p = root / '.nift/public/tracked-overlay.bin'
    if not p.exists(): return {'present': False, 'size': 0, 'ops': 0, 'final_count': 0}
    b = p.read_bytes()
    if len(b) < 144: return {'present': True, 'size': len(b), 'corrupt': True}
    import struct
    base_count, final_count, op_count = struct.unpack_from('<III', b, 40)
    return {'present': True, 'size': len(b), 'base_count': base_count, 'final_count': final_count, 'op_count': op_count}

def write_script(path, lines):
    path.write_text('\n'.join(lines) + '\n')

def add_batch_script(path, names, title_prefix='B'):
    lines = []
    for i, name in enumerate(names):
        lines.append(f'r{i} := track("{name}", "{title_prefix}{i}", "templates/template.html")')
    write_script(path, lines)

def mixed_script(path, adds, removes):
    lines = []
    for i, name in enumerate(adds):
        lines.append(f'r{i} := track("{name}", "M{i}", "templates/template.html")')
        if i < len(removes):
            lines.append(f'u{i} := untrack("{removes[i]}")')
    write_script(path, lines)

def tracked_titles_sample(root, tail=0):
    # Small/medium verification only; never called at huge scale.
    try:
        doc = json.loads((root / '.nift/tracked.json').read_text())
        return len(doc.get('tracked', []))
    except Exception:
        return -1

def bench_scale(n, opts):
    scale_root = BASE / f'track-{n}'
    print(f'=== scale {n} ===', flush=True)
    pristine = scale_root / 'pristine'
    gen_project(pristine, n, deletables=1000)
    roots = {}
    bins = {'base': BASE_BIN, 'cand': CAND_BIN}
    res = {'pages': n, 'init': {}, 'initial_sizes': {}, 'workloads': {}, 'notes': []}
    for label in ('base', 'cand'):
        root = scale_root / label
        project_copy(pristine, root)
        roots[label] = root
        print('init', label, flush=True)
        r = require(timed([bins[label], 'build', 'p/0'], root), f'init {label}')
        res['init'][label] = {k: r[k] for k in ('wall_ms', 'rss_kib', 'inblock', 'oublock')}
        res['initial_sizes'][label] = sizes(root)
        res['initial_overlay'] = res.get('initial_overlay', {})
        res['initial_overlay'][label] = overlay_info(root)
    if opts.get('full_build_cand', False):
        print('candidate full build for authoritative metadata', flush=True)
        fb = require(timed([bins['cand'], 'build', '--all'], roots['cand'], timeout=14400), 'candidate full build')
        res['candidate_full_build'] = {k: fb[k] for k in ('wall_ms', 'rss_kib', 'inblock', 'oublock')}
        res['candidate_full_sizes'] = sizes(roots['cand'])
        print('candidate full build', round(fb['wall_ms'], 1), 'ms', flush=True)

    def run_pair(name, fn, pair_order=('base', 'cand'), env=None, timeout=3600):
        samples = {'base': [], 'cand': []}
        for i in range(opts.get('repeats', 1)):
            order = pair_order if i % 2 == 0 else tuple(reversed(pair_order))
            for label in order:
                r = require(timed([bins[label]] + fn(label), roots[label], env=env, timeout=timeout), f'{name} {label}')
                samples[label].append({k: r[k] for k in ('wall_ms', 'rss_kib', 'inblock', 'oublock')})
                for k in ('stdout', 'stderr'):
                    if r.get(k): (samples[label][-1].setdefault('tail', []))
                    if r.get(k): samples[label][-1]['tail'].append(r[k][-300:])
        out = {}
        for label, vals in samples.items():
            out[label] = {
                'median_ms': statistics.median(v['wall_ms'] for v in vals),
                'min_ms': min(v['wall_ms'] for v in vals), 'max_ms': max(v['wall_ms'] for v in vals),
                'max_rss_kib': max(v['rss_kib'] for v in vals),
                'inblock': max(v['inblock'] for v in vals), 'oublock': max(v['oublock'] for v in vals),
                'samples': vals}
        res['workloads'][name] = out
        print(name, {l: round(out[l]['median_ms'], 2) for l in out}, flush=True)
        return out

    # Single track, immediate targeted publication, untrack (paired, repeated)
    def tmp_track_new(label):
        name = f'new/{os.getpid()}/{time.monotonic_ns()}'
        # store for follow-up via attribute
        tmp_track_new.name = name
        return ['track', name, 'New', 'templates/template.html']
    # Do explicit paired single cycle, ensuring build/untrack use the same name
    single = {'base': [], 'cand': []}
    for rep in range(opts.get('single_repeats', 3)):
        order = ('base', 'cand') if rep % 2 == 0 else ('cand', 'base')
        for label in order:
            name = f'new/s{rep}/{label}'
            r1 = require(timed([bins[label], 'track', name, 'New', 'templates/template.html'], roots[label], timeout=3600), f'single track {label}')
            r2 = require(timed([bins[label], 'build', name], roots[label], timeout=3600), f'single build {label}')
            r3 = require(timed([bins[label], 'untrack', name], roots[label], timeout=3600), f'single untrack {label}')
            single[label].append({
                'track': {k: r1[k] for k in ('wall_ms', 'rss_kib', 'inblock', 'oublock')},
                'build': {k: r2[k] for k in ('wall_ms', 'rss_kib', 'inblock', 'oublock')},
                'untrack': {k: r3[k] for k in ('wall_ms', 'rss_kib', 'inblock', 'oublock')}})
    res['workloads']['single_cycle'] = {l: {
        'track_median_ms': statistics.median(x['track']['wall_ms'] for x in v),
        'track_min_ms': min(x['track']['wall_ms'] for x in v),
        'track_max_ms': max(x['track']['wall_ms'] for x in v),
        'build_median_ms': statistics.median(x['build']['wall_ms'] for x in v),
        'untrack_median_ms': statistics.median(x['untrack']['wall_ms'] for x in v),
        'max_rss_kib': max(max(x['track']['rss_kib'], x['build']['rss_kib'], x['untrack']['rss_kib']) for x in v),
        'samples': v} for l, v in single.items()}
    print('single_cycle', {l: round(res['workloads']['single_cycle'][l]['track_median_ms'], 2) for l in single}, flush=True)

    # Warm steady-state candidate tracking/untracking after the first validated
    # mutation (the cold sample is the single_cycle measurement above).
    warm = []
    for wi in range(5):
        wname = f'warm/{n}/t{wi}'
        r1 = require(timed([bins['cand'], 'track', wname, 'Warm', 'templates/template.html'],
                           roots['cand'], timeout=3600), 'warm track')
        r2 = require(timed([bins['cand'], 'untrack', wname], roots['cand'], timeout=3600), 'warm untrack')
        warm.append({'track_ms': r1['wall_ms'], 'track_rss_kib': r1['rss_kib'],
                     'untrack_ms': r2['wall_ms'], 'untrack_rss_kib': r2['rss_kib']})
    res['workloads']['warm_tracking_candidate'] = {
        'track_median_ms': statistics.median(x['track_ms'] for x in warm),
        'track_min_ms': min(x['track_ms'] for x in warm),
        'track_max_ms': max(x['track_ms'] for x in warm),
        'untrack_median_ms': statistics.median(x['untrack_ms'] for x in warm),
        'untrack_min_ms': min(x['untrack_ms'] for x in warm),
        'untrack_max_ms': max(x['untrack_ms'] for x in warm),
        'samples': warm}
    print('warm_candidate', round(res['workloads']['warm_tracking_candidate']['track_median_ms'], 2),
          round(res['workloads']['warm_tracking_candidate']['untrack_median_ms'], 2), flush=True)

    # Batch delete from prefilled deletables: 10, 100, 1000 (single CLI mutation batch)
    del_sets = [('delete_10', [f'd/{i}' for i in range(0, 10)]),
                ('delete_100', [f'd/{i}' for i in range(10, 110)]),
                ('delete_1000', [f'd/{i}' for i in range(110, 1110)])]
    for wname, names in del_sets:
        if opts.get('skip_baseline', False) and wname == 'delete_1000':
            labels = ('cand',)
        else:
            labels = ('base', 'cand')
        out = {}
        for label in labels:
            r = require(timed([bins[label], 'untrack'] + names, roots[label], timeout=3600), f'{wname} {label}')
            out[label] = {k: r[k] for k in ('wall_ms', 'rss_kib', 'inblock', 'oublock')}
            out[label]['overlay_after'] = overlay_info(roots[label])
        res['workloads'][wname] = out
        print(wname, {l: round(out[l]['wall_ms'], 2) for l in out}, flush=True)

    # Batch adds via automation script in one process
    for k in opts.get('add_batches', (10, 100)):
        wname = f'add_{k}'
        names = [f'batch/{k}/a{i}' for i in range(k)]
        out = {}
        baseline_labels = opts.get('skip_baseline_adds', False) or (opts.get('skip_baseline', False) and k >= 100)
        for label in ('cand',) if baseline_labels else ('base', 'cand'):
            script = roots[label] / f'add_{k}.f'
            add_batch_script(script, names)
            r = require(timed([bins[label], script.name], roots[label], env={'NIFT_VM': '0'}, timeout=7200), f'{wname} {label}')
            entry = {kk: r[kk] for kk in ('wall_ms', 'rss_kib', 'inblock', 'oublock')}
            if r.get('stderr'): entry['stderr_tail'] = r['stderr'][-300:]
            # targeted build of last added page for complete publication
            bname = names[-1]
            rb = require(timed([bins[label], 'build', bname], roots[label], timeout=3600), f'{wname} build {label}')
            entry['targeted_build_ms'] = rb['wall_ms']
            entry['targeted_build_rss_kib'] = rb['rss_kib']
            entry['overlay_after'] = overlay_info(roots[label])
            out[label] = entry
        res['workloads'][wname] = out
        print(wname, {l: round(out[l]['wall_ms'], 2) for l in out}, flush=True)

    # Mixed add/remove batch via automation script (candidate; baseline smaller)
    mixed_adds = [f'mixed/a{i}' for i in range(50)]
    mixed_removes = [f'd/{i}' for i in range(200, 250)]
    out = {}
    for label in ('cand',) if opts.get('skip_baseline_mixed') else ('base', 'cand'):
        script = roots[label] / 'mixed.f'
        mixed_script(script, mixed_adds, mixed_removes)
        r = require(timed([bins[label], script.name], roots[label], env={'NIFT_VM': '0'}, timeout=7200), f'mixed {label}')
        entry = {kk: r[kk] for kk in ('wall_ms', 'rss_kib', 'inblock', 'oublock')}
        entry['overlay_after'] = overlay_info(roots[label])
        out[label] = entry
    res['workloads']['mixed_50'] = out
    print('mixed_50', {l: round(out[l]['wall_ms'], 2) for l in out}, flush=True)

    # Repeated editing sessions (10 cycles single track+untrack in one script? CLI cycles)
    cycles = opts.get('cycles', 5)
    out = {}
    for label in ('cand',) if opts.get('skip_baseline_cycles') else ('base', 'cand'):
        total = []
        for c in range(cycles):
            name = f'cycle/{c}'
            r1 = require(timed([bins[label], 'track', name, 'Cy', 'templates/template.html'], roots[label], timeout=3600), f'cycle track {label}')
            r2 = require(timed([bins[label], 'untrack', name], roots[label], timeout=3600), f'cycle untrack {label}')
            total.append(r1['wall_ms'] + r2['wall_ms'])
        out[label] = {'cycles': cycles, 'samples_ms': total, 'median_ms': statistics.median(total), 'total_ms': sum(total),
                      'overlay_after': overlay_info(roots[label])}
    res['workloads']['repeated_sessions'] = out
    print('repeated_sessions', {l: round(out[l]['median_ms'], 2) for l in out}, flush=True)

    # Compaction on the main candidate project using an env threshold just
    # above the current overlay op count so exactly one compaction is triggered.
    if opts.get('compaction', True):
        croot = roots['cand']
        current_overlay = overlay_info(croot)
        current_ops = current_overlay.get('op_count', 0) if current_overlay.get('present') else 0
        threshold = max(8, current_ops + 5)
        threshold = min(threshold, 500000)
        adds = max(2, threshold - current_ops + 2)
        names = [f'compact/{n}/a{i}' for i in range(adds)]
        script = croot / 'compact.f'
        add_batch_script(script, names)
        before = sizes(croot)
        r = require(timed([bins['cand'], script.name], croot,
                          env={'NIFT_TRACKING_OVERLAY_MAX_OPS': str(threshold), 'NIFT_VM': '0'},
                          timeout=7200), 'compaction script')
        after = sizes(croot)
        res['workloads']['compaction'] = {
            'ops_threshold': threshold, 'current_ops': current_ops, 'adds': adds,
            'wall_ms': r['wall_ms'], 'rss_kib': r['rss_kib'],
            'inblock': r['inblock'], 'oublock': r['oublock'],
            'sizes_before': before, 'sizes_after': after,
            'overlay_after': overlay_info(croot),
            'cache_rebuilt': (croot / '.nift/public/tracked-cache.bin').exists(),
            'index_rebuilt': (croot / '.nift/public/tracking-index.bin').exists(),
            'json_bytes': after['.nift/tracked.json']}
        print('compaction', round(r['wall_ms'], 2), flush=True)

    # Interrupted transaction recovery on the main candidate project.
    if opts.get('recovery', True):
        croot = roots['cand']
        rec = {}
        for ridx, point in enumerate(('after-wal', 'after-json', 'after-overlay')):
            name = f'crash/{n}/{point}'
            r = timed([bins['cand'], 'track', name, 'Crash', 'templates/template.html'], croot,
                      env={'NIFT_TEST_TRACKING_CRASH_AT': point, 'NIFT_TRACKING_OVERLAY_MAX_OPS': '500000'},
                      timeout=3600)
            probe = f'crash/{n}/probe{ridx}'
            rr = require(timed([bins['cand'], 'track', probe, 'Probe', 'templates/template.html'], croot,
                               env={'NIFT_TRACKING_OVERLAY_MAX_OPS': '500000'}, timeout=3600),
                         f'recovery probe {point}')
            entry = {'crash_rc': r['rc'], 'crash_wall_ms': r['wall_ms'],
                     'recover_rc': rr['rc'], 'recover_wall_ms': rr['wall_ms'], 'recover_rss_kib': rr['rss_kib'],
                     'wal_after': (croot / '.nift/public/tracking-wal.bin').exists(),
                     'overlay': overlay_info(croot)}
            rec[point] = entry
        res['workloads']['recovery'] = rec
        print('recovery', {p: round(v['recover_wall_ms'], 2) for p, v in rec.items()}, flush=True)

    # Final sizes and optional global no-op/status after all mutations (candidate+both)
    res['final_sizes'] = {l: sizes(roots[l]) for l in roots}
    res['final_overlay'] = {l: overlay_info(roots[l]) for l in roots}
    # status (full read) measurement
    st = {}
    for label in ('base', 'cand'):
        r = require(timed([bins[label], 'status'], roots[label], timeout=3600), f'status {label}')
        st[label] = {k: r[k] for k in ('wall_ms', 'rss_kib', 'inblock', 'oublock')}
    res['workloads']['status_after_mutations'] = st
    print('status', {l: round(st[l]['wall_ms'], 2) for l in st}, flush=True)
    # global build (only when opted for smaller scales)
    if opts.get('global_build', False):
        gb = {}
        for label in ('base', 'cand'):
            r = require(timed([bins[label], 'build'], roots[label], timeout=7200), f'global_after {label}')
            gb[label] = {k: r[k] for k in ('wall_ms', 'rss_kib', 'inblock', 'oublock')}
            gb[label]['stdout_tail'] = r['stdout'][-300:]
        res['workloads']['global_after_mutations'] = gb
        print('global_after', {l: round(gb[l]['wall_ms'], 2) for l in gb}, flush=True)

    RESULTS[f'track_{n}'] = res
    out_path = BASE / 'track_results.json'
    tmp = out_path.with_suffix('.tmp')
    tmp.write_text(json.dumps(RESULTS, indent=2) + '\n')
    tmp.replace(out_path)
    print(f'WROTE {out_path} scale={n}', flush=True)
    # cleanup working trees to save disk/inodes unless opted to keep
    if not opts.get('keep', False):
        import subprocess as _sp
        _sp.run(['rm', '-rf', str(scale_root)])

def main():
    global RESULTS
    if (BASE / 'track_results.json').exists():
        try: RESULTS = json.loads((BASE / 'track_results.json').read_text())
        except Exception: RESULTS = {}
    args = sys.argv[1:]
    scales = [int(a) for a in args if a.isdigit()]
    opts = {
        'repeats': 3, 'single_repeats': 3, 'cycles': 5,
        'add_batches': (10, 100, 1000) if (not scales or scales[0] <= 100000) else (10, 100),
    }
    flags = set(a for a in args if not a.isdigit())
    if 'heavy' in flags:
        opts.update({'add_batches': (10, 100, 1000), 'global_build': True})
    if 'light' in flags:
        opts.update({'skip_baseline': True, 'skip_baseline_mixed': True, 'skip_baseline_cycles': True})
    for n in scales:
        so = dict(opts)
        if n >= 1000000:
            so.setdefault('skip_baseline', True)
            so.setdefault('skip_baseline_adds', True)
            so.setdefault('skip_baseline_mixed', True)
            so.setdefault('skip_baseline_cycles', True)
            so['single_repeats'] = 2
            so['cycles'] = 3
            so['add_batches'] = (10, 100, 1000) if n <= 1000000 else (10, 100)
            so['compact_ops'] = 64 if n <= 1000000 else 32
        so['full_build_cand'] = n <= 3000000
        if n >= 3000000:
            so['single_repeats'] = 1
            so['cycles'] = 2
            so['add_batches'] = (10, 100)
            so['skip_baseline_mixed'] = True
            so['skip_baseline_cycles'] = True
            so['compaction'] = True
            so['recovery'] = True
        bench_scale(n, so)

if __name__ == '__main__':
    main()
