import struct
B=0x08810000; TEXT_END=B+0x2b7904
img=open('/mnt/storage/re-tools/image/image_08810000.bin','rb').read()
rels=[tuple(map(int,l.split())) for l in open('/mnt/storage/re-tools/image/relocs.txt')]
w=lambda a:struct.unpack_from('<I',img,a)[0]
sext=lambda v:v-0x10000 if v&0x8000 else v
his=[a for a,t in rels if t==5]; los=[a for a,t in rels if t==6]
import bisect
his.sort()
found={}
for a in los:
    ins=w(a); op=ins>>26
    if op not in (0x09,0x0d): continue      # addiu / ori : address formation (not load/store)
    rs=(ins>>21)&31
    i=bisect.bisect_left(his,a)-1; steps=0; hi=None
    while i>=0 and steps<24 and a-his[i]<=160:
        h=w(his[i]); 
        if ((h>>16)&31)==rs and (h>>26)==0x0f: hi=h; break
        i-=1; steps+=1
    if hi is None: continue
    tgt=((hi&0xffff)<<16)+sext(ins&0xffff) if op==0x09 else ((hi&0xffff)<<16)|(ins&0xffff)
    tgt&=0xffffffff
    if B<=tgt<TEXT_END and tgt%4==0: found.setdefault(tgt,a)
fe={int(l.split()[0],16)+B for l in open('/mnt/storage/re-tools/census/functions.txt')}
new=sorted(t for t in found if t not in fe)
open('/mnt/storage/re-tools/image/code_ptr_targets.txt','w').write('\n'.join('%08x'%t for t in new))
print('code-pointer targets in text:',len(found),'not already function entries:',len(new)); print([hex(x) for x in new[:12]]); print('0x88fa4d0 found:',0x88fa4d0 in found)
