import ctypes as C, sys, os, numpy as np
from PIL import Image
CORE=os.environ.get("CORE") or os.path.expanduser("~/.var/app/org.libretro.RetroArch/config/retroarch/cores/genesis_plus_gx_libretro.so")
ROM=os.environ.get("ROM") or os.path.expanduser("~/ROMs/genesis/Virtua Racing (USA).md")
lib=C.CDLL(CORE)
ENV=C.CFUNCTYPE(C.c_bool,C.c_uint,C.c_void_p)
VID=C.CFUNCTYPE(None,C.c_void_p,C.c_uint,C.c_uint,C.c_size_t)
AUD=C.CFUNCTYPE(C.c_size_t,C.c_void_p,C.c_size_t)
AUD1=C.CFUNCTYPE(None,C.c_int16,C.c_int16)
POLL=C.CFUNCTYPE(None)
INP=C.CFUNCTYPE(C.c_int16,C.c_uint,C.c_uint,C.c_uint,C.c_uint)
state={"fmt":2,"frame":None,"held":set()}
keep=[]
sysdir=C.c_char_p(os.path.expanduser("~/.var/app/org.libretro.RetroArch/config/retroarch/system").encode())
savedir=C.c_char_p(os.getcwd().encode())
@ENV
def env(cmd,data):
    cmd&=0xFFFF
    if cmd==10: state["fmt"]=C.cast(data,C.POINTER(C.c_int))[0]; return True
    if cmd==3: C.cast(data,C.POINTER(C.c_bool))[0]=True; return True
    if cmd in(9,31): C.cast(data,C.POINTER(C.c_void_p))[0]=C.cast(sysdir if cmd==9 else savedir,C.c_void_p).value; return True
    if cmd in(11,16,18,17): return cmd!=17 and cmd!=18
    return False
@VID
def vid(data,w,h,pitch):
    if not data: return
    if state["fmt"]==2:
        a=np.frombuffer(C.string_at(data,pitch*h),dtype=np.uint16).reshape(h,pitch//2)[:,:w]
        r=((a>>11)&31)*255//31; g=((a>>5)&63)*255//63; b=(a&31)*255//31
        state["frame"]=np.dstack([r,g,b]).astype(np.uint8)
    elif state["fmt"]==1:
        a=np.frombuffer(C.string_at(data,pitch*h),dtype=np.uint8).reshape(h,pitch//4,4)[:,:w]
        state["frame"]=a[:,:,[2,1,0]].copy()
    else:
        a=np.frombuffer(C.string_at(data,pitch*h),dtype=np.uint16).reshape(h,pitch//2)[:,:w]
        r=((a>>10)&31)*255//31; g=((a>>5)&31)*255//31; b=(a&31)*255//31
        state["frame"]=np.dstack([r,g,b]).astype(np.uint8)
@AUD
def aud(d,n): return n
@AUD1
def aud1(l,r): pass
@POLL
def poll(): pass
@INP
def inp(port,dev,idx,id_):
    return 1 if (port==0 and dev==1 and id_ in state["held"]) else 0
keep+= [env,vid,aud,aud1,poll,inp]
lib.retro_set_environment(env); lib.retro_set_video_refresh(vid); lib.retro_set_audio_sample(aud1)
lib.retro_set_audio_sample_batch(aud); lib.retro_set_input_poll(poll); lib.retro_set_input_state(inp)
lib.retro_init()
data=open(ROM,"rb").read()
class GI(C.Structure): _fields_=[("path",C.c_char_p),("data",C.c_void_p),("size",C.c_size_t),("meta",C.c_char_p)]
buf=C.create_string_buffer(data,len(data))
gi=GI(ROM.encode(),C.cast(buf,C.c_void_p),len(data),None)
assert lib.retro_load_game(C.byref(gi)), "load failed"
B,Y,SEL,START,UP,DOWN,LEFT,RIGHT,A,X,L,R=range(12)
def run(n,held=()):
    state["held"]=set(held)
    for _ in range(n): lib.retro_run()
def save(name):
    Image.fromarray(state["frame"]).save(name)
