#!/usr/bin/env python3
"""Global incremental build comparison on Linode (v4.21 vs v4.22)."""
import json, os, pathlib, shutil, statistics, subprocess, sys, time
from concurrent.futures import ProcessPoolExecutor

BASE = pathlib.Path('/root/v422r4')
BASE_BIN = str(BASE / 'nift-v421')
CAND_BIN = str(BASE / 'nift-v422')
TPL = BASE / 'nhm-templates'
ASSETS = BASE / 'nhm-assets'
ENV = {'NIFT_INFO_PACK_THRESHOLD': '20000'}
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
        raise RuntimeError(f'{label} rc={r["rc"]} stderr={r["stderr"][-1500:]}')
    return r

def ctx_range(args):
    root_s, a, b = args
    root = pathlib.Path(root_s)
    base = root / 'generated/data/routes/dataset/collection-specimens/resource/05ff2255-c38a-40c9-b657-4ccb55ab2feb/record'
    base.mkdir(parents=True, exist_ok=True)
    lic = {"name":"CC0 1.0 Universal","uri":"https://creativecommons.org/publicdomain/zero/1.0/","code":"CC0-1.0"}
    media = [{"t":"Specimen image | Creator: Test | Category: Specimen | Licence: CC BY 4.0 | Rights holder: Trustees","l":"https://data.nhm.ac.uk/media/asset"}]
    for i in range(a, b):
        rid = str(i); name = f'dataset/collection-specimens/resource/05ff2255-c38a-40c9-b657-4ccb55ab2feb/record/{rid}'
        sci = f'Genus species{i} Author, 1900'; cat = f'NHMUK{i:010d}'; occ = f'{i:08x}-1111-4222-8333-{i:012x}'
        x = '\n\n'.join([
            'Classification\nScientific name: '+sci+'\nAuthor: Author, 1900\nKingdom: Plantae\nPhylum: Tracheophyta\nClass: Liliopsida\nOrder: Poales\nFamily: Poaceae\nGenus: Genus\nSpecies: '+f'species{i}',
            'Location\nLabel locality: Some locality, field station\nLocality: Some locality\nState province: Rift Valley\nCountry: Kenya\nContinent: Africa\nDecimal latitude: -1.2345\nDecimal longitude: 36.7890\nCoordinate uncertainty: 100m',
            'Collection event\nRecorded by: Collector Name\nRecord number: '+str(i)+'\nYear: 1900\nMonth: 5\nDay: 12\nHabitat: Grassland\nSampling protocol: Hand collected',
            'Identification\nIdentified by: Determiner Name\nDate identified: 1901-01-01\nType status: Type',
            'Specimen\nCatalogue number: '+cat+'\nCollection code: BOT\nSub department: Botany\nOther catalog numbers: NHMUK:ecatalogue:'+rid+'\nKind of object: sheet\nPreparations: Pressed\nPreservative: Dry\nCollection kind: Herbarium',
            'Record\nRecord ID: '+rid+'\nOccurrence ID: '+occ+'\nModified: 2026-12-23T00:00:00+00:00\nCreated: 2014-01-01T00:00:00+00:00\nInstitution code: NHMUK\nBasis of record: PreservedSpecimen\nOccurrence status: present\nAssociated media count: 1',
            'Other fields\nCatalogue description: A synthetic specimen record used for controlled Nift metadata profiling with realistic field volume and labels\nPlant description: Detailed botanical description text repeated for realistic context size\nDonor name: Test Donor\nDistrict: Test District'])
        obj = {'f':'specimens','fl':'Specimen','id':name,'rid':rid,'url':'/'+name,'t':cat,
            'm':f'Specimen record · Botany · Natural History Museum, London: {sci} · Catalogue {cat}',
            'sci':sci,'cat':cat,'occ':occ,'loc':'Some locality, field station','country':'Kenya','coll':'BOT','dept':'Botany','ts':'Type','tf':'Poaceae','gen':'Genus','mat':'',
            'licence':lic,'src':f'https://data.nhm.ac.uk/dataset/collection-specimens/resource/05ff2255-c38a-40c9-b657-4ccb55ab2feb/record/{rid}','mod':'2026-12-23T00:00:00+00:00','created':'2014-01-01T00:00:00+00:00',
            'media':media,'mc':1,'summary':'','heading':sci,'x':x}
        (base / f'{rid}.json').write_text(json.dumps(obj, separators=(',',':'), ensure_ascii=False))
    return b - a

