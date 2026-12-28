"""Add function entries ppu_loader misses, before lifting.

0x10200: TOC-switching thunk into the CRT static-ctor runner (func_00E6DF40).
_start's callee func_00010210 does `bl 0x10200`; the loader never discovers it
(it sits just before the 0x10210 span), so the lifter drops the call and no
static constructors run. Found originally on day 2 of the old project (Bug A).
"""
import json, sys
path = sys.argv[1]
fns = json.load(open(path, encoding="utf-8"))
extra = [{"start": "0x10200", "end": "0x10210", "toc": "0xef4808"}]
have = {int(f["start"], 16) for f in fns}
for e in extra:
    if int(e["start"], 16) not in have:
        fns.append(e)
        print("added", e["start"])
fns.sort(key=lambda f: int(f["start"], 16))
json.dump(fns, open(path, "w", encoding="utf-8"), indent=1)
