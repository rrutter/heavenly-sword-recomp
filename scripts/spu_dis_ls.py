import sys,struct
sys.path.insert(0,'ps3recomp/tools')
from spu_disasm import spu_decode
ls=open(sys.argv[1],'rb').read()
lo,hi=int(sys.argv[2],16),int(sys.argv[3],16)
for a in range(lo,hi,4):
    d=spu_decode(struct.unpack('>I',ls[a:a+4])[0],a); print(f'{a:05X} {d.mnemonic} {d.operands}')
