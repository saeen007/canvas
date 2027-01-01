#!/bin/sh
# undo, redo and flood fill against plain copies, with the compiler's memory checks
cd "$(dirname "$0")" && python3 - <<'P'
s=open('../app/app.c').read(); a=s.index("static uint8_t px[240u"); b=s.index("/* ------------------------------------------------- pictures in the flash")
i=s.index("#define SET_MAGIC"); e="static settings_t set, set_saved;\n"; j=s.index(e)+len(e)
open('/tmp/undo.c','w').write(open('undo.c').read().replace("#define HASH 1","#include <stdint.h>\n#define PLAT_POOL\n"+s[a:b].replace(s[i:j],"")))
P
gcc -O1 -g -fsanitize=address,undefined /tmp/undo.c -o /tmp/undo && /tmp/undo
