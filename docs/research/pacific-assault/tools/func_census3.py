#!/usr/bin/env python3
"""Fast census: objdump linear insns + FIFO recursive traversal from strong seeds."""
import sys, struct, collections, pickle, re, subprocess, bisect
sys.path.insert(0,'pylibs'); sys.path.insert(0,'.')
from func_census import Bin
from func_census2 import pad_starts, ret_adjacent

LINE=re.compile(r'^\s*([0-9a-f]+):\t(\S+)\s*(.*?)\s*$')
HEX=re.compile(r'0x[0-9a-f]+')

def linear_insns(b,name):
    out=subprocess.run(['objdump','-d','-M','intel','--no-show-raw-insn','extracted/'+name],
                       capture_output=True,text=True).stdout
    addrs=[]; mnems=[]; info={}  # idx -> dict(call=,branch=,strs=[],imports=[],imm_text=[])
    for line in out.splitlines():
        m=LINE.match(line)
        if not m: continue
        va=int(m.group(1),16); mn=m.group(2); ops=m.group(3)
        if not (b.base<=va<b.end): continue
        idx=len(addrs); addrs.append(va); mnems.append(mn)
        if mn=='int3': continue
        vals=[int(x,16) for x in HEX.findall(ops)]
        d={}
        if mn=='call' and vals and b.base<=vals[0]<b.end and ops.startswith('0x'):
            d['call']=vals[0]
        elif mn.startswith('j') and vals and b.base<=vals[0]<b.end and ops.startswith('0x'):
            d['branch']=vals[0]
        strs=[v for v in vals if v in b.strings]
        if strs: d['strs']=strs
        imps=[b.iat[v] for v in vals if v in b.iat]
        if imps and mn in ('call','jmp'): d['imports']=imps
        imm=[v for v in vals if b.base<=v<b.end and mn not in ('call',) and not mn.startswith('j')]
        if imm: d['imm_text']=imm
        if d: info[idx]=d
    return addrs,mnems,info

class Census:
    def __init__(self,b,name):
        self.b=b
        self.addrs,self.mnems,self.info=linear_insns(b,name)
        self.idx={va:i for i,va in enumerate(self.addrs)}
        print(name,'linear insns',len(self.addrs),flush=True)
        self.visited=bytearray(len(b.blob))
        self.owner={}   # insn idx -> func start
        self.funcs={}
        self.evidence=collections.defaultdict(set)
        self.queue=collections.deque()
        self.queued=set()
    def add_candidate(self,va,ev):
        b=self.b
        if not (b.base<=va<b.end): return False
        new=va not in self.funcs
        if new:
            self.funcs[va]=dict(start=va,insns=0,bytes=0,rets=0,first=None,
                                str_refs=set(),import_calls=set(),call_targets=set(),
                                tail_jmps=set(),fallthrough_to=None,blocks=0)
        self.evidence[va].add(ev)
        if va not in self.queued:
            self.queued.add(va); self.queue.append((va,va))
        return new
    def traverse(self):
        b=self.b
        while self.queue:
            addr,owner=self.queue.popleft()
            i=self.idx.get(addr)
            if i is None or i in self.owner: continue
            if owner not in self.funcs: continue
            f=self.funcs[owner]; f['blocks']+=1
            while i<len(self.addrs):
                va=self.addrs[i]; mn=self.mnems[i]
                if i in self.owner: break
                if va!=owner and va in self.funcs and va!=addr:
                    f['fallthrough_to']=va; break
                if mn=='int3': break
                nxt=self.addrs[i+1] if i+1<len(self.addrs) else b.end
                size=nxt-va
                if size>32: size=32  # desync guard; real insn <=15, gap means data
                self.owner[i]=owner
                for k in range(va-b.base,min(va-b.base+size,len(self.visited))):
                    self.visited[k]=1
                if f['first'] is None and va==owner:
                    f['first']=(mn,b.bytes_at(va,min(size,8)).hex())
                f['insns']+=1; f['bytes']+=size
                d=self.info.get(i,{})
                if 'strs' in d: f['str_refs'].update(d['strs'])
                if 'imports' in d: f['import_calls'].update(d['imports'])
                if mn=='ret':
                    f['rets']+=1; break
                if 'call' in d:
                    t=d['call']; f['call_targets'].add(t); self.add_candidate(t,'call')
                if mn=='jmp':
                    t=d.get('branch')
                    if t is not None:
                        if t in self.funcs and t!=owner:
                            f['tail_jmps'].add(t); self.evidence[t].add('tail_jmp')
                        elif t in self.idx and self.idx[t] not in self.owner:
                            self.queue.append((t,owner))
                    break
                if mn.startswith('j'):
                    t=d.get('branch')
                    if t is not None and t not in self.funcs and t in self.idx and self.idx[t] not in self.owner:
                        self.queue.append((t,owner))
                if mn=='hlt': break
                i+=1
                if i<len(self.addrs) and self.addrs[i] in self.funcs and self.addrs[i]!=owner:
                    f['fallthrough_to']=self.addrs[i]; break
    def gap_scan(self):
        b=self.b; blob=b.blob
        prologues=[b'\x55\x8b\xec',b'\x56\x8b\xf1',b'\x53\x56\x57',b'\x56\x57',b'\x83\xec',
                   b'\x81\xec',b'\x6a\xff\x68',b'\x8b\x44\x24',b'\x8b\x4c\x24',b'\x8b\x54\x24',
                   b'\x53\x8b',b'\x51\x53',b'\x8b\xc1',b'\xa1',b'\xd9',b'\x64\xa1']
        added=[]; i=0; n=len(blob)
        while i<n:
            if self.visited[i] or blob[i]==0xCC:
                i+=1; continue
            j=i
            while j<n and not self.visited[j] and blob[j]!=0xCC: j+=1
            if j-i>=16:
                for k in range(i,j-4):
                    va=b.base+k
                    if va in self.funcs or va not in self.idx: continue
                    prev=blob[k-1] if k>0 else 0xCC
                    if not (va%16==0 or prev in (0xC3,0xCC,0x90) or (k>=3 and blob[k-3]==0xC2)):
                        continue
                    if any(blob[k:k+len(p)]==p for p in prologues):
                        if self.add_candidate(va,'prologue_scan'): added.append(va)
            i=j
        return added

