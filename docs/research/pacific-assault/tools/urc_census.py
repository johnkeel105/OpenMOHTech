#!/usr/bin/env python3
"""Census PA .urc dialect (menu-samples/all-urc, highest-pak-wins) vs OpenMOHTech uilib events.
Line-oriented like UILayout::ProcessCommands (args = rest of line); strips // and /* */ comments."""
import os,re,collections,glob
files=sorted(glob.glob("menu-samples/all-urc/**/*.urc",recursive=True)+glob.glob("menu-samples/all-urc/**/*.URC",recursive=True))
res=collections.Counter(); props=collections.Counter(); top=collections.Counter(); titles=[]; fonts=collections.Counter(); shaders=[]; cmds=collections.Counter(); includes=[]
for f in files:
 txt=re.sub(r'/\*.*?\*/','',open(f,errors="replace").read(),flags=re.S)
 depth=0; pending=False
 for raw in txt.splitlines():
  line=re.sub(r'//.*$','',raw).strip()
  if not line: continue
  toks=re.findall(r'"[^"]*"|\S+',line); t=toks[0].strip('"')
  if t=="resource":
   if len(toks)>1: res[toks[1]]+=1
   else: pending=True
   continue
  if pending and t!="{": res[t]+=1; pending=False; continue
  if t=="{": depth+=1; continue
  if t=="}": depth=max(0,depth-1); continue
  if depth>0:
   props[t]+=1
   if t=="title" and len(toks)>1: titles.append(toks[1].strip('"'))
   if t=="font" and len(toks)>1: fonts[toks[1].strip('"')]+=1
   if t in ("shader","hovershader","selectedshader","pressedshader","inactiveshader") and len(toks)>1: shaders.append(toks[1].strip('"'))
   if t in ("stuffcommand","hovercommand","mouseawaycommand","showcommand","hidecommand") and len(toks)>1:
    for c in toks[1].strip('"').split(";"):
     c=c.strip()
     if c: cmds[c.split()[0]]+=1
  else:
   top[t]+=1
   if t in ("include","postinclude"): includes.append((os.path.basename(f),line))
print(f"files={len(files)} resources={sum(res.values())}")
print("RESOURCE",res.most_common()); print("TOP",top.most_common()); print("PROPS",props.most_common())
print("FONTS",fonts.most_common())
print("TITLES n=",len(titles),"colon=",sum(':' in x for x in titles),"dollar=",sum('$' in x for x in titles))
print("title prefixes",collections.Counter(x.split(':')[0] for x in titles if ':' in x).most_common(20))
print("SHADERS n=",len(shaders),"unique",len(set(s.lower() for s in shaders)))
print("CMDS",cmds.most_common(60)); print("INCLUDES n=",len(includes),includes[:10])
ev=set()
for src in glob.glob(os.path.expanduser("<repo>/code/uilib/*.cpp"))+glob.glob(os.path.expanduser("<repo>/code/client/cl_ui*.cpp")):
 txt=open(src,errors="replace").read()
 for m in re.finditer(r'Event\s+\w+\s*\(?\s*\n?\s*"([^"]+)"',txt): ev.add(m.group(1).lower())
print("repo events",len(ev))
print("PA props NOT in repo events:",[(k,v) for k,v in props.most_common() if k.lower() not in ev])
print("PA top NOT in repo events:",[(k,v) for k,v in top.most_common() if k.lower() not in ev and k not in ("end.","menu","include","postinclude")])
# repo widget classes UI<Name>
cls=set()
for src in glob.glob(os.path.expanduser("<repo>/code/uilib/*.cpp"))+glob.glob(os.path.expanduser("<repo>/code/client/*.cpp")):
 for m in re.finditer(r'CLASS_DECLARATION\(\w+,\s*(UI\w+)',open(src,errors="replace").read()): cls.add(m.group(1)[2:].lower())
cls.add("fakklabel")  # Label translated in cl_ui.cpp TranslateWidgetName
print("PA resources with no UI<class>:",[(k,v) for k,v in res.most_common() if k.lower() not in cls and not (k=="Label")])
