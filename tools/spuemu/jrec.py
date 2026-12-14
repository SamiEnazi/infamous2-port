import struct, sys, glob, os
LS=0x40000
class Rec:
    def __init__(s, path):
        b=open(path,'rb').read(); s.b=b; s.name=os.path.basename(path)
        assert b[:8]==b'PS3JREC1'
        ver,hs,ss,es=struct.unpack_from('<4I',b,8)
        s.ovl,s.entry,s.ret,s.seq,s.spu=struct.unpack_from('<i4I',b,24)
        s.n_ev,s.data_len,s.n_end=struct.unpack_from('<3I',b,44)
        o=hs; s.st0=b[o:o+ss]; o+=ss
        s.gpr0=[b[o+16*i:o+16*i+16] for i in range(128)]; o+=2048
        s.ls0=b[o:o+LS]; o+=LS
        s.ev=[]
        for i in range(s.n_ev):
            t,st,ch,a,bb,c,d,ln,off=struct.unpack_from('<BBH6I',b,o+i*es)
            s.ev.append((t,st,ch,a,bb,c,d,ln,off))
        o+=s.n_ev*es; s.data=b[o:o+s.data_len]
    def payload(s,e): return s.data[e[8]:e[8]+e[7]]
def be32(b,o): return struct.unpack_from('>I',b,o)[0]
EV={1:'rdch',2:'rchcnt',3:'wrch',4:'dma',5:'atom',6:'stop',7:'irq'}
if __name__=='__main__':
    r=Rec(sys.argv[1])
    print(r.name,'ovl',r.ovl,'entry %X'%r.entry,'nev',r.n_ev)
    print('r3',r.gpr0[3].hex(),'r4',r.gpr0[4].hex())
    for e in r.ev:
        t,st,ch,a,bb,c,d,ln,off=e
        if t==4: print('dma st%d cmd%02X lsa=%05X ea=%08X size=%X rc=%d len=%d'%(st,ch,a,bb,c,d,ln))
        elif t==5: print('atom st%d cmd%02X a=%X b=%X'%(st,ch,a,bb))
        elif t in (6,7): print(EV[t],st,ch,'%X %X'%(a,bb))

def bufs(r):
    ls=r.ls0; L=be32(ls,0x12E0); out={}
    for st in range(16):
        S=be32(ls,0xDF0+L*64+st*4)
        if not S: continue
        first,ppb,fbi=S>>24,(S>>16)&0xFF,S&0xFF
        p=ls[0x11B0+fbi]
        if p==0xFF: continue
        e0=be32(ls,0xEB0+(fbi+p)*8); e1=be32(ls,0xEB0+(fbi+p)*8+4)
        if not (e0&0x08000000): continue
        page=(first+ppb*p)&0xFF
        out[st]=dict(ea=e1&~15,size=((e0>>8)&0x3FFF)<<4,share=(e0>>30)&1,lsa=page<<10,ppb=ppb,nb=(S>>8)&0x7F, end=(page+ppb)<<10)
    return out
