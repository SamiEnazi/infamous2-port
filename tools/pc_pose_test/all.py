"""python -I all.py <list of recordings>: the pose evaluator's three builds against job 218 (pose_test.c)."""
import os, subprocess, sys
HERE = os.path.dirname(os.path.abspath(__file__)); P = HERE + '/../../engine/libs/game/pose/'; bad = 0
for api, src in (('pp_api_v3', 'pose_eval.c'), ('pp_api_avx', 'pose_eval_avx.c'), ('pp_api_v2', 'pose_eval_v2.c')):
    r = subprocess.run([sys.executable, '-I', HERE + '/build.py', 'pose_test.c', '/DTEST_API=' + api, P + src, HERE + '/../../engine/libs/spurs/native_jobs/job218.c'], capture_output=True, text=True)
    if r.returncode: print(r.stdout, r.stderr); sys.exit(1)
    print('==', api, flush=True); bad |= subprocess.run([r.stdout.strip().splitlines()[-1]] + sys.argv[1:]).returncode
sys.exit(bad)
