#!/usr/bin/env python3
"""print readable C of routines: showfn.py 8083AD 8386FF ..."""
import re, glob, sys
want = {a.upper() for a in sys.argv[1:]}
for fn in sorted(glob.glob('port/src/bank_*.c')):
    for m in re.finditer(r'(/\* \$(\w\w):(\w{4})[^\n]*\*/\nvoid \w+\(void\) \{.*?\n\}\n)', open(fn).read(), re.S):
        if (m.group(2) + m.group(3)).upper() in want: print(re.sub(r'\n\s*blk\([^)]*\);', '', m.group(1)))
