# usage: install_g.py <name> <func hex> <gen dir> <dump dir> "<what the function is>": writes natives/spu/job218_<name>.h
# from gen_variants.py's <gen dir>/<name>.h with the header (how it was made, what it was checked on)
import os, sys, glob
name, fa, gd, dd, what = sys.argv[1:6]
root = os.path.abspath(os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..'))
n = len(glob.glob(os.path.join(dd, '*.txt')))
body = open(os.path.join(gd, name + '.h')).read()
paths = body.count('if (!G_DECLINED(e)) return e;')
hdr = '''/* GENERATED, do not edit: job 218's %s as straight-line C, one function per recorded path (%d),
 * %s = the chain (returns what the SPU function returns in r3's word 0, or G_DECLINE | the branch: the lifted code runs).
 * Made by: python tools/spuemu/t_dumpf.py <dumps> %s (every call in the replay sets spu3-p2, ck-rec2, ck-rec3)
 *          python tools/spuemu/gen_variants.py %s %s <dumps> <dir>; python tools/spuemu/install_g.py ...
 * Checked offline on those %d calls: every one runs a path, the local store after it bit-identical to the SPU's. */
''' % (what, paths, name, fa, fa, name, n)
open(os.path.join(root, 'natives', 'spu', 'job218_%s.h' % name), 'w', newline='\n').write(hdr + body)
print('job218_%s.h: %d paths, %d calls, %d KB' % (name, paths, n, len(body) // 1024))
