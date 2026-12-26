# show informative lines (vars, strings, consts, scripts, immediates, jumps) in range
f=$1; a=$2; b=$3
sed -n "/^$a:/,/^$b:/p" $f | grep -v "and ecx, 0x1f\|shl eax, cl\|test al, 0x46\|call 0x28c140\|nop $\|mov dword ptr \[rbp - 0x80\]\|call 0x78957b0\|mov ecx, r15d$\|mov eax, r15d$"
