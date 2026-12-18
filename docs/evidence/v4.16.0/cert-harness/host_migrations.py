#!/usr/bin/env python3
import hashlib, json, os, pathlib, re, shutil, statistics, subprocess, sys, time
CERT = pathlib.Path('/root/cert')
BIN_CAND = '/root/cert/bin/nift-v4.16.0'
BIN_415 = '/root/cert/bin/nift-v4.15.0'
DATA = '/root/data'
WORK = pathlib.Path('/root/work/migrations')
OUT = CERT/'results'/'migrations.json'
REPOS = ['artic', 'artic-agent']

def sha256(path):
    h = hashlib.sha256()
    with open(path,'rb') as f:
        for b in iter(lambda: f.read(1<<20), b''): h.update(b)
    return h.hexdigest()

def timed(cmd, cwd, timeout=1800, env=None, rss=True):
    tf = '/tmp/cert-time.txt'
    if os.path.exists(tf): os.unlink(tf)
    t0 = time.perf_counter()
    full = (['/usr/bin/time','-v','-o',tf] if rss else []) + cmd
    timed_out = False
    try:
        p = subprocess.run(full, cwd=cwd, capture_output=True, text=True, timeout=timeout, env=env)
        rc = p.returncode; out = p.stdout; err = p.stderr
    except subprocess.TimeoutExpired as e:
        timed_out = True; rc = None; out = e.stdout or ''; err = e.stderr or ''
    wall = round(time.perf_counter()-t0, 6)
    text = open(tf, errors='replace').read() if os.path.exists(tf) else ''
    def field(pat, cast=float):
        m = re.search(pat, text)
        return cast(m.group(1)) if m else None
    return {'seconds': wall, 'exit_code': rc, 'timeout': timed_out,
            'user_seconds': field(r'User time \(seconds\):\s*([\d.]+)'),
            'system_seconds': field(r'System time \(seconds\):\s*([\d.]+)'),
            'peak_rss_kib': field(r'Maximum resident set size \(kbytes\):\s*(\d+)', int),
            'stdout_tail': out[-2000:] if isinstance(out,str) else '', 'stderr_tail': err[-1000:] if isinstance(err,str) else ''}

def drop_caches():
    subprocess.run(['sync'], check=False)
    try:
        with open('/proc/sys/vm/drop_caches','w') as f: f.write('3\n')
        return None
    except Exception as e:
        return str(e)

def clean_nift(d):
    for rel in ['.nift/public', '.nift/identity-stage1']:
        p = d/rel
        if p.exists(): shutil.rmtree(p, ignore_errors=True)
    for p in (d/'.nift').glob('*.json'):
        if p.name not in ('config.json','tracked.json','routes.json'): p.unlink(missing_ok=True)
    for p in (d/'.nift').glob('*.lock'): p.unlink(missing_ok=True)
    pub = d/'public'
    if pub.exists():
        for p in list(pub.iterdir()):
            if p.name == 'assets': continue
            if p.is_dir(): shutil.rmtree(p, ignore_errors=True)
            else: p.unlink(missing_ok=True)

def _hash_files(base, rels, exclude_assets=False):
    # Hash with native sha256sum in parallel; Python per-file hashing over
    # 166k generated files is a significant fraction of the certification.
    if not base.exists(): return {'files': 0, 'bytes': 0, 'sha256': hashlib.sha256().hexdigest()}
    files = []
    total = 0
    for p in base.rglob('*'):
        if not p.is_file(): continue
        rel = p.relative_to(base)
        if exclude_assets and rel.parts and rel.parts[0] == 'assets': continue
        if exclude_assets and p.name == 'sidecar-cache.bin': continue
        files.append(str(p.relative_to(base.parent)))
        total += p.stat().st_size
    files.sort()
    if not files: return {'files': 0, 'bytes': 0, 'sha256': hashlib.sha256().hexdigest()}
    inp = ''.join(x + '\n' for x in files).encode()
    p1 = subprocess.run(['xargs','-d','\n','-P','4','-r','sha256sum'], input=inp, cwd=base.parent, capture_output=True)
    if p1.returncode != 0: raise RuntimeError(p1.stderr.decode(errors='replace'))
    lines = sorted(p1.stdout.splitlines())
    h = hashlib.sha256()
    for line in lines:
        h.update(line); h.update(b'\n')
    return {'files': len(files), 'bytes': total, 'sha256': h.hexdigest()}

