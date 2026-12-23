"""Builds njob_fuzz.c with the address and undefined-behaviour sanitizers and runs it.
   python -I njob_fuzz.py <module>[v3] <damaged copies of each recording> [first seed] [recordings' folder or glob ...]
Without folders: native/recordings/*/jobrec of the port folder (PORT, default: the folder this file is in, two up)."""
import glob, os, subprocess, sys
sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__)).replace('\\', '/')
ROOT = HERE + '/../..'
sys.path.insert(0, ROOT + '/tools')
from vsenv import vs_env
PORT = os.environ.get('PORT') or os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
LLVM = os.environ.get('LLVM', 'C:/Program Files/LLVM')
OUT = ROOT + '/work/njob_fuzz/'
JOBS = ['job203.c', 'job205.c', 'job205_v3.c', 'job206.c', 'job206_v3.c', 'job207.c', 'job207_v3.c', 'job212.c', 'job219.c', 'job221.c', 'job224.c']
os.makedirs(OUT, exist_ok=True)
env = dict(vs_env())
rt = glob.glob(LLVM + '/lib/clang/*/lib/windows')[0]
env['PATH'] = rt + ';' + env.get('PATH', '')
if 'SAY' in os.environ: env['SAY'] = '1'   # a line for each undamaged run
env['ASAN_OPTIONS'] = 'detect_leaks=0:abort_on_error=0'
env['UBSAN_OPTIONS'] = 'print_stacktrace=1:halt_on_error=1'
nj = ROOT + '/engine/libs/spurs/native_jobs/'
m, copies = sys.argv[1], sys.argv[2]
v3 = '1' if m.endswith('v3') else '0'
m = m.replace('v3', '')
edge = m == '223'                        # with its mesh code, built as the game module's: a program for each CPU level
if edge: JOBS.append('job223.c')
src = [HERE + '/njob_fuzz.c'] + [nj + j for j in JOBS] + [nj + 'job201_fx.c', ROOT + '/engine/libs/video/pc_fx.c']   # job 203 asks pc_fx.c about emitters on the GPU
SAN = ['/O1', '-msse4.1', '/Z7', '/MD', '/nologo', '-W3', '-Wno-unused-parameter', '-Wno-unused-function', '-Wno-deprecated-declarations', '-Wno-macro-redefined',
       '-fsanitize=address,undefined', '-fno-sanitize-recover=undefined', '-DNJOB_GUARDS=1', '-I' + ROOT + '/engine/include', '-I' + ROOT + '/engine/libs/spurs']
EDGE = ROOT + '/natives/spu/edge223_native.c'
exe = OUT + ('njob_fuzz_223_%s.exe' % v3 if edge else 'njob_fuzz.exe')
newest = max(os.path.getmtime(p) for p in src + ([EDGE, ROOT + '/natives/spu/nat_v2.h'] if edge else []) + glob.glob(nj + '*.h'))
if not os.path.exists(exe) or os.path.getmtime(exe) < newest:
    more = []
    if edge:
        o = OUT + 'edge_%s.obj' % v3
        r = subprocess.run([LLVM + '/bin/clang-cl.exe', '/c'] + SAN + ['-Wno-unused-variable', '-Wno-unused-but-set-variable', '-Xclang', '-ffp-contract=off',
            '-DSPU_LS_FASTPATH=1', '-DSPU_FLOAT_RZ_ONLY=1', '-I' + ROOT + '/engine/runtime/spu', '-I' + ROOT + '/natives/spu', '-I' + ROOT + '/engine'] +
            (['/arch:AVX2', '-mfma'] if v3 == '1' else ['-march=x86-64-v2']) + ['/Fo' + o, EDGE], env=env, cwd=OUT)
        if r.returncode: sys.exit(1)
        more = ['-DNJOB_EDGE=1', o]
    r = subprocess.run([LLVM + '/bin/clang-cl.exe'] + SAN + ['/Fe' + exe, '/Fo' + OUT] + more + src, env=env, cwd=OUT)
    if r.returncode: sys.exit(1)
seed = sys.argv[3] if len(sys.argv) > 3 else '1'
dirs = sys.argv[4:] or [PORT + '/native/recordings/*/jobrec']
files = sorted({f for d in dirs for f in glob.glob(d + '/ovl%s_*.jrec' % m) or (glob.glob(d + '/*.jrec') if len(sys.argv) > 4 else [])})
bad = 0
for i in range(0, len(files), 200):
    r = subprocess.run([exe, m, v3, copies, seed] + files[i:i + 200], env=env, capture_output=True, text=True, creationflags=0x40)   # idle priority
    print(r.stdout.strip()[-600:] if 'SAY' not in os.environ else r.stdout.strip())
    if r.returncode:
        bad = 1
        print('EXIT %d\n%s' % (r.returncode, r.stderr[:2500]))
        break
sys.exit(bad)
