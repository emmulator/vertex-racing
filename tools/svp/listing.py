#!/usr/bin/env python3
"""Annotated SSP1601 listings from tools/svp/capture.py output (local/svp/). Uses MAME's unidasm (flatpak).
Writes local/svp/overlay_<h>.lst, local/svp/rom_resident.lst and local/svp/blocks_<h>.txt.
Listing line:  <word addr hex>  <exec count>  <share of this overlay's ops %>  <unidasm text>   ; <raw words>
SVP addresses are WORD addresses (PC). IRAM overlay = words 0x000-0x3ff; cart ROM code starts at 0x400.
"""
import os, re, sys, json, subprocess
import numpy as np
HERE=os.path.dirname(os.path.abspath(__file__)); ROOT=os.path.dirname(os.path.dirname(HERE)); D=os.path.join(ROOT,"local/svp")
def dis(path, basepc=0):
    r=subprocess.run(["flatpak","run",f"--filesystem={D}","--command=unidasm","org.mamedev.MAME",path,"-arch","ssp1601","-xchbytes","-basepc",f"{basepc:x}"],capture_output=True,text=True)
    out={}
    for l in r.stdout.splitlines():
        m=re.match(r"^([0-9a-f]+): ((?:[0-9a-f]{4} ?)+?)\s{2,}(.*)$",l)
        if m: out[int(m.group(1),16)]=(m.group(3).strip(),m.group(2).strip())
    return out
def blocks(h):
    ex=np.nonzero(h)[0]; res=[]; start=prev=None
    for a in ex:
        if start is None: start=prev=a
        elif a==prev+1: prev=a
        else: res.append((start,prev)); start=prev=a
    if start is not None: res.append((start,prev))
    return res
summary=json.load(open(f"{D}/summary.json"))["overlays"]
big=[h for h,v in summary.items() if v["frames"]>5]
for hx in big:
    hist=np.load(f"{D}/hist_{hx}.npy"); tot=hist.sum(); d=dis(f"{D}/overlay_{hx}.bin")
    with open(f"{D}/overlay_{hx}.lst","w") as f:
        f.write(f"# overlay {hx}: {summary[hx]['frames']} frames, {tot} ops counted (IRAM words 0x000-0x3ff)\n")
        for a in range(0x400):
            if a not in d: continue
            t,w=d[a]; c=int(hist[a])
            f.write(f"{a:04x} {c:>9} {100*c/tot:6.2f}% {t:<28} ; {w}\n")
    bl=sorted(((int(hist[s:e+1].sum()),s,e) for s,e in blocks(hist[:0x400])),reverse=True)
    with open(f"{D}/blocks_{hx}.txt","w") as f:
        f.write("# contiguous executed address blocks, by share of the overlay's ops: share% start end words\n")
        for c,s,e in bl: f.write(f"{100*c/tot:6.2f}% {s:04x}-{e:04x} {e-s+1}\n")
allh=sum(np.load(f"{D}/hist_{h}.npy") for h in summary)
tot=allh.sum(); d=dis(f"{D}/rom_view.bin")
with open(f"{D}/rom_resident.lst","w") as f:
    f.write("# cart-ROM-resident SVP code that executed (words 0x400+), all overlays together\n")
    for a in range(0x400,0x10000):
        if allh[a] and a in d:
            t,w=d[a]; f.write(f"{a:04x} {int(allh[a]):>9} {100*allh[a]/tot:6.2f}% {t:<28} ; {w}\n")
print("done",big)
