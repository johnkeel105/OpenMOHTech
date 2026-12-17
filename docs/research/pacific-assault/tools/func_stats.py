import sys, pickle, collections, statistics, bisect
sys.path.insert(0,'pylibs'); sys.path.insert(0,'.')
from func_census import Bin
for name in ['mohpa.exe','mohpa_server.exe','mohpa_hag.dll']:
    b=Bin(name); c=pickle.load(open(name+'.funcs.pkl','rb'))
    funcs=c['funcs']; ev=c['evidence']
    starts=sorted(funcs)
    def size(s):
        i=bisect.bisect_right(starts,s)
        end=starts[i] if i<len(starts) else b.end
        while end>s and b.byte(end-1)==0xCC: end-=1
        return end-s
    tiers={}
    for s in starts:
        e=ev[s]
        if e & {'call','ptr','imm','export','entry','tail_jmp'}: t='A referenced'
        elif e & {'boundary_cc','ret_adjacent'}: t='B boundary-only'
        else: t='C prologue-only'
        tiers.setdefault(t,[]).append(s)
    print(f"\n== {name} total {len(starts)}")
    for t,ss in sorted(tiers.items()):
        sizes=[size(s) for s in ss]
        print(f" {t}: {len(ss)} medianSize={statistics.median(sizes)} mean={statistics.mean(sizes):.0f} "
              f"rets0={sum(funcs[s]['rets']==0 for s in ss)} insns<=3={sum(funcs[s]['insns']<=3 for s in ss)} "
              f"first={collections.Counter(funcs[s]['first'][0] if funcs[s]['first'] else None for s in ss).most_common(5)}")
    sizes=[size(s) for s in starts]
    print(' size median',statistics.median(sizes),'mean',round(statistics.mean(sizes),1),
          'buckets',{k:sum(x<=k for x in sizes) for k in [8,16,32,64,128,256,1024]})
    print(' largest',sorted(((size(s),hex(s)) for s in starts),reverse=True)[:8])
    # thunks: first jmp, size<=8
    th=[s for s in starts if funcs[s]['first'] and funcs[s]['first'][0]=='jmp' and size(s)<=8]
    print(' jmp thunks <=8B',len(th))
    seh=[s for s in starts if b.bytes_at(s,3)==b'\x6a\xff\x68']
    print(' SEH prologue 6aff68',len(seh))
    # unvisited nonCC runs
    vis=c['visited']; runs=[]; i=0
    while i<len(vis):
        if not vis[i] and b.blob[i]!=0xCC:
            j=i
            while j<len(vis) and not vis[j] and b.blob[j]!=0xCC: j+=1
            runs.append((j-i,b.base+i)); i=j
        else: i+=1
    runs.sort(reverse=True)
    print(' unvisited nonCC runs',len(runs),'bytes',sum(r[0] for r in runs),'largest',[(r[0],hex(r[1])) for r in runs[:10]])
