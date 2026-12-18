import struct,sys
f=open(sys.argv[1],'rb').read()
shoff,=struct.unpack_from('<I',f,0x20); shentsize,shnum,shstr=struct.unpack_from('<HHH',f,0x2e)
secs=[]
for i in range(shnum):
    n,t,fl,a,o,s,l,inf,al,es=struct.unpack_from('<10I',f,shoff+i*40); secs.append((n,t,fl,a,o,s))
so=secs[shstr][4]
def nm(o):
    e=f.index(b'\0',so+o); return f[so+o:e].decode()
S={nm(s[0]) if True else '':s for s in secs}
byname=[(nm(s[0]),s) for s in secs]
stubs=[(n,s) for n,s in byname if n.startswith('.sceStub.text')]
nid=[s for n,s in byname if n=='.rodata.sceNid'][0]
nids=struct.unpack_from('<%dI'%(nid[5]//4),f,nid[4])
# stub names ".sceStub.text.<lib>"
idx=0;tot=0
out=[]
# lib.stub entries (20 bytes: name,ver,flags,entlen,varcnt,funccnt,nids,stubs) -> use .lib.stub
ls=[s for n,s in byname if n=='.lib.stub'][0]
print('stub sections',len(stubs),'nid words',len(nids),'.lib.stub size',hex(ls[5]))
for n,s in stubs:
    cnt=s[5]//8
    print(f"{n[len('.sceStub.text.'):]:32s} funcs={cnt}")
    tot+=cnt
print('total imported functions',tot)
