import sys, pickle, collections
sys.path.insert(0,'pylibs'); sys.path.insert(0,'.')
from func_census import Bin

def pad_starts(b,pad,minlen=1):
    starts=set(); blob=b.blob; i=0
    if b.base%16==0: starts.add(b.base)
    while i<len(blob):
        if blob[i]==pad:
            j=i
            while j<len(blob) and blob[j]==pad: j+=1
            if j-i>=minlen and (b.base+j)%16==0 and j<len(blob): starts.add(b.base+j)
            i=j
        else: i+=1
    return starts

for name in ['mohpa.exe','mohpa_server.exe','mohpa_hag.dll']:
    b=Bin(name); c=pickle.load(open(name+'.census.pkl','rb'))
    cc1=pad_starts(b,0xCC,1); cc2=pad_starts(b,0xCC,2)
    zero2=pad_starts(b,0x00,2); zero1=pad_starts(b,0x00,1)
    calls=set(c['calls']); ptrs=set(c['ptrs']); imm=set(c['imm'])
    ex={v for v in b.exports.values() if b.base<=v<b.end}
    for label,S in [('cc>=2',cc2),('cc>=1',cc1),('cc>=1|zero>=2',cc1|zero2),('cc>=1|zero>=1',cc1|zero1)]:
        print(name,label,len(S),'call recall',f"{len(calls&S)}/{len(calls)}",
              'export recall',f"{len(ex&S)}/{len(ex)}" if ex else '-',
              'aligned ptr recall',f"{len({v for v in ptrs if v%16==0}&S)}/{sum(v%16==0 for v in ptrs)}")
    cand=cc1|zero2|calls|ex|{b.entry}|{v for v in ptrs if v%16==0}|{v for v in imm if v%16==0}
    print(name,'union cand',len(cand))
