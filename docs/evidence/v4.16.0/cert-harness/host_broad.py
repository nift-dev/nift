#!/usr/bin/env python3
import hashlib, json, os, pathlib, re, shutil, statistics, subprocess, sys, tempfile, time
CERT = pathlib.Path('/root/cert')
BINS = {'v415': '/root/cert/bin/nift-v4.15.0', 'v416': '/root/cert/bin/nift-v4.16.0'}
WORK = pathlib.Path('/root/work/broad')
OUT = CERT/'results'/'broad.json'

def sha256(path):
    h = hashlib.sha256()
    with open(path,'rb') as f:
        for b in iter(lambda: f.read(1<<20), b''): h.update(b)
    return h.hexdigest()

def timed(cmd, cwd, timeout=300, env=None, input=None):
    t0 = time.perf_counter()
    try:
        p = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True, timeout=timeout, env=env, input=input)
        return {'seconds': round(time.perf_counter()-t0,6), 'exit_code': p.returncode, 'timeout': False,
                'stdout_tail': p.stdout[-500:], 'stderr_tail': p.stderr[-500:]}
    except subprocess.TimeoutExpired:
        return {'seconds': round(time.perf_counter()-t0,6), 'exit_code': None, 'timeout': True, 'stdout_tail': '', 'stderr_tail': ''}

def make_site(root, n=1000, template_heavy=False, with_hook=False):
    if root.exists(): shutil.rmtree(root)
    for d in ['.nift','content','templates','templates/partials','public']: (root/d).mkdir(parents=True, exist_ok=True)
    cfg = {'config': {'content-dir':'content/','content-ext':'.html','output-dir':'public/','output-ext':'.html',
                      'default-template':'templates/template.html','build-threads':-1,'incremental-mode':'modified','minify-exts':[]}}
    if with_hook:
        cfg['tasks'] = {'noop': 'true', 'echo': 'printf hi'}
        (root/'generated').mkdir(parents=True, exist_ok=True)
    (root/'.nift/config.json').write_text(json.dumps(cfg, separators=(',',':')))
    if template_heavy:
        (root/'templates/partials/p0.html').write_text('<span>leaf</span>')
        for i in range(1, 20):
            (root/f'templates/partials/p{i}.html').write_text(f'@input("templates/partials/p{i-1}.html")')
        (root/'templates/template.html').write_text('<html><head>@input("templates/partials/p19.html")</head><body>@for(i : [1,2,3,4,5]){<i>$[i]</i>}@content</body></html>')
    else:
        (root/'templates/template.html').write_text('<html><head><title>$[title]</title></head><body>@content</body></html>')
    tracked = []
    for i in range(n):
        name = f'p{i}'
        tracked.append({'name':name,'title':f'P{i}','template':'templates/template.html'})
        (root/'content'/f'{name}.html').write_text(f'<p>{i}</p>\n')
    (root/'.nift/tracked.json').write_text(json.dumps({'tracked':tracked}, separators=(',',':')))
    if with_hook:
        (root/'content/p1.pre-build.f').write_text('f := file("generated/hook.txt")\nf.open("w")\nf.write("h")\nf.save()\nf.close()\n')

def clean_derived(root):
    shutil.rmtree(root/'.nift/public', ignore_errors=True)
    pub = root/'public'
    if pub.exists():
        for p in list(pub.iterdir()):
            if p.is_dir(): shutil.rmtree(p, ignore_errors=True)
            else: p.unlink(missing_ok=True)
    for p in (root/'.nift').glob('*.lock'): p.unlink(missing_ok=True)

def median(rows):
    ok = [r['seconds'] for r in rows if r.get('exit_code') == 0 and not r.get('timeout', False)]
    return statistics.median(ok) if ok else None

