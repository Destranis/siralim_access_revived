import re,struct,pickle
EXE=r"C:\Program Files (x86)\Steam\steamapps\common\Siralim Ultimate\SiralimUltimate.exe"
data=open(EXE,'rb').read()
T0=1024; TS=143386112; TVA=4096
RD=(143392768,143387136,16345088)
def cstr(r):
    va,so,ss=RD
    if not(va<=r<va+ss): return None
    o=r-va+so; e=data.find(b'\0',o,o+100)
    try:
        s=data[o:e].decode()
        return s if re.fullmatch(r'[A-Za-z_][A-Za-z0-9_]*',s) else None
    except: return None
text=data[T0:T0+TS]
leas=[]
for m in re.finditer(rb'[\x48\x4c]\x8d[\x05\x0d\x15\x1d\x25\x2d\x35\x3d]',text):
    o=m.start(); d=struct.unpack_from('<i',text,o+3)[0]
    leas.append((TVA+o,TVA+o+7+d,text[o+2]))
bt={}
for i in range(len(leas)-1):
    a,t,mod=leas[i]
    if mod==0x0d:  # lea rcx, name
        s=cstr(t)
        if not s: continue
        for j in (i-1,):
            b,t2,m2=leas[j]
            if m2==0x15 and abs(b-a)<20 and TVA<=t2<TVA+TS:
                bt.setdefault(s,t2); break
print(len(bt))
for k in ['ds_list_size','ds_list_find_value','ds_map_find_value','ds_grid_get','ds_grid_width','ds_grid_height','instance_find']:
    print(k, hex(bt.get(k,0)))
pickle.dump(bt,open('builtins.pkl','wb'))
