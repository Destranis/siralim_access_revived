import pefile, struct, pickle, sys, capstone, bisect
EXE=r"C:\Program Files (x86)\Steam\steamapps\common\Siralim Ultimate\SiralimUltimate.exe"
data=open(EXE,'rb').read()
pe=pefile.PE(EXE, fast_load=True); base=pe.OPTIONAL_HEADER.ImageBase
secs=[(s.VirtualAddress,s.PointerToRawData,s.SizeOfRawData) for s in pe.sections]
def r2o(r):
    for va,pr,ps in secs:
        if va<=r<va+ps: return r-va+pr
tab=pickle.load(open('tab.pkl','rb')); cells=pickle.load(open('cells.pkl','rb')); inv={v:k for k,v in tab.items()}
# pdata
pd_va,pd_o,pd_s=secs[3]
starts=[];ends={}
for o in range(pd_o,pd_o+4626660,12):
    b,e,u=struct.unpack_from('<III',data,o)
    if b==0: break
    starts.append(b); ends[b]=e
def cstr(r):
    o=r2o(r)
    if o is None: return None
    e=data.find(b'\0',o,o+200)
    if e<0: return None
    s=data[o:e]
    if len(s)<1: return None
    try:
        t=s.decode()
        if all(32<=ord(c)<127 for c in t): return t
    except: pass
    return None
md=capstone.Cs(capstone.CS_ARCH_X86,capstone.CS_MODE_64); md.detail=False
def dis(rva, out):
    end=ends.get(rva)
    # merge chained pdata entries (cold parts not handled)
    code=data[r2o(rva):r2o(end)]
    for ins in md.disasm(code, rva):
        ann=''
        if 'rip' in ins.op_str:
            import re
            m=re.search(r'\[rip ([+-]) 0x([0-9a-f]+)\]',ins.op_str)
            if m:
                t=ins.address+ins.size+(int(m.group(2),16)*(1 if m.group(1)=='+' else -1))
                s=cstr(t)
                if t in cells: ann=' ; S"%s"'%cells[t]
                elif s: ann=' ; "%s"'%s
                else:
                    # pointer to string?
                    o=r2o(t)
                    if o:
                        q=struct.unpack_from('<Q',data,o)[0]-base
                        s2=cstr(q) if 0<q<0x10000000 else None
                        q8=struct.unpack_from('<Q',data,o-8)[0]-base
                        s3=cstr(q8) if 0<q8<0x10000000 else None
                        if s3 and 'dword' in ins.op_str: ann=' ; VAR '+s3
                        elif s2: ann=' ; ->"%s"'%s2
                        else:
                            dv=struct.unpack_from('<d',data,o)[0]
                            ann=' ; [%x] (%g)'%(t,dv) if (abs(dv)<1e7 and dv==dv) else ' ; [%x]'%t
        if ins.mnemonic in('call','jmp') and ins.op_str.startswith('0x'):
            t=int(ins.op_str,16)
            if t in inv: ann=' ; '+inv[t]
        out.write('%x: %s %s%s\n'%(ins.address,ins.mnemonic,ins.op_str,ann))
for name in sys.argv[1:]:
    r=tab[name]
    with open(name+'.asm','w') as f: dis(r,f)
    print(name, hex(r), hex(ends[r]-r))
