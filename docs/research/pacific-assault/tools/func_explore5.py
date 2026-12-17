import sys, pickle, collections
sys.path.insert(0,'pylibs'); sys.path.insert(0,'.')
from func_census import Bin
for name in ['mohpa.exe','mohpa_hag.dll']:
    b=Bin(name)
    # padding runs of CC, 00, 90 ending aligned16
    for pad in [0xCC,0x00,0x90]:
        starts=[]; i=0; blob=b.blob
        while i<len(blob):
            if blob[i]==pad:
                j=i
                while j<len(blob) and blob[j]==pad: j+=1
                if (b.base+j)%16==0 and j<len(blob): starts.append((b.base+j,j-i))
                i=j
            else: i+=1
        print(name,hex(pad),'runs ending aligned',len(starts),'runlen>=2',sum(l>=2 for _,l in starts),
              'len dist',collections.Counter(l for _,l in starts).most_common(6))
    # byte before CC run for boundary starts
    prec=collections.Counter()
    for s in b.boundary[1:]:
        i=s-b.base-1
        while i>=0 and b.blob[i]==0xCC: i-=1
        prec[hex(b.blob[i])]+=1
    print(name,'byte before CC padding',prec.most_common(12))
    # sample unreferenced B functions disasm
    c=pickle.load(open(name+'.census.pkl','rb'))
    ref=set(c['calls'])|set(c['ptrs'])|set(c['imm'])
    un=[s for s in b.boundary if s not in ref]
    from capstone import Cs,CS_ARCH_X86,CS_MODE_32
    md=Cs(CS_ARCH_X86,CS_MODE_32)
    for s in un[::max(1,len(un)//6)][:6]:
        ins=list(md.disasm(b.bytes_at(s,48),s))[:6]
        print(' ',hex(s),'; '.join(f"{x.mnemonic} {x.op_str}" for x in ins))