def output_manifest(d):
    return _hash_files(d/'public', None, exclude_assets=True)

def metadata_manifest(d):
    return _hash_files(d/'.nift/public', None, exclude_assets=True)

def content_paths(d):
    tracked = json.loads((d/'.nift/tracked.json').read_text())['tracked']
    out = []
    for e in tracked:
        name = e['name']
        mapped = 'index' if name == '/' else (name + 'index' if name.endswith('/') else name)
        p = d/'content'/(mapped + '.html')
        if p.is_file(): out.append(p)
    return out

def write_breaking_hardlink(p, data):
    # prepare.py hardlinks identical empty content placeholders. Replacing the
    # directory entry (never truncating/appending in place) breaks the link so
    # editing one page cannot modify every page sharing that inode.
    tmp = p.with_name(p.name + '.certtmp')
    tmp.write_bytes(data)
    os.replace(tmp, p)

def modify_files(paths, tag):
    stamp = time.time() + 0.02; ns = int(stamp*1e9)
    payload = f'<!-- migration-{tag} -->\n'.encode()
    for p in paths:
        write_breaking_hardlink(p, p.read_bytes() + payload)
        os.utime(p, ns=(ns, ns))

def restore_files(saved):
    stamp = time.time() + 0.02; ns = int(stamp*1e9)
    for p, data in saved:
        write_breaking_hardlink(p, data.encode() if isinstance(data, str) else data)
        os.utime(p, ns=(ns, ns))

def env_for(binpath):
    e = dict(os.environ)
    e['ARTIC_DATA_DIR'] = DATA
    e['NIFT_BIN'] = binpath
    return e

