#!/usr/bin/env python3
"""Subsystem attribution: anchors from strings/imports/cvar-registration, then range inference."""
import sys, pickle, collections, re, bisect, statistics
sys.path.insert(0,'pylibs'); sys.path.insert(0,'.')
from func_census import Bin

# ordered (bucket, regex) applied to referenced strings; first match wins per string,
# function bucket = majority vote of its string votes (weighted)
RULES=[
 ('Havok (middleware)', r'\bhk[A-Z]|Havok|havok'),
 ('FESL (middleware)', r'fesl|FESL|palantir|jabba|ariesudp|transactor|servicehub|hubsingle'),
 ('GameSpy (middleware)', r'gamespy|openspy|GameSpy|peerchat|gpcm|natneg|authorizeThis|challengeResponse'),
 ('PunkBuster (middleware)', r'punkbuster|PunkBuster|\bpb_[a-z]'),
 ('D3DX (middleware)', r'D3DX|ID3DX|Direct3D|d3d9\.dll|IDirect3D|effect compiler|psize|texcoord|semantic'),
 ('zlib/libpng (middleware)', r'zlib|libpng|IDAT|IHDR|PLTE|IEND|inflate|deflate|png_'),
 ('Bink (middleware glue)', r'bink|Bink|\.bik'),
 ('Granny glue', r'granny|Granny|xgranny|\.gr2|uberhag|uberlod|\bhag\b|Hag model'),
 ('Miles/audio', r'miles|Miles|mss32|snddrivers|EAX|DirectSound|sound|Sound|\bs_[a-z]|audio|Audio|\.wav|mp3'),
 ('editor tools', r'editor|Editor|terrain paint|Sync Heightfield|texture paint|radiant|Radiant|editscript|debugscript|viewhag|model viewer'),
 ('worlddb/terrain', r'worlddb|WorldDB|terrain|Terrain|antiportal|AntiPortal|prain|replicant|natural|foliage|\.til|heightfield|inset'),
 ('renderer', r'render|Render|shader|Shader|metamaterial|\.mte|\.fxo|texture|Texture|lightmap|bloom|postfx|post_fx|sky|Sky|water|Water|decal|particle|fog|shadow|Shadow|\br_[a-z]'),
 ('UI/HUD/front-end', r'\bui_[a-z]|\bhud_[a-z]|UIWidget|UIList|menu|Menu|popup|shell|Shell|front.?end|bind|Bind|crosshair|statbar'),
 ('net/protocol', r'\bsvc_[a-z]|\bcl_[a-z]|\bsv_[a-z]|snapshot|Snapshot|configstring|usercmd|qport|rcon|protocol|serverCommand|gamestate|baseline|net_|NET_|socket|Socket|connect|Connect'),
 ('physics glue', r'me2physics|ragdoll|Ragdoll|physics|Physics|vehicle_database|collision_material|convex|\.cvx'),
 ('fgame (entities/AI/script)', r'fgame|Listener|ScriptThread|ScriptClass|waittill|waitTill|\.scr\b|entity|Entity|Actor|Sentient|squad|Squad|cover_|Cover|weapon|Weapon|trigger|Trigger|objective|Objective|event|Event|class|Class|spawn|Spawn|damage|Damage|health|ammo|Ammo|morale|emotion|pathnode|PathNode|turret|Turret|vehicle|Vehicle|door|Door|\bg_[a-z]|\bcg_[a-z]|\bai_[a-z]|\bdm_[a-z]'),
 ('platform/FS/console', r'console|Console|cvar|Cvar|filesystem|FileSystem|\bfs_[a-z]|\bcom_[a-z]|pak|\.pk3|\.rez|config|Config|journal|command|Command|alias|exec\b|zone|Z_TagMalloc|memory|Memory|newmohpa|CM_LoadMap|BSP|bsp'),
 ('CRT/STL (middleware)', r'Visual C\+\+|runtime error|bad_alloc|invalid map|vector<T>|string too long|_Xcpt|abort\(\)|pure virtual|R6010|R60\d\d|Microsoft Visual|exception|Exception|terminate'),
 ('setup/launcher', r'nolauncher|No Launcher|mohpa_setup|newconfig|sm\.013|Safe Mode|safemode'),
]
COMPILED=[(b,re.compile(r)) for b,r in RULES]

