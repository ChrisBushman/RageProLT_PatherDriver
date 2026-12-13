import sys
from mo import M
from capstone import *
m=M('CoreGraphics')
cs=Cs(CS_ARCH_PPC,CS_MODE_32|CS_MODE_BIG_ENDIAN)
def dis(name_or_addr,maxn=400):
    if isinstance(name_or_addr,str):
        a=[v for v,n in m.syms if n==name_or_addr][0]
    else: a=name_or_addr
    nxt=[v for v,n in m.syms if v>a]; end=min(nxt) if nxt else a+0x400
    end=min(end,a+maxn*4)
    code=m.read(a,end-a)
    for i in cs.disasm(code,a):
        t=''
        if i.mnemonic in('bl','b') and i.op_str.startswith('0x'):
            s=m.sym(int(i.op_str,16)); t='  ; '+s[1] if s else ''
        print('%x: %s %s%s'%(i.address,i.mnemonic,i.op_str,t))
if __name__=='__main__':
    dis(sys.argv[1] if not sys.argv[1].startswith('0x') else int(sys.argv[1],16))
