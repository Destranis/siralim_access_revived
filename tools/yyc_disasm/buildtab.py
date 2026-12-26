import pefile, struct, pickle
EXE=__import__("os").path.join(__import__("os").environ.get("SIRALIM_DIR", r"C:\Program Files (x86)\Steam\steamapps\common\Siralim Ultimate"), "SiralimUltimate.exe")
data=open(EXE,'rb').read()
pe=pefile.PE(EXE, fast_load=True); base=pe.OPTIONAL_HEADER.ImageBase
secs=[(s.VirtualAddress,s.PointerToRawData,s.SizeOfRawData) for s in pe.sections]
def r2o(r):
    for va,pr,ps in secs:
        if va<=r<va+ps: return r-va+pr
def cstr(va):
    o=r2o(va-base)
    if o is None: return None
    e=data.find(b'\0',o,o+300)
    try: return data[o:e].decode()
    except: return None
# scan whole .data for triples (name,func,info)
d_va,d_o,d_s=secs[2]
tab={}
for o in range(d_o, d_o+d_s-24, 8):
    n,f=struct.unpack_from('<QQ',data,o)
    if 0x140001000<=f<0x140001000+143386072 and 0x148000000<n<0x149a00000:
        s=cstr(n)
        if s and s.startswith('gml_') and s not in tab: tab[s]=f-base
print(len(tab))
pickle.dump(tab,open('tab.pkl','wb'))
for k in ['gml_Object_obj_summoncreature_Draw_64','gml_Script_scr_SpecIsAscended','gml_Script_scr_LangSpec']:
    print(k, hex(tab.get(k,0)))
