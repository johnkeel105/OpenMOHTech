#!/usr/bin/env python3
import struct, sys, datetime, collections, re, os, json

def parse(path):
    d=open(path,'rb').read()
    assert d[:2]==b'MZ'
    peoff=struct.unpack_from('<I',d,0x3c)[0]
    assert d[peoff:peoff+4]==b'PE\0\0'
    mach,nsec,ts,psym,nsym,optsz,chars=struct.unpack_from('<HHIIIHH',d,peoff+4)
    opt=peoff+24
    magic=struct.unpack_from('<H',d,opt)[0]
    is64=magic==0x20b
    entry,imgbase,sectalign,filealign=struct.unpack_from('<I',d,opt+16)[0],struct.unpack_from('<Q' if is64 else '<I',d,opt+(24 if is64 else 28))[0],struct.unpack_from('<I',d,opt+32)[0],struct.unpack_from('<I',d,opt+36)[0]
    _t=struct.unpack_from('<IIIHH',d,opt+56); sizeofimage,checksum,subsys,dllchars=_t[0],_t[2],_t[3],_t[4]
    major_os,minor_os,major_img,minor_img,major_sub,minor_sub=struct.unpack_from('<HHHHHH',d,opt+40)
    linker=(d[opt+2],d[opt+3])
    numdirs=struct.unpack_from('<I',d,opt+(108 if is64 else 92))[0]
    dirs=[]
    doff=opt+(112 if is64 else 96)
    for i in range(min(numdirs,16)):
        rva,sz=struct.unpack_from('<II',d,doff+i*8); dirs.append((rva,sz))
    secs=[]
    soff=opt+optsz
    for i in range(nsec):
        name=d[soff+i*40:soff+i*40+8].rstrip(b'\0').decode('latin1')
        vs,va,rs,rp=struct.unpack_from('<IIII',d,soff+i*40+8)
        sc=struct.unpack_from('<I',d,soff+i*40+36)[0]
        secs.append(dict(name=name,vsize=vs,vaddr=va,rawsize=rs,rawptr=rp,chars=sc))
    def rva2off(rva):
        for s in secs:
            if s['vaddr']<=rva<s['vaddr']+max(s['vsize'],s['rawsize']):
                return s['rawptr']+(rva-s['vaddr'])
        return rva if rva<len(d) else None
    def cstr(off):
        e=d.find(b'\0',off); return d[off:e].decode('latin1')
    # imports
    imports={}
    if len(dirs)>1 and dirs[1][0]:
        off=rva2off(dirs[1][0])
        while True:
            ilt,tds,fwd,name_rva,iat=struct.unpack_from('<IIIII',d,off)
            if ilt==0 and name_rva==0: break
            dll=cstr(rva2off(name_rva))
            funcs=[]
            toff=rva2off(ilt or iat)
            while True:
                val=struct.unpack_from('<I',d,toff)[0]
                if val==0: break
                if val & 0x80000000: funcs.append(f'#{val&0xffff}')
                else:
                    hint=struct.unpack_from('<H',d,rva2off(val))[0]
                    funcs.append(cstr(rva2off(val)+2))
                toff+=4
            imports[dll]=funcs
            off+=20
    # exports
    exports=[]
    expname=None
    if dirs and dirs[0][0]:
        off=rva2off(dirs[0][0])
        ch,ts2,maj,minv,name_rva,base,nfunc,nnames,addr_funcs,addr_names,addr_ord=struct.unpack_from('<IIHHIIIIIII',d,off)
        expname=cstr(rva2off(name_rva)) if name_rva else None
        for i in range(nnames):
            nrva=struct.unpack_from('<I',d,rva2off(addr_names)+i*4)[0]
            ordv=struct.unpack_from('<H',d,rva2off(addr_ord)+i*2)[0]
            exports.append((base+ordv,cstr(rva2off(nrva))))
        exports.sort()
    # debug dir
    debug=[]
    if len(dirs)>6 and dirs[6][0]:
        off=rva2off(dirs[6][0]); n=dirs[6][1]//28
        for i in range(n):
            ch,ts3,maj,minv,typ,sz,addr,ptr=struct.unpack_from('<IIHHIIII',d,off+i*28)
            debug.append(dict(type=typ,timestamp=ts3,size=sz,ptr=ptr,data=d[ptr:ptr+sz]))
    # resources version info crude: search utf16 strings later
    return dict(path=path,size=len(d),machine=mach,nsec=nsec,timestamp=ts,chars=chars,entry=entry,
                imagebase=imgbase,sizeofimage=sizeofimage,checksum=checksum,subsystem=subsys,dllchars=dllchars,
                linker=linker,osver=(major_os,minor_os),subver=(major_sub,minor_sub),dirs=dirs,sections=secs,
                imports=imports,exports=exports,expname=expname,debug=debug,overlay=len(d)-max((s['rawptr']+s['rawsize'] for s in secs),default=0))

def fmt_ts(ts):
    if ts==0: return '0 (zeroed)'
    try: return datetime.datetime.utcfromtimestamp(ts).isoformat()+'Z'
    except: return str(ts)

if __name__=='__main__':
    for p in sys.argv[1:]:
        r=parse(p)
        print(f"\n=== {p} size={r['size']} machine=0x{r['machine']:x} nsec={r['nsec']} ts={r['timestamp']} ({fmt_ts(r['timestamp'])}) chars=0x{r['chars']:04x}")
        print(f" entry=0x{r['entry']:x} base=0x{r['imagebase']:x} sizeofimage=0x{r['sizeofimage']:x} checksum=0x{r['checksum']:x} subsys={r['subsystem']} dllchars=0x{r['dllchars']:04x} linker={r['linker']} osver={r['osver']} subver={r['subver']} overlay={r['overlay']}")
        print(" dirs:", [(i,hex(a),b) for i,(a,b) in enumerate(r['dirs']) if a or b])
        for s in r['sections']:
            print(f"  {s['name']:10} va=0x{s['vaddr']:06x} vsize=0x{s['vsize']:06x} raw=0x{s['rawptr']:06x}+0x{s['rawsize']:06x} chars=0x{s['chars']:08x}")
        for dll,funcs in r['imports'].items():
            print(f" IMPORT {dll} ({len(funcs)}): {', '.join(funcs)}")
        if r['exports']:
            print(f" EXPORTS name={r['expname']} count={len(r['exports'])}")
            for o,n in r['exports']: print(f"  {o} {n}")
        for dbg in r['debug']:
            print(f" DEBUG type={dbg['type']} ts={dbg['timestamp']} ({fmt_ts(dbg['timestamp'])}) size={dbg['size']} data[:200]={dbg['data'][:200]!r}")
