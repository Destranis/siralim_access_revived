import struct,sys
EXE=r"C:\Program Files (x86)\Steam\steamapps\common\Siralim Ultimate\SiralimUltimate.exe"
data=open(EXE,'rb').read()
base=0x140000000
def r2o(r): return r-159739904+159732224
def cstr(va):
    r=va-base
    if not (0x1000<r<0xa000000): return ''
    for sva,so,ss in [(143392768,143387136,16345088),(159739904,159732224,1654272)]:
        if sva<=r<sva+ss:
            o=r-sva+so; e=data.find(b'\0',o,o+80); 
            try: return data[o:e].decode()
            except: return '?'
    return ''
for a in sys.argv[1:]:
    r=int(a,16); o=r2o(r)
    for i in range(-4,4):
        q=struct.unpack_from('<Q',data,o+i*8)[0]
        print(hex(r+i*8), hex(q), cstr(q))
    print()
