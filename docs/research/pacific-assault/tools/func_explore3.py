import sys, struct, collections
sys.path.insert(0,'pylibs'); sys.path.insert(0,'.')
from pe import parse
for name in ['mohpa.exe','mohpa_setup.exe']:
    r=parse('extracted/'+name); d=open('extracted/'+name,'rb').read()
    secs={s['name']:s for s in r['sections']}
    text=secs['.text']; base=r['imagebase']+text['vaddr']
    blob=d[text['rawptr']:text['rawptr']+text['rawsize']]
    starts=[base]; i=0
    while i<len(blob):
        if blob[i]==0xCC:
            j=i
            while j<len(blob) and blob[j]==0xCC: j+=1
            if j-i>=2 and (base+j)%16==0 and j<len(blob): starts.append(base+j)
            i=j
        else: i+=1
    gaps=sorted(((b-a,a,b) for a,b in zip(starts,starts[1:])),reverse=True)[:15]
    print(name,'largest gaps',[(g,hex(a)) for g,a,b in gaps])
    # density per 256k
    dens=collections.Counter((s-base)//262144 for s in starts)
    print(' starts per 256KB:',[dens[k] for k in sorted(dens)])
    # CC bytes per 256k
    ccd=collections.Counter()
    for i,b in enumerate(blob):
        if b==0xCC: ccd[i//262144]+=1
    print(' CC bytes per 256KB:',[ccd[k] for k in sorted(ccd)])
