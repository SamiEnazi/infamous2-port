"""python -I system.py <list of recordings>: builds system_test.c (the poses without a job, whole) and runs it with 4 threads, with 1,
with none (main makes them all), and as the check (PS3_PC_POSE_HOST=2)."""
import os, subprocess, sys
HERE = os.path.dirname(os.path.abspath(__file__)).replace('\\', '/')
E = HERE + '/../../engine/libs/'
P = E + 'game/pose/'
r = subprocess.run([sys.executable, '-I', HERE + '/build.py', 'system_test.c', P + 'pose_eval.c', P + 'pose_eval_avx.c', P + 'pose_eval_v2.c', E + 'spurs/native_jobs/job218.c', E + 'spurs/pc_batch.c', E + 'video/pc_stats.c', HERE + '/../../engine/runtime/module/ps3_cpu_check.c', '-I' + HERE + '/../../engine/runtime/ppu', 'synchronization.lib', 'user32.lib'], capture_output=True, text=True)
print((r.stdout + r.stderr).strip()[-6000:])
if r.returncode: sys.exit(1)
exe = HERE + '/../../work/pc_pose_test/system_test.exe'
bad = 0
for a in (['4'], ['1'], ['0'], ['4', '2']):
    q = subprocess.run([exe, sys.argv[1]] + a, capture_output=True, text=True)
    print('--- threads', ' check '.join(a)); print(q.stdout.strip()); print(q.stderr.strip()[-700:]); bad |= q.returncode
sys.exit(bad)
