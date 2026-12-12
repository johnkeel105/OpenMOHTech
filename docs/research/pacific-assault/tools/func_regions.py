import sys, pickle, collections
sys.path.insert(0,'pylibs'); sys.path.insert(0,'.')
from func_census import Bin
from func_attribute import attribute
b,c,result,anchors=attribute('mohpa.exe')
funcs=c['funcs']
for WIN in [65536,262144]:
    print(f"\nwindow {WIN}")
    wins=collections.defaultdict(collections.Counter)
    tot=collections.Counter()
    for s in funcs:
        tot[(s-b.base)//WIN]+=1
        if s in anchors: wins[(s-b.base)//WIN][anchors[s][0]]+=1
    for w in sorted(tot):
        top=wins[w].most_common(3)
        print(f" {hex(b.base+w*WIN)} funcs={tot[w]:5} anchors={sum(wins[w].values()):4} {top}")
