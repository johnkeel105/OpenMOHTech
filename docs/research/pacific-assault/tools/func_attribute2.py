#!/usr/bin/env python3
"""Attribution v2: anchors + call-graph/vtable/thunk/window label propagation."""
import sys, pickle, collections, struct, bisect
sys.path.insert(0,'pylibs'); sys.path.insert(0,'.')
from func_census import Bin
from func_attribute import attribute

def vtable_runs(b,funcs):
    runs=[]
    for sname in ['.rdata','.data']:
        s=b.secs.get(sname)
        if not s: continue
        sb=b.d[s['rawptr']:s['rawptr']+s['rawsize']]
        cur=[]
        for off in range(0,len(sb)-3,4):
            v=struct.unpack_from('<I',sb,off)[0]
            if v in funcs: cur.append(v)
            else:
                if len(cur)>=4: runs.append(cur)
                cur=[]
        if len(cur)>=4: runs.append(cur)
    return runs

def propagate(name):
    b,c,result,anchors=attribute(name)
    funcs=c['funcs']; starts=sorted(funcs)
    label={s:anchors[s][0] for s in anchors}
    kind={s:'anchored' for s in anchors}
    evid={s:anchors[s][1] for s in anchors}
    # call graph edges
    fset=set(funcs)
    callees={s:set(funcs[s]['call_targets'])&fset for s in starts}
    callers=collections.defaultdict(set)
    for s,ts in callees.items():
        for t in ts: callers[t].add(s)
    # thunk targets
    thunk_tgt={}
    for s in starts:
        if funcs[s]['tail_jmps']:
            thunk_tgt[s]=next(iter(funcs[s]['tail_jmps']))
    runs=vtable_runs(b,funcs)
    # neighbour entries within +-8 slots of same run (vtable adjacency), capped
    neighbours=collections.defaultdict(set)
    for r in runs:
        for i,v in enumerate(r):
            for u in r[max(0,i-8):i+9]:
                if u!=v: neighbours[v].add(u)
    print(name,'vtable runs',len(runs),'entries',sum(len(r) for r in runs))
    for round_ in range(6):
        added=0
        for s in starts:
            if s in label: continue
            votes=collections.Counter()
            for t in callees[s]:
                if t in label: votes[label[t]]+=2
            for t in callers[s]:
                if t in label: votes[label[t]]+=1
            if s in thunk_tgt and thunk_tgt[s] in label:
                votes[label[thunk_tgt[s]]]+=4
            for v in neighbours.get(s,()):
                if v in label: votes[label[v]]+=1
            if votes:
                bucket,n=votes.most_common(1)[0]; tot=sum(votes.values())
                if tot>=3 and n/tot>=0.7:
                    label[s]=bucket; kind[s]=f'propagated r{round_}'
                    evid[s]=f'call/vtable votes {n}/{tot}'; added+=1
        print(name,f'round {round_} added {added} labeled {len(label)}/{len(starts)}')
        if not added: break
    # address window inference with labeled set, 4KB, purity>=0.65, >=10 labeled
    WIN=4096
    win=collections.defaultdict(collections.Counter)
    for s,bk in label.items(): win[(s-b.base)//WIN][bk]+=1
    added=0
    for s in starts:
        if s in label: continue
        w=win.get((s-b.base)//WIN)
        if w and sum(w.values())>=10:
            bucket,n=w.most_common(1)[0]
            if n/sum(w.values())>=0.65:
                label[s]=bucket; kind[s]='range-inferred'
                evid[s]=f'4KB window {n}/{sum(w.values())}'; added+=1
    print(name,'window added',added,'labeled',len(label),'/',len(starts))
    result={}
    for s in starts:
        if s in label: result[s]=(label[s],kind[s],evid[s])
        else: result[s]=('unattributed','unattributed','')
    with open(name+'.attrib.pkl','wb') as fh: pickle.dump(result,fh)
    return b,c,result

if __name__=='__main__':
    for name in sys.argv[1:]:
        b,c,result=propagate(name)
        funcs=c['funcs']; starts=sorted(funcs)
        def size(s):
            i=bisect.bisect_right(starts,s)
            end=starts[i] if i<len(starts) else b.end
            while end>s and b.byte(end-1)==0xCC: end-=1
            return end-s
        by=collections.defaultdict(lambda:[0,0,collections.Counter()])
        for s in starts:
            bucket,kind,_=result[s]
            by[bucket][0]+=1; by[bucket][1]+=size(s); by[bucket][2][kind.split()[0]]+=1
        print(f"\n== {name}")
        for bucket,(n,byts,kinds) in sorted(by.items(),key=lambda kv:-kv[1][0]):
            print(f" {bucket:32} {n:6} {n/len(starts):5.1%} bytes={byts:8} {dict(kinds)}")
