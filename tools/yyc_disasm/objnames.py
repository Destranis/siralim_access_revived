import struct,sys,mmap,pickle
f=open(__import__("os").path.join(__import__("os").environ.get("SIRALIM_DIR", r"C:\Program Files (x86)\Steam\steamapps\common\Siralim Ultimate"), "data.win"),'rb')
m=mmap.mmap(f.fileno(),0,access=mmap.ACCESS_READ)
pos=8; end=8+struct.unpack_from('<I',m,4)[0]
while pos<end:
    tag=m[pos:pos+4]; sz=struct.unpack_from('<I',m,pos+4)[0]
    if tag==b'OBJT':
        n=struct.unpack_from('<I',m,pos+8)[0]; names=[]
        for i in range(n):
            p=struct.unpack_from('<I',m,pos+12+4*i)[0]
            sp=struct.unpack_from('<I',m,p)[0]
            e=m.find(b'\0',sp); names.append(m[sp:e].decode())
        pickle.dump(names,open('objnames.pkl','wb')); print(n)
        break
    pos+=8+sz
