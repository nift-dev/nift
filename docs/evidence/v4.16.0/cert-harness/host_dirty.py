#!/usr/bin/env python3
import hashlib, importlib.util, json, os, pathlib, re, shutil, statistics, subprocess, sys, time
CERT = pathlib.Path('/root/cert')
spec = importlib.util.spec_from_file_location('wsc', CERT/'website_scaling_campaign.py')
wsc = importlib.util.module_from_spec(spec); spec.loader.exec_module(wsc)
NIFT = '/root/cert/bin/nift-v4.16.0'
SIZES = [1000, 4000, 10000, 100000]
SAMPLES = 3
WORK = pathlib.Path('/root/work/dirty')
OUT = CERT/'results'/'dirty.json'

def sha256(path):
    h = hashlib.sha256()
    with open(path,'rb') as f:
        for b in iter(lambda: f.read(1<<20), b''): h.update(b)
    return h.hexdigest()

def timed(cmd, cwd, timeout=900):
    tf = '/tmp/cert-time.txt'
    if os.path.exists(tf): os.unlink(tf)
    t0 = time.perf_counter()
    p = subprocess.run(['/usr/bin/time','-v','-o',tf,*cmd], cwd=cwd, capture_output=True, text=True, timeout=timeout)
    wall = round(time.perf_counter()-t0, 6)
    text = open(tf, errors='replace').read() if os.path.exists(tf) else ''
    def field(pat, cast=float):
        m = re.search(pat, text)
        return cast(m.group(1)) if m else None
    return {'seconds': wall, 'exit_code': p.returncode,
            'user_seconds': field(r'User time \(seconds\):\s*([\d.]+)'),
            'system_seconds': field(r'System time \(seconds\):\s*([\d.]+)'),
            'peak_rss_kib': field(r'Maximum resident set size \(kbytes\):\s*(\d+)', int),
            'stderr_tail': p.stderr[-1000:]}

def manifests(fx):
    return {'output': fx.output_manifest(), 'metadata': fx.metadata_manifest()}

def dirty_content(root, fx, tag):
    stamp = time.time()
    ns = int(stamp * 1e9)
    payload = f'<!-- dirty-all-{tag} -->\n'.encode()
    for page in fx.pages:
        p = root/page['content']
        with open(p, 'ab') as f: f.write(payload)
        os.utime(p, ns=(ns, ns))

def dirty_templates(root, fx, tag):
    stamp = time.time(); ns = int(stamp*1e9)
    for fam in range(4):
        p = root/f'templates/family-{fam}.html'
        with open(p, 'a') as f: f.write(f'<!-- dirty-template-{tag} -->\n')
        os.utime(p, ns=(ns, ns))

def dirty_nested(root, fx, tag):
    stamp = time.time(); ns = int(stamp*1e9)
    p = root/'templates/partials/nested.html'
    with open(p, 'a') as f: f.write(f'<!-- dirty-nested-{tag} -->\n')
    os.utime(p, ns=(ns, ns))

def main():
    WORK.mkdir(parents=True, exist_ok=True)
    result = {'host': {'kernel': os.uname().release, 'cpus': os.cpu_count(),
                       'cpu': subprocess.check_output(['bash','-lc','lscpu | grep "Model name" | sed "s/.*: *//"'], text=True).strip(),
                       'loadavg': os.getloadavg()},
              'nift': NIFT, 'nift_sha256': sha256(NIFT), 'sizes': SIZES, 'samples': SAMPLES, 'results': {}}
    for n in SIZES:
        root = WORK/f'site-{n}'
        if root.exists(): shutil.rmtree(root)
        fx = wsc.Fixture(root, n, 'realistic')
        baseline = timed([NIFT,'build','--all'], root, timeout=1800)
        if baseline['exit_code'] != 0: raise SystemExit(f'baseline full failed {n}: {baseline}')
        noop = [timed([NIFT,'build'], root, timeout=1800) for _ in range(SAMPLES)]
        forced = [timed([NIFT,'build','--all'], root, timeout=1800) for _ in range(SAMPLES)]
        methods = {}
        for method, fn in [('content_all', dirty_content), ('template_all', dirty_templates), ('nested_all', dirty_nested)]:
            rows = []
            for s in range(SAMPLES):
                fn(root, fx, f'{method}-{s}')
                inc = timed([NIFT,'build'], root, timeout=1800)
                inc_man = manifests(fx)
                oracle = timed([NIFT,'build','--all'], root, timeout=1800)
                full_man = manifests(fx)
                eq = bool(oracle['exit_code'] == 0 and inc['exit_code'] == 0 and inc_man == full_man)
                rows.append({'sample': s+1, 'incremental': inc, 'oracle': oracle,
                             'equivalence': {'equal': eq, 'full_success': oracle['exit_code'] == 0,
                                             'incremental_output': inc_man['output'], 'forced_output': full_man['output'],
                                             'incremental_metadata': inc_man['metadata'], 'forced_metadata': full_man['metadata']}})
            methods[method] = rows
        med = lambda xs: statistics.median(xs)
        t_noop = med([x['seconds'] for x in noop if x['exit_code']==0])
        t_forced = med([x['seconds'] for x in forced if x['exit_code']==0])
        summary = {'noop_median': t_noop, 'forced_median': t_forced, 'methods': {}}
        for method, rows in methods.items():
            t_dirty = med([x['incremental']['seconds'] for x in rows if x['incremental']['exit_code']==0])
            denom = t_noop + t_forced
            summary['methods'][method] = {
                'dirty_median': t_dirty,
                'excess_seconds': round(t_dirty - denom, 6),
                'overhead_ratio': round(t_dirty / denom, 6),
                'equivalence_all': all(x['equivalence']['equal'] for x in rows),
                'full_success_all': all(x['equivalence']['full_success'] for x in rows),
                'samples': len(rows),
            }
        result['results'][str(n)] = {'baseline': baseline, 'noop': noop, 'forced': forced, 'methods': methods, 'summary': summary}
        OUT.write_text(json.dumps(result, indent=2)+'\n')
        print('=== dirty', n, json.dumps(summary), flush=True)
    print('DIRTY_DONE', flush=True)

if __name__ == '__main__': main()
