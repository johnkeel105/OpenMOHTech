#!/usr/bin/env python3
"""Function census for MOHPA binaries. Boundary + call/pointer sweep + recursive disasm."""
import sys, struct, collections, bisect, json, re, pickle
sys.path.insert(0,'pylibs'); sys.path.insert(0,'.')
from pe import parse
from capstone import Cs, CS_ARCH_X86, CS_MODE_32
from capstone.x86 import X86_OP_IMM, X86_OP_MEM

def load(name):
    r=parse('extracted/'+name); d=open('extracted/'+name,'rb').read()
    secs={s['name']:s for s in r['sections']}
    return r,d,secs

def export_map(r,d,secs):
    """name -> VA, for code exports"""
    out={}
    if not r['dirs'] or not r['dirs'][0][0]: return out
    def rva2off(rva):
        for s in r['sections']:
            if s['vaddr']<=rva<s['vaddr']+max(s['vsize'],s['rawsize']):
                return s['rawptr']+(rva-s['vaddr'])
    off=rva2off(r['dirs'][0][0])
    ch,ts,maj,minv,name_rva,base,nfunc,nnames,addr_funcs,addr_names,addr_ord=struct.unpack_from('<IIHHIIIIIII',d,off)
    for i in range(nnames):
        nrva=struct.unpack_from('<I',d,rva2off(addr_names)+i*4)[0]
        ordv=struct.unpack_from('<H',d,rva2off(addr_ord)+i*2)[0]
        frva=struct.unpack_from('<I',d,rva2off(addr_funcs)+ordv*4)[0]
        e=d.find(b'\0',rva2off(nrva)); nm=d[rva2off(nrva):e].decode('latin1')
        out[nm]=r['imagebase']+frva
    return out

def iat_map(r,d):
    """IAT VA -> (dll, func)"""
    out={}
    def rva2off(rva):
        for s in r['sections']:
            if s['vaddr']<=rva<s['vaddr']+max(s['vsize'],s['rawsize']):
                return s['rawptr']+(rva-s['vaddr'])
    def cstr(off):
        e=d.find(b'\0',off); return d[off:e].decode('latin1')
    if len(r['dirs'])>1 and r['dirs'][1][0]:
        off=rva2off(r['dirs'][1][0])
        while True:
            ilt,tds,fwd,name_rva,iat=struct.unpack_from('<IIIII',d,off)
            if ilt==0 and name_rva==0: break
            dll=cstr(rva2off(name_rva))
            toff=rva2off(ilt or iat); idx=0
            while True:
                val=struct.unpack_from('<I',d,toff)[0]
                if val==0: break
                fn=f'#{val&0xffff}' if val&0x80000000 else cstr(rva2off(val)+2)
                out[r['imagebase']+iat+idx*4]=(dll,fn)
                toff+=4; idx+=1
            off+=20
    return out

class Bin:
    def __init__(self,name):
        self.name=name
        self.r,self.d,self.secs=load(name)
        t=self.secs['.text']
        self.base=self.r['imagebase']+t['vaddr']
        self.blob=self.d[t['rawptr']:t['rawptr']+t['rawsize']]
        self.end=self.base+len(self.blob)
        self.entry=self.r['imagebase']+self.r['entry']
        self.exports=export_map(self.r,self.d,self.secs)
        self.iat=iat_map(self.r,self.d)
        # string map: VA -> string for rdata/data printable strings >=4
        self.strings={}
        for sname in ['.rdata','.data']:
            s=self.secs.get(sname)
            if not s: continue
            sb=self.d[s['rawptr']:s['rawptr']+s['rawsize']]
            sbase=self.r['imagebase']+s['vaddr']
            for m in re.finditer(rb'[\x20-\x7e]{4,}\x00',sb):
                self.strings[sbase+m.start()]=m.group()[:-1].decode('latin1')
        self.boundary=self._boundary()
    def _boundary(self):
        blob,base=self.blob,self.base
        starts=[]
        if base%16==0: starts.append(base)
        i=0
        while i<len(blob):
            if blob[i]==0xCC:
                j=i
                while j<len(blob) and blob[j]==0xCC: j+=1
                if j-i>=2 and (base+j)%16==0 and j<len(blob): starts.append(base+j)
                i=j
            else: i+=1
        return sorted(set(starts))
    def pointers(self):
        lo,hi=self.base,self.end; out=collections.defaultdict(list)
        for sname in ['.rdata','.data','.CRT']:
            s=self.secs.get(sname)
            if not s: continue
            sb=self.d[s['rawptr']:s['rawptr']+s['rawsize']]
            sbase=self.r['imagebase']+s['vaddr']
            for off in range(0,len(sb)-3,4):
                v=struct.unpack_from('<I',sb,off)[0]
                if lo<=v<hi: out[v].append(sbase+off)
        return out
    def byte(self,va): return self.blob[va-self.base]
    def bytes_at(self,va,n): return self.blob[va-self.base:va-self.base+n]

