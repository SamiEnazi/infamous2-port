"""python -I build.py <name>.c [more flags]: builds a test here with clang-cl and prints the exe's path."""
import os, subprocess, sys
sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__)).replace('\\', '/')
ROOT = HERE + '/../..'
sys.path.insert(0, ROOT + '/tools')
from vsenv import vs_env
OUT = ROOT + '/work/pc_pose_test/'
os.makedirs(OUT, exist_ok=True)
LLVM = os.environ.get('LLVM', 'C:/Program Files/LLVM')
name = sys.argv[1]
exe = OUT + name[:-2] + '.exe'
r = subprocess.run([LLVM + '/bin/clang-cl.exe', '/O2', '/Z7', '/MD', '/nologo', '-W3', '-Wno-unused-parameter', '-Wno-unused-function', '-Wno-deprecated-declarations', '-Wno-macro-redefined',
    '-Wno-unused-variable', '-Wno-unused-but-set-variable', '-I' + ROOT + '/engine/include', '-I' + ROOT + '/engine/libs/spurs', '-I' + ROOT + '/engine/libs/game', '-march=x86-64-v2', '/Fe' + exe, '/Fo' + OUT] + sys.argv[2:] + [HERE + '/' + name],
    env=dict(vs_env()), cwd=OUT)
print(exe)
sys.exit(r.returncode)
