#!/usr/bin/env python3
"""Census every .gr2 in PA paks: format version + section compression.
Header layout (format 6): magic 0..15, header size @16, file info @32:
version @32, total size @36, crc @40, ? @44, section count @48
(verified: header size @16 == 88 + 44*count for all 8,346 files), ? @52 (6, or 0 in single-section files),
section headers @88, 44 bytes each, compression type first u32.
"""
import struct, csv, collections, rez

PAKS = [0,1,2,3,4,5,6,8,9,10]
rows=[]
for p in PAKS:
    r=rez.Rez(f'main/pak{p}.rez')
    for e in r.entries:
        if not e.name.lower().endswith('.gr2'): continue
        data=r.extract(e)
        if len(data)<200:
            rows.append(dict(pak=p,name=e.name,size=len(data),version='',sections='',comp_types='',compressed='short'))
            continue
        ver,=struct.unpack_from('<I',data,32)
        seccnt,=struct.unpack_from('<I',data,48)
        comps=[]
        ok=True
        for i in range(seccnt):
            off=88+i*44
            if off+4>len(data): ok=False; break
            c,=struct.unpack_from('<I',data,off); comps.append(c)
        rows.append(dict(pak=p,name=e.name,size=len(data),version=ver,sections=seccnt,
                         comp_types=' '.join(map(str,comps)),
                         compressed=int(any(c!=0 for c in comps)) if ok else 'bad'))
# winners: highest pak, case-insensitive name
win={}
for row in rows:
    k=row['name'].lower()
    if k not in win or row['pak']>win[k]['pak']: win[k]=row
for row in rows:
    row['winner']=int(win[row['name'].lower()] is row)
with open('gr2-census.csv','w',newline='') as f:
    w=csv.DictWriter(f,fieldnames=['pak','name','size','version','sections','comp_types','compressed','winner'])
    w.writeheader(); w.writerows(rows)
tot=len(rows); winners=list(win.values())
cw=[r for r in winners if r['compressed']==1]
print('total gr2 entries',tot,'unique names',len(winners))
print('versions',collections.Counter(r['version'] for r in rows))
print('section comp types (all entries)',collections.Counter(c for r in rows for c in r['comp_types'].split()))
print('compressed entries',sum(1 for r in rows if r['compressed']==1))
print('compressed WINNERS',len(cw),'of',len(winners))
print('compressed winners by pak',collections.Counter(r['pak'] for r in cw))
# relevance buckets among compressed winners
def rel(n):
    n=n.lower()
    if 'shell' in n or 'skybox' in n: return 'shell/menu'
    if n.startswith('models/mp') or '/mp_' in n or 'mp_common' in n: return 'mp'
    return 'other'
print('compressed winners relevance',collections.Counter(rel(r['name']) for r in cw))
for r in sorted(cw,key=lambda r:(rel(r['name']),r['name'])):
    if rel(r['name'])!='other':
        print('REL',rel(r['name']),r['pak'],r['name'],r['size'],r['comp_types'])
# duplicates where winner compressed but a lower pak uncompressed exists (fallback available)
fallback=0
for r in cw:
    alts=[x for x in rows if x['name'].lower()==r['name'].lower() and x['compressed']==0]
    if alts: fallback+=1
print('compressed winners with uncompressed lower-pak fallback',fallback)
