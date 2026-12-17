import sys, pickle, collections, subprocess, random
sys.path.insert(0,'pylibs'); sys.path.insert(0,'.')
from func_census import Bin
b=Bin('mohpa.exe'); c=pickle.load(open('mohpa.exe.funcs.pkl','rb'))
funcs=c['funcs']; ev=c['evidence']
random.seed(7)
tiers={'B':[s for s in funcs if ev[s]<={'boundary_cc','ret_adjacent'}],
       'C':[s for s in funcs if ev[s]=={'prologue_scan'}]}
for t,ss in tiers.items():
    print(f"\n=== tier {t} sample")
    for s in random.sample(ss,8):
        out=subprocess.run(['objdump','-d','-M','intel','--no-show-raw-insn',
            f'--start-address={hex(s)}',f'--stop-address={hex(s+48)}','extracted/mohpa.exe'],
            capture_output=True,text=True).stdout
        lines=[l.strip() for l in out.splitlines() if ':' in l and '\t' in l][:6]
        print(hex(s),ev[s],' | '.join(lines))
# sparse region identity: string refs from funcs in 0xa00000-0xac0000
for lo,hi in [(0xa00000,0xac0000),(0xb00000,0xbb4399),(0x401000,0x500000)]:
    strs=collections.Counter()
    for s,f in funcs.items():
        if lo<=s<hi:
            for v in f['str_refs']: strs[b.strings[v]]+=1
    print(f"\nregion {hex(lo)}-{hex(hi)} funcs={sum(lo<=s<hi for s in funcs)} top strings:")
    for s,n in strs.most_common(25): print(' ',n,repr(s[:90]))