def gen_pristine(n):
    root = BASE / f'nhm-{n}-pristine'
    if root.exists(): shutil.rmtree(root)
    (root / '.nift').mkdir(parents=True); (root / 'generated/data/routes').mkdir(parents=True)
    shutil.copytree(TPL, root / 'templates')
    shutil.copytree(ASSETS, root / 'public/assets')
    cfg = {"config":{"content-dir":"content/","content-ext":".html","output-dir":"public/","output-ext":".html",
        "default-template":"templates/record.html","build-threads":4,"incremental-mode":"modified",
        "optional-content":True,"minify-exts":[]}}
    (root / '.nift/config.json').write_text(json.dumps(cfg, indent=2)+'\n')
    # Parallel generation with fork pool.
    import multiprocessing as mp
    workers = max(1, min(8, os.cpu_count() or 1))
    step = max(1, n // (workers * 4))
    ranges = [(str(root), i, min(n, i + step)) for i in range(0, n, step)]
    with mp.get_context('fork').Pool(workers) as pool:
        list(pool.imap_unordered(ctx_range, ranges, chunksize=1))
    with (root / '.nift/tracked.json').open('w') as f:
        f.write('{"tracked":[\n')
        for i in range(n):
            if i: f.write(',\n')
            f.write(json.dumps({"name":f"dataset/collection-specimens/resource/05ff2255-c38a-40c9-b657-4ccb55ab2feb/record/{i}",
                                "title":"","template":"templates/record.html"}, separators=(',',':')))
        f.write('\n]}\n')
    print('generated', n, flush=True)
    return root

def hardlink_project(pristine, dst):
    if dst.exists(): shutil.rmtree(dst)
    (dst / '.nift/public').mkdir(parents=True)
    subprocess.run(['cp', '-al', str(pristine / 'generated'), str(dst / 'generated')], check=True)
    subprocess.run(['cp', '-al', str(pristine / 'templates'), str(dst / 'templates')], check=True)
    subprocess.run(['cp', '-al', str(pristine / 'public'), str(dst / 'public')], check=True)
    for rel in ('.nift/config.json', '.nift/tracked.json'):
        shutil.copy2(pristine / rel, dst / rel)

def atomic_write(path, text):
    tmp = path.with_suffix(path.suffix + '.tmpedit')
    tmp.write_text(text)
    os.replace(tmp, path)

def sizes(root):
    out = {}
    for rel in ('.nift/tracked.json', '.nift/public/tracked-cache.bin', '.nift/public/page-cache.bin',
                '.nift/public/page-cache-delta.bin', '.nift/public/dir-snapshot.bin',
                '.nift/public/sidecar-cache.bin'):
        p = root / rel
        out[rel] = p.stat().st_size if p.exists() else 0
    return out

def bench_one(scale, pristine, label, binp):
    root = BASE / f'nhm-{scale}-{label}'
    hardlink_project(pristine, root)
    out = {'label': label}
    r = require(timed([binp, 'build', '--all'], root), f'{label} full')
    out['full_build'] = {k: r[k] for k in ('wall_ms', 'rss_kib')}
    out['full_build']['built'] = '100000' in r['stdout'] or 'successfully' in r['stdout']
    out['sizes'] = sizes(root)
    # Settle so candidate witness can activate after the first cold validation.
    time.sleep(2.3)
    cold = require(timed([binp, 'build'], root), f'{label} noop cold')
    out['noop_cold'] = {k: cold[k] for k in ('wall_ms', 'rss_kib')}
    samples = []
    for _ in range(5):
        r = require(timed([binp, 'build'], root), f'{label} noop')
        samples.append({k: r[k] for k in ('wall_ms', 'rss_kib')})
    out['noop_warm'] = {
        'median_ms': statistics.median(x['wall_ms'] for x in samples),
        'samples': samples}
    # Single genuine dependency edit (per-page generated JSON), toggling back.
    edits = []
    record_dir = root / 'generated/data/routes/dataset/collection-specimens/resource/05ff2255-c38a-40c9-b657-4ccb55ab2feb/record'
    target_name = 'dataset/collection-specimens/resource/05ff2255-c38a-40c9-b657-4ccb55ab2feb/record/777'
    target_path = record_dir / '777.json'
    original = target_path.read_text()
    for i in range(5):
        text = original if i % 2 == 0 else original.replace('"heading":"Genus species777 Author, 1900"', '"heading":"Edited 777"')
        atomic_write(target_path, text)
        env = {'NIFT_HYBRID_STATS': '1'} if True else {}
        r = require(timed([binp, 'build'], root), f'{label} edit')
        count = None
        import re
        m = re.search(r'(\d+) of (\d+) files built successfully', r['stdout'])
        if m: count = int(m.group(1))
        else:
            m = re.search(r'(\d+) files rebuilt successfully', r['stdout'])
            if m: count = int(m.group(1))
        edits.append({'wall_ms': r['wall_ms'], 'rss_kib': r['rss_kib'], 'built': count})
    out['single_edit'] = {'median_ms': statistics.median(x['wall_ms'] for x in edits),
                          'samples': edits}
    r = require(timed([binp, 'status'], root), f'{label} status')
    out['status'] = {k: r[k] for k in ('wall_ms', 'rss_kib')}
    # Warm full dirty rebuild (omitted at 1M+ to bound campaign runtime; the
    # cold full build above already measures the fully dirty path).
    if scale < 1000000:
        r = require(timed([binp, 'build', '--all'], root), f'{label} dirty full')
        out['dirty_full_build'] = {k: r[k] for k in ('wall_ms', 'rss_kib')}
    print(scale, label, 'full', round(out['full_build']['wall_ms'], 0),
          'noop', round(out['noop_warm']['median_ms'], 1),
          'edit', round(out['single_edit']['median_ms'], 1), flush=True)
    shutil.rmtree(root)
    return out

def main():
    global RESULTS
    if (BASE / 'global_results.json').exists():
        try: RESULTS = json.loads((BASE / 'global_results.json').read_text())
        except Exception: RESULTS = {}
    scales = [int(a) for a in sys.argv[1:] if a.isdigit()] or [100000]
    for scale in scales:
        pristine = gen_pristine(scale)
        res = {}
        # Run interleaved base/cand for full builds? Each has independent root.
        for label, binp in (('base', BASE_BIN), ('cand', CAND_BIN)):
            res[label] = bench_one(scale, pristine, label, binp)
        RESULTS[f'global_{scale}'] = res
        p = BASE / 'global_results.json'; tmp = p.with_suffix('.tmp')
        tmp.write_text(json.dumps(RESULTS, indent=2)+'\n'); tmp.replace(p)
        print('WROTE', p, scale, flush=True)
        shutil.rmtree(pristine)

if __name__ == '__main__':
    main()
