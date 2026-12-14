import sys; sys.path.insert(0,'.')
from rec import *
r=load(sys.argv[1]); mx=int(sys.argv[2]) if len(sys.argv)>2 else 99
ls=r.ls0; b=r.B[2]; pp=be32(ls,0x1350)&0x3FFFF
print('kick8C %08X'%be32(ls,pp+0x8C), 'cl:'); a=b['lsa']
n=(be32(ls,pp+0x8C)&0xFFFF)+(be32(ls,pp+0x8C)>>16)
for o in range(0,16*n,16): print('  ', ls[a+o:a+o+16].hex())
k=0
for e in r.ev:
    t,st,ch,a,bb,c,d,ln,off=e
    if t==4 and st==0:
        pl=r.data[off:off+ln]
        print('dma cmd%02X lsa=%05X ea=%08X size=%X'%(ch,a,bb,c))
        if ch in(0x40,0x41) and pl[:4]==b'EA05' and k<mx:
            k+=1
            for o in range(0,min(ln,0xC0),16): print('    +%02X: %s'%(o,' '.join(pl[o+j:o+j+4].hex() for j in range(0,16,4))))
        elif ch in (0x40,0x41) and ln<=0x30: print('    ',pl.hex())
