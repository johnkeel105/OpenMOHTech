#!/usr/bin/env python3
"""Final attribution v3 + CSV export + stats."""
import sys, pickle, collections, bisect, csv, json, statistics
sys.path.insert(0,'pylibs'); sys.path.insert(0,'.')
from func_census import Bin
from func_attribute import attribute
from func_attribute2 import vtable_runs

REGIONS={
 'mohpa.exe':[(0x581000,0x781000,'fgame (entities/AI/script)'),
   (0x781000,0x801000,'renderer'),
   (0x801000,0x891000,'Granny glue/model'),
   (0x931000,0xa01000,'Havok (middleware)'),
   (0xa01000,0xac1000,'D3DX+zlib/libpng (middleware)'),
   (0xac1000,0xb11000,'FESL/net/CRT (mixed)'),
   (0xb11000,0xbb4399,'registration/thunks/static-init')],
 'mohpa_server.exe':[(0x501000,0x701000,'fgame (entities/AI/script)'),
   (0x701000,0x781000,'renderer'),
   (0x781000,0x881000,'Granny glue/model + physics glue'),
   (0x8c1000,0x981000,'Havok (middleware)'),
   (0x981000,0xa41000,'D3DX+zlib/libpng (middleware)'),
   (0xa41000,0xa81000,'FESL/net/CRT (mixed)'),
   (0xa81000,0xb16000,'registration/thunks/static-init')],
 'mohpa_hag.dll':[(0x10001000,0x10041400,'Granny (middleware)')],
}

def classify(b,s,size,f):
    raw=b.bytes_at(s,8)
    if raw[:3]==b'\x6a\xff\x68': return 'seh_funclet'
    if raw[:3]==b'\x8b\x4d\xf0' and size<=32: return 'adjustor_thunk'
    if f['first'] and f['first'][0]=='jmp' and size<=8: return 'jmp_thunk'
    if size<=16: return 'tiny'
    return 'normal'

def final(name,outcsv):
    b,c,result0,anchors=attribute(name)
    funcs=c['funcs']; starts=sorted(funcs); ev=c['evidence']
    label={s:anchors[s][0] for s in anchors}
    kind={s:'anchored' for s in anchors}
    evid={s:anchors[s][1] for s in anchors}
    # vtable + thunk propagation only (strong)
    runs=vtable_runs(b,funcs)
    neighbours=collections.defaultdict(set)
    for r in runs:
        for i,v in enumerate(r):
            for u in r[max(0,i-8):i+9]:
                if u!=v: neighbours[v].add(u)
    for round_ in range(4):
        added=0
        for s in starts:
            if s in label: continue
            votes=collections.Counter()
            for v in neighbours.get(s,()):
                if v in label: votes[label[v]]+=1
            for t in funcs[s]['tail_jmps']:
                if t in label: votes[label[t]]+=4
            if votes:
                bucket,n=votes.most_common(1)[0]; tot=sum(votes.values())
                if tot>=3 and n/tot>=0.7:
                    label[s]=bucket; kind[s]='propagated'; evid[s]=f'vtable/thunk votes {n}/{tot}'; added+=1
        if not added: break
    # region inference
    for s in starts:
        if s in label: continue
        for lo,hi,bucket in REGIONS.get(name,[]):
            if lo<=s<hi:
                label[s]=bucket; kind[s]='range-inferred'; evid[s]=f'link-order region {hex(lo)}-{hex(hi)}'
                break
    # 4KB window from anchors
    WIN=4096; win=collections.defaultdict(collections.Counter)
    for s,bk in anchors.items(): win[(s-b.base)//WIN][bk[0]]+=1
    for s in starts:
        if s in label: continue
        w=win.get((s-b.base)//WIN)
        if w and sum(w.values())>=10:
            bucket,n=w.most_common(1)[0]
            if n/sum(w.values())>=0.65:
                label[s]=bucket; kind[s]='range-inferred'; evid[s]=f'4KB window anchors {n}/{sum(w.values())}'
    def size(s):
        i=bisect.bisect_right(starts,s)
        end=starts[i] if i<len(starts) else b.end
        while end>s and b.byte(end-1)==0xCC: end-=1
        return end-s
    rows=[]
    for s in starts:
        f=funcs[s]; sz=size(s); cls=classify(b,s,sz,f)
        e=ev[s]
        tier='A' if e & {'call','ptr','imm','export','entry','tail_jmp'} else ('B' if e & {'boundary_cc','ret_adjacent'} else 'C')
        rows.append(dict(address=hex(s),size=sz,evidence='+'.join(sorted(e)),tier=tier,
            **{'class':cls},thunk=1 if cls in ('jmp_thunk','adjustor_thunk') else 0,
            subsystem=label.get(s,'unattributed'),attribution=kind.get(s,'unattributed'),
            attribution_evidence=evid.get(s,''),insns=f['insns'],rets=f['rets'],
            str_refs='; '.join(b.strings[v][:60] for v in list(f['str_refs'])[:4]),
            import_calls='; '.join(f'{d}!{fn}' for d,fn in sorted(f['import_calls'])[:4])))
    with open(outcsv,'w',newline='') as fh:
        w=csv.DictWriter(fh,fieldnames=list(rows[0].keys())); w.writeheader(); w.writerows(rows)
    # stats
    sizes=[r['size'] for r in rows]
    by=collections.defaultdict(lambda:dict(n=0,bytes=0,thunks=0,kinds=collections.Counter()))
    for r in rows:
        d=by[r['subsystem']]; d['n']+=1; d['bytes']+=r['size']; d['thunks']+=r['thunk']; d['kinds'][r['attribution']]+=1
    stats=dict(name=name,total=len(rows),text_bytes=len(b.blob),
        tiers=dict(collections.Counter(r['tier'] for r in rows)),
        classes=dict(collections.Counter(r['class'] for r in rows)),
        size_median=statistics.median(sizes),size_mean=round(statistics.mean(sizes),1),
        size_buckets={str(k):sum(x<=k for x in sizes) for k in [8,16,32,64,128,256,1024]},
        largest=sorted(((r['size'],r['address']) for r in rows),reverse=True)[:5],
        visited=sum(c['visited']),visited_pct=round(100*sum(c['visited'])/len(b.blob),1),
        buckets={k:dict(n=v['n'],bytes=v['bytes'],thunks=v['thunks'],kinds=dict(v['kinds']))
                 for k,v in sorted(by.items(),key=lambda kv:-kv[1]['n'])})
    print(json.dumps(stats,indent=1))
    return stats

if __name__=='__main__':
    allstats={}
    for name,out in [('mohpa.exe','mohpa-functions.csv'),
                     ('mohpa_server.exe','mohpa_server-functions.csv'),
                     ('mohpa_hag.dll','mohpa_hag-functions.csv')]:
        allstats[name]=final(name,out)
    json.dump(allstats,open('func-stats.json','w'),indent=1)
