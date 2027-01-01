#!/usr/bin/env python3
"""Writes uaegui.info, a plain four colour tool icon."""
import struct
# . grey  k black  w white  b blue (standard Workbench 2+ palette)
A = """
kkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkk..
kwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwwk..
kw...................................k..
kw..kkkkkkkkkkkkkkkkkkkkkkkkkkkkkk...k..
kw..kbbbbbbbbbbbbbbbbbbbbbbbbbbbbw...k..
kw..kbbbbbbbbbbbbbbbbbbbbbbbbwwbbw...k..
kw..kbbbbbbbbbbbbbbbbbbbbbbbwwbbbw...k..
kw..kbwwwwwwbwwwwwwbbbbbbbbwwbbbbw...k..
kw..kbbbbbbbbbbbbbbbbbbbbbwwbbbbbw...k..
kw..kbwwwwbbwwwbbbbbbwwbbwwbbbbbbw...k..
kw..kbbbbbbbbbbbbbbbbbwwwwbbbbbbbw...k..
kw..kbwwwwwbbwwwwbbbbbwwwbbbbbbbbw...k..
kw..kbbbbbbbbbbbbbbbbbbwbbbbbbbbbw...k..
kw..kbbbbbbbbbbbbbbbbbbbbbbbbbbbbw...k..
kw..kwwwwwwwwwwwwwwwwwwwwwwwwwwwww...k..
kw...................................k..
kw............................bbb....k..
kkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkkk..
.............kwwwwwwwwwwk...............
.......kkkkkkkkkkkkkkkkkkkkkkkk.........
.......kwwwwwwwwwwwwwwwwwwwwwwk.........
.......kkkkkkkkkkkkkkkkkkkkkkkk.........""".strip("\n").split("\n")
W, H = 40, len(A)
assert all(len(r) == W for r in A)
data = b""
for pl in (0, 1):
    for r in A:
        v = 0
        for c in r:
            v = v << 1 | (".kwb".index(c) >> pl & 1)
        data += struct.pack(">Q", v << 24)[:6]
gadget = struct.pack(">IhhhhHHHIIIIIHI", 0, 0, 0, W, H + 1, 4, 1, 1, 1, 0, 0, 0, 0, 0, 1)
obj = struct.pack(">HH", 0xE310, 1) + gadget + struct.pack(">BBIIIIIII", 3, 0, 0, 0, 0x80000000, 0x80000000, 0, 0, 40000)
assert len(obj) == 78, len(obj)
img = struct.pack(">hhhhhIBBI", 0, 0, W, H, 2, 1, 3, 0, 0)
open("uaegui.info", "wb").write(obj + img + data)
