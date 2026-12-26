# summarize: names in order
grep -o 'VAR [a-zA-Z_0-9]*\|S"[^"]*"\|gml_Script_[a-zA-Z_0-9]*\|([0-9.e+-]*)$' "$1" | awk '{printf "%s  ", $0} END{print ""}'
