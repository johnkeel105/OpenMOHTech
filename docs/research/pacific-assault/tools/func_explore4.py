import sys, pickle, collections
sys.path.insert(0,'pylibs'); sys.path.insert(0,'.')
from func_census import Bin
for name in ['mohpa.exe','mohpa_hag.dll']:
    b=Bin(name); B=set(b.boundary)
    c=pickle.load(open(name+'.census.pkl','rb'))
    calls=c['calls']; ptrs=c['ptrs']; imm=c['imm']
    ref=set(calls)|set(ptrs)|set(imm)
    print(f"\n== {name} B={len(B)} B-referenced(call/ptr/imm)={len(B&ref)} B-unreferenced={len(B-ref)}")
    # size dist of unreferenced
    starts=b.boundary
    sizes={s:(starts[i+1]-s if i+1<len(starts) else b.end-s) for i,s in enumerate(starts)}
    un=[sizes[s] for s in B-ref]
    print(' unref size <=32:',sum(x<=32 for x in un),'<=64:',sum(x<=64 for x in un))
    # first insn of unref
    print(' unref first:',collections.Counter(c['ev'][s]['first'][:1] for s in list(B-ref)[:100000] if c['ev'][s]['first']).most_common(8))
    if b.exports:
        ex=[v for v in b.exports.values() if b.base<=v<b.end]
        notb=[v for v in ex if v not in B]
        print(f" exports code={len(ex)} notB={len(notb)} aligned16={sum(v%16==0 for v in notb)}")
        print('  prec byte',collections.Counter(hex(b.byte(v-1)) for v in notb if v>b.base).most_common(8))
        print('  first bytes',collections.Counter(b.bytes_at(v,2).hex() for v in notb).most_common(10))
        print('  notB in calls',sum(v in calls for v in notb))
    notb=[v for v in calls if v not in B]
    print(f" call-notB={len(notb)} prec bytes",collections.Counter(hex(b.byte(v-1)) for v in notb if v>b.base).most_common(8))
    print('  addr density per 256k of call-notB:',sorted(collections.Counter((v-b.base)//262144 for v in notb).items()))
    # union candidates
    cand=set(B)|set(calls)|{v for v in b.exports.values() if b.base<=v<b.end}
    cand|={v for v in ptrs if v%16==0}
    cand|={v for v in imm if v%16==0}
    print(' union B+calls+exports+aligned ptr/imm =',len(cand))
