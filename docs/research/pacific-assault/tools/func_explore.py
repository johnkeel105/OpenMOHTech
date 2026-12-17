import sys, struct, collections
sys.path.insert(0,'pylibs'); sys.path.insert(0,'.')
from pe import parse
from capstone import Cs, CS_ARCH_X86, CS_MODE_32

for name in ['mohpa.exe','mohpa_server.exe','mohpa_hag.dll','mohpa_setup.exe']:
    r=parse('extracted/'+name); d=open('extracted/'+name,'rb').read()
    secs={s['name']:s for s in r['sections']}
    text=secs['.text']; base=r['imagebase']+text['vaddr']
    blob=d[text['rawptr']:text['rawptr']+text['rawsize']]
    print(f"\n== {name} base={hex(r['imagebase'])} entry={hex(r['imagebase']+r['entry'])} text {hex(base)}+{len(blob)}")
    for s in r['sections']: print(' ',s['name'],hex(r['imagebase']+s['vaddr']),hex(s['vsize']),s['rawsize'])
    # int3 runs
    runs=[]; i=0
    while i<len(blob):
        if blob[i]==0xCC:
            j=i
            while j<len(blob) and blob[j]==0xCC: j+=1
            runs.append((i,j-i)); i=j
        else: i+=1
    big=[x for x in runs if x[1]>=2]
    print(' int3 runs>=1',len(runs),'bytes',sum(x[1] for x in runs),'runs>=2',len(big),'bytes',sum(x[1] for x in big),
          'runlen dist',collections.Counter(x[1] for x in big).most_common(12))
    print('  after-run alignment mod16',collections.Counter((base+i+l)%16 for i,l in big).most_common())
    print('  after-run alignment mod4',collections.Counter((base+i+l)%4 for i,l in big).most_common())
    # pointer sweep rdata/data
    lo,hi=base,base+len(blob)
    ptrs=collections.Counter(); ptrvals=set()
    for sname in ['.rdata','.data','.CRT']:
        s=secs.get(sname)
        if not s: continue
        sb=d[s['rawptr']:s['rawptr']+s['rawsize']]
        for off in range(0,len(sb)-3,4):
            v=struct.unpack_from('<I',sb,off)[0]
            if lo<=v<hi: ptrs[sname]+=1; ptrvals.add(v)
    print(' aligned ptrs into .text',dict(ptrs),'unique targets',len(ptrvals))
    # naive E8 scan
    e8=set(); e8n=0; e9=set()
    for i in range(len(blob)-5):
        if blob[i] in (0xE8,0xE9):
            t=base+i+5+struct.unpack_from('<i',blob,i+1)[0]
            if lo<=t<hi:
                if blob[i]==0xE8: e8.add(t); e8n+=1
                else: e9.add(t)
    print(' naive E8 sites',e8n,'unique targets',len(e8),'E9 unique',len(e9))
    # how many E8 targets preceded by CC / aligned
    def prec(t):
        o=t-base
        return blob[o-1]==0xCC if o>0 else False
    print('  E8 targets prec CC',sum(prec(t) for t in e8),'aligned16',sum(t%16==0 for t in e8),'aligned4',sum(t%4==0 for t in e8))
    print('  ptr targets prec CC',sum(prec(t) for t in ptrvals),'aligned16',sum(t%16==0 for t in ptrvals))
    # linear sweep
    md=Cs(CS_ARCH_X86,CS_MODE_32); md.skipdata=True
    n=0; skip=0; calls=set(); jmps=set(); rets=0
    for ins in md.disasm(blob,base):
        n+=1
        if ins.mnemonic=='.byte': skip+=1
        elif ins.mnemonic=='call' and ins.operands and ins.operands[0].type==2: pass
    print(' linear sweep insns',n,'skipdata',skip)
