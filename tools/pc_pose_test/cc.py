"""python -I cc.py <file.c> ...: compiles each alone as the engine does (clang-cl, x86-64-v2), says what is wrong with it."""
import os, subprocess, sys
sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__)).replace('\\', '/')
ROOT = HERE + '/../..'
sys.path.insert(0, ROOT + '/tools')
from vsenv import vs_env
OUT = ROOT + '/work/pc_pose_test/'
os.makedirs(OUT, exist_ok=True)
LLVM = os.environ.get('LLVM', 'C:/Program Files/LLVM')
bad = 0
for f in sys.argv[1:]:
    p = os.path.abspath(f).replace('\\', '/')
    r = subprocess.run([LLVM + '/bin/clang-cl.exe', '/c', '/O2', '/MD', '/nologo', '-W3', '-Wall', '-Wno-unused-parameter', '-Wno-unused-function', '-Wno-deprecated-declarations', '-Wno-macro-redefined', '-Wno-missing-field-initializers',
        '-Wno-missing-braces', '-Wno-unsafe-buffer-usage', '-Wno-everything', '-Wuninitialized', '-Wsometimes-uninitialized', '-Wunused-variable', '-Wincompatible-pointer-types', '-Wint-conversion', '-Wimplicit-function-declaration', '-Wshift-count-overflow', '-Wreturn-type',
        '-I' + ROOT + '/engine/include', '-I' + ROOT + '/engine/libs/spurs', '-I' + ROOT + '/engine/libs/game', '-march=x86-64-v2', '/Fo' + OUT, p], env=dict(vs_env()), cwd=OUT)
    print('ok ' if not r.returncode else 'BAD', os.path.basename(p)); bad |= r.returncode
sys.exit(bad)
