import re,struct,pickle
EXE=r"C:\Program Files (x86)\Steam\steamapps\common\Siralim Ultimate\SiralimUltimate.exe"
data=open(EXE,'rb').read()
T0=1024; TS=143386112; TVA=4096
RD=(143392768,143387136,16345088)
def cstr(r):
    va,so,ss=RD
    if not(va<=r<va+ss): return None
    o=r-va+so; e=data.find(b'\0',o,o+400)
    try: return data[o:e].decode()
    except: return None
text=data[T0:T0+TS]
# lea reg, [rip+disp]: 48/4C 8D modrm(00 xxx 101)
leas=[]
for m in re.finditer(rb'[\x48\x4c]\x8d[\x05\x0d\x15\x1d\x25\x2d\x35\x3d]',text):
    o=m.start(); d=struct.unpack_from('<i',text,o+3)[0]
    rva=TVA+o; tgt=rva+7+d
    leas.append((rva,tgt))
print(len(leas))
cells={}
DATA0=159739904
for i,(rva,tgt) in enumerate(leas):
    if tgt>=DATA0+1654272 and tgt<DATA0+6820268:
        # look at neighbours for string
        for j in (i-1,i+1,i-2,i+2):
            if 0<=j<len(leas) and abs(leas[j][0]-rva)<24:
                s=cstr(leas[j][1])
                if s is not None and tgt not in cells: cells[tgt]=s; break
print(len(cells))
pickle.dump(cells,open('cells.pkl','wb'))
print(repr(cells.get(0x9e27900)))