def disasm_regions(b, starts):
    """Linear disasm each [start,next_start) region (cap 64k). Collect evidence."""
    md=Cs(CS_ARCH_X86,CS_MODE_32); md.detail=True; md.skipdata=False
    ev={s:dict(call_targets=set(),jmp_targets=set(),imm_text=set(),str_refs=set(),
               import_calls=set(),insns=0,rets=0,first=None,bytes_covered=0) for s in starts}
    all_calls=collections.Counter(); all_jmps=collections.Counter(); imm_text=collections.Counter()
    for idx,s in enumerate(starts):
        nxt=starts[idx+1] if idx+1<len(starts) else b.end
        # strip trailing CC padding
        end=nxt
        while end>s and b.byte(end-1)==0xCC: end-=1
        size=end-s
        if size<=0: continue
        code=b.bytes_at(s,min(size,65536))
        e=ev[s]
        try:
            for ins in md.disasm(code,s):
                if e['first'] is None: e['first']=(ins.mnemonic,ins.op_str,ins.size)
                e['insns']+=1; e['bytes_covered']+=ins.size
                if ins.mnemonic=='ret': e['rets']+=1
                for op in ins.operands:
                    if op.type==X86_OP_IMM:
                        v=op.imm & 0xffffffff
                        if ins.mnemonic=='call':
                            if b.base<=v<b.end: e['call_targets'].add(v); all_calls[v]+=1
                        elif ins.mnemonic.startswith('j'):
                            if b.base<=v<b.end: e['jmp_targets'].add(v); all_jmps[v]+=1
                        else:
                            if b.base<=v<b.end: e['imm_text'].add(v); imm_text[v]+=1
                            if v in b.strings: e['str_refs'].add(v)
                    elif op.type==X86_OP_MEM:
                        disp=op.mem.disp & 0xffffffff
                        if op.mem.base==0 and op.mem.index==0:
                            if disp in b.iat and ins.mnemonic in ('call','jmp'):
                                e['import_calls'].add(b.iat[disp])
                            if disp in b.strings: e['str_refs'].add(disp)
                            if b.base<=disp<b.end: e['imm_text'].add(disp); imm_text[disp]+=1
                # stop linear at unconditional ret/jmp if next bytes are padding handled by region end;
                # keep going: funclets/multi-entry within region are rare in padded area
        except Exception as ex:
            pass
    return ev,all_calls,all_jmps,imm_text

if __name__=='__main__':
    for name in ['mohpa.exe','mohpa_server.exe','mohpa_hag.dll']:
        b=Bin(name)
        B=set(b.boundary)
        ptrs=b.pointers()
        print(f"\n== {name} text {hex(b.base)}-{hex(b.end)} boundary={len(B)} entry={hex(b.entry)} inB={b.entry in B}")
        print(f" exports={len(b.exports)} code-exports={sum(1 for v in b.exports.values() if b.base<=v<b.end)} "
              f"exports in B={sum(1 for v in b.exports.values() if v in B)}")
        print(f" ptr unique targets={len(ptrs)} inB={sum(1 for v in ptrs if v in B)} "
              f"aligned16-notB={sum(1 for v in ptrs if v not in B and v%16==0)}")
        ev,calls,jmps,imm=disasm_regions(b,b.boundary)
        print(f" call targets={len(calls)} inB={sum(1 for v in calls if v in B)} notB={sum(1 for v in calls if v not in B)}")
        notb=[v for v in calls if v not in B]
        print(f"  notB call targets: aligned16={sum(v%16==0 for v in notb)} precCC={sum(b.byte(v-1)==0xCC for v in notb if v>b.base)} "
              f"precRet={sum(b.byte(v-1) in (0xC3,0xC2) for v in notb if v>b.base)} callcount>=2={sum(calls[v]>=2 for v in notb)}")
        print(f" jmp targets={len(jmps)} inB={sum(1 for v in jmps if v in B)}")
        print(f" imm_text targets={len(imm)} inB={sum(1 for v in imm if v in B)} notB-aligned16={sum(1 for v in imm if v not in B and v%16==0)}")
        covered=sum(e['bytes_covered'] for e in ev.values())
        pad=sum(1 for x in b.blob if x==0xCC)
        print(f" linear covered bytes={covered} ({covered/len(b.blob):.1%} of .text) CC bytes={pad}")
        with open(name+'.census.pkl','wb') as f:
            pickle.dump(dict(boundary=b.boundary,ptrs={k:len(v) for k,v in ptrs.items()},
                             calls=dict(calls),jmps=dict(jmps),imm=dict(imm),
                             ev={s:dict(call_targets=e['call_targets'],jmp_targets=e['jmp_targets'],
                                        str_refs=e['str_refs'],import_calls=e['import_calls'],
                                        insns=e['insns'],rets=e['rets'],first=e['first'],
                                        bytes_covered=e['bytes_covered']) for s,e in ev.items()}),f)
