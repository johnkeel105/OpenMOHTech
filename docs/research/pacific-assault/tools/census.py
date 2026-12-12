#!/usr/bin/env python3
import re, collections, sys, os

def strings(path, minlen=4):
    d=open(path,'rb').read()
    out=[]
    for m in re.finditer(rb'[\x20-\x7e]{%d,}'%minlen, d):
        out.append((m.start(), m.group().decode()))
    return d,out

def utf16(path, minlen=4):
    d=open(path,'rb').read()
    out=[]
    for m in re.finditer(rb'(?:[\x20-\x7e]\x00){%d,}'%minlen, d):
        out.append((m.start(), m.group().decode('utf-16le')))
    return out

if __name__=='__main__':
    for p in sys.argv[1:]:
        d,s=strings(p)
        print(p, len(d), 'ascii strings>=4:', len(s), 'utf16>=4:', len(utf16(p)))
