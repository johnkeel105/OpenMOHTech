import sys, pickle, collections
sys.path.insert(0,'pylibs'); sys.path.insert(0,'.')
from func_census import Bin

def pad_info(b,va,pad):
    i=va-b.base-1; n=0
    while i>=0 and b.blob[i]==pad: n+=1; i-=1
    return n,(b.blob[i] if i>=0 else None)

for name in ['mohpa.exe','mohpa_hag.dll']:
    b=Bin(name); c=pickle.load(open(name+'.census.pkl','rb'))
    ex={v for v in b.exports.values() if b.base<=v<b.end}
    for label,targets in [('exports',ex),('calls',set(c['calls']))]:
        z=[v for v in targets if v>b.base and b.byte(v-1)==0]
        print(name,label,'prec00',len(z),'runlen',collections.Counter(pad_info(b,v,0)[0] for v in z).most_common(8),
              'before',collections.Counter(hex(pad_info(b,v,0)[1]) for v in z).most_common(8))
    # candidate: aligned, zero run>=1, byte before run c3
    cand=set(); blob=b.blob; i=0
    while i<len(blob):
        if blob[i]==0:
            j=i
            while j<len(blob) and blob[j]==0: j+=1
            if (b.base+j)%16==0 and j<len(blob) and i>0 and blob[i-1]==0xC3:
                cand.add(b.base+j)
            i=j
        else: i+=1
    print(name,'ret+zero-pad aligned candidates',len(cand),
          'export hit',len(cand&ex),'call hit',len(cand&set(c['calls'])))
    # mixed CC/00 padding?
    cand2=set(); i=0
    while i<len(blob):
        if blob[i] in (0xCC,0x00,0x90):
            j=i
            while j<len(blob) and blob[j] in (0xCC,0x00,0x90): j+=1
            if j-i>=2 and (b.base+j)%16==0 and j<len(blob): cand2.add(b.base+j)
            i=j
        else: i+=1
    print(name,'mixed pad>=2 aligned',len(cand2),'export hit',len(cand2&ex),'call hit',len(cand2&set(c['calls'])))
