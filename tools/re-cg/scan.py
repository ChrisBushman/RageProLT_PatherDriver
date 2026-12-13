import sys,re
from mo import M
from capstone import *
m=M('CoreGraphics')
cs=Cs(CS_ARCH_PPC,CS_MODE_32|CS_MODE_BIG_ENDIAN)
text=[s for s in m.segs if s[0]==b'__TEXT'][0]
_,va,vs,fo,fs=text
code=m.d[fo:fo+fs]
cs.skipdata=True
out=[]
for i in cs.disasm(code,va):
    out.append(i)
import pickle
pat=sys.argv[1]
for i in out:
    if re.search(pat,i.mnemonic+' '+i.op_str):
        s=m.sym(i.address); print('%x %s %s   [%s]'%(i.address,i.mnemonic,i.op_str,s[1] if s else ''))
