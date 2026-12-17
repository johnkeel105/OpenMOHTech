#!/usr/bin/env python3
"""Recursive-traversal function census + evidence + string/import refs per function."""
import sys, struct, collections, pickle, bisect, re
sys.path.insert(0,'pylibs'); sys.path.insert(0,'.')
from func_census import Bin
from capstone import Cs, CS_ARCH_X86, CS_MODE_32
from capstone.x86 import X86_OP_IMM, X86_OP_MEM

def pad_starts(b,pad=0xCC,minlen=1):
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

def ret_adjacent(b):
    """aligned VA immediately after C3 or C2 imm16"""
    out=set(); blob=b.blob
    for i in range(len(blob)):
        va=b.base+i
        if va%16: continue
        if i>=1 and blob[i-1]==0xC3: out.add(va)
        elif i>=3 and blob[i-3]==0xC2 and blob[i-1]==0: out.add(va)
    return out

class Census:
    def __init__(self,b):
        self.b=b
        self.md=Cs(CS_ARCH_X86,CS_MODE_32); self.md.detail=True
        self.visited=bytearray(len(b.blob))
        self.insn_starts=set()
        self.funcs={}   # start -> dict
        self.evidence=collections.defaultdict(set)
        self.queue=[]   # (addr, owner)
        self.queued=set()
    def add_candidate(self,va,ev,queue=True):
        b=self.b
        if not (b.base<=va<b.end): return False
        new=va not in self.funcs
        if new:
            self.funcs[va]=dict(start=va,insns=0,bytes=0,rets=0,first=None,
                                str_refs=set(),import_calls=set(),call_targets=set(),
                                tail_jmps=set(),fallthrough_to=None,blocks=0)
        self.evidence[va].add(ev)
        if queue and va not in self.queued:
            self.queued.add(va); self.queue.append((va,va))
        return new
    def traverse(self):
        b=self.b; md=self.md
        while self.queue:
            addr,owner=self.queue.pop()
            if addr in self.insn_starts: continue
            if owner not in self.funcs: continue
            f=self.funcs[owner]; f['blocks']+=1
            code=b.bytes_at(addr,min(b.end-addr,65536))
            for ins in md.disasm(code,addr):
                va=ins.address
                if va in self.insn_starts: break
                if va!=owner and va in self.funcs and va!=addr:
                    f['fallthrough_to']=va; break
                if ins.mnemonic=='int3': break
                self.insn_starts.add(va)
                for k in range(ins.size):
                    if va-b.base+k < len(self.visited): self.visited[va-b.base+k]=1
                if f['first'] is None and va==owner:
                    f['first']=(ins.mnemonic,ins.op_str,ins.size,ins.bytes.hex())
                f['insns']+=1; f['bytes']+=ins.size
                nxt=va+ins.size
                # operands
                for op in ins.operands:
                    if op.type==X86_OP_IMM:
                        v=op.imm & 0xffffffff
                        if v in b.strings: f['str_refs'].add(v)
                    elif op.type==X86_OP_MEM and op.mem.base==0 and op.mem.index==0:
                        disp=op.mem.disp & 0xffffffff
                        if disp in b.strings: f['str_refs'].add(disp)
                        if disp in b.iat and ins.mnemonic in ('call','jmp'):
                            f['import_calls'].add(b.iat[disp])
                if ins.mnemonic=='ret':
                    f['rets']+=1; break
                if ins.mnemonic=='call':
                    if ins.operands and ins.operands[0].type==X86_OP_IMM:
                        t=ins.operands[0].imm & 0xffffffff
                        if b.base<=t<b.end:
                            f['call_targets'].add(t)
                            self.add_candidate(t,'call')
                    continue
                if ins.mnemonic=='jmp':
                    if ins.operands and ins.operands[0].type==X86_OP_IMM:
                        t=ins.operands[0].imm & 0xffffffff
                        if b.base<=t<b.end:
                            if t in self.funcs and t!=owner:
                                f['tail_jmps'].add(t); self.evidence[t].add('tail_jmp')
                            elif t not in self.insn_starts:
                                self.queue.append((t,owner))
                    break
                if ins.mnemonic.startswith('j'):  # conditional
                    if ins.operands and ins.operands[0].type==X86_OP_IMM:
                        t=ins.operands[0].imm & 0xffffffff
                        if b.base<=t<b.end and t not in self.funcs and t not in self.insn_starts:
                            self.queue.append((t,owner))
                    continue
                if ins.mnemonic in ('hlt',): break
                if nxt in self.funcs and nxt!=owner:
                    f['fallthrough_to']=nxt; break
    def gap_scan(self):
        """Find prologue-like starts in unvisited, non-padding bytes. Returns added list."""
        b=self.b; blob=b.blob
        prologues=[b'\x55\x8b\xec',b'\x56\x8b\xf1',b'\x53\x56\x57',b'\x56\x57',b'\x83\xec',
                   b'\x81\xec',b'\x6a\xff\x68',b'\x8b\x44\x24',b'\x8b\x4c\x24',b'\x8b\x54\x24',
                   b'\x53\x8b',b'\x51\x53',b'\x8b\xc1',b'\xa1',b'\xd9',b'\x64\xa1']
        added=[]
        i=0; n=len(blob)
        while i<n:
            if self.visited[i] or blob[i]==0xCC:
                i+=1; continue
            j=i
            while j<n and not self.visited[j] and blob[j]!=0xCC: j+=1
            # unvisited run [i,j)
            if j-i>=16:
                for k in range(i,j-4):
                    va=b.base+k
                    if va in self.funcs: continue
                    # must follow ret/cc/nop or be aligned, and match prologue
                    prev=blob[k-1] if k>0 else 0xCC
                    if not (va%16==0 or prev in (0xC3,0xCC,0x90) or (k>=3 and blob[k-3]==0xC2)):
                        continue
                    if any(blob[k:k+len(p)]==p for p in prologues):
                        if self.add_candidate(va,'prologue_scan'):
                            added.append(va)
            i=j
        return added

