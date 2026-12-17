import sys, struct, collections, statistics
sys.path.insert(0,'pylibs'); sys.path.insert(0,'.')
from pe import parse
for name in ['mohpa.exe','mohpa_server.exe','mohpa_hag.dll','mohpa_setup.exe']:
    r=parse('extracted/'+name); d=open('extracted/'+name,'rb').read()
    secs={s['name']:s for s in r['sections']}
    text=secs['.text']; base=r['imagebase']+text['vaddr']
    blob=d[text['rawptr']:text['rawptr']+text['rawsize']]
    starts=[]
    i=0
    while i<len(blob):
        if blob[i]==0xCC:
            j=i
            while j<len(blob) and blob[j]==0xCC: j+=1
            if j-i>=2 and (base+j)%16==0 and j<len(blob): starts.append(base+j)
            i=j
        else: i+=1
    if base%16==0: starts=[base]+starts
    gaps=[b-a for a,b in zip(starts,starts[1:])]+[base+len(blob)-starts[-1]]
    # subtract trailing cc padding approx: gap includes padding before next
    print(f"\n== {name} boundary starts {len(starts)}")
    print(' gap median',statistics.median(gaps),'mean',round(statistics.mean(gaps),1),
          'p10',sorted(gaps)[len(gaps)//10],'p90',sorted(gaps)[9*len(gaps)//10],'max',max(gaps))
    print(' gap buckets', {k:sum(1 for g in gaps if g<=k) for k in [16,32,48,64,96,128,256,512,1024]})
    print(' first bytes',collections.Counter(blob[s-base:s-base+3].hex() for s in starts).most_common(15))
    print(' first byte',collections.Counter(hex(blob[s-base]) for s in starts).most_common(12))
    # ret-ending: byte before padding run?
    # sample disasm of first few starts and some random
    from capstone import Cs,CS_ARCH_X86,CS_MODE_32
    md=Cs(CS_ARCH_X86,CS_MODE_32)
    for s in starts[:3]+starts[len(starts)//2:len(starts)//2+2]:
        ins=list(md.disasm(blob[s-base:s-base+32],s))[:5]
        print(hex(s),'; '.join(f"{x.mnemonic} {x.op_str}" for x in ins))