def main():
    WORK.mkdir(parents=True, exist_ok=True)
    result = {'host': {'kernel': os.uname().release, 'cpus': os.cpu_count(),
                       'cpu': subprocess.check_output(['bash','-lc','lscpu | grep "Model name" | sed "s/.*: *//"'], text=True).strip(),
                       'loadavg': os.getloadavg()},
              'binaries': {k: {'path': v, 'sha256': sha256(v)} for k,v in BINS.items()}, 'categories': {}}
    # Fixtures.
    website = WORK/'website'; make_site(website, 1000)
    template = WORK/'template'; make_site(template, 1000, template_heavy=True)
    project = WORK/'project'; make_site(project, 1000)
    taskproj = WORK/'tasks'; make_site(taskproj, 5, with_hook=True)
    buildsys = WORK/'buildsys'; make_site(buildsys, 200, with_hook=True)
    script_dir = WORK/'script'; script_dir.mkdir(parents=True, exist_ok=True)
    (script_dir/'loop.f').write_text('fn(main(n)) { s := 0; i := 0; while(i < n) { s += i; i += 1 } print(s) }\nmain(500000)\n')
    (script_dir/'freq.f').write_text('fn(main(n)) { arr := []; i := 0; while(i < 1000) { arr.push(i); i += 1 } total := 0; i = 0; while(i < n) { total += arr[i % 1000]; i += 1 } print(total) }\nmain(500000)\n')
    # Run each category with interleaved binary order and repetitions.
    reps = 5
    def interleaved(name, prepare, run_fn, reps=5):
        rows = []
        names = list(BINS)
        for r in range(reps):
            order = names[r % len(names):] + names[:r % len(names)]
            for bn in order:
                prepare(bn)
                rows.append({'binary': bn, 'sample': r+1, **run_fn(BINS[bn], bn)})
        result['categories'][name] = {'rows': rows,
            'summary': {bn: {'median_seconds': median([x for x in rows if x['binary']==bn]),
                             'all_success': all(x['exit_code']==0 for x in rows if x['binary']==bn)}
                        for bn in names}}
        print('=== broad', name, result['categories'][name]['summary'], flush=True)

    def prep_clean(root):
        def f(bn): clean_derived(root)
        return f
    # 1 website generation: full + noop.
    def run_website(binpath, bn):
        full = timed([binpath,'build','--all'], website, timeout=300)
        noop = timed([binpath,'build'], website, timeout=300)
        return {'seconds': full['seconds'], 'exit_code': full['exit_code'], 'full': full, 'noop': noop}
    interleaved('website_generation', prep_clean(website), run_website, reps)
    # 2 templating: template-heavy full build.
    def run_template(binpath, bn):
        return timed([binpath,'build','--all'], template, timeout=300)
    interleaved('templating', prep_clean(template), run_template, reps)
    # 3 scripting: loop + frequency map.
    def run_script(binpath, bn):
        a = timed([binpath,'loop.f'], script_dir, timeout=300)
        b = timed([binpath,'freq.f'], script_dir, timeout=300)
        return {'seconds': a['seconds']+b['seconds'], 'exit_code': 0 if a['exit_code']==0 and b['exit_code']==0 else 1,
                'loop': a, 'freq': b}
    interleaved('scripting', lambda bn: None, run_script, 3)
    # 4 shell: startup/immediate exit via stdin.
    def run_shell(binpath, bn):
        return timed([binpath], script_dir, timeout=30, input='exit\n')
    interleaved('shell', lambda bn: None, run_shell, 15)
    # 5 filesystem/project metadata: info --all on 1000-page project.
    def prep_project(bn):
        clean_derived(project)
        subprocess.run([BINS[bn],'build','--all'], cwd=project, capture_output=True, text=True, timeout=300, check=True)
    def run_fs(binpath, bn):
        return timed([binpath,'info','--all'], project, timeout=300)
    interleaved('filesystem', prep_project, run_fs, reps)
    # 6 concurrency: parallel page build worker scaling (4 threads) on project.
    def prep_conc(bn):
        clean_derived(project)
        cfgp = project/'.nift/config.json'
        cfg = json.loads(cfgp.read_text()); cfg['config']['build-threads'] = 4; cfgp.write_text(json.dumps(cfg,separators=(',',':')))
    def run_conc(binpath, bn):
        return timed([binpath,'build','--all'], project, timeout=300)
    interleaved('concurrency', prep_conc, run_conc, reps)
    # 7 task running: `nift run echo` repeated.
    def run_task(binpath, bn):
        vals = [timed([binpath,'run','echo'], taskproj, timeout=30) for _ in range(5)]
        return {'seconds': statistics.median([v['seconds'] for v in vals]), 'exit_code': 0 if all(v['exit_code']==0 for v in vals) else 1, 'runs': vals}
    interleaved('task_running', lambda bn: None, run_task, 3)
    # 8 build systems: project with pre-build hook full build.
    def run_buildsys(binpath, bn):
        return timed([binpath,'build','--all'], buildsys, timeout=300)
    interleaved('build_systems', prep_clean(buildsys), run_buildsys, reps)
    OUT.write_text(json.dumps(result, indent=2)+'\n')
    print('BROAD_DONE', flush=True)

if __name__ == '__main__': main()