def run(name):
    b=Bin(name)
    prev=pickle.load(open(name+'.census.pkl','rb'))
    ptrs=b.pointers()
    cen=Census(b)
    # strong seeds first
    cen.add_candidate(b.entry,'entry')
    for nm,va in b.exports.items():
        if b.base<=va<b.end: cen.add_candidate(va,'export')
    for va in prev['calls']: cen.add_candidate(va,'call')
    for va in ptrs:
        if va%16==0: cen.add_candidate(va,'ptr')
        else: cen.evidence[va].add('ptr_unaligned')
    for va in prev['imm']:
        if va%16==0: cen.add_candidate(va,'imm')
    for va in pad_starts(b,0xCC,1): cen.add_candidate(va,'boundary_cc')
    for va in ret_adjacent(b): cen.add_candidate(va,'ret_adjacent')
    print(name,'candidates seeded',len(cen.funcs),flush=True)
    cen.traverse()
    print(name,'after traverse funcs',len(cen.funcs),'visited bytes',sum(cen.visited),
          f"{sum(cen.visited)/len(b.blob):.1%}",flush=True)
    for it in range(3):
        added=cen.gap_scan()
        print(name,f'gap_scan iter{it} added',len(added),flush=True)
        if not added: break
        cen.traverse()
        print(name,' visited',sum(cen.visited),f"{sum(cen.visited)/len(b.blob):.1%}",'funcs',len(cen.funcs),flush=True)
    # prune: no insns visited (mid-function false candidate or invalid) unless export/entry
    pruned=[]
    for va in list(cen.funcs):
        f=cen.funcs[va]
        if f['insns']==0 and not ({'export','entry'} & cen.evidence[va]):
            pruned.append(va); del cen.funcs[va]
    print(name,'pruned zero-insn',len(pruned),'remaining',len(cen.funcs))
    # unvisited accounting
    unvis=[i for i in range(len(b.blob)) if not cen.visited[i]]
    cc=sum(1 for i in unvis if b.blob[i]==0xCC)
    print(name,'unvisited',len(unvis),'of which CC',cc,'non-CC',len(unvis)-cc)
    # evidence combos
    print(name,'evidence counts',collections.Counter(e for va in cen.funcs for e in cen.evidence[va]).most_common())
    print(name,'only-boundary',sum(1 for va in cen.funcs if cen.evidence[va]<={'boundary_cc','ret_adjacent'}))
    with open(name+'.funcs.pkl','wb') as fh:
        pickle.dump(dict(funcs=cen.funcs,evidence={k:set(v) for k,v in cen.evidence.items()},
                         visited=bytes(cen.visited),pruned=pruned,
                         ptr_counts={k:len(v) for k,v in ptrs.items()}),fh)
    return cen

if __name__=='__main__':
    for name in sys.argv[1:]:
        run(name)
