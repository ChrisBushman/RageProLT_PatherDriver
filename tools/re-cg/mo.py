import struct,sys
from capstone import *
class M:
    def __init__(s,p):
        s.d=open(p,'rb').read(); d=s.d
        ncmds=struct.unpack('>I',d[16:20])[0]; o=28; s.segs=[]; s.syms=[]
        for _ in range(ncmds):
            c,sz=struct.unpack('>II',d[o:o+8])
            if c==1:
                name=d[o+8:o+24].rstrip(b'\0'); va,vs,fo,fs=struct.unpack('>IIII',d[o+24:o+40]); s.segs.append((name,va,vs,fo,fs))
            if c==2:
                so,ns,sto,sts=struct.unpack('>IIII',d[o+8:o+24])
                for i in range(ns):
                    n_strx,t,sect,desc,val=struct.unpack('>IBBhI',d[so+i*12:so+i*12+12])
                    e=d.index(b'\0',sto+n_strx); nm=d[sto+n_strx:e].decode('latin1')
                    if nm and (t&0xe)==0xe: s.syms.append((val,nm))
            o+=sz
        s.syms.sort()
    def read(s,va,n):
        for name,sva,vs,fo,fs in s.segs:
            if sva<=va<sva+vs and fs: return s.d[fo+va-sva:fo+va-sva+n]
    def sym(s,va):
        import bisect
        i=bisect.bisect_right(s.syms,(va,'\xff'))-1
        return s.syms[i] if i>=0 else None
    def find(s,pat): return [(v,n) for v,n in s.syms if pat in n]
