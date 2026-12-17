import sys, pickle, collections, bisect
sys.path.insert(0,'pylibs'); sys.path.insert(0,'.')
from func_census import Bin
from func_attribute import attribute

REGIONS=[(0x401000,0x451000,'UI/HUD/front-end (mixed)'),
(0x451000,0x4c1000,'net/platform/UI (mixed)'),
(0x4c1000,0x581000,'fgame/net/audio (mixed)'),
(0x581000,0x781000,'fgame'),
(0x781000,0x801000,'renderer'),
(0x801000,0x891000,'Granny glue/model'),
(0x891000,0x931000,'renderer/platform/UI/worlddb (mixed)'),
(0x931000,0xa01000,'Havok'),
(0xa01000,0xac1000,'D3DX+zlib/png'),
(0xac1000,0xb11000,'FESL/net/CRT'),
(0xb11000,0xbb4399,'registration/thunks/static-init')]
b,c,result,anchors=attribute('mohpa.exe')
funcs=c['funcs']; starts=sorted(funcs)
def size(s):
    i=bisect.bisect_right(starts,s)
    end=starts[i] if i<len(starts) else b.end
    while end>s and b.byte(end-1)==0xCC: end-=1
    return end-s
for lo,hi,label in REGIONS:
    ss=[s for s in starts if lo<=s<hi]
    anch=collections.Counter(anchors[s][0] for s in ss if s in anchors)
    print(f"{hex(lo)}-{hex(hi)} {label:38} funcs={len(ss):6} bytes={sum(size(s) for s in ss):8} "
          f"anchors={sum(anch.values()):4} top={anch.most_common(4)}")
