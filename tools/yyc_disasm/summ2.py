# compact token stream like summ.sh, plus object refs (movabs 0x10000000000XXXX -> obj name) and small int immediates passed as edx
import re,sys,pickle
names=pickle.load(open(__file__.replace('summ2.py','objnames.pkl'),'rb'))
out=[]
for line in open(sys.argv[1]):
    m=re.search(r'movabs r.., 0x1000000000(\w{5})$',line.strip())
    if m:
        v=int(m.group(1),16)
        if v<len(names): out.append('OBJ:'+names[v]); continue
    m=re.search(r'; (VAR \w+|S"[^"]*"|gml_Script_\w+)',line)
    if m: out.append(m.group(1)); continue
    m=re.search(r'\((-?[0-9.e+-]+)\)$',line.strip())
    if m and m.group(1) not in ('-4.78592e-252','1e-05'): out.append('('+m.group(1)+')'); continue
    m=re.search(r'mov e[dc]x, (0x[0-9a-f]+|\d+)$',line.strip())
    if m: out.append('#'+str(int(m.group(1),0)))
print('  '.join(out))
