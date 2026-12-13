#!/usr/bin/env python3
"""Run Virtua Racing (Genesis) headless in the instrumented Genesis Plus GX core and record, per SVP IRAM
overlay, a program-counter histogram. Output goes to local/svp/ (ROM-derived, git-ignored).
Usage: CORE=local/svp/core/genesis_plus_gx_libretro.so ROM=... python3 tools/svp/capture.py [race_frames]
"""
import os, sys, subprocess, ctypes as C, hashlib, json
import numpy as np
HERE=os.path.dirname(os.path.abspath(__file__)); ROOT=os.path.dirname(os.path.dirname(HERE))
os.environ.setdefault("CORE",os.path.join(ROOT,"local/svp/core/genesis_plus_gx_libretro.so"))
sys.path.insert(0,HERE)
from lr import *
OUT=os.path.join(ROOT,"local/svp"); os.makedirs(OUT,exist_ok=True)
N=int(sys.argv[1]) if len(sys.argv)>1 else 1200
syms={}
for l in subprocess.run(["nm",os.environ["CORE"]],capture_output=True,text=True).stdout.splitlines():
    p=l.split()
    if len(p)==3: syms[p[2]]=int(p[0],16)
base=C.cast(lib.retro_init,C.c_void_p).value-syms["retro_init"]
svpp=C.c_void_p.from_address(base+syms["svp"]).value
hist=(C.c_uint*0x10000).from_address(base+syms["svp_pchist"])
def ops(): return C.c_ulonglong.from_address(base+syms["svp_ops"]).value
def iram(): return C.string_at(svpp,0x800)
run(700)
for i in range(10): run(55); run(5,held=[START])      # menus -> Beginner race
run(400); run(120,held=[B])                             # countdown, launch
ov={}; prev=np.array(hist,dtype=np.int64); mixed=0; last=hashlib.md5(iram()).hexdigest()[:8]
for k in range(N):
    held=[B]+([LEFT] if (k//150)%4==1 else [RIGHT] if (k//150)%4==3 else [])
    a=ops(); run(1,held=held); b=ops()
    cur=np.array(hist,dtype=np.int64); d=cur-prev; prev=cur
    h=hashlib.md5(iram()).hexdigest()[:8]
    if h!=last: mixed+=1
    last=h
    o=ov.setdefault(h,dict(frames=0,ops=0,hist=np.zeros(0x10000,np.int64),data=iram()))
    o["frames"]+=1; o["ops"]+=int(b-a); o["hist"]+=d
summary={}
for h,o in ov.items():
    open(f"{OUT}/overlay_{h}.bin","wb").write(o["data"]); np.save(f"{OUT}/hist_{h}.npy",o["hist"])
    summary[h]=dict(frames=o["frames"],ops=o["ops"])
open(f"{OUT}/rom_view.bin","wb").write(C.string_at(svpp,0x20000))   # SVP program view (IRAM + cart ROM), host-endian words
json.dump(dict(race_frames=N,frames_with_overlay_change=mixed,overlays=summary),open(f"{OUT}/summary.json","w"),indent=1)
print(json.dumps(summary,indent=1),"frames with overlay change:",mixed)
