#!/usr/bin/env python3
"""Build real one-file mutations against the same objects; require a specific
assertion failure and a completed suite. Signals, dead binaries, build failures
and timeouts are harness failures, never mutation detections."""
import argparse,hashlib,json,pathlib,subprocess,sys
ROOT=pathlib.Path(__file__).resolve().parents[3]
sys.path.insert(0,str(ROOT/'tests/runtime2'))
import build_toolchain as toolchain
parser=argparse.ArgumentParser();parser.add_argument('--evidence',type=pathlib.Path,required=True);args=parser.parse_args();args.evidence.mkdir(parents=True,exist_ok=True)
def run(cmd,timeout=120):
 return subprocess.run(cmd,cwd=ROOT,capture_output=True,text=True,timeout=timeout)
objects=run(['make','-s','--eval','cp23-vars: ; @echo $(CP23_CORE:.cpp=.o)','cp23-vars']).stdout.split()
if not objects or any(not p.endswith('.o') for p in objects):raise SystemExit('invalid object inventory')
base=ROOT/'.build/rt/cp23-ownership-unit'
p=run([str(base)]);(args.evidence/'normal.log').write_text(p.stdout+p.stderr)
if p.returncode or '0 failures' not in p.stderr+p.stdout:raise SystemExit('positive control failed')
mutants=[
 ('output-publication','src/rt/parallel_task_start.cpp','if (text.empty()) return;','return;','output=[after\nbefore\n]'),
 ('reclamation','src/rt/shared_gc.cpp','void shared_collect() noexcept {','void shared_collect() noexcept { return;','CHECK failed: shared_registry_live_for_test()==0'),
 ('future-identity','src/rt/compare.cpp','return f->parallel ? static_cast<const void*>(f->parallel.get()) : static_cast<const void*>(f);','return static_cast<const void*>(f);','CHECK failed: equal(f,decoded)'),
 ('callable-domain','src/rt/isolate_transfer_decode.cpp','if (n.proto_domain != protos_.domain())','if (false)','CHECK failed: graph.decode(second,out,why)==TransferStatus::ProtoUnavailable'),
 ('atom-member','src/rt/isolate_snapshot.cpp','*operand = found->second;','if (in.op == OpCode::GetMember && atom_text(Atom{found->second}) == "y") *operand = static_cast<std::uint16_t>(atom("x").id); else *operand = found->second;','output=[40]'),
]
mutants.append(('cancellation-completion','src/rt/parallel_task.cpp','} else if (cancelled_completion) {','} else if (outcome.result.code == \"runtime.cancelled\") {','cancelled normal completion remains catchable'))
mutants += [
 ('rejected-wait-cleanup','src/rt/parallel_wait_registration.cpp','ParallelWaitRegistration::~ParallelWaitRegistration() noexcept {','ParallelWaitRegistration::~ParallelWaitRegistration() noexcept { return;','CHECK failed: weak.expired()'),
 ('thread-reporting','src/rt/vm_coro_run.cpp','r.message = "thread: " + future->failure.message;','r.message = future->failure.message;','CHECK failed: result.message==message'),
 ('topology-admission','src/rt/parallel_task.cpp','capacity_(std::max<std::size_t>(1, std::min(kTaskCapacity, task_capacity)))','capacity_(std::max<std::size_t>(64, std::min<std::size_t>(1024, limit_ * 64)))','error=future: parallel task admission limit exceeded'),
 ('timer-permit','src/rt/vm_coro.cpp','ParallelBlock timer_wait(ParallelWaitKind::Timer);','/* mutant: suspended timer retains its CPU permit */','CHECK failed: parked'),
]
def unit_for(name):
 return 'rejected-wait' if name=='rejected-wait-cleanup' else 'reporting' if name=='thread-reporting' else 'admission' if name in ('topology-admission','timer-permit') else ('parallel' if name=='cancellation-completion' else 'ownership')
def detected(name,signature,code,output):
 if name=='atom-member':signature='output=[40\n]'
 return code==1 and ('cp23-'+unit_for(name)+'-unit:') in output and signature in output