CVAR_BUCKET=[(r'^(r_|cg_draw|viewhag|xgranny)','renderer'),
             (r'^ui_','UI/HUD/front-end'),(r'^hud_','UI/HUD/front-end'),
             (r'^(sv_|cl_|net_)','net/protocol'),
             (r'^(s_|snd)','Miles/audio'),
             (r'^(g_|cg_|ai_|dm_|vm_|cam_)','fgame (entities/AI/script)'),
             (r'^(com_|fs_|con_|developer|version|dedicated)','platform/FS/console')]

def classify_string(s):
    for bucket,rx in COMPILED:
        if rx.search(s): return bucket
    return None

def attribute(name):
    b=Bin(name); c=pickle.load(open(name+'.funcs.pkl','rb'))
    funcs=c['funcs']; starts=sorted(funcs)
    anchors={}  # start -> (bucket, evidence)
    # cvar registration sites
    cvar_sites=[]
    try:
        for line in open(name+'.cvars.txt'):
            m=re.match(r"(\S+) = .*@0x([0-9a-f]+)",line)
            if m: cvar_sites.append((m.group(1),int(m.group(2),16)))
    except FileNotFoundError: pass
    cvar_votes=collections.defaultdict(collections.Counter)
    for cname,site in cvar_sites:
        i=bisect.bisect_right(starts,site)-1
        if i<0: continue
        owner=starts[i]
        for rx,bucket in CVAR_BUCKET:
            if re.match(rx,cname):
                cvar_votes[owner][bucket]+=2; break
    for s in starts:
        f=funcs[s]; votes=collections.Counter()
        for v in f['str_refs']:
            bk=classify_string(b.strings[v])
            if bk: votes[bk]+=1
        for dll,fn in f['import_calls']:
            dl=dll.lower()
            if 'hag' in dl: votes['Granny glue']+=3
            elif 'bink' in dl: votes['Bink (middleware glue)']+=3
            elif 'd3d9' in dl: votes['renderer']+=3
            elif dl in ('wsock32.dll','ws2_32.dll','tapi32.dll','netapi32.dll'): votes['net/protocol']+=2
            elif 'winmm' in dl: votes['Miles/audio']+=1
        votes.update(cvar_votes.get(s,{}))
        if votes:
            bucket,n=votes.most_common(1)[0]
            total=sum(votes.values())
            anchors[s]=(bucket,f"anchor votes {n}/{total}",n,total)
    # range inference: 8KB windows
    WIN=8192
    win_anchors=collections.defaultdict(collections.Counter)
    for s,(bucket,_,n,total) in anchors.items():
        win_anchors[(s-b.base)//WIN][bucket]+=1
    result={}
    for s in starts:
        if s in anchors:
            result[s]=(anchors[s][0],'anchored',anchors[s][1])
        else:
            w=win_anchors.get((s-b.base)//WIN)
            if w and sum(w.values())>=8:
                bucket,n=w.most_common(1)[0]
                if n/sum(w.values())>=0.6:
                    result[s]=(bucket,'range-inferred',f"8KB window {n}/{sum(w.values())} anchors {bucket}")
                    continue
            result[s]=('unattributed','unattributed','')
    return b,c,result,anchors

if __name__=='__main__':
    for name in sys.argv[1:]:
        b,c,result,anchors=attribute(name)
        funcs=c['funcs']; starts=sorted(funcs)
        def size(s):
            i=bisect.bisect_right(starts,s)
            end=starts[i] if i<len(starts) else b.end
            while end>s and b.byte(end-1)==0xCC: end-=1
            return end-s
        print(f"\n== {name} funcs={len(starts)} anchored={len(anchors)}")
        by=collections.defaultdict(lambda:[0,0,0,0])  # count, bytes, anchored, range
        for s in starts:
            bucket,kind,_=result[s]
            by[bucket][0]+=1; by[bucket][1]+=size(s)
            if kind=='anchored': by[bucket][2]+=1
            elif kind=='range-inferred': by[bucket][3]+=1
        for bucket,(n,byts,a,r) in sorted(by.items(),key=lambda kv:-kv[1][0]):
            print(f" {bucket:32} {n:6} {n/len(starts):5.1%} bytes={byts:8} anchored={a} range={r}")
        with open(name+'.attrib.pkl','wb') as fh:
            pickle.dump(result,fh)
