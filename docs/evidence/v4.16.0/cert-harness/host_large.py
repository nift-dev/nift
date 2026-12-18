#!/usr/bin/env python3
import importlib.util, json, os, pathlib, statistics, subprocess, sys, time
CERT = pathlib.Path('/root/cert')
spec = importlib.util.spec_from_file_location('wsc', CERT/'website_scaling_campaign.py')
wsc = importlib.util.module_from_spec(spec); spec.loader.exec_module(wsc)
NIFT = '/root/cert/bin/nift-v4.16.0'
SCRIPT = str(CERT/'website_scaling_campaign.py')
OUT = CERT/'results'/'large.json'
WORK = pathlib.Path('/root/work/large')

def drop_caches():
    subprocess.run(['sync'], check=False)
    try:
        with open('/proc/sys/vm/drop_caches','w') as f: f.write('3\n')
        return None
    except Exception as e:
        return str(e)

def main():
    WORK.mkdir(parents=True, exist_ok=True)
    sizes = [10000, 50000, 100000, 166512, 250000, 500000]
    combined = {'nift': NIFT, 'nift_sha256': wsc.sha256(NIFT), 'host': {
        'kernel': os.uname().release, 'cpus': os.cpu_count(),
        'cpu': subprocess.check_output(['bash','-lc','lscpu | grep "Model name" | sed "s/.*: *//"'], text=True).strip(),
        'loadavg': os.getloadavg()}, 'results': {}}
    for n in sizes:
        print('=== large campaign', n, flush=True)
        out = CERT/'results'/f'large-{n}.json'
        ops = 'clean_full,forced_full,noop,status,single_update,ten_update,hundred_update,shared_template,shared_nested,dirty_proportions'
        dirty = '0,1,10,100' if n <= 100000 else '100'
        cmd = [sys.executable, SCRIPT, '--nift', NIFT, '--pattern', 'realistic',
               '--pages', str(n), '--operations', ops, '--dirty-proportions', dirty,
               '--samples', '1', '--timeout', '1800', '--out', str(out),
               '--work-dir', str(WORK), '--keep']
        if n <= 100000: cmd.append('--equivalence')
        subprocess.run(cmd, check=True)
        site = json.loads(out.read_text())['results'][str(n)]
        # Controlled cold/warm no-op and warm status on the preserved clean fixture.
        root = WORK/f'site-{n}'
        # The dirty loop leaves the fixture clean after its final forced-full reset.
        cache_error = drop_caches()
        cold = wsc.run_measured([NIFT, 'build'], root, timeout=1800)
        warm = [wsc.run_measured([NIFT, 'build'], root, timeout=1800) for _ in range(3)]
        status = [wsc.run_measured([NIFT, 'status'], root, timeout=1800) for _ in range(2)]
        site['cold_warm'] = {'drop_caches_error': cache_error, 'cold_noop': cold, 'warm_noop': warm,
                             'warm_status': status,
                             'cold_noop_seconds': cold['seconds'],
                             'warm_noop_median_seconds': statistics.median([x['seconds'] for x in warm if x['exit_code']==0]),
                             'warm_status_median_seconds': statistics.median([x['seconds'] for x in status if x['exit_code']==0])}
        combined['results'][str(n)] = site
        OUT.write_text(json.dumps(combined, indent=2)+'\n')
        print('=== large done', n, site['cold_warm']['cold_noop_seconds'], site['cold_warm']['warm_noop_median_seconds'], flush=True)
    # Worker scaling at 100k on a separate work dir.
    print('=== worker scaling 100k', flush=True)
    wout = CERT/'results'/'worker-100k.json'
    subprocess.run([sys.executable, SCRIPT, '--nift', NIFT, '--pattern', 'realistic',
                    '--pages', '100000', '--operations', 'worker_scaling', '--threads', '1,2,4,8',
                    '--samples', '1', '--timeout', '1800', '--out', str(wout),
                    '--work-dir', '/root/work/worker'], check=True)
    combined['worker_scaling_100k'] = json.loads(wout.read_text())
    OUT.write_text(json.dumps(combined, indent=2)+'\n')
    print('LARGE_DONE', flush=True)

if __name__ == '__main__': main()
