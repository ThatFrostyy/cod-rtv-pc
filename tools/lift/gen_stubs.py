import re,struct,glob,sys
B=0x08810000
img=open('/mnt/storage/re-tools/image/image_08810000.bin','rb').read()
rd=lambda a:struct.unpack_from('<I',img,a)[0]
# NID -> name from PPSSPP tables (names only; used as reference table)
nid2name={}
for fn in glob.glob('/mnt/storage/re-tools/nids/*.cpp'):
    for m in re.finditer(r'\{\s*0[xX]([0-9A-Fa-f]{8})\s*,\s*[^"\n]*?"(\w+)"',open(fn,errors='ignore').read()):
        nid2name.setdefault(int(m.group(1),16),m.group(2))
# parse .lib.stub: 20-byte records at 0x2ca338, size 0x21c
LS,LSZ=0x2ca338,0x21c
out=[];unres=[]
for o in range(LS,LS+LSZ,20):
    nameptr=rd(o)-B
    e=img.index(b'\0',nameptr); lib=img[nameptr:e].decode()
    ver,flags=struct.unpack_from('<HH',img,o+4)
    entlen,varc,funcc=struct.unpack_from('<BBH',img,o+8)
    nidp=rd(o+12)-B; stubp=rd(o+16)  # stub addr is guest addr
    for i in range(funcc):
        nid=rd(nidp+4*i); sa=stubp+8*i
        nm=nid2name.get(nid)
        if nm is None: unres.append((lib,hex(nid)))
        out.append((sa,lib,nid,nm or ('unk_%08X'%nid)))
out.sort()
assert all(out[i][0]==0x08810000+0x2b7904+8*i for i in range(len(out))), 'stubs not contiguous'
with open('/mnt/storage/CoD Roads To Victory/port/gen/stubs.c','w') as f:
    f.write('#include "rtv_rt.h"\n#include "rtv_hle.h"\nconst StubInfo g_stubs[] = {\n')
    for sa,lib,nid,nm in out: f.write('  {0x%08xu, "%s", 0x%08xu, "%s"},\n'%(sa,lib,nid,nm))
    f.write('};\nconst unsigned g_stubs_n = %d;\n'%len(out))
print('stubs',len(out),'unresolved',len(unres),unres[:20])
open('/mnt/storage/re-tools/image/imports.txt','w').write('\n'.join('%08x %s %08x %s'%x for x in out))
