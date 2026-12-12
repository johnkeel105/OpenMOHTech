import struct, collections, re, sys
from pe import parse
def extract(name, target):
    r=parse('extracted/'+name); d=open('extracted/'+name,'rb').read()
    def va2off(va):
        rva=va-r['imagebase']
        for s in r['sections']:
            if s['vaddr']<=rva<s['vaddr']+s['rawsize']: return s['rawptr']+(rva-s['vaddr'])
    def cstr_va(va):
        off=va2off(va)
        if off is None: return None
        e=d.find(b'\0',off)
        if e-off>200: return None
        try:
            s=d[off:e].decode()
            return s if all(32<=ord(c)<127 for c in s) else None
        except: return None
    text=[s for s in r['sections'] if s['name']=='.text'][0]
    blob=d[text['rawptr']:text['rawptr']+text['rawsize']]; base=r['imagebase']+text['vaddr']
    out=[]
    for i in range(len(blob)-5):
        if blob[i]==0xe8 and base+i+5+struct.unpack_from('<i',blob,i+1)[0]==target:
            # scan back 40 bytes for push imm32 (68) sequence
            pushes=[]
            j=max(0,i-48)
            k=j
            while k<i:
                if blob[k]==0x68 and k+5<=i:
                    pushes.append(struct.unpack_from('<I',blob,k+1)[0]); k+=5
                elif blob[k]==0x6a and k+2<=i:
                    pushes.append(blob[k+1]); k+=2
                elif blob[k]==0x53: pushes.append('ebx'); k+=1
                else: k+=1
            # last three pushes: flags, default, name (reverse order of args)
            if len(pushes)>=3:
                flags,default,nm=pushes[-3],pushes[-2],pushes[-1]
                if isinstance(nm,int) and isinstance(default,int):
                    ns,ds=cstr_va(nm),cstr_va(default)
                    if ns and ds is not None and re.fullmatch(r'[A-Za-z][A-Za-z0-9_.\-]{1,60}',ns):
                        out.append((ns,ds,flags,hex(base+i)))
    return out
if __name__=='__main__':
    for name,target in [('mohpa.exe',0x8a7de0),('mohpa_server.exe',0x84c2f0)]:
        rows=extract(name,target)
        uniq={}
        for ns,ds,fl,at in rows: uniq.setdefault(ns,(ds,fl,at))
        print(name,'call sites parsed',len(rows),'unique cvars',len(uniq))
        with open(name+'.cvars.txt','w') as f:
            for ns in sorted(uniq): f.write(f"{ns} = {uniq[ns][0]!r} flags={uniq[ns][1]} @{uniq[ns][2]}\n")
        fl=collections.Counter(v[1] for v in uniq.values())
        print(' flags dist',fl.most_common(20))
