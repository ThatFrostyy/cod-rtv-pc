import struct
B=0x08810000          # 64KB-aligned: LO16 untouched, HI16 += B>>16
SZ_TEXT_END=0x3d9df8
img=bytearray(open('/mnt/storage/re-tools/image/image_base0.bin','rb').read())
rels=[tuple(map(int,l.split())) for l in open('/mnt/storage/re-tools/image/relocs.txt')]
rd=lambda a:struct.unpack_from('<I',img,a)[0]
def wr(a,v): struct.pack_into('<I',img,a,v&0xffffffff)
bad=[];n={2:0,4:0,5:0,6:0}
for a,t in rels:
    n[t]+=1
    w=rd(a)
    if t==2:
        if w>=SZ_TEXT_END: bad.append(('w32',a,hex(w)))
        wr(a,w+B)
    elif t==4:
        tgt=(w&0x3ffffff)<<2
        if tgt>=SZ_TEXT_END: bad.append(('j26',a,hex(tgt)))
        wr(a,(w&0xfc000000)|(((tgt+B)>>2)&0x3ffffff))
    elif t==5:
        wr(a,(w&0xffff0000)|(((w&0xffff)+(B>>16))&0xffff))
    # t==6 LO16: unchanged
open('/mnt/storage/re-tools/image/image_08810000.bin','wb').write(img)
print(n,'suspicious',len(bad),bad[:8])
