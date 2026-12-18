#!/usr/bin/env python3
import hashlib, importlib.util, json, os, pathlib, re, shutil, statistics, subprocess, sys, time
CERT = pathlib.Path('/root/cert')
spec = importlib.util.spec_from_file_location('wsc', CERT/'website_scaling_campaign.py')
wsc = importlib.util.module_from_spec(spec); spec.loader.exec_module(wsc)
BINS = {
    'v412': '/root/cert/bin/nift-v4.12.0',
    'v415': '/root/cert/bin/nift-v4.15.0',
    'v416': '/root/cert/bin/nift-v4.16.0',
}
SIZES = [100, 1000, 4000, 10000]
SAMPLES = 5
WORK = pathlib.Path('/root/work/historical')
OUT = CERT/'results'/'historical.json'

def sha256(path):
    h = hashlib.sha256()
    with open(path,'rb') as f:
        for b in iter(lambda: f.read(1<<20), b''): h.update(b)
    return h.hexdigest()

def timed(cmd, cwd, timeout=300):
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

def main():
    WORK.mkdir(parents=True, exist_ok=True)
    result = {'host': {'kernel': os.uname().release, 'cpus': os.cpu_count(),
                       'cpu': subprocess.check_output(['bash','-lc','lscpu | grep "Model name" | sed "s/.*: *//"'], text=True).strip(),
                       'loadavg': os.getloadavg()},
              'binaries': {k: {'path': v, 'sha256': sha256(v)} for k,v in BINS.items()},
              'sizes': SIZES, 'samples': SAMPLES, 'pattern': 'simple', 'results': {}}
    for n in SIZES:
        root = WORK/f'site-{n}'
        if root.exists(): shutil.rmtree(root)
        fx = wsc.Fixture(root, n, 'simple')
        tpl = root/'templates/family-0.html'
        orig_tpl = tpl.read_text()
        page = root/'content/page-1.html' if n > 1 else root/'content/index.html'
        orig_page = page.read_text()
        site = {k: [] for k in ['clean_full','forced_full','noop','single_update','shared_template']}
        names = list(BINS)
        for rep in range(SAMPLES):
            order = names[rep % len(names):] + names[:rep % len(names)]
            for name in order:
                b = BINS[name]
                fx.cleanup_derived(include_metadata=True)
                tpl.write_text(orig_tpl); page.write_text(orig_page)
                # Clean full build.
                r = timed([b,'build','--all'], root); m_clean = manifests(fx)
                r.update({'binary': name, 'sample': rep+1}); site['clean_full'].append(r)
                # Forced full on the built state.
                r = timed([b,'build','--all'], root); m_full = manifests(fx)
                r.update({'binary': name, 'sample': rep+1}); site['forced_full'].append(r)
                # No-op warm.
                r = timed([b,'build'], root); m_noop = manifests(fx)
                r.update({'binary': name, 'sample': rep+1,
                          'equal_to_forced_full': m_noop == m_full}); site['noop'].append(r)
                # Single page update, then forced-full equivalence oracle.
                page.write_text(orig_page + f'<!-- historical-single-{rep}-{name} -->\n')
                wsc.force_newer(page)
                r = timed([b,'build'], root); m_inc = manifests(fx)
                oracle = timed([b,'build','--all'], root); m_oracle = manifests(fx)
                r.update({'binary': name, 'sample': rep+1,
                          'equivalence': {'equal': oracle['exit_code'] == 0 and m_inc == m_oracle,
                                          'full_success': oracle['exit_code'] == 0,
                                          'full_seconds': oracle['seconds']},
                          'oracle': oracle}); site['single_update'].append(r)
                # Restore content and reset to the clean baseline.
                page.write_text(orig_page); wsc.force_newer(page)
                subprocess.run([b,'build','--all'], cwd=root, capture_output=True, text=True, timeout=300, check=True)
                # Shared template update, then forced-full equivalence oracle.
                tpl.write_text(orig_tpl + f'<!-- historical-template-{rep}-{name} -->\n')
                wsc.force_newer(tpl)
                r = timed([b,'build'], root); m_inc = manifests(fx)
                oracle = timed([b,'build','--all'], root); m_oracle = manifests(fx)
                r.update({'binary': name, 'sample': rep+1,
                          'equivalence': {'equal': oracle['exit_code'] == 0 and m_inc == m_oracle,
                                          'full_success': oracle['exit_code'] == 0,
                                          'full_seconds': oracle['seconds']},
                          'oracle': oracle}); site['shared_template'].append(r)
                tpl.write_text(orig_tpl); wsc.force_newer(tpl)
                subprocess.run([b,'build','--all'], cwd=root, capture_output=True, text=True, timeout=300, check=True)
        # Summary medians per binary/workload.
        summary = {}
        for workload, rows in site.items():
            summary[workload] = {}
            for name in names:
                rs = [x for x in rows if x['binary'] == name and x['exit_code'] == 0]
                summary[workload][name] = {
                    'median_seconds': statistics.median([x['seconds'] for x in rs]) if rs else None,
                    'min_seconds': min([x['seconds'] for x in rs]) if rs else None,
                    'max_seconds': max([x['seconds'] for x in rs]) if rs else None,
                    'median_peak_rss_kib': statistics.median([x['peak_rss_kib'] for x in rs if x['peak_rss_kib']]) if rs and any(x['peak_rss_kib'] for x in rs) else None,
                    'samples': len(rs),
                    'all_success': len(rs) == SAMPLES,
                }
                if workload in ('noop','single_update','shared_template'):
                    summary[workload][name]['all_equal'] = all(x.get('equal_to_forced_full', x.get('equivalence', {}).get('equal', False)) for x in rs)
        result['results'][str(n)] = {'summary': summary, 'workloads': site}
        OUT.write_text(json.dumps(result, indent=2)+'\n')
        print('=== historical', n, json.dumps(summary), flush=True)
    print('HISTORICAL_DONE', flush=True)

if __name__ == '__main__': main()