def run(name):
    b=Bin(name)
    prev=pickle.load(open(name+'.census.pkl','rb'))
    ptrs=b.pointers()
    cen=Census(b,name)
    cen.add_candidate(b.entry,'entry')
    for nm,va in b.exports.items():
        if b.base<=va<b.end: cen.add_candidate(va,'export')
    for va in prev['calls']: cen.add_candidate(va,'call')
    for va in ptrs:
        if va%16==0: cen.add_candidate(va,'ptr')
    for va in prev['imm']:
        if va%16==0: cen.add_candidate(va,'imm')
    for va in pad_starts(b,0xCC,1): cen.add_candidate(va,'boundary_cc')
    for va in ret_adjacent(b): cen.add_candidate(va,'ret_adjacent')
    notinsn=sum(1 for va in cen.funcs if va not in cen.idx)
    print(name,'candidates',len(cen.funcs),'not linear-insn-boundary',notinsn,flush=True)
    cen.traverse()
    print(name,'visited',sum(cen.visited),f"{sum(cen.visited)/len(b.blob):.1%}",'funcs',len(cen.funcs),flush=True)
    for it in range(3):
        added=cen.gap_scan()
        print(name,f'gap_scan{it} added',len(added),flush=True)
        if not added: break
        cen.traverse()
        print(name,'visited',sum(cen.visited),f"{sum(cen.visited)/len(b.blob):.1%}",'funcs',len(cen.funcs),flush=True)
    pruned=[va for va in list(cen.funcs)
            if cen.funcs[va]['insns']==0 and not ({'export','entry'} & cen.evidence[va])]
    for va in pruned: del cen.funcs[va]
    unvis=[i for i in range(len(b.blob)) if not cen.visited[i]]
    cc=sum(1 for i in unvis if b.blob[i]==0xCC)
    print(name,'pruned',len(pruned),'remaining',len(cen.funcs),
          'unvisited',len(unvis),'CC',cc,'nonCC',len(unvis)-cc)
    print(name,'evidence',collections.Counter(e for va in cen.funcs for e in cen.evidence[va]).most_common())
    print(name,'only-boundary',sum(1 for va in cen.funcs if cen.evidence[va]<={'boundary_cc','ret_adjacent'}))
    with open(name+'.funcs.pkl','wb') as fh:
        pickle.dump(dict(funcs=cen.funcs,evidence={k:set(v) for k,v in cen.evidence.items()},
                         visited=bytes(cen.visited),pruned=pruned,
                         ptr_counts={k:len(v) for k,v in ptrs.items()}),fh)
    return cen

if __name__=='__main__':
    for name in sys.argv[1:]:
        run(name)