def main():
    WORK.mkdir(parents=True, exist_ok=True)
    result = {'host': {'kernel': os.uname().release, 'cpus': os.cpu_count(),
                       'cpu': subprocess.check_output(['bash','-lc','lscpu | grep "Model name" | sed "s/.*: *//"'], text=True).strip(),
                       'loadavg': os.getloadavg()},
              'binaries': {'candidate': {'path': BIN_CAND, 'sha256': sha256(BIN_CAND)},
                           'v4.15.0': {'path': BIN_415, 'sha256': sha256(BIN_415)}},
              'dataset': DATA, 'results': {}}
    for repo in REPOS:
        d = WORK/repo
        if not (d/'.nift/config.json').exists():
            raise SystemExit(f'missing extracted repo {d}')
        print('=== migration', repo, flush=True)
        env = env_for(BIN_CAND)
        res = {'repo': repo}
        # Prepare once; the pipeline stage is measured separately below.
        print('prepare', repo, flush=True)
        res['prepare'] = timed([sys.executable,'scripts/prepare.py','--force'], d, timeout=1200, env=env)
        print('prepare done', res['prepare']['seconds'], res['prepare']['exit_code'], flush=True)
        res['prepare']['route_summary'] = json.loads((d/'investigation/route-inventory-summary.json').read_text()) if (d/'investigation/route-inventory-summary.json').exists() else None
        # Candidate standalone full build.
        clean_nift(d)
        print('candidate full', repo, flush=True)
        res['candidate_full'] = timed([BIN_CAND,'build','--all'], d, timeout=1800, env=env)
        print('candidate full done', res['candidate_full']['seconds'], res['candidate_full']['exit_code'], flush=True)
        cand_out = output_manifest(d); cand_meta = metadata_manifest(d)
        res['candidate_full']['output_manifest'] = cand_out
        res['candidate_full']['metadata_manifest'] = cand_meta
        print('candidate manifests done', flush=True)
        # Warm and cold no-op.
        res['candidate_warm_noop_before'] = timed([BIN_CAND,'build'], d, timeout=600, env=env)
        cache_err = drop_caches()
        print('cold/warm noop/status', repo, flush=True)
        res['candidate_cold_noop'] = timed([BIN_CAND,'build'], d, timeout=600, env=env)
        res['candidate_cold_noop']['drop_caches_error'] = cache_err
        res['candidate_warm_noop'] = [timed([BIN_CAND,'build'], d, timeout=600, env=env) for _ in range(3)]
        res['candidate_status'] = [timed([BIN_CAND,'status'], d, timeout=600, env=env) for _ in range(2)]
        print('noop/status done', flush=True)
        # Search index (before mutating content).
        res['search_index'] = timed([sys.executable,'scripts/build_search_index.py'], d, timeout=600, env=env)
        print('search done', res['search_index']['seconds'], flush=True)
        # Update operations.
        cps = content_paths(d)
        if len(cps) < 101: raise SystemExit(f'too few content files {repo}: {len(cps)}')
        chosen = [cps[len(cps)//2], cps[1], cps[2], cps[3]]
        for label, paths in [('single', chosen[:1]), ('ten', chosen[1:2] + cps[10:19]), ('hundred', cps[20:120])]:
            print('update', label, repo, flush=True)
            saved = [(p, p.read_text()) for p in paths]
            modify_files(paths, label)
            r = timed([BIN_CAND,'build'], d, timeout=1800, env=env)
            restore_files(saved)
            reset = timed([BIN_CAND,'build'], d, timeout=1800, env=env)
            r['reset_after'] = reset
            res['candidate_'+label+'_update'] = r
        # Shared template update on the artworks family (140k pages).
        tpl = d/'templates/artworks/show.html'
        orig_tpl = tpl.read_text()
        tpl.write_text(orig_tpl + '<!-- migration-shared-template -->\n')
        os.utime(tpl, ns=(int((time.time()+0.02)*1e9),)*2)
        print('shared template', repo, flush=True)
        res['candidate_shared_template_update'] = timed([BIN_CAND,'build'], d, timeout=1800, env=env)
        print('shared template done', res['candidate_shared_template_update']['seconds'], flush=True)
        tpl.write_text(orig_tpl)
        os.utime(tpl, ns=(int((time.time()+0.02)*1e9),)*2)
        # Fully dirty incremental build: modify every content file, compare with forced full.
        print('dirty all', repo, flush=True)
        modify_files(cps, 'dirty-all')
        inc = timed([BIN_CAND,'build'], d, timeout=1800, env=env)
        print('dirty build done', inc['seconds'], inc['exit_code'], flush=True)
        inc_out = output_manifest(d); inc_meta = metadata_manifest(d)
        oracle = timed([BIN_CAND,'build','--all'], d, timeout=1800, env=env)
        print('oracle build done', oracle['seconds'], oracle['exit_code'], flush=True)
        full_out = output_manifest(d); full_meta = metadata_manifest(d)
        res['candidate_dirty_all'] = {'incremental': inc, 'oracle': oracle,
            'equivalence': {'equal': oracle['exit_code'] == 0 and inc['exit_code'] == 0 and inc_out == full_out and inc_meta == full_meta,
                            'full_success': oracle['exit_code'] == 0,
                            'incremental_output': inc_out, 'forced_output': full_out,
                            'incremental_metadata': inc_meta, 'forced_metadata': full_meta}}
        # v4.15 full build and no-op timeout probe on the same prepared state.
        clean_nift(d)
        print('v415 full', repo, flush=True)
        res['v415_full'] = timed([BIN_415,'build','--all'], d, timeout=1800, env=env_for(BIN_415))
        print('v415 full done', res['v415_full']['seconds'], res['v415_full']['exit_code'], flush=True)
        v415_out = output_manifest(d); v415_meta = metadata_manifest(d)
        res['v415_full']['output_manifest'] = v415_out
        res['v415_full']['metadata_manifest'] = v415_meta
        res['v415_output_equal_candidate'] = (v415_out == cand_out)
        res['v415_metadata_equal_candidate'] = (v415_meta == cand_meta)
        res['v415_noop_probe'] = timed([BIN_415,'build'], d, timeout=120, env=env_for(BIN_415))
        # Complete pipeline with candidate (cold, force prepare, search included).
        print('complete pipeline', repo, flush=True)
        res['complete_pipeline'] = timed([sys.executable,'scripts/build.py','--cold','--force-prepare'], d, timeout=1800, env=env)
        print('complete pipeline done', res['complete_pipeline']['seconds'], res['complete_pipeline']['exit_code'], flush=True)
        try:
            res['complete_pipeline']['report'] = json.loads((d/'generated/build-report.json').read_text())
        except Exception:
            pass
        result['results'][repo] = res
        OUT.write_text(json.dumps(result, indent=2)+'\n')
        print('=== migration done', repo, flush=True)
    print('MIGRATIONS_DONE', flush=True)

if __name__ == '__main__': main()
