YYC disassembler helpers for SiralimUltimate.exe (Python + capstone + pefile, miniconda python).
Run from this folder, in order, once per game version:
  python buildtab.py   -> tab.pkl      (gml_Object_*/gml_Script_* name -> exe offset)
  python strcells.py   -> cells.pkl    (runtime string-constant cells -> text, e.g. lcz keys)
  python builtins.py   -> builtins.pkl (GM builtin name -> exe offset, e.g. ds_grid_get)
Then:
  python yydis.py gml_Object_obj_xxx_Draw_64 [...]   -> <name>.asm annotated with VAR <slot name>, S"<string>", (const), script calls
  bash summ.sh <file>.asm     -> compact token stream (vars/strings/constants/scripts in order)
  bash ctx.sh <file>.asm <addrA> <addrB>  -> filtered asm range
Annotation notes: "VAR x" = variable slot cell (name ptr at cell-8); self vars use call [rax+8]/0x297c10,
global vars go through the global object (0x297c20 + 0x78bbd70).
Object table helpers (read data.win, not the exe):
  python objnames.py          -> objnames.pkl (object index -> obj_ name)
  python objparents.py obj_a obj_b   -> index, name and the raw OBJT fields (last = parent, -100 = none)
  python summ2.py <file>.asm  -> like summ.sh, plus OBJ:obj_xxx for object constants and #N small int args
