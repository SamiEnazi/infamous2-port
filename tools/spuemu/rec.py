import struct, sys, glob, os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from jrec import Rec, be32, bufs
LS=0x40000
def u16(b,o): return struct.unpack_from('>H',b,o)[0]
def load(path):
    r=Rec(path); b=r.b
    hs=struct.unpack_from('<I',b,12)[0]; ss=struct.unpack_from('<I',b,16)[0]; es=struct.unpack_from('<I',b,20)[0]
    o=hs+ss+2048+LS+r.n_ev*es+r.data_len
    o+=ss; r.gpr1=[b[o+16*i:o+16*i+16] for i in range(128)]; o+=2048
    ls1=bytearray(r.ls0)
    for i in range(r.n_end):
        a=struct.unpack_from('<I',b,o+20*i)[0]; ls1[a:a+16]=b[o+20*i+4:o+20*i+20]
    r.ls1=bytes(ls1); r.B=bufs(r)
    return r
def prog(r):
    rig=r.B[1]['lsa']; ls=r.ls0; S=rig+16+u16(ls,rig+16); seq=[]
    from walk_ops import oplen
    while True:
        op=ls[S]; L=oplen(ls,S); seq.append(op)
        if op==0 or L is None or len(seq)>400: break
        S+=L
    return seq
def sets(): 
    R=os.environ.get('PORT_RECORDINGS') or os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))),'native','recordings')+'/'
    return {s:sorted(glob.glob(R+s+'/jobrec/ovl218_*.jrec')) for s in ('spu3-p2','ck-rec2','ck-rec3')}