results=[]
for name,source,old,new,signature in mutants:
 folder=ROOT/'.build/cp23-mutants'/name;folder.mkdir(parents=True,exist_ok=True)
 text=(ROOT/source).read_text()
 if text.count(old)!=1:raise SystemExit('ambiguous mutation '+name)
 altered=folder/pathlib.Path(source).name;altered.write_text(text.replace(old,new));obj=folder/'mutated.o';binary=folder/'unit'
 # B15 (combined-b3-b5.md section 75): nift's compile line for the mutated unit (into this
 # non-production folder; -iquote keeps its "..." includes) and the test-unit line for the link,
 # from the Makefile (tests/runtime2/build_toolchain.py), not `g++` and a hard-coded libffi path.
 # The mutant object must differ from the production one (the C75 check).
 if source[:-4]+'.o' not in objects:raise SystemExit('not in the CP23 object set: '+source)
 commands=[toolchain.production_compile('-iquote',str(pathlib.Path(source).parent),'-c',str(altered),'-o',str(obj)),
           toolchain.test_compile('tests/runtime2/cp23/'+unit_for(name).replace('-','_')+'_unit.cpp',*[p for p in objects if p!=source[:-4]+'.o'],str(obj),'-ldl',toolchain.libffi_a(),'-o',str(binary))]
 for cmd in commands:
  p=run(cmd);(args.evidence/(name+'-build.log')).open('a').write(p.stdout+p.stderr)
  if p.returncode:sys.stderr.write(p.stdout+p.stderr);raise SystemExit('build failure '+name)
 if obj.read_bytes()==(ROOT/(source[:-4]+'.o')).read_bytes():raise SystemExit('mutant object identical to production: '+name)
 p=run([str(binary)]);output=p.stdout+p.stderr;(args.evidence/(name+'.log')).write_text(output)
 # The atom witness embeds a newline before the diagnostic closing bracket.
 was_detected=detected(name,signature,p.returncode,output)
 row=dict(name=name,source=source,mutation_from=old,mutation_to=new,binary_sha256=hashlib.sha256(binary.read_bytes()).hexdigest(),exit=p.returncode,detected=was_detected,commands=commands)
 results.append(row);(args.evidence/'results.json').write_text(json.dumps(results,indent=2)+'\n')
 if not was_detected:raise SystemExit('not detected '+name)
 print('DETECTED',name,flush=True)
 binary.unlink();obj.unlink()  # B15: mutant products are removed once recorded
controls=[]
rejected_normal=run([str(ROOT/'.build/rt/cp23-rejected-wait-unit')])
rejected_normal_output=rejected_normal.stdout+rejected_normal.stderr
(args.evidence/'rejected-normal.log').write_text(rejected_normal_output)
if rejected_normal.returncode or '0 failures' not in rejected_normal_output:raise SystemExit('rejected-wait positive control failed')
reporting_normal=run([str(ROOT/'.build/rt/cp23-reporting-unit')])
reporting_normal_output=reporting_normal.stdout+reporting_normal.stderr
(args.evidence/'reporting-normal.log').write_text(reporting_normal_output)
if reporting_normal.returncode or '0 failures' not in reporting_normal_output:raise SystemExit('reporting positive control failed')
normal_output=(args.evidence/'normal.log').read_text()
admission_normal=run([str(ROOT/'.build/rt/cp23-admission-unit')],timeout=180)
admission_normal_output=admission_normal.stdout+admission_normal.stderr
(args.evidence/'admission-normal.log').write_text(admission_normal_output)
if admission_normal.returncode or '0 failures' not in admission_normal_output:raise SystemExit('admission positive control failed')
parallel_normal=run([str(ROOT/'.build/rt/cp23-parallel-unit')])
parallel_normal_output=parallel_normal.stdout+parallel_normal.stderr
(args.evidence/'parallel-normal.log').write_text(parallel_normal_output)
if parallel_normal.returncode or '0 failures' not in parallel_normal_output:raise SystemExit('parallel positive control failed')
dead=run(['/bin/false'])
for name,source,old,new,signature in mutants:
 controls.append(dict(witness=name,input='normal',rejected=not detected(name,signature,0,rejected_normal_output if name=='rejected-wait-cleanup' else reporting_normal_output if name=='thread-reporting' else admission_normal_output if unit_for(name)=='admission' else (parallel_normal_output if name=='cancellation-completion' else normal_output))))
 controls.append(dict(witness=name,input='dead',rejected=not detected(name,signature,dead.returncode,dead.stdout+dead.stderr)))
 # A real timeout is rejected even if its stdout counterfeits a witness.
 marker='cp23-ownership-unit: 1 failure\n'+('output=[40\n]' if name=='atom-member' else signature)
 try:
  timed=run([sys.executable,'-c','import sys,time;print(sys.argv[1],flush=True);time.sleep(1)',marker],timeout=0.1)
  raise SystemExit('timeout control did not time out')
 except subprocess.TimeoutExpired:
  controls.append(dict(witness=name,input='timeout',rejected=not detected(name,signature,'timeout',marker)))
 for other,*unused in mutants:
  if other==name:continue
  log=(args.evidence/(other+'.log')).read_text()
  controls.append(dict(witness=name,input='unrelated:'+other,rejected=not detected(name,signature,1,log)))
(args.evidence/'controls.json').write_text(json.dumps(controls,indent=2)+'\n')
if not all(c['rejected'] for c in controls):raise SystemExit('mutation negative control accepted')
print('PASS',len(results),'real mutations;',len(controls),'normal/dead/timeout/unrelated controls rejected')
