import struct
def u16(b,o): return struct.unpack_from('>H',b,o)[0]
def al4(x): return (x+3)&~3
def oplen(b,S):
    op=b[S]; fl=b[S+1]
    if op in(3,4): return 8
    if op in(9,10,11,13,14,17): return 4
    if op==12: return 16
    if op==15: return 180
    if op==16: return 84
    if op==8: return al4(S+8+8*b[S+3]+16*u16(b,S+4)+2*(b[S+1]+b[S+2]))-S
    if op==7: n=u16(b,S+4); return al4(S+6+2*n)+32*n-S
    if op==5: n=u16(b,S+4); return al4(S+6+2*n)+(4*n if n!=1 else 0)-S+(12 if fl&8 else 0)
    if op==6: n=u16(b,S+4); return al4(S+6+2*n)+(4*n if n!=1 else 0)-S+(16 if fl&8 else 0)
    return None
